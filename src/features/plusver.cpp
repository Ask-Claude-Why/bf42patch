/*
 * bf42patch — BF42 PLUS CLIENT-VERSION DETECTION / WARNING / PERSISTENCE
 *                 (definitions)
 *
 * Reads each client's version tag from the connect handshake, saves it to
 * player.txt, warns players on vanilla or an old BF42 Plus, and kicks clients
 * that match a client_kick rule.
 */

#include "plusver.h"
#include "addresses.h"
#include "config.h"       // gprintf, gfprintf
#include "playerinfo.h"   // playerinfo::lookup
#include "chat.h"         // chat::send_to_player, chat::g_server
#include "platform_features.h"   // BF_HAVE_SPECTATOR (player.txt)
#if BF_HAVE_SPECTATOR
#include "spectator.h"    // bf_patch::setPlusVersion
#endif
#include "engine.h"       // BF_THISCALL

#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#ifdef _WIN32
#include "hook.h"         // hook::install
#else
#include <unistd.h>       // getpagesize
#include <sys/mman.h>     // mprotect, PROT_*
#endif

namespace plusver {


/* ---- config (read at server start by load_config) ---------------------- */

/* Warn each player on an old BF42 Plus once per this many seconds, and each
 * player without Plus once per g_warn_vanilla_interval_s. 0 = no warning for
 * that group (detection, logging and player.txt stay on). */
std::atomic<int> g_warn_interval_s{360};
std::atomic<int> g_warn_vanilla_interval_s{360};

/* Minimum acceptable version. Anything strictly older (lexicographic over
 * major, minor, patch, build, proto) is warned. Default = v1.3.4 build 15
 * proto 2, the current release at time of writing. */
std::atomic<int> g_min_maj{1};
std::atomic<int> g_min_min{3};
std::atomic<int> g_min_patch{4};
std::atomic<int> g_min_build{15};
std::atomic<int> g_min_proto{2};

/* ---- per-player table (fixed array: NO heap, safe for the net-thread tap) */

struct Entry {
    bool     present  = false;   // an ACK has been seen for this id
    bool     has_plus = false;   // byte[1] == '+'
    bool     saved    = false;   // version already written to player.txt
    uint8_t  maj = 0, min = 0, patch = 0, build = 0, proto = 0;
    uint32_t last_warn_ms = 0;   // last warn time (0 = never), main thread
    uint16_t fail_count   = 0;   // consecutive failed lookups (resolve retry)
    bool     kicked       = false; // client_kick: kick issued
    uint8_t  tag          = 0;     // byte[1] of the handshake: '+' = Plus, 0 = vanilla, else another client
};

/* ---- client_kick rules ------------------------------------------------ *
 *   client_kick = <who> | <message>      (repeatable, first match wins)
 *   who: vanilla | plus | [plus] 1.3.4 | [plus] 1.3.4b15 | [plus] <1.3.4b15
 *        | tag:0x45 / tag:E  (another client's handshake tag byte)
 * The handshake (ConnectAcceptAck) is a fixed 8-byte packet: NetServer::_update
 * only handles it at exactly 8 bytes, so a client tag can never be longer than
 * that; the conf side is bounded below (who 63, message 255 characters). */
struct KickRule {
    enum Kind { VANILLA, PLUS, EXACT, OLDER, TAG } kind;
    int  v[4];          // maj, min, patch, build
    int  nv;            // fields given (EXACT compares only these)
    int  tag;           // TAG: the byte[1] value
    char who[64];
    char msg[256];
};
static constexpr int kMaxKickRules = 16;
static KickRule   g_kick[kMaxKickRules];
static int        g_nkick = 0;
static std::mutex g_kick_mtx;

static Entry      g_tab[256];    // indexed by (player id & 0xff)
static std::mutex g_mtx;

static uint32_t now_ms() {
    return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

/* ASCII case-insensitive compare (strcasecmp is not on Windows). */
static int ci_ncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        int ca = std::tolower((unsigned char)a[i]), cb = std::tolower((unsigned char)b[i]);
        if (ca != cb) return ca - cb;
        if (!ca) return 0;
    }
    return 0;
}
static int ci_cmp(const char *a, const char *b) { return ci_ncmp(a, b, (size_t)-1); }

