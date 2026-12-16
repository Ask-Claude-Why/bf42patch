/*
 * bf42patch — NETWORK FIXES FOR VEHICLES  (netfix.cpp)
 *
 * 1. Engine value clamp  (netfix_engine_clamp, default true)
 *    EngineNetworkable::getNetUpdate (0x082279d0) writes three engine values with
 *    BitStream::writeSignedFloat(value, 12 bits, range 1.25):
 *      mask 0x080 entry+0x20, 0x100 entry+0x24, 0x200 entry+0x10
 *    (entry = this+0x54 table [this+0x28], 40 bytes each; +0x10 is engine-interface +0xa4, see
 *    EngineNetworkable::updateStateMask). A value outside +-1.25 makes writeSignedFloat write nothing and set
 *    the BitStream error flag; getNetUpdate returns false, the whole control-object state of the vehicle is
 *    dropped and the pilot gets NO packet until the value is back in range: the Flettner "freeze" (0.05 - 3 s,
 *    stock bug, vanilla servers too; found 2026-12-04, relay recordings runs/flettner13/14).
 *    Fix: the value is clamped to +-1.25 for this one call and restored afterwards (game state untouched).
 *
 * 2. Faster updates in listed vehicles  (netfix_vehicle_hz, netfix_vehicle_hz_list)
 *    Helicopters are predicted badly by the client at 20 updates/s ("micro lag"); at 30 Hz (= the server
 *    simulation rate) they are smooth. A higher rate for everybody is known to give sound glitches and odd
 *    bomb drops on the client, so only players in a listed vehicle get it.
 *    GameServer::updatePlayerControlObject(gs, cc) (0x081377d0) runs right before every in-game send to a
 *    client; there: vehicle = BFPlayer(cc+4)->getVehicle (+0x4c), template name = template(obj+0x4c)+8, and
 *    the root vehicle (getRootParent) is checked too, so every seat of a listed vehicle counts.
 *    In a listed vehicle cc+0x0c (update Hz, read by the send timer every frame) = netfix_vehicle_hz; out of
 *    it again: back to the Hz of the client's connection type (g_connectionTypes 0x08788180 + type*24 + 4).
 *    Clients not in a listed vehicle (and the join profile of joinspeed) are never touched.
 */
#include "addresses.h"
#include "config.h"
#include "netfix.h"
#include "playerinfo.h"
#include "spectator.h"   // bf_patch::getVehicleHz (player.txt, !hz)

#include <atomic>
#include <cctype>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

