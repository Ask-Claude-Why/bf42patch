/*
 * bf42patch — MOBILE / VEHICLE PING COMPENSATION  (definitions)
 *
 * Records the positions of vehicles and soldiers and rewinds the target of a
 * shot to where the shooter saw it (ping + latency). Also runs the shared
 * config watcher (see latency.h).
 */

#include "latency.h"
#include "addresses.h"
#include "engine.h"       // BF_THISCALL
#include "hook.h"         // hook::install (Windows)
#include "platform_features.h"
#include "util.h"         // set_prot
#include "config.h"       // g_conf_path_shared, read_logging_flag, gprintf, gfprintf
#include "playerinfo.h"   // playerinfo::lookup
#include "net.h"          // net::reload            — driven by the shared config watcher
#include "chat.h"         // chat::reload — ditto
#if BF_HAVE_SPECTATOR
#include "spectator.h"    // bf_patch::getLatency   — per-player compensation latency
#endif
#include "killcredit.h"   // killcredit::reload     — driven by the shared config watcher
#include "joinspeed.h"    // joinspeed::reload      — ditto
#include "aifix.h"        // aifix::reload          — ditto
#include "mapvote.h"      // mapvote::reload        — ditto
#include "plusver.h"      // plusver::reload_kick   — ditto

#include <atomic>
#include <cinttypes>   // PRIxPTR
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <vector>
#ifndef _WIN32
#include <unistd.h>       // getpagesize
#include <sys/mman.h>     // mprotect, PROT_*
#include <sys/stat.h>     // struct stat — config watcher mtime poll
#endif