/* ---- the ACK tap (NETWORK THREAD) ------------------------------------- *
 * Reached from the trampoline with the packet pointer pushed as the only
 * argument. Keep this cheap and heap-free: parse, log, store. cdecl so the
 * trampoline's `push eax; call; add esp,4` is correct.                     */
extern "C" void __attribute__((cdecl)) plus_ack_hook(unsigned char *data)
{
    if (!data) return;

    int  id   = data[0] & 0xff;
    bool plus = (data[1] == '+');

    {
        std::lock_guard<std::mutex> lk(g_mtx);
        Entry &e = g_tab[id];
        e.present  = true;
        e.has_plus = plus;
        if (plus) {
            e.maj   = data[3];
            e.min   = data[4];
            e.patch = data[5];
            e.build = (uint8_t)(data[2] & 0x0F);
            e.proto = data[6];
        } else {
            e.maj = e.min = e.patch = e.build = e.proto = 0;
        }
        e.saved = false;   // (re)connect -> re-persist on the next tick
        e.last_warn_ms = 0; // warn the (possibly new) occupant promptly
        e.fail_count   = 0; // restart the resolve-retry window
    }

    {
        std::lock_guard<std::mutex> lk(g_mtx);
        Entry &e = g_tab[id];
        e.kicked = false;
        e.tag    = data[1];
    }

    if (plus)
        ::gprintf("[plus] player %d: BF42 Plus v%u.%u.%u build %u proto %u\n",
                  id, data[3], data[4], data[5],
                  (unsigned)(data[2] & 0x0F), data[6]);
    else if (data[1] == 0)
        ::gprintf("[plus] player %d: vanilla — no BF42 Plus\n", id);
    else
        ::gprintf("[plus] player %d: not BF42 Plus, client tag 0x%02X (bytes %02X %02X %02X %02X %02X %02X)"
                  " -> client_kick = tag:0x%02X | ...\n",
                  id, data[1], data[1], data[2], data[3], data[4], data[5], data[6], data[1]);
}

#ifdef _WIN32
/* ---- Windows: hook on the entry of NetServer::handleConnectAcceptAck --- *
 * thiscall(NetServer *this, ConnectAcceptAckPacket &p): the packet bytes are
 * at the argument, byte 0 = player id (same data as the Linux tap). */
using ack_fn = int (BF_THISCALL *)(void *self, unsigned char *data);
static ack_fn g_ack_orig = nullptr;
static int BF_THISCALL ack_entry(void *self, unsigned char *data)
{
    plus_ack_hook(data);
    return g_ack_orig(self, data);
}

void install_hook()
{
    void *orig = nullptr;
    if (!hook::install(bfaddr::plusver::ackHandler, reinterpret_cast<const void *>(&ack_entry),
                       bfaddr::plusver::kAckHandlerCode, sizeof bfaddr::plusver::kAckHandlerCode, &orig)) {
        ::gfprintf(stderr, "[plus] unexpected bytes at 0x%08lX: version detection NOT installed\n",
                   (unsigned long)bfaddr::plusver::ackHandler);
        return;
    }
    g_ack_orig = reinterpret_cast<ack_fn>(orig);
    ::gprintf("[plus] version hook installed @ 0x%08lX\n", (unsigned long)bfaddr::plusver::ackHandler);
}
#else
/* ---- trampoline + installer ------------------------------------------- *
 * Mirrors the stand-alone patch byte for byte. The 5 stolen bytes at the
 * hook site are MOV BL,[EAX] (8A 18) + LEA EDX,[EDI+8] (8D 57 08); execution
 * resumes at 0x08436579.                                                   */
static unsigned char    g_tramp[32];

static void write_jmp(uintptr_t src, uintptr_t dst)
{
    uintptr_t page = src & ~(uintptr_t)(getpagesize() - 1);
    mprotect((void *)page, (size_t)getpagesize() * 2,
             PROT_READ | PROT_WRITE | PROT_EXEC);
    unsigned char *p = (unsigned char *)src;
    int32_t rel = (int32_t)(dst - src - 5);   // 32-bit modular; wraps fine
    p[0] = 0xE9;
    std::memcpy(p + 1, &rel, 4);
    mprotect((void *)page, (size_t)getpagesize() * 2, PROT_READ | PROT_EXEC);
}

