/*
 * bf42patch — CTF FLAG FIXES  (flagfix.cpp), static server only.
 *
 * Both patches are from uuuzbf's bf1942-patches (https://github.com/uuuzbf/bf1942-patches), applied
 * in memory (the executable file is not changed). The original bytes are checked first; on any
 * difference the patch is NOT installed.
 *
 * 1. Dropped flag lands on objects (drop-flag-on-objects.md). Flag::handleDrop put a dropped flag
 *    1.5 m above the TERRAIN, so it fell through buildings, bridges and ships. The patch replaces the
 *    useless flag-rotation code (152 bytes at 0x08291E80) with ObjectManager::intersectLine() from
 *    the drop position down to the terrain (skipping soldiers and the player's vehicle), and keeps the
 *    flag above the water level. Note: the README's static bytes have `6a c0` (push -64) where the
 *    dynamic bytes have `31 c0` (xor eax,eax); the comments say eax = 0, so `31 c0` is used here.
 *
 * 2. Respawn counter reset on pickup (reset-flag-respawn-counter.md). A dropped flag returns after
 *    its respawn time (30 s), but the countdown was not reset when someone picked it up, so after the
 *    next drop it went home early. 28 bytes at 0x08291DCD in Flag::handlePickup set
 *    respawnCounter (flag+0x11c) = template respawnTime (template+0x170) on every pickup.
 *
 * 3. Custom flag return time (our own, see below): flag_return_time + console admin.flagReturnTime.
 *
 * Conf: flag_drop_on_objects_enabled, flag_respawn_reset_enabled (default true, read at start).
 */
