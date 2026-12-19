/*
 * bf42patch — EMITTER SPAWN FIX  (definitions)
 *
 * Ported from the standalone bf1942_emitter_patch.cpp LD_PRELOAD shim. The
 * spawn logic and the naked Emitter::handleMessage reimplementation are byte-
 * for-byte the same; the merge changes are:
 *   - absolute addresses moved to bfaddr::emitter (addresses.h)
 *   - all console output routed through gfprintf (master logging_enabled)
 *   - the whole feature gated behind emitter_enabled in bf42patch.conf
 *   - the per-spawn debug spam gated behind emitter_debug_enabled (default off)
 *
 * The handleMessage hook fully REPLACES the original function (5-byte jmp over
 * the prologue, no trampoline back), so when emitter_enabled = false we simply
 * do not install anything and the stock functions run untouched. That is why
 * the toggle is a startup switch, not a live one.
 *
 * Windows (BF1942_w32ded.exe): the same three changes (windows/addresses.h, emitter); the
 * handleMessage replacement is a C++ thiscall function there, and the offsets differ (MSVC
 * string for the spawn template name, one destructor slot fewer, getTemplate is a virtual of
 * the ObjectTemplateManager).
 */

#include "emitter.h"
#include "addresses.h"
#include "config.h"   // g_conf_path_shared, gfprintf, g_log_enabled

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "engine.h"   // BF_THISCALL
#include "util.h"     // set_prot
#ifdef _WIN32
#  include "hook.h"
#endif

/* ── Debug flag (defined in namespace emitter, referenced by the C spawn fn) ── */
namespace emitter { std::atomic<bool> g_debug{false}; }

/* Verbose per-spawn debug. Requires BOTH emitter_debug_enabled and the master
 * logging_enabled switch (the latter is enforced inside gfprintf). */
#define EMIT_DBG(...)                                                          \
    do {                                                                       \
        if (emitter::g_debug.load(std::memory_order_relaxed))                  \
            gfprintf(stderr, __VA_ARGS__);                                     \
    } while (0)

/* ── Struct / vtable offsets (object layout — stay next to the code) ──────── */

namespace {

#ifdef _WIN32
constexpr uint32_t OFF_IS_SPAWN_EFFECT     = 0x4e2;
constexpr uint32_t OFF_SPAWN_TEMPLATE_NAME = 0x3e0;   // MSVC std::string
constexpr uint32_t VTOFF_SPAWN_OBJECT      = 0x48;    // Game::spawnObject(tmpl, Pos3, Vec3)
constexpr uint32_t VTOFF_GET_POSITION      = 0x34;
constexpr uint32_t VTOFF_GET_TEMPLATE      = 0x2c;    // ObjectTemplateManager::getTemplate(string const&)
constexpr uint32_t VTOFF_ON_PARENTLESS     = 0x14;    // the stock msg-1 call
#else
constexpr uint32_t OFF_IS_SPAWN_EFFECT     = 0x41a;
constexpr uint32_t OFF_SPAWN_TEMPLATE_NAME = 0x330;
constexpr uint32_t VTOFF_SPAWN_OBJECT      = 0x50;
constexpr uint32_t VTOFF_GET_POSITION      = 0x38;
#endif
constexpr uint32_t OFF_OBJ_TEMPLATE        = 0x4c;
constexpr uint32_t VTOFF_QUERY_INTERFACE   = 0x08;

/* ── Function pointer types ───────────────────────────────────────────────── */

typedef void* (BF_THISCALL *QueryInterfaceFn)(void* obj, uint32_t iid);
typedef void* (BF_THISCALL *GetTemplateFn)(void* otm, const void* name_str);
typedef float* (BF_THISCALL *GetPositionFn)(void* obj);
typedef void* (BF_THISCALL *SpawnObjectFn)(void* game, void* templ,
                               float px, float py, float pz,
                               float rx, float ry, float rz);

/* The spawn template name (an engine std::string) as a C string, or nullptr. */
const char *template_name(const void *str)
{
#ifdef _WIN32
    const uint8_t *s = (const uint8_t *)str;
    uint32_t len = *(const uint32_t *)(s + 0x14), cap = *(const uint32_t *)(s + 0x18);
    if (len == 0 || len > 256 || cap < len) return nullptr;
    return cap < 16 ? (const char *)(s + 4) : *(const char *const *)(s + 4);
#else
    return *(const char *const *)str;
#endif
}

} // namespace