namespace latency {


// hook_mobile_latency.cpp
//
// Adds ping compensation to mobile objects (vehicles, PCOs) in BF1942,
// mirroring BFSoldier::getLatencyPosition / BFSoldier::handleUpdate exactly.
//
// How BFSoldier does it (confirmed from Ghidra):
//
//   handleUpdate() @ 0x08271e30:
//     ring[write_idx] = getAbsoluteTransform()->pos  (node+0x30/34/38)
//     write_idx = (write_idx + 1) & 0xf
//
//   getLatencyPosition() @ 0x08271c00:
//     dt      = 1.0 / g_simulationFps
//     ping_s  = clamp(player->ping_ms / 1000.0, 0, MAX_PING_S)
//     modf((ping_s + latency) / dt) -> integer_frames, frac
//     blend   = 1.0 - frac
//     slot_b  = (write_idx - 1 - frames) & 0xf   (older)
//     slot_a  = (slot_b   - 1)           & 0xf   (even older)
//     result  = ring[slot_a] + (ring[slot_b] - ring[slot_a]) * blend
//
//   checkObjectVsObject() @ 0x08257030:
//     if victim == BFSoldier:
//       save node+0x30/34/38
//       node+0x30/34/38 = getLatencyPosition(victim, shooter_player)
//       run hit-test
//       restore node+0x30/34/38
//     else (mobile, no compensation currently):
//       run hit-test with current position  <-- we fix this
//
// Confirmed addresses (from Ghidra disassembly):
//   0x08271c00  BFSoldier::getLatencyPosition
//   0x08271e30  BFSoldier::handleUpdate  (ring buffer writer)
//   0x08257030  PointResponsePhysics::checkObjectVsObject
//   0x08147580  performMobileCollisionUpdate  (our position recorder hook)
//   0x0872ede4  BFSoldierTemplate::latency  (float)
//   0x08716b5c  g_simulationFps             (float, = 30.0)
//   0x086c4f74  max ping cap               (float, in seconds)
//   0x086b1cf8  playerManager              (ptr)
//   0x087435a0  _mWorldTime                (double)
//   0x08052ac0  getBFPlayer(IPlayer*)      (returns BFPlayer*)
//   0x086c2b88  CID_BFSoldierTemplate      (int)
//   0x086d3c44  CID_PlayerControlObjectTemplate (int)  <- PCO = vehicle (was wrongly 0x086c2b90 = CID_ProjectileTemplate)
//
// Build:
//   g++ -std=c++17 -O2 -fPIC -shared -m32 \
//       -o hook_mobile_latency.so hook_mobile_latency.cpp -ldl -lpthread


// ---------------------------------------------------------------------------
// Hot-path config atomics — read on every hook call, zero mutex cost
// ---------------------------------------------------------------------------
static std::atomic<bool>  g_compensation_enabled{true};
static std::atomic<float> g_latency_value{0.100f};
static std::atomic<bool>  g_latency_override{true};
static std::atomic<bool>  g_swept_radius_enabled{true};
static std::atomic<bool>  g_clear_dirty_enabled{false};   // OBSOLETE experiment: must default to false (see the parse loop)
// Option (b): rewind the ROOT parent of a composite instead of the child the
// broad phase handed us, so the children recompose from a rewound root.
// Pairs with the physnode recorder (which records roots). Toggle.
static std::atomic<bool>  g_use_root_parent{false};
// Test override: when > 0, the rewind window (and broad-phase enlargement)
// is capped at this many seconds instead of the game's max-ping cap (0.2s).
// Set to e.g. 6.0 to verify large rewinds. 0.0 = use the game cap.
static std::atomic<float> g_max_rewind_s{0.0f};
// soldier_max_rewind_s: own cap on the total soldier rewind in patch mode, like
// vehicle_max_rewind_s.<type>. < 0 = not set (only max_rewind_seconds limits it).
static std::atomic<float> g_soldier_max_rewind_s{-1.0f};
// swept_radius_min_s: the broad-phase sphere always covers at least this many
// seconds of movement, also when the rewind is shorter (planes 0.1 s, soldiers
// 0.3 s). Gunner-relative and co-moving rewinds can place a target off its own
// path; a bigger sphere keeps those shots from being dropped before the
// precise test. The rewind itself does not change.
static std::atomic<float> g_swept_min_s{0.6f};

// Compensate shots fired by bots? Bots have no real network latency, so
// rewinding the victim for a bot's shot makes it hit where the target WAS
// (e.g. shooting you out of a plane). Default true = current behaviour; set
// false to leave bot shots uncompensated. Decided via BFPlayer::getIsRemote.
static std::atomic<bool>  g_compensate_bots{true};

// Soldier lag compensation mode (conf: soldier_comp_mode = patch|engine|off).
//
// The engine's own soldier lag-comp is BFSoldier::getLatencyPosition, called
// from exactly one place inside PointResponsePhysics::checkObjectVsObject
// (bfaddr::latency::getLatPosCall). The patch re-points that call at
// hook_getlatpos (below), which in mode:
//   patch  - rewinds soldiers with the patch's own history (sized from
//            max_rewind_seconds, the same rewind/bot rules as vehicles). A soldier INSIDE a vehicle is
//            not rewound on his own: he gets exactly the rigid move of his
//            vehicle's rewind, so hull and occupant always line up and he
//            inherits the vehicle type's cap/fraction.            (default)
//   engine - forwards to the original getLatencyPosition (vanilla behaviour).
//   off    - no soldier rewind at all (live position).
//
// Why: previously detour_objobj pre-rewound soldiers (compensate_soldiers_enabled
// = true) and assumed the engine would overwrite that. For a soldier inside a
// vehicle (soldier+0x50 != 0) the engine deliberately does NOT rewind and
// returns getPosition() — which then read OUR rewound node, so occupants were
// rewound on their own, detached from the hull, and could be shot out of it.
enum SoldierMode { SOL_PATCH = 0, SOL_ENGINE = 1, SOL_OFF = 2 };
static std::atomic<int>   g_soldier_mode{SOL_PATCH};

// Relative ("co-moving") rewind. If, over the rewind window, the shooter moved
// together with the victim (standing on a flying plane, sitting in it, flying
// formation with it), the shooter's client saw the victim where it is RELATIVE
// to him, so the victim is placed at  victim_past + (shooter_now - shooter_past)
// instead of victim_past. For the platform you stand on this is its live
// position, i.e. no rewind (the vanilla behaviour that worked).
//   comoving_tolerance_m : max difference between the two displacements over
//                          the window to count as co-moving. 0 disables.
//   comoving_min_move_m  : the victim must have moved at least this far over
//                          the window, otherwise the rewind is used as-is.
static std::atomic<float> g_comove_tol{2.0f};
static std::atomic<float> g_comove_min{1.0f};

// Per vehicle-type limits (ObjectTemplate.setVehicleType, read via
// PlayerControlObjectTemplate::getVehicleType). Indexed by the engine enum.
//   vehicle_max_rewind_s.<VT>   cap on the TOTAL rewind (ping + added latency)
//                               for that type, seconds. < 0 = no extra cap.
//   vehicle_comp_fraction.<VT>  multiplier on the rewind time (after the cap).
// Occupants of a vehicle use their vehicle's values.
static constexpr int VT_COUNT = 21;
static const char *const kVTNames[VT_COUNT] = {
    "VTHeavyTank", "VTLightTank", "VTArtillery", "VTApc", "VTScoutCar",
    "VTFighter", "VTDiveBomber", "VTBomber", "VTAAGun", "VTStationaryMG",
    "VTDestroyer", "VTBattleship", "VTCarrier", "VTSubmarine", "VTLcvp",
    "VTDefGun", "VTLevelBomber", "VTArmoredCar", "VTTankHunter", "VTATGun",
    "VTUnknown" /* 20 = engine default when setVehicleType was never called */
};
static std::atomic<float> g_vt_max [VT_COUNT];
static std::atomic<float> g_vt_frac[VT_COUNT];

// Projectile currently inside checkObjectVsObject (set by detour_objobj). The
// soldier hook only receives (soldier, IPlayer*) from the engine, so it reads
// the shooter id for per-player latency from here. Main thread only.
static int *g_cur_projectile = nullptr;

// Rewind ORIENTATION as well as position. The engine and the original patch
// only ever rewound the victim's position (transform node +0x30/34/38); the
// rotation basis (+0x00..0x28) stayed at the live value, so a fast-turning
// tank/plane was hit-tested with its current heading against a past position.
// With this on, the recorder also stores the rotation history and the rewind
// nlerps it (see nlerp_rot). Default true; set false for the old pos-only
// behaviour. Only the vehicle (point) path uses this — the bomb path never
// rewinds rotation.
static std::atomic<bool>  g_compensate_rotation{true};

// Dump the full state (position + rotation basis) of EVERY tracked object to
// the server terminal (stdout) once per eviction cycle (~2x/sec). Independent
// of LATENCY_DEBUG and of the /tmp debug log — this prints to the console the
// server was launched from. Verbose on a full server; leave off in production.
// Enabling this also forces rotation recording on (so the dump always shows a
// real basis even when g_compensate_rotation is off).
static std::atomic<bool>  g_tracked_dump{false};

// Compensate bombs / non-point-physics projectiles? The engine's native lag-comp
// (BFSoldier::getLatencyPosition) only rewinds soldiers, and is only called from
// the POINT-physics collision path
// (PointResponsePhysics::checkObjectVsObject), which does it INLINE around just
// the hit test. Bombs lack point physics and go through
// ResponsePhysics::checkObjectVsObject, which also computes the collision
// RESPONSE (impulses). The current detour wraps the whole function, so the
// victim stays rewound during the response and the engine launches it with a
// phantom-penetration impulse. DEFAULT OFF until the rewind is scoped to the
// detection only (rewind right before the narrow-phase test @0x08259d04,
// restore before the response @0x08259d1f), mirroring the point path. Leave
// false on production servers.
static std::atomic<bool>  g_compensate_bombs{true};

// Soldier-side (engine getLatencyPosition) max-ping cap, INDEPENDENT of the
// vehicle cap (g_max_rewind_s). When > 0 it overwrites the engine's max-ping
// constant at init. NOTE: the engine's soldier ring is only 16 frames (~0.47s
// at 30fps), so values above that won't increase soldier rewind. 0 = leave the
// engine constant untouched.
static std::atomic<float> g_soldier_max_ping_s{0.0f};

// Soldier collision-mesh bounding radius. Stock 1.61 calculates it in
// SkeletonCollisionMeshTemplate::computeBoundingValues; the Hit Registration
// Patch (Soldierr) replaced that with an inline constant (3.0) at 0x083afcb3.
// Only on such a binary is there a constant to write (checked first: on any
// other binary that address is code). The swept-radius broad-phase makes 3.0
// unnecessary and the wide radius causes side effects. Written at init and on
// reload; read when a collision mesh is built (level load), so changes take
// effect on the next map.
static std::atomic<float> g_soldier_bounding_radius{1.0f};

// Soldier-side latency offset (engine BFSoldierTemplate::latency). The vehicle
// latency override no longer touches this; set this knob >= 0 to change the
// soldier offset separately. < 0 = leave the engine default untouched.
static std::atomic<float> g_soldier_latency_s{-1.0f};

// Recorder toggles — choose which hook feeds the position ring buffer.
// Use one at a time; enabling both double-records the same vehicle per frame.
static std::atomic<bool>  g_rec_mobile_enabled{true};    // performMobileCollisionUpdate
static std::atomic<bool>  g_rec_physnode_enabled{false}; // PhysicsNode::updatePositionalPhysics

// Set only while inside updateObjectInCuller, to the object being baked into
// the spatial culler. The radius hooks enlarge ONLY for this object, so the
// enlarged radius lands in the culler node (used by the projectile segment
// query) but NOT in the physics response gate (which calls getBoundingRadius
// directly, with this cleared). Main-thread only — plain pointer is fine.
static void *g_culler_update_obj = nullptr;

// Set only while the engine is building the projectile's broad-phase candidate
// list (inside the original getCollisionObjects). getDirectionObjects re-tests
// every candidate against the segment using getBoundingRadius at the object's
// CURRENT position, so the enlargement must be live here too — otherwise a
// displaced tank is registered in the right node but culled back out by the
// true-radius segment test. Still cleared during the physics response gate
// (which runs after getCollisionObjects returns), so that path sees true r.
static std::atomic<bool> g_in_broad_query{false};

// ---------------------------------------------------------------------------
// Confirmed game globals
// ---------------------------------------------------------------------------
// bfaddr::latency::cidProjectile is the projectile template CID (it used to be
// confused with the PCO CID — see addresses.h). checkObjectVsObject compares
// the mover against it, and fireBarrel/handleCollision read it too.

// Hook targets
// ResponsePhysics::checkObjectVsObject — the non-point-physics sibling bombs
// take. Signature (this, IObject* a, IObject* b, float, float); GCC thiscall =
// cdecl with this first. Entry prologue is PUSH EBP/MOV EBP,ESP/PUSH EDI/PUSH
// ESI = a clean 5-byte boundary for the trampoline.

typedef int *(*getBFPlayer_t)(int *);

namespace A = bfaddr::latency;

/* Game calls. Member functions are declared BF_THISCALL (empty on Linux, where
 * GCC passes `this` first on the stack; `this` in ECX on Windows). vfn() reads
 * a vtable entry by byte offset. */
template <typename F> static inline F vfn(const void *obj, int byte_slot)
{
    return reinterpret_cast<F>((*(void *const *const *)obj)[byte_slot / 4]);
}
typedef int  (BF_THISCALL *obj_int_t)(int *);     /* getCID, getTransform, getVehicleType */
typedef int *(BF_THISCALL *obj_ptr_t)(int *);     /* controlled object, getRootParent     */
typedef int *(BF_THISCALL *qi_fn_t)(int *, int);  /* queryInterface                       */

static inline int obj_transform(int *obj) { return vfn<obj_int_t>(obj, A::objTransformSlot)(obj); }

/* IPlayer* -> BFPlayer*. On Windows they are the same object. */
static inline int *bf_player(int *player)
{
#ifdef _WIN32
    return player;
#else
    return reinterpret_cast<getBFPlayer_t>(A::getBFPlayer)(player);
#endif
}

// BFPlayer::getIsRemote() const -> byte at BFPlayer+0x14a (non-zero = remote
// network client; zero = bot / local). Callable as fn(bfplayer) on Linux GCC.
typedef char (*getIsRemote_t)(int *);

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------
static inline float get_latency()   { return *(float *)bfaddr::latency::soldierLatency; }
static inline float get_sim_fps()   { return *(float *)bfaddr::latency::simFps; }
static inline float get_max_ping_s(){ return *(float *)bfaddr::latency::maxPingSeconds; }
static inline int   cid_soldier()   { return *(int  *)bfaddr::latency::cidSoldier; }
static inline int   cid_pco()       { return *(int  *)bfaddr::latency::cidPco; }
static inline double world_time()   { return *(double *)bfaddr::latency::worldTime; }

static inline float get_effective_max_ping_s()
{
    float ov = g_max_rewind_s.load(std::memory_order_relaxed);
    return (ov > 0.0f) ? ov : get_max_ping_s();
}

/* Non-static status accessors for the !pingcom chat command. */
float report_added_latency_s() { return get_latency(); }
bool  report_enabled()         { return g_compensation_enabled.load(std::memory_order_relaxed); }

static int *get_shooter_player(int *projectile)
{
    if (!projectile) return nullptr;
    int *plr_mgr = *(int **)bfaddr::latency::playerManager;
    if (!plr_mgr) return nullptr;
    int  shooter_id = *(int *)((uint8_t *)projectile + A::projShooterOff);
#ifdef _WIN32
    typedef int *(BF_THISCALL *getPlayer_t)(int *, int);
    return vfn<getPlayer_t>(plr_mgr, A::pmGetPlayerSlot)(plr_mgr, shooter_id);
#else
    typedef int *(*getPlayer_t)(int *, int, int, int);
    return vfn<getPlayer_t>(plr_mgr, A::pmGetPlayerSlot)(plr_mgr, shooter_id, 0, 0);
#endif
}

static float get_ping_raw_s(int *player_obj)
{
    int *bfp = bf_player(player_obj);
    if (!bfp) return 0.0f;
    uint32_t ping_ms = *(uint32_t *)((uint8_t *)bfp + A::plPingOff);
    return (float)ping_ms / 1000.0f;   /* +0x94 is milliseconds; engine divides by 1000.0, not sim fps */
}

// Vehicle rewind before the per-type limits: ping + latency.
//   max_rewind_seconds > 0 : the TOTAL (ping + latency) is capped at it, so 0.3 with the
//                            0.1 s latency compensates up to 200 ms ping.
//   max_rewind_seconds <= 0: as the game does for soldiers: ping capped at the game's
//                            max-ping (0.2 s), then + latency.
static float vehicle_total_s(int *player_obj, float latency)
{
    float ping_s = get_ping_raw_s(player_obj);
    float ov = g_max_rewind_s.load(std::memory_order_relaxed);
    if (ov > 0.0f) {
        float total = ping_s + latency;
        return total > ov ? ov : total;
    }
    float cap = get_max_ping_s();
    if (ping_s > cap) ping_s = cap;
    return ping_s + latency;
}

// True if the shooter is a remote network client (has real latency to comp).
// Bots / local players are not remote. On a missing player we default to true
// so we don't silently drop compensation for real shots.
static bool shooter_is_remote(int *player_obj)
{
    if (!player_obj) return true;
    int *bfp = bf_player(player_obj);
    if (!bfp) return true;
#ifdef _WIN32
    typedef char (BF_THISCALL *isRemote_t)(int *);
    return vfn<isRemote_t>(bfp, A::plIsRemoteSlot)(bfp) != 0;
#else
    auto getIsRemote = reinterpret_cast<getIsRemote_t>(bfaddr::latency::getIsRemote);
    return getIsRemote(bfp) != 0;
#endif
}

// ---------------------------------------------------------------------------
// Ring buffer
// ---------------------------------------------------------------------------
/* The history length is not fixed: each record holds a power of two of samples
 * (ring_capacity(), from max_rewind_seconds and the sim rate), between
 * RING_MIN and RING_MAX. It used to be a fixed 256 frames (~8.5 s at 30 fps,
 * 12 KB per tracked object) while the rewind never goes back more than about
 * max_rewind_seconds + latency. */
static constexpr uint32_t RING_MIN = 32;
static constexpr uint32_t RING_MAX = 1024;      // ~34 s at 30 fps: the hard limit

struct Vec3 { float x, y, z; };

// ---------------------------------------------------------------------------
// Rotation support (nlerp)
// ---------------------------------------------------------------------------
// A transform node stores its world matrix as three basis triples followed by
// the translation (confirmed from Ghidra, BFSoldier::handleUpdate):
//     node+0x00/04/08   basis 0        node+0x30/34/38   translation (position)
//     node+0x10/14/18   basis 1
//     node+0x20/24/28   basis 2
// We record the 3 basis triples as the orientation history.
struct Mat3 { Vec3 r0, r1, r2; };
struct Pose { Vec3 pos; Mat3 rot; bool has_rot; };

static inline Vec3  v_lerp(const Vec3 &a, const Vec3 &b, float t)
{ return { a.x + (b.x-a.x)*t, a.y + (b.y-a.y)*t, a.z + (b.z-a.z)*t }; }
static inline float v_dot (const Vec3 &a, const Vec3 &b){ return a.x*b.x + a.y*b.y + a.z*b.z; }
static inline Vec3  v_axpy(const Vec3 &a, const Vec3 &b, float s) // a + b*s
{ return { a.x + b.x*s, a.y + b.y*s, a.z + b.z*s }; }
static inline bool  v_norm(Vec3 &a)
{ float l = sqrtf(v_dot(a,a)); if (l < 1e-6f) return false; float k = 1.0f/l; a.x*=k; a.y*=k; a.z*=k; return true; }

// nlerp two orientations: component lerp of the 3 basis triples, then
// re-orthonormalize with classical (projection-based) Gram-Schmidt. No cross
// products -> the original handedness of the basis is preserved, and it works
// whether the basis is stored as rows or columns. Returns false (caller snaps
// to the newer frame) only if the blend is degenerate — impossible for two
// adjacent 30fps samples, which differ by a few degrees at most.
static bool nlerp_rot(const Mat3 &a, const Mat3 &b, float t, Mat3 &out)
{
    Vec3 e0 = v_lerp(a.r0, b.r0, t);
    Vec3 e1 = v_lerp(a.r1, b.r1, t);
    Vec3 e2 = v_lerp(a.r2, b.r2, t);

    if (!v_norm(e0)) return false;
    e1 = v_axpy(e1, e0, -v_dot(e1, e0));          // e1 -= (e1·e0) e0
    if (!v_norm(e1)) return false;
    e2 = v_axpy(e2, e0, -v_dot(e2, e0));          // e2 -= (e2·e0) e0
    e2 = v_axpy(e2, e1, -v_dot(e2, e1));          // e2 -= (e2·e1) e1
    if (!v_norm(e2)) return false;

    out = { e0, e1, e2 };
    return true;
}

// Read / write the 9 rotation floats of a transform node. Byte offsets, to
// match the existing `*(float*)(node + 0x30)` style where `node` is an int.
static inline void node_read_rot(int node, Mat3 &m){
    m.r0 = {*(float*)(node+0x00), *(float*)(node+0x04), *(float*)(node+0x08)};
    m.r1 = {*(float*)(node+0x10), *(float*)(node+0x14), *(float*)(node+0x18)};
    m.r2 = {*(float*)(node+0x20), *(float*)(node+0x24), *(float*)(node+0x28)};
}
static inline void node_write_rot(int node, const Mat3 &m){
    *(float*)(node+0x00)=m.r0.x; *(float*)(node+0x04)=m.r0.y; *(float*)(node+0x08)=m.r0.z;
    *(float*)(node+0x10)=m.r1.x; *(float*)(node+0x14)=m.r1.y; *(float*)(node+0x18)=m.r1.z;
    *(float*)(node+0x20)=m.r2.x; *(float*)(node+0x24)=m.r2.y; *(float*)(node+0x28)=m.r2.z;
}
// Angle (degrees) between the "forward" basis of two orientations — used only
// for the debug logs, to show how far a shot's hull was rotated back.
static inline float rot_angle_deg(const Mat3 &a, const Mat3 &b){
    float c = v_dot(a.r2, b.r2);          // both unit basis vectors
    if (c >  1.0f) c =  1.0f;
    if (c < -1.0f) c = -1.0f;
    return acosf(c) * 57.29578f;
}

struct MobileRecord {
    std::vector<Vec3> ring;    // position history, `cap` samples
    std::vector<Mat3> rot;     // orientation history, parallel to ring[]
    uint32_t cap  = 0;         // ring size (power of two), 0 = not allocated yet
    uint32_t mask = 0;         // cap - 1
    uint32_t write_idx;
    uint32_t missed_frames;
    uint32_t writes;
    float    speed;         // diagnostic only: printed in the [rewind]/[shot]
                            // logs. NOT an input to the swept radius.
    float    last_radius;
    float    last_swept;    // actual broad-phase enlargement applied at last cull
    bool     is_vehicle;   // PCO (driveable) — eligible for broad-phase injection
    bool     is_soldier;   // BFSoldier — rewound by hook_getlatpos, never by detour_objobj
    int      vtype;        // VehicleType enum (vehicles only), -1 otherwise
    double   last_t;       // _mWorldTime of the last sample (gap detection)
};

static std::mutex                                   g_mtx;
static std::unordered_map<uintptr_t, MobileRecord>  g_mobiles;

// ---------------------------------------------------------------------------
// getLatencyPosition
// ---------------------------------------------------------------------------
// ---------------------------------------------------------------------------
// Per-player compensation latency
// ---------------------------------------------------------------------------
// Players can set their own added latency via !latency (default 0.100s). The
// value is stored per CD-key hash in player.txt. Resolving a hash needs an
// engine call + string copies, which is too heavy for the per-projectile
// collision path, so we cache hash lookups by shooter id for a short window.
//
// The shooter id lives at projectile+0x108 and is passed through here via the
// player object's owning id. We keep a tiny fixed cache; entries expire after
// a few seconds so a reconnecting player (new hash, same id) is picked up.

static std::atomic<bool> g_per_player_latency{false}; // master switch (debugging; off by default)

struct LatCacheEntry {
    int    id       = -1;
    float  latency  = 0.100f;
    double expires  = 0.0;   // sim-time seconds
};
static constexpr int LAT_CACHE_SIZE = 64;
static LatCacheEntry g_lat_cache[LAT_CACHE_SIZE];

// Resolve the added-latency for a given player id (default fallback if unknown
// or if per-player latency is disabled). Cached to keep the hot path cheap.
static float resolve_player_latency(int shooter_id, float fallback)
{
    if (!g_per_player_latency.load(std::memory_order_relaxed) || shooter_id < 0)
        return fallback;

    double now = (double)std::time(nullptr);
    int slot = shooter_id & (LAT_CACHE_SIZE - 1);
    LatCacheEntry &e = g_lat_cache[slot];

    if (e.id == shooter_id && now < e.expires)
        return e.latency;

    // Cache miss / stale: look up the CD-key hash and stored latency.
    char name[36] = {0}, ip[24] = {0}, hash[48] = {0};
    float val = fallback;
    if (::playerinfo::lookup(shooter_id, name, sizeof name, ip, sizeof ip,
                             hash, sizeof hash) && hash[0] != '\0') {
#if BF_HAVE_SPECTATOR
        val = ::bf_patch::getLatency(hash, fallback);
#endif
    }
    e.id      = shooter_id;
    e.latency = val;
    e.expires = now + 3.0;   // re-resolve every 3 seconds
    return val;
}

// Extract the shooter id directly from a projectile (projectile+0x108),
// matching get_shooter_player. Returns -1 if unavailable.
static int projectile_shooter_id(int *projectile)
{
    if (!projectile) return -1;
    return *(int *)((uint8_t *)projectile + A::projShooterOff);
}

// ---------------------------------------------------------------------------
// Rewind time
// ---------------------------------------------------------------------------
static inline bool vt_valid(int vt) { return vt >= 0 && vt < VT_COUNT; }

// Apply the per-vehicle-type cap and fraction to a rewind time (seconds).
static float apply_vtype_limits(int vt, float seconds)
{
    if (!vt_valid(vt)) return seconds;
    float cap  = g_vt_max [vt].load(std::memory_order_relaxed);
    float frac = g_vt_frac[vt].load(std::memory_order_relaxed);
    if (cap >= 0.0f && seconds > cap) seconds = cap;
    if (frac >= 0.0f) seconds *= frac;
    return seconds;
}

static inline float vehicle_base_latency()
{
    return g_latency_override.load(std::memory_order_relaxed)
           ? g_latency_value.load(std::memory_order_relaxed)
           : get_latency();
}

/* !pingcom: the longest total vehicle rewind (ping + latency) the settings allow. */
float report_max_rewind_s()
{
    float ov = g_max_rewind_s.load(std::memory_order_relaxed);
    return ov > 0.0f ? ov : get_max_ping_s() + vehicle_base_latency();
}

// Soldier rewind in patch mode: ping + soldier latency (soldier_latency_value
// writes the engine value; <= 0 = no rewind, as the engine). The total is
// capped like vehicles: max_rewind_seconds (> 0), else the engine max-ping on
// the ping; then soldier_max_rewind_s. Default 0.3 = the engine's own limit.
static float soldier_total_s(int *player_obj)
{
    float lat = get_latency();
    if (!(lat > 0.0f)) return 0.0f;
    float ping = get_ping_raw_s(player_obj);
    float ov = g_max_rewind_s.load(std::memory_order_relaxed);
    float total;
    if (ov > 0.0f) {
        total = ping + lat;
        if (total > ov) total = ov;
    } else {
        float cap = get_max_ping_s();
        if (ping > cap) ping = cap;
        total = ping + lat;
    }
    float sc = g_soldier_max_rewind_s.load(std::memory_order_relaxed);
    if (sc >= 0.0f && total > sc) total = sc;
    return total;
}

// How far back (seconds) to rewind `rec` for this shooter.
//   soldier : soldier_total_s (only reached in soldier_comp_mode = patch).
//   vehicle : ping + per-player/override latency, the total capped at max_rewind_seconds
//             (see vehicle_total_s), then the vehicle-type cap and fraction.
static float rewind_seconds(const MobileRecord &rec, int *player_obj, int shooter_id)
{
    if (rec.is_soldier) return soldier_total_s(player_obj);

    float latency = resolve_player_latency(shooter_id, vehicle_base_latency());
    if (latency <= 0.0f) return 0.0f;
    return apply_vtype_limits(rec.vtype, vehicle_total_s(player_obj, latency));
}

// Largest rewind any shot can ask for on this record — sizes the broad-phase
// enlargement in radius_enlarge so it always covers the rewind point.
static float max_window_s(const MobileRecord &rec)
{
    float ov = g_max_rewind_s.load(std::memory_order_relaxed);
    if (rec.is_soldier) {
        float lat = get_latency();
        float w = ov > 0.0f ? ov : get_max_ping_s() + (lat > 0.0f ? lat : 0.0f);
        float sc = g_soldier_max_rewind_s.load(std::memory_order_relaxed);
        if (sc >= 0.0f && w > sc) w = sc;
        return w;
    }
    if (ov > 0.0f) return apply_vtype_limits(rec.vtype, ov);      // the total is capped at ov
    float lat = vehicle_base_latency();
    if (g_per_player_latency.load(std::memory_order_relaxed) && lat < 0.2f)
        lat = 0.2f;                                                // !latency allows up to 200 ms
    return apply_vtype_limits(rec.vtype,
                              get_max_ping_s() + (lat > 0.0f ? lat : 0.0f));
}

// Newest recorded sample.
static inline const Vec3 &latest_pos(const MobileRecord &rec)
{
    static const Vec3 zero{0.0f, 0.0f, 0.0f};
    if (rec.cap == 0) return zero;
    return rec.ring[(rec.write_idx - 1) & rec.mask];
}

// Pose of `rec` `seconds` ago (same frame/blend maths as the engine's
// getLatencyPosition). Never blends with a slot that was not written since the
// last ring reset: at the oldest valid sample it snaps to that sample.
static Pose sample_at(const MobileRecord &rec, float seconds, bool want_rot)
{
    Pose out{};
    if (rec.cap == 0) return out;                  // never recorded: nothing to rewind
    uint32_t cur = (rec.write_idx - 1) & rec.mask;
    out.pos = rec.ring[cur]; out.rot = rec.rot[cur]; out.has_rot = want_rot;
    if (!(seconds > 0.0f) || rec.writes < 2) return out;

    float dt = 1.0f / get_sim_fps();
    double integer_part;
    double frac  = modf((double)seconds / (double)dt, &integer_part);
    float  blend = 1.0f - (float)frac;
    int frames = (int)llround(integer_part);

    int oldest = (int)rec.writes - 1;            // slot_b can go back this far
    if (oldest > (int)rec.cap - 2) oldest = (int)rec.cap - 2;
    if (frames >= oldest) {
        frames = oldest;
        if (oldest == (int)rec.writes - 1) blend = 1.0f;   // slot_a never written
    }
    if (frames < 0) frames = 0;

    int slot_b = ((int)rec.write_idx - 1 - frames) & (int)rec.mask;
    int slot_a = (slot_b - 1) & (int)rec.mask;
    const Vec3 &a = rec.ring[slot_a];
    const Vec3 &b = rec.ring[slot_b];
    out.pos = { a.x + (b.x - a.x) * blend,
                a.y + (b.y - a.y) * blend,
                a.z + (b.z - a.z) * blend };
    if (want_rot) {
        if (blend >= 1.0f) out.rot = rec.rot[slot_b];
        else if (!nlerp_rot(rec.rot[slot_a], rec.rot[slot_b], blend, out.rot))
            out.rot = rec.rot[slot_b];   // degenerate blend -> snap to newer frame
    }
    return out;
}

static Pose get_latency_position(const MobileRecord &rec, int *player_obj,
                                 int shooter_id)
{
    return sample_at(rec, rewind_seconds(rec, player_obj, shooter_id),
                     g_compensate_rotation.load(std::memory_order_relaxed));
}

// ---------------------------------------------------------------------------
// Object hierarchy helpers (engine functions)
// ---------------------------------------------------------------------------
// Root of a composite exactly the way checkObjectVsObject does it:
// QueryInterface(IID_ICompositeObject) then getRootParent. Returns obj itself
// when it is not a composite.
static int *root_of(int *obj)
{
    if (!obj) return nullptr;
    int *comp = vfn<qi_fn_t>(obj, 8)(obj, *(int *)bfaddr::latency::iidComposite);
    if (!comp) return obj;
    int *root = reinterpret_cast<obj_ptr_t>(bfaddr::latency::getRootParent)(comp);
    return root ? root : obj;
}

// Root of whatever the shooter controls (his soldier, or the vehicle he sits
// in). IPlayer vfunc +0x3c, as used by checkObjectVsObject's own-vehicle test.
static int *shooter_root(int *player)
{
    if (!player) return nullptr;
    int *obj = vfn<obj_ptr_t>(player, A::plControlSlot)(player);
    return obj ? root_of(obj) : nullptr;
}

// A usable orientation: three (roughly) unit basis rows. False for a slot that
// never got a rotation sample (all zeros) or garbage.
static inline bool rot_ok(const Mat3 &m)
{
    float a = v_dot(m.r0, m.r0), b = v_dot(m.r1, m.r1), c = v_dot(m.r2, m.r2);
    return std::isfinite(a + b + c) && fabsf(a - 1.0f) < 0.1f &&
           fabsf(b - 1.0f) < 0.1f && fabsf(c - 1.0f) < 0.1f;
}

// World vector v (direction, no translation) from frame `from` to frame `to`:
// its components along from's basis rows, re-applied on to's basis rows. Same
// row convention as rigid_move (world = o.x*r0 + o.y*r1 + o.z*r2 + t).
static inline Vec3 reframe(const Vec3 &v, const Mat3 &from, const Mat3 &to)
{
    float ox = v_dot(v, from.r0), oy = v_dot(v, from.r1), oz = v_dot(v, from.r2);
    Vec3 w = { 0.0f, 0.0f, 0.0f };
    w = v_axpy(w, to.r0, ox);
    w = v_axpy(w, to.r1, oy);
    w = v_axpy(w, to.r2, oz);
    return w;
}

// ---------------------------------------------------------------------------
// Gunner / passenger rewind — caller holds g_mtx
// ---------------------------------------------------------------------------
// A player in a seat he does not drive (gunner, passenger: he controls a child
// of the vehicle, e.g. Mi24DGGunControl, not the vehicle root) does not predict
// his vehicle: his client shows it from server updates, as late as everything
// else. His whole screen is the past, his own vehicle included, and he aims
// relative to it (the turret sits on the hull). So the victim is placed where
// it was RELATIVE to the shooter's vehicle `seconds` ago, position and
// orientation, then put back around the vehicle's live pose:
//     out = S_now + reframe(V_past - S_past, R_s_past -> R_s_now)
//     orientation rows likewise reframed (when want_rot)
// A target holding still behind a turning bomber then stays behind it; only
// what changed from the gunner's point of view is compensated.
// The driver/pilot (controls the root, predicted) and soldiers on foot keep the
// absolute rewind. Off with gunner_relative_rewind_enabled = false.
static std::atomic<bool> g_gunner_rel{true};

/* !comsettings: the ping-comp settings as chat lines (each < 64 chars).
 * Returns the number of lines written to out. */
int report_settings(char (*out)[64], int max)
{
    int n = 0;
    auto add = [&](const char *fmt, auto... args) {
        if (n >= max) return;
        if constexpr (sizeof...(args) == 0) snprintf(out[n++], 64, "%s", fmt);
        else                                snprintf(out[n++], 64, fmt, args...);
    };
    auto ms = [](float s) { return (double)(s * 1000.0f); };
    static const char *const kMode[] = { "patch", "engine", "off" };
    int mode = g_soldier_mode.load(std::memory_order_relaxed);
    add("ping-comp %s, soldiers %s, bombs %s, bot shots %s",
        g_compensation_enabled.load() ? "ON" : "OFF",
        (mode >= 0 && mode <= 2) ? kMode[mode] : "?",
        g_compensate_bombs.load() ? "on" : "off",
        g_compensate_bots.load() ? "on" : "off");
    float ov = g_max_rewind_s.load(std::memory_order_relaxed);
    if (ov > 0.0f) add("max rewind (ping + latency): %.0f ms", ms(ov));
    else           add("max rewind: ping up to %.0f ms + latency", ms(get_max_ping_s()));
    if (g_latency_override.load())
        add("vehicle latency %.0f ms, per player: %s", ms(g_latency_value.load()),
            g_per_player_latency.load() ? "on" : "off");
    else
        add("vehicle latency = soldier %.0f ms, per player: %s", ms(get_latency()),
            g_per_player_latency.load() ? "on" : "off");
    float sc = g_soldier_max_rewind_s.load(std::memory_order_relaxed);
    if (mode == SOL_PATCH) {
        if (sc >= 0.0f) add("soldier latency %.0f ms, soldier max rewind %.0f ms", ms(get_latency()), ms(sc));
        else            add("soldier latency %.0f ms, soldier max rewind: not set", ms(get_latency()));
    } else {
        add("soldier latency %.0f ms", ms(get_latency()));
    }
    add("swept radius min %.0f ms, gunner relative rewind %s",
        ms(g_swept_min_s.load()), g_gunner_rel.load() ? "on" : "off");

    /* per vehicle type: group the types with the same cap and fraction */
    bool done[VT_COUNT] = {};
    bool any = false;
    for (int i = 0; i < VT_COUNT; ++i) {
        float cap = g_vt_max[i].load(), frac = g_vt_frac[i].load();
        if (done[i] || (cap < 0.0f && frac == 1.0f)) continue;
        any = true;
        char head[48];
        if (cap >= 0.0f && frac != 1.0f) snprintf(head, sizeof head, "max %.0f ms x%.2f:", ms(cap), (double)frac);
        else if (cap >= 0.0f)            snprintf(head, sizeof head, "max %.0f ms:", ms(cap));
        else                             snprintf(head, sizeof head, "rewind x%.2f:", (double)frac);
        char line[64];
        snprintf(line, sizeof line, "%s", head);
        for (int j = i; j < VT_COUNT; ++j) {
            if (done[j] || g_vt_max[j].load() != cap || g_vt_frac[j].load() != frac) continue;
            done[j] = true;
            const char *name = kVTNames[j] + 2;            // without "VT"
            if (strlen(line) + 1 + strlen(name) > 63) { add("%s", line); snprintf(line, sizeof line, " "); }
            size_t l = strlen(line);
            snprintf(line + l, sizeof line - l, " %s", name);
        }
        add("%s", line);
    }
    if (!any) add("vehicle types: no own max rewind");
    return n;
}

static bool gunner_pose(int *player, const MobileRecord &vrec, float seconds,
                        const Pose &vpast, bool want_rot, Pose &out)
{
    if (!g_gunner_rel.load(std::memory_order_relaxed) || !(seconds > 0.0f) || !player)
        return false;
    int *ctl = vfn<obj_ptr_t>(player, A::plControlSlot)(player);
    if (!ctl) return false;
    int *sroot = root_of(ctl);
    if (!sroot || sroot == ctl) return false;          // drives it / on foot

    auto it = g_mobiles.find((uintptr_t)sroot);
    if (it == g_mobiles.end() || !it->second.is_vehicle || it->second.writes < 2)
        return false;
    const MobileRecord &srec = it->second;
    if (&srec == &vrec) return false;                    // his own vehicle

    Pose sp = sample_at(srec, seconds, true);
    uint32_t cur = (srec.write_idx - 1) & srec.mask;
    const Vec3 &snow  = srec.ring[cur];
    const Mat3 &snrot = srec.rot[cur];

    Vec3 d = { vpast.pos.x - sp.pos.x, vpast.pos.y - sp.pos.y, vpast.pos.z - sp.pos.z };
    if (rot_ok(sp.rot) && rot_ok(snrot)) {
        Vec3 r = reframe(d, sp.rot, snrot);
        out.pos = { snow.x + r.x, snow.y + r.y, snow.z + r.z };
        out.has_rot = false;
        if (want_rot && vpast.has_rot && rot_ok(vpast.rot)) {
            out.rot = { reframe(vpast.rot.r0, sp.rot, snrot),
                        reframe(vpast.rot.r1, sp.rot, snrot),
                        reframe(vpast.rot.r2, sp.rot, snrot) };
            out.has_rot = true;
        }
    } else {
        // No orientation history for the vehicle (rotation recording off):
        // translation only, like the co-moving rule.
        out.pos = { snow.x + d.x, snow.y + d.y, snow.z + d.z };
        out.has_rot = false;
    }
    return std::isfinite(out.pos.x) && std::isfinite(out.pos.y) && std::isfinite(out.pos.z);
}

// ---------------------------------------------------------------------------
// Relative (co-moving) rewind — caller holds g_mtx
// ---------------------------------------------------------------------------
// vpast = victim pose `seconds` ago. If the shooter moved together with the
// victim over that window, return the victim placed relative to the shooter
// (vpast + shooter displacement) in `out`, with the live orientation.
static bool comoving_pose(int *player, const MobileRecord &vrec, float seconds,
                          const Pose &vpast, Pose &out)
{
    float tol = g_comove_tol.load(std::memory_order_relaxed);
    if (!(tol > 0.0f) || !(seconds > 0.0f)) return false;

    int *sroot = shooter_root(player);
    if (!sroot) return false;
    auto it = g_mobiles.find((uintptr_t)sroot);
    if (it == g_mobiles.end() || it->second.writes < 2) return false;
    const MobileRecord &srec = it->second;

    const Vec3 &vnow = latest_pos(vrec);
    float dvx = vnow.x - vpast.pos.x, dvy = vnow.y - vpast.pos.y, dvz = vnow.z - vpast.pos.z;
    float vmove = sqrtf(dvx*dvx + dvy*dvy + dvz*dvz);
    if (vmove < g_comove_min.load(std::memory_order_relaxed)) return false;

    Pose spast = sample_at(srec, seconds, false);
    const Vec3 &snow = latest_pos(srec);
    float dsx = snow.x - spast.pos.x, dsy = snow.y - spast.pos.y, dsz = snow.z - spast.pos.z;

    float ex = dsx - dvx, ey = dsy - dvy, ez = dsz - dvz;
    if (sqrtf(ex*ex + ey*ey + ez*ez) > tol) return false;

    out.pos     = { vpast.pos.x + dsx, vpast.pos.y + dsy, vpast.pos.z + dsz };
    out.has_rot = false;          // keep the live orientation
    return true;
}

// Full victim rewind used by every path: time from rewind_seconds, pose from
// the history, then the co-moving correction. *secs_out gets the rewind time.
static Pose rewind_pose(const MobileRecord &rec, int *player, int shooter_id,
                        bool want_rot, float *secs_out, bool *comoving_out)
{
    float secs = rewind_seconds(rec, player, shooter_id);
    Pose p = sample_at(rec, secs, want_rot);
    Pose rel;
    bool co = gunner_pose(player, rec, secs, p, want_rot, rel) ||
              comoving_pose(player, rec, secs, p, rel);
    if (co) p = rel;
    if (secs_out)     *secs_out = secs;
    if (comoving_out) *comoving_out = co;
    return p;
}

// ---------------------------------------------------------------------------
// Trampoline installer
// ---------------------------------------------------------------------------
struct Hook {
    uintptr_t target;
    uint8_t   saved[5];
    uint8_t   trampoline[10];
};

static Hook g_hook_mobile;
static Hook g_hook_objobj;
static Hook g_hook_physnode;
static Hook g_hook_getcoll;
static Hook g_hook_resp;

#ifndef _WIN32
static bool install_hook(uintptr_t target, void *detour, Hook &h)
{
    h.target = target;
    uintptr_t page = target & ~(uintptr_t)(getpagesize() - 1);
    if (mprotect((void *)page, (size_t)getpagesize() * 2,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        perror("[hook] mprotect target"); return false;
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
#endif

// ---------------------------------------------------------------------------
// Shared recording helper
// ---------------------------------------------------------------------------
// How many samples a record keeps: the longest rewind the settings allow
// (max_rewind_seconds or the game's max-ping cap, whichever is larger) plus
// 0.5 s for the added latency (!latency allows up to 0.2 s) and the blend
// sample, at the game's sim rate, rounded up to a power of two and limited to
// RING_MIN..RING_MAX. A huge max_rewind_seconds therefore cannot allocate more
// than RING_MAX samples per object; the rewind is then limited to that.
static uint32_t ring_capacity()
{
    float fps = get_sim_fps();
    if (!(fps > 1.0f && fps < 1000.0f)) fps = 30.0f;          // not set yet / nonsense
    float win = get_effective_max_ping_s();
    float eng = get_max_ping_s();
    if (std::isfinite(eng) && eng > win) win = eng;
    float smin = g_swept_min_s.load(std::memory_order_relaxed);   // the sphere reads this far back
    if (std::isfinite(smin) && smin > win) win = smin;
    if (!std::isfinite(win) || win < 0.0f) win = 0.0f;
    if (win > 60.0f) win = 60.0f;                             // RING_MAX limits it anyway
    uint32_t need = (uint32_t)ceilf((win + 0.5f) * fps) + 4;
    uint32_t cap = RING_MIN;
    while (cap < need && cap < RING_MAX) cap <<= 1;
    return cap;
}

// Give `rec` a ring of `cap` samples (caller holds g_mtx). A new record gets an
// empty one; an existing one (max_rewind_seconds changed) keeps its newest
// samples in order. Everything that reads a ring holds g_mtx and keeps no
// pointer into it afterwards, so the buffers can be replaced here.
static void ring_fit(MobileRecord &rec, uint32_t cap)
{
    if (rec.cap == cap) return;
    std::vector<Vec3> nring(cap, Vec3{0.0f, 0.0f, 0.0f});
    std::vector<Mat3> nrot(cap, Mat3{});
    uint32_t keep = 0;
    if (rec.cap) {
        keep = rec.writes;
        if (keep > rec.cap) keep = rec.cap;
        if (keep > cap)     keep = cap;
        for (uint32_t k = 0; k < keep; ++k) {                 // oldest kept first
            uint32_t from = (rec.write_idx - keep + k) & rec.mask;
            nring[k] = rec.ring[from];
            nrot[k]  = rec.rot[from];
        }
    }
    rec.ring.swap(nring);
    rec.rot.swap(nrot);
    rec.cap       = cap;
    rec.mask      = cap - 1;
    rec.write_idx = keep & rec.mask;
    rec.writes    = keep;
}

// `rot` is optional: pass nullptr to record position only (leaves the previous
// orientation sample in place). The mobile recorder passes the node's rotation
// when g_compensate_rotation is on.
static void record_sample(uintptr_t key, float x, float y, float z,
                          const Mat3 *rot, bool is_vehicle,
                          bool is_soldier, int vtype)
{
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return;

    std::lock_guard<std::mutex> lk(g_mtx);
    auto &rec = g_mobiles[key];
    ring_fit(rec, ring_capacity());

    // Gap detection: if this object was not recorded for more than a few sim
    // frames (soldier was inside a vehicle, respawn, round restart), the ring
    // would splice two unrelated paths together and a rewind could land on the
    // old one (e.g. a pilot who just bailed out rewound along the plane's
    // flight path). Start a fresh history instead; sample_at then limits the
    // rewind to the frames recorded since.
    double now = world_time();
    if (rec.writes > 0) {
        double gap = now - rec.last_t;
        if (gap < 0.0 || gap > 3.0 / (double)get_sim_fps()) {
            rec.writes    = 0;
            rec.write_idx = 0;
            rec.speed     = 0.0f;
        }
    }
    rec.last_t = now;

    if (rec.writes > 0) {
        uint32_t prev = (rec.write_idx - 1) & rec.mask;
        float dx = x - rec.ring[prev].x;
        float dy = y - rec.ring[prev].y;
        float dz = z - rec.ring[prev].z;
        rec.speed = sqrtf(dx*dx + dy*dy + dz*dz) * get_sim_fps();
    }

    rec.ring[rec.write_idx] = {x, y, z};
    if (rot) rec.rot[rec.write_idx] = *rot;
    rec.write_idx = (rec.write_idx + 1) & rec.mask;
    rec.writes++;
    rec.missed_frames = 0;
    rec.is_vehicle = is_vehicle;
    rec.is_soldier = is_soldier;
    rec.vtype      = vtype;
}

// ---------------------------------------------------------------------------
// Recorder 1: performMobileCollisionUpdate @ 0x08147580
// ---------------------------------------------------------------------------
/* Records one object after the game's own update. On Linux detour_mobile calls
 * it; on Windows the asm thunk lat_mobile_thunk (performMobileCollisionUpdate
 * takes its object in ECX and its bool in DL there). */
#ifdef _WIN32
#  define LAT_EXTERN extern "C"
#else
#  define LAT_EXTERN extern "C" __attribute__((visibility("hidden")))
#endif
LAT_EXTERN void lat_record_mobile(int *obj)
{
    if (!obj) return;
    if (!g_rec_mobile_enabled.load(std::memory_order_relaxed)) return;

    int *vtable = *(int **)obj;
    if (!vtable) return;

    // Classify by template CID. PCOs (driveable vehicles) are rewound by
    // detour_objobj and eligible for broad-phase injection; soldiers are
    // rewound by hook_getlatpos. The vehicle type is read via the template's
    // own getVehicleType() (vtable slot 68, verified in Ghidra on the primary
    // PlayerControlObjectTemplate vtable) — only after the CID says PCO.
    bool is_veh = false, is_sol = false;
    int  vtype  = -1;
    {
        int *tmpl = *(int **)((uint8_t *)obj + 0x4c);
        if (tmpl) {
            int *tvt = *(int **)tmpl;
            if (tvt) {
                auto getCID = reinterpret_cast<obj_int_t>(tvt[3]);
                int cid = getCID ? getCID(tmpl) : 0;
                is_veh = (cid == cid_pco());
                is_sol = (cid == cid_soldier());
                if (is_veh) {
                    /* Windows: the PCO interface at tmpl+0x200 has the slot. */
                    int *pco = (int *)((uint8_t *)tmpl + A::pcoIfaceOff);
                    int *pvt = *(int **)pco;
                    auto getVT = pvt ? reinterpret_cast<obj_int_t>(
                        pvt[bfaddr::latency::pcoGetVehicleTypeSlot]) : nullptr;
                    int vt = getVT ? getVT(pco) : -1;
                    vtype = vt_valid(vt) ? vt : -1;
                }
            }
        }
    }

    float x = *(float *)((uint8_t *)obj + 0xa4);
    float y = *(float *)((uint8_t *)obj + 0xa8);
    float z = *(float *)((uint8_t *)obj + 0xac);

    // Orientation history: read the transform node via getTransform (vfunc[16],
    // the same one the rewind and the engine's collision path use).
    Mat3 rot; bool have_rot = false;
    bool want_node = is_sol ||
                     g_compensate_rotation.load(std::memory_order_relaxed) ||
                     g_gunner_rel.load(std::memory_order_relaxed) ||   // vehicle turn for gunners
                     g_tracked_dump.load(std::memory_order_relaxed);
    if (want_node) {
        int node = obj_transform(obj);
        if (node) {
            node_read_rot(node, rot); have_rot = true;
            // Soldiers: record the transform translation, exactly what
            // BFSoldier::handleUpdate puts in the engine's own ring — that is
            // the position the hit test uses and that we replace.
            if (is_sol) {
                x = *(float *)(node + 0x30);
                y = *(float *)(node + 0x34);
                z = *(float *)(node + 0x38);
            }
        }
    }

    record_sample((uintptr_t)obj, x, y, z, have_rot ? &rot : nullptr,
                  is_veh, is_sol, vtype);
}

#ifdef _WIN32
/* performMobileCollisionUpdate on Windows: object in ECX, bool in DL, float dt
 * on the stack, ret 4. Run the original (ECX/EDX untouched), then record. */
LAT_EXTERN void *lat_mobile_orig;
void *lat_mobile_orig = nullptr;
LAT_EXTERN void lat_mobile_thunk();
__asm__(
    ".text\n"
    ".globl _lat_mobile_thunk\n"
    "_lat_mobile_thunk:\n"
    "    pushl %ecx\n"                 // object, kept for the recorder
    "    pushl 8(%esp)\n"              // dt
    "    call *_lat_mobile_orig\n"     // pops dt
    "    call _lat_record_mobile\n"    // cdecl(object)
    "    addl $4, %esp\n"
    "    ret $4\n"
);
#else
typedef void (*fn_mobile_t)(uint32_t, int *, char);
static fn_mobile_t g_orig_mobile;

static void detour_mobile(uint32_t dt_bits, int *obj, char flag)
{
    g_orig_mobile(dt_bits, obj, flag);
    lat_record_mobile(obj);
}
#endif

// ---------------------------------------------------------------------------
// Recorder 2: PhysicsNode::updatePositionalPhysics @ 0x08253570
// ---------------------------------------------------------------------------
typedef void (*fn_physnode_t)(int *, float);
static fn_physnode_t g_orig_physnode;

static void detour_physnode(int *node, float dt)
{
    g_orig_physnode(node, dt);
    if (!node) return;
    if (!g_rec_physnode_enabled.load(std::memory_order_relaxed)) return;

    int *owner = *(int **)((uint8_t *)node + 0x0c);
    if (!owner) return;

    int *tmpl = *(int **)((uint8_t *)owner + 0x4c);
    if (tmpl) {
        int *tvt = *(int **)tmpl;
        if (tvt) {
            auto getCID = reinterpret_cast<obj_int_t>(tvt[3]);
            if (getCID && getCID(tmpl) == cid_soldier()) return;
        }
    }

    float x = *(float *)((uint8_t *)owner + 0xa4);
    float y = *(float *)((uint8_t *)owner + 0xa8);
    float z = *(float *)((uint8_t *)owner + 0xac);

    // physnode recorder is opt-in and off by default; record position only.
    // (Enable rotation here the same way detour_mobile does if you switch to it.)
    record_sample((uintptr_t)owner, x, y, z, nullptr, true, false, -1);
}

// ---------------------------------------------------------------------------
// Hooks 3, 3b, 4, 4b: getBoundingRadius (scoped + swept-radius growth)
//
// Enlarged ONLY when called from inside updateObjectInCuller (g_culler_update_obj
// matches) and ONLY for tracked objects. Physics response gate calls
// getBoundingRadius directly (flag cleared) — always sees true radius.
//
// Four variants hooked to cover all object classes:
//   0x08165630  BCompositeObject<IPlayerObject>::getBoundingRadius
//   0x08194600  BCompositeObject<ICompositeObject>::getBoundingRadius
//   0x08193860  BObject<IPlayerObject>::getBoundingRadius      <- NEW
//   0x08195c60  BObject<ICompositeObject>::getBoundingRadius   <- NEW
// All return longdouble via x87 ST0, __thiscall (this on stack).
//
//   0x0819c590  ObjectManager::updateObjectInCuller(this, IObject*)
// ---------------------------------------------------------------------------

static Hook g_hook_radius1;
static Hook g_hook_radius2;
static Hook g_hook_radius3;
static Hook g_hook_radius4;
static Hook g_hook_culler;


typedef long double (BF_THISCALL *fn_radius_t)(void *);
static fn_radius_t g_orig_radius1;
static fn_radius_t g_orig_radius2;
static fn_radius_t g_orig_radius3;
static fn_radius_t g_orig_radius4;

// Defined further down; needed here to resolve a culled child back to the
// recorded PCO root (the key record_position / detour_objobj use).
static int *get_root_parent(int *obj);

// ---------------------------------------------------------------------------
// Debug logging (defined here so radius_enlarge below can use DBG)
// ---------------------------------------------------------------------------
#define LATENCY_DEBUG 1

#if LATENCY_DEBUG
#ifdef _WIN32
#define LATENCY_DEBUG_PATH "latency_debug.log"        /* the server folder, next to bf42patch.log */
#else
#define LATENCY_DEBUG_PATH "/tmp/latency_debug.log"
#endif
static FILE *g_dbg = nullptr;
static inline void dbg_open() {
    if (!g_dbg) g_dbg = fopen(LATENCY_DEBUG_PATH, "w");
}
#define DBG(...) do { \
    ::gprintf(__VA_ARGS__); fflush(stdout); \
    if (::g_log_enabled.load(std::memory_order_relaxed) && g_dbg) { fprintf(g_dbg, __VA_ARGS__); fflush(g_dbg); } \
} while(0)
#else
#define DBG(...)
#endif

static long double radius_enlarge(void *self, long double r)
{
    if (!g_compensation_enabled.load(std::memory_order_relaxed)) return r;
    // Enlarge in two contexts: while the culler inserts THIS object (so the
    // enlarged sphere registers in the node), and while the broad-phase query
    // is running (so getDirectionObjects' segment test sees the enlarged radius
    // and doesn't cull the displaced object back out). The physics response
    // gate is neither, so it still sees true r.
    bool in_cull  = (self == g_culler_update_obj);
    bool in_query = g_in_broad_query.load(std::memory_order_relaxed);
    if (!in_cull && !in_query) return r;

    float swept = 0.0f;
    bool  matched_root = false;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        // The culler may be updating a child/sub-object of the tank, while
        // record_position keyed the ring under the PCO root (same identity
        // detour_objobj rewinds). Try self, then fall back to the root parent
        // so the enlargement lands on the record the broad phase / rewind use.
        auto it = g_mobiles.find((uintptr_t)self);
        if (it == g_mobiles.end()) {
            int *root = get_root_parent((int *)self);
            if (root && root != (int *)self) {
                it = g_mobiles.find((uintptr_t)root);
                matched_root = (it != g_mobiles.end());
            }
        }
        if (it == g_mobiles.end()) return r;
        MobileRecord &rec = it->second;
        rec.last_radius = (float)r;

        if (g_swept_radius_enabled.load(std::memory_order_relaxed) && rec.writes > 1) {
            // Per-record window: soldier vs vehicle rules and the vehicle-type
            // cap/fraction, so the enlargement matches what the rewind can do.
            float window_s = max_window_s(rec);
            float smin = g_swept_min_s.load(std::memory_order_relaxed);
            if (smin > window_s) window_s = smin;     // swept_radius_min_s

            // Number of frames the rewind can reach this turn. +1 so we also
            // cover slot_a at the deepest blend point in get_latency_position.
            int frames = (int)ceilf(window_s * get_sim_fps()) + 1;
            int avail  = (int)rec.writes - 1;
            if (frames > avail)         frames = avail;
            if (frames > (int)rec.cap - 1) frames = (int)rec.cap - 1;

            uint32_t cur_idx = (rec.write_idx - 1) & rec.mask;
            const Vec3 cur = rec.ring[cur_idx];

            // Radius of the sphere centred on the CURRENT position that
            // encloses every position the object actually occupied during the
            // rewind window. The narrow-phase rewind lands on the segment
            // between two recorded samples, so this sphere is guaranteed to
            // contain it. Robust to stop/start/turn, unlike speed*window:
            // a tank that sat still then drove off still has its parked spot
            // inside this radius for the whole window, so the broad phase
            // keeps forwarding it and the rewind can place it back there.
            for (int k = 1; k <= frames; ++k) {
                uint32_t idx = (cur_idx - k) & rec.mask;
                float dx = cur.x - rec.ring[idx].x;
                float dy = cur.y - rec.ring[idx].y;
                float dz = cur.z - rec.ring[idx].z;
                float d  = sqrtf(dx*dx + dy*dy + dz*dz);
                if (d > swept) swept = d;
            }
        }
        rec.last_swept = swept;   // record actual enlargement for the [rewind] log
    }

    // Throttled view of the enlargement actually being baked into the culler,
    // so you can watch it grow at cull time (not just at shot time).
#if LATENCY_DEBUG
    {
        static uint32_t s_n = 0;
        if (swept > 0.0f && (s_n++ & 63) == 0)
            DBG("[radius]  self=%p%s ctx=%s base_r=%.2f swept=+%.2f -> eff_r=%.2f\n",
                self, matched_root ? " (via root)" : "",
                in_query ? "QUERY" : "cull",
                (double)r, swept, (double)r + swept);
    }
#endif

    return r + (long double)swept;
}

static long double BF_THISCALL detour_radius1(void *self){ return radius_enlarge(self, g_orig_radius1(self)); }
static long double BF_THISCALL detour_radius2(void *self){ return radius_enlarge(self, g_orig_radius2(self)); }
static long double BF_THISCALL detour_radius3(void *self){ return radius_enlarge(self, g_orig_radius3(self)); }
static long double BF_THISCALL detour_radius4(void *self){ return radius_enlarge(self, g_orig_radius4(self)); }

// ---------------------------------------------------------------------------
// Hook 5: ObjectManager::updateObjectInCuller @ 0x0819c590
// ---------------------------------------------------------------------------
typedef int (BF_THISCALL *fn_culler_t)(int *, int *);
static fn_culler_t g_orig_culler;

static int BF_THISCALL detour_culler(int *self, int *obj)
{
    void *prev = g_culler_update_obj;
    g_culler_update_obj = obj;
    int ret = g_orig_culler(self, obj);
    g_culler_update_obj = prev;
    return ret;
}

// ---------------------------------------------------------------------------
// Hook 7: getCollisionObjects @ 0x0825d5c0  (broad-phase candidate injection)
//
// THE FIX for displaced vehicles. The broad phase is a center-cell grid:
// getCollisionObjects asks objectManager (+0x44) for objects whose CURRENT
// grid cell the shot segment crosses, and fills the global candidate vector
// `objectVector`. A tank rewound to where it stood seconds ago lives in a
// different cell, so it never makes the list and checkObjectVsObject is never
// called for it — no radius growth can fix that (one object = one cell handle).
//
// So after the engine fills the list, we append every tracked vehicle. The
// driver's existing loop (checkObjectVsObjects) then runs checkObjectVsObject
// on each, and our Hook 2 detour rewinds them to the shooter's past frame.
// The engine itself decides hit/miss against the rewound position, so a tank
// near a vehicle it isn't really touching is simply rejected by the hit test.
//
// Gated to player-fired projectiles only: a projectile has a valid shooter
// player; a moving vehicle (which is itself tracked) does not, so vehicle-vs-
// vehicle sweeps are left untouched.
//
// objectVector is std::vector<IObject*> { _M_start, _M_finish, _M_eos } at:

static std::atomic<bool> g_broad_inject_enabled{false};   // OBSOLETE experiment: must default to false. Was true: after the
// conf key was removed (2026-12-08) it switched ON and crashed Midway co-op (stale object in objectVector).

typedef void (BF_THISCALL *fn_getcoll_t)(int *, float, float);
static fn_getcoll_t g_orig_getcoll;

// In-place append ONLY. The server is statically linked, so its heap is not
// ours — we must never realloc/free the engine's buffer. If the vector is at
// capacity we skip the overflow (rare; displaced-tank shots are in sparse
// areas with plenty of slack).
static inline bool objvec_push_inplace(int *obj)
{
    if (!bfaddr::latency::objectVector) return false;   // not ported (Windows)
    int **start  = *reinterpret_cast<int ***>(bfaddr::latency::objectVector + 0x0);
    int **finish = *reinterpret_cast<int ***>(bfaddr::latency::objectVector + 0x4);
    int **eos    = *reinterpret_cast<int ***>(bfaddr::latency::objectVector + 0x8);
    (void)start;
    if (finish >= eos) return false;          // no capacity — leave engine buffer alone
    *finish = obj;
    *reinterpret_cast<int ***>(bfaddr::latency::objectVector + 0x4) = finish + 1;
    return true;
}

static void BF_THISCALL detour_getcoll(int *mover, float a, float b)
{
    bool comp    = g_compensation_enabled.load(std::memory_order_relaxed);
    bool is_shot = comp && mover && (get_shooter_player(mover) != nullptr);

    // While the engine builds the candidate list for a player shot, let
    // radius_enlarge fire (via g_in_broad_query) so getDirectionObjects' segment
    // test sees enlarged radii and keeps displaced vehicles in. Save/restore to
    // be re-entrancy-safe. Gated to shots so vehicle physics sweeps are untouched.
    bool prev_q = g_in_broad_query.load(std::memory_order_relaxed);
    if (is_shot) g_in_broad_query.store(true, std::memory_order_relaxed);
    g_orig_getcoll(mover, a, b);
    g_in_broad_query.store(prev_q, std::memory_order_relaxed);

    if (!is_shot) return;
    if (!g_broad_inject_enabled.load(std::memory_order_relaxed)) return;

    static std::vector<int *> snap;   // collision runs single-threaded (main)
    snap.clear();
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_mobiles.count((uintptr_t)mover)) return;  // mover is a tracked vehicle, not a shot
        for (auto &kv : g_mobiles) {
            const MobileRecord &r = kv.second;
            if (r.is_vehicle && r.missed_frames == 0 && r.writes > 0)
                snap.push_back(reinterpret_cast<int *>(kv.first));
        }
    }
    for (int *v : snap) {
        if (!objvec_push_inplace(v)) break;   // hit capacity; stop
    }
}



