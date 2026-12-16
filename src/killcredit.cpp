/*
 * bf42patch — VEHICLE KILL CREDIT   (definitions)
 *
 * How the game credits "environment" deaths (all confirmed in Ghidra):
 *   GameServer::giveDamage(obj, dmg, attackerId = -1, ...) — used for falls,
 *   crashes, water, burning, and for killing the occupants of a destroyed
 *   vehicle (damageAllAttachedSoldiers) — replaces -1 with the target Armor's
 *   getLastHitPlayer(). A hit sets that mark with a 2 s timer. Armor::update
 *   counts it down always for vehicles, but for a soldier ONLY while he is on
 *   the ground, so a soldier keeps his mark for the whole fall.
 *
 * Why the kill is lost: your bullets mark the PLANE's armor (gone after 2 s)
 * and never the pilot's.
 *
 * Fix:
 *  Hook 11 _giveDamage (0x0814b870) — where damage is applied. Player
 *    bullet/shell hits are queued and applied by gameStatusPlaying with a
 *    DIRECT call here (they never pass giveDamage). After a player hit on a
 *    vehicle or a soldier inside one (and the armor accepted it): remember
 *    {attacker, damage type, canTK, time} for that vehicle root.
 *  Hook 9  giveDamage — environment damage (attacker -1) enters here.
 *    Before such a call on a shot vehicle / occupant: if the hit is
 *    younger than vehicle_kill_credit_s and the target armor has no mark of
 *    its own, put the remembered one on it — the engine then credits the
 *    shooter with its normal kill / teamkill rules.
 *  Hook 10 BFSoldier::setExitedFromVehicle(soldier, vehicleRoot) — called by
 *    PlayerControlObject::exit() on every bail-out (GameServer::exitVehicle ->
 *    PCO vfunc +0x24). If the vehicle was hit within the window, the soldier
 *    gets the mark at once, and is remembered so the mark is re-applied right
 *    before any later attacker -1 (fall) damage within the window — so the
 *    credit does not depend on the engine's own 2 s mark timer.
 *    (exitPlayer, used before, is NOT on the bail-out path.)
 * A mark the victim already has is never overwritten (a later real hit wins).
 * Hits from the vehicle's own team are ignored unless _teamkills=true.
 *
 * Everything runs on the game's main thread (damage + seat changes), so the
 * hit table needs no lock.
 */

#include "killcredit.h"
#include "addresses.h"
#include "config.h"       // g_conf_path_shared, gprintf, gfprintf, g_log_enabled

#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <unistd.h>       // getpagesize
#include <sys/mman.h>     // mprotect

namespace killcredit {

#define LOG(...) do { if (::g_log_enabled.load(std::memory_order_relaxed)) { \
    ::gprintf(__VA_ARGS__); fflush(stdout); } } while (0)

// ---------------------------------------------------------------------------
// Engine helpers
// ---------------------------------------------------------------------------
typedef int *(*getBFPlayer_t)(int *);

static inline double world_time()  { return *(double *)bfaddr::latency::worldTime; }
static inline int    cid_pco()     { return *(int *)bfaddr::latency::cidPco; }
static inline int    cid_soldier() { return *(int *)bfaddr::latency::cidSoldier; }

// CID of an object: template (obj+0x4c) -> getClassID (vtable slot 3).
static int object_cid(int *obj)
{
    if (!obj) return 0;
    int *tmpl = *(int **)((uint8_t *)obj + 0x4c);
    if (!tmpl) return 0;
    int *tvt = *(int **)tmpl;
    if (!tvt) return 0;
    return reinterpret_cast<int (*)(int *)>(tvt[3])(tmpl);
}