void install_hook()
{
    uintptr_t tpage = (uintptr_t)g_tramp & ~(uintptr_t)(getpagesize() - 1);
    mprotect((void *)tpage, (size_t)getpagesize() * 2,
             PROT_READ | PROT_WRITE | PROT_EXEC);

    unsigned char *t = g_tramp;
    *t++ = 0x60;                              // pushad
    *t++ = 0x50;                              // push eax  (packet ptr)
    uintptr_t call_from = (uintptr_t)t + 5;   // call plus_ack_hook
    int32_t   call_rel  = (int32_t)((uintptr_t)&plus_ack_hook - call_from);
    *t++ = 0xE8; std::memcpy(t, &call_rel, 4); t += 4;
    *t++ = 0x83; *t++ = 0xC4; *t++ = 0x04;    // add esp, 4
    *t++ = 0x61;                              // popad
    *t++ = 0x8A; *t++ = 0x18;                 // stolen: mov bl,[eax]
    *t++ = 0x8D; *t++ = 0x57; *t++ = 0x08;    // stolen: lea edx,[edi+8]
    uintptr_t jmp_from = (uintptr_t)t + 5;    // jmp 0x08436579
    int32_t   jmp_rel  = (int32_t)(bfaddr::plusver::resume - jmp_from);
    *t++ = 0xE9; std::memcpy(t, &jmp_rel, 4); t += 4;

    write_jmp(bfaddr::plusver::hookSite, (uintptr_t)g_tramp);

    ::gprintf("[plus] version hook installed @ 0x%08lX -> trampoline %p\n",
              (unsigned long)bfaddr::plusver::hookSite, (void *)g_tramp);
}

#endif /* _WIN32 */

/* ---- config (read once at startup from the shared bf42patch.conf) ------ *
 * Self-contained C-style parse so this section owns its own keys without
 * touching the latency live-reload machinery. Re-call to re-read.          */
bool client_version(int id, bool *has_plus, char *ver, unsigned n)
{
    if (id < 0 || id > 255) return false;
    Entry e;
    { std::lock_guard<std::mutex> lk(g_mtx); e = g_tab[id]; }
    if (!e.present) return false;
    *has_plus = e.has_plus;
    if (n) {
        if (e.has_plus) std::snprintf(ver, n, "%u.%u.%ub%u", e.maj, e.min, e.patch, e.build);
        else ver[0] = 0;
    }
    return true;
}

void load_config(const char *path)
{
    FILE *f = std::fopen(path, "rb");
    if (f) {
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
            char *ve = val + std::strlen(val);
            while (ve > val && (ve[-1] == '\n' || ve[-1] == '\r' ||
                               ve[-1] == ' '  || ve[-1] == '\t')) *--ve = '\0';

            if      (std::strcmp(key, "plus_warn_interval_s") == 0) g_warn_interval_s.store(std::atoi(val));
            else if (std::strcmp(key, "plus_warn_vanilla_interval_s") == 0) g_warn_vanilla_interval_s.store(std::atoi(val));
            else if (std::strcmp(key, "plus_min_build")       == 0) g_min_build.store(std::atoi(val));
            else if (std::strcmp(key, "plus_min_proto")       == 0) g_min_proto.store(std::atoi(val));
            else if (std::strcmp(key, "plus_min_version")     == 0) {
                int a = 0, b = 0, c = 0;
                if (std::sscanf(val, "%d.%d.%d", &a, &b, &c) >= 1) {
                    g_min_maj.store(a); g_min_min.store(b); g_min_patch.store(c);
                }
            }
        }
        std::fclose(f);
    }
    ::gprintf("[plus] config: warn old Plus every %ds, no Plus every %ds (0=off), "
              "min v%d.%d.%d build %d proto %d\n",
              g_warn_interval_s.load(), g_warn_vanilla_interval_s.load(),
              g_min_maj.load(), g_min_min.load(),
              g_min_patch.load(), g_min_build.load(), g_min_proto.load());
    reload_kick(path);
}