/* Windows passes a second float (ret 0x10); pass every argument through. */
#ifdef _WIN32
typedef void (BF_THISCALL *fn_objobj_t)(int, int *, int *, float, float);
#  define OBJOBJ_EXTRA_PARAM , float param_5
#  define OBJOBJ_EXTRA_ARG   , param_5
#else
typedef void (*fn_objobj_t)(int, int *, int *, float);
#  define OBJOBJ_EXTRA_PARAM
#  define OBJOBJ_EXTRA_ARG
#endif
static fn_objobj_t g_orig_objobj;

static int *get_root_parent(int *obj)
{
    int *cur = obj;
    for (int i = 0; i < 32 && cur; ++i) {
        if (*(uint8_t *)((uint8_t *)cur + 7) & 2) return cur;
        int *parent = *(int **)((uint8_t *)cur + 0x50);
        if (!parent || parent == cur) return cur;
        cur = parent;
    }
    return cur;
}

static void BF_THISCALL detour_objobj(int result_buf, int *projectile, int *victim, float param_4
                                      OBJOBJ_EXTRA_PARAM)
{
    bool  compensated = false;
    float saved_x = 0, saved_y = 0, saved_z = 0;
    int   node = 0;
    uint32_t saved_flag = 0;
    bool     flag_modified = false;
    int     *flag_obj = nullptr;
    int     *child_dirtied = nullptr;
    uint32_t saved_child_flag = 0;
    Vec3     lp_dbg = {0, 0, 0};
    bool     have_lp = false;
    Mat3     saved_rot;            // live orientation, restored after the test
    Mat3     lp_rot_dbg;           // rewound orientation, for the posttest log
    bool     rot_written = false;

    do {
        if (!victim || !projectile) break;
        if (!g_compensation_enabled.load(std::memory_order_relaxed)) break;

        int *target = victim;
        bool use_root = g_use_root_parent.load(std::memory_order_relaxed);
        if (use_root) {
            int *root = get_root_parent(victim);
            if (root) target = root;
        }

        std::lock_guard<std::mutex> lk(g_mtx);
        auto it = g_mobiles.find((uintptr_t)target);
        if (it == g_mobiles.end() || it->second.write_idx == 0) break;

        // Only vehicles are rewound here. Soldiers (in or out of a vehicle)
        // are rewound inside the engine's own soldier path via
        // hook_getlatpos; anything else is left live.
        if (!it->second.is_vehicle) break;

        int *player = get_shooter_player(projectile);
        if (!player) break;

        // Don't rewind for bot/local shooters (no real latency) unless enabled.
        if (!g_compensate_bots.load(std::memory_order_relaxed) &&
            !shooter_is_remote(player)) break;

        float rw_secs = 0.0f;
        bool  rw_co   = false;
        Pose lp = rewind_pose(it->second, player, projectile_shooter_id(projectile),
                              g_compensate_rotation.load(std::memory_order_relaxed),
                              &rw_secs, &rw_co);
        lp_dbg = lp.pos; have_lp = true;

        node = obj_transform(target);
        if (!node) break;

        saved_x = *(float *)(node + 0x30);
        saved_y = *(float *)(node + 0x34);
        saved_z = *(float *)(node + 0x38);

        *(float *)(node + 0x30) = lp.pos.x;
        *(float *)(node + 0x34) = lp.pos.y;
        *(float *)(node + 0x38) = lp.pos.z;
        compensated = true;

        // Rewind orientation too (same node, basis at +0x00..0x28). The dirty
        // bit cleared below is what stops the engine recomposing this matrix
        // mid-test, so the rewound rotation reaches the narrow phase just like
        // the rewound position does.
        if (lp.has_rot) {
            node_read_rot(node, saved_rot);
            lp_rot_dbg = lp.rot;
            node_write_rot(node, lp.rot);
            rot_written = true;
        }

        if (g_clear_dirty_enabled.load(std::memory_order_relaxed)) {
            saved_flag    = *(uint32_t *)((uint8_t *)target + 4);
            flag_modified = true;
            flag_obj      = target;
            *(uint32_t *)((uint8_t *)target + 4) = saved_flag & 0xffefffff;
        }

        if (use_root && target != victim) {
            saved_child_flag = *(uint32_t *)((uint8_t *)victim + 4);
            child_dirtied    = victim;
            *(uint32_t *)((uint8_t *)victim + 4) =
                (saved_child_flag & ~0x10000u) | 0x100000u;
        }

#if LATENCY_DEBUG
        float dxr = saved_x - lp.pos.x;
        float dyr = saved_y - lp.pos.y;
        float dzr = saved_z - lp.pos.z;
        float disp = sqrtf(dxr*dxr + dyr*dyr + dzr*dzr);
        float rot_deg = rot_written ? rot_angle_deg(saved_rot, lp_rot_dbg) : 0.0f;

        float spd    = it->second.speed;
        float true_r = it->second.last_radius;

        float rewind_ms = rw_secs * 1000.0f;
        int   vt        = it->second.vtype;

        // ACTUAL enlargement applied at the last cull (set by radius_enlarge),
        // not the old speed*window estimate which the code never used.
        float swept = it->second.last_swept;
        float eff_r = true_r + swept;            // effective broad-phase radius
        bool  reach = (eff_r >= disp);           // does it cover the rewind point?

        DBG("[rewind] %s=%p %s disp=%.2f rot=%.1fdeg%s base_r=%.2f swept=+%.2f eff_r=%.2f "
            "speed=%.1f rewind=%.0fms%s -> %s | broad-phase %s\n",
            (use_root && target != victim) ? "root" : "victim",
            target, vt_valid(vt) ? kVTNames[vt] : "?",
            disp, rot_deg, rot_written ? "" : "(off)",
            true_r, swept, eff_r, spd, rewind_ms,
            rw_co ? " (co-moving: relative)" : "",
            (disp > true_r) ? "REWOUND (needs enlargement)"
                            : "rewound (within base radius)",
            reach ? "OK (reaches rewind point)"
                  : "TOO SMALL <== enlargement missing/insufficient");
#endif
    } while (false);

    // Expose the projectile to hook_getlatpos (engine soldier path), which is
    // called from inside the original and only gets (soldier, IPlayer*).
    int *prev_proj = g_cur_projectile;
    g_cur_projectile = projectile;
    g_orig_objobj(result_buf, projectile, victim, param_4 OBJOBJ_EXTRA_ARG);
    g_cur_projectile = prev_proj;

#if LATENCY_DEBUG
    if (compensated && have_lp) {
        // Did our patched position survive into the engine's hit test, or did
        // getMatrix() re-derive the matrix from the live position mid-test?
        float nx = *(float *)(node + 0x30);
        float ny = *(float *)(node + 0x34);
        float nz = *(float *)(node + 0x38);
        float drift = sqrtf((nx - lp_dbg.x) * (nx - lp_dbg.x) +
                            (ny - lp_dbg.y) * (ny - lp_dbg.y) +
                            (nz - lp_dbg.z) * (nz - lp_dbg.z));

        // Rotation drift: did the rewound orientation survive into the test, or
        // did the engine recompute the matrix? Mirrors the position check.
        float rot_drift = 0.0f;
        if (rot_written) {
            Mat3 now_rot; node_read_rot(node, now_rot);
            rot_drift = rot_angle_deg(now_rot, lp_rot_dbg);
        }

        // result_buf+0x20 = closest-hit object so far (set by checkObjectVsObject).
        void *hit = *reinterpret_cast<void **>((uintptr_t)result_buf + 0x20);
        DBG("[posttest] victim=%p pos=%s rot=%s  hit_obj=%p%s\n",
            victim,
            drift > 0.05f ? "LOST (matrix recomputed mid-test!)" : "held",
            !rot_written ? "off"
                         : (rot_drift > 0.5f ? "LOST (matrix recomputed mid-test!)" : "held"),
            hit,
            (hit == (void *)victim) ? "  <== recorded as HIT" : "");
    }
#endif

    if (compensated) {
        *(float *)(node + 0x30) = saved_x;
        *(float *)(node + 0x34) = saved_y;
        *(float *)(node + 0x38) = saved_z;
        if (rot_written) node_write_rot(node, saved_rot);
    }
    if (flag_modified && flag_obj) {
        *(uint32_t *)((uint8_t *)flag_obj + 4) = saved_flag;
    }
    if (child_dirtied) {
        *(uint32_t *)((uint8_t *)child_dirtied + 4) = saved_child_flag;
    }
}

