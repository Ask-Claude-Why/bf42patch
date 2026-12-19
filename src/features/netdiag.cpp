/*
 * bf42patch — NETWORK SEND DIAGNOSTICS  (netdiag.cpp)
 *
 * Why: in a Flettner the server stops sending to its pilot for 0.25-1.7 s at a time (relay recordings
 * runs/flettner2..4: sequence numbers continue across the gap, so nothing is lost on the wire; the
 * same happens on the vanilla server). This module finds out why the server does not send.
 *
 * Send path (bf1942_lnxded.static):
 *   GameServer::processGameStateAndSendPackets (0x08139420), per client: a send timer at cc+0x14,
 *   flags cc+0x9 / cc+0xa, then ClientConnection::transmitMsgs(cc) (call at 0x081394dc).
 *   transmitMsgs (0x081154a0) builds one packet from the stream managers at cc+0x1c, +0x20
 *   (GameEventManager), +0x24, +0x28 and returns
 *     0  packet ABORTED: a manager's getError() (vtable +0x24) was non-zero, or the BitStream
 *        (cc+0x8c) overflow flag (bs+0x20) was set: the packet is thrown away,
 *     1  otherwise (sent if cc+0x74, the packet counter, went up).
 *   GhostManager::transmit (0x08142ec0) writes the control object + ghosts; its result is the bits.
 *
 * Hooks (both prologues 55 89 e5 57 56, both save %ebx themselves):
 *   transmitMsgs        -> per client: calls, sends, aborts (+ reason) since the last packet sent
 *   GhostManager::transmit -> bits written and the BitStream overflow flag after it
 * Output (prefix [netdiag], not muted): one line per send gap > netdiag_gap_ms (default 150) and
 * one line per aborted packet (at most 20/s). Off with netdiag_enabled = false (read at start).
 */
#include "addresses.h"
#include "config.h"

#include <atomic>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>