/* ---- client_kick ------------------------------------------------------ */
static bool parse_kick_rule(char *val, KickRule &r)
{
    char *bar = std::strchr(val, '|');
    if (!bar) return false;
    *bar = '\0';
    char *who = val, *msg = bar + 1;
    while (*who == ' ' || *who == '\t') ++who;
    char *we = who + std::strlen(who);
    while (we > who && (we[-1] == ' ' || we[-1] == '\t')) *--we = '\0';
    while (*msg == ' ' || *msg == '\t') ++msg;
    if (!*who || !*msg) return false;
    if (std::strlen(who) >= sizeof r.who) {
        ::gfprintf(stderr, "[plus] client_kick: version '%.40s...' is too long (max %u characters)\n",
                   who, (unsigned)sizeof r.who - 1);
        return false;
    }
    std::memset(&r, 0, sizeof r);
    std::snprintf(r.who, sizeof r.who, "%s", who);
    if (std::strlen(msg) >= sizeof r.msg)
        ::gfprintf(stderr, "[plus] client_kick '%s': kick message cut to %u characters\n",
                   r.who, (unsigned)sizeof r.msg - 1);
    std::snprintf(r.msg, sizeof r.msg, "%.*s", (int)sizeof r.msg - 1, msg);
    if (ci_cmp(who, "vanilla") == 0) { r.kind = KickRule::VANILLA; return true; }
    if (ci_cmp(who, "plus") == 0)    { r.kind = KickRule::PLUS;    return true; }
    if (ci_ncmp(who, "tag:", 4) == 0) {           /* tag:0x45  tag:69  tag:E */
        const char *t = who + 4;
        char *end;
        long x;
        if (t[0] && !t[1] && t[0] != '0') x = (unsigned char)t[0];   // one character
        else {
            x = std::strtol(t, &end, 0);
            if (end == t || *end) return false;
        }
        if (x <= 0 || x > 255 || x == '+') return false;  // 0 = vanilla, '+' = Plus: use those words
        r.kind = KickRule::TAG;
        r.tag  = (int)x;
        return true;
    }
    const char *p = who;
    if (ci_ncmp(p, "plus", 4) == 0 && (p[4] == ' ' || p[4] == '\t')) {   /* "plus 1.3.4" */
        p += 4;
        while (*p == ' ' || *p == '\t') ++p;
    }
    r.kind = KickRule::EXACT;
    if (*p == '<') { r.kind = KickRule::OLDER; ++p; }
    /* 1.3.4  1.3.4b15  1.3.4.15 */
    for (r.nv = 0; r.nv < 4; ) {
        char *end;
        long x = std::strtol(p, &end, 10);
        if (end == p || x < 0 || x > 255) return false;
        r.v[r.nv++] = (int)x;
        p = end;
        if (*p == '\0') break;
        if (r.nv == 4) return false;
        if (r.nv < 3 ? *p != '.' : (*p != 'b' && *p != 'B' && *p != '.')) return false;
        ++p;
    }
    return *p == '\0' && r.nv >= 1;
}

static bool kick_rule_matches(const KickRule &r, const Entry &e)
{
    if (r.kind == KickRule::VANILLA) return !e.has_plus;   // every client without Plus
    if (r.kind == KickRule::TAG)     return !e.has_plus && e.tag == r.tag;
    if (!e.has_plus) return false;
    if (r.kind == KickRule::PLUS) return true;
    const int a[4] = { e.maj, e.min, e.patch, e.build };
    if (r.kind == KickRule::EXACT) {
        for (int i = 0; i < r.nv; ++i) if (a[i] != r.v[i]) return false;
        return true;
    }
    for (int i = 0; i < 4; ++i) {                     // OLDER: missing fields = 0
        int m = i < r.nv ? r.v[i] : 0;
        if (a[i] != m) return a[i] < m;
    }
    return false;
}

/* index of the first matching rule, -1 none; copies its message */
static int kick_match(const Entry &e, char *msg, size_t n)
{
    std::lock_guard<std::mutex> lk(g_kick_mtx);
    for (int i = 0; i < g_nkick; ++i)
        if (kick_rule_matches(g_kick[i], e)) {
            if (msg) std::snprintf(msg, n, "%s", g_kick[i].msg);
            return i;
        }
    return -1;
}

/* GameServer::kickPlayer(int, const char *reason): the game's own kick with a
 * reason; the client gets the text with the disconnect. Main thread. */
