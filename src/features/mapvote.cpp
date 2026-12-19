/*
 * bf42patch — CUSTOM MAP-VOTE ENTRIES   (definitions)
 * See mapvote.h for what and why.
 */

#include "mapvote.h"
#include "addresses.h"
#include "config.h"       // g_conf_path_shared, gprintf, gfprintf
#include "chat.h"         // chat::broadcast_server (grey chat lines)
#include "engine.h"       // BF_THISCALL
#include "hook.h"         // hook::install
#include "util.h"         // set_prot, env_set, env_unset
#ifdef _WIN32
#include "engine_string.h" // EngineString: a game std::string on the stack
#endif

#include <cctype>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdarg>
#include <ctime>
#include <mutex>

/* Symbols the asm thunks use. On Windows (PE) there is no symbol visibility. */
#ifdef _WIN32
#  define MV_EXTERN extern "C"
#else
#  define MV_EXTERN extern "C" __attribute__((visibility("hidden")))
#endif

namespace mapvote {

namespace A = bfaddr::mapvote;

static int ci_cmp(const char *a, const char *b)
{
    for (;; ++a, ++b) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y || !x) return x - y;
    }
}

static const char *ci_str(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; ++hay) {
        size_t i = 0;
        while (i < n && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) ++i;
        if (i == n) return hay;
    }
    return n ? nullptr : hay;
}

/* seconds on a monotonic clock */
static double mono_s()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
static constexpr int kMaxItems = 16;
struct Item { char label[64]; char action[192]; };

static std::mutex g_mu;                 // config watcher thread vs main thread
static bool g_enabled = true;
static Item g_items[kMaxItems];
static int  g_nitems = 0;
static bool g_bots_on = true;           // bots state, read from the state file at start
static bool g_nextmap = false;          // mapvote_nextmap: a won map vote only sets the next map
static bool g_balance_humans = true;    // teambalance_humans_only: autobalance counts humans, not bots
static bool g_draining = false;         // soft bots-off running: each bot leaves when it dies
static int  g_time_bots_off = 0;        // mapvote_bots_off_time: vote length (s) for @bots_off / @bots_soft_off, 0 = stock
static int  g_time_bots_on  = 0;        // mapvote_bots_on_time:  vote length (s) for @bots_on, 0 = stock
static int  g_soft_timeout = 120;       // bots_soft_off_timeout: soft off removes the rest after this many s, 0 = never
static double g_drain_start = 0;        // when the running soft off began (CLOCK_MONOTONIC s)
static int  g_wait_bots_off = 180;      // mapvote_bots_off_wait: min s between a player's bots-off votes (stock 180)
static int  g_wait_bots_on  = 180;      // mapvote_bots_on_wait:  min s between a player's bots-on votes
static void *g_gs = nullptr;            // GameServer*, captured from the hooked functions
static bool g_chat_enabled = true;      // mapvote_chat_enabled: !mapvote <nr|name> in chat + the dummy menu entry
static bool g_show_starter = false;     // mapvote_show_starter: name who started a chat vote in the messages
static bool g_menu_all = true;          // mapvote_menu_all_maps: list the maps past the 256 entries too (chat vote only)
static char g_chat_label[64] = "Chat map vote (!showmv)";   // mapvote_chat_label: the dummy entry's text
static int  g_chat_map = -1;            // real map index a running chat vote is for (-1 none)
static char g_chat_by[32] = "";         // who started it
static double g_chat_t = 0;             // when it was started (CLOCK_MONOTONIC s)
static bool g_chat_issuing = false;     // set while chat_mapvote calls castVote for the dummy entry
static bool g_hooks_ok = false;         // init() installed the vote hooks
static bool g_bots_coop_only = true;    // mapvote_bots_coop_only: bot votes only on co-op maps
static bool g_wait_hook_ok = false;     // the castVote wait-check hook is in: our menu refusals work

/* A value set with a console command (admin.mapVoteNextMap, admin.botsSoftOffTimeout).
 * bf42patch.conf is never written: it holds the defaults. The console value is
 * kept in an environment variable, because the Linux server re-execs itself
 * (execl, same environment) on every map change; a real server start has a fresh
 * environment and uses the conf again. If the conf line itself is changed later,
 * the conf wins and the console value is dropped. */
struct ConsoleOverride {
    const char *env;   // environment variable that carries it across the re-exec
    bool set;
    int  value;        // the console value
    int  conf_at_set;  // the conf value when it was set
};
static ConsoleOverride g_ovr_nextmap = { "BF42PATCH_CONSOLE_MAPVOTE_NEXTMAP", false, 0, 0 };
static ConsoleOverride g_ovr_soft    = { "BF42PATCH_CONSOLE_BOTS_SOFT_OFF_TIMEOUT", false, 0, 0 };
static int g_conf_nextmap = 0;          // last values read from bf42patch.conf
static int g_conf_soft = 120;

} // namespace mapvote

// read by the castVote bound-check thunk (custom entries allowed past the real list)
MV_EXTERN int mapvote_extra;
int mapvote_extra = 0;
// set while bots were switched back on live: the refill thunk counts ACTIVE bots
MV_EXTERN int mapvote_refill;

namespace mapvote {

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    char *e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r' || e[-1] == '\n')) *--e = 0;
    return s;
}

/* caller holds g_mu */
static void ovr_load_env(ConsoleOverride &o)
{
    const char *e = getenv(o.env);
    int v, c;
    if (e && sscanf(e, "%d,%d", &v, &c) == 2) { o.set = true; o.value = v; o.conf_at_set = c; }
}

/* caller holds g_mu */
static void ovr_store(ConsoleOverride &o, int value, int conf_now)
{
    if (value == conf_now) {
        o.set = false;
        env_unset(o.env);
        return;
    }
    o.set = true; o.value = value; o.conf_at_set = conf_now;
    char buf[48];
    snprintf(buf, sizeof buf, "%d,%d", value, conf_now);
    env_set(o.env, buf);
}

/* caller holds g_mu; returns the value to use */
static int ovr_apply(ConsoleOverride &o, int conf_value, const char *key)
{
    if (!o.set) return conf_value;
    if (conf_value != o.conf_at_set) {
        o.set = false;
        env_unset(o.env);
        gprintf("[mapvote] %s changed in bf42patch.conf: the console value is dropped\n", key);
        return conf_value;
    }
    return o.value;
}

void reload()
{
    FILE *f = fopen(g_conf_path_shared, "r");
    if (!f) return;
    bool en = true, nextmap = false, humans = true, chat = true, menu_all = true, starter = false, coop_only = true;
    char chat_label[64] = "Chat map vote (!showmv)";
    int t_off = 0, t_on = 0, w_off = 180, w_on = 180, soft_to = 120;
    Item items[kMaxItems];
    int n = 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = trim(line);
        if (*p == '#' || *p == ';' || !*p) continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = trim(p), *val = trim(eq + 1);
        if (strcmp(key, "mapvote_custom_enabled") == 0) {
            en = (strncmp(val, "true", 4) == 0 || *val == '1');
        } else if (strcmp(key, "mapvote_nextmap") == 0) {
            nextmap = (strncmp(val, "true", 4) == 0 || *val == '1');
        } else if (strcmp(key, "teambalance_humans_only") == 0) {
            humans = (strncmp(val, "true", 4) == 0 || *val == '1');
        } else if (strcmp(key, "mapvote_chat_enabled") == 0) {
            chat = (strncmp(val, "true", 4) == 0 || *val == '1');
        } else if (strcmp(key, "mapvote_show_starter") == 0) {
            starter = (strncmp(val, "true", 4) == 0 || *val == '1');
        } else if (strcmp(key, "mapvote_menu_all_maps") == 0) {
            menu_all = (strncmp(val, "true", 4) == 0 || *val == '1');
        } else if (strcmp(key, "mapvote_chat_label") == 0) {
            if (*val) snprintf(chat_label, sizeof chat_label, "%.40s", val);
        } else if (strcmp(key, "mapvote_bots_coop_only") == 0) {
            coop_only = (strncmp(val, "true", 4) == 0 || *val == '1');
        } else if (strcmp(key, "mapvote_bots_off_time") == 0) {
            t_off = atoi(val);
        } else if (strcmp(key, "mapvote_bots_on_time") == 0) {
            t_on = atoi(val);
        } else if (strcmp(key, "bots_soft_off_timeout") == 0) {
            soft_to = atoi(val);
        } else if (strcmp(key, "mapvote_bots_off_wait") == 0) {
            w_off = atoi(val);
        } else if (strcmp(key, "mapvote_bots_on_wait") == 0) {
            w_on = atoi(val);
        } else if (strcmp(key, "mapvote_item") == 0 && n < kMaxItems) {
            char *bar = strchr(val, '|');
            if (!bar) { gfprintf(stderr, "[mapvote] mapvote_item without '|': %s\n", val); continue; }
            *bar = 0;
            const char *label = trim(val), *action = trim(bar + 1);
            if (!*label || !*action) continue;
            snprintf(items[n].label, sizeof items[n].label, "%s", label);
            snprintf(items[n].action, sizeof items[n].action, "%s", action);
            ++n;
        }
    }
    fclose(f);

    std::lock_guard<std::mutex> lk(g_mu);
    bool changed = (en != g_enabled) || (n != g_nitems) || memcmp(items, g_items, sizeof(Item) * n) != 0;
    static bool s_first = true;
    if (soft_to < 0) soft_to = 0;
    if (s_first) {
        ovr_load_env(g_ovr_nextmap);
        ovr_load_env(g_ovr_soft);
    }
    g_conf_nextmap = nextmap ? 1 : 0;
    g_conf_soft = soft_to;
    nextmap = ovr_apply(g_ovr_nextmap, g_conf_nextmap, "mapvote_nextmap") != 0;
    soft_to = ovr_apply(g_ovr_soft, soft_to, "bots_soft_off_timeout");
    if (nextmap != g_nextmap || s_first)
        gprintf("[mapvote] won map vote: %s%s\n", nextmap ? "sets the NEXT map (round continues)" : "changes the map now",
                g_ovr_nextmap.set ? " (console value, the conf says otherwise)" : "");
    g_nextmap = nextmap;
    if (humans != g_balance_humans || s_first)
        gprintf("[teambalance] autobalance counts %s\n", humans ? "HUMANS only (bots are balanced apart)" : "humans + bots (stock)");
    g_balance_humans = humans;
    if (t_off < 0) t_off = 0;
    if (t_on < 0) t_on = 0;
    if (w_off < 0) w_off = 0;
    if (w_on < 0) w_on = 0;
    if (soft_to != g_soft_timeout || s_first) {
        const char *src = g_ovr_soft.set ? " (console value, the conf says otherwise)" : "";
        if (soft_to) gprintf("[mapvote] soft bots off: the bots still playing are removed after %d s%s\n", soft_to, src);
        else         gprintf("[mapvote] soft bots off: no time limit, bots only leave when they die%s\n", src);
    }
    g_soft_timeout = soft_to;
    if (t_off != g_time_bots_off || t_on != g_time_bots_on || w_off != g_wait_bots_off || w_on != g_wait_bots_on || s_first) {
        char a[32] = "admin.votingTime", b[32] = "admin.votingTime";
        if (t_off) snprintf(a, sizeof a, "%d s", t_off);
        if (t_on)  snprintf(b, sizeof b, "%d s", t_on);
        gprintf("[mapvote] bot votes: off runs %s, wait %d s; on runs %s, wait %d s\n", a, w_off, b, w_on);
    }
    g_time_bots_off = t_off;
    g_time_bots_on  = t_on;
    g_wait_bots_off = w_off;
    g_wait_bots_on  = w_on;
    g_enabled = en;
    memcpy(g_items, items, sizeof(Item) * n);
    g_nitems = n;
    if (chat != g_chat_enabled || strcmp(chat_label, g_chat_label) != 0 || s_first)
        gprintf("[mapvote] chat map vote (!mapvote <nr|name>, !showmv): %s, menu entry \"%s\"\n", chat ? "on" : "off", chat_label);
    g_chat_enabled = chat;
    if (menu_all != g_menu_all || s_first)
        gprintf("[mapvote] maps past the 256 menu entries: %s\n",
                menu_all ? "listed too (vote them with !mapvote)" : "not listed (!mapvote only)");
    g_menu_all = menu_all;
    if (starter != g_show_starter || s_first)
        gprintf("[mapvote] chat vote messages %s who started the vote\n", starter ? "name" : "do not name");
    g_show_starter = starter;
    if (coop_only != g_bots_coop_only || s_first)
        gprintf("[mapvote] bot votes: %s\n", coop_only ? "co-op maps only" : "all game modes");
    g_bots_coop_only = coop_only;
    snprintf(g_chat_label, sizeof g_chat_label, "%s", chat_label);
    /* entries after the real maps: the custom items, then the chat-vote entry */
    __atomic_store_n(&mapvote_extra, (en ? n : 0) + (chat ? 1 : 0), __ATOMIC_RELAXED);
    if (changed || s_first) {
        gprintf("[mapvote] custom entries %s, %d item(s)\n", en ? "on" : "off", n);
        for (int i = 0; i < n; ++i)
            gprintf("[mapvote]   +%d \"%s\" -> %s\n", i, items[i].label, items[i].action);
    }
    s_first = false;
}