namespace netdiag {

namespace {

constexpr uintptr_t kTransmitMsgs  = 0x081154a0;  // ClientConnection::transmitMsgs()
constexpr uintptr_t kGhostTransmit = 0x08142ec0;  // GhostManager::transmit(BitStream*, PacketStatus&, uint)
// Client input path:
//   PlayerActionManager::processReceivedPacket (0x081484e0): 4-bit count, 32-bit index of the first action;
//     action i has index first+i (slot i: pam+0x88+i*0x18). processRcvdPlayerActions accepts an action only
//     if index > pam+0x68 (highest accepted), then ActionBuffer::pushBack(player+0x144).
//   GameServer::simulatePlayerUpdate takes ONE action per frame from the buffer and sets buf+0x8 = its index;
//     empty buffer = last input repeated, buf+0x8 unchanged.
//   GhostManager::updatePlayerControlObject sends the control object only when buf+0x8 changed since the
//     last packet (gm+0xe0 vs gm+0xe4): no consumed input = nothing to send = no packet.
constexpr uintptr_t kPamRecv       = 0x081484e0;  // PlayerActionManager::processReceivedPacket(BitStream*)
constexpr uintptr_t kPamGetError   = 0x08148840;  // its getError (vtable +0x24): identifies a PAM

struct Hook { uintptr_t target; uint8_t saved[5]; uint8_t trampoline[16]; };
Hook g_h_tm, g_h_gt, g_h_pr;

// Per PlayerActionManager: input packets / actions since the last packet sent to that client.
struct PamStat { void *pam; int pkts, accepted, rejected_pkts, last_first, last_count; };
constexpr int kPamSlots = 256;
PamStat g_pam[kPamSlots];
PamStat *pam_stat(void *pam)
{
    for (auto &p : g_pam) if (p.pam == pam) return &p;
    for (auto &p : g_pam) if (!p.pam) { memset(&p, 0, sizeof p); p.pam = pam; return &p; }
    return nullptr;
}

bool install(uintptr_t target, void *detour, Hook &h, const char *name)
{
    static const uint8_t expect[5] = { 0x55, 0x89, 0xe5, 0x57, 0x56 };
    h.target = target;
    if (memcmp((void *)target, expect, 5) != 0) {
        gfprintf(stderr, "[netdiag] %s @ 0x%08" PRIxPTR ": unexpected prologue, NOT hooked\n", name, target);
        return false;
    }
    long pg = getpagesize();
    if (mprotect((void *)(target & ~(uintptr_t)(pg - 1)), (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return false;
    memcpy(h.saved, (void *)target, 5);
    memcpy(h.trampoline, h.saved, 5);
    uint8_t *jmp = h.trampoline + 5;
    jmp[0] = 0xE9;
    int32_t rel = (int32_t)((target + 5) - (uintptr_t)(jmp + 5));
    memcpy(jmp + 1, &rel, 4);
    mprotect((void *)((uintptr_t)h.trampoline & ~(uintptr_t)(pg - 1)), (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC);
    uint8_t patch[5] = { 0xE9 };
    int32_t fwd = (int32_t)((uintptr_t)detour - (target + 5));
    memcpy(patch + 1, &fwd, 4);
    memcpy((void *)target, patch, 5);
    return true;
}

// Same, for a prologue of `len` (<= 11) position-independent bytes that must equal `expect`.
bool install_n(uintptr_t target, void *detour, Hook &h, const char *name, const uint8_t *expect, int len)
{
    h.target = target;
    if (memcmp((void *)target, expect, len) != 0) {
        gfprintf(stderr, "[netdiag] %s @ 0x%08" PRIxPTR ": unexpected prologue, NOT hooked\n", name, target);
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

typedef char (*fn_tm_t)(uint8_t *cc);
typedef int  (*fn_gt_t)(void *gm, uint8_t *bs, void *status, unsigned budget);
typedef int  (*fn_geterr_t)(void *mgr);

std::atomic<bool> g_enabled{false};   // netdiag_enabled: debugging only, off unless the conf says true
int g_gap_ms = 150;
int g_hooks = 63;   // 1 transmitMsgs, 2 GhostManager::transmit, 4 PAM::processReceivedPacket, 8 writeControlObjectState,
                   // 16 RotationalBundleNetworkable::getNetUpdate (+ rotfix), 32 BitStream writers

double now_s()
{
    struct timeval tv; gettimeofday(&tv, nullptr);
    return tv.tv_sec + tv.tv_usec * 1e-6;
}

// Per connection (keyed by pointer; a small open table is enough for a test server).
struct Stat {
    uint8_t *cc;
    double   last_sent;     // wall time of the last packet that went out
    int      calls, sends_none, aborts, ab_err[4], ab_ovf;
    int      gt_calls, gt_bits_max, gt_ovf;   // GhostManager::transmit since the last packet
    int      last_gt_bits;
    unsigned last_gt_budget;
    int      last_limit;
    bool     snap_done;     // the in-pause snapshot was logged
};
constexpr int kSlots = 256;
Stat g_st[kSlots];

Stat *stat_of(uint8_t *cc)
{
    for (auto &s : g_st) if (s.cc == cc) return &s;
    for (auto &s : g_st) if (!s.cc) { memset(&s, 0, sizeof s); s.cc = cc; s.last_sent = now_s(); return &s; }
    return nullptr;
}

// GhostManager -> its connection, set in the transmitMsgs detour (single main thread).
uint8_t *g_cur_cc = nullptr;

// GhostManager control object: id at gm+0xd8 (u16); it is only written when that id is in the client's
// "ghostables" set (std::set<unsigned short> at gm+0x100), filled by GameServer::confirmGhost (the client
// confirmed the ghost) and emptied by GameServer::destroyObject (updateGhostable, object + its children).
struct RbIt { void *node; };
typedef RbIt (*fn_setfind_t)(void *tree, const uint16_t *key);   // _Rb_tree<ushort>::find, ret 4 (sret)
constexpr uintptr_t kSetFind = 0x08144e20;
bool ctrl_in_set(uint8_t *gm, uint16_t id)
{
    RbIt it = reinterpret_cast<fn_setfind_t>(kSetFind)(gm + 0x100, &id);
    return it.node != *(void **)(gm + 0x100);
}
struct GmTrack { void *gm; int id; int in_set; double t_change; };
GmTrack g_gm[kSlots];
GmTrack *gm_track(void *gm)
{
    for (auto &g : g_gm) if (g.gm == gm) return &g;
    for (auto &g : g_gm) if (!g.gm) { g.gm = gm; g.id = -2; g.in_set = -1; g.t_change = 0; return &g; }
    return nullptr;
}
bool rate_ok();
long g_bs_err_total = 0;   // BitStream error flag 0->1 changes (detour_bs), read around a control write
void bs_report(bool force);

// GhostManager::writeControlObjectState(BitStream*) (0x081422b0): returns false = nothing written. Branches:
//   gm+0xec == -1 or gm+0xf8 <= 0 -> "fresh": new baseline slot (gm+0xf4+1)&7, NetworkManager vtbl+0x40;
//                                      failure logs "Failed to get baseLine"
//   else                           -> "delta" against baseline gm+0xec, object vtbl+0x4c; failure silent
// Per GhostManager: failed / ok writes since the last change, logged as runs.
constexpr uintptr_t kWriteCtl = 0x081422b0;
Hook g_h_wc;
struct WcTrack { void *gm; int fails, oks; bool failing; double t0; int br_fresh, br_delta; };
WcTrack g_wc[kSlots];
WcTrack *wc_track(void *gm)
{
    for (auto &w : g_wc) if (w.gm == gm) return &w;
    for (auto &w : g_wc) if (!w.gm) { memset(&w, 0, sizeof w); w.gm = gm; return &w; }
    return nullptr;
}
typedef char (*fn_wc_t)(uint8_t *gm, uint8_t *bs);
char detour_wc(uint8_t *gm, uint8_t *bs)
{
    int ec = *(int *)(gm + 0xec), f4 = *(int *)(gm + 0xf4), f8 = *(int *)(gm + 0xf8), e0 = *(int *)(gm + 0xe0);
    // getNetUpdateDelta refuses (returns false before writing) when descriptor+0x1c (worst-case bits of the
    // object's properties) > BitStream::getAvailableBits(). Read both before the call.
    typedef void *(*fn_getdesc_t)(void *nm, unsigned id);
    typedef int (*fn_avail_t)(void *bs);
    void *nm = *(void **)0x0874c0d4;
    uint8_t *desc = nm ? (uint8_t *)reinterpret_cast<fn_getdesc_t>(0x0842d2a0)(nm, *(uint16_t *)(gm + 0xd8)) : nullptr;
    int worst = desc ? *(int *)(desc + 0x1c) : -1;
    int props = desc ? (int)((*(uintptr_t *)(desc + 0x10) - *(uintptr_t *)(desc + 0xc)) / 12) : -1;
    int avail = bs ? reinterpret_cast<fn_avail_t>(0x083db300)(bs) : -1;
    long bse0 = g_bs_err_total;
    char r = reinterpret_cast<fn_wc_t>((void *)g_h_wc.trampoline)(gm, bs);
    long bse = g_bs_err_total - bse0;
    WcTrack *w = wc_track(gm);
    if (!w) return r;
    bool fresh = (ec == -1 || f8 <= 0);
    if (!r && e0 != -1) {
        ++w->fails; if (fresh) ++w->br_fresh; else ++w->br_delta;
        if (!w->failing) {
            w->failing = true; w->t0 = now_s();
            if (rate_ok())
                gprintf("[netdiag] gm=%p CONTROL WRITE FAILED (%s branch): baseline id 0xec=%d, slot 0xf4=%d, 0xf8=%d, "
                        "input %d, control id %u, bs overflow %d | descriptor %p worst-case bits %d, props %d, "
                        "available bits %d%s\n",
                        (void *)gm, fresh ? "fresh/new-baseline" : "delta", ec, f4, f8, e0,
                        *(uint16_t *)(gm + 0xd8), bs ? bs[0x20] : -1, (void *)desc, worst, props, avail,
                        worst > avail ? "  <-- WORST > AVAILABLE" : "", bse);
            bs_report(true);
            // The descriptor's property list: 12-byte entries from desc+0xc to desc+0x10; entry[0] -> ptr ->
            // property object (vtable: +0x18 delta write, +0x20 baseline write, +0x10 state mask).
            static int s_props_logged = 0;
            if (desc && s_props_logged < 3) {
                ++s_props_logged;
                uint8_t *p = *(uint8_t **)(desc + 0xc), *e = *(uint8_t **)(desc + 0x10);
                for (int k = 0; p && p < e && k < 16; p += 12, ++k) {
                    void *obj = **(void ***)p;
                    void **vt = obj ? *(void ***)obj : nullptr;
                    gprintf("[netdiag]   prop %d: entry %p obj %p vtable %p  delta(+0x18) %p  baseline(+0x20) %p  "
                            "mask(+0x10) %p\n", k, (void *)p, obj, (void *)vt,
                            vt ? vt[0x18 / 4] : nullptr, vt ? vt[0x20 / 4] : nullptr, vt ? vt[0x10 / 4] : nullptr);
                }
            }
        }
    } else if (r) {
        if (w->failing && rate_ok())
            gprintf("[netdiag] gm=%p control write OK again after %.0f ms, %d failed writes (fresh %d, delta %d) | "
                    "now baseline 0xec=%d, 0xf4=%d, 0xf8=%d | worst-case bits %d, props %d, available bits %d\n",
                    (void *)gm, (now_s() - w->t0) * 1000, w->fails, w->br_fresh, w->br_delta,
                    *(int *)(gm + 0xec), *(int *)(gm + 0xf4), *(int *)(gm + 0xf8), worst, props, avail);
        w->failing = false; w->fails = w->br_fresh = w->br_delta = 0;
    }
    return r;
}

int detour_gt(void *gm, uint8_t *bs, void *status, unsigned budget)
{
    uint8_t *g = (uint8_t *)gm;
    if (GmTrack *tr = gm_track(gm)) {
        int id = *(uint16_t *)(g + 0xd8);
        int in = ctrl_in_set(g, (uint16_t)id) ? 1 : 0;
        if (id != tr->id || in != tr->in_set) {
            double t = now_s();
            if (rate_ok())
                gprintf("[netdiag] gm=%p control object id %d -> %d, in ghostable set %d -> %d (after %.0f ms) | "
                        "active %d, pending input %d, last sent input %d\n",
                        gm, tr->id, id, tr->in_set, in, tr->t_change ? (t - tr->t_change) * 1000 : 0.0,
                        g[0x94], *(int *)(g + 0xe0), *(int *)(g + 0xe4));
            tr->id = id; tr->in_set = in; tr->t_change = t;
        }
    }
    int bits = reinterpret_cast<fn_gt_t>((void *)g_h_gt.trampoline)(gm, bs, status, budget);
    if (g_cur_cc) {
        if (Stat *s = stat_of(g_cur_cc)) {
            ++s->gt_calls;
            if (bits > s->gt_bits_max) s->gt_bits_max = bits;
            if (bs && bs[0x20]) ++s->gt_ovf;
            s->last_gt_bits = bits;
            s->last_gt_budget = budget;
        }
    }
    return bits;
}

typedef char (*fn_pr_t)(uint8_t *pam, void *bs);

char detour_pr(uint8_t *pam, void *bs)
{
    int hi_before = *(int *)(pam + 0x68);
    char r = reinterpret_cast<fn_pr_t>((void *)g_h_pr.trampoline)(pam, bs);
    if (PamStat *p = pam_stat(pam)) {
        int hi_after = *(int *)(pam + 0x68);
        ++p->pkts;
        if (hi_after > hi_before) p->accepted += hi_after - hi_before; else ++p->rejected_pkts;
        p->last_first = *(int *)(pam + 0x88);
    }
    return r;
}

// Input state of a connection's player: the PAM among cc's stream managers, and player+0x144 (ActionBuffer).
typedef int (*fn_size_t)(void *buf);
void input_state(uint8_t *cc, char *out, size_t n)
{
    uint8_t *pam = nullptr;
    static const int off[4] = { 0x1c, 0x20, 0x24, 0x28 };
    for (int k = 0; k < 4; ++k) {
        uint8_t *m = *(uint8_t **)(cc + off[k]);
        if (m && (*(void ***)m)[0x24 / 4] == (void *)kPamGetError) pam = m;
    }
    uint8_t *player = *(uint8_t **)(cc + 0x4);
    uint8_t *buf = player ? *(uint8_t **)(player + 0x144) : nullptr;
    PamStat *p = pam ? pam_stat(pam) : nullptr;
    snprintf(out, n, "input: pkts %d, actions accepted %d, pkts all-rejected %d, client first index %d | "
             "highest accepted %d | buffer size %d, next %d, last consumed %d",
             p ? p->pkts : -1, p ? p->accepted : -1, p ? p->rejected_pkts : -1, p ? p->last_first : -1,
             pam ? *(int *)(pam + 0x68) : -1,
             buf ? reinterpret_cast<fn_size_t>(0x08112720)(buf) : -1, buf ? *(int *)(buf + 0x4) : -1,
             buf ? *(int *)(buf + 0x8) : -1);
}
void reset_input_stats(uint8_t *cc)
{
    static const int off[4] = { 0x1c, 0x20, 0x24, 0x28 };
    for (int k = 0; k < 4; ++k) {
        uint8_t *m = *(uint8_t **)(cc + off[k]);
        if (m && (*(void ***)m)[0x24 / 4] == (void *)kPamGetError)
            if (PamStat *p = pam_stat(m)) { void *keep = p->pam; memset(p, 0, sizeof *p); p->pam = keep; }
    }
}

int rl_count = 0; double rl_t = 0;
bool rate_ok()
{
    double t = now_s();
    if (t - rl_t >= 1.0) { rl_t = t; rl_count = 0; }
    return ++rl_count <= 20;
}

char detour_tm(uint8_t *cc)
{
    if (!g_enabled.load(std::memory_order_relaxed))
        return reinterpret_cast<fn_tm_t>((void *)g_h_tm.trampoline)(cc);

    Stat *s = stat_of(cc);
    int before = *(int *)(cc + 0x74);
    g_cur_cc = cc;
    char r = reinterpret_cast<fn_tm_t>((void *)g_h_tm.trampoline)(cc);
    g_cur_cc = nullptr;
    if (!s) return r;
    int after = *(int *)(cc + 0x74);
    double t = now_s();
    ++s->calls;

    if (r == 0) {
        ++s->aborts;
        int errs[4]; bool any = false;
        static const int off[4] = { 0x1c, 0x20, 0x24, 0x28 };
        for (int k = 0; k < 4; ++k) {
            void *m = *(void **)(cc + off[k]);
            errs[k] = 0;
            if (m) {
                void **vt = *(void ***)m;
                errs[k] = reinterpret_cast<fn_geterr_t>(vt[0x24 / 4])(m);
                if (errs[k]) { ++s->ab_err[k]; any = true; }
            }
        }
        if (!any) ++s->ab_ovf;   // overflow path (flag already reset by the game)
        if (rate_ok())
            gprintf("[netdiag] cc=%p ABORT packet: getError 1c=%d 20=%d 24=%d 28=%d %s | ghost bits %d budget %u | "
                    "pkt limit %d B, hz %d\n",
                    (void *)cc, errs[0], errs[1], errs[2], errs[3], any ? "" : "(no error -> BitStream overflow)",
                    s->last_gt_bits, s->last_gt_budget, *(int *)(cc + 0x10), *(int *)(cc + 0x0c));
        return r;
    }
    if (after == before) {
        ++s->sends_none;
        // One snapshot 300 ms into a pause: the input state while it is happening.
        if (!s->snap_done && t - s->last_sent >= 0.3) {
            s->snap_done = true;
            char in[320]; input_state(cc, in, sizeof in);
            if (rate_ok())
                gprintf("[netdiag] cc=%p IN PAUSE %4.0f ms: %s | ghost max bits %d\n",
                        (void *)cc, (t - s->last_sent) * 1000, in, s->gt_bits_max);
        }
        return r;
    }

    double gap = t - s->last_sent;
    if (gap * 1000 >= g_gap_ms && rate_ok()) {
        char in[320]; input_state(cc, in, sizeof in);
        gprintf("[netdiag] cc=%p send gap %4.0f ms: calls %d, aborts %d (err 1c/20/24/28 = %d/%d/%d/%d, ovf %d), "
                "no-send %d | ghost transmit calls %d, max bits %d, ovf %d | flags 9=%d a=%d | %s\n",
                (void *)cc, gap * 1000, s->calls, s->aborts, s->ab_err[0], s->ab_err[1], s->ab_err[2], s->ab_err[3],
                s->ab_ovf, s->sends_none, s->gt_calls, s->gt_bits_max, s->gt_ovf,
                cc[0x9], cc[0xa], in);
    }
    uint8_t *keep = s->cc;
    memset(s, 0, sizeof *s);
    s->cc = keep;
    s->last_sent = t;
    reset_input_stats(cc);
    return r;
}

// BitStream writers that set the error flag (bs+0x20 = 1). Hooked (netdiag_hooks bit 32): at the outermost
// writer level, a 0 -> 1 change of the flag is counted per (writer, game call site), with the arguments.
struct BsW { uintptr_t addr; const char *name; const uint8_t *pro; int len; };
const uint8_t kPro5[]  = { 0x55, 0x89, 0xe5, 0x57, 0x56 };
const uint8_t kProWsf3[] = { 0x55, 0x89, 0xe5, 0x81, 0xec, 0x48, 0x01, 0x00, 0x00 };
const uint8_t kProWsf2[] = { 0x55, 0x89, 0xe5, 0x81, 0xec, 0x58, 0x01, 0x00, 0x00 };
const uint8_t kProWuf3[] = { 0x55, 0x89, 0xe5, 0x81, 0xec, 0x48, 0x01, 0x00, 0x00 };
const uint8_t kProWuf2[] = { 0x55, 0x89, 0xe5, 0x53, 0x81, 0xec, 0x54, 0x01, 0x00, 0x00 };
constexpr int kBsW = 6;
const BsW g_bsw[kBsW] = {
    { 0x083da080, "writeUnsigned(uint,uint,uint)",   kPro5,    5 },
    { 0x083da220, "writeSignedFloat(v,bits,range)",  kProWsf3, 9 },
    { 0x083da2b0, "writeSignedFloat(v,bits)",        kProWsf2, 9 },
    { 0x083da3e0, "writeUnsignedFloat(v,bits,range)", kProWuf3, 9 },
    { 0x083da490, "writeUnsignedFloat(v,bits)",      kProWuf2, 10 },
    { 0x083da5e0, "writeNormalVector(vec,bits)",     kPro5,    5 },
};
// writeBits(void const*, uint) (0x083db030, error code 1 = no room) is hooked too, as index 6.
Hook g_h_bs[kBsW + 1];
int g_bs_depth = 0;
struct BsErr { int w; uintptr_t site; int n; uint32_t a, b, c; int avail; };
constexpr int kBsErr = 32;
BsErr g_bse[kBsErr];
double g_bse_t = 0;
typedef int (*fn_bsw_t)(uint8_t *bs, uint32_t a, uint32_t b, uint32_t c);
static inline float as_f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
void bs_report(bool force)
{
    double t = now_s();
    if (!force && t - g_bse_t < 1.0) return;
    g_bse_t = t;
    for (auto &e : g_bse) {
        if (!e.n) continue;
        const char *nm = e.w < kBsW ? g_bsw[e.w].name : "writeBits(ptr,bits)";
        if (rate_ok())
            gprintf("[netdiag] BITSTREAM ERROR x%d in %s called from 0x%08x | last args: as float %.4f, %d, %.4f "
                    "| as int %u, %u, %u | available bits %d\n", e.n, nm, (unsigned)e.site,
                    as_f(e.a), (int)e.b, as_f(e.c), e.a, e.b, e.c, e.avail);
        e.n = 0;
    }
}
template <int I>
int detour_bs(uint8_t *bs, uint32_t a, uint32_t b, uint32_t c)
{
    uintptr_t site = (uintptr_t)__builtin_return_address(0);
    bool top = (g_bs_depth == 0);
    uint8_t before = bs ? bs[0x20] : 1;
    ++g_bs_depth;
    int r = reinterpret_cast<fn_bsw_t>((void *)g_h_bs[I].trampoline)(bs, a, b, c);
    --g_bs_depth;
    if (top && !before && bs && bs[0x20]) {
        ++g_bs_err_total;
        BsErr *slot = nullptr;
        for (auto &e : g_bse) if (e.n && e.w == I && e.site == site) { slot = &e; break; }
        if (!slot) for (auto &e : g_bse) if (!e.n) { slot = &e; slot->w = I; slot->site = site; break; }
        if (slot) {
            ++slot->n; slot->a = a; slot->b = b; slot->c = c;
            slot->avail = reinterpret_cast<int (*)(void *)>(0x083db300)(bs);
        }
        bs_report(false);
    }
    return r;
}
typedef int (*fn_detour_bs_t)(uint8_t *, uint32_t, uint32_t, uint32_t);
const fn_detour_bs_t g_bs_detours[kBsW + 1] = { detour_bs<0>, detour_bs<1>, detour_bs<2>, detour_bs<3>,
                                                detour_bs<4>, detour_bs<5>, detour_bs<6> };

// RotationalBundleNetworkable::getNetUpdate(BitStream&, BaseLineData*, uint mask, int, bool) (0x082345c0):
// writes a 7-bit mask (arg & this+0x4c), then per bit one BitStream::writeSignedFloat(value, 16 bits, range)
// from entry = this+0x50 table [this+0x28] (11 dwords each), bundle = *(this+0x3c) -> +0x4c:
//   0x01 entry+0x10 range 180      0x08 entry+0x04 range |bundle+0x174|*16
//   0x02 entry+0x14 range 180      0x10 entry+0x08 range |bundle+0x178|*16
//   0x04 entry+0x18 range 180      0x20 entry+0x0c range |bundle+0x17c|*16
//   0x40 entry+0x1c range 41
// writeSignedFloat with |value| > range writes NOTHING and sets the BitStream error flag (bs+0x20 = 1,
// +0x24 = 4); getNetUpdate then returns false -> getNetUpdateDelta fails -> writeControlObjectState fails ->
// no control state -> often no packet at all for the pilot (the Flettner freezes).
// Fix (netdiag_rotfix, default on): clamp the value to +-range for this one call, restore it afterwards, so
// the game state is untouched and the client gets the nearest representable value instead of nothing.
constexpr uintptr_t kRbGetNetUpdate = 0x082345c0;
Hook g_h_rb;
bool g_rotfix = true;
struct RbStat { int calls, oor[7], fails; float worst_v[7], worst_r[7]; double t; };
RbStat g_rb;
typedef char (*fn_rb_t)(uint8_t *self, void *bs, void *bl, unsigned mask, int a, int b);
char detour_rb(uint8_t *self, uint8_t *bs, void *bl, unsigned mask, int a, int b)
{
    unsigned m = mask & *(unsigned *)(self + 0x4c);
    uint8_t *tab = *(uint8_t **)(self + 0x50);
    uint8_t *e = tab ? tab + *(int *)(self + 0x28) * 44 : nullptr;
    uint8_t *own = *(uint8_t **)(self + 0x3c);
    uint8_t *bun = own ? *(uint8_t **)(own + 0x4c) : nullptr;
    struct F { int bit, off; float range; } f[7] = {
        { 0x01, 0x10, 180.f }, { 0x02, 0x14, 180.f }, { 0x04, 0x18, 180.f },
        { 0x08, 0x04, bun ? fabsf(*(float *)(bun + 0x174)) * 16.f : 0.f },
        { 0x10, 0x08, bun ? fabsf(*(float *)(bun + 0x178)) * 16.f : 0.f },
        { 0x20, 0x0c, bun ? fabsf(*(float *)(bun + 0x17c)) * 16.f : 0.f },
        { 0x40, 0x1c, 41.f } };
    float saved[7]; bool changed[7] = {};
    bool any = false;
    ++g_rb.calls;
    for (int k = 0; e && k < 7; ++k) {
        if (!(m & f[k].bit) || (k >= 3 && k <= 5 && !bun)) continue;
        float *v = (float *)(e + f[k].off), r = f[k].range;
        if (*v > r || *v < -r) {
            any = true; ++g_rb.oor[k];
            if (fabsf(*v) - r > fabsf(g_rb.worst_v[k]) - g_rb.worst_r[k]) { g_rb.worst_v[k] = *v; g_rb.worst_r[k] = r; }
            if (g_rotfix) { saved[k] = *v; changed[k] = true; *v = *v > r ? r : -r; }
        }
    }
    char res = reinterpret_cast<fn_rb_t>((void *)g_h_rb.trampoline)(self, bs, bl, mask, a, b);
    for (int k = 0; k < 7; ++k) if (changed[k]) *(float *)(e + f[k].off) = saved[k];
    if (!res) ++g_rb.fails;
    double t = now_s();
    if (any && t - g_rb.t >= 1.0 && rate_ok()) {
        static const char *nm[7] = { "ang0", "ang1", "ang2", "spd0", "spd1", "spd2", "f40" };
        char buf[400]; int n = 0;
        for (int k = 0; k < 7; ++k)
            if (g_rb.oor[k])
                n += snprintf(buf + n, sizeof buf - n, " %s x%d (worst %.3f vs range %.3f)", nm[k], g_rb.oor[k],
                              g_rb.worst_v[k], g_rb.worst_r[k]);
        gprintf("[netdiag] rotbundle OUT OF RANGE in %d getNetUpdate calls, %d returned false, fix %s:%s\n",
                g_rb.calls, g_rb.fails, g_rotfix ? "ON (clamped)" : "off", buf);
        memset(&g_rb, 0, sizeof g_rb);
        g_rb.t = t;
    }
    return res;
}

// (EngineNetworkable::getNetUpdate, the Flettner freeze, is fixed in netfix.cpp.)

} // namespace

void init()
{
    FILE *f = fopen(g_conf_path_shared, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof line, f)) {
            char k[64], v[64];
            if (sscanf(line, " %63[^= ] = %63s", k, v) != 2 || k[0] == '#') continue;
            if (!strcmp(k, "netdiag_enabled")) g_enabled.store(!strcmp(v, "true") || !strcmp(v, "1"));
            else if (!strcmp(k, "netdiag_gap_ms")) g_gap_ms = atoi(v) > 0 ? atoi(v) : 150;
            else if (!strcmp(k, "netdiag_hooks")) g_hooks = atoi(v);   // 1 transmitMsgs, 2 GhostManager::transmit, 3 both
            else if (!strcmp(k, "netdiag_rotfix")) g_rotfix = !strcmp(v, "true") || !strcmp(v, "1");
        }
        fclose(f);
    }
    if (!g_enabled.load()) { gprintf("[netdiag] send diagnostics off (netdiag_enabled = false): no hooks\n"); return; }
    bool a = (g_hooks & 1) && install(kTransmitMsgs, (void *)detour_tm, g_h_tm, "ClientConnection::transmitMsgs");
    bool b = (g_hooks & 2) && install(kGhostTransmit, (void *)detour_gt, g_h_gt, "GhostManager::transmit");
    bool c = (g_hooks & 4) && install(kPamRecv, (void *)detour_pr, g_h_pr, "PlayerActionManager::processReceivedPacket");
    gprintf("[netdiag] input hook PlayerActionManager::processReceivedPacket %s\n", c ? "OK" : "off/FAILED");
    bool d = (g_hooks & 8) && install(kWriteCtl, (void *)detour_wc, g_h_wc, "GhostManager::writeControlObjectState");
    gprintf("[netdiag] hook GhostManager::writeControlObjectState %s\n", d ? "OK" : "off/FAILED");
    bool e = (g_hooks & 16) && install(kRbGetNetUpdate, (void *)detour_rb, g_h_rb, "RotationalBundleNetworkable::getNetUpdate");
    gprintf("[netdiag] hook RotationalBundleNetworkable::getNetUpdate %s, rotfix %s\n", e ? "OK" : "off/FAILED",
            g_rotfix ? "on" : "off");
    if (g_hooks & 32) {
        int ok = 0;
        for (int k = 0; k < kBsW; ++k)
            ok += install_n(g_bsw[k].addr, (void *)g_bs_detours[k], g_h_bs[k], g_bsw[k].name, g_bsw[k].pro, g_bsw[k].len);
        ok += install_n(0x083db030, (void *)g_bs_detours[kBsW], g_h_bs[kBsW], "writeBits", kPro5, 5);
        gprintf("[netdiag] BitStream writer hooks: %d of %d OK\n", ok, kBsW + 1);
    }
    gprintf("[netdiag] send diagnostics %s, gap threshold %d ms | hooks: transmitMsgs %s | GhostManager::transmit %s\n",
            g_enabled.load() ? "on" : "off", g_gap_ms, a ? "OK" : "FAILED", b ? "OK" : "FAILED");
}

} // namespace netdiag