// Root of a composite, the way the engine does it: QueryInterface
// (IID_ICompositeObject) then getRootParent.
static int *root_of(int *obj)
{
    if (!obj) return nullptr;
    typedef int *(*qi_t)(int *, int);
    int *comp = reinterpret_cast<qi_t>((*(int **)obj)[2])
                    (obj, *(int *)bfaddr::latency::iidComposite);
    if (!comp) return obj;
    int *root = reinterpret_cast<int *(*)(int *)>(bfaddr::latency::getRootParent)(comp);
    return root ? root : obj;
}

// ---------------------------------------------------------------------------
// Trampoline installer (5-byte JMP over a clean prologue boundary)
// ---------------------------------------------------------------------------
struct Hook {
    uintptr_t target;
    uint8_t   saved[5];
    uint8_t   trampoline[10];
};

static bool install_hook(uintptr_t target, void *detour, Hook &h)
{
    h.target = target;
    uintptr_t page = target & ~(uintptr_t)(getpagesize() - 1);
    if (mprotect((void *)page, (size_t)getpagesize() * 2,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        perror("[killcredit] mprotect target"); return false;
    }
    memcpy(h.saved,      (void *)target, 5);
    memcpy(h.trampoline, h.saved,        5);
    uint8_t *jmp = h.trampoline + 5;
    jmp[0] = 0xE9;
    int32_t rel = (int32_t)((target + 5) - (uintptr_t)(jmp + 5));
    memcpy(jmp + 1, &rel, 4);

    uintptr_t tp = (uintptr_t)h.trampoline & ~(uintptr_t)(getpagesize() - 1);
    mprotect((void *)tp, (size_t)getpagesize() * 2, PROT_READ | PROT_WRITE | PROT_EXEC);

    uint8_t patch[5];
    patch[0] = 0xE9;
    int32_t fwd = (int32_t)((uintptr_t)detour - (target + 5));
    memcpy(patch + 1, &fwd, 4);
    memcpy((void *)target, patch, 5);
    return true;
}

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
struct VehHit { int attacker; int dmg_type; char can_tk; double t; };
static std::unordered_map<uintptr_t, VehHit> g_vhits;    // main thread only
static std::atomic<float> g_kc_window{10.0f};             // seconds, 0 = off
static std::atomic<bool>  g_kc_teamkills{false};

struct Bailout { VehHit hit; uintptr_t root; double exit_t; };
static std::unordered_map<uintptr_t, Bailout> g_bailouts;  // soldier -> bail-out

static Hook g_hook_give;
static Hook g_hook_give2;
static Hook g_hook_exit;

// Armor component: first armor walking up from obj, exactly like _giveDamage.
static int *find_armor(int *obj)
{
    typedef int *(*qi_t)(int *, int);
    // getComponent(this, componentId, interfaceId) — the engine always passes
    // 0xc4a4 twice (see _giveDamage @0x0814b8bb). Passing only one left the
    // third argument as stack garbage and the lookup always failed.
    typedef int *(*getc_t)(int *, int, int);
    if (!obj) return nullptr;
    int iid  = *(int *)bfaddr::latency::iidComposite;
    int *comp = reinterpret_cast<qi_t>((*(int **)obj)[2])(obj, iid);
    for (int i = 0; i < 32 && comp; ++i) {
        int *arm = reinterpret_cast<getc_t>((*(int **)comp)[0x28 / 4])
                       (comp, bfaddr::killcredit::armorCompId, bfaddr::killcredit::armorCompId);
        if (arm) return arm;
        int *par = *(int **)((uint8_t *)comp + 0x50);
        comp = par ? reinterpret_cast<qi_t>((*(int **)par)[2])(par, iid) : nullptr;
    }
    return nullptr;
}

static inline int  arm_get_player(int *a){ return reinterpret_cast<int (*)(int *)>((*(int **)a)[0x78/4])(a); }
static inline int  arm_get_dtype (int *a){ return reinterpret_cast<int (*)(int *)>((*(int **)a)[0x88/4])(a); }
static inline char arm_get_cantk (int *a){ return reinterpret_cast<char(*)(int *)>((*(int **)a)[0x80/4])(a); }
static inline void arm_mark(int *a, const VehHit &h)
{
    reinterpret_cast<void (*)(int *, int)>((*(int **)a)[0x74/4])(a, h.attacker);
    reinterpret_cast<void (*)(int *, int)>((*(int **)a)[0x84/4])(a, h.dmg_type);
    reinterpret_cast<void (*)(int *, int)>((*(int **)a)[0x7c/4])(a, (int)(unsigned char)h.can_tk);
}

static int team_of_iplayer(int *iplayer)
{
    if (!iplayer) return -1;
    auto getBFPlayer = reinterpret_cast<getBFPlayer_t>(bfaddr::latency::getBFPlayer);
    int *bfp = getBFPlayer(iplayer);
    return bfp ? *(int *)((uint8_t *)bfp + 0x7c) : -1;
}
static int team_of_player_id(int id)
{
    int *mgr = *(int **)bfaddr::latency::playerManager;
    if (!mgr || id < 0) return -1;
    typedef int *(*vfn_t)(int *, int, int, int);
    return team_of_iplayer(reinterpret_cast<vfn_t>((*(int **)mgr)[6])(mgr, id, 0, 0));
}

// Fresh remembered hit for this vehicle root, or nullptr.
static const VehHit *fresh_hit(int *root)
{
    float win = g_kc_window.load(std::memory_order_relaxed);
    if (!(win > 0.0f) || !root) return nullptr;
    auto it = g_vhits.find((uintptr_t)root);
    if (it == g_vhits.end()) return nullptr;
    double age = world_time() - it->second.t;
    if (age < 0.0 || age > (double)win) { g_vhits.erase(it); return nullptr; }
    return &it->second;
}

// Root counts as a vehicle when it is not a soldier (vehicle roots are
// PlayerControlObjects; on-foot soldiers are their own root).
static inline int *vehicle_root_of(int *obj)
{
    int *root = root_of(obj);
    if (!root || object_cid(root) == cid_soldier()) return nullptr;
    return root;
}

// Throttled diagnostics, tag [killcredit-dbg] (mute it separately with log_mute).
static double g_dbg_last = -1e9;
#define DBGLOG(...) do { double _n = world_time(); \
    if (_n - g_dbg_last >= 1.0 || _n < g_dbg_last) { g_dbg_last = _n; LOG(__VA_ARGS__); } } while (0)