#include "config.h"
#include <atomic>
#include <cinttypes>
#include <cstdlib>
#include <mutex>
#include <string>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace flagfix {
namespace {

constexpr uintptr_t kDrop = 0x08291E80;
const uint8_t kDropOld[] = {
    0xD8,0x05,0xD0,0xE4,0x6B,0x08,0x58,0x8B,0x45,0x98,0x89,0x45,0xB8,0x5A,0x8B,0x45,0x9C,0x8B,0x55,0x08,
    0x89,0x45,0xBC,0x8B,0x45,0xA0,0xD9,0x45,0xAC,0xD9,0x45,0xB0,0x89,0x45,0xC0,0xD9,0x45,0xC0,0xD9,0x45,
    0xBC,0xD9,0xCC,0xD9,0x5D,0xDC,0xD9,0xC2,0xD9,0xC2,0xD9,0xC9,0xD8,0xCA,0xD9,0x45,0xA8,0xD9,0xCA,0xD8,
    0xCE,0xD9,0x45,0xB8,0xD9,0xCA,0xDE,0xE1,0xD9,0xC2,0xD9,0xCE,0xD8,0xCA,0xD9,0xCB,0xD8,0xCF,0xD9,0xC9,
    0xD9,0x55,0xC8,0xD9,0xCE,0xD8,0xCC,0xD9,0xC9,0xDE,0xE3,0xD9,0xCC,0xD8,0xC9,0xD9,0xC3,0xD8,0xCE,0xD9,
    0xC9,0xDE,0xE5,0xD9,0xC6,0xD9,0xCB,0xD9,0x55,0xD0,0xDC,0xCB,0xD9,0xCD,0xD9,0x55,0xCC,0xD9,0xCD,0xD8,
    0xCA,0xD9,0xCC,0xD8,0xCD,0xD9,0xC9,0xDE,0xE4,0xD9,0xC9,0xDE,0xCC,0xDE,0xE9,0xD9,0xCC,0xDE,0xCB,0xD9,
    0x5D,0xAC,0xDE,0xE1,0xD9,0xC9,0xD9,0x5D,0xA8,0xD9,0x5D,0xB0 };
const uint8_t kDropNew[] = {
    0xd9,0x54,0x24,0x04,                 // fst [esp+4]            terrain height
    0xc7,0x04,0x24,0x00,0x02,0x00,0x02,  // mov [esp],0x2000200    predicator object flags
    0x8B,0x75,0x0C, 0x8B,0x06, 0x56,     // esi = BFPlayer; push
    0xFF,0x50,0x3C,                      // call getVehicle
    0x89,0x04,0x24,                      // predicator.ignoreObject = vehicle
    0x68,0x38,0xbb,0x71,0x08,            // push ExplosionPredicator vtable (static 0x0871BB38)
    0x31,0xc0,                           // xor eax,eax  (README static bytes: 6a c0, see above)
    0x50, 0x50,
    0xd8,0x63,0x34, 0xd9,0x5c,0x24,0x00, // direction.y = terrain - pos.y
    0x50,
    0x8d,0x43,0x30, 0xff,0x70,0x08, 0xff,0x70,0x04, 0xff,0x30,   // startpos = mt.pos
    0x83,0xec,0x20,
    0x8d,0x44,0x24,0x38,0x50, 0x83,0xe8,0x0c,0x50, 0x83,0xe8,0x0c,0x50, 0x83,0xe8,0x04,0x50,
    0x83,0xe8,0x0c,0x50, 0x83,0xe8,0x0c,0x50, 0x83,0xe8,0x04,0x50,
    0xa1,0x24,0xdc,0x71,0x08,            // mov eax,[objectManager 0x0871DC24]
    0x50, 0x8b,0x08, 0xff,0x51,0x48,     // intersectLine
    0x83,0xc4,0x20,
    0x84,0xc0, 0x74,0x06, 0xD9,0x44,0x24,0x08, 0xeb,0x04, 0xD9,0x44,0x24,0x44,
    0xa1,0xf0,0x35,0x74,0x08,            // mov eax,[terrainBase 0x087435F0]
    0x50, 0x8b,0x08, 0xff,0x51,0x5c,     // getWaterLevel
    0xdd,0xe1, 0xdf,0xe0, 0xf6,0xc4,0x45, 0x74,0x04, 0xdd,0xd8, 0xeb,0x02, 0xdd,0xd9,
    0xd8,0x05,0xd0,0xe4,0x6b,0x08,       // fadd [1.5f 0x086BE4D0]
    0xD9,0x5D,0xDC,                      // fstp mt.pos.y
    0x83,0xc4,0x4c,
    0x8B,0x55,0x08 };

constexpr uintptr_t kPickup = 0x08291DCD;
const uint8_t kPickupOld[] = {
    0x50,0x56,0xE8,0xEC,0x0C,0xDC,0xFF,0x5A,0x59,0x50,0xA1,0x18,0xD9,0x70,0x08,0x50,0xFF,0x53,0x68,0x83,
    0xC4,0x20,0xEB,0xA8,0x90,0x8D,0x76,0x00 };
const uint8_t kPickupNew[] = {
    0x56,0x50,0xff,0x53,0x68,0x8b,0x5d,0x08,0x8b,0x43,0x4c,0x8b,0x80,0x70,0x01,0x00,0x00,0x89,0x83,0x1c,
    0x01,0x00,0x00,0x83,0xc4,0x20,0xeb,0xa4 };

static_assert(sizeof kDropOld == 152 && sizeof kDropNew == 152 && sizeof kPickupOld == 28 && sizeof kPickupNew == 28, "patch sizes");

bool patch(uintptr_t at, const uint8_t *old, const uint8_t *neu, size_t n, const char *what)
{
    if (memcmp((void *)at, old, n) != 0) {
        gfprintf(stderr, "[flagfix] %s @ 0x%08" PRIxPTR ": unexpected bytes, NOT installed\n", what, at);
        return false;
    }
    long pg = getpagesize();
    uintptr_t p0 = at & ~(uintptr_t)(pg - 1);
    if (mprotect((void *)p0, (at + n) - p0, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        gfprintf(stderr, "[flagfix] %s: mprotect failed, NOT installed\n", what);
        return false;
    }
    memcpy((void *)at, neu, n);
    return true;
}

// ---- 3. Custom flag return time (bf42patch's own) --------------------------------------------------------
// Every place that (re)starts a flag's return countdown (Flag ctor x2, handleUpdate while carried, reSpawn,
// and patch 2 above) copies FlagTemplate+0x170 (respawnTime, float s; -1 = stock "never") into
// Flag+0x11c. So we only change the TEMPLATE value: a 5-byte JMP at the top of Flag::handleUpdate
// (0x08291AB8: mov edi,[esi+0x4c]; mov edx,[eax]), which runs every frame for every flag with edi = its
// template, writes the effective return time there. The template's own value is remembered, so 0 gives
// the mod's value back.
//
// Effective time, first match wins:
//   1. admin.flagReturnTime N run while THIS map was loaded (a map's init.con),
//   2. admin.flagReturnTime N run before the first map loaded (a mod's startup scripts),
//   3. flag_return_time in bf42patch.conf (0 = keep the mod's own value).
constexpr uintptr_t kUpd = 0x08291AB8;
const uint8_t kUpdOld[5] = { 0x8B, 0x7E, 0x4C, 0x8B, 0x10 };
constexpr uintptr_t kGame = 0x0870d918;          // dice::bf::game (GameServer*); +0x1c0 = level path

std::mutex g_mu;
float g_conf = 0.0f;                             // flag_return_time
float g_mod = -2.0f;                             // set before any map loaded; -2 = not set
float g_map = -2.0f;                             // set while g_map_path was loaded
std::string g_map_path;
struct Orig { void *tmpl; float v; };
Orig g_orig[32]; int g_norig = 0;
std::atomic<float> g_eff{0.0f};
std::string g_last_path;
bool g_hooked = false;

std::string level_path()
{
    uint8_t *gs = *(uint8_t **)kGame;
    if (!gs) return std::string();
    const char *d = *(const char *const *)(gs + 0x1c0);  // COW std::string: length at d-12
    if (!d) return std::string();
    unsigned len = *(const unsigned *)(d - 12);
    if (len > 512) return std::string();
    return std::string(d, len);
}

// 0 = keep the template's own value
float effective_locked(const std::string &path)
{
    if (g_map > -2.0f && !path.empty() && path == g_map_path) return g_map;
    if (g_mod > -2.0f) return g_mod;
    return g_conf;
}

void refresh()
{
    std::string p = level_path();
    float e;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        e = effective_locked(p);
        if (p != g_last_path) {
            g_last_path = p;
            if (!p.empty())
                gprintf("[flagfix] flag return time on %s: %s\n", p.c_str(),
                        e > 0 ? (std::to_string((int)e) + " s").c_str() : "the mod's own value");
        }
    }
    g_eff.store(e, std::memory_order_relaxed);
}

} // namespace