// ---------------------------------------------------------------------------
// Bots on/off state (survives the re-exec the Linux server does on map change)
// ---------------------------------------------------------------------------
static void state_path(char *out, size_t n)
{
    snprintf(out, n, "%s", g_conf_path_shared);
    char *slash = strrchr(out, '/');
    char *bslash = strrchr(out, '\\');
    if (bslash && (!slash || bslash > slash)) slash = bslash;
    if (slash) snprintf(slash + 1, n - (size_t)(slash + 1 - out), "bf42patch_bots.state");
    else       snprintf(out, n, "bf42patch_bots.state");
}

static bool bots_enabled()
{
    char path[4200];
    state_path(path, sizeof path);
    FILE *f = fopen(path, "r");
    if (!f) return true;
    char line[128];
    bool on = true;
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        if (strncmp(line, "bots_enabled", 12) == 0 && eq) on = (atoi(eq + 1) != 0);
    }
    fclose(f);
    return on;
}

static void set_bots_enabled(bool on)
{
    char path[4200];
    state_path(path, sizeof path);
    FILE *f = fopen(path, "w");
    if (!f) { gfprintf(stderr, "[mapvote] cannot write %s\n", path); return; }
    fprintf(f, "# written by bf42patch (map vote). 0 = no bots are loaded on map start.\nbots_enabled = %d\n", on ? 1 : 0);
    fclose(f);
    g_bots_on = on;
    gprintf("[mapvote] bots %s (saved in %s)\n", on ? "ON" : "OFF", path);
}

// ---------------------------------------------------------------------------
// Game helpers
// ---------------------------------------------------------------------------
#ifdef _WIN32
/* A game std::string the game only reads (Microsoft layout, made by the
 * game's own constructor). Pass ref() where the game wants `std::string const&`. */
class GStr {
public:
    explicit GStr(const char *s) : s_(s, 255) {}
    void *ref() { return s_.ref(); }
private:
    EngineString s_;
};

/* The text of a game std::string (Microsoft: +0x14 size, +0x18 capacity;
 * the text is at +4, inline while the capacity is below 16). */
static inline const char *str_of(const void *field)
{
    const uint8_t *f = (const uint8_t *)field;
    uint32_t cap = *(const uint32_t *)(f + 0x18);
    return cap < 16 ? (const char *)(f + 4) : *(const char * const *)(f + 4);
}
#else
/* Stack old-ABI (COW) std::string the game only reads. refcount is huge so the
 * game never frees it. Pass ref() where the game wants `std::string const&`. */
struct GStr {
    uint32_t len, cap; int32_t ref_;
    char data[256];
    char *ptr;
    explicit GStr(const char *s) {
        size_t n = strnlen(s, sizeof data - 1);
        len = (uint32_t)n; cap = sizeof data - 1; ref_ = 0x3fffffff;
        memcpy(data, s, n); data[n] = 0;
        ptr = data;
    }
    void *ref() { return &ptr; }
};

static inline const char *str_of(const void *field) { return *(const char * const *)field; }
#endif

struct Entry { const char *name; int gpm; const char *mod; };   // view of a CampaignEntry

static Entry entry_at(const uint8_t *ce) { return { str_of(ce), *(const int *)(ce + A::ceGpmOff), str_of(ce + A::ceModOff) }; }

static uint8_t *setup() { return *(uint8_t **)A::setupPtr; }

/* Head (sentinel) node of Setup's map list, or null. Node: next, prev, entry at +8. */
static uint8_t *maplist_head()
{
    uint8_t *s = setup();
    return s ? *(uint8_t **)(s + A::setupMapListHead) : nullptr;
}

/* First node of the map list (== head when empty), null without a list. */
static uint8_t *maplist_first(uint8_t *head) { return head ? *(uint8_t **)head : nullptr; }

static int real_map_count()
{
    uint8_t *head = maplist_head();
    if (!head) return 0;
    int n = 0;
    for (uint8_t *node = maplist_first(head); node && node != head && n < 4096; node = *(uint8_t **)node) ++n;
    return n;
}

/* The vote menu. A vote carries the map index in ONE byte (VoteEvent +0x0c,
 * handleGameEventManagerEvent: movb 0xc(%esi),%al -> castVote), so the client
 * can only vote for index 0..255: with a long map list the entries after 255
 * wrap onto real maps (a "bots off" vote changed the map). The menu therefore
 * lists at most 256 - items - chat entry real maps; the custom items and the
 * chat-vote entry follow them, all below 256. The rest of the map list is
 * still played in the rotation and can be voted with !mapvote <nr|name>.
 * Map changes by name (admin.changeMap, bfsmd) do not go through this. */
/* Optionally (mapvote_menu_all_maps, needs the chat vote) the maps past the
 * 256 entries are listed too, after the chat entry. A menu click on one of
 * them arrives as (index & 255) = an entry of the first block, so for each
 * such pair the server cannot tell which map was meant: both are labelled
 * "(!mapvote nr)" and a menu vote on that index is refused; !mapvote works.
 * extra <= shown, so a wrapped index never reaches the items or the chat entry. */
struct Menu {
    int real;    // maps in the map list
    int shown;   // maps 0..shown-1 at their own index
    int n;       // custom items, at shown..shown+n-1
    int dummy;   // chat entry index, -1 = none
    int extra;   // maps shown..shown+extra-1 listed at 256.. (menu index i&255 = i-256): 0..extra-1 ambiguous
};

static Menu menu()
{
    Menu m;
    m.real = real_map_count();
    int d;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        m.n = g_enabled ? g_nitems : 0;
        /* the chat entry and the shared lines need the refusal in the wait-check
         * hook; without it a menu click on them would start a wrong vote */
        d = (g_chat_enabled && g_wait_hook_ok) ? 1 : 0;
    }
    /* All maps and items fit in the 256 entries: every chat vote is a normal map vote,
     * so no "Chat map vote" entry (and no "(!mapvote nr)" labels, extra stays 0). */
    if (m.real + m.n <= 256) d = 0;
    int cap = 256 - m.n - d;
    m.shown = m.real < cap ? m.real : cap;
    m.dummy = d ? m.shown + m.n : -1;
    bool all;
    { std::lock_guard<std::mutex> lk(g_mu); all = g_menu_all; }
    m.extra = 0;
    if (all && d && m.real > m.shown && m.shown + m.n + d == 256) {
        m.extra = m.real - m.shown;
        if (m.extra > m.shown) m.extra = m.shown;
    }
    return m;
}

static bool real_map(int idx, Entry *out)
{
    uint8_t *s = setup();
    if (!s) return false;
    uint8_t *head = maplist_head();
    int i = 0;
    for (uint8_t *node = maplist_first(head); node && node != head && i < 4096; node = *(uint8_t **)node, ++i)
        if (i == idx) { *out = entry_at(node + 8); return true; }
    return false;
}

/* index of the running map in the map list (-1 if not found) */
static int current_map_index()
{
    uint8_t *s = setup();
    if (!s) return -1;
    Entry cur = entry_at(s + A::setupCurLevel);
    int n = real_map_count();
    for (int i = 0; i < n; ++i) {
        Entry e;
        if (real_map(i, &e) && e.gpm == cur.gpm && ci_cmp(e.name, cur.name) == 0 && ci_cmp(e.mod, cur.mod) == 0)
            return i;
    }
    return -1;
}

/* GamePlayMode of the running map (4 = co-op), 0 if unknown */
static int current_gpm()
{
    uint8_t *s = setup();
    return s ? entry_at(s + A::setupCurLevel).gpm : 0;
}

/* mapvote_bots_coop_only: a bot vote on a map that is not co-op is refused.
 * Unknown mode (0): allowed. */
static bool bot_vote_blocked()
{
    bool only;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        only = g_bots_coop_only;
    }
    int gpm = current_gpm();
    return only && gpm != 0 && gpm != 4;
}

typedef int   (BF_THISCALL *fn_sendmaplist_t)(void *gs, int id);
typedef void  (BF_THISCALL *fn_changemap_t)(void *gs, int idx);
typedef void  (BF_THISCALL *fn_pregame_t)(void *gs, float dt);
typedef uint8_t *(BF_THISCALL *fn_getclient_t)(void *gs, int id);
typedef void  (BF_THISCALL *fn_mapevent_t)(void *ev, int add, void *name, int gpm, void *mod);
typedef void  (BF_THISCALL *fn_addevent_t)(void *gem, void *ev);

static inline void **vtbl(void *o) { return *(void ***)o; }


#ifdef _WIN32
/* OldConsole::executeLine(line, out, 1, 1, 1, 0, access): what the server window
 * does for a typed line, but with access 1, so the line runs like a .con line
 * (the action comes from bf42patch.conf). */
typedef void (BF_THISCALL *fn_execline_t)(void *con, void *line, void *out, int, int, int, int, int);

static void console_exec(const char *line)
{
    void *con = *(void **)A::mainConsole;
    if (!con || vtbl(con)[A::consoleExecSlot / 4] != (void *)A::executeLine) {
        gfprintf(stderr, "[mapvote] no console for: %s\n", line);
        return;
    }
    auto fn = (fn_execline_t)vtbl(con)[A::consoleExecSlot / 4];
    char buf[240];
    snprintf(buf, sizeof buf, "%s\n", line);   /* read with getline, as on Linux */
    GStr s(buf);
    gprintf("[mapvote] console: %s\n", line);
    /* reply string: a real (empty) game std::string, released with the game's destructor */
    alignas(8) uint8_t out[32];
    using ctor_fn = void (BF_THISCALL *)(void *self);
    (*(ctor_fn *)A::strDefaultCtorImport)(out);
    fn(con, s.ref(), out, 1, 1, 1, 0, 1);
    const char *reply = str_of(out);
    if (reply && *reply) gprintf("[mapvote] console reply: %s\n", reply);
    (*(ctor_fn *)A::strDtorImport)(out);
}
#else
typedef void  (*fn_execline_t)(void *con, void *line, void *out, int, int, int, int, int);

static void console_exec(const char *line)
{
    void *con = *(void **)A::mainConsole;
    if (!con) { gfprintf(stderr, "[mapvote] no console for: %s\n", line); return; }
    auto fn = (fn_execline_t)(*(void ***)con)[2];      // OldConsole::executeLine
    /* executeLine reads the text with getline and stops when the stream hits
     * EOF, so a line without a trailing '\n' is silently dropped. */
    char buf[240];
    snprintf(buf, sizeof buf, "%s\n", line);
    GStr s(buf);
    gprintf("[mapvote] console: %s\n", line);
    /* reply string: a real (empty) game std::string, so the console can assign
     * to it; logged, then released with the game's destructor */
    char *out = nullptr;
    ((void (*)(void *))A::strDefaultCtor)(&out);
    fn(con, s.ref(), &out, 0, 0, 0, 0, 0);
    if (out && *out) gprintf("[mapvote] console reply: %s\n", out);
    ((void (*)(void *))A::strDtor)(&out);
}
#endif