namespace netfix {

namespace {

struct Hook { uintptr_t target; uint8_t trampoline[16]; };

// 5-byte JMP over a prologue of `len` position-independent bytes that must equal `expect`.
bool install(uintptr_t target, void *detour, Hook &h, const char *name, const uint8_t *expect, int len)
{
    h.target = target;
    if (memcmp((void *)target, expect, len) != 0) {
        gfprintf(stderr, "[netfix] %s @ 0x%08" PRIxPTR ": unexpected prologue (hooked by something else?), NOT hooked\n",
                 name, target);
        return false;
    }
    long pg = getpagesize();
    if (mprotect((void *)(target & ~(uintptr_t)(pg - 1)), (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return false;
    memcpy(h.trampoline, (void *)target, len);
    uint8_t *jmp = h.trampoline + len;
    jmp[0] = 0xE9;
    int32_t rel = (int32_t)((target + len) - (uintptr_t)(jmp + 5));
    memcpy(jmp + 1, &rel, 4);
    mprotect((void *)((uintptr_t)h.trampoline & ~(uintptr_t)(pg - 1)), (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC);
    uint8_t patch[5] = { 0xE9 };
    int32_t fwd = (int32_t)((uintptr_t)detour - (target + 5));
    memcpy(patch + 1, &fwd, 4);
    memcpy((void *)target, patch, 5);
    return true;
}

double now_s()
{
    struct timeval tv; gettimeofday(&tv, nullptr);
    return tv.tv_sec + tv.tv_usec * 1e-6;
}

// ---- object helpers -------------------------------------------------------------------------------------
// Pointers into the game image / heap are checked loosely: an object pointer must be non-null and its vtable
// must lie in the binary's data (0x08048000 - 0x08900000).
inline bool plausible_obj(const void *o)
{
    if (!o || (uintptr_t)o < 0x1000) return false;
    uintptr_t vt = *(const uintptr_t *)o;
    return vt >= 0x08048000 && vt < 0x08900000;
}
// Template name of an object: template = obj+0x4c, ObjectTemplate::getName() = template+8 (std::string).
const char *tmpl_name(const void *obj)
{
    if (!plausible_obj(obj)) return nullptr;
    const uint8_t *t = *(const uint8_t * const *)((const uint8_t *)obj + 0x4c);
    if (!plausible_obj(t)) return nullptr;
    const char *s = *(const char * const *)(t + 8);
    return (s && (uintptr_t)s > 0x1000) ? s : nullptr;
}
void *root_of(void *obj)
{
    if (!plausible_obj(obj)) return nullptr;
    typedef void *(*qi_t)(void *, int);
    void *comp = reinterpret_cast<qi_t>((*(void ***)obj)[2])(obj, *(int *)bfaddr::latency::iidComposite);
    if (!comp) return obj;
    void *root = reinterpret_cast<void *(*)(void *)>(bfaddr::latency::getRootParent)(comp);
    return root ? root : obj;
}

// ---- config ---------------------------------------------------------------------------------------------
bool g_engine_clamp = true;
int  g_vehicle_hz = 30;                 // 0 = feature off
// Lower-case template names. A function-local static: init() runs from the library constructor, BEFORE this
// file's global constructors, which would otherwise re-create (empty) a global vector after it was filled.
std::vector<std::string> &vlist() { static std::vector<std::string> v; return v; }
bool g_list_set = false;

bool in_list(const char *name)
{
    if (!name) return false;
    char low[96]; size_t i = 0;
    for (; name[i] && i < sizeof low - 1; ++i) low[i] = (char)tolower((unsigned char)name[i]);
    low[i] = 0;
    for (auto &s : vlist()) if (s == low) return true;
    return false;
}
void add_list(const char *v)
{
    std::string cur;
    for (const char *p = v;; ++p) {
        if (!*p || *p == ',' || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            if (!cur.empty()) vlist().push_back(cur);
            cur.clear();
            if (!*p) break;
        } else cur += (char)tolower((unsigned char)*p);
    }
}

// ---- 1. engine clamp ------------------------------------------------------------------------------------
constexpr uintptr_t kEngGetNetUpdate = 0x082279d0;
const uint8_t kPro5[] = { 0x55, 0x89, 0xe5, 0x57, 0x56 };
Hook g_h_eng;
struct ClampStat { char name[80]; int n; float worst; };
ClampStat g_cs[16];
double g_cs_t = 0;
typedef char (*fn_gnu_t)(uint8_t *self, void *bs, void *bl, unsigned mask, int a, int b);

void note_clamp(uint8_t *self, float v)
{
    // engine object = this+0x3c; report "<vehicle root>/<engine>"
    void *eng = *(void **)(self + 0x3c);
    const char *en = tmpl_name(eng);
    const char *rn = tmpl_name(root_of(eng));
    char key[80];
    snprintf(key, sizeof key, "%s/%s", rn ? rn : "?", en ? en : "?");
    ClampStat *s = nullptr;
    for (auto &c : g_cs) if (c.n && !strcmp(c.name, key)) { s = &c; break; }
    if (!s) for (auto &c : g_cs) if (!c.n) { s = &c; snprintf(s->name, sizeof s->name, "%s", key); s->worst = 0; break; }
    if (!s) return;
    ++s->n;
    if (fabsf(v) > fabsf(s->worst)) s->worst = v;
}
void report_clamps()
{
    double t = now_s();
    if (t - g_cs_t < 10.0) return;
    g_cs_t = t;
    char buf[900]; int n = 0;
    for (auto &c : g_cs) {
        if (!c.n) continue;
        n += snprintf(buf + n, sizeof buf - n, " %s x%d (worst %.2f)", c.name, c.n, c.worst);
        c.n = 0;
        if (n > (int)sizeof buf - 100) break;
    }
    if (n) gprintf("[netfix] engine values over +-1.25 clamped (last 10 s):%s\n", buf);
}

char detour_eng(uint8_t *self, uint8_t *bs, void *bl, unsigned mask, int a, int b)
{
    static const int off[3] = { 0x20, 0x24, 0x10 };
    static const unsigned bit[3] = { 0x80, 0x100, 0x200 };
    uint8_t *tab = *(uint8_t **)(self + 0x54);
    uint8_t *e = tab ? tab + *(int *)(self + 0x28) * 40 : nullptr;
    float saved[3]; bool changed[3] = {};
    for (int k = 0; e && k < 3; ++k) {
        float *v = (float *)(e + off[k]);
        if (!(*v > 1.25f || *v < -1.25f)) continue;
        if (mask & bit[k]) note_clamp(self, *v);
        saved[k] = *v; changed[k] = true; *v = *v > 0 ? 1.25f : -1.25f;
    }
    char res = reinterpret_cast<fn_gnu_t>((void *)g_h_eng.trampoline)(self, bs, bl, mask, a, b);
    for (int k = 0; k < 3; ++k) if (changed[k]) *(float *)(e + off[k]) = saved[k];
    if (changed[0] || changed[1] || changed[2]) report_clamps();
    return res;
}

// ---- 2. per-vehicle update rate -------------------------------------------------------------------------
constexpr uintptr_t kUpdPco = 0x081377d0;   // GameServer::updatePlayerControlObject(ClientConnection*)
const uint8_t kProUpd[] = { 0x55, 0x89, 0xe5, 0x53, 0x53 };
Hook g_h_upd;
constexpr uintptr_t kConnTypes = 0x08788180;
struct Boost { uint8_t *cc; int hz_before; };
Boost g_boost[256];
typedef char (*fn_upd_t)(void *gs, uint8_t *cc);

// Per-player choice (!hz on|off). Stored in player.txt by CD-key hash (bf_patch::setVehicleHz); players without a
// hash get a runtime entry by player id (until they reconnect). Read only when the controlled object changes or
// after a !hz (g_pref_gen), never per frame.
struct Ovr { int id; int on; };
Ovr g_ovr[256] = {};
int g_ovr_n = 0;
int g_pref_gen = 1;
int ovr_find(int id) { for (int k = 0; k < g_ovr_n; ++k) if (g_ovr[k].id == id) return k; return -1; }
void ovr_drop(int id) { int k = ovr_find(id); if (k >= 0) g_ovr[k] = g_ovr[--g_ovr_n]; }
bool player_on(int id)
{
    int k = ovr_find(id);
    if (k >= 0) return g_ovr[k].on != 0;
    char name[36], ip[24], hash[48];
    if (playerinfo::lookup(id, name, sizeof name, ip, sizeof ip, hash, sizeof hash) && hash[0])
        return bf_patch::getVehicleHz(hash, true);
    return true;
}

// UpdateRateEvent (game event 16): tells the client the server's packet rate; the client stores it in its copy
// of the connection-type row (GameClient ClientConnection::setServerUpdateRate, client conn+0x128). The stock
// server sends it from GameServer::chokeBandwidth when it lowers a client's rate: an event on the stack
// { vtable 0x0871a3c8, +4 0, +8 0, +0xc u8 rate }, GameEventManager::addEvent(cc+0x20, ev) (0x0812d610, cdecl;
// the manager copies it). Serialised as 8 bits.
bool g_notify = true;
struct UpdateRateEv { const void *vt; uint32_t a, b; uint8_t rate; uint8_t pad[19]; };
void send_rate(uint8_t *cc, int hz)
{
    void *gem = *(void **)(cc + 0x20);
    if (!g_notify || !gem || hz <= 0 || hz > 255) return;
    UpdateRateEv ev; memset(&ev, 0, sizeof ev);
    ev.vt = (const void *)0x0871a3c8; ev.rate = (uint8_t)hz;
    reinterpret_cast<void (*)(void *, const void *)>(0x0812d610)(gem, &ev);
}

int type_hz(uint8_t *cc)
{
    int t = *(int *)(cc + 0x12c);
    return (t >= 0 && t <= 5) ? *(int *)(kConnTypes + t * 24 + 4) : -1;
}

// Per connection (see detour_upd): the controlled object, player id, !hz choice, and the vehicle's name for
// the !hz report. Plain arrays at namespace scope (zero-initialised before any constructor runs).
uint8_t *s_cc[256]; void *s_obj[256]; int s_pid[256], s_gen[256], s_on[256], s_next;
char     s_name[256][32];

char detour_upd(void *gs, uint8_t *cc)
{
    if (cc && g_vehicle_hz > 0 && !vlist().empty()) {
        // ClientConnection::getPlayer = cc+4 (BFPlayer*); BFPlayer::getVehicle = +0x4c: the object the player
        // controls (soldier, vehicle seat, FreeCamera, ...). Checked: its template name and its root's.
        // (NOT +0x18: in BFPlayer that is a float, e.g. 0xbf800000 = -1.0 -- reading it as a pointer crashed.)
        uint8_t *player = *(uint8_t **)(cc + 0x4);
        void *veh = player ? *(void **)(player + 0x4c) : nullptr;
        const char *vn = tmpl_name(veh), *rn = nullptr;
        bool want = false;
        if (vn) {
            want = in_list(vn);
            if (!want) { rn = tmpl_name(root_of(veh)); want = in_list(rn); }
        }
        // Per connection: the controlled object (logged when it changes, so the matching can be checked), the
        // player id and the player's !hz choice. A slot whose player id changed is a new connection.
        int pid = player ? *(int *)(player + 0x58) : -1;   // BFPlayer::getId (0x080560e0)
        int slot = -1;
        for (int k = 0; k < 256; ++k) if (s_cc[k] == cc) { slot = k; break; }
        if (slot < 0) {
            for (int k = 0; k < 256; ++k) if (!s_cc[k]) { slot = k; break; }
            if (slot < 0) slot = s_next++ & 255;            // table full: reuse a slot round-robin
            s_cc[slot] = cc; s_obj[slot] = (void *)1; s_pid[slot] = -2; s_gen[slot] = 0;
        }
        if (s_pid[slot] != pid) {                           // new connection (or player) on this slot:
            if (pid >= 0) ovr_drop(pid);                    // a runtime !hz entry of that id was the old player's
            s_pid[slot] = pid; s_gen[slot] = 0;
        }
        if (s_obj[slot] != veh || s_gen[slot] != g_pref_gen) {
            bool moved = s_obj[slot] != veh;
            s_obj[slot] = veh; s_gen[slot] = g_pref_gen;
            s_on[slot] = pid >= 0 ? player_on(pid) : 1;
            const char *shown = rn ? rn : (vn ? tmpl_name(root_of(veh)) : nullptr);
            snprintf(s_name[slot], sizeof s_name[slot], "%s", shown ? shown : (vn ? vn : ""));
            if (moved) {
                const char *r = (vn && !rn) ? tmpl_name(root_of(veh)) : rn;
                gprintf("[netfix] cc=%p id=%d now controls '%s' (root '%s')%s%s\n", (void *)cc, pid, vn ? vn : "-",
                        r ? r : "-", want ? " -> listed" : "", (want && !s_on[slot]) ? " (player has !hz off)" : "");
            }
        }
        if (!s_on[slot]) want = false;
        Boost *b = nullptr;
        for (auto &x : g_boost) if (x.cc == cc) { b = &x; break; }
        if (want && !b) {
            for (auto &x : g_boost) if (!x.cc) { b = &x; break; }
            if (b) {
                b->cc = cc; b->hz_before = *(int *)(cc + 0x0c);
                *(int *)(cc + 0x0c) = g_vehicle_hz;
                send_rate(cc, g_vehicle_hz);
                gprintf("[netfix] client cc=%p entered '%s'%s%s -> %d Hz (was %d)\n", (void *)cc, vn,
                        rn ? " of " : "", rn ? rn : "", g_vehicle_hz, b->hz_before);
            }
        } else if (want && b) {
            *(int *)(cc + 0x0c) = g_vehicle_hz;          // keep it (a connection-type change may have reset it)
        } else if (!want && b) {
            int hz = type_hz(cc);
            if (hz <= 0) hz = b->hz_before;
            *(int *)(cc + 0x0c) = hz;
            send_rate(cc, hz);
            gprintf("[netfix] client cc=%p left the listed vehicle (now %s) -> %d Hz\n", (void *)cc,
                    vn ? vn : "on foot / dead", hz);
            b->cc = nullptr;
        }
    }
    return reinterpret_cast<fn_upd_t>((void *)g_h_upd.trampoline)(gs, cc);
}

} // namespace

int vehicle_hz() { return g_vehicle_hz; }

bool player_vehicle_hz(int id) { return player_on(id); }

int player_current_hz(int id, const char **vehicle)
{
    for (int k = 0; k < 256; ++k)
        if (s_cc[k] && s_pid[k] == id) {
            if (vehicle) *vehicle = s_name[k];
            return *(int *)(s_cc[k] + 0x0c);
        }
    return -1;
}

void set_player_vehicle_hz(int id, bool on, bool runtime_only)
{
    ovr_drop(id);
    if (runtime_only && g_ovr_n < 256) g_ovr[g_ovr_n++] = Ovr{ id, on ? 1 : 0 };
    ++g_pref_gen;                                    // every connection re-reads its choice on its next send
    gprintf("[netfix] player id=%d: %d Hz in listed vehicles %s%s\n", id, g_vehicle_hz, on ? "on" : "off",
            runtime_only ? " (no CD-key hash: until reconnect)" : "");
}

void init()
{
    FILE *f = fopen(g_conf_path_shared, "r");
    if (f) {
        char line[1024];
        while (fgets(line, sizeof line, f)) {
            char k[64]; int pos = 0;
            if (sscanf(line, " %63[^= \t] = %n", k, &pos) != 1 || k[0] == '#' || pos == 0) continue;
            const char *v = line + pos;
            if (!strcmp(k, "netfix_engine_clamp")) g_engine_clamp = !strncmp(v, "true", 4) || v[0] == '1';
            else if (!strcmp(k, "netfix_vehicle_hz")) { int hz = atoi(v); g_vehicle_hz = (hz >= 0 && hz <= 60) ? hz : 30; }
            else if (!strcmp(k, "netfix_vehicle_hz_notify")) g_notify = !strncmp(v, "true", 4) || v[0] == '1';
            else if (!strcmp(k, "netfix_vehicle_hz_list")) {
                if (!g_list_set) { vlist().clear(); g_list_set = true; }   // first line replaces the default
                add_list(v);
            }
        }
        fclose(f);
    }
    if (!g_list_set) add_list("Flettner");

    if (g_engine_clamp) {
        bool ok = install(kEngGetNetUpdate, (void *)detour_eng, g_h_eng, "EngineNetworkable::getNetUpdate", kPro5, 5);
        gprintf("[netfix] engine value clamp (+-1.25, the Flettner freeze): %s\n", ok ? "on" : "FAILED");
    } else gprintf("[netfix] engine value clamp: off (netfix_engine_clamp = false)\n");

    if (g_vehicle_hz > 0 && !vlist().empty()) {
        bool ok = install(kUpdPco, (void *)detour_upd, g_h_upd, "GameServer::updatePlayerControlObject", kProUpd, 5);
        std::string names;
        for (auto &s : vlist()) { if (!names.empty()) names += ", "; names += s; }
        gprintf("[netfix] %d Hz in listed vehicles: %s, client told (UpdateRateEvent): %s | %s\n", g_vehicle_hz,
                ok ? "on" : "FAILED", g_notify ? "yes" : "no", names.c_str());
    } else gprintf("[netfix] per-vehicle update rate: off\n");
}

} // namespace netfix