extern "C" __attribute__((used, visibility("hidden"))) void flagfix_update(uint8_t *tmpl)
{
    static unsigned frame = 0;
    if ((++frame & 255) == 0) refresh();              // a map change is noticed within a few frames
    if (!tmpl) return;
    float *rt = (float *)(tmpl + 0x170);
    int i = 0;
    for (; i < g_norig; ++i) if (g_orig[i].tmpl == tmpl) break;
    if (i == g_norig) {
        if (g_norig >= 32) return;
        g_orig[g_norig].tmpl = tmpl; g_orig[g_norig].v = *rt; ++g_norig;
    }
    float e = g_eff.load(std::memory_order_relaxed);
    *rt = e > 0 ? e : g_orig[i].v;
}

extern "C" void flagfix_upd_stub();
asm(".text\n"
    ".globl flagfix_upd_stub\n"
    "flagfix_upd_stub:\n"
    "    movl 0x4c(%esi), %edi\n"          // the instructions we replaced
    "    movl (%eax), %edx\n"
    "    pushal\n"
    "    pushl %edi\n"
    "    call flagfix_update\n"
    "    addl $4, %esp\n"
    "    popal\n"
    "    pushl $0x08291abd\n"
    "    ret\n");

// admin.flagReturnTime N (serverconsole.cpp). N < 0 = clear this scope's value.
void set_return_time(float secs)
{
    std::string p = level_path();
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (p.empty()) g_mod = secs < 0 ? -2.0f : secs;
        else { g_map = secs < 0 ? -2.0f : secs; g_map_path = p; }
    }
    gprintf("[flagfix] admin.flagReturnTime %.0f: %s%s\n", secs,
            p.empty() ? "for every map (mod)" : "for this map: ", p.c_str());
    refresh();
}

float return_time()
{
    std::string p = level_path();
    std::lock_guard<std::mutex> lk(g_mu);
    return effective_locked(p);
}

bool timer_active() { return g_hooked; }

void init()
{
    bool drop = true, respawn = true;
    if (FILE *f = fopen(g_conf_path_shared, "r")) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char k[64], v[64];
            if (sscanf(line, " %63[^= \t] = %63s", k, v) != 2 || k[0] == '#') continue;
            bool b = !strcmp(v, "true") || !strcmp(v, "1");
            if (!strcmp(k, "flag_drop_on_objects_enabled")) drop = b;
            else if (!strcmp(k, "flag_respawn_reset_enabled")) respawn = b;
            else if (!strcmp(k, "flag_return_time")) g_conf = (float)atof(v);
        }
        fclose(f);
    }
    if (g_conf < 0) g_conf = 0;
    g_eff.store(g_conf);
    uint8_t jmp[5] = { 0xE9 };
    int32_t rel = (int32_t)((uintptr_t)(void *)flagfix_upd_stub - (kUpd + 5));
    memcpy(jmp + 1, &rel, 4);
    if (patch(kUpd, kUpdOld, jmp, 5, "flag return time")) {
        g_hooked = true;
        if (g_conf > 0) gprintf("[flagfix] flag return time: %.0f s (flag_return_time; admin.flagReturnTime overrides)\n", g_conf);
        else gprintf("[flagfix] flag return time: the mod's own value (flag_return_time = 0; admin.flagReturnTime overrides)\n");
    }
    if (!drop) gprintf("[flagfix] flag drop on objects: off (flag_drop_on_objects_enabled = false)\n");
    else if (patch(kDrop, kDropOld, kDropNew, sizeof kDropOld, "flag drop on objects"))
        gprintf("[flagfix] flag drop on objects: on (a dropped flag lands on buildings / ships, stays above water)\n");
    if (!respawn) gprintf("[flagfix] flag respawn reset: off (flag_respawn_reset_enabled = false)\n");
    else if (patch(kPickup, kPickupOld, kPickupNew, sizeof kPickupOld, "flag respawn reset"))
        gprintf("[flagfix] flag respawn reset: on (each pickup restarts the flag's return countdown)\n");
}

} // namespace flagfix