/* ═══════════════════════════════════════════════════════════════════════════
 * Spawn implementation  (extern "C" so the naked hook below can `call` it)
 * ═══════════════════════════════════════════════════════════════════════════ */

extern "C" void __attribute__((used, cdecl))
emitter_do_spawn(void* emitter);
extern "C" void __attribute__((used, cdecl))
emitter_do_spawn(void* emitter)
{
    void* emitterTemplate = *(void**)((char*)emitter + OFF_OBJ_TEMPLATE);
    if (!emitterTemplate) return;

    uint8_t isSpawn = *(uint8_t*)((char*)emitterTemplate + OFF_IS_SPAWN_EFFECT);
    if (!isSpawn) return;

    void* nameStrAddr = (void*)((char*)emitterTemplate + OFF_SPAWN_TEMPLATE_NAME);
    const char* nameStr = template_name(nameStrAddr);
    if (!nameStr || !*nameStr) return;

    void* otm = *(void**)bfaddr::emitter::objTemplateManager;
    if (!otm) return;

#ifdef _WIN32
    GetTemplateFn getTemplate = (GetTemplateFn)(*(void***)otm)[VTOFF_GET_TEMPLATE / 4];
#else
    GetTemplateFn getTemplate = (GetTemplateFn)bfaddr::emitter::getTemplate;
#endif
    void* spawnTemplate = getTemplate(otm, nameStrAddr);
    if (!spawnTemplate) return;

    void* game = *(void**)bfaddr::emitter::bfGame;
    if (!game) return;
    void** gameVtable = *(void***)game;

    uint32_t iid = *(uint32_t*)bfaddr::emitter::iidGameServer;
    QueryInterfaceFn queryInterface = (QueryInterfaceFn)gameVtable[VTOFF_QUERY_INTERFACE / 4];
    void* gameServer = queryInterface(game, iid);
    if (!gameServer) return;

    void** emitterVtable = *(void***)emitter;
    GetPositionFn getPosition = (GetPositionFn)emitterVtable[VTOFF_GET_POSITION / 4];
    float* pos = getPosition(emitter);
    if (!pos) return;

    // Get wreck (grandparent: emitter -> bundle -> wreck)
    void* parent = *(void**)((char*)emitter + 0x50);
    void* wreck = parent ? *(void**)((char*)parent + 0x50) : NULL;

    // Spawn with no rotation first
    SpawnObjectFn spawnObject = (SpawnObjectFn)gameVtable[VTOFF_SPAWN_OBJECT / 4];
    void* spawned = spawnObject(game, spawnTemplate, pos[0], pos[1], pos[2], 0, 0, 0);
    if (!spawned) return;

    // Copy wreck's local rotation matrix directly onto spawned object
    // The local transform is at object+0x74:
    //   +0x74: right.x  +0x78: right.y  +0x7C: right.z  [+0x80: pad]
    //   +0x84: up.x     +0x88: up.y     +0x8C: up.z     [+0x90: pad]
    //   +0x94: fwd.x    +0x98: fwd.y    +0x9C: fwd.z    [+0xA0: pad]
    // This avoids euler angle conversion issues entirely.
    if (wreck) {
        // Copy 3 rows of rotation (3 floats each, skip 4th padding float)
        for (int row = 0; row < 3; row++) {
            int off = 0x74 + row * 0x10;
            *(float*)((char*)spawned + off + 0) = *(float*)((char*)wreck + off + 0);
            *(float*)((char*)spawned + off + 4) = *(float*)((char*)wreck + off + 4);
            *(float*)((char*)spawned + off + 8) = *(float*)((char*)wreck + off + 8);
        }
        EMIT_DBG("[bf42-spawn] copied rotation matrix from wreck=%p to spawned=%p\n",
                 wreck, spawned);
    }

    EMIT_DBG("[bf42-spawn] spawned '%s' at (%.1f, %.1f, %.1f) -> %p\n",
             nameStr, pos[0], pos[1], pos[2], spawned);
}