// Depth of giveDamage calls that came in with attacker -1 (environment). The
// engine resolves -1 to the armor's mark before calling _giveDamage; those
// resolved calls must not refresh the remembered hit, or a burning plane
// would keep it alive forever.
static int g_env_depth = 0;

// --- Hook 9: GameServer::giveDamage -----------------------------------------
// Environment / fall / crash / destroyed-vehicle-occupant damage (attacker -1)
// enters here. Put the remembered shooter on the target armor first.
typedef char (*fn_give_t)(void *, int *, float, int, int, int,
                          float, float, float, int, int, int);
static fn_give_t g_orig_give;

static char detour_give(void *gs, int *obj, float dmg, int attacker, int p5,
                        int dtype, float x, float y, float z,
                        int p10, int p11, int p12)
{
    if (attacker != -1 || !obj || !(g_kc_window.load(std::memory_order_relaxed) > 0.0f))
        return g_orig_give(gs, obj, dmg, attacker, p5, dtype, x, y, z, p10, p11, p12);

    int *vroot = vehicle_root_of(obj);
    if (vroot) {
        // Vehicle itself, or a soldier still inside it.
        if (const VehHit *h = fresh_hit(vroot)) {
            int *arm = find_armor(obj);
            if (arm && arm_get_player(arm) == -1) {
                arm_mark(arm, *h);
                LOG("[killcredit] env damage %.1f on %p (veh %p) -> credited to player %d\n",
                    (double)dmg, obj, vroot, h->attacker);
            }
        }
    } else if (!g_bailouts.empty()) {
        // A soldier on foot who bailed out of a recently shot vehicle.
        int *sol = root_of(obj);
        auto it = g_bailouts.find((uintptr_t)sol);
        if (it != g_bailouts.end()) {
            double age = world_time() - it->second.exit_t;
            if (age < 0.0 || age > (double)g_kc_window.load(std::memory_order_relaxed)) {
                g_bailouts.erase(it);
            } else {
                int *arm = find_armor(obj);
                if (arm && arm_get_player(arm) == -1) {
                    arm_mark(arm, it->second.hit);
                    LOG("[killcredit] fall/env damage %.1f on bailed-out soldier %p "
                        "(%.1fs after exit) -> credited to player %d\n",
                        (double)dmg, sol, age, it->second.hit.attacker);
                }
            }
        }
    }

    ++g_env_depth;
    char ret = g_orig_give(gs, obj, dmg, attacker, p5, dtype, x, y, z, p10, p11, p12);
    --g_env_depth;
    return ret;
}