// ---------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------
/* Hook a function entry; `code` = its first bytes (checked). *orig = trampoline. */
template <std::size_t N>
static bool install_hook(uintptr_t target, const unsigned char (&code)[N], void *detour, void **orig, const char *name)
{
    if (!hook::install(target, detour, code, N, orig)) {
        gfprintf(stderr, "[mapvote] %s @ 0x%08" PRIxPTR ": unexpected prologue, NOT hooked\n", name, target);
        return false;
    }
    return true;
}

typedef bool (BF_THISCALL *fn_setnextlevel_t)(void *setup, const void *campaignEntry);

typedef void (BF_THISCALL *fn_destroyplayer_t)(void *gs, void *player);
static fn_destroyplayer_t g_orig_destroy;
static fn_changemap_t    g_orig_change;
static fn_pregame_t      g_orig_pregame;
static fn_pregame_t      g_orig_playing;     // gameStatusPlaying(float), same signature

/* One MapEvent to a client. The stock Linux MapEvent ctor never stores its bool,
 * so the "add to the vote list" byte keeps whatever was in the buffer: stock
 * sendMapList sends leftover stack bytes there, and the client only lists an
 * entry when that byte is non-zero. We set it explicitly (Windows stores it
 * itself; setting it again does no harm). */
static void send_map_event(void *gem, const char *name, int gpm, const char *mod)
{
    alignas(16) uint8_t ev[0x200];
    memset(ev, 0, sizeof ev);
    GStr sname(name), smod(mod);
    ((fn_mapevent_t)A::mapEventCtor)(ev, 1, sname.ref(), gpm, smod.ref());
    ev[A::mapEventAddOff] = 1;
    ((fn_addevent_t)A::gemAddEvent)(gem, ev);
}

/* A: replaces sendMapList — the real maps (flag always set), then one entry
 * per custom item. Same return value as stock (1). */
static int BF_THISCALL detour_sendmaplist(void *gs, int id)
{
    g_gs = gs;
    uint8_t *cc = ((fn_getclient_t)A::getClient)(gs, id);
    uint8_t *s = setup();
    void *gem = cc ? *(void **)(cc + 0x20) : nullptr;
    if (!gem || !s) return 1;

    Menu m = menu();
    {
        uint8_t *head = maplist_head();
        int i = 0;
        for (uint8_t *node = maplist_first(head); node && node != head && i < m.shown; node = *(uint8_t **)node, ++i) {
            Entry e = entry_at(node + 8);
            if (i < m.extra) {
                char lbl[96];
                snprintf(lbl, sizeof lbl, "%.40s (!mapvote %d)", e.name, i + 1);
                send_map_event(gem, lbl, e.gpm, e.mod);
            } else {
                send_map_event(gem, e.name, e.gpm, e.mod);
            }
        }
    }

    Item items[kMaxItems];
    int n;
    char chat_label[64];
    {
        std::lock_guard<std::mutex> lk(g_mu);
        n = g_enabled ? g_nitems : 0;
        if (n > m.n) n = m.n;
        memcpy(items, g_items, sizeof(Item) * n);
        snprintf(chat_label, sizeof chat_label, "%s", g_chat_label);
    }
    Entry ref;
    if (!real_map(0, &ref)) ref = entry_at(s + A::setupCurLevel);   // gamemode/mod shown for the custom entries
    for (int i = 0; i < n; ++i) send_map_event(gem, items[i].label, ref.gpm, ref.mod);
    if (m.dummy >= 0) send_map_event(gem, chat_label, ref.gpm, ref.mod);
    for (int i = 0; i < m.extra; ++i) {                 // past 255: listed, voted with !mapvote
        Entry e;
        if (!real_map(m.shown + i, &e)) break;
        char lbl[96];
        snprintf(lbl, sizeof lbl, "%.40s (!mapvote %d)", e.name, m.shown + i + 1);
        send_map_event(gem, lbl, e.gpm, e.mod);
    }
    if (m.extra)
        gprintf("[mapvote] map list to player %d: %d map(s) + %d custom + chat entry + %d map(s) past 255; menu votes on #1-#%d and #%d-#%d refused (!mapvote)\n",
                id, m.shown, n, m.extra, m.extra, m.shown + 1, m.shown + m.extra);
    else if (m.shown < m.real)
        gprintf("[mapvote] map list to player %d: %d of %d map(s) (a vote index is 1 byte), + %d custom entr%s%s; the other maps: !mapvote\n",
                id, m.shown, m.real, n, n == 1 ? "y" : "ies", m.dummy >= 0 ? " + chat vote entry" : "");
    else
        gprintf("[mapvote] map list to player %d: %d map(s) + %d custom entr%s%s\n", id, m.real, n, n == 1 ? "y" : "ies",
                m.dummy >= 0 ? " + chat vote entry" : "");
    return 1;
}

/* Message to every player as a grey chat line (the yellow serverMessage
 * flashes by too fast on high-fps clients). A chat line holds 63 characters,
 * so a longer text is split at spaces. Falls back to serverMessage only when
 * the chat path is not ready yet. */
static void broadcast(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void broadcast(const char *fmt, ...)
{
    char buf[200];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    if (!chat::can_broadcast()) {
        if (!g_gs || !A::serverMessage) return;
        GStr s(buf);
        ((void (BF_THISCALL *)(void *, void *))A::serverMessage)(g_gs, s.ref());
        return;
    }
    const char *p = buf;
    while (*p) {
        size_t len = strlen(p);
        size_t cut = len;
        if (len > 63) {
            cut = 63;
            while (cut > 20 && p[cut] != ' ') --cut;   // last space that fits
            if (p[cut] != ' ') cut = 63;              // one long word: hard cut
        }
        char line[64];
        memcpy(line, p, cut);
        line[cut] = 0;
        chat::broadcast_server(line);
        chat::log_server_broadcast(line);
        p += cut;
        while (*p == ' ') ++p;
    }
}

// ---------------------------------------------------------------------------
// Bots on/off without a map reload
// ---------------------------------------------------------------------------
struct GList { GList *next, *prev; void *value; };      // std::list node (same order in both libraries)

static int  player_id(void *p)    { return ((int (BF_THISCALL *)(void *))vtbl(p)[A::plGetIdSlot / 4])(p); }
static bool player_is_ai(void *p) { return ((bool (BF_THISCALL *)(void *))vtbl(p)[A::plIsAISlot / 4])(p); }
static bool player_alive(void *p) { return *((uint8_t *)p + A::plAliveOff) != 0; }

/* Head node of the game's player list (PlayerManager::getPlayers), or null. */
static GList *players_head()
{
    void *pm = *(void **)A::playerManager;
    if (!pm) return nullptr;
#ifdef _WIN32
    auto get = (uint8_t *(BF_THISCALL *)(void *))vtbl(pm)[A::pmGetPlayersSlot / 4];
    uint8_t *list = get(pm);
    return list ? *(GList **)(list + 4) : nullptr;
#else
    return *(GList **)((uint8_t *)pm + 0x0c);
#endif
}

/* Head node of the destroy queue: GameServer std::list<BFPlayer*> (Linux: a
 * pointer to the head node; Windows: the list object, head at +4). */
static GList *remove_queue(void *gs)
{
#ifdef _WIN32
    return *(GList **)((uint8_t *)gs + A::removeQueueOff + 4);
#else
    return *(GList **)((uint8_t *)gs + A::removeQueueOff);
#endif
}

static bool queued(GList *head, void *p)
{
    for (GList *n = head->next; n && n != head; n = n->next) if (n->value == p) return true;
    return false;
}

/* What the game does itself for a bot that dies while the server is over
 * capacity (GameServer::killPlayer): stop its AI, then queue the player;
 * GameServer::update destroys queued players once they are dead. */
static void deactivate_and_queue(void *gs, void *p)
{
    GList *head = remove_queue(gs);
    if (!head || queued(head, p)) return;
    void *ai = *(void **)A::aiMain;
    if (ai) ((int (BF_THISCALL *)(void *, int))vtbl(ai)[A::aiDeactivateSlot / 4])(ai, player_id(p));
#ifdef _WIN32
    /* the game's own std::list<BFPlayer*>::push_back (allocates, counts the size) */
    ((void (BF_THISCALL *)(void *, void *const *))A::listPushBack)((uint8_t *)gs + A::removeQueueOff, &p);
#else
    GList *n = (GList *)((void *(*)(unsigned))A::gameAlloc)(sizeof(GList));
    if (!n) return;
    n->value = p;
    n->next = head; n->prev = head->prev;                // push_back
    head->prev->next = n; head->prev = n;
#endif
}

/* Remove every bot now. Living bots are killed first (normal death), so the
 * game's update loop destroys them right after; dead ones go straight in. */
static int remove_all_bots(void *gs)
{
    GList *head = players_head();                        // PlayerManager::getPlayers()
    if (!gs) return 0;
    void *bots[256];
    int n = 0;
    for (GList *it = head ? head->next : nullptr; it && it != head && n < 256; it = it->next)
        if (it->value && player_is_ai(it->value)) bots[n++] = it->value;
    for (int i = 0; i < n; ++i) {
        void *p = bots[i];
        if (player_alive(p)) ((void (BF_THISCALL *)(void *, void *, bool))A::killPlayerFn)(gs, p, false);
        deactivate_and_queue(gs, p);
    }
    return n;
}

/* Soft off, one pass: every bot that is dead or not spawned leaves now; living
 * bots stay until they die (next pass). Runs every frame while g_draining.
 * Returns the number removed; *left = living bots still in the game. */
static int drain_pass(void *gs, int *left)
{
    *left = 0;
    if (!gs) return 0;
    GList *head = players_head();
    GList *rq = remove_queue(gs);
    if (!head || !rq) return 0;
    void *gone[256];
    int n = 0;
    for (GList *it = head->next; it && it != head && n < 256; it = it->next) {
        void *p = it->value;
        if (!p || !player_is_ai(p) || queued(rq, p)) continue;
        if (player_alive(p)) ++*left;
        else gone[n++] = p;
    }
    for (int i = 0; i < n; ++i) deactivate_and_queue(gs, gone[i]);
    return n;
}

static void drain_tick(void *gs)
{
    if (!g_draining) return;
    int left;
    int removed = drain_pass(gs, &left);
    if (removed) gprintf("[mapvote] soft bots off: %d bot(s) left the game, %d still playing\n", removed, left);
    int limit;
    { std::lock_guard<std::mutex> lk(g_mu); limit = g_soft_timeout; }
    if (left > 0 && limit > 0 && mono_s() - g_drain_start >= limit) {
        int n = remove_all_bots(gs);
        g_draining = false;
        gprintf("[mapvote] soft bots off: %d s are over, the last %d bot(s) removed now\n", limit, n);
        broadcast("Bots are OFF");
        return;
    }
    if (left == 0) {
        g_draining = false;
        gprintf("[mapvote] soft bots off: done, no bots left\n");
        broadcast("Bots are OFF");
    }
}

/* Soft off: no new bots, no respawns; each bot leaves when it dies. */
static void set_bots_soft_off()
{
    set_bots_enabled(false);
    if (!g_gs) { gprintf("[mapvote] no GameServer yet - bots off from the next map\n"); return; }
    *((uint8_t *)g_gs + A::autoSpawnBotsOff) = 0;
    __atomic_store_n(&mapvote_refill, 0, __ATOMIC_RELAXED);
    int left;
    int removed = drain_pass(g_gs, &left);
    gprintf("[mapvote] soft bots off: %d inactive bot(s) removed now, %d leave when they die\n", removed, left);
    g_draining = left > 0;
    g_drain_start = mono_s();
    int limit;
    { std::lock_guard<std::mutex> lk(g_mu); limit = g_soft_timeout; }
    if (left > 0 && limit > 0) {
        gprintf("[mapvote] soft bots off: the bots still playing are removed in %d s\n", limit);
        broadcast("Bots leave when they die; the rest is removed in %d s", limit);
    } else {
        broadcast(left > 0 ? "Bots leave the game when they die" : "Bots are OFF");
    }
}

/* Switch bots on/off right now, and remember it for the next maps.
 * Main thread only (map vote or server console). */
static void set_bots_live(bool on)
{
    set_bots_enabled(on);
    g_draining = false;
    if (!g_gs) { gprintf("[mapvote] no GameServer yet - bots %s from the next map\n", on ? "on" : "off"); return; }
    *((uint8_t *)g_gs + A::autoSpawnBotsOff) = on ? 1 : 0;
    __atomic_store_n(&mapvote_refill, on ? 1 : 0, __ATOMIC_RELAXED);   // F: refill removed bots
    if (on) {
        gprintf("[mapvote] bots ON: the server fills up with bots again\n");
        broadcast("Bots are ON");
    } else {
        int n = remove_all_bots(g_gs);
        gprintf("[mapvote] bots OFF: %d bot(s) removed\n", n);
        broadcast("Bots are OFF");
    }
}

/* C: a won vote. Custom index -> its action. Real map -> stock change, or in
 * nextmap mode only remember it for the round end. */
/* CampaignEntry of maplist index idx (Setup+0x180 list node + 8), or null. */
static void *maplist_node_entry(int idx)
{
    uint8_t *s = setup();
    if (!s) return nullptr;
    uint8_t *head = maplist_head();
    int i = 0;
    for (uint8_t *node = maplist_first(head); node && node != head && i < 4096; node = *(uint8_t **)node, ++i)
        if (i == idx) return node + 8;
    return nullptr;
}

typedef double (*fn_exacttime_t)();
typedef bool   (BF_THISCALL *fn_inprogress_t)(void *vote);
typedef int    (BF_THISCALL *fn_castvote_t)(void *gs, int type, int player, int idx, int option, int team);

/* A real map won (map vote or chat vote): change now, or in nextmap mode only
 * set the next map (the round continues). */
static void change_to_real(void *gs, int idx, bool nextmap)
{
    Entry e;
    void *ce = (nextmap && idx >= 0 && real_map(idx, &e)) ? maplist_node_entry(idx) : nullptr;
    if (ce) {
        /* Nextmap mode: the first half of stock changeMap only. setNextLevel
         * sets Setup+0x190 and stores the maplist file the server reads after
         * its re-exec, so the round end loads this map; no runNextLevel. */
        ((fn_setnextlevel_t)A::setNextLevel)(setup(), ce);
        gprintf("[mapvote] vote won: next map = %d %s (after this round)\n", idx, e.name);
        broadcast("Vote won: next map is %s", e.name);
        return;
    }
    g_orig_change(gs, idx);
}

/* The chat-vote entry won: the map that !mapvote asked for. */
static void chat_vote_won(void *gs, bool nextmap)
{
    int map = g_chat_map;
    g_chat_map = -1;
    Entry e;
    /* a stale request (older than 15 min) is never used */
    if (map < 0 || mono_s() - g_chat_t > 900 || !real_map(map, &e)) {
        gprintf("[mapvote] chat vote entry won, but no map is waiting - nothing changed\n");
        broadcast("Chat map vote: no map was chosen, nothing changed");
        return;
    }
    gprintf("[mapvote] chat map vote won: #%d %s (asked by %s)\n", map + 1, e.name, g_chat_by);
    if (!nextmap) broadcast("Chat map vote won: #%d %s", map + 1, e.name);
    change_to_real(gs, map, nextmap);
}

static void BF_THISCALL detour_changemap(void *gs, int idx)
{
    g_gs = gs;
    Menu m = menu();
    char action[192] = "", label[64] = "";
    bool nextmap;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        int k = idx - m.shown;
        if (g_enabled && k >= 0 && k < m.n && k < g_nitems) {
            snprintf(action, sizeof action, "%s", g_items[k].action);
            snprintf(label, sizeof label, "%s", g_items[k].label);
        }
        nextmap = g_nextmap;
    }
    if (m.dummy >= 0 && idx == m.dummy) { chat_vote_won(gs, nextmap); return; }
    if (!*action) { change_to_real(gs, idx, nextmap); return; }

    gprintf("[mapvote] vote won: \"%s\" -> %s\n", label, action);
    if (strcmp(action, "@bots_off") == 0)          set_bots_live(false);
    else if (strcmp(action, "@bots_soft_off") == 0) set_bots_soft_off();
    else if (strcmp(action, "@bots_on") == 0)      set_bots_live(true);
    else if (strcmp(action, "@restart_map") == 0) {
        int cur = current_map_index();
        if (cur < 0) { gfprintf(stderr, "[mapvote] current map not in the map list, restarting map 0\n"); cur = 0; }
        gprintf("[mapvote] reloading map %d\n", cur);
        g_orig_change(gs, cur);
    }
    else                                           console_exec(action);
}