typedef void (BF_THISCALL *fn_kick_reason_t)(void *gs, int id, const char *reason);

static bool kick_with_reason(int id, const char *reason)
{
    void *gs = (void *)::chat::g_server;
    if (!gs) return false;
    ((fn_kick_reason_t)bfaddr::plusver::kickPlayerReason)(
        static_cast<char *>(gs) + bfaddr::plusver::kickThisOffset, id, reason);
    return true;
}

void reload_kick(const char *path)
{
    FILE *f = std::fopen(path, "rb");
    if (!f) return;
    KickRule rules[kMaxKickRules];
    int n = 0;
    char line[1024];
    while (std::fgets(line, sizeof line, f)) {
        /* a line longer than the buffer: use its start, skip the rest (so the
         * rest is not read as a line of its own) */
        if (!std::strchr(line, '\n') && !std::feof(f)) {
            int c;
            while ((c = std::fgetc(f)) != EOF && c != '\n') {}
        }
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == ';' || *p == '\n' || *p == '\r' || *p == '\0') continue;
        char *eq = std::strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p, *ke = eq - 1;
        while (ke >= key && (*ke == ' ' || *ke == '\t')) *ke-- = '\0';
        char *val = eq + 1;
        while (*val == ' ' || *val == '\t') ++val;
        char *ve = val + std::strlen(val);
        while (ve > val && (ve[-1] == '\n' || ve[-1] == '\r' || ve[-1] == ' ' || ve[-1] == '\t')) *--ve = '\0';
        if (std::strcmp(key, "client_kick") == 0) {
            if (n >= kMaxKickRules) { ::gfprintf(stderr, "[plus] only the first %d client_kick lines are used\n", kMaxKickRules); continue; }
            char copy[1024];
            std::snprintf(copy, sizeof copy, "%s", val);
            if (parse_kick_rule(copy, rules[n])) ++n;
            else ::gfprintf(stderr, "[plus] client_kick='%.80s' invalid: use <vanilla|plus|1.3.4|1.3.4b15|<1.3.4b15|tag:0x45> | <message>\n", val);
        }
    }
    std::fclose(f);
    std::lock_guard<std::mutex> lk(g_kick_mtx);
    static bool s_first = true;
    bool changed = s_first || n != g_nkick;
    for (int i = 0; !changed && i < n; ++i)
        changed = std::memcmp(&rules[i], &g_kick[i], sizeof(KickRule)) != 0;
    std::memcpy(g_kick, rules, sizeof(KickRule) * n);
    g_nkick = n;
    if (changed) {
        if (!n) ::gprintf("[plus] client_kick: no rules (nobody is kicked for the client version)\n");
        else    ::gprintf("[plus] client_kick: %d rule(s)\n", n);
        for (int i = 0; i < n; ++i) ::gprintf("[plus]   %s -> \"%s\"\n", rules[i].who, rules[i].msg);
    }
    s_first = false;
}

/* ---- version comparison ----------------------------------------------- */
static bool older_than_min(const Entry &e)
{
    const uint8_t a[5] = { e.maj, e.min, e.patch, e.build, e.proto };
    const uint8_t m[5] = {
        (uint8_t)g_min_maj.load(),   (uint8_t)g_min_min.load(),
        (uint8_t)g_min_patch.load(), (uint8_t)g_min_build.load(),
        (uint8_t)g_min_proto.load()
    };
    for (int i = 0; i < 5; ++i)
        if (a[i] != m[i]) return a[i] < m[i];
    return false;   // exactly the minimum is acceptable
}

/* ---- periodic processing (MAIN THREAD, from hook_updateGameLogic) ------ *
 * For every tracked player: confirm they're still connected (a PunkBuster
 * lookup also yields their name + CD-key hash), persist their version once,
 * and — if out of date or running no Plus — send the two warning lines no
 * more often than the configured interval.                                 */