// ---------------------------------------------------------------------------
// Hook 8: soldier lag compensation — replaces the engine's
//         BFSoldier::getLatencyPosition call inside checkObjectVsObject.
// ---------------------------------------------------------------------------
// The engine, for a soldier victim hit by a projectile with a valid shooter:
//     node = soldier->getTransform();  save node+0x30/34/38
//     node+0x30.. = *getLatencyPosition(soldier, shooterPlayer)   <-- this call
//     narrow-phase hit test;           restore node+0x30/34/38
// We re-point the CALL (bfaddr::latency::getLatPosCall) here. Same calling
// convention (GCC thiscall == cdecl with `this` first), returns a pointer to 3
// floats that the engine copies immediately. The engine restores the node
// itself, so nothing to undo here.
typedef float *(BF_THISCALL *fn_getlatpos_t)(int *, int *);
static bool  g_latpos_hooked = false;
static float g_sol_out[3];

// Map point p rigidly from the vehicle's live pose to its rewound pose.
// Transform node rows are the basis axes (row 2 = forward, as used by the
// engine's own explosion-direction test), translation at +0x30:
//   world = o.x*r0 + o.y*r1 + o.z*r2 + t
static Vec3 rigid_move(const Vec3 &p,
                       const Vec3 &t_live, const Mat3 &r_live,
                       const Vec3 &t_rew,  const Mat3 &r_rew, bool use_rot)
{
    Vec3 d = { p.x - t_live.x, p.y - t_live.y, p.z - t_live.z };
    if (!use_rot) return { t_rew.x + d.x, t_rew.y + d.y, t_rew.z + d.z };
    float ox = v_dot(d, r_live.r0), oy = v_dot(d, r_live.r1), oz = v_dot(d, r_live.r2);
    Vec3 w = t_rew;
    w = v_axpy(w, r_rew.r0, ox);
    w = v_axpy(w, r_rew.r1, oy);
    w = v_axpy(w, r_rew.r2, oz);
    return w;
}