/* Crash guard for the stock bot fill: gameStatusPreGame and gameStatusPlaying
 * (gs+0x64 && autoSpawnBots && players < max) call IBotManager::instance
 * (0x0874ffe8) without a NULL check. It was NULL in the first frame after a
 * start (2026-12-15, pregame) and for a whole level (2026-12-16, Aberdeen
 * co-op: pregame was skipped, then gameStatusPlaying crashed at 0x08150eb6).
 * While it is NULL the fill is skipped (autoSpawnBots cleared for that one
 * call); it runs again as soon as the bot manager exists. */
static void call_without_null_botmanager(fn_pregame_t orig, void *gs, float dt)
{
    uint8_t *spawn = gs ? (uint8_t *)gs + A::autoSpawnBotsOff : nullptr;
    static bool s_missing = false;
    if (spawn && *spawn && *(void **)A::botManager == nullptr) {
        if (!s_missing) { s_missing = true; gprintf("[mapvote] bot manager missing: bot fill skipped until it exists\n"); }
        *spawn = 0;
        orig(gs, dt);
        if (g_bots_on) *spawn = 1;
        return;
    }
    if (s_missing && *(void **)A::botManager != nullptr) {
        s_missing = false;
        gprintf("[mapvote] bot manager ready: bot fill on again\n");
    }
    orig(gs, dt);
}

/* D: no bots while switched off. Coop bots are not made by a script: every
 * pre-game (and playing) frame the GameServer fills the server up to max
 * players with bots (createUnspawnedAIPlayer + AIMain::activateBot) while
 * GameServer::autoSpawnBots (+0x468, true from the constructor) is set.
 * While bots are off we clear that flag before the stock function runs. */
static void BF_THISCALL detour_pregame(void *gs, float dt)
{
    g_gs = gs;
    if (!g_bots_on && gs) {
        uint8_t *flag = (uint8_t *)gs + A::autoSpawnBotsOff;
        if (*flag) {
            *flag = 0;
            gprintf("[mapvote] bots are OFF (map vote): server is not filled with bots\n");
        }
    }
    drain_tick(gs);
    call_without_null_botmanager(g_orig_pregame, gs, dt);
}

static void BF_THISCALL detour_playing(void *gs, float dt)
{
    g_gs = gs;
    drain_tick(gs);
    call_without_null_botmanager(g_orig_playing, gs, dt);
}

/* A bot leaves the game: destroy its free camera first, as stock kickPlayers
 * does for a human. Otherwise the camera keeps its network id and the next bot
 * that gets this player slot stops the server ("Duplicate descriptor"). Only
 * when the camera is still registered under its id, so nothing is destroyed
 * twice. */
static void BF_THISCALL detour_destroyplayer(void *gs, void *p)
{
    if (gs && p && player_is_ai(p)) {
        void *cam = *(void **)((uint8_t *)p + A::playerCameraOff);
        void *mgr = *(void **)A::objectIdMgr;
        if (cam && mgr) {
            void *net = *(void **)((uint8_t *)cam + A::objNetInfoOff);
            int id = net ? *(uint16_t *)((uint8_t *)net + 4) : -1;
            void *obj = ((void *(BF_THISCALL *)(void *, int))vtbl(mgr)[A::objMgrByIdSlot / 4])(mgr, id);
            static int s_logged = 0;
            if (obj == cam) {
                ((void (BF_THISCALL *)(void *, int))A::destroyObjectId)(gs, id);
                if (s_logged < 3) { ++s_logged; gprintf("[mapvote] bot %d left: its camera (id %d) destroyed too\n", player_id(p), id); }
            } else if (s_logged < 3) {
                ++s_logged;
                gprintf("[mapvote] bot %d left: camera id %d lookup gives %p, not %p - left alone\n", player_id(p), id, obj, cam);
            }
        }
    }
    g_orig_destroy(gs, p);
}

// ---------------------------------------------------------------------------
// Team balance on humans (teambalance_humans_only)
// ---------------------------------------------------------------------------
static int  player_team(void *p) { return *(int *)((uint8_t *)p + A::plTeamOff); }

/* humans per team, not counting `skip` */
static void count_humans(void *skip, int *h1, int *h2)
{
    *h1 = *h2 = 0;
    GList *head = players_head();
    for (GList *it = head ? head->next : nullptr; it && it != head; it = it->next) {
        void *p = it->value;
        if (!p || p == skip || player_is_ai(p)) continue;
        int t = player_team(p);
        if (t == 1) ++*h1; else if (t == 2) ++*h2;
    }
}

static float ratio(void *gs, uintptr_t off) { float r = *(float *)((uint8_t *)gs + off); return r > 0.f ? r : 1.f; }

/* stock: PlayerManager::getTeamToAddPlayer(ratio1, ratio2), counts everyone */
static int stock_team_to_add(void *gs)
{
    void *pm = *(void **)A::playerManager;
    float r1 = *(float *)((uint8_t *)gs + A::teamRatio1Off), r2 = *(float *)((uint8_t *)gs + A::teamRatio2Off);
    return ((int (BF_THISCALL *)(void *, float, float))vtbl(pm)[A::pmTeamToAddSlot / 4])(pm, r1, r2);
}

static void gs_set_team(void *gs, void *p, int team)
{
    ((void (BF_THISCALL *)(void *, void *, int))vtbl(gs)[A::gsSetTeamSlot / 4])(gs, p, team);
}

} // namespace mapvote

/* setTeam(player, req) when the game picks the team (req 0, or autobalance on).
 * Humans: the team that keeps the HUMAN counts closest (team ratio applied);
 * a tie keeps the requested team. Bots: stock (all players). */
MV_EXTERN int mapvote_join_team(void *gs, void *p, int req)
{
    using namespace mapvote;
    if (!g_balance_humans || !p || player_is_ai(p)) return stock_team_to_add(gs);
    int h1, h2;
    count_humans(p, &h1, &h2);
    float r1 = ratio(gs, A::teamRatio1Off), r2 = ratio(gs, A::teamRatio2Off);
    float d1 = fabsf((h1 + 1) / r1 - h2 / r2), d2 = fabsf(h1 / r1 - (h2 + 1) / r2);
    int t;
    if (d1 + 1e-4f < d2)      t = 1;
    else if (d2 + 1e-4f < d1) t = 2;
    else                      t = (req == 1 || req == 2) ? req : 1 + (rand() & 1);
    gprintf("[teambalance] player %d asks team %d -> team %d (humans %d vs %d without them)\n",
            player_id(p), req, t, h1, h2);
    return t;
}

/* killPlayer's autobalance (autobalance on). Stock moves whoever dies when the
 * TOTAL counts differ by more than 1, so bots leaving one team pushed humans
 * across. Now a human is only moved when the HUMAN counts differ by more than
 * 1 and they are on the bigger side; a dying bot still evens out the totals. */
MV_EXTERN void mapvote_death_balance(void *gs, void *p)
{
    using namespace mapvote;
    void *pm = *(void **)A::playerManager;
    if (!pm || !p) return;
    if (!g_balance_humans || player_is_ai(p)) {
        auto count = (int (BF_THISCALL *)(void *, int))vtbl(pm)[A::pmTeamCountSlot / 4];   // getNrOfPlayerInTeam
        int d = count(pm, 1) - count(pm, 2);
        if (d > 1 || d < -1) gs_set_team(gs, p, stock_team_to_add(gs));
        return;
    }
    int h1, h2;
    count_humans(nullptr, &h1, &h2);
    int t = player_team(p);
    int mine = t == 1 ? h1 : t == 2 ? h2 : 0, other = t == 1 ? h2 : t == 2 ? h1 : 0;
    if ((t == 1 || t == 2) && mine - other > 1) {
        gprintf("[teambalance] humans %d vs %d: player %d moves to team %d\n", h1, h2, player_id(p), 3 - t);
        gs_set_team(gs, p, 3 - t);
    }
}