// --- Hook 11: GameServer::_giveDamage ---------------------------------------
// Where damage is actually applied. Player bullet/shell hits are queued and
// applied by gameStatusPlaying with a DIRECT call to this function — they
// never pass through giveDamage — so the hit must be remembered here.
typedef void (*fn_give2_t)(void *, int *, float, int, int, int,
                           float, float, float, int, int, int, int);
static fn_give2_t g_orig_give2;

static void detour_give2(void *gs, int *obj, float dmg, int attacker, int p5,
                         int dtype, float x, float y, float z,
                         int p10, int p11, int p12, int p13)
{
    g_orig_give2(gs, obj, dmg, attacker, p5, dtype, x, y, z, p10, p11, p12, p13);

    if (attacker == -1 || g_env_depth > 0 || !obj ||
        !(g_kc_window.load(std::memory_order_relaxed) > 0.0f)) return;

    int *vroot = vehicle_root_of(obj);
    if (!vroot) return;                                   // not inside a vehicle

    // No armor = props / static objects (the engine ignores those hits too).
    int *arm = find_armor(obj);
    if (!arm) {
        if (object_cid(vroot) == cid_pco())
            DBGLOG("[killcredit-dbg] hit on vehicle %p by %d: no armor found\n", vroot, attacker);
        return;
    }
    int marked = arm_get_player(arm);
    if (marked != attacker) {
        DBGLOG("[killcredit-dbg] hit on veh %p by %d: armor mark is %d (hit not accepted)\n",
               vroot, attacker, marked);
        return;
    }

    if (!g_kc_teamkills.load(std::memory_order_relaxed)) {
        int *seat_player = *(int **)((uint8_t *)vroot + 0x124);
        int  vt = team_of_iplayer(seat_player);
        if (vt != -1 && vt == team_of_player_id(attacker)) {
            DBGLOG("[killcredit] vehicle %p hit by player %d ignored (same team)\n",
                   vroot, attacker);
            return;
        }
    }

    if (g_vhits.size() > 512) g_vhits.clear();           // bound; entries are short-lived
    double now = world_time();
    auto it = g_vhits.find((uintptr_t)vroot);
    bool news = (it == g_vhits.end() || it->second.attacker != attacker ||
                 now - it->second.t > 1.0);
    g_vhits[(uintptr_t)vroot] = { attacker, arm_get_dtype(arm), arm_get_cantk(arm), now };
    if (news)
        LOG("[killcredit] vehicle %p hit by player %d (dmg %.1f) -> remembered\n",
            vroot, attacker, (double)dmg);
}

// BFSoldier::setExitedFromVehicle(this = soldier, IObject *vehicleRoot)
typedef void (*fn_exit_t)(int *, int *);
static fn_exit_t g_orig_exit;