/* ═══════════════════════════════════════════════════════════════════════════
 * Hooked Emitter::handleMessage  (naked; fully replaces the original)
 * ═══════════════════════════════════════════════════════════════════════════ */
#ifdef _WIN32
/* Emitter::handleMessage(TemplateMessage msg, IPlayer*), thiscall, ret 8: the stock code does
 * something only for msg 1 (and only on a server); this one also spawns on msg 0. */
static void BF_THISCALL hooked_handleMessage(uint8_t *em, int msg, void *)
{
    uint8_t *tmpl = *(uint8_t **)(em + OFF_OBJ_TEMPLATE);
    if (!tmpl || !tmpl[OFF_IS_SPAWN_EFFECT]) return;
    if (msg == 0) { emitter_do_spawn(em); return; }
    if (msg == 1 && !*(void **)(em + 0x50)) {
        typedef void (BF_THISCALL *fn_t)(void *);
        reinterpret_cast<fn_t>((*(void ***)em)[VTOFF_ON_PARENTLESS / 4])(em);
    }
}
#else

extern "C" void __attribute__((used, cdecl, naked))
hooked_handleMessage()
{
    __asm__ volatile (
        "push %%ebp\n"
        "mov %%esp, %%ebp\n"
        "push %%edi\n"
        "push %%esi\n"
        "push %%ebx\n"
        "sub $0x14, %%esp\n"

        "mov 0x8(%%ebp), %%esi\n"
        "mov 0xc(%%ebp), %%edi\n"
        "mov 0x4c(%%esi), %%ebx\n"

        "cmpb $0, 0x41a(%%ebx)\n"
        "je .Lexit\n"

        "test %%edi, %%edi\n"
        "jz .Ltype0\n"

        "dec %%edi\n"
        "jnz .Lexit\n"
        "mov 0x50(%%esi), %%edi\n"
        "test %%edi, %%edi\n"
        "jnz .Lexit\n"
        "mov (%%esi), %%eax\n"
        "sub $0xc, %%esp\n"
        "push %%esi\n"
        "call *0x18(%%eax)\n"
        "add $0x10, %%esp\n"
        "jmp .Lexit\n"

        ".Ltype0:\n"
        "sub $0xc, %%esp\n"
        "push %%esi\n"
        "call emitter_do_spawn\n"
        "add $0x10, %%esp\n"

        ".Lexit:\n"
        "lea -0xc(%%ebp), %%esp\n"
        "pop %%ebx\n"
        "pop %%esi\n"
        "pop %%edi\n"
        "pop %%ebp\n"
        "ret\n"
        ::: "memory"
    );
}
#endif

/* ═══════════════════════════════════════════════════════════════════════════
 * Config + patch helpers
 * ═══════════════════════════════════════════════════════════════════════════ */

