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
 */

#include "aifix.h"
#include "addresses.h"
#include "config.h"       // g_conf_path_shared, gprintf, gfprintf, g_log_enabled

#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace aifix {

#define LOG(...) do { if (::g_log_enabled.load(std::memory_order_relaxed)) { \
    ::gprintf(__VA_ARGS__); fflush(stdout); } } while (0)

static std::atomic<bool> g_enabled{true};
static unsigned long     g_cleared = 0;
static unsigned long     g_dtors   = 0;   // projectile destructors seen (proves the hook runs)
static unsigned long     g_matched = 0;   // destroyed projectiles that a bot slot pointed at (any state)

} // namespace aifix

// --- called from the asm thunks (C ABI keeps %ebx/%esi/%edi intact) ---------
extern "C" __attribute__((visibility("hidden"))) void *aifix_orig_d1;
extern "C" __attribute__((visibility("hidden"))) void *aifix_orig_d0;
extern "C" __attribute__((visibility("hidden"))) void  aifix_on_projectile_dtor(uint8_t *proj);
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

extern "C" __attribute__((visibility("hidden"))) void aifix_thunk_d1();
extern "C" __attribute__((visibility("hidden"))) void aifix_thunk_d0();
__asm__(
    ".text\n"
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
);

namespace aifix {

void reload()
{
    FILE *f = fopen(g_conf_path_shared, "r");
    if (!f) return;
    bool en = g_enabled.load();
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (strncmp(p, "ai_projectile_fix_enabled", 25) != 0) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        char *v = eq + 1;
        while (*v == ' ' || *v == '\t') ++v;
        en = (strncmp(v, "true", 4) == 0 || *v == '1');
    }
    fclose(f);
    static bool s_first = true;
    if (en != g_enabled.load() || s_first)
        gprintf("[aifix] ai_projectile_fix_enabled = %s\n", en ? "true" : "false");
    s_first = false;
    g_enabled.store(en);
}

void init()
{
    gprintf("[aifix] Bot projectile crash fix\n");
    reload();
    uintptr_t *vt = (uintptr_t *)bfaddr::aifix::projectileVtable;
    if (vt[5] != bfaddr::aifix::projectileDtorD1 || vt[6] != bfaddr::aifix::projectileDtorD0) {
        gfprintf(stderr, "[aifix] Projectile vtable has %08" PRIxPTR "/%08" PRIxPTR ", expected %08" PRIxPTR
                 "/%08" PRIxPTR " - NOT installed\n", vt[5], vt[6],
                 bfaddr::aifix::projectileDtorD1, bfaddr::aifix::projectileDtorD0);
        return;
    }
    long pg = getpagesize();
    uintptr_t page = (uintptr_t)&vt[5] & ~(uintptr_t)(pg - 1);
    if (mprotect((void *)page, (size_t)pg * 2, PROT_READ | PROT_WRITE) != 0) {
        perror("[aifix] mprotect vtable");
        return;
    }
    aifix_orig_d1 = (void *)vt[5];
    aifix_orig_d0 = (void *)vt[6];
    vt[5] = (uintptr_t)&aifix_thunk_d1;
    vt[6] = (uintptr_t)&aifix_thunk_d0;
    gprintf("[aifix] Projectile destructors hooked (vtable 0x%08" PRIxPTR " [5],[6]) OK\n",
            bfaddr::aifix::projectileVtable);
}

} // namespace aifix
