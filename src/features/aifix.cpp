/*
 * bf42patch — BOT PROJECTILE CRASH FIX   (definitions)
 *
 * Crash seen: SIGSEGV, EIP 0, in AICollisionHandler::updateBotProjectiles
 * <- AIMain::action <- GameServer::updateAI.
 *
 * Cause (stock game, bf1942_lnxded.static):
 *   handleProjectileFire -> addBotProjectile(botIndex, projectile, target)
 *   stores a raw Projectile* in the bot's slot (active=1, passed=0). The slot
 *   is cleared only by removeBotProjectile, reached from the bot itself
 *   (BotMain::event_shotTimeOut, BotMain::planExecution). On a shot timeout
 *   handleProjectileTimeout looks the bot up and calls event_shotTimeOut only
 *   if the bot exists and !isDeactivated(). A bot that died while its shell
 *   was in the air is never told; the projectile is deleted; the slot keeps
 *   the dangling pointer; updateBotProjectiles calls proj->vtable[0x38] on
 *   it every AI frame -> crash once the freed memory has been reused.
 *
 * Fix: the two destructor entries of the Projectile vtable point to thunks
 * that first clear every slot that still holds this projectile (same as
 * removeBotProjectile), then jump to the original destructor with all
 * registers as the caller left them.
 *
 * Windows (BF1942_w32ded.exe): the same bug (handleProjectileTimeout 0x667c70 skips a deactivated
 * bot, updateBotProjectiles 0x668040 calls the stored projectile). MSVC has one destructor slot,
 * the scalar deleting destructor (vtable slot 3, thiscall): it is replaced by a C++ function that
 * clears the slots, then calls the original.
 *
 * Second fix, bot shot memory (crash seen: SIGSEGV in BotMain::updateMemory with 64 bots):
 *   a bot remembers shots near it as FireObjects. BotMain keeps them in a list (which owns
 *   them) and a map by shooter id (which only points at them). BotMain::reset frees every
 *   FireObject of the list and empties the list, but leaves the map as it is. The next
 *   updateMemory reads the danger table of each FireObject in the map: freed memory. That
 *   reads garbage, and crashes when the heap has given that memory back to the system.
 * Fix: BotMain::reset is hooked; after the original the map is emptied too, with the game's
 *   own tree code (Linux: _M_erase of the root + empty header; Windows: erase(begin) until
 *   the size is 0).
 */

#include "aifix.h"
#include "addresses.h"
#include "config.h"       // g_conf_path_shared, gprintf, gfprintf, g_log_enabled

#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "engine.h"       // BF_THISCALL
#include "hook.h"         // hook::install (BotMain::reset)
#include "util.h"         // set_prot

namespace aifix {

#define LOG(...) do { if (::g_log_enabled.load(std::memory_order_relaxed)) { \
    ::gprintf(__VA_ARGS__); fflush(stdout); } } while (0)

static std::atomic<bool> g_enabled{true};
static unsigned long     g_cleared = 0;
static unsigned long     g_dtors   = 0;   // projectile destructors seen (proves the hook runs)
static unsigned long     g_matched = 0;   // destroyed projectiles that a bot slot pointed at (any state)

static std::atomic<bool> g_mem_enabled{true};   // ai_fire_memory_fix_enabled
static unsigned long     g_mem_resets  = 0;     // bot resets that left shots in the map
static unsigned long     g_mem_entries = 0;     // map entries removed

} // namespace aifix

// --- called from the asm thunks (C ABI keeps %ebx/%esi/%edi intact) ---------
#ifndef _WIN32
extern "C" __attribute__((visibility("hidden"))) void *aifix_orig_d1;
extern "C" __attribute__((visibility("hidden"))) void *aifix_orig_d0;
extern "C" __attribute__((visibility("hidden"))) void  aifix_on_projectile_dtor(uint8_t *proj);
#endif
void *aifix_orig_d1 = nullptr;
void *aifix_orig_d0 = nullptr;

extern "C" void aifix_on_projectile_dtor(uint8_t *proj)
{
    using namespace aifix;
    if (!proj) return;
    if ((++g_dtors & 8191) == 0)
        LOG("[aifix] %lu projectiles destroyed, %lu were bot-tracked shots, %lu still active at deletion\n",
            g_dtors, g_matched, g_cleared);
    bool fix = g_enabled.load(std::memory_order_relaxed);
    uint8_t *h = *(uint8_t **)bfaddr::aifix::aiCollisionInstance;
    if (!h) return;
    int n = *(int *)(h + 0x04);
    uint8_t **slots = *(uint8_t ***)(h + 0x08);
    if (!slots || n <= 0 || n > 4096) return;
    for (int i = 0; i < n; ++i) {
        uint8_t *s = slots[i];
        if (!s) continue;
        uint8_t *p = *(uint8_t **)s;
        // The slot holds the Projectile* (object start); accept the second
        // base subobject (+0x6c) too, in case it was stored through it.
        if (p != proj && p != proj + 0x6c) continue;
        ++g_matched;
        bool active = s[4] != 0, passed = s[5] != 0;
        if (active && !passed) {
            ++g_cleared;
            if (fix)
                LOG("[aifix] bot %d: its projectile %p was deleted while still tracked -> slot cleared "
                    "(stock would use freed memory; %lu so far)\n", i, proj, g_cleared);
            else
                LOG("[aifix] bot %d: its projectile %p was deleted while still tracked -> LEFT DANGLING "
                    "(fix off; %lu so far)\n", i, proj, g_cleared);
        }
        if (!fix) continue;
        s[4] = 0;                       // removeBotProjectile: active = 0, passed = 0
        s[5] = 0;
        *(uint8_t **)s = nullptr;
    }
}