static void detour_exit(int *soldier, int *vehicle)
{
    g_orig_exit(soldier, vehicle);

    if (!soldier || !vehicle || !(g_kc_window.load(std::memory_order_relaxed) > 0.0f)) return;
    int *root = root_of(vehicle);
    const VehHit *h = fresh_hit(root);
    if (!h) return;

    if (g_bailouts.size() > 256) g_bailouts.clear();
    g_bailouts[(uintptr_t)soldier] = { *h, (uintptr_t)root, world_time() };

    int *arm = find_armor(soldier);               // his own armor component
    bool marked = false;
    if (arm && object_cid(*(int **)((uint8_t *)arm + 0x34)) == cid_soldier() &&
        arm_get_player(arm) == -1) {
        arm_mark(arm, *h);
        marked = true;
    }
    LOG("[killcredit] bail-out: soldier %p left veh %p %.1fs after hit by player %d%s\n",
        soldier, root, world_time() - h->t, h->attacker,
        marked ? " -> marked" : " (already has own mark)");
}

// ---------------------------------------------------------------------------
// Config + init
// ---------------------------------------------------------------------------
void reload()
{
    FILE *f = fopen(g_conf_path_shared, "r");
    if (!f) return;
    float win = g_kc_window.load();
    bool  tk  = g_kc_teamkills.load();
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
        char *ve = v + strlen(v);
        while (ve > v && (ve[-1] == '\n' || ve[-1] == '\r' || ve[-1] == ' ' || ve[-1] == '\t')) *--ve = '\0';

        if (strcmp(k, "vehicle_kill_credit_s") == 0) {
            char *end = nullptr;
            float x = strtof(v, &end);
            if (end != v && x >= 0.0f && x <= 600.0f) win = x;
            else gfprintf(stderr, "[killcredit] vehicle_kill_credit_s='%s' invalid (0-600), ignoring\n", v);
        }
        else if (strcmp(k, "vehicle_kill_credit_teamkills") == 0) tk = (strcmp(v, "true") == 0);
    }
    fclose(f);

    bool changed = (win != g_kc_window.load()) || (tk != g_kc_teamkills.load());
    g_kc_window.store(win);
    g_kc_teamkills.store(tk);
    static bool s_first = true;
    if (changed || s_first)
        gprintf("[killcredit] vehicle_kill_credit_s = %.1f%s | teamkills = %s\n",
                win, win > 0.0f ? "" : " (off)", tk ? "true" : "false");
    s_first = false;
}

void init()
{
    gprintf("[killcredit] Vehicle kill credit\n");
    reload();

    // Hook 9: giveDamage (record vehicle hits / credit environment deaths)
    g_orig_give = reinterpret_cast<fn_give_t>(g_hook_give.trampoline);
    if (install_hook(bfaddr::killcredit::giveDamage,
                     reinterpret_cast<void *>(detour_give), g_hook_give))
        gprintf("[killcredit] Hook 9  (giveDamage)                OK @ 0x%08" PRIxPTR "\n",
                bfaddr::killcredit::giveDamage);

    // Hook 11: _giveDamage (where queued player hits are applied)
    g_orig_give2 = reinterpret_cast<fn_give2_t>(g_hook_give2.trampoline);
    if (install_hook(bfaddr::killcredit::giveDamageImpl,
                     reinterpret_cast<void *>(detour_give2), g_hook_give2))
        gprintf("[killcredit] Hook 11 (_giveDamage)               OK @ 0x%08" PRIxPTR "\n",
                bfaddr::killcredit::giveDamageImpl);

    // Hook 10: BFSoldier::setExitedFromVehicle (bail-out)
    g_orig_exit = reinterpret_cast<fn_exit_t>(g_hook_exit.trampoline);
    if (install_hook(bfaddr::killcredit::soldierExited,
                     reinterpret_cast<void *>(detour_exit), g_hook_exit))
        gprintf("[killcredit] Hook 10 (setExitedFromVehicle)      OK @ 0x%08" PRIxPTR "\n",
                bfaddr::killcredit::soldierExited);
}

} // namespace killcredit
