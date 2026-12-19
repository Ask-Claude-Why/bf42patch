/*
 * bf42patch — FAST JOIN / LOADING   (definitions)
 *
 * Why joining is slow (all from bf1942_lnxded.static, see addresses.h, joinspeed):
 *   On connect GameServer::processReceivedPackets calls
 *   setConnectionType(id, 0). Type 0 is the modem profile: 4 packets/s of 260
 *   bytes. On top of that ClientConnection::transmitMsgs gives game events at
 *   most 250 bytes per packet. The object database (CreateObject /
 *   CreatePlayer / SetTeam / ... for every object and player, ~1900 events on
 *   Midway with bots) therefore trickles out at ~1 KB/s: 50 s on a bot server.
 *   The client only sends its real connection type after it has the database.
 *
 * Fix (three hooks, main thread only):
 *  A  GameServer::setConnectionType — the connect-time call marks the client
 *     as joining. While joining, every type change (connect, the client's own
 *     ConnectionType events) is remembered as "requested" and the connection
 *     gets the server's max allowed type, then the join rate / packet size.
 *  B  GameServer::handleGameEventManagerEvent — on the client's
 *     DatabaseCompleteAck (event 53) the join is over: the requested type is
 *     applied through the stock setConnectionType, as if the boost never was.
 *  C  GameEventManager::transmit — for a joining client's event manager the
 *     250-byte event budget is replaced by join_event_budget.
 * A join that never completes is ended after 180 s.
 *
 * Windows (BF1942_w32ded.exe): the same three functions (windows/addresses.h, joinspeed), hooked
 * with hook::install; thiscall, the client id is a byte there. The event hook is plain C++ (the
 * Windows function loads its own registers).
 */

#include "joinspeed.h"
#include "addresses.h"
#include "config.h"       // g_conf_path_shared, gprintf, gfprintf, g_log_enabled

#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include "engine.h"       // BF_THISCALL
#ifdef _WIN32
#  include "hook.h"
#else
#  include <sys/mman.h>
#  include <unistd.h>
#endif

namespace joinspeed {

#define LOG(...) do { if (::g_log_enabled.load(std::memory_order_relaxed)) { \
    ::gprintf(__VA_ARGS__); fflush(stdout); } } while (0)

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
static std::atomic<bool> g_enabled{true};
static std::atomic<int>  g_hz{60};
static std::atomic<int>  g_bytes{1400};
static std::atomic<int>  g_budget{1300};

static constexpr int    kMaxClients   = 256;
static constexpr double kJoinTimeoutS = 180.0;

namespace J = bfaddr::joinspeed;

#ifndef _WIN32
// ---------------------------------------------------------------------------
// Trampoline hook (5-byte JMP; the original 5 bytes are run from a trampoline)
// ---------------------------------------------------------------------------
struct Hook {
    uintptr_t target;
    uint8_t   saved[5];
    uint8_t   trampoline[16];
};