namespace emitter {

static std::atomic<bool> g_enabled{true};

static bool make_rwx(uintptr_t addr)
{
    return set_prot(addr, 8, PROT_READ | PROT_WRITE | PROT_EXEC) == 0;
}

static bool make_rx(uintptr_t addr)
{
    return set_prot(addr, 8, PROT_READ | PROT_EXEC) == 0;
}

static bool hook_function(uintptr_t target, void* hook, const uint8_t* origBytes,
                          size_t checkLen, const char* label)
{
    if (!make_rwx(target)) {
        gfprintf(stderr, "[emitter] mprotect failed for %s\n", label);
        return false;
    }
    if (memcmp((void*)target, origBytes, checkLen) != 0) {
        gfprintf(stderr, "[emitter] bytes mismatch for %s\n", label);
        make_rx(target);
        return false;
    }
    uint8_t jmp[5];
    jmp[0] = 0xE9;
    int32_t disp = (uintptr_t)hook - (target + 5);
    memcpy(&jmp[1], &disp, 4);
    memcpy((void*)target, jmp, 5);
    make_rx(target);
    gfprintf(stderr, "[emitter] %-40s OK\n", label);
    return true;
}

static bool patch_mDebugNoParticles()
{
    volatile uint8_t* ptr = (volatile uint8_t*)bfaddr::emitter::debugNoParticles;
    *ptr = 0x01;
    gfprintf(stderr, "[emitter] %-40s OK\n", "mDebugNoParticles = 1");
    return true;
}

static bool patch_handleMessage()
{
#ifdef _WIN32
    void *unused = nullptr;
    bool ok = hook::install(bfaddr::emitter::handleMessage, (const void *)&hooked_handleMessage,
                            bfaddr::emitter::kHandleMessageCode, sizeof bfaddr::emitter::kHandleMessageCode, &unused);
    gfprintf(stderr, "[emitter] %-40s %s\n", "Emitter::handleMessage hook", ok ? "OK" : "bytes mismatch");
    return ok;
#else
    const uint8_t orig[] = { 0x55, 0x89, 0xE5, 0x57, 0x56 };
    return hook_function(bfaddr::emitter::handleMessage, (void*)hooked_handleMessage,
                         orig, 5, "Emitter::handleMessage hook");
#endif
}

static bool patch_playEffect()
{
    const uintptr_t addr = bfaddr::emitter::playEffect;
#ifdef _WIN32
    const uint8_t expected[] = { 0x74, 0x08 };   // je: skip the effect on a dedicated server
    const uint8_t nops[]     = { 0xEB, 0x08 };   // jmp: always play it
#else
    const uint8_t expected[] = { 0x0F, 0x85, 0x98, 0x02, 0x00, 0x00 };
    const uint8_t nops[]     = { 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };
#endif

    if (!make_rwx(addr)) return false;
    if (memcmp((void*)addr, expected, sizeof expected) != 0) {
        gfprintf(stderr, "[emitter] playEffect bytes mismatch\n");
        make_rx(addr);
        return false;
    }
    memcpy((void*)addr, nops, sizeof nops);
    make_rx(addr);
    gfprintf(stderr, "[emitter] %-40s OK\n", "playEffect dedi-guard NOP");
    return true;
}

/* Read emitter_enabled / emitter_debug_enabled from the shared config. Reuses
 * the same tiny key=value parser as the other sections. */
static void load_config()
{
    FILE* f = fopen(g_conf_path_shared, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0') continue;
        char* eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char* key = p, *ke = eq - 1;
        while (ke >= key && (*ke == ' ' || *ke == '\t')) *ke-- = '\0';
        char* val = eq + 1;
        while (*val == ' ' || *val == '\t') ++val;
        bool on = (strncmp(val, "true", 4) == 0 || val[0] == '1' ||
                   strncmp(val, "yes", 3) == 0 || strncmp(val, "on", 2) == 0);
        if (strcmp(key, "emitter_enabled") == 0)
            g_enabled.store(on, std::memory_order_relaxed);
        else if (strcmp(key, "emitter_debug_enabled") == 0)
            g_debug.store(on, std::memory_order_relaxed);
    }
    fclose(f);
}

void init()
{
    load_config();

    if (!g_enabled.load(std::memory_order_relaxed)) {
        gfprintf(stderr, "[emitter] emitter_enabled = false -> not installed\n");
        return;
    }

    gfprintf(stderr, "[emitter] BF1942 dedicated-server emitter spawn fix (debug=%s)\n",
             g_debug.load(std::memory_order_relaxed) ? "on" : "off");
    int ok = 0;
    ok += patch_mDebugNoParticles();
    ok += patch_handleMessage();
    ok += patch_playEffect();
    gfprintf(stderr, "[emitter] %d/3 patches applied\n", ok);
}

} // namespace emitter