/* B: castVote's "index <= size-1" check, with size + mapvote_extra */
MV_EXTERN void mapvote_bound_thunk();
MV_EXTERN void *mapvote_bound_ok;
MV_EXTERN void *mapvote_bound_bad;
void *mapvote_bound_ok  = (void *)bfaddr::mapvote::voteBoundOk;
void *mapvote_bound_bad = (void *)bfaddr::mapvote::voteBoundBad;
#ifndef _WIN32
__asm__(
    ".pushsection .text\n"
    ".globl mapvote_bound_thunk\n.hidden mapvote_bound_thunk\n.type mapvote_bound_thunk, @function\n"
    "mapvote_bound_thunk:\n"
    "    add $0x10, %esp\n"            // replaced instructions
    "    dec %eax\n"                   //   eax = real size - 1
    "    add mapvote_extra, %eax\n"    //   + custom entries
    "    cmp %eax, 0x14(%ebp)\n"       //   unsigned index <= eax ?
    "    jbe 1f\n"
    "    jmp *mapvote_bound_bad\n"
    "1:  jmp *mapvote_bound_ok\n"
    ".size mapvote_bound_thunk, .-mapvote_bound_thunk\n"
    ".popsection\n"
);
#endif

/* F: gameStatusPlaying's refill check. Stock: "if (maxNBots == botCount) skip",
 * botCount = every slot ever made. After set_bots_live(true) (mapvote_refill)
 * we compare with the ACTIVE bots instead, so removed bots are reactivated.
 * ebx = maxNBots, eax = getBotCount(); 0x10 bytes still to pop. */
MV_EXTERN void mapvote_fill_thunk();
MV_EXTERN void *mapvote_fill_ok;
MV_EXTERN void *mapvote_fill_skip;
MV_EXTERN int mapvote_refill;
void *mapvote_fill_ok   = (void *)bfaddr::mapvote::fillOk;
void *mapvote_fill_skip = (void *)bfaddr::mapvote::fillSkip;
int mapvote_refill = 0;
#ifndef _WIN32
__asm__(
    ".pushsection .text\n"
    ".globl mapvote_fill_thunk\n.hidden mapvote_fill_thunk\n.type mapvote_fill_thunk, @function\n"
    "mapvote_fill_thunk:\n"
    "    add $0x10, %esp\n"                 // replaced instruction
    "    cmpl $0, mapvote_refill\n"
    "    je 3f\n"
    "    mov 0x0874ffe8, %ecx\n"            // IBotManager::instance
    "    test %ecx, %ecx\n"
    "    je 3f\n"
    "    mov 0x30(%ecx), %ecx\n"            // active list sentinel
    "    test %ecx, %ecx\n"
    "    je 3f\n"
    "    xor %eax, %eax\n"
    "    mov (%ecx), %edx\n"
    "1:  cmp %ecx, %edx\n"
    "    je 2f\n"
    "    inc %eax\n"
    "    mov (%edx), %edx\n"
    "    cmp $4096, %eax\n"
    "    jb 1b\n"
    "2:  cmp %eax, %ebx\n"                  // maxNBots > active ? add a bot
    "    jg 4f\n"
    "    jmp *mapvote_fill_skip\n"
    "3:  cmp %eax, %ebx\n"                  // stock: maxNBots == botCount -> skip
    "    je 5f\n"
    "4:  jmp *mapvote_fill_ok\n"
    "5:  jmp *mapvote_fill_skip\n"
    ".size mapvote_fill_thunk, .-mapvote_fill_thunk\n"
    ".popsection\n"
);
#endif

/* G: setTeam(BFPlayer*, int) team choice -> mapvote_join_team(gs, player, req).
 * esi = player. Stock leaves 8 bytes on the stack here (sub 0x14, 3 pushes,
 * add 0x18), so we pop only the first argument. */
MV_EXTERN void mapvote_team_thunk();
MV_EXTERN void *mapvote_team_back;
void *mapvote_team_back = (void *)bfaddr::mapvote::joinTeamBack;
#ifndef _WIN32
__asm__(
    ".pushsection .text\n"
    ".globl mapvote_team_thunk\n.hidden mapvote_team_thunk\n.type mapvote_team_thunk, @function\n"
    "mapvote_team_thunk:\n"
    "    pushl 0x10(%ebp)\n"                // requested team
    "    push %esi\n"                       // BFPlayer*
    "    pushl 0x8(%ebp)\n"                 // GameServer*
    "    call mapvote_join_team\n"
    "    add $4, %esp\n"
    "    jmp *mapvote_team_back\n"
    ".size mapvote_team_thunk, .-mapvote_team_thunk\n"
    ".popsection\n"
);
#endif

/* G2: the same choice in createPlayer (a player joining the server). */
MV_EXTERN void mapvote_create_team_thunk();
MV_EXTERN void *mapvote_create_team_back;
void *mapvote_create_team_back = (void *)bfaddr::mapvote::createTeamBack;
#ifndef _WIN32
__asm__(
    ".pushsection .text\n"
    ".globl mapvote_create_team_thunk\n.hidden mapvote_create_team_thunk\n.type mapvote_create_team_thunk, @function\n"
    "mapvote_create_team_thunk:\n"
    "    pushl 0x10(%ebp)\n"                // requested team
    "    push %esi\n"                       // new BFPlayer*
    "    pushl 0x8(%ebp)\n"                 // GameServer*
    "    call mapvote_join_team\n"
    "    add $4, %esp\n"
    "    jmp *mapvote_create_team_back\n"
    ".size mapvote_create_team_thunk, .-mapvote_create_team_thunk\n"
    ".popsection\n"
);
#endif

/* H: killPlayer's autobalance block -> mapvote_death_balance(gs, player). */
MV_EXTERN void mapvote_death_thunk();
MV_EXTERN void *mapvote_death_back;
void *mapvote_death_back = (void *)bfaddr::mapvote::deathBalDone;
#ifndef _WIN32
__asm__(
    ".pushsection .text\n"
    ".globl mapvote_death_thunk\n.hidden mapvote_death_thunk\n.type mapvote_death_thunk, @function\n"
    "mapvote_death_thunk:\n"
    "    pushl 0xc(%ebp)\n"                 // BFPlayer*
    "    pushl 0x8(%ebp)\n"                 // GameServer*
    "    call mapvote_death_balance\n"
    "    add $8, %esp\n"
    "    jmp *mapvote_death_back\n"
    ".size mapvote_death_thunk, .-mapvote_death_thunk\n"
    ".popsection\n"
);
#endif

/* I: vote length and the wait between votes, per bot entry.
 *   kind 0 = not a bot entry (stock), 1 = @bots_off / @bots_soft_off, 2 = @bots_on */
namespace mapvote {
static int bot_kind(int type, int idx, char *label, size_t n)
{
    if (type != 0) return 0;                            // kick votes: stock
    Menu m = menu();
    std::lock_guard<std::mutex> lk(g_mu);
    int k = idx - m.shown;
    if (!g_enabled || k < 0 || k >= m.n || k >= g_nitems) return 0;
    const char *a = g_items[k].action;
    int kind = 0;
    if (strcmp(a, "@bots_off") == 0 || strcmp(a, "@bots_soft_off") == 0) kind = 1;
    else if (strcmp(a, "@bots_on") == 0)                                kind = 2;
    if (kind && label) snprintf(label, n, "%s", g_items[k].label);
    return kind;
}

static double now_s() { return mono_s(); }

/* Own "last vote issued" per player and bot kind, so bot votes and map votes
 * do not share the stock timer. Keyed by player id, checked against the
 * BFPlayer pointer so a new player in the same slot starts fresh. */
struct BotVoteStamp { void *player; double t[3]; };
static BotVoteStamp g_stamps[256];
static void *g_pending_player = nullptr;                // a bot vote passed the wait check
} // namespace mapvote
// read by the stamp thunk: a bot vote passed the wait check (1 off, 2 on)
MV_EXTERN int mapvote_pending_kind;
int mapvote_pending_kind = 0;

/* Length of a new vote (log = 1: at issueVote, 0: the copy sent to clients).
 * Returns the float's bits so the thunks can use them as an int. */
MV_EXTERN uint32_t mapvote_vote_time(int type, int idx, uint32_t stock, int log)
{
    using namespace mapvote;
    char label[64] = "";
    int kind = bot_kind(type, idx, label, sizeof label);
    int secs = 0;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        secs = kind == 1 ? g_time_bots_off : kind == 2 ? g_time_bots_on : 0;
    }
    if (secs <= 0) return stock;
    float f = (float)secs;
    uint32_t bits;
    memcpy(&bits, &f, 4);
    if (log) gprintf("[mapvote] vote started: \"%s\" runs %d s\n", label, secs);
    return bits;
}

/* A refusal of ours: a private grey chat line to that player (like !rules),
 * not the game's yellow sayClient message. */
static void refuse_private(int pid, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void refuse_private(int pid, const char *fmt, ...)
{
    if (pid < 0) return;
    char buf[64];
    va_list ap; va_start(ap, fmt); vsnprintf(buf, sizeof buf, fmt, ap); va_end(ap);
    chat::send_to_player(pid, buf);
}

/* The wait check for a new vote. -1: not a bot entry, stock check;
 * 0: allowed; -2: refused, the player already got our private message
 * (the chat-vote entry picked in the menu, a menu index two listed maps share,
 * or a bot vote within its wait); castVote then fails without a message. */
MV_EXTERN int mapvote_bot_wait(void *player, int type, int idx)
{
    using namespace mapvote;
    g_pending_player = nullptr;
    mapvote_pending_kind = 0;
    int pid = player ? player_id(player) : -1;
    if (type == 0 && !g_chat_issuing) {
        Menu m = menu();
        if (m.dummy >= 0 && idx == m.dummy) {
            gprintf("[mapvote] chat vote entry picked in the vote menu: refused (use !mapvote)\n");
            refuse_private(pid, "Vote failed: start a chat map vote with");
            refuse_private(pid, "!mapvote <nr or name>   (help: !mapvote help)");
            return -2;
        }
        if (idx >= 0 && idx < m.extra) {
            gprintf("[mapvote] menu vote on index %d refused: #%d or #%d (1-byte index), use !mapvote\n",
                    idx, idx + 1, m.shown + idx + 1);
            Entry a, b;
            if (real_map(idx, &a) && real_map(m.shown + idx, &b)) {
                refuse_private(pid, "Vote failed: this menu line is shared by 2 maps.");
                refuse_private(pid, "Vote in chat: !mapvote %d = %.30s", idx + 1, a.name);
                refuse_private(pid, "or !mapvote %d = %.30s", m.shown + idx + 1, b.name);
            } else {
                refuse_private(pid, "Vote failed: vote for this map in chat: !mapvote <nr>");
            }
            return -2;
        }
    }
    char label[64] = "";
    int kind = bot_kind(type, idx, label, sizeof label);
    if (!kind || !player) return -1;
    if (bot_vote_blocked()) {
        gprintf("[mapvote] player %d: \"%s\" refused, not a co-op map\n", pid, label);
        refuse_private(pid, "Vote failed: bot votes are only for co-op maps");
        return -2;
    }
    int wait;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        wait = kind == 1 ? g_wait_bots_off : g_wait_bots_on;
    }
    int id = player_id(player);
    if (id >= 0 && id < 256 && g_stamps[id].player == player && g_stamps[id].t[kind] > 0 && wait > 0) {
        double left = g_stamps[id].t[kind] + wait - now_s();
        if (left > 0) {
            gprintf("[mapvote] player %d: \"%s\" refused, %d s wait (%.0f s left)\n", id, label, wait, left);
            refuse_private(id, "Vote failed: \"%.24s\" again in %.0f s", label, left);
            return -2;
        }
    }
    g_pending_player = player;
    mapvote_pending_kind = kind;
    return 0;
}