static bool install_hook(uintptr_t target, void *detour, Hook &h, const char *name)
{
    static const uint8_t expect[5] = { 0x55, 0x89, 0xe5, 0x57, 0x56 };   // push ebp; mov ebp,esp; push edi; push esi
    h.target = target;
    if (memcmp((void *)target, expect, 5) != 0) {
        gfprintf(stderr, "[joinspeed] %s @ 0x%08" PRIxPTR ": unexpected prologue, NOT hooked\n", name, target);
        return false;
    }
    long pg = getpagesize();
    uintptr_t page = target & ~(uintptr_t)(pg - 1);
    if (mprotect((void *)page, (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        perror("[joinspeed] mprotect target"); return false;
    }
    memcpy(h.saved, (void *)target, 5);
    memcpy(h.trampoline, h.saved, 5);
    uint8_t *jmp = h.trampoline + 5;
    jmp[0] = 0xE9;
    int32_t rel = (int32_t)((target + 5) - (uintptr_t)(jmp + 5));
    memcpy(jmp + 1, &rel, 4);
    uintptr_t tp = (uintptr_t)h.trampoline & ~(uintptr_t)(pg - 1);
    mprotect((void *)tp, (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC);

    uint8_t patch[5];
    patch[0] = 0xE9;
    int32_t fwd = (int32_t)((uintptr_t)detour - (target + 5));
    memcpy(patch + 1, &fwd, 4);
    memcpy((void *)target, patch, 5);
    return true;
}

static Hook g_hook_setct, g_hook_event, g_hook_gem;
#endif

// ---------------------------------------------------------------------------
// State
// ---------------------------------------------------------------------------
struct Joining {
    bool   active;
    int    requested;      // last type the game asked for while joining
    void  *gem;            // this client's GameEventManager
    double t0;             // connect time (wall clock)
};
static Joining g_join[kMaxClients];
static int     g_num_joining = 0;
static void   *g_gs = nullptr;      // GameServer*

static double now_s()
{
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

typedef char  (BF_THISCALL *fn_setct_t)(void *gs, int id, int type);
typedef int   (BF_THISCALL *fn_gem_t)(void *gem, void *bs, void *status, unsigned budget);
typedef uint8_t *(BF_THISCALL *fn_getclient_t)(void *gs, int id);

static fn_setct_t g_orig_setct;
static fn_gem_t   g_orig_gem;

static inline uint8_t *client_of(void *gs, int id)
{
    return reinterpret_cast<fn_getclient_t>(J::getClient)(gs, id);
}

// Apply the join profile on top of the type the stock code just set.
static void apply_join_profile(void *gs, int id)
{
    uint8_t *cc = client_of(gs, id);
    if (!cc) return;
    int hz = g_hz.load(), by = g_bytes.load();
    if (hz > 0) *(int *)(cc + 0x0c) = hz;
    if (by > 0) *(int *)(cc + 0x10) = by;
    g_join[id].gem = *(void **)(cc + 0x20);
}

static void end_join(void *gs, int id, const char *why)
{
    Joining &j = g_join[id];
    if (!j.active) return;
    j.active = false;
    j.gem = nullptr;
    if (g_num_joining > 0) --g_num_joining;
    int req = j.requested;
    g_orig_setct(gs, id, req);           // stock path: table values, max-allowed clamp
    uint8_t *cc = client_of(gs, id);
    LOG("[joinspeed] client %d %s after %.2f s -> back to stock: connection type %d (%d Hz, %d bytes) "
        "until the client sends its own type\n",
        id, why, now_s() - j.t0, req, cc ? *(int *)(cc + 0x0c) : -1, cc ? *(int *)(cc + 0x10) : -1);
}

// --- Hook A: GameServer::setConnectionType(this, id, type) ------------------
static char BF_THISCALL detour_setct(void *gs, int id, int type)
{
#ifdef _WIN32
    id &= 0xff;                           // a byte on Windows
#endif
    g_gs = gs;
    if (id < 0 || id >= kMaxClients)
        return g_orig_setct(gs, id, type);

    uintptr_t ra = (uintptr_t)__builtin_return_address(0);
    Joining &j = g_join[id];

    if (ra == J::connectRetAddr) {
        // A new connection on this id: start (or restart) the join.
        if (j.active && g_num_joining > 0) --g_num_joining;
        j = Joining{};
        j.requested = type;
        if (!g_enabled.load()) return g_orig_setct(gs, id, type);
        j.active = true;
        j.t0 = now_s();
        ++g_num_joining;
        int maxt = *(int *)((uint8_t *)gs + J::gsMaxTypeOff);
        char r = g_orig_setct(gs, id, maxt);
        apply_join_profile(gs, id);
        uint8_t *cc = client_of(gs, id);
        LOG("[joinspeed] client %d connecting -> join profile: type %d, %d Hz, %d bytes, event budget %d\n",
            id, maxt, cc ? *(int *)(cc + 0x0c) : -1, cc ? *(int *)(cc + 0x10) : -1, g_budget.load());
        return r;
    }

    if (j.active) {
        // The client (or the server) changes the type while still joining:
        // remember it for later and keep the join profile.
        j.requested = type;
        if (now_s() - j.t0 > kJoinTimeoutS || !g_enabled.load()) {
            end_join(gs, id, "join boost ended (timeout/disabled)");
            return 1;
        }
        int maxt = *(int *)((uint8_t *)gs + J::gsMaxTypeOff);
        char r = g_orig_setct(gs, id, maxt);
        apply_join_profile(gs, id);
        LOG("[joinspeed] client %d asked for connection type %d while joining (applied after loading)\n", id, type);
        return r;
    }
    char r = g_orig_setct(gs, id, type);
    uint8_t *cc = client_of(gs, id);
    LOG("[joinspeed] client %d set connection type %d (in game) -> type %d, %d Hz, %d bytes\n",
        id, type, cc ? *(int *)(cc + J::ccTypeOff) : -1, cc ? *(int *)(cc + 0x0c) : -1, cc ? *(int *)(cc + 0x10) : -1);
    return r;
}

// --- Hook B: GameServer::handleGameEventManagerEvent(this, id, event) -------
#ifdef _WIN32
typedef char (BF_THISCALL *fn_event_t)(void *gs, int id, int *ev);
typedef int (BF_THISCALL *fn_gettype_t)(int *ev);
static fn_event_t g_orig_event;
static char BF_THISCALL detour_event(void *gs, int id, int *ev)
{
    g_gs = gs;
    // the type is read before: the original may hand the event on
    bool done = g_num_joining > 0 && id >= 0 && id < kMaxClients && g_join[id].active && ev &&
                reinterpret_cast<fn_gettype_t>((*(void ***)ev)[0])(ev) == 53;   // DatabaseCompleteAck
    char r = g_orig_event(gs, id, ev);
    if (done) end_join(gs, id, "loaded map + database");
    return r;
}
#else
// The game's code for this function does NOT load %ebx before its switch: some
// cases (CreatePlayer) use %ebx as the event pointer, relying on the caller
// (processReceivedPackets) having it in %ebx. A C++ detour built with -fPIC
// uses %ebx as its GOT pointer, so the original must be called from asm with
// the caller's %ebx intact. The check runs afterwards, in C.
extern "C" __attribute__((visibility("hidden"))) void *joinspeed_orig_event;   // = g_hook_event.trampoline
extern "C" __attribute__((visibility("hidden"))) void  joinspeed_post_event(void *gs, int id, int *ev);
void *joinspeed_orig_event = nullptr;

extern "C" void joinspeed_post_event(void *gs, int id, int *ev)
{
    g_gs = gs;
    if (g_num_joining > 0 && id >= 0 && id < kMaxClients && g_join[id].active && ev) {
        int type = reinterpret_cast<int (*)(int *)>((*(int **)ev)[0])(ev);
        if (type == 53)                                   // DatabaseCompleteAck
            end_join(gs, id, "loaded map + database");
    }
}

extern "C" __attribute__((visibility("hidden"))) char joinspeed_event_thunk();
__asm__(
    ".pushsection .text\n"
    ".globl joinspeed_event_thunk\n"
    ".hidden joinspeed_event_thunk\n"
    ".type joinspeed_event_thunk, @function\n"
    "joinspeed_event_thunk:\n"
    "    push %ebx\n"                       // [esp+8]=gs [esp+12]=id [esp+16]=ev
    "    pushl 16(%esp)\n"                  // ev
    "    pushl 16(%esp)\n"                  // id
    "    pushl 16(%esp)\n"                  // gs
    "    call *joinspeed_orig_event\n"      // original, caller's %ebx intact
    "    add $12, %esp\n"
    "    pop %ebx\n"
    "    push %eax\n"                       // keep the result; [esp+8]=gs ...
    "    pushl 16(%esp)\n"
    "    pushl 16(%esp)\n"
    "    pushl 16(%esp)\n"
    "    call joinspeed_post_event\n"
    "    add $12, %esp\n"
    "    pop %eax\n"
    "    ret\n"
    ".size joinspeed_event_thunk, .-joinspeed_event_thunk\n"
    ".popsection\n"
);
#endif

// --- Hook C: GameEventManager::transmit(this, bs, status, budget) -----------
static int BF_THISCALL detour_gem(void *gem, void *bs, void *status, unsigned budget)
{
    if (g_num_joining > 0 && budget != 0) {
        int nb = g_budget.load();
        if (nb > 0) {
            double now = -1.0;
            for (int i = 0; i < kMaxClients; ++i) {
                Joining &j = g_join[i];
                if (!j.active || j.gem != gem) continue;
                if (now < 0) now = now_s();
                if (now - j.t0 > kJoinTimeoutS) {           // stuck join: hand back to stock
                    if (g_gs) end_join(g_gs, i, "join boost ended (timeout)");
                    break;
                }
                budget = (unsigned)nb;
                break;
            }
        }
    }
    return g_orig_gem(gem, bs, status, budget);
}

// ---------------------------------------------------------------------------
// Config + init
// ---------------------------------------------------------------------------
void reload()
{
    FILE *f = fopen(g_conf_path_shared, "r");
    if (!f) return;
    bool en = g_enabled.load();
    int hz = g_hz.load(), by = g_bytes.load(), bu = g_budget.load();
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = p, *v = eq + 1;
        char *ke = k + strlen(k);
        while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = '\0';
        while (*v == ' ' || *v == '\t') ++v;
        char *ve = v;
        while (*ve && *ve != ' ' && *ve != '\t' && *ve != '#' && *ve != '\n' && *ve != '\r') ++ve;
        *ve = '\0';
        char *end = nullptr;
        if (strcmp(k, "join_boost_enabled") == 0) en = (strcmp(v, "true") == 0 || strcmp(v, "1") == 0);
        else if (strcmp(k, "join_hz") == 0) {
            long x = strtol(v, &end, 10);
            if (end != v && x >= 0 && x <= 1000) hz = (int)x;
            else gfprintf(stderr, "[joinspeed] join_hz='%s' invalid (0-1000), ignoring\n", v);
        } else if (strcmp(k, "join_packet_bytes") == 0) {
            long x = strtol(v, &end, 10);
            if (end != v && (x == 0 || (x >= 64 && x <= 16384))) by = (int)x;
            else gfprintf(stderr, "[joinspeed] join_packet_bytes='%s' invalid (0 or 64-16384), ignoring\n", v);
        } else if (strcmp(k, "join_event_budget") == 0) {
            long x = strtol(v, &end, 10);
            if (end != v && x >= 0 && x <= 16384) bu = (int)x;
            else gfprintf(stderr, "[joinspeed] join_event_budget='%s' invalid (0-16384), ignoring\n", v);
        }
    }
    fclose(f);
    bool changed = en != g_enabled.load() || hz != g_hz.load() || by != g_bytes.load() || bu != g_budget.load();
    g_enabled.store(en); g_hz.store(hz); g_bytes.store(by); g_budget.store(bu);
    static bool s_first = true;
    if (changed || s_first)
        gprintf("[joinspeed] join_boost_enabled = %s | join_hz = %d | join_packet_bytes = %d | join_event_budget = %d\n",
                en ? "true" : "false", hz, by, bu);
    s_first = false;
}

void init()
{
    gprintf("[joinspeed] Fast join / loading\n");
    reload();

#ifdef _WIN32
    void *o = nullptr;
    bool a = hook::install(J::setConnectionType, (const void *)&detour_setct, J::kSetCtCode, sizeof J::kSetCtCode, &o);
    if (a) g_orig_setct = reinterpret_cast<fn_setct_t>(o);
    bool b = a && hook::install(J::handleGameEvent, (const void *)&detour_event, J::kEventCode, sizeof J::kEventCode, &o);
    if (b) g_orig_event = reinterpret_cast<fn_event_t>(o);
    bool c = b && hook::install(J::gemTransmit, (const void *)&detour_gem, J::kGemCode, sizeof J::kGemCode, &o);
    if (c) g_orig_gem = reinterpret_cast<fn_gem_t>(o);
#else
    g_orig_setct = reinterpret_cast<fn_setct_t>(g_hook_setct.trampoline);
    joinspeed_orig_event = (void *)g_hook_event.trampoline;
    g_orig_gem   = reinterpret_cast<fn_gem_t>(g_hook_gem.trampoline);

    bool a = install_hook(J::setConnectionType, (void *)detour_setct, g_hook_setct, "setConnectionType");
    bool b = a && install_hook(J::handleGameEvent, (void *)joinspeed_event_thunk, g_hook_event, "handleGameEventManagerEvent");
    bool c = b && install_hook(J::gemTransmit, (void *)detour_gem, g_hook_gem, "GameEventManager::transmit");
#endif
    if (!b) g_enabled.store(false);   // without the DatabaseCompleteAck hook a join would never end early
    gprintf("[joinspeed] hooks: setConnectionType %s | handleGameEventManagerEvent %s | GameEventManager::transmit %s\n",
            a ? "OK" : "FAILED", b ? "OK" : "FAILED", c ? "OK" : "FAILED");
}

} // namespace joinspeed