#ifdef _WIN32
typedef void *(BF_THISCALL *aifix_sdd_t)(uint8_t *, unsigned);
static void *BF_THISCALL aifix_win_dtor(uint8_t *proj, unsigned flags)
{
    aifix_on_projectile_dtor(proj);
    return reinterpret_cast<aifix_sdd_t>(aifix_orig_d0)(proj, flags);
}
#else
extern "C" __attribute__((visibility("hidden"))) void aifix_thunk_d1();
extern "C" __attribute__((visibility("hidden"))) void aifix_thunk_d0();
__asm__(
    ".pushsection .text\n"
    ".globl aifix_thunk_d1\n.hidden aifix_thunk_d1\n.type aifix_thunk_d1, @function\n"
    "aifix_thunk_d1:\n"
    "    pushl 4(%esp)\n"                    // this
    "    call aifix_on_projectile_dtor\n"
    "    add $4, %esp\n"
    "    jmp *aifix_orig_d1\n"               // original ~Projectile, caller's registers intact
    ".size aifix_thunk_d1, .-aifix_thunk_d1\n"
    ".globl aifix_thunk_d0\n.hidden aifix_thunk_d0\n.type aifix_thunk_d0, @function\n"
    "aifix_thunk_d0:\n"
    "    pushl 4(%esp)\n"
    "    call aifix_on_projectile_dtor\n"
    "    add $4, %esp\n"
    "    jmp *aifix_orig_d0\n"
    ".size aifix_thunk_d0, .-aifix_thunk_d0\n"
    ".popsection\n"
);
#endif