/* The vote was issued: remember the time for this player and kind. */
MV_EXTERN void mapvote_bot_issued()
{
    using namespace mapvote;
    void *p = g_pending_player;
    int kind = mapvote_pending_kind;
    g_pending_player = nullptr;
    mapvote_pending_kind = 0;
    if (!p || !kind) return;
    int id = player_id(p);
    if (id < 0 || id >= 256) return;
    if (g_stamps[id].player != p) g_stamps[id] = BotVoteStamp{ p, { 0, 0, 0 } };
    g_stamps[id].t[kind] = now_s();
}

/* I1: issueVote's time argument. eax = GameServer. */
MV_EXTERN void mapvote_vtime_thunk();
MV_EXTERN void *mapvote_vtime_back;
void *mapvote_vtime_back = (void *)bfaddr::mapvote::voteTimeBack;
#ifndef _WIN32
__asm__(
    ".pushsection .text\n"
    ".globl mapvote_vtime_thunk\n.hidden mapvote_vtime_thunk\n.type mapvote_vtime_thunk, @function\n"
    "mapvote_vtime_thunk:\n"
    "    pushl $1\n"                        // log
    "    pushl 0x31c(%eax)\n"               // stock time (admin.votingTime)
    "    pushl 0x14(%ebp)\n"                // map index
    "    pushl 0xc(%ebp)\n"                 // vote type
    "    call mapvote_vote_time\n"
    "    add $16, %esp\n"
    "    push %eax\n"                       // replaced: push time
    "    jmp *mapvote_vtime_back\n"
    ".size mapvote_vtime_thunk, .-mapvote_vtime_thunk\n"
    ".popsection\n"
);
#endif

/* I2: the vote time in the event sent to the clients (their countdown).
 * edi = GameServer; result in eax, as the replaced "mov 0x31c(%edi),%eax". */
MV_EXTERN void mapvote_vevent_thunk();
MV_EXTERN void *mapvote_vevent_back;
void *mapvote_vevent_back = (void *)bfaddr::mapvote::voteEventBack;
#ifndef _WIN32
__asm__(
    ".pushsection .text\n"
    ".globl mapvote_vevent_thunk\n.hidden mapvote_vevent_thunk\n.type mapvote_vevent_thunk, @function\n"
    "mapvote_vevent_thunk:\n"
    "    pushl $0\n"                        // no log
    "    pushl 0x31c(%edi)\n"               // stock time
    "    pushl 0x14(%ebp)\n"                // map index
    "    pushl 0xc(%ebp)\n"                 // vote type
    "    call mapvote_vote_time\n"
    "    add $16, %esp\n"
    "    jmp *mapvote_vevent_back\n"
    ".size mapvote_vevent_thunk, .-mapvote_vevent_thunk\n"
    ".popsection\n"
);
#endif

/* I3: the "minimum seconds between issuing votes" check. edi = vote type,
 * -0x26c(%ebp) = BFPlayer*. FPU stack empty here and on every exit. */
MV_EXTERN void mapvote_vwait_thunk();
MV_EXTERN void *mapvote_vwait_stock;
MV_EXTERN void *mapvote_vwait_ok;
void *mapvote_vwait_stock = (void *)bfaddr::mapvote::voteWaitStock;
void *mapvote_vwait_ok    = (void *)bfaddr::mapvote::voteWaitOk;

MV_EXTERN const char mapvote_chat_only_msg[];
MV_EXTERN const char mapvote_empty_msg[];
const char mapvote_empty_msg[] = "";
MV_EXTERN void *mapvote_format_string;
MV_EXTERN void *mapvote_vwait_silent;
#ifndef _WIN32
void *mapvote_format_string = (void *)bfaddr::mapvote::formatString;
#endif
void *mapvote_vwait_silent  = (void *)bfaddr::mapvote::voteFailNoSay;
#ifndef _WIN32
__asm__(
    ".pushsection .text\n"
    ".globl mapvote_vwait_thunk\n.hidden mapvote_vwait_thunk\n.type mapvote_vwait_thunk, @function\n"
    "mapvote_vwait_thunk:\n"
    "    pushl 0x14(%ebp)\n"                // map index
    "    push %edi\n"                       // vote type
    "    pushl -0x26c(%ebp)\n"              // BFPlayer*
    "    call mapvote_bot_wait\n"
    "    add $12, %esp\n"
    "    cmp $-2, %eax\n"
    "    je 3f\n"
    "    test %eax, %eax\n"
    "    js 1f\n"
    "    jmp *mapvote_vwait_ok\n"
    "1:  mov -0x26c(%ebp), %eax\n"          // replaced instruction, then the stock check
    "    jmp *mapvote_vwait_stock\n"
    /* refused, message already sent: the stock fail path without its
     * sayClient. It destroys the string at -0x168(%ebp), so make an empty one
     * there first (formatString returns it via the hidden pointer, ret $4),
     * then pad the stack to the 8 words its "add $0x20,%esp" pops. */
    "3:  lea -0x168(%ebp), %esi\n"
    "    pushl $mapvote_empty_msg\n"
    "    push %esi\n"
    "    call *mapvote_format_string\n"     // pops esi: 1 word left
    "    sub $28, %esp\n"                   // + 7 = 8 words
    "    jmp *mapvote_vwait_silent\n"
    ".size mapvote_vwait_thunk, .-mapvote_vwait_thunk\n"
    ".popsection\n"
);
#endif

/* I4: after issueVote, "fstps 0x1a0(%edx,%edi,4)" stores the time in the
 * player's stock timer. A bot vote keeps its own stamp instead. */
MV_EXTERN void mapvote_vstamp_thunk();
MV_EXTERN void *mapvote_vstamp_back;
void *mapvote_vstamp_back = (void *)bfaddr::mapvote::voteStampBack;
#ifndef _WIN32
__asm__(
    ".pushsection .text\n"
    ".globl mapvote_vstamp_thunk\n.hidden mapvote_vstamp_thunk\n.type mapvote_vstamp_thunk, @function\n"
    "mapvote_vstamp_thunk:\n"
    "    cmpl $0, mapvote_pending_kind\n"
    "    jne 1f\n"
    "    fstps 0x1a0(%edx,%edi,4)\n"        // stock
    "    jmp *mapvote_vstamp_back\n"
    "1:  fstp %st(0)\n"                     // drop the time, keep the stock timer as it was
    "    call mapvote_bot_issued\n"
    "    jmp *mapvote_vstamp_back\n"
    ".size mapvote_vstamp_thunk, .-mapvote_vstamp_thunk\n"
    ".popsection\n"
);
#endif

#ifdef _WIN32
/* F (Windows): the refill decision in C. Stock: "maxNBots != botCount" adds a
 * bot. After bots were switched back on live (mapvote_refill), compare with the
 * bots still in the game (AI players not queued for removal) instead, so
 * removed bots are reactivated. */
MV_EXTERN int mapvote_fill_decide(int maxn, int count);
int mapvote_fill_decide(int maxn, int count)
{
    using namespace mapvote;
    if (!__atomic_load_n(&mapvote_refill, __ATOMIC_RELAXED)) return maxn != count;
    GList *head = players_head();
    GList *rq = g_gs ? remove_queue(g_gs) : nullptr;
    int active = 0;
    for (GList *it = head ? head->next : nullptr; it && it != head && active < 4096; it = it->next)
        if (it->value && player_is_ai(it->value) && !(rq && queued(rq, it->value))) ++active;
    return maxn > active;
}

/* The Windows thunks. The game functions here use esp-based frames; each
 * comment names the registers the site holds (see windows/addresses.h). C
 * symbols carry a leading underscore. Every thunk runs the instructions it
 * replaced (or their effect) and jumps back. */
__asm__(
    ".text\n"
    /* B: castVote bound check. eax = map list, ebx = index. */
    ".globl _mapvote_bound_thunk\n"
    "_mapvote_bound_thunk:\n"
    "    movl 0x8(%eax), %ecx\n"            // list size
    "    decl %ecx\n"
    "    addl _mapvote_extra, %ecx\n"       // + custom entries
    "    cmpl %ecx, %ebx\n"
    "    jbe 1f\n"
    "    jmp *_mapvote_bound_bad\n"
    "1:  jmp *_mapvote_bound_ok\n"

    /* F: gameStatusPlaying refill. ebp = maxNBots, eax = getBotCount(), esi = GameServer. */
    ".globl _mapvote_fill_thunk\n"
    "_mapvote_fill_thunk:\n"
    "    pushl %eax\n"
    "    pushl %ebp\n"
    "    call _mapvote_fill_decide\n"
    "    addl $8, %esp\n"
    "    testl %eax, %eax\n"
    "    je 1f\n"
    "    movl 0x388(%esi), %edx\n"          // replaced instruction
    "    jmp *_mapvote_fill_ok\n"
    "1:  jmp *_mapvote_fill_skip\n"

    /* G: setTeam. edi = GameServer, esi = BFPlayer*, ebp = requested team; eax = team. */
    ".globl _mapvote_team_thunk\n"
    "_mapvote_team_thunk:\n"
    "    pushl %ebp\n"
    "    pushl %esi\n"
    "    pushl %edi\n"
    "    call _mapvote_join_team\n"
    "    addl $12, %esp\n"
    "    jmp *_mapvote_team_back\n"

    /* G2: createPlayer. ebx = GameServer, esi = new BFPlayer*, eax = requested team. */
    ".globl _mapvote_create_team_thunk\n"
    "_mapvote_create_team_thunk:\n"
    "    pushl %eax\n"
    "    pushl %esi\n"
    "    pushl %ebx\n"
    "    call _mapvote_join_team\n"
    "    addl $12, %esp\n"
    "    jmp *_mapvote_create_team_back\n"

    /* H: killPlayer autobalance. edi = GameServer, esi = BFPlayer*. */
    ".globl _mapvote_death_thunk\n"
    "_mapvote_death_thunk:\n"
    "    pushl %esi\n"
    "    pushl %edi\n"
    "    call _mapvote_death_balance\n"
    "    addl $8, %esp\n"
    "    jmp *_mapvote_death_back\n"

    /* I1: issueVote's time -> edx. eax (votes needed) is live. ebx = index, ebp = type. */
    ".globl _mapvote_vtime_thunk\n"
    "_mapvote_vtime_thunk:\n"
    "    pushl %eax\n"
    "    pushl $1\n"                        // log
    "    pushl 0x3fc(%edi)\n"               // stock time (admin.votingTime)
    "    pushl %ebx\n"
    "    pushl %ebp\n"
    "    call _mapvote_vote_time\n"
    "    addl $16, %esp\n"
    "    movl %eax, %edx\n"
    "    popl %eax\n"
    "    jmp *_mapvote_vtime_back\n"

    /* I2: the time in the event to the clients -> eax. ecx is live. */
    ".globl _mapvote_vevent_thunk\n"
    "_mapvote_vevent_thunk:\n"
    "    pushl %ecx\n"
    "    pushl $0\n"                        // no log
    "    pushl 0x3fc(%edi)\n"
    "    pushl %ebx\n"
    "    pushl %ebp\n"
    "    call _mapvote_vote_time\n"
    "    addl $16, %esp\n"
    "    popl %ecx\n"
    "    jmp *_mapvote_vevent_back\n"

    /* I3: the wait check. [esp+0x14] = BFPlayer*, ebp = type, ebx = index. */
    ".globl _mapvote_vwait_thunk\n"
    "_mapvote_vwait_thunk:\n"
    "    pushl %ebx\n"
    "    pushl %ebp\n"
    "    pushl 0x1c(%esp)\n"                // BFPlayer* (0x14 + the two pushes)
    "    call _mapvote_bot_wait\n"
    "    addl $12, %esp\n"
    "    cmpl $-2, %eax\n"
    "    je 3f\n"
    "    testl %eax, %eax\n"
    "    js 1f\n"
    "    jmp *_mapvote_vwait_ok\n"
    "1:  movl 0x14(%esp), %ecx\n"           // replaced instructions, then the stock check
    "    flds 0x218(%ecx,%ebp,4)\n"
    "    jmp *_mapvote_vwait_stock\n"
    "3:  jmp *_mapvote_vwait_silent\n"      // refused, message sent: return false, no sayClient

    /* I4: after issueVote, st(0) = now. A bot vote keeps its own stamp. */
    ".globl _mapvote_vstamp_thunk\n"
    "_mapvote_vstamp_thunk:\n"
    "    cmpl $0, _mapvote_pending_kind\n"
    "    jne 1f\n"
    "    movl 0x14(%esp), %eax\n"
    "    fstps 0x218(%eax,%ebp,4)\n"        // stock
    "    jmp *_mapvote_vstamp_back\n"
    "1:  fstp %st(0)\n"
    "    call _mapvote_bot_issued\n"
    "    jmp *_mapvote_vstamp_back\n"
);
#endif