static float *BF_THISCALL hook_getlatpos(int *soldier, int *player)
{
    int mode = g_soldier_mode.load(std::memory_order_relaxed);
    // Master switch off -> behave exactly like the unpatched server.
    if (mode == SOL_ENGINE ||
        !g_compensation_enabled.load(std::memory_order_relaxed)) {
        auto orig = reinterpret_cast<fn_getlatpos_t>(bfaddr::latency::getLatPosFn);
        return orig(soldier, player);
    }

    // Live position = what the engine itself returns when it does not rewind
    // (soldier vfunc +0x38, getPosition).
    typedef float *(BF_THISCALL *getPos_t)(int *);
    float *live = vfn<getPos_t>(soldier, A::objPositionSlot)(soldier);
    g_sol_out[0] = live[0]; g_sol_out[1] = live[1]; g_sol_out[2] = live[2];

    if (mode == SOL_OFF || !player) return g_sol_out;

    // Same shooter gate as the engine (IPlayer vfunc +0x54), so the set of
    // shots that get compensated is unchanged from vanilla...
    typedef char (BF_THISCALL *pchk_t)(int *);
    if (!vfn<pchk_t>(player, A::plIsRemoteSlot)(player)) return g_sol_out;
    // ...plus the patch's own bot rule.
    if (!g_compensate_bots.load(std::memory_order_relaxed) &&
        !shooter_is_remote(player)) return g_sol_out;

    int  shooter_id = projectile_shooter_id(g_cur_projectile);
    bool want_rot   = g_compensate_rotation.load(std::memory_order_relaxed);
    int  parent     = *(int *)((uint8_t *)soldier + 0x50);

    const Vec3 live_v = { live[0], live[1], live[2] };
    Vec3  out    = live_v;
    float secs   = 0.0f;
    bool  co     = false;
    int  *veh    = nullptr;

    {
        std::lock_guard<std::mutex> lk(g_mtx);

        if (parent == 0) {
            // On foot: the soldier's own history.
            auto it = g_mobiles.find((uintptr_t)soldier);
            if (it == g_mobiles.end() || it->second.writes < 2) {
                // No patch history (yet): fall back to the engine's own
                // rewind rather than silently dropping compensation.
                auto orig = reinterpret_cast<fn_getlatpos_t>(bfaddr::latency::getLatPosFn);
                return orig(soldier, player);
            }
            Pose p = rewind_pose(it->second, player, shooter_id, false, &secs, &co);
            out = p.pos;
        } else {
            // Inside a vehicle: never rewind on his own (that is what made
            // occupants shootable out of the hull). Apply the vehicle's rewind
            // as a rigid move, so he inherits the vehicle's cap/fraction and
            // co-moving rule. Vehicle not rewound -> soldier stays live.
            veh = root_of(soldier);
            if (!veh || veh == soldier) return g_sol_out;
            auto it = g_mobiles.find((uintptr_t)veh);
            if (it == g_mobiles.end() || !it->second.is_vehicle ||
                it->second.writes < 2) return g_sol_out;

            Pose vp = rewind_pose(it->second, player, shooter_id, want_rot, &secs, &co);

            int node = obj_transform(veh);
            if (!node) return g_sol_out;
            Vec3 t_live = { *(float *)(node + 0x30), *(float *)(node + 0x34),
                            *(float *)(node + 0x38) };
            Mat3 r_live; node_read_rot(node, r_live);
            out = rigid_move(live_v, t_live, r_live, vp.pos,
                             vp.has_rot ? vp.rot : r_live, vp.has_rot);
        }
    }

    if (!std::isfinite(out.x) || !std::isfinite(out.y) || !std::isfinite(out.z))
        return g_sol_out;
    g_sol_out[0] = out.x; g_sol_out[1] = out.y; g_sol_out[2] = out.z;

#if LATENCY_DEBUG
    {
        static uint32_t s_n = 0;
        if ((s_n++ & 15) == 0) {
            float dx = out.x - live_v.x, dy = out.y - live_v.y, dz = out.z - live_v.z;
            DBG("[soldier] sol=%p %s veh=%p rewind=%.0fms disp=%.2f%s\n",
                soldier, parent ? "IN-VEHICLE" : "on-foot", veh,
                secs * 1000.0f, sqrtf(dx*dx + dy*dy + dz*dz),
                co ? " (co-moving: relative)" : "");
        }
    }
#endif
    return g_sol_out;
}