namespace aifix {

/* ── bot shot memory: empty BotMain's FireObject map after BotMain::reset ── */
#ifdef _WIN32
typedef void (BF_THISCALL *reset_fn)(uint8_t *bm);
typedef void *(BF_THISCALL *tree_erase_fn)(uint8_t *tree, void **ret, void *node);
#else
typedef void (*reset_fn)(uint8_t *bm);
typedef void (*tree_erase_fn)(uint8_t *tree, void *node);
#endif
static reset_fn g_orig_reset = nullptr;

static unsigned clear_fire_map(uint8_t *bm)
{
    uint8_t *tree = bm + bfaddr::aifix::botMainFireMap;
#ifdef _WIN32
    /* MSVC _Tree: +4 _Myhead, +8 _Mysize; head->_Left = begin(). */
    unsigned n = *(uint32_t *)(tree + 8);
    auto erase = reinterpret_cast<tree_erase_fn>(bfaddr::aifix::fireMapErase);
    for (unsigned guard = n; *(uint32_t *)(tree + 8) && guard; --guard) {
        uint8_t *head = *(uint8_t **)(tree + 4);
        void *first = *(void **)head;
        if (first == head) break;
        void *ret = nullptr;
        erase(tree, &ret, first);
    }
    return n;
#else
    /* libstdc++ (gcc 2.95/3.x) _Rb_tree: +0 header node*, +4 count; node: parent +4,
     * left +8, right +0xc. The same steps reset() does for its other trees. */
    uint8_t *hdr = *(uint8_t **)tree;
    unsigned n = *(uint32_t *)(tree + 4);
    if (!hdr) return 0;
    void *root = *(void **)(hdr + 4);
    if (root) reinterpret_cast<tree_erase_fn>(bfaddr::aifix::fireMapEraseNodes)(tree, root);
    *(void **)(hdr + 4)   = nullptr;
    *(void **)(hdr + 8)   = hdr;
    *(void **)(hdr + 0xc) = hdr;
    *(uint32_t *)(tree + 4) = 0;
    return n;
#endif
}

#ifdef _WIN32
static void BF_THISCALL reset_detour(uint8_t *bm)
#else
static void reset_detour(uint8_t *bm)
#endif
{
    g_orig_reset(bm);
    if (!bm || !g_mem_enabled.load(std::memory_order_relaxed)) return;
    unsigned n = clear_fire_map(bm);
    if (!n) return;
    ++g_mem_resets;
    g_mem_entries += n;
    if (g_mem_resets <= 5 || (g_mem_resets % 1000) == 0)
        LOG("[aifix] bot reset: %u remembered shot(s) removed (stock kept them after freeing them; "
            "%lu resets, %lu entries so far)\n", n, g_mem_resets, g_mem_entries);
}

static void install_memory_fix()
{
#ifdef _WIN32
    static const uint8_t expect[] = {0x51, 0x53, 0x55, 0x56, 0x8b, 0xf1};   // push ecx/ebx/ebp/esi; mov esi,ecx
#else
    static const uint8_t expect[] = {0x55, 0x89, 0xe5, 0x57, 0x56, 0x53};   // push ebp; mov ebp,esp; push edi/esi/ebx
#endif
    void *orig = nullptr;
    if (!hook::install(bfaddr::aifix::botMainReset, reinterpret_cast<const void *>(&reset_detour),
                       expect, sizeof expect, &orig)) {
        gfprintf(stderr, "[aifix] BotMain::reset: unexpected bytes @ 0x%08" PRIxPTR " - shot memory fix NOT installed\n",
                 bfaddr::aifix::botMainReset);
        return;
    }
    g_orig_reset = reinterpret_cast<reset_fn>(orig);
    gprintf("[aifix] BotMain::reset hooked (bot shot memory) OK\n");
}

void reload()
{
    FILE *f = fopen(g_conf_path_shared, "r");
    if (!f) return;
    bool en = g_enabled.load(), mem = g_mem_enabled.load();
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        bool *dst;
        if (strncmp(p, "ai_projectile_fix_enabled", 25) == 0)        dst = &en;
        else if (strncmp(p, "ai_fire_memory_fix_enabled", 26) == 0)  dst = &mem;
        else continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        char *v = eq + 1;
        while (*v == ' ' || *v == '\t') ++v;
        *dst = (strncmp(v, "true", 4) == 0 || *v == '1');
    }
    fclose(f);
    static bool s_first = true;
    if (en != g_enabled.load() || s_first)
        gprintf("[aifix] ai_projectile_fix_enabled = %s\n", en ? "true" : "false");
    if (mem != g_mem_enabled.load() || s_first)
        gprintf("[aifix] ai_fire_memory_fix_enabled = %s\n", mem ? "true" : "false");
    s_first = false;
    g_enabled.store(en);
    g_mem_enabled.store(mem);
}

void init()
{
    gprintf("[aifix] Bot projectile crash fix\n");
    reload();
    install_memory_fix();
    uintptr_t *vt = (uintptr_t *)bfaddr::aifix::projectileVtable;
#ifdef _WIN32
    constexpr int kSlot = bfaddr::aifix::dtorSlot;
    if (vt[kSlot] != bfaddr::aifix::projectileDtor) {
        gfprintf(stderr, "[aifix] Projectile vtable has %08" PRIxPTR ", expected %08" PRIxPTR " - NOT installed\n",
                 vt[kSlot], bfaddr::aifix::projectileDtor);
        return;
    }
    if (set_prot((uintptr_t)&vt[kSlot], 4, PROT_READ | PROT_WRITE) != 0) {
        gfprintf(stderr, "[aifix] vtable not writable - NOT installed\n");
        return;
    }
    aifix_orig_d0 = (void *)vt[kSlot];
    vt[kSlot] = (uintptr_t)&aifix_win_dtor;
    gprintf("[aifix] Projectile destructor hooked (vtable 0x%08" PRIxPTR " [%d]) OK\n",
            bfaddr::aifix::projectileVtable, kSlot);
#else
    if (vt[5] != bfaddr::aifix::projectileDtorD1 || vt[6] != bfaddr::aifix::projectileDtorD0) {
        gfprintf(stderr, "[aifix] Projectile vtable has %08" PRIxPTR "/%08" PRIxPTR ", expected %08" PRIxPTR
                 "/%08" PRIxPTR " - NOT installed\n", vt[5], vt[6],
                 bfaddr::aifix::projectileDtorD1, bfaddr::aifix::projectileDtorD0);
        return;
    }
    if (set_prot((uintptr_t)&vt[5], 8, PROT_READ | PROT_WRITE) != 0) {
        gfprintf(stderr, "[aifix] vtable not writable - NOT installed\n");
        return;
    }
    aifix_orig_d1 = (void *)vt[5];
    aifix_orig_d0 = (void *)vt[6];
    vt[5] = (uintptr_t)&aifix_thunk_d1;
    vt[6] = (uintptr_t)&aifix_thunk_d0;
    gprintf("[aifix] Projectile destructors hooked (vtable 0x%08" PRIxPTR " [5],[6]) OK\n",
            bfaddr::aifix::projectileVtable);
#endif
}

} // namespace aifix