void tick()
{
    const int      interval_old     = g_warn_interval_s.load();
    const int      interval_vanilla = g_warn_vanilla_interval_s.load();
    const uint32_t now      = now_ms();

    for (int id = 0; id < 256; ++id) {
        Entry e;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            if (!g_tab[id].present) continue;
            e = g_tab[id];
        }

        /* Resolve player -> name + CD-key hash. The connect-accept ACK that
         * feeds us arrives BEFORE the player is registered with the player
         * manager / PunkBuster, so this legitimately fails for the first
         * second or two after a client connects. Do NOT drop the entry on a
         * miss — keep retrying until the player resolves (then persist + warn),
         * and only forget a player once they were resolved earlier and have
         * now disappeared (i.e. disconnected). */
        char name[36], ip[24], hash[48];
        if (!playerinfo::lookup(id, name, sizeof name, ip, sizeof ip,
                                hash, sizeof hash)) {
            std::lock_guard<std::mutex> lk(g_mtx);
            Entry &g = g_tab[id];
            ++g.fail_count;
            if (g.saved && g.fail_count > 5) {
                g.present = false;          // was here, now gone -> forget
            } else if (!g.saved && g.fail_count == 300) {
                // Surfaced once: still unresolved long after the ACK. Normal if
                // the client is sitting at the join screen; if it NEVER clears
                // for anyone, the ACK id and the player-manager id disagree.
                ::gprintf("[plus] player %d: not resolved yet after many tries "
                          "(client still connecting, PB off, or id mismatch)\n", id);
            }
            continue;
        }
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            g_tab[id].fail_count = 0;
        }

        /* Persist the version to player.txt once per (re)connect. */
        if (!e.saved) {
            char ver[24];
            if (e.has_plus)
                std::snprintf(ver, sizeof ver, "%u.%u.%u.%u.%u",
                              e.maj, e.min, e.patch, e.build, e.proto);
            else
                std::snprintf(ver, sizeof ver, "vanilla");
            { std::lock_guard<std::mutex> lk(g_mtx); g_tab[id].saved = true; }
#if BF_HAVE_SPECTATOR
            bf_patch::setPlusVersion(hash, name, ip, ver);
            ::gprintf("[plus] player %d (%s): saved version %s to player.txt\n",
                      id, name, ver);
#else
            (void)ip; (void)hash;   /* no player.txt on this platform yet */
#endif
        }

        /* client_kick: kicked as soon as the player exists, with the rule's
         * message as the kick reason. */
        if (e.kicked) continue;
        {
            char msg[256];
            if (kick_match(e, msg, sizeof msg) >= 0) {
                if (kick_with_reason(id, msg)) {
                    { std::lock_guard<std::mutex> lk(g_mtx); g_tab[id].kicked = true; }
                    ::gprintf("[plus] player %d (%s): kicked (client_kick): %s\n", id, name, msg);
                }
                continue;                                // no Plus warnings for them
            }
        }

        const bool vanilla  = !e.has_plus;
        const bool outdated = vanilla || older_than_min(e);
        if (!outdated) continue;
        const int interval = vanilla ? interval_vanilla : interval_old;
        if (interval <= 0) continue;                 // warnings off for this group

        /* Throttle: first warning fires immediately (last_warn_ms == 0). */
        if (e.last_warn_ms &&
            now - e.last_warn_ms < (uint32_t)interval * 1000u)
            continue;

        /* Two chat lines. Vanilla players get a feature/fix install nudge;
         * players on a version older than the configured newest get a security
         * update warning. The broadcast path caps the visible line at ~63
         * chars; oversize buffers just avoid truncation mid-format. */
        char l1[96], l2[96];
        if (vanilla)
            std::snprintf(l1, sizeof l1,
                          "%.16s: install BF42 Plus - bug fixes & new features!",
                          name);
        else
            std::snprintf(l1, sizeof l1,
                          "%.16s: Plus v%u.%u.%u b%u OUTDATED - security update!",
                          name, e.maj, e.min, e.patch, e.build);
        std::snprintf(l2, sizeof l2,
                      "Get it: google -> modb bf42 plus");

        ::chat::send_to_player(id, l1);
        ::chat::send_to_player(id, l2);

        { std::lock_guard<std::mutex> lk(g_mtx); g_tab[id].last_warn_ms = now; }
        ::gprintf("[plus] player %d (%s): %s\n", id, name,
                  vanilla ? "advised to install BF42 Plus (features/fixes)"
                          : "warned: outdated Plus (security update)");
    }
}

} // namespace plusver