// Re-point the engine's single `CALL getLatencyPosition` at hook_getlatpos.
// Verifies the original bytes first; on mismatch nothing is written and the
// engine's own soldier comp keeps running (with a loud warning).
static bool install_latpos_call()
{
    uint8_t *site = reinterpret_cast<uint8_t *>(bfaddr::latency::getLatPosCall);
    int32_t  rel;
    memcpy(&rel, site + 1, 4);
    uintptr_t target = (uintptr_t)site + 5 + rel;
    if (site[0] != 0xE8 || target != bfaddr::latency::getLatPosFn) {
        ::gfprintf(stderr, "[latency] Hook 8: unexpected bytes at 0x%08" PRIxPTR
                   " (op=%02x target=0x%08" PRIxPTR ") — soldier hook NOT installed,"
                   " engine soldier lag-comp stays active\n",
                   bfaddr::latency::getLatPosCall, site[0], target);
        return false;
    }
    if (set_prot((uintptr_t)site, 5, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        ::gfprintf(stderr, "[latency] Hook 8: cannot make the call site writable\n");
        return false;
    }
    int32_t nrel = (int32_t)((uintptr_t)&hook_getlatpos - ((uintptr_t)site + 5));
    memcpy(site + 1, &nrel, 4);
    return true;
}

// ---------------------------------------------------------------------------
// Hook 2b: ResponsePhysics::checkObjectVsObject — bomb / non-point-physics
// projectile lag comp.
//
// The point-physics path (Hook 2, bfaddr::latency::checkObj) rewinds the victim natively
// (engine getLatencyPosition) when a projectile hits it. Bombs lack point
// physics and instead reach this sibling, which performs collision RESPONSE and
// never rewinds — so a bomb registers against where a moving target IS on the
// server, not where the shooter saw it. We wrap this function and, when one of
// the two objects is a projectile (CID_ProjectileTemplate — the CID the engine
// itself checks here twice: the soldier-vs-projectile early-out and the contact
// filter), rewind the OTHER object (the victim) to the shooter's past position
// for the duration of the call, then restore it. Same machinery as
// detour_objobj; only the victim's transform position (node+0x30/34/38) is read
// for collision geometry here — the impulse/velocity response is applied to the
// physics node, not written back to the transform we touch — so save/restore is
// safe. Gated on g_compensate_bombs.
typedef void (BF_THISCALL *fn_resp_t)(void *, int *, int *, float, float);
static fn_resp_t g_orig_resp;

// CID of an object via template (obj+0x4c) -> template vtable[3] (getCID).
static inline int object_cid(int *obj)
{
    if (!obj) return 0;
    int *tmpl = *(int **)((uint8_t *)obj + 0x4c);
    if (!tmpl) return 0;
    int *tvt = *(int **)tmpl;
    if (!tvt) return 0;
    auto getCID = reinterpret_cast<obj_int_t>(tvt[3]);
    if (!getCID) return 0;
    return getCID(tmpl);
}

static void BF_THISCALL detour_resp(void *thisptr, int *a, int *b, float f4, float f5)
{
    bool  compensated = false;
    float saved_x = 0, saved_y = 0, saved_z = 0;
    int   node = 0;
    uint32_t saved_flag = 0;
    bool     flag_modified = false;
    int     *flag_obj = nullptr;
#if LATENCY_DEBUG
    Vec3  lp_dbg{};
    int  *victim_dbg = nullptr;
    bool  have_lp = false;
#endif

    do {
        if (!a || !b) break;
        if (!g_compensation_enabled.load(std::memory_order_relaxed)) break;
        if (!g_compensate_bombs.load(std::memory_order_relaxed)) break;

        // Identify projectile vs victim by CID. The projectile can be either
        // argument; if neither is a projectile, leave the call untouched so
        // ordinary object-vs-object response physics is unaffected.
        int proj_cid = *(int *)bfaddr::latency::cidProjectile;
        int *projectile = nullptr, *victim = nullptr;
        if      (object_cid(a) == proj_cid) { projectile = a; victim = b; }
        else if (object_cid(b) == proj_cid) { projectile = b; victim = a; }
        else break;

        std::lock_guard<std::mutex> lk(g_mtx);
        auto it = g_mobiles.find((uintptr_t)victim);
        if (it == g_mobiles.end() || it->second.write_idx == 0) break;

        // Soldiers: the engine's soldier path (and hook_getlatpos) doesn't run
        // for bombs, so rewind them here only in soldier_comp_mode=patch and
        // only when on foot (in-vehicle soldiers are never recorded). Other
        // non-vehicle objects are left live.
        if (!it->second.is_vehicle) {
            if (!it->second.is_soldier) break;
            if (g_soldier_mode.load(std::memory_order_relaxed) != SOL_PATCH) break;
            if (*(int *)((uint8_t *)victim + 0x50) != 0) break;
        }

        int *player = get_shooter_player(projectile);
        if (!player) break;
        if (!g_compensate_bots.load(std::memory_order_relaxed) &&
            !shooter_is_remote(player)) break;

        // Bomb path rewinds position only (see the file-top note on why the
        // response path can't safely carry a rewound transform yet).
        Pose lp = get_latency_position(it->second, player,
                                       projectile_shooter_id(projectile));

        node = obj_transform(victim);
        if (!node) break;

        saved_x = *(float *)(node + 0x30);
        saved_y = *(float *)(node + 0x34);
        saved_z = *(float *)(node + 0x38);
        *(float *)(node + 0x30) = lp.pos.x;
        *(float *)(node + 0x34) = lp.pos.y;
        *(float *)(node + 0x38) = lp.pos.z;
        compensated = true;

        if (g_clear_dirty_enabled.load(std::memory_order_relaxed)) {
            saved_flag    = *(uint32_t *)((uint8_t *)victim + 4);
            flag_modified = true;
            flag_obj      = victim;
            *(uint32_t *)((uint8_t *)victim + 4) = saved_flag & 0xffefffff;
        }

#if LATENCY_DEBUG
        lp_dbg     = lp.pos;
        victim_dbg = victim;
        have_lp    = true;

        float dxr = saved_x - lp.pos.x, dyr = saved_y - lp.pos.y, dzr = saved_z - lp.pos.z;
        float disp = sqrtf(dxr*dxr + dyr*dyr + dzr*dzr);
        float rewind_ms = rewind_seconds(it->second, player,
                                         projectile_shooter_id(projectile)) * 1000.0f;

        // disp is the smoking gun: a large displacement on a bomb-vs-vehicle
        // contact is what feeds the phantom-penetration impulse that launches
        // the victim under the current whole-function wrap.
        DBG("[bomb-rewind] victim=%p proj=%p %s disp=%.2f base_r=%.2f "
            "speed=%.1f rewind=%.0fms\n",
            victim, projectile, it->second.is_vehicle ? "veh" : "sol",
            disp, it->second.last_radius, it->second.speed, rewind_ms);
#endif
    } while (false);

    g_orig_resp(thisptr, a, b, f4, f5);

#if LATENCY_DEBUG
    if (compensated && have_lp) {
        // Did the transform we rewound survive the call, or did the response
        // path overwrite the victim's position mid-flight?
        float nx = *(float *)(node + 0x30);
        float ny = *(float *)(node + 0x34);
        float nz = *(float *)(node + 0x38);
        float drift = sqrtf((nx - lp_dbg.x) * (nx - lp_dbg.x) +
                            (ny - lp_dbg.y) * (ny - lp_dbg.y) +
                            (nz - lp_dbg.z) * (nz - lp_dbg.z));
        DBG("[bomb-posttest] victim=%p rewind=%s\n",
            victim_dbg,
            drift > 0.05f ? "LOST (position overwritten during response)"
                          : "held");
    }
#endif

    if (compensated) {
        *(float *)(node + 0x30) = saved_x;
        *(float *)(node + 0x34) = saved_y;
        *(float *)(node + 0x38) = saved_z;
    }
    if (flag_modified && flag_obj) {
        *(uint32_t *)((uint8_t *)flag_obj + 4) = saved_flag;
    }
}

// ---------------------------------------------------------------------------
// Eviction thread
// ---------------------------------------------------------------------------
static constexpr uint32_t EVICT_FRAMES     = 14;
static constexpr uint32_t FRAMES_PER_CYCLE = 15;

static void evict_thread()
{
    while (true)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        std::lock_guard<std::mutex> lk(g_mtx);

#if LATENCY_DEBUG
        // Tracked-object census — use this to debug the recorder: with the
        // mobile recorder you should see vehicles AND soldiers; if you switch
        // to the physnode recorder and the count drops to ~0, that recorder
        // isn't feeding the ring (wrong owner pointer / soldier filter / hook
        // not firing).
        {
            size_t total = g_mobiles.size(), veh = 0, sol = 0, fresh = 0;
            for (auto &kv : g_mobiles) {
                if (kv.second.is_vehicle)      ++veh;
                if (kv.second.is_soldier)      ++sol;
                if (kv.second.missed_frames == 0) ++fresh;
            }
            DBG("[tracked] total=%zu vehicles=%zu soldiers=%zu other=%zu fresh_this_cycle=%zu\n",
                total, veh, sol, total - veh - sol, fresh);
        }
#endif

        // Full per-object state dump to the terminal (conf: tracked_dump_enabled).
        // Prints the newest recorded position and the full rotation basis for
        // every tracked object. Straight to stdout so it shows on the console
        // regardless of the debug-log toggle.
        if (g_tracked_dump.load(std::memory_order_relaxed)) {
            ::gprintf("[dump] ==== tracked objects: %zu ====\n", g_mobiles.size());
            for (auto &kv : g_mobiles) {
                const MobileRecord &r = kv.second;
                if (r.cap == 0) continue;
                uint32_t cur = (r.write_idx - 1) & r.mask;
                const Vec3 &p = r.ring[cur];
                const Mat3 &m = r.rot[cur];
                float yaw = atan2f(-m.r0.z, m.r0.x) * 57.29578f;  // approx, convention-dependent
                ::gprintf("[dump] obj=0x%08" PRIxPTR " %s %s writes=%u miss=%u spd=%.1f\n"
                          "[dump]   pos=(%.2f, %.2f, %.2f)  yaw~%.1fdeg\n"
                          "[dump]   r0=(%.4f, %.4f, %.4f)\n"
                          "[dump]   r1=(%.4f, %.4f, %.4f)\n"
                          "[dump]   r2=(%.4f, %.4f, %.4f)\n",
                          kv.first, r.is_vehicle ? "veh" : r.is_soldier ? "sol" : "other",
                          vt_valid(r.vtype) ? kVTNames[r.vtype] : "-",
                          r.writes, r.missed_frames, r.speed,
                          p.x, p.y, p.z, yaw,
                          m.r0.x, m.r0.y, m.r0.z,
                          m.r1.x, m.r1.y, m.r1.z,
                          m.r2.x, m.r2.y, m.r2.z);
            }
            fflush(stdout);
        }

        for (auto it = g_mobiles.begin(); it != g_mobiles.end(); )
        {
            if (it->second.missed_frames == 0) {
                it->second.missed_frames = FRAMES_PER_CYCLE;
                ++it;
            } else {
                it->second.missed_frames += FRAMES_PER_CYCLE;
                it = (it->second.missed_frames >= EVICT_FRAMES)
                     ? g_mobiles.erase(it) : ++it;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------

static std::string trim(const std::string &s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    size_t b = s.find_last_not_of(" \t\r\n");
    return (a == std::string::npos) ? "" : s.substr(a, b - a + 1);
}

// Overwrite an engine float constant. These live in a data page that may be
// read-only, so mprotect it first. Used only for the soldier-side knobs.
static void write_game_float(uintptr_t addr, float val)
{
    if (set_prot(addr, sizeof(float), PROT_READ | PROT_WRITE | PROT_EXEC) == 0)
        *(float *)addr = val;
}

/* A number from bf42patch.conf. Throws (caught per line by the parser) on text
 * that is not a number and on nan / inf, which std::stof would accept. */
static float conf_float(const std::string &v)
{
    float f = std::stof(v);
    if (!std::isfinite(f)) throw std::invalid_argument("not a finite number");
    return f;
}

static void apply_config(bool log)
{
#ifndef _WIN32   /* on Windows main.cpp's reload_conf reloads the other parts */
    ::read_logging_flag();   /* live logging_enabled toggle */
    ::net::reload();         /* live net_* connection-throughput keys */
    ::killcredit::reload();  /* live vehicle_kill_credit_* keys */
    ::joinspeed::reload();   /* live join_* keys */
    ::aifix::reload();       /* live ai_projectile_fix_enabled */
    ::mapvote::reload();     /* live mapvote_* entries */
    ::plusver::reload_kick(::g_conf_path_shared);   /* live client_kick rules */
#endif
    std::ifstream f(::g_conf_path_shared);
    if (!f.is_open()) return;

    bool  comp     = g_compensation_enabled.load();
    bool  lat_ovr  = g_latency_override.load();
    float lat_val  = g_latency_value.load();
    bool  swept_r  = g_swept_radius_enabled.load();
    bool  rec_mob  = g_rec_mobile_enabled.load();
    bool  rec_phys = g_rec_physnode_enabled.load();
    bool  comp_bots = g_compensate_bots.load();
    int   sol_mode  = g_soldier_mode.load();
    bool  sol_mode_set = false, legacy_comp_sol = false, legacy_comp_sol_val = false;
    float co_tol    = g_comove_tol.load();
    float co_min    = g_comove_min.load();
    bool  gun_rel   = g_gunner_rel.load();
    float vt_max [VT_COUNT];
    float vt_frac[VT_COUNT];
    for (int i = 0; i < VT_COUNT; ++i) { vt_max[i] = -1.0f; vt_frac[i] = 1.0f; }  // reset each reload
    bool  comp_bomb = g_compensate_bombs.load();
    bool  comp_rot  = g_compensate_rotation.load();
    bool  dump_trk  = g_tracked_dump.load();
    float sol_lat   = g_soldier_latency_s.load();   // < 0  = leave engine default
    float sol_maxp  = g_soldier_max_ping_s.load();  // <= 0 = leave engine cap
    float sol_cap   = -1.0f;                         // soldier_max_rewind_s (missing = not set)
    float swept_min = 0.6f;                          // swept_radius_min_s (missing = default)

    std::string line;
    while (std::getline(f, line))
    {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = trim(line.substr(0, eq));
        std::string val = trim(line.substr(eq + 1));

        /* std::stof throws on a value that is not a number (a typo such as
         * "max_rewind_seconds = abc"); uncaught that ends the server. Skip the
         * line instead: the setting keeps its previous value. */
        try {

        if      (key == "vehicle_compensation_enabled")      comp     = (val == "true");
        /* old name of vehicle_compensation_enabled, still read for existing confs */
        else if (key == "mobile_compensation_enabled")       comp     = (val == "true");
        else if (key == "latency_override_enabled")          lat_ovr  = (val == "true");
        /* latency_vehicles_value; latency_value is the old name (still read). */
        else if (key == "latency_vehicles_value" ||
                 key == "latency_value")                     lat_val  = conf_float(val);
        else if (key == "swept_radius_enabled")              swept_r  = (val == "true");
        else if (key == "recorder_mobile_collision_enabled") rec_mob  = (val == "true");
        /* OBSOLETE (2026-12-08, probably): recorder_physics_node_enabled, clear_dirty_bit_enabled,
         * use_root_parent_enabled and broad_phase_inject_enabled were experiments from the early
         * ping-comp work. All four default to false and were removed from bf42patch.conf; the
         * working path is recorder_mobile_collision + swept_radius + the rewind in rewind_pose.
         * Still read so an old conf keeps working; a "true" is logged as obsolete. The code behind
         * them can be deleted once nobody reports a need for it. */
        else if (key == "recorder_physics_node_enabled")     rec_phys = (val == "true");
        else if (key == "clear_dirty_bit_enabled")           g_clear_dirty_enabled.store(val == "true");
        else if (key == "use_root_parent_enabled")           g_use_root_parent.store(val == "true");
        else if (key == "max_rewind_seconds")                g_max_rewind_s.store(conf_float(val));
        else if (key == "soldier_max_rewind_s")              sol_cap   = conf_float(val);
        else if (key == "swept_radius_min_s")                swept_min = conf_float(val);
        else if (key == "broad_phase_inject_enabled")        /* OBSOLETE, see above */ g_broad_inject_enabled.store(val == "true");
        else if (key == "compensate_bots_enabled")           comp_bots = (val == "true");
        /* Legacy: true -> soldier_comp_mode=patch, false -> engine.
         * soldier_comp_mode wins if both are present. */
        else if (key == "compensate_soldiers_enabled") {
            legacy_comp_sol = true; legacy_comp_sol_val = (val == "true");
        }
        else if (key == "soldier_comp_mode") {
            if      (val == "patch")  { sol_mode = SOL_PATCH;  sol_mode_set = true; }
            else if (val == "engine") { sol_mode = SOL_ENGINE; sol_mode_set = true; }
            else if (val == "off")    { sol_mode = SOL_OFF;    sol_mode_set = true; }
            else ::gfprintf(stderr, "[latency] soldier_comp_mode: unknown value '%s' "
                            "(use patch|engine|off)\n", val.c_str());
        }
        else if (key == "comoving_tolerance_m")              co_tol = conf_float(val);
        else if (key == "comoving_min_move_m")               co_min = conf_float(val);
        else if (key == "gunner_relative_rewind_enabled")    gun_rel = (val == "true" || val == "1");
        else if (key.compare(0, 21, "vehicle_max_rewind_s.") == 0 ||
                 key.compare(0, 22, "vehicle_comp_fraction.") == 0) {
            bool is_max = (key[8] == 'm');
            std::string vt = key.substr(key.find('.') + 1);
            int idx = -1;
            for (int i = 0; i < VT_COUNT; ++i)   // "VTFighter" or "Fighter"
                if (vt == kVTNames[i] || vt == kVTNames[i] + 2) { idx = i; break; }
            if (idx < 0)
                ::gfprintf(stderr, "[latency] %s: unknown vehicle type '%s'\n",
                           key.c_str(), vt.c_str());
            else if (is_max) vt_max [idx] = conf_float(val);
            else             vt_frac[idx] = conf_float(val);
        }
        else if (key == "compensate_bombs_enabled")          comp_bomb = (val == "true");
        else if (key == "rotation_compensation_enabled")     comp_rot  = (val == "true");
        else if (key == "tracked_dump_enabled")              dump_trk  = (val == "true");
        else if (key == "soldier_latency_value")             sol_lat   = conf_float(val);
        else if (key == "soldier_max_ping_s")                sol_maxp  = conf_float(val);
        else if (key == "soldier_bounding_radius")           g_soldier_bounding_radius.store(conf_float(val));
        else if (key == "per_player_latency_enabled")         g_per_player_latency.store(val == "true");
        } catch (const std::exception &) {
            ::gfprintf(stderr, "[latency] bf42patch.conf: bad value for %s: \"%s\" - line ignored, previous value kept\n",
                       key.c_str(), val.c_str());
        }
    }
#ifndef _WIN32
    ::chat::reload();   /* rules_line, private_commands, debug_commands_enabled */
#endif

    g_compensation_enabled.store(comp);
    g_latency_override.store(lat_ovr);
    g_latency_value.store(lat_val);
    g_swept_radius_enabled.store(swept_r);

    g_rec_mobile_enabled.store(rec_mob);
    g_rec_physnode_enabled.store(rec_phys);
    g_compensate_bots.store(comp_bots);
    if (!sol_mode_set && legacy_comp_sol)
        sol_mode = legacy_comp_sol_val ? SOL_PATCH : SOL_ENGINE;
    g_soldier_mode.store(sol_mode);
    g_comove_tol.store(co_tol);
    g_comove_min.store(co_min);
    g_gunner_rel.store(gun_rel);
    for (int i = 0; i < VT_COUNT; ++i) { g_vt_max[i].store(vt_max[i]); g_vt_frac[i].store(vt_frac[i]); }
    g_compensate_bombs.store(comp_bomb);
    g_compensate_rotation.store(comp_rot);
    g_tracked_dump.store(dump_trk);
    g_soldier_latency_s.store(sol_lat);
    g_soldier_max_ping_s.store(sol_maxp);
    g_soldier_max_rewind_s.store(sol_cap);
    if (!(swept_min >= 0.0f)) swept_min = 0.0f;
    if (swept_min > 10.0f) swept_min = 10.0f;
    g_swept_min_s.store(swept_min);

    // The vehicle latency override (lat_val) NO LONGER writes the soldier
    // constant. Soldiers keep the engine default unless you set the dedicated
    // soldier_* knobs below — fully separate from the vehicle path. (Reminder:
    // the engine's soldier ring is ~16 frames, so soldier rewind caps near
    // 0.47s at 30fps regardless of soldier_max_ping_s.)
    if (sol_lat  >= 0.0f) write_game_float(bfaddr::latency::soldierLatency,    sol_lat);
    if (sol_maxp >  0.0f) write_game_float(bfaddr::latency::maxPingSeconds, sol_maxp);

    // Soldier collision-mesh bounding radius: only on a binary that has the
    // constant (Hit Registration Patch); elsewhere that address is code and the
    // radius is calculated by the game. Takes effect on the next level load.
    static const bool bound_const = bfaddr::latency::soldierBoundRSite != 0 &&
        std::memcmp(reinterpret_cast<const void *>(bfaddr::latency::soldierBoundRSite),
                    bfaddr::latency::kSoldierBoundRCode,
                    sizeof bfaddr::latency::kSoldierBoundRCode) == 0;
    if (bound_const)
        write_game_float(bfaddr::latency::soldierBoundR, g_soldier_bounding_radius.load());
    else {
        static bool told = false;
        if (!told) {
            told = true;
            ::gprintf("[latency] soldier_bounding_radius: not used, this server binary calculates the radius itself\n");
        }
    }

    if (log) {
        ::gprintf("[latency] Config reloaded:\n");
        ::gprintf("[latency]   vehicle_compensation_enabled      = %s\n", comp     ? "true" : "false");
        ::gprintf("[latency]   latency_override_enabled          = %s\n", lat_ovr  ? "true" : "false");
        ::gprintf("[latency]   latency_vehicles_value            = %.3f\n", lat_val);
        ::gprintf("[latency]   per_player_latency_enabled        = %s\n", g_per_player_latency.load() ? "true" : "false");
        ::gprintf("[latency]   swept_radius_enabled              = %s\n", swept_r  ? "true" : "false");
        ::gprintf("[latency]   recorder_mobile_collision_enabled = %s\n", rec_mob  ? "true" : "false");
        if (rec_phys)                     ::gprintf("[latency]   recorder_physics_node_enabled     = true (OBSOLETE)\n");
        if (g_clear_dirty_enabled.load()) ::gprintf("[latency]   clear_dirty_bit_enabled           = true (OBSOLETE)\n");
        if (g_use_root_parent.load())     ::gprintf("[latency]   use_root_parent_enabled           = true (OBSOLETE)\n");
        ::gprintf("[latency]   max_rewind_seconds                = %.3f%s\n",
               g_max_rewind_s.load(), g_max_rewind_s.load() > 0.0f ? "" : " (using game cap)");
        if (g_broad_inject_enabled.load()) ::gprintf("[latency]   broad_phase_inject_enabled        = true (OBSOLETE)\n");
        ::gprintf("[latency]   compensate_bots_enabled           = %s\n", comp_bots ? "true" : "false");
        ::gprintf("[latency]   soldier_comp_mode                 = %s%s\n",
               sol_mode == SOL_PATCH ? "patch" : sol_mode == SOL_ENGINE ? "engine" : "off",
               g_latpos_hooked || sol_mode == SOL_ENGINE ? "" : " (hook not installed: engine is used)");
        ::gprintf("[latency]   comoving_tolerance_m              = %.2f%s\n",
               co_tol, co_tol > 0.0f ? "" : " (relative rewind off)");
        ::gprintf("[latency]   comoving_min_move_m               = %.2f\n", co_min);
        ::gprintf("[latency]   gunner_relative_rewind_enabled    = %s\n", gun_rel ? "true" : "false");
        for (int i = 0; i < VT_COUNT; ++i)
            if (vt_max[i] >= 0.0f || vt_frac[i] != 1.0f)
                ::gprintf("[latency]   %-15s max_rewind=%s%.3f  fraction=%.2f\n",
                       kVTNames[i], vt_max[i] >= 0.0f ? "" : "(none) ",
                       vt_max[i] >= 0.0f ? vt_max[i] : 0.0f, vt_frac[i]);
        ::gprintf("[latency]   compensate_bombs_enabled          = %s\n", comp_bomb ? "true" : "false");
        ::gprintf("[latency]   rotation_compensation_enabled     = %s\n", comp_rot  ? "true" : "false");
        ::gprintf("[latency]   tracked_dump_enabled              = %s\n", dump_trk  ? "true" : "false");
        ::gprintf("[latency]   soldier_latency_value             = %.3f%s\n",
               sol_lat,  sol_lat  >= 0.0f ? "" : " (engine default)");
        ::gprintf("[latency]   soldier_max_ping_s                = %.3f%s\n",
               sol_maxp, sol_maxp >  0.0f ? "" : " (engine cap)");
        ::gprintf("[latency]   soldier_bounding_radius           = %.2f\n", g_soldier_bounding_radius.load());
        if (sol_cap >= 0.0f)
            ::gprintf("[latency]   soldier_max_rewind_s              = %.3f\n", sol_cap);
        else
            ::gprintf("[latency]   soldier_max_rewind_s              = not set\n");
        ::gprintf("[latency]   swept_radius_min_s                = %.3f\n", swept_min);
        fflush(stdout);
    }
}

void reload() { apply_config(true); }

#ifdef _WIN32
/* Install one hook; hook::install checks the first bytes, so another exe gets
 * a log line instead of a broken function. */
template <typename F>
static bool win_hook(const char *label, std::uintptr_t at, const unsigned char *code,
                     std::size_t n, F detour, F *orig)
{
    void *tramp = nullptr;
    if (!at || !hook::install(at, reinterpret_cast<const void *>(detour), code, n, &tramp)) {
        ::gfprintf(stderr, "[latency] %s: not installed (unexpected code at 0x%08" PRIxPTR ")\n",
                   label, at);
        return false;
    }
    *orig = reinterpret_cast<F>(tramp);
    ::gprintf("[latency] %-42s OK @ 0x%08" PRIxPTR "\n", label, at);
    return true;
}

static void init_hooks_win()
{
    namespace L = bfaddr::latency;
    ::gprintf("[latency]   g_simulationFps = %.1f\n",  get_sim_fps());
    ::gprintf("[latency]   max ping cap    = %.3fs\n", get_max_ping_s());
    ::gprintf("[latency]   latency         = %.3f\n",  get_latency());

    {   /* Hook 1: the recorder, through the asm thunk */
        void *tramp = nullptr;
        if (hook::install(L::mobileUpdate, reinterpret_cast<const void *>(&lat_mobile_thunk),
                          L::kMobileUpdateCode, sizeof L::kMobileUpdateCode, &tramp)) {
            lat_mobile_orig = tramp;
            ::gprintf("[latency] %-42s OK @ 0x%08" PRIxPTR "\n", "Hook 1  (position recorder)", L::mobileUpdate);
        } else {
            ::gfprintf(stderr, "[latency] Hook 1 (position recorder): not installed "
                       "(unexpected code at 0x%08" PRIxPTR "): nothing is recorded\n", L::mobileUpdate);
        }
    }
    win_hook("Hook 2  (collision intercept)", L::checkObj, L::kCheckObjCode,
             sizeof L::kCheckObjCode, &detour_objobj, &g_orig_objobj);
    win_hook("Hook 2b (bomb collision intercept)", L::checkObjResp, L::kCheckObjRespCode,
             sizeof L::kCheckObjRespCode, &detour_resp, &g_orig_resp);
    win_hook("Hook 3  (radius BComposite<IPlayer>)", L::radius1, L::kRadius12Code,
             sizeof L::kRadius12Code, &detour_radius1, &g_orig_radius1);
    win_hook("Hook 4  (radius BComposite<ICompos>)", L::radius2, L::kRadius12Code,
             sizeof L::kRadius12Code, &detour_radius2, &g_orig_radius2);
    win_hook("Hook 3b (radius BObject)", L::radius3, L::kRadius3Code,
             sizeof L::kRadius3Code, &detour_radius3, &g_orig_radius3);
    /* radius4: the same function as radius3 in this exe. */
    win_hook("Hook 5  (culler update scope)", L::updateCuller, L::kUpdateCullerCode,
             sizeof L::kUpdateCullerCode, &detour_culler, &g_orig_culler);
    win_hook("Hook 7  (broad-phase query scope)", L::getCollisionObjects, L::kGetCollisionCode,
             sizeof L::kGetCollisionCode, &detour_getcoll, &g_orig_getcoll);
    if (g_rec_physnode_enabled.load())
        ::gprintf("[latency] recorder_physics_node_enabled: not available on Windows\n");
}
#endif

#ifndef _WIN32
static void config_watcher_thread()
{
    time_t last_mtime = 0;
    struct stat st;
    /* Seed last_mtime with the file's current mtime so the one-time load in
     * init() isn't immediately repeated by the first poll; only edits made
     * after startup trigger a reload. */
    if (stat(::g_conf_path_shared, &st) == 0) last_mtime = st.st_mtime;
    while (true)
    {
        struct timespec ts = {1, 0};
        nanosleep(&ts, nullptr);
        if (stat(::g_conf_path_shared, &st) != 0) continue;
        if (st.st_mtime == last_mtime)   continue;
        last_mtime = st.st_mtime;
        apply_config(true);
    }
}
#endif

// ---------------------------------------------------------------------------
// Entry point
// ---------------------------------------------------------------------------
void init()
{
    ::gprintf("[latency] Mobile ping compensation\n");
#if LATENCY_DEBUG
    dbg_open();
    DBG("[latency] Debug log opened: " LATENCY_DEBUG_PATH "\n");
#endif

    for (int i = 0; i < VT_COUNT; ++i) { g_vt_max[i].store(-1.0f); g_vt_frac[i].store(1.0f); }

    // Hook 8 first, so the config log below reports its real state.
    g_latpos_hooked = install_latpos_call();
    if (g_latpos_hooked)
        ::gprintf("[latency] Hook 8  (soldier getLatencyPosition)   OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::getLatPosCall);

    apply_config(true);
#ifdef _WIN32
    /* The shared watcher (common/conf_watch.cpp) calls latency::reload(). */
    init_hooks_win();
    std::thread(evict_thread).detach();
    ::gprintf("[latency] Ready.\n");
}
#else
    std::thread(config_watcher_thread).detach();

    ::gprintf("[latency]   g_simulationFps = %.1f\n",  get_sim_fps());
    ::gprintf("[latency]   max ping cap    = %.3fs\n", get_max_ping_s());
    ::gprintf("[latency]   latency         = %.3f\n",  get_latency());

    // Hook 1: position recorder
    g_orig_mobile = reinterpret_cast<fn_mobile_t>(g_hook_mobile.trampoline);
    if (install_hook(bfaddr::latency::mobileUpdate,
                     reinterpret_cast<void *>(detour_mobile), g_hook_mobile))
        ::gprintf("[latency] Hook 1  (position recorder)           OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::mobileUpdate);

    // Hook 2: collision intercept
    g_orig_objobj = reinterpret_cast<fn_objobj_t>(g_hook_objobj.trampoline);
    if (install_hook(bfaddr::latency::checkObj,
                     reinterpret_cast<void *>(detour_objobj), g_hook_objobj))
        ::gprintf("[latency] Hook 2  (collision intercept)         OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::checkObj);

    // Hook 2b: ResponsePhysics collision intercept (bombs / non-point projectiles)
    g_orig_resp = reinterpret_cast<fn_resp_t>(g_hook_resp.trampoline);
    if (install_hook(bfaddr::latency::checkObjResp,
                     reinterpret_cast<void *>(detour_resp), g_hook_resp))
        ::gprintf("[latency] Hook 2b (bomb collision intercept)     OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::checkObjResp);

    // Hook 3: radius BCompositeObject<IPlayerObject>
    g_orig_radius1 = reinterpret_cast<fn_radius_t>(g_hook_radius1.trampoline);
    if (install_hook(bfaddr::latency::radius1,
                     reinterpret_cast<void *>(detour_radius1), g_hook_radius1))
        ::gprintf("[latency] Hook 3  (radius BComposite<IPlayer>)  OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::radius1);

    // Hook 4: radius BCompositeObject<ICompositeObject>
    g_orig_radius2 = reinterpret_cast<fn_radius_t>(g_hook_radius2.trampoline);
    if (install_hook(bfaddr::latency::radius2,
                     reinterpret_cast<void *>(detour_radius2), g_hook_radius2))
        ::gprintf("[latency] Hook 4  (radius BComposite<ICompos>)  OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::radius2);

    // Hook 3b: radius BObject<IPlayerObject>  (was missing — caused radius=0.00)
    g_orig_radius3 = reinterpret_cast<fn_radius_t>(g_hook_radius3.trampoline);
    if (install_hook(bfaddr::latency::radius3,
                     reinterpret_cast<void *>(detour_radius3), g_hook_radius3))
        ::gprintf("[latency] Hook 3b (radius BObject<IPlayer>)     OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::radius3);

    // Hook 4b: radius BObject<ICompositeObject>  (was missing)
    g_orig_radius4 = reinterpret_cast<fn_radius_t>(g_hook_radius4.trampoline);
    if (install_hook(bfaddr::latency::radius4,
                     reinterpret_cast<void *>(detour_radius4), g_hook_radius4))
        ::gprintf("[latency] Hook 4b (radius BObject<ICompos>)     OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::radius4);

    // Hook 5: updateObjectInCuller scope gate
    g_orig_culler = reinterpret_cast<fn_culler_t>(g_hook_culler.trampoline);
    if (install_hook(bfaddr::latency::updateCuller,
                     reinterpret_cast<void *>(detour_culler), g_hook_culler))
        ::gprintf("[latency] Hook 5  (culler update scope)         OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::updateCuller);

    // Hook 7: broad-phase candidate injection (the displaced-vehicle fix)
    g_orig_getcoll = reinterpret_cast<fn_getcoll_t>(g_hook_getcoll.trampoline);
    if (install_hook(bfaddr::latency::getCollisionObjects,
                     reinterpret_cast<void *>(detour_getcoll), g_hook_getcoll))
        ::gprintf("[latency] Hook 7  (broad-phase injection)        OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::getCollisionObjects);

    // Hook 6: PhysicsNode::updatePositionalPhysics (opt-in)
    if (g_rec_physnode_enabled.load()) {
        g_orig_physnode = reinterpret_cast<fn_physnode_t>(g_hook_physnode.trampoline);
        if (install_hook(bfaddr::latency::physNode,
                         reinterpret_cast<void *>(detour_physnode), g_hook_physnode))
            ::gprintf("[latency] Hook 6  (physnode recorder)           OK @ 0x%08" PRIxPTR "\n", bfaddr::latency::physNode);
    } else {
        ::gprintf("[latency] Hook 6  (physnode recorder)           not installed (disabled)\n");
    }

    std::thread(evict_thread).detach();
    ::gprintf("[latency] Ready.\n");
}
#endif

} // namespace latency
