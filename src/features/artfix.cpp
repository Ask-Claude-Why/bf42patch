/*
 * bf42patch — ARTILLERY GHOST FIX / VEHICLE LOGGING  (definitions)
 *
 * Artillery vehicles are always sent to every player (also outside view
 * distance), and vehicle enter / exit is logged.
 *
 * Windows (BF1942_w32ded.exe): the same three GameServer functions (windows/addresses.h, artfix),
 * thiscall, hooked with hook::install. Different there: the object list offsets, the descriptor
 * chain to the object, the vtable slots (one destructor fewer) and getArtPos (an interface method).
 */

#include "artfix.h"
#include "addresses.h"
#include "config.h"   // g_conf_path_shared, gprintf, gfprintf

#include <atomic>
#include <cinttypes>   // PRIxPTR
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include "engine.h"   // BF_THISCALL
#ifdef _WIN32
#  include "hook.h"
#else
#  include <unistd.h>
#  include <sys/mman.h>
#endif

namespace artfix {


/* ── Addresses ──────────────────────────────────────────────────────── */


/* ── Function types ─────────────────────────────────────────────────── */

namespace A = bfaddr::artfix;
using enterVehicle_t       = int  (BF_THISCALL *)(void*, void*, void*, char, char);
using exitVehicle_t        = int  (BF_THISCALL *)(void*, void*, char);
using getRelevantObjects_t = int  (BF_THISCALL *)(void*, void*, int, float);
using ghostObject_t        = void (BF_THISCALL *)(void*, void*, float, char);
using getRootParent_t      = void*(BF_THISCALL *)(void*);

static const auto getRootParentFn =
    reinterpret_cast<getRootParent_t>(bfaddr::artfix::getRootParent);
static const auto ghostObjectFn =
    reinterpret_cast<ghostObject_t>(bfaddr::artfix::ghostObject);

#ifndef _WIN32
/* ── Trampoline infrastructure (same as latency::Hook) ──────────────── */

struct Hook {
    uintptr_t target;
    uint8_t   saved[5];
    uint8_t   trampoline[10];
};

static Hook g_hook_enter;
static Hook g_hook_exit;
static Hook g_hook_relevant;
#endif

static enterVehicle_t       orig_enterVehicle       = nullptr;
static exitVehicle_t        orig_exitVehicle        = nullptr;
static getRelevantObjects_t orig_getRelevantObjects = nullptr;

#ifndef _WIN32
static bool install_hook(uintptr_t target, void *detour, Hook &h)
{
    h.target = target;
    uintptr_t page = target & ~(uintptr_t)(getpagesize() - 1);
    if (mprotect(reinterpret_cast<void *>(page),
                 static_cast<size_t>(getpagesize()) * 2,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        perror("[artfix] mprotect target"); return false;
    }
    std::memcpy(h.saved,      reinterpret_cast<void *>(target), 5);
    std::memcpy(h.trampoline, h.saved, 5);

    uint8_t *jmp = h.trampoline + 5;
    jmp[0] = 0xE9;
    int32_t rel = static_cast<int32_t>(
        (target + 5) - (reinterpret_cast<uintptr_t>(jmp) + 5));
    std::memcpy(jmp + 1, &rel, 4);

    uintptr_t tp = reinterpret_cast<uintptr_t>(h.trampoline) &
                   ~(uintptr_t)(getpagesize() - 1);
    mprotect(reinterpret_cast<void *>(tp),
             static_cast<size_t>(getpagesize()) * 2,
             PROT_READ | PROT_WRITE | PROT_EXEC);

    uint8_t patch[5];
    patch[0] = 0xE9;
    int32_t fwd = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(detour) - (target + 5));
    std::memcpy(patch + 1, &fwd, 4);
    std::memcpy(reinterpret_cast<void *>(target), patch, 5);
    return true;
}
#endif

/* ── Config ──────────────────────────────────────────────────────────── */

static std::atomic<bool> g_enabled{true};
static std::atomic<time_t> g_last_config_check{0};

void load_config()
{
    FILE *f = std::fopen(g_conf_path_shared, "r");
    if (!f) return;
    char line[512];
    while (std::fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0') continue;
        char *eq = std::strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p, *ke = eq - 1;
        while (ke >= key && (*ke == ' ' || *ke == '\t')) *ke-- = '\0';
        char *val = eq + 1;
        while (*val == ' ' || *val == '\t') ++val;
        if (std::strcmp(key, "art_fix_enabled") == 0) {
            bool on = (std::strncmp(val, "true", 4) == 0 || val[0] == '1' ||
                       std::strncmp(val, "yes", 3) == 0);
            bool prev = g_enabled.load(std::memory_order_relaxed);
            if (on != prev) {
                ::gprintf("[artfix] art_fix_enabled changed to %s\n",
                          on ? "true" : "false");
            }
            g_enabled.store(on, std::memory_order_relaxed);
        }
    }
    std::fclose(f);
}

/* Re-read config every 5 seconds (called from getRelevantObjects hook,
 * which runs on the main game thread). */
static void check_config()
{
    time_t now = std::time(nullptr);
    time_t last = g_last_config_check.load(std::memory_order_relaxed);
    if (now - last < 5) return;
    g_last_config_check.store(now, std::memory_order_relaxed);
    load_config();
}

/* ── Artillery vehicle refcount ──────────────────────────────────────── */

static constexpr int MAX_ART_VEHICLES = 128;

struct ArtEntry { uintptr_t root; int count; };
static ArtEntry g_art_list[MAX_ART_VEHICLES];
static int      g_art_count = 0;

static int art_find(uintptr_t root) {
    for (int i = 0; i < g_art_count; ++i)
        if (g_art_list[i].root == root) return i;
    return -1;
}

static void art_increment(uintptr_t root) {
    int idx = art_find(root);
    if (idx >= 0) { ++g_art_list[idx].count; }
    else if (g_art_count < MAX_ART_VEHICLES) {
        g_art_list[g_art_count].root  = root;
        g_art_list[g_art_count].count = 1;
        ++g_art_count;
    }
}

static void art_decrement(uintptr_t root) {
    int idx = art_find(root);
    if (idx < 0) return;
    if (--g_art_list[idx].count <= 0)
        g_art_list[idx] = g_art_list[--g_art_count];
}

static int art_get_count(uintptr_t root) {
    int idx = art_find(root);
    return (idx >= 0) ? g_art_list[idx].count : 0;
}

/* ── Virtual call helpers ────────────────────────────────────────────── */

static void *call_query_interface(void *obj, int classId) {
    if (!obj) return nullptr;
    auto vtable = *reinterpret_cast<uintptr_t *>(obj);
    if (!vtable) return nullptr;
    using qi_t = void *(BF_THISCALL *)(void *, int);
    auto fn = *reinterpret_cast<qi_t *>(vtable + 0x08);
    return fn ? fn(obj, classId) : nullptr;
}

static void *find_pco(void *playerObject) {
    if (!playerObject) return nullptr;
    void *comp = call_query_interface(playerObject, 0xc378);
    while (comp) {
        void *pco = call_query_interface(comp, 0xc4c5);
        if (pco) return pco;
        void *parent = *reinterpret_cast<void **>(
            reinterpret_cast<uintptr_t>(comp) + 0x50);
        comp = nullptr;
        if (parent) comp = call_query_interface(parent, 0xc378);
    }
    return nullptr;
}

static int call_get_art_pos(void *pco) {
    if (!pco) return 0;
    auto vtable = *reinterpret_cast<uintptr_t *>(pco);
    if (!vtable) return 0;
    for (int i = 0; i < 40; ++i) {
        auto entry = *reinterpret_cast<uintptr_t *>(vtable + i * 4);
        if (entry == bfaddr::artfix::getArtPosDirect || entry == bfaddr::artfix::getArtPosThunk) {
            using fn_t = uint8_t (BF_THISCALL *)(void *);
            return reinterpret_cast<fn_t>(entry)(pco) != 0;
        }
    }
    return 0;
}

static void *get_player_vehicle(void *player) {
    if (!player) return nullptr;
    auto vtable = *reinterpret_cast<uintptr_t *>(player);
    if (!vtable) return nullptr;
    using fn_t = void *(BF_THISCALL *)(void *);
    auto fn = *reinterpret_cast<fn_t *>(vtable + A::plVehicleSlot);
    return fn ? fn(player) : nullptr;
}

static int has_artillery(void *obj) { return call_get_art_pos(find_pco(obj)); }

static void *get_root_of(void *obj) {
    if (!obj) return nullptr;
    void *comp = call_query_interface(obj, 0xc378);
    return comp ? getRootParentFn(comp) : nullptr;
}

/* Extract root parent from NetworkableDescriptor.
 * From calculateObjectPriority asm: [desc+0xc]->[]->[]->+0x18->+0x8->getRootParent
 * (Windows 0x455e30: [desc+0x10]->[+4]->[]->+0x18->+0x8). */
static void *get_root_from_descriptor(void *descriptor) {
    if (!descriptor) return nullptr;
#ifdef _WIN32
    auto a0 = *reinterpret_cast<uintptr_t *>(reinterpret_cast<uintptr_t>(descriptor) + 0x10);
    if (!a0) return nullptr;
    auto a = a0 + 4;
#else
    auto a = *reinterpret_cast<uintptr_t *>(
        reinterpret_cast<uintptr_t>(descriptor) + 0xc);
    if (!a) return nullptr;
#endif
    auto b = *reinterpret_cast<uintptr_t *>(a);
    if (!b) return nullptr;
    auto c = *reinterpret_cast<uintptr_t *>(b);
    if (!c) return nullptr;
    auto d = *reinterpret_cast<uintptr_t *>(c + 0x18);
    if (!d) return nullptr;
    auto obj = *reinterpret_cast<uintptr_t *>(d + 0x8);
    if (!obj) return nullptr;
    return getRootParentFn(reinterpret_cast<void *>(obj));
}

/* root->vtable[0x0e](root) returns float*{x,y,z}  (getWorldPosition) */
static float *get_world_pos(void *root) {
    if (!root) return nullptr;
    auto vtable = *reinterpret_cast<uintptr_t *>(root);
    if (!vtable) return nullptr;
    using getPos_t = float *(BF_THISCALL *)(void *);
    auto fn = *reinterpret_cast<getPos_t *>(vtable + A::worldPosSlot);
    return fn ? fn(root) : nullptr;
}

static float distance_sq(float *a, float *b) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

/* ── Enter/Exit hooks ────────────────────────────────────────────────── */

static int BF_THISCALL hook_enter_vehicle(void *self, void *player, void *object,
                              char isDefault, char isFake)
{
    int   art  = 0;
    void *root = nullptr;

    if (!isDefault && object) {
        art = has_artillery(object);
        if (art) {
            root = get_root_of(object);
            if (root) {
                art_increment(reinterpret_cast<uintptr_t>(root));
                ::gprintf("[artfix] refcount[%p] = %d (enter)\n",
                          root, art_get_count(reinterpret_cast<uintptr_t>(root)));
            }
        }
    }

    ::gprintf("[artfix] ENTER  player=%p  object=%p  root=%p  isDefault=%d  hasArt=%d\n",
              player, object, root, static_cast<int>(isDefault), art);
    return orig_enterVehicle(self, player, object, isDefault, isFake);
}

static int BF_THISCALL hook_exit_vehicle(void *self, void *player, char isFake)
{
    int   art     = 0;
    void *vehicle = nullptr;
    void *root    = nullptr;

    if (player) {
        vehicle = get_player_vehicle(player);
        if (vehicle) {
            art = has_artillery(vehicle);
            if (art) {
                root = get_root_of(vehicle);
                if (root) {
                    art_decrement(reinterpret_cast<uintptr_t>(root));
                    int rem = art_get_count(reinterpret_cast<uintptr_t>(root));
                    ::gprintf("[artfix] refcount[%p] = %d (exit)\n", root, rem);
                }
            }
        }
    }

    ::gprintf("[artfix] EXIT   player=%p  vehicle=%p  root=%p  hadArt=%d\n",
              player, vehicle, root, art);
    return orig_exitVehicle(self, player, isFake);
}

/* ── getRelevantObjects hook ─────────────────────────────────────────── *
 * After the original runs, iterate the object list and force-ghost art
 * vehicles that are OUTSIDE view distance. Objects already in range are
 * ghosted by the original — we skip them to avoid double-sending. */

static int BF_THISCALL hook_get_relevant_objects(void *self, void *conn,
                                     int mat4, float viewDist)
{
    check_config();

    int result = orig_getRelevantObjects(self, conn, mat4, viewDist);

    if (g_enabled.load(std::memory_order_relaxed) && result && g_art_count > 0) {
        auto *ghostMgr = *reinterpret_cast<void **>(
            reinterpret_cast<uintptr_t>(conn) + 0x24);
        if (!ghostMgr) return result;

        /* Player position is at mat4 + 0x30 (from calculateObjectPriority asm) */
        auto *playerPos = reinterpret_cast<float *>(mat4 + 0x30);
        float viewDistSq = viewDist * viewDist;

        auto *begin = *reinterpret_cast<uintptr_t **>(
            reinterpret_cast<uintptr_t>(self) + A::objListBegin);
        auto *end   = *reinterpret_cast<uintptr_t **>(
            reinterpret_cast<uintptr_t>(self) + A::objListEnd);

        for (auto *p = begin; p && p != end; ++p) {
            auto *descriptor = reinterpret_cast<void *>(*p);
            void *root = get_root_from_descriptor(descriptor);
            if (!root) continue;
            if (art_get_count(reinterpret_cast<uintptr_t>(root)) <= 0) continue;

            float *objPos = get_world_pos(root);
            if (!objPos) continue;

            /* Only force-ghost if OUTSIDE view distance (avoids double-send) */
            float distSq = distance_sq(objPos, playerPos);
            if (distSq > viewDistSq) {
                ghostObjectFn(ghostMgr, descriptor, 0.5f, '\0');
            }
        }
    }

    return result;
}

/* ── Init ────────────────────────────────────────────────────────────── */

void init()
{
    load_config();

#ifdef _WIN32
    void *o = nullptr;
    if (hook::install(A::enterVehicle, (const void *)&hook_enter_vehicle, A::kEnterCode, sizeof A::kEnterCode, &o)) {
        orig_enterVehicle = reinterpret_cast<enterVehicle_t>(o);
        ::gprintf("[artfix] enterVehicle  hook OK @ 0x%08" PRIxPTR "\n", A::enterVehicle);
    } else ::gfprintf(stderr, "[artfix] enterVehicle: unexpected bytes, NOT hooked\n");
    if (hook::install(A::exitVehicle, (const void *)&hook_exit_vehicle, A::kExitCode, sizeof A::kExitCode, &o)) {
        orig_exitVehicle = reinterpret_cast<exitVehicle_t>(o);
        ::gprintf("[artfix] exitVehicle   hook OK @ 0x%08" PRIxPTR "\n", A::exitVehicle);
    } else ::gfprintf(stderr, "[artfix] exitVehicle: unexpected bytes, NOT hooked\n");
    if (hook::install(A::getRelevantObjects, (const void *)&hook_get_relevant_objects, A::kRelevantCode,
                      sizeof A::kRelevantCode, &o)) {
        orig_getRelevantObjects = reinterpret_cast<getRelevantObjects_t>(o);
        ::gprintf("[artfix] getRelevantObjects hook OK @ 0x%08" PRIxPTR "\n", A::getRelevantObjects);
    } else ::gfprintf(stderr, "[artfix] getRelevantObjects: unexpected bytes, NOT hooked\n");
#else
    orig_enterVehicle = reinterpret_cast<enterVehicle_t>(g_hook_enter.trampoline);
    if (install_hook(bfaddr::artfix::enterVehicle,
                     reinterpret_cast<void *>(hook_enter_vehicle), g_hook_enter))
        ::gprintf("[artfix] enterVehicle  hook OK @ 0x%08" PRIxPTR "\n",
                  bfaddr::artfix::enterVehicle);

    orig_exitVehicle = reinterpret_cast<exitVehicle_t>(g_hook_exit.trampoline);
    if (install_hook(bfaddr::artfix::exitVehicle,
                     reinterpret_cast<void *>(hook_exit_vehicle), g_hook_exit))
        ::gprintf("[artfix] exitVehicle   hook OK @ 0x%08" PRIxPTR "\n",
                  bfaddr::artfix::exitVehicle);

    orig_getRelevantObjects =
        reinterpret_cast<getRelevantObjects_t>(g_hook_relevant.trampoline);
    if (install_hook(bfaddr::artfix::getRelevantObjects,
                     reinterpret_cast<void *>(hook_get_relevant_objects),
                     g_hook_relevant))
        ::gprintf("[artfix] getRelevantObjects hook OK @ 0x%08" PRIxPTR "\n",
                  bfaddr::artfix::getRelevantObjects);
#endif

    ::gprintf("[artfix] art_fix_enabled=%s\n",
              g_enabled.load() ? "true" : "false");
}

} // namespace artfix