namespace mapvote {

/* Write "jmp to" over the `len` checked bytes at `at` (nop-padded). */
static bool patch_site(uintptr_t at, const uint8_t *expect, size_t len, void (*to)())
{
    if (len < 5 || memcmp((void *)at, expect, len) != 0) return false;
    if (set_prot(at, len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return false;
    uint8_t j[16];
    memset(j, 0x90, sizeof j);
    j[0] = 0xE9;
    int32_t r = (int32_t)((uintptr_t)to - (at + 5));
    memcpy(j + 1, &r, 4);
    memcpy((void *)at, j, len);
#ifdef _WIN32
    set_prot(at, len, PROT_READ | PROT_EXEC);   /* Linux keeps the page writable, as before */
#endif
    return true;
}

struct Code { const uint8_t *p; size_t n; };
static void *s_send_orig;   /* sendMapList is replaced, its original is not called */

void init()
{
    gprintf("[mapvote] Custom map-vote entries\n");
    reload();
    g_bots_on = bots_enabled();
    if (!g_bots_on) gprintf("[mapvote] bots are OFF (bf42patch_bots.state)\n");

    /* The replaced bytes of every patch site (whole instructions). */
#ifdef _WIN32
#   define MV_CODE(x) Code{ A::x, sizeof A::x }
    const Code cBound = MV_CODE(kVoteBoundCode), cFill = MV_CODE(kFillCheckCode),
               cJoin = MV_CODE(kJoinTeamCode), cCreate = MV_CODE(kCreateTeamCode), cDeath = MV_CODE(kDeathBalCode),
               cTime = MV_CODE(kVoteTimeCode), cEvent = MV_CODE(kVoteEventCode),
               cWait = MV_CODE(kVoteWaitCode), cStamp = MV_CODE(kVoteStampCode);
#   undef MV_CODE
#else
    static const uint8_t bound[9] = { 0x83, 0xc4, 0x10, 0x48, 0x39, 0x45, 0x14, 0x76, 0x4a };
    static const uint8_t fill[5]  = { 0x83, 0xc4, 0x10, 0x39, 0xc3 };
    static const uint8_t join[6]  = { 0x8b, 0x4d, 0x08, 0x83, 0xec, 0x14 };
    static const uint8_t death[5] = { 0xa1, 0x2c, 0xdc, 0x71, 0x08 };
    static const uint8_t vtime[7] = { 0x8b, 0x80, 0x1c, 0x03, 0x00, 0x00, 0x50 };
    static const uint8_t vevent[6] = { 0x8b, 0x87, 0x1c, 0x03, 0x00, 0x00 };
    static const uint8_t vwait[6] = { 0x8b, 0x85, 0x94, 0xfd, 0xff, 0xff };
    static const uint8_t vstamp[7] = { 0xd9, 0x9c, 0xba, 0xa0, 0x01, 0x00, 0x00 };
    const Code cBound{ bound, sizeof bound }, cFill{ fill, sizeof fill },
               cJoin{ join, sizeof join }, cCreate{ join, sizeof join }, cDeath{ death, sizeof death },
               cTime{ vtime, sizeof vtime }, cEvent{ vevent, sizeof vevent },
               cWait{ vwait, sizeof vwait }, cStamp{ vstamp, sizeof vstamp };
#endif

    if (memcmp((void *)A::voteBoundSite, cBound.p, cBound.n) != 0) {
        gfprintf(stderr, "[mapvote] castVote bound check has unexpected bytes - NOT installed\n");
        return;
    }
    bool a = install_hook(A::sendMapList, A::kSendMapListCode, (void *)detour_sendmaplist, &s_send_orig, "sendMapList");
    bool c = a && install_hook(A::changeMapIdx, A::kChangeMapCode, (void *)detour_changemap, (void **)&g_orig_change, "changeMap(int)");
    bool d = c && install_hook(A::gameStatusPreGame, A::kPreGameCode, (void *)detour_pregame, (void **)&g_orig_pregame, "gameStatusPreGame");
    if (!d) return;
    g_hooks_ok = true;

    if (!patch_site(A::voteBoundSite, cBound.p, cBound.n, mapvote_bound_thunk))
        gfprintf(stderr, "[mapvote] castVote bound check could not be patched - custom entries cannot be voted\n");

    if (!patch_site(A::fillCheckSite, cFill.p, cFill.n, mapvote_fill_thunk))
        gfprintf(stderr, "[mapvote] gameStatusPlaying bot refill check has unexpected bytes - bots on needs a map change\n");

    if (A::cameraCleanup &&
        !install_hook(A::destroyPlayer, A::kDestroyPlayerCode, (void *)detour_destroyplayer, (void **)&g_orig_destroy, "destroyPlayer"))
        gfprintf(stderr, "[mapvote] destroyPlayer not hooked: turning bots on again after removing them can stop the server\n");

    if (!install_hook(A::gameStatusPlaying, A::kPlayingCode, (void *)detour_playing, (void **)&g_orig_playing, "gameStatusPlaying"))
        gfprintf(stderr, "[mapvote] soft bots off only works in the pre-game\n");

    /* G/H: team balance on humans */
    if (!patch_site(A::joinTeamSite, cJoin.p, cJoin.n, mapvote_team_thunk))
        gfprintf(stderr, "[teambalance] setTeam team choice has unexpected bytes - NOT installed (stock balance)\n");
    if (!patch_site(A::createTeamSite, cCreate.p, cCreate.n, mapvote_create_team_thunk))
        gfprintf(stderr, "[teambalance] createPlayer team choice has unexpected bytes - NOT installed (stock balance)\n");
    if (!patch_site(A::deathBalSite, cDeath.p, cDeath.n, mapvote_death_thunk))
        gfprintf(stderr, "[teambalance] killPlayer autobalance has unexpected bytes - NOT installed (stock balance)\n");

    /* I: own vote length and wait for the bot entries. All four sites or none,
     * so the length, the client countdown and the wait always agree. */
    struct Site { uintptr_t at; Code code; void (*to)(); };
    const Site vs[4] = {
        { A::voteTimeSite,  cTime,  mapvote_vtime_thunk  },
        { A::voteEventSite, cEvent, mapvote_vevent_thunk },
        { A::voteWaitSite,  cWait,  mapvote_vwait_thunk  },
        { A::voteStampSite, cStamp, mapvote_vstamp_thunk },
    };
    bool vs_ok = true;
    for (const Site &v : vs) vs_ok = vs_ok && memcmp((void *)v.at, v.code.p, v.code.n) == 0;
    if (vs_ok) {
        for (const Site &v : vs) vs_ok = patch_site(v.at, v.code.p, v.code.n, v.to) && vs_ok;
        g_wait_hook_ok = vs_ok;
    }
    if (!vs_ok)
        gfprintf(stderr, "[mapvote] castVote vote time/wait has unexpected bytes - bot votes use the stock time and wait\n");
    gprintf("[mapvote] hooks installed (sendMapList, castVote bound, changeMap, gameStatusPreGame, gameStatusPlaying, bot refill, team balance, vote time%s) OK\n",
            A::cameraCleanup ? ", bot camera cleanup" : "");
}

// ---------------------------------------------------------------------------
// Chat map vote: !mapvote <nr|name>, !showmv (called from chat.cpp, main thread)
// ---------------------------------------------------------------------------
static const char *gpm_short(int gpm)
{
    switch (gpm) {                                      // dice::bf::gpmToString order
    case 1: return "CTF";
    case 2: return "CQ";
    case 3: return "TDM";
    case 4: return "COOP";
    case 5: return "OBJ";
    default: return "?";
    }
}

/* a gamemode word from chat -> GamePlayMode, 0 = not a gamemode */
static int gpm_parse(const char *w)
{
    if (!ci_cmp(w, "ctf")) return 1;
    if (!ci_cmp(w, "cq") || !ci_cmp(w, "conquest")) return 2;
    if (!ci_cmp(w, "tdm")) return 3;
    if (!ci_cmp(w, "coop") || !ci_cmp(w, "co-op")) return 4;
    if (!ci_cmp(w, "obj") || !ci_cmp(w, "objective") || !ci_cmp(w, "objectivemode")) return 5;
    return 0;
}

void Reply::add(const char *fmt, ...)
{
    if (n >= kLines) return;
    va_list ap; va_start(ap, fmt); vsnprintf(line[n], sizeof line[n], fmt, ap); va_end(ap);
    ++n;
}

struct VoteNow { bool running; int idx; int secs; };

static VoteNow vote_now(void *gs)
{
    VoteNow v{ false, -1, 0 };
    if (!gs) return v;
    uint8_t *vote = (uint8_t *)gs + A::mapVoteOff;
    if (!((fn_inprogress_t)A::voteInProgress)(vote)) return v;
    v.running = true;
    v.idx = *(int *)(vote + 0x30);
    double left = *(float *)(vote + 4) - ((fn_exacttime_t)A::getExactTime)();
    v.secs = left > 0 ? (int)(left + 0.5) : 0;
    return v;
}

/* What the running vote is about, for !showmv and the messages. */
static void describe(const Menu &m, const VoteNow &v, char *out, size_t n)
{
    Entry e;
    if (m.dummy >= 0 && v.idx == m.dummy) {
        if (g_chat_map >= 0 && real_map(g_chat_map, &e))
            snprintf(out, n, "#%d %s (%s %s)", g_chat_map + 1, e.name, gpm_short(e.gpm), e.mod);
        else
            snprintf(out, n, "chat vote (no map)");
    } else if (v.idx >= 0 && v.idx < m.shown && real_map(v.idx, &e)) {
        snprintf(out, n, "#%d %s (%s %s)", v.idx + 1, e.name, gpm_short(e.gpm), e.mod);
    } else {
        std::lock_guard<std::mutex> lk(g_mu);
        int k = v.idx - m.shown;
        if (g_enabled && k >= 0 && k < m.n && k < g_nitems) snprintf(out, n, "%s", g_items[k].label);
        else snprintf(out, n, "entry %d", v.idx);
    }
}

/* "NAME started a" or "Somebody started a": who started a vote is only named
 * with mapvote_show_starter = true (the server log always names them). */
static const char *starter_name(const char *name)
{
    std::lock_guard<std::mutex> lk(g_mu);
    return g_show_starter ? name : nullptr;
}

static bool cast(void *gs, int player, int idx)
{
    return (((fn_castvote_t)A::castVote)(gs, 0, player, idx, 0, 0) & 0xff) != 0;
}

void chat_mapvote(void *gs, int player, const char *name, const char *arg, Reply &r)
{
    if (!gs) return;
    g_gs = gs;
    bool on;
    { std::lock_guard<std::mutex> lk(g_mu); on = g_chat_enabled; }
    if (!on || !g_hooks_ok || !g_wait_hook_ok) { r.add("Chat map vote is off on this server."); return; }

    Menu m = menu();
    VoteNow v = vote_now(gs);
    while (*arg == ' ') ++arg;

    if (!ci_cmp(arg, "help") || !strcmp(arg, "?")) {
        r.add("Chat map vote: vote for ANY map of the list (%d maps)", m.real);
        r.add("!mapvote <nr>: map nr of the maplist, 1 = the first");
        r.add("!mapvote <name> [mode] [mod]: part of a name is enough");
        r.add("mode: cq ctf tdm coop obj. mod: part of the mod name");
        r.add("!mapvote alone: vote yes on a running chat vote");
        r.add("!showmv: the running vote. Example: !mapvote kurs cq");
        return;
    }

    if (!*arg) {
        if (v.running && v.idx == m.dummy && g_chat_map >= 0) {
            char what[96];
            describe(m, v, what, sizeof what);
            cast(gs, player, m.dummy);
            r.add("You voted yes for %.50s", what);
            return;
        }
        r.add("Usage: !mapvote <map nr>");
        r.add("   or: !mapvote <name> [cq|ctf|tdm|coop|obj] [mod]");
        r.add("!mapvote help: how it works");
        r.add("%d maps on this server. !showmv: the running vote", m.real);
        return;
    }

    /* which map: a number (1 = the first map of the list) or a name part */
    int idx = -1;
    bool digits = true;
    for (const char *c = arg; *c && *c != ' '; ++c) if (*c < '0' || *c > '9') { digits = false; break; }
    if (digits) {
        long nr = strtol(arg, nullptr, 10);
        if (nr < 1 || nr > m.real) { r.add("No map #%s: the maps are 1 to %d", arg, m.real); return; }
        idx = (int)nr - 1;
    } else {
        /* "<name> [gamemode] [mod]": the first word is (part of) the map name,
         * the others filter: a gamemode (cq ctf tdm coop obj) or (part of) a mod */
        char buf[64], *tok[4];
        int nt = 0;
        snprintf(buf, sizeof buf, "%s", arg);
        for (char *c = buf; *c && nt < 4; ) {           // split at spaces
            while (*c == ' ') *c++ = 0;
            if (!*c) break;
            tok[nt++] = c;
            while (*c && *c != ' ') ++c;
        }
        const char *want = tok[0], *mod = nullptr;
        int gpm = 0;
        for (int t = 1; t < nt; ++t) {
            int g = gpm_parse(tok[t]);
            if (g) gpm = g; else mod = tok[t];
        }
        /* one walk over the map list (real_map(i) walks it again for every i) */
        static Entry all[4096];
        int na = 0;
        {
            uint8_t *st = setup();
            uint8_t *head = st ? maplist_head() : nullptr;
            for (uint8_t *node = maplist_first(head); node && node != head && na < 4096; node = *(uint8_t **)node)
                all[na++] = entry_at(node + 8);
        }
        /* an exact name wins over a part ("wake" does not also list "wake_island") */
        bool exact = false;
        for (int i = 0; i < na && !exact; ++i) if (ci_cmp(all[i].name, want) == 0) exact = true;
        int hits[4], nh = 0, total = 0;
        int seen[64], ns = 0;                           // distinct name/mode/mod: the first index of each
        for (int i = 0; i < na; ++i) {
            const Entry &e = all[i];
            if (exact ? ci_cmp(e.name, want) != 0 : !ci_str(e.name, want)) continue;
            if (gpm && e.gpm != gpm) continue;
            if (mod && !ci_str(e.mod, mod)) continue;
            bool dup = false;
            for (int k = 0; k < ns && !dup; ++k) {
                const Entry &o = all[seen[k]];
                dup = o.gpm == e.gpm && ci_cmp(o.name, e.name) == 0 && ci_cmp(o.mod, e.mod) == 0;
            }
            if (dup) continue;
            if (ns < 64) seen[ns++] = i;
            if (nh < 4) hits[nh++] = i;
            ++total;
        }
        if (total == 0) {
            r.add("No map matches \"%.40s\"", arg);
            r.add("Use: !mapvote <name> [cq|ctf|tdm|coop|obj] [mod]");
            return;
        }
        if (total == 1) idx = hits[0];
        else {
            r.add("%d maps match, add a mode / mod or use the nr:", total);
            for (int i = 0; i < nh; ++i) {
                Entry e;
                if (real_map(hits[i], &e)) r.add("#%d %.30s (%s %.16s)", hits[i] + 1, e.name, gpm_short(e.gpm), e.mod);
            }
            if (total > nh) r.add("... and %d more", total - nh);
            return;
        }
    }

    Entry e;
    if (!real_map(idx, &e)) { r.add("Map #%d not found", idx + 1); return; }

    if (v.running) {
        bool same = (v.idx == m.dummy && g_chat_map == idx) || (v.idx == idx && idx < m.shown);
        if (same) {
            cast(gs, player, v.idx);
            r.add("You voted yes for #%d %.40s", idx + 1, e.name);
            return;
        }
        char what[96];
        describe(m, v, what, sizeof what);
        r.add("A vote is running: %.40s, %d s left", what, v.secs);
        r.add("Wait for it to end, then try again. !showmv");
        return;
    }

    /* in the vote menu: an ordinary map vote on that entry */
    if (idx < m.shown) {
        g_chat_issuing = true;
        bool ok = cast(gs, player, idx);
        g_chat_issuing = false;
        if (ok && vote_now(gs).running) {
            gprintf("[mapvote] chat: %s started a map vote for #%d %s\n", name, idx + 1, e.name);
            {
                const char *who = starter_name(name);
                if (who) broadcast("%.16s started a map vote: #%d %.24s (%s %.10s)", who, idx + 1, e.name, gpm_short(e.gpm), e.mod);
                else     broadcast("Map vote started: #%d %.30s (%s %.10s)", idx + 1, e.name, gpm_short(e.gpm), e.mod);
            }
        }
        return;   /* a refusal (wait time ...) is sent by castVote itself */
    }

    /* not in the menu (past the 1-byte vote index): the chat-vote entry carries it */
    if (m.dummy < 0) { r.add("Map #%d is not in the vote menu", idx + 1); return; }
    int old_map = g_chat_map;
    double old_t = g_chat_t;
    char old_by[32];
    snprintf(old_by, sizeof old_by, "%s", g_chat_by);
    g_chat_map = idx;
    g_chat_t = mono_s();
    snprintf(g_chat_by, sizeof g_chat_by, "%s", name);
    g_chat_issuing = true;
    cast(gs, player, m.dummy);
    g_chat_issuing = false;
    VoteNow after = vote_now(gs);
    if (!after.running || after.idx != m.dummy) {
        g_chat_map = old_map; g_chat_t = old_t;
        snprintf(g_chat_by, sizeof g_chat_by, "%s", old_by);
        return;   /* castVote told the player why */
    }
    char label[64];
    { std::lock_guard<std::mutex> lk(g_mu); snprintf(label, sizeof label, "%s", g_chat_label); }
    gprintf("[mapvote] chat: %s started a chat map vote for #%d %s (%s), menu entry %d\n",
            name, idx + 1, e.name, gpm_short(e.gpm), m.dummy);
    {
        const char *who = starter_name(name);
        if (who) broadcast("%.16s started a map vote: #%d %.24s (%s %.10s)", who, idx + 1, e.name, gpm_short(e.gpm), e.mod);
        else     broadcast("Map vote started: #%d %.30s (%s %.10s)", idx + 1, e.name, gpm_short(e.gpm), e.mod);
    }
    broadcast("The vote shows \"%.26s\" for this map", label);
}

/* !botsoff / !botson: start (or vote yes on) the vote of the matching
 * mapvote_item entry, exactly as a click on it in the menu (same vote time,
 * wait and majority). */
void chat_botvote(void *gs, int player, const char *name, bool off, Reply &r)
{
    if (!gs) return;
    g_gs = gs;
    if (!g_hooks_ok) { r.add("Bot votes are off on this server."); return; }
    Menu m = menu();
    int k = -1;
    char label[64] = "";
    {
        std::lock_guard<std::mutex> lk(g_mu);
        for (int i = 0; g_enabled && i < m.n && i < g_nitems && k < 0; ++i) {
            const char *a = g_items[i].action;
            bool is_off = !strcmp(a, "@bots_off") || !strcmp(a, "@bots_soft_off");
            bool is_on  = !strcmp(a, "@bots_on");
            if (off ? is_off : is_on) { k = i; snprintf(label, sizeof label, "%s", g_items[i].label); }
        }
    }
    if (k < 0) { r.add("There is no \"bots %s\" vote on this server.", off ? "off" : "on"); return; }
    if (bot_vote_blocked()) { r.add("Bot votes are only for co-op maps."); return; }
    int idx = m.shown + k;

    VoteNow v = vote_now(gs);
    if (v.running) {
        if (v.idx == idx) {
            cast(gs, player, idx);
            r.add("You voted yes for \"%.40s\"", label);
            return;
        }
        char what[96];
        describe(m, v, what, sizeof what);
        r.add("A vote is running: %.40s, %d s left", what, v.secs);
        r.add("Wait for it to end, then try again. !showmv");
        return;
    }
    if (off && !g_bots_on && !g_draining) { r.add("Bots are already off."); return; }
    if (off && g_draining)                { r.add("Bots are already leaving."); return; }
    if (!off && g_bots_on)                { r.add("Bots are already on."); return; }

    if (cast(gs, player, idx) && vote_now(gs).running && vote_now(gs).idx == idx) {
        gprintf("[mapvote] chat: %s started the vote \"%s\"\n", name, label);
        const char *who = starter_name(name);
        if (who) broadcast("%.20s started a vote: %.40s", who, label);
        else     broadcast("Vote started: %.40s", label);
        broadcast("Vote yes: !bots%s or in the vote menu", off ? "off" : "on");
    }
    /* a refusal (wait time ...) was already sent to the player */
}

void chat_showmv(void *gs, Reply &r)
{
    if (!gs) return;
    g_gs = gs;
    Menu m = menu();
    VoteNow v = vote_now(gs);
    if (!v.running) {
        r.add("No map vote is running.");
        r.add("Start one: !mapvote <nr> or <name> [mode] [mod]");
        return;
    }
    char what[96];
    describe(m, v, what, sizeof what);
    if (m.dummy >= 0 && v.idx == m.dummy) {
        r.add("Chat map vote: %.50s", what);
        if (starter_name(g_chat_by)) r.add("by %.20s, %d s left. Vote yes: !mapvote", g_chat_by, v.secs);
        else                         r.add("%d s left. Vote yes: !mapvote", v.secs);
    } else {
        r.add("Vote: %.50s", what);
        r.add("%d s left", v.secs);
    }
}

// ---------------------------------------------------------------------------
// Console API (admin.mapVoteNextMap / admin.bots, see serverconsole.cpp)
// ---------------------------------------------------------------------------
bool nextmap_mode() { std::lock_guard<std::mutex> lk(g_mu); return g_nextmap; }

/* Console: live value only, bf42patch.conf is not written (see ConsoleOverride). */
void set_nextmap_mode(bool on)
{
    int conf;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_nextmap = on;
        ovr_store(g_ovr_nextmap, on ? 1 : 0, g_conf_nextmap);
        conf = g_conf_nextmap;
    }
    gprintf("[mapvote] won map vote: %s (console; bf42patch.conf keeps mapvote_nextmap = %s, used again after a server restart)\n",
            on ? "sets the NEXT map (round continues)" : "changes the map now", conf ? "true" : "false");
}

bool bots_on() { return g_bots_on; }

void set_bots(bool on) { set_bots_live(on); }

void set_bots_soft() { set_bots_soft_off(); }

bool bots_leaving() { return g_draining; }

bool humans_balance() { return g_balance_humans; }

int soft_off_timeout() { std::lock_guard<std::mutex> lk(g_mu); return g_soft_timeout; }

void set_soft_off_timeout(int secs)
{
    if (secs < 0) secs = 0;
    int conf;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_soft_timeout = secs;
        ovr_store(g_ovr_soft, secs, g_conf_soft);
        conf = g_conf_soft;
    }
    gprintf("[mapvote] soft bots off time limit: %d s%s (console; bf42patch.conf keeps bots_soft_off_timeout = %d, used again after a server restart)\n",
            secs, secs ? "" : " (never)", conf);
}

} // namespace mapvote
