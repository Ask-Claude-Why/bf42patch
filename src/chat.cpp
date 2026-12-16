/*
 * bf42patch — CHAT PATCH  +  SERVER FRAME HOOK  (definitions)
 *
 * The frame hook (namespace gamestart, updateGameLogic) is in this file too
 * because it keeps chat::g_server fresh. Other files reach chat through chat.h.
 */

#include "chat.h"
#include "addresses.h"
#include "config.h"       // g_conf_path_shared, gprintf, gfprintf
#include "util.h"         // set_prot, iprefix, parse_float_strict
#include "playerinfo.h"   // playerinfo::lookup
#include "timer.h"        // timer::g_anim_min/max, set_min, set_max  (!min/!max/!timers)
#include "latency.h"      // latency::report_*                        (!pingcom)
#include "spectator.h"    // bf_patch::setAddPing/setLatency/getLatency (!addping/!latency)
#include "plusver.h"      // plusver::tick() — driven per-frame by hook_updateGameLogic
#include "maxplayers.h"   // maxplayers::tick(gs)
#include "crashlog.h"     // crashlog::ensure()
#include "version.h"      // BF42PATCH_VERSION (!info)
#include "netfix.h"       // netfix::vehicle_hz, set_player_vehicle_hz      (!hz)
#include "mapvote.h"      // mapvote::chat_mapvote / chat_showmv           (!mapvote / !showmv)

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>   // strtol, getenv, setenv
#include <atomic>    // g_debug_cmds
#include <cstring>
#include <mutex>        // g_rules_mtx (!rules)
#include <ctime>        // !rules cooldown
#include <string>
#include <vector>
#include <sys/mman.h>     // mprotect, PROT_*

namespace chat {



using fn_t = void (*)(void *gameserver, int *param_1);

static uint8_t g_trampoline[16];
static fn_t    g_orig    = nullptr;
static bool    g_in_reply = false;

/* Live game-server pointer, captured on the main game thread (from
 * handleChatMessage and updateGameLogic) so OTHER subsystems — e.g. the
 * follow-bots spectator toggle — can broadcast a server chat line without
 * having an incoming packet in hand. Read on the same thread. */
volatile void *g_server = nullptr;

/* ── Debug commands (!pingcom !addping !latency !hz !timers !min !max) ──
 * Off by default (debug_commands_enabled = false): the text then goes through
 * as normal chat. admin.debugCommands 0/1 changes it live; like the other
 * console values it is kept in an environment variable over the re-exec the
 * server does on every map change, and bf42patch.conf is not written. If the
 * conf line itself changes later, the conf wins. */
static std::atomic<bool> g_debug_cmds{false};
static const char *const kDebugEnv = "BF42PATCH_CONSOLE_DEBUG_COMMANDS";
static bool g_dbg_conf = false;

void set_debug_commands_conf(bool on)
{
    static bool s_first = true;
    g_dbg_conf = on;
    bool use = on;
    const char *e = getenv(kDebugEnv);
    int v, c;
    if (e && sscanf(e, "%d,%d", &v, &c) == 2) {
        if (c == (on ? 1 : 0)) use = v != 0;                  // console value, conf unchanged
        else { unsetenv(kDebugEnv); ::gprintf("[chat] debug_commands_enabled changed in bf42patch.conf: the console value is dropped\n"); }
    }
    if (use != g_debug_cmds.load() || s_first)
        ::gprintf("[chat] debug commands (!pingcom !addping !latency !hz !timers !min !max): %s\n", use ? "ON" : "off");
    s_first = false;
    g_debug_cmds.store(use);
}

void set_debug_commands_console(bool on)
{
    g_debug_cmds.store(on);
    if (on == g_dbg_conf) unsetenv(kDebugEnv);
    else {
        char buf[16];
        snprintf(buf, sizeof buf, "%d,%d", on ? 1 : 0, g_dbg_conf ? 1 : 0);
        setenv(kDebugEnv, buf, 1);
    }
}

bool debug_commands() { return g_debug_cmds.load(); }

/* The argument after command word `cmd` (spaces/tabs skipped), or nullptr
 * when the text is not that command: the word must end there ("!min0.1" and
 * "!minute" are not !min). is_debug_command and the handlers both use it, so
 * whatever a handler accepts is also blocked while debug commands are off. */
static const char *cmd_arg(const char *lower, const char *cmd)
{
    size_t n = strlen(cmd);
    if (strncmp(lower, cmd, n) != 0) return nullptr;
    char c = lower[n];
    if (c != '\0' && c != ' ' && c != '\t') return nullptr;
    return iprefix(lower, cmd);
}

/* first word of the lowercased chat text is a debug command */
static bool is_debug_command(const char *lower)
{
    static const char *const cmds[] = { "!pingcom", "!addping", "!latency", "!hz", "!timers", "!min", "!max" };
    for (const char *c : cmds)
        if (cmd_arg(lower, c)) return true;
    return false;
}

/* ── Config-driven private command list ─────────────────────────────
 * Commands listed here have their INPUT TEXT suppressed (not broadcast)
 * and are not EventLogged. Max 32 prefixes, each up to 31 chars.
 * Parsed from `private_commands` in bf42patch.conf.
 * Built-in private commands (!info, !com, !rules, !comsettings, !pingcom, !addping, !latency, !hz) are
 * handled directly above and do NOT need to be in this list. */
static constexpr int MAX_PRIV_CMDS = 32;
static char  g_priv_cmds[MAX_PRIV_CMDS][32];
static int   g_priv_cmd_count = 0;

void load_private_commands(const char *csv)
{
    g_priv_cmd_count = 0;
    if (!csv || !*csv) return;
    const char *p = csv;
    while (*p && g_priv_cmd_count < MAX_PRIV_CMDS) {
        while (*p == ' ' || *p == ',') ++p;
        if (!*p) break;
        const char *end = p;
        while (*end && *end != ',' && *end != ' ') ++end;
        size_t len = static_cast<size_t>(end - p);
        if (len > 0 && len < sizeof(g_priv_cmds[0])) {
            std::memcpy(g_priv_cmds[g_priv_cmd_count], p, len);
            g_priv_cmds[g_priv_cmd_count][len] = '\0';
            /* Lowercase for case-insensitive matching. */
            for (size_t i = 0; i < len; ++i)
                g_priv_cmds[g_priv_cmd_count][i] = static_cast<char>(
                    tolower(static_cast<unsigned char>(g_priv_cmds[g_priv_cmd_count][i])));
            ++g_priv_cmd_count;
        }
        p = end;
    }
    ::gprintf("[chat] private_commands: %d entries loaded\n", g_priv_cmd_count);
}

/* ── !rules text (rules_line keys in bf42patch.conf) ────────────────
 * Set by the config reader (watcher thread, hot reload), read by the chat
 * hook (main thread): copied under a mutex. */
static constexpr size_t MAX_RULES = 16;
static std::mutex               g_rules_mtx;
static std::vector<std::string> g_rules;

void set_rules(const std::vector<std::string> &lines)
{
    std::vector<std::string> v(lines.begin(),
                               lines.begin() + (lines.size() < MAX_RULES ? lines.size() : MAX_RULES));
    bool changed;
    {
        std::lock_guard<std::mutex> lk(g_rules_mtx);
        changed = v != g_rules;
        g_rules.swap(v);
    }
    if (changed) ::gprintf("[chat] !rules: %u line(s)\n", static_cast<unsigned>(lines.size() < MAX_RULES ? lines.size() : MAX_RULES));
    if (lines.size() > MAX_RULES)
        ::gfprintf(stderr, "[chat] !rules: only the first %u rules_line entries are used\n",
                   static_cast<unsigned>(MAX_RULES));
}

/* Split one rule into chat lines of at most `width` chars, at spaces where possible. */
static void wrap_line(const std::string &s, size_t width, std::vector<std::string> &out)
{
    size_t i = 0;
    while (i < s.size()) {
        while (i < s.size() && s[i] == ' ') ++i;
        if (i >= s.size()) break;
        size_t n = s.size() - i;
        if (n > width) {
            n = width;
            size_t sp = s.rfind(' ', i + width);
            if (sp != std::string::npos && sp > i + width / 2) n = sp - i;
        }
        out.push_back(s.substr(i, n));
        i += n;
    }
}

/* Check if lowercased text starts with any configured private prefix. */
static bool is_private_command(const char *lower)
{
    for (int i = 0; i < g_priv_cmd_count; ++i) {
        size_t len = std::strlen(g_priv_cmds[i]);
        if (std::strncmp(lower, g_priv_cmds[i], len) == 0) {
            /* Match full token: either end of string, or next char is space. */
            char next = lower[len];
            if (next == '\0' || next == ' ') return true;
        }
    }
    return false;
}

/* Broadcast a grey server message (clientId = -1) to everyone, built from
 * scratch. No-op until the server pointer has been captured. Mirrors the
 * hand-built packet the game-start announce already sends. */
bool can_broadcast() { return g_orig && g_server; }

void broadcast_server(const char *text)
{
    if (!g_orig || !g_server) return;

    struct ChatPkt {
        int32_t channel;   /* +0x00  1 = global               */
        char    text[68];  /* +0x04  message text              */
        int32_t textlen;   /* +0x48  length                    */
        int32_t clientId;  /* +0x4c  -1 = no sender            */
        uint8_t srvflag;   /* +0x50  1 = server message (grey) */
        uint8_t tail[15];  /* +0x51  zero                      */
    } pkt;
    memset(&pkt, 0, sizeof(pkt));
    pkt.channel  = 1;
    pkt.clientId = -1;
    pkt.srvflag  = 1;   /* server-message flag: routes to the server queue and
                         * makes clients render grey WITHOUT a sender lookup, so
                         * bots in the player list can't be mis-attributed. */
    pkt.textlen  = static_cast<int32_t>(strnlen(text, 63));
    memcpy(pkt.text, text, static_cast<size_t>(pkt.textlen) + 1);

    g_orig(const_cast<void *>(g_server), reinterpret_cast<int *>(&pkt));
}

/* ------------------------------------------------------------------ */
/* Hook installer                                                       */
/* ------------------------------------------------------------------ */

static bool install_hook(uintptr_t target, uintptr_t replacement)
{
    void *page = reinterpret_cast<void *>(target & ~0xFFFu);
    if (mprotect(page, 0x2000, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return false;

    /* Trampoline: [original 5 bytes] + jmp back to target+5 */
    memcpy(g_trampoline, reinterpret_cast<void *>(target), 5);
    g_trampoline[5] = 0xE9;
    uintptr_t tramp_addr = reinterpret_cast<uintptr_t>(g_trampoline);
    int32_t back = static_cast<int32_t>((target + 5) - (tramp_addr + 5 + 5));
    memcpy(g_trampoline + 6, &back, 4);
    mprotect(reinterpret_cast<void *>(tramp_addr & ~0xFFFu),
             0x1000, PROT_READ | PROT_WRITE | PROT_EXEC);

    /* Overwrite target with jmp → replacement */
    auto *p = reinterpret_cast<uint8_t *>(target);
    p[0] = 0xE9;
    int32_t fwd = static_cast<int32_t>(replacement - target - 5);
    memcpy(p + 1, &fwd, 4);

    g_orig = reinterpret_cast<fn_t>(g_trampoline);
    return true;
}

/* ------------------------------------------------------------------ */
/* Helpers for sending chat messages                                    */
/* ------------------------------------------------------------------ */

/* Broadcast to global channel, keeping the original sender's clientId
 * so the player's name appears in front of the message. */
static void sayall_as_player(void *gs, int *orig, const char *text)
{
    uint8_t reply[0x60];
    memcpy(reply, orig, 0x60);

    int len = static_cast<int>(strnlen(text, 63));
    *reinterpret_cast<int32_t *>(reply + 0x00) = 1;   // channel = global
    memset(reply + 0x04, 0, 0x44);
    memcpy(reply + 0x04, text, static_cast<size_t>(len) + 1);
    *reinterpret_cast<int32_t *>(reply + 0x48) = len;
    // clientId at +0x4c untouched → player name shows

    g_in_reply = true;
    g_orig(gs, reinterpret_cast<int *>(reply));
    g_in_reply = false;
}

/* Broadcast a grey server message (clientId = -1, no player name).
 * Non-static: also called from gamestart:: namespace. */
void sayall_as_server(void *gs, int *orig, const char *text)
{
    uint8_t reply[0x60];
    memset(reply, 0, sizeof(reply));

    int len = static_cast<int>(strnlen(text, 63));
    *reinterpret_cast<int32_t *>(reply + 0x00) = 1;    // channel = global
    memcpy(reply + 0x04, text, static_cast<size_t>(len) + 1);
    *reinterpret_cast<int32_t *>(reply + 0x48) = len;
    *reinterpret_cast<int32_t *>(reply + 0x4c) = -1;   // no sender

    /* Copy the original tail (valid engine ChatMessage data), then force the
     * "server message" flag at +0x50. That flag routes the line to the server
     * queue and makes every client render it grey WITHOUT a sender lookup;
     * without it, clients resolve sender -1 against their player list and
     * mis-attribute the line to a bot when bots fill the slots. */
    memcpy(reply + 0x50,
           reinterpret_cast<uint8_t *>(orig) + 0x50,
           0x60 - 0x50);
    reply[0x50] = 1;   // server-message flag (grey, no sender lookup)

    g_in_reply = true;
    g_orig(gs, reinterpret_cast<int *>(reply));
    g_in_reply = false;
}

/* ------------------------------------------------------------------ */
/* Per-player messaging                                                */
/* ------------------------------------------------------------------ */

/* Engine addresses for per-connection chat delivery:
 *   getClient        @ 0x08134250  — looks up ClientConnection* by player id
 *   addStringMsg     @ 0x0815d280  — queues a chat line to ONE connection
 *
 * Layout (confirmed from Ghidra decompilation of handleChatMessage):
 *   ClientConnection + 0x2c  → StringManager* (per-connection outbox)
 *   addStringMsg(stringMgr, &text, channel, senderId, srvFlag, flag2)
 *     text is an old-GCC-ABI std::string const& (pointer to a char* backed
 *     by a { length, capacity, refcount } header 12 bytes before the data).
 *     channel 1 = global, senderId -1 = server, srvFlag 1 = grey line.     */


/* thiscall on 32-bit Linux = cdecl with `this` as first stack arg */
using getClient_fn     = void *(*)(void *gameServer, uint8_t playerId);
using addStringMsg_fn  = int   (*)(void *stringMgr, void *str,
                                   int channel, int senderId,
                                   char srvFlag, char flag2);

static const auto engineGetClient    = reinterpret_cast<getClient_fn>(bfaddr::chat::getClient);
static const auto engineAddStringMsg = reinterpret_cast<addStringMsg_fn>(bfaddr::chat::addStringMsg);

/* Build a stack-local old-GCC-ABI std::string (COW representation).
 * The binary's addStringMsg only reads the data via strncpy, so a
 * static refcount is fine — no deallocation will ever fire. */
struct OldAbiString {
    uint32_t length;
    uint32_t capacity;
    int32_t  refcount;          /* high value → never freed */
    char     data[68];          /* room for 63-char chat line + NUL */

    void set(const char *text) {
        size_t n = strnlen(text, 63);
        length   = static_cast<uint32_t>(n);
        capacity = sizeof(data) - 1;
        refcount = 0x7FFFFFFF;
        std::memcpy(data, text, n);
        data[n] = '\0';
    }
    void set_long(const char *text, size_t maxlen) {
        size_t n = strnlen(text, maxlen < sizeof(data) ? maxlen : sizeof(data) - 1);
        length   = static_cast<uint32_t>(n);
        capacity = sizeof(data) - 1;
        refcount = 0x7FFFFFFF;
        std::memcpy(data, text, n);
        data[n] = '\0';
    }
};

/* ── EventLogger + console engine bindings ──────────────────────────
 * Addresses from Ghidra; all __thiscall on Linux = cdecl with this first.
 * String parameters are old-GCC-ABI std::string const& (pointer to a
 * char* backed by {length, capacity, refcount} header). */


using beginEvent_fn   = void (*)(void *el, void *name, void *player);
using addParamStr_fn  = void (*)(void *el, void *key,  void *val);
using addParamInt_fn  = void (*)(void *el, void *key,  uint32_t val);
using endEvent_fn     = void (*)(void *el);
using consolePrint_fn = void (*)(void *console, void *str);

static const auto engineBeginEvent  = reinterpret_cast<beginEvent_fn>(bfaddr::chat::beginEvent);
static const auto engineAddParamStr = reinterpret_cast<addParamStr_fn>(bfaddr::chat::addParamStr);
static const auto engineAddParamInt = reinterpret_cast<addParamInt_fn>(bfaddr::chat::addParamInt);
static const auto engineEndEvent    = reinterpret_cast<endEvent_fn>(bfaddr::chat::endEvent);

/* Get the IPlayer* from a ClientConnection (byte offset +4). */
static void *conn_get_player(void *conn)
{
    return conn ? *reinterpret_cast<void **>(reinterpret_cast<uintptr_t>(conn) + 4)
                : nullptr;
}

/* Get the EventLogger* (may be null if logging is off). */
static void *get_event_logger()
{
    void *setup = *reinterpret_cast<void **>(bfaddr::chat::setup);
    if (!setup) return nullptr;
    return *reinterpret_cast<void **>(reinterpret_cast<uintptr_t>(setup) + 0x410);
}

/* Log a chat event to the EventLogger (the same XML stream that the
 * engine writes for normal chat — servermanager / remote admin read it).
 *   eventName = "chat" for player commands, "server_chat" for replies.
 *   player    = IPlayer* of the sender (or null for server messages).
 *   text      = the chat text.
 *   team      = team id (0xFFFFFFFF for global / server). */
static void engine_log_event(const char *eventName, void *player,
                             const char *text, uint32_t team)
{
    void *el = get_event_logger();
    if (!el) return;

    OldAbiString sName, sTeam, sText, sVal;
    sName.set(eventName);
    sTeam.set("team");
    sText.set("text");
    sVal.set_long(text, 63);

    char *pName = sName.data;
    char *pTeam = sTeam.data;
    char *pText = sText.data;
    char *pVal  = sVal.data;

    engineBeginEvent(el, &pName, player);
    engineAddParamInt(el, &pTeam, team);
    engineAddParamStr(el, &pText, &pVal);
    engineEndEvent(el);
}

/* Print a line to the engine's main console (visible in RCON / remote
 * admin). Uses mainConsole->vtable[4] which is the print function. */
static void engine_console_print(const char *text)
{
    void *console = *reinterpret_cast<void **>(bfaddr::chat::mainConsole);
    if (!console) return;
    void **vtable = *reinterpret_cast<void ***>(console);
    if (!vtable) return;

    OldAbiString s;
    s.set_long(text, 63);
    char *p = s.data;

    auto fn = reinterpret_cast<consolePrint_fn>(vtable[4]); /* vtable+0x10 */
    fn(console, &p);
}

/* Combined: log a player's chat command to EventLogger + RCON console.
 * Called for private commands so servermanager still sees them. */
void log_chat(void *gs, int senderId, const char *text, bool is_private = true)
{
    void *conn   = engineGetClient(gs, static_cast<uint8_t>(senderId));
    void *player = conn ? conn_get_player(conn) : nullptr;

    void *el = get_event_logger();
    if (el) {
        OldAbiString sName, sTeam, sText, sVal, sPriv;
        sName.set("chat");
        sTeam.set("team");
        sText.set("text");
        sPriv.set("private");
        sVal.set_long(text, 63);

        char *pName = sName.data;
        char *pTeam = sTeam.data;
        char *pText = sText.data;
        char *pPriv = sPriv.data;
        char *pVal  = sVal.data;

        engineBeginEvent(el, &pName, player);
        engineAddParamInt(el, &pTeam, 0xFFFFFFFF);
        if (is_private) engineAddParamInt(el, &pPriv, 1);
        engineAddParamStr(el, &pText, &pVal);
        engineEndEvent(el);
    }

    char buf[96];
    const char *tag = is_private ? "PM" : "Global";
    std::snprintf(buf, sizeof(buf), "-- [%s] id=%d: %s\n", tag, senderId, text);
    engine_console_print(buf);
}

/* Log a server reply sent privately to one player. */
void log_server_reply(int targetId, const char *text)
{
    void *el = get_event_logger();
    if (el) {
        OldAbiString sName, sTeam, sText, sVal, sTarget;
        sName.set("server_chat");
        sTeam.set("team");
        sText.set("text");
        sTarget.set("target_id");
        sVal.set_long(text, 63);

        char *pName   = sName.data;
        char *pTeam   = sTeam.data;
        char *pText   = sText.data;
        char *pTarget = sTarget.data;
        char *pVal    = sVal.data;

        engineBeginEvent(el, &pName, nullptr);
        engineAddParamInt(el, &pTeam, 0xFFFFFFFF);
        engineAddParamInt(el, &pTarget, static_cast<uint32_t>(targetId));
        engineAddParamStr(el, &pText, &pVal);
        engineEndEvent(el);
    }

    char buf[96];
    std::snprintf(buf, sizeof(buf), "-- [PM->%d] Server: %s\n", targetId, text);
    engine_console_print(buf);
}

/* Log a server broadcast (visible to all players). */
void log_server_broadcast(const char *text)
{
    void *el = get_event_logger();
    if (el) {
        OldAbiString sName, sTeam, sText, sVal;
        sName.set("server_chat");
        sTeam.set("team");
        sText.set("text");
        sVal.set_long(text, 63);

        char *pName = sName.data;
        char *pTeam = sTeam.data;
        char *pText = sText.data;
        char *pVal  = sVal.data;

        engineBeginEvent(el, &pName, nullptr);
        engineAddParamInt(el, &pTeam, 0xFFFFFFFF);
        engineAddParamStr(el, &pText, &pVal);
        engineEndEvent(el);
    }

    char buf[96];
    std::snprintf(buf, sizeof(buf), "-- [All] Server: %s\n", text);
    engine_console_print(buf);
}

/* Send a grey server message to a SINGLE player, identified by their
 * chat-packet clientId.  Falls back to broadcast if the connection
 * cannot be resolved (player left, etc.). */
void say_to_player(void *gs, int * /*orig*/, int playerId, const char *text)
{
    /* 1. resolve player → ClientConnection */
    void *conn = engineGetClient(gs, static_cast<uint8_t>(playerId));
    if (!conn) {
        ::gprintf("[chat] say_to_player: no connection for id=%d\n", playerId);
        return;
    }

    /* 2. grab the per-connection StringManager */
    void *stringMgr = *reinterpret_cast<void **>(
        reinterpret_cast<uintptr_t>(conn) + 0x2c);
    if (!stringMgr) {
        ::gprintf("[chat] say_to_player: no StringManager for id=%d\n", playerId);
        return;
    }

    /* 3. build an old-ABI std::string on the stack */
    OldAbiString rep;
    rep.set(text);
    char *dataPtr = rep.data;          /* the "string object" IS this pointer */

    /* 4. queue the line to this single connection
     *    channel=1 (global), senderId=-1 (server), srvFlag=1 (grey)  */
    engineAddStringMsg(stringMgr, &dataPtr, 1, -1, '\x01', '\0');

    /* Log the server reply to EventLogger + RCON so servermanager sees it. */
    log_server_reply(playerId, text);

    ::gprintf("[chat] say_to_player(id=%d): \"%s\"\n", playerId, text);
}

/* Convenience wrapper for callers outside the chat hook (follow-bots,
 * plusver, etc.) that don't have a gs / orig in hand. Uses the captured
 * g_server pointer, just like broadcast_server(). */
void send_to_player(int playerId, const char *text)
{
    if (!g_server) return;
    say_to_player(const_cast<void *>(g_server), nullptr, playerId, text);
}

/* ------------------------------------------------------------------ */
/* Hook body                                                            */
/* ------------------------------------------------------------------ */

static void hook_handleChatMessage(void *gs, int *param_1)
{
    g_server = gs;   /* keep the server ptr fresh for broadcast_server() */

    /* Guard against re-entrant calls from our own sayall helpers. */
    if (g_in_reply) {
        g_orig(gs, param_1);
        return;
    }

    /* Raw text starts at param_1 + 4 bytes.
     * Limit read to 64 bytes so we can't be fed an unbounded string. */
    const char *text = reinterpret_cast<const char *>(param_1) + 4;
    const size_t raw_len = strnlen(text, 64);

    /* Copy into a local buffer and lowercase it for command matching.
     * We keep `text` (original case) for echo-back to the player. */
    char lower[65];
    memcpy(lower, text, raw_len);
    lower[raw_len] = '\0';
    for (size_t i = 0; i < raw_len; ++i)
        lower[i] = static_cast<char>(tolower(static_cast<unsigned char>(lower[i])));

    /* Sender's player id — used by private-reply commands below. */
    int senderId = *reinterpret_cast<int *>(
        reinterpret_cast<char *>(param_1) + 0x4c);

    /* Debug commands switched off: normal chat, as without the patch. */
    if (!g_debug_cmds.load() && is_debug_command(lower)) {
        g_orig(gs, param_1);
        return;
    }

    /* ── !info (private) ───────────────────────────────────────────── */
    if (strcmp(lower, "!info") == 0) {
        log_chat(gs, senderId, text);
        say_to_player(gs, param_1, senderId, BF42PATCH_NAME " " BF42PATCH_VERSION " -- active features:");
        say_to_player(gs, param_1, senderId, "spectator-cam: free-fly/follow + bot-toggle spectating");
        say_to_player(gs, param_1, senderId, "ping-comp: lag-compensated hits for vehicles");
        say_to_player(gs, param_1, senderId, g_debug_cmds.load() ? "WARNING: ping-comp changes dogfight gameplay (see !pingcom)"
                                                                 : "WARNING: ping-comp changes dogfight gameplay");
        say_to_player(gs, param_1, senderId, "choke: netcode tuning (tick rate, packet & other limits)");
        say_to_player(gs, param_1, senderId, "timer: collision-update randomizer");
        say_to_player(gs, param_1, senderId, "art-fix: artillery ghost fix for vehicles");
        say_to_player(gs, param_1, senderId, g_debug_cmds.load() ? "net-fix: Flettner freeze fix, faster Flettner updates (!hz)"
                                                                 : "net-fix: Flettner freeze fix, faster Flettner updates");
        say_to_player(gs, param_1, senderId, "commands: !info !com !rules !comsettings");
        if (g_debug_cmds.load())
            say_to_player(gs, param_1, senderId, "debug: !pingcom !addping !latency !hz !timers !min !max");
        say_to_player(gs, param_1, senderId, "map vote: !mapvote <nr or name>, !showmv, !mapvote help");
        say_to_player(gs, param_1, senderId, "bot vote: !botsoff, !botson");
        return;
    }

    /* ── !timers ────────────────────────────────────────────────────── */
    if (strcmp(lower, "!timers") == 0) {
        /* Let the engine handle the original message — this triggers the
         * native EventLogger + RCON console print.  sayall_as_player
         * upgrades team-chat to global so all players see the command. */
        sayall_as_player(gs, param_1, text);
        char msg_min[64], msg_max[64];
        snprintf(msg_min, sizeof(msg_min), "timer min: %.3f",
                 static_cast<double>(timer::g_anim_min));
        snprintf(msg_max, sizeof(msg_max), "timer max: %.3f",
                 static_cast<double>(timer::g_anim_max));
        sayall_as_server(gs, param_1, msg_min);
        log_server_broadcast(msg_min);
        sayall_as_server(gs, param_1, msg_max);
        log_server_broadcast(msg_max);
        return;
    }

    /* ── !min <float> ──────────────────────────────────────────────── */
    if (const char *arg = cmd_arg(lower, "!min")) {
        /* Show the command to all players first (so team-chat is upgraded
         * to global, matching the behaviour of other broadcast commands). */
        sayall_as_player(gs, param_1, text);

        float v;
        char  reply[64];
        if (!parse_float_strict(arg, &v)) {
            snprintf(reply, sizeof(reply), "Usage: !min <number>  (e.g. !min 0.30)");
        } else {
            const char *err = timer::set_min(v);
            if (err) {
                snprintf(reply, sizeof(reply), "!min error: %s", err);
            } else {
                snprintf(reply, sizeof(reply),
                         "timer min set to %.3f  (max=%.3f)",
                         static_cast<double>(timer::g_anim_min),
                         static_cast<double>(timer::g_anim_max));
                ::gfprintf(stderr, "[bf1942_patch] chat: min=%.3f\n",
                        static_cast<double>(v));
            }
        }
        sayall_as_server(gs, param_1, reply);
        log_server_broadcast(reply);
        return;
    }

    /* ── !max <float> ──────────────────────────────────────────────── */
    if (const char *arg = cmd_arg(lower, "!max")) {
        sayall_as_player(gs, param_1, text);

        float v;
        char  reply[64];
        if (!parse_float_strict(arg, &v)) {
            snprintf(reply, sizeof(reply), "Usage: !max <number>  (e.g. !max 1.50)");
        } else {
            const char *err = timer::set_max(v);
            if (err) {
                snprintf(reply, sizeof(reply), "!max error: %s", err);
            } else {
                snprintf(reply, sizeof(reply),
                         "timer max set to %.3f  (min=%.3f)",
                         static_cast<double>(timer::g_anim_max),
                         static_cast<double>(timer::g_anim_min));
                ::gfprintf(stderr, "[bf1942_patch] chat: max=%.3f\n",
                        static_cast<double>(v));
            }
        }
        sayall_as_server(gs, param_1, reply);
        log_server_broadcast(reply);
        return;
    }

    /* ── !pingcom (private) ────────────────── */
    if (strcmp(lower, "!pingcom") == 0) {
        log_chat(gs, senderId, text);
        char reply[64];
        snprintf(reply, sizeof(reply),
                 "ping-comp %s: max rewind %.0fms, added latency %.0fms",
                 ::latency::report_enabled() ? "ON" : "OFF",
                 static_cast<double>(::latency::report_max_rewind_s()    * 1000.0f),
                 static_cast<double>(::latency::report_added_latency_s() * 1000.0f));
        say_to_player(gs, param_1, senderId, reply);
        say_to_player(gs, param_1, senderId, "WARNING: changes dogfights: you aim at where planes are");
        say_to_player(gs, param_1, senderId, "on your screen, no lead for ping; you can be hit after a turn");
        return;
    }

    /* ── !comsettings (private) ─────────────────────────────────────────
     * The ping-comp settings, including the per-vehicle-type max rewind.
     * Several lines: at most once per 5 s per player. */
    if (strcmp(lower, "!comsettings") == 0) {
        log_chat(gs, senderId, text);
        {
            static double s_last_cs[256];
            double now = static_cast<double>(time(nullptr));
            if (senderId >= 0 && senderId < 256) {
                if (now - s_last_cs[senderId] < 5.0) return;
                s_last_cs[senderId] = now;
            }
        }
        char lines[16][64];
        int n = ::latency::report_settings(lines, 16);
        for (int i = 0; i < n; ++i) say_to_player(gs, param_1, senderId, lines[i]);
        return;
    }

    /* ── !com (private) ──────────────────────── */
    if (strcmp(lower, "!com") == 0) {
        log_chat(gs, senderId, text);
        say_to_player(gs, param_1, senderId, "commands: !info !com !rules !comsettings");
        if (g_debug_cmds.load())
            say_to_player(gs, param_1, senderId, "debug: !pingcom !addping !latency !hz !timers !min !max");
        say_to_player(gs, param_1, senderId, "map vote: !mapvote <nr or name>, !showmv, !mapvote help");
        say_to_player(gs, param_1, senderId, "bot vote: !botsoff, !botson");
        return;
    }

    /* ── !rules (private) ──────────────────────────────────────────────
     * The server rules from the rules_line keys in bf42patch.conf, sent to the
     * sender only (the command is not shown to the other players). A long
     * rule is split over several chat lines. */
    if (strncmp(lower, "!rules", 6) == 0 && (lower[6] == '\0' || lower[6] == ' ')) {
        log_chat(gs, senderId, text);
        /* One !rules can send 16+ lines: at most once per 5 s per player, so spamming it
         * cannot flood the connection / event queue. */
        {
            static double s_last_rules[256];
            double now = static_cast<double>(time(nullptr));
            if (senderId >= 0 && senderId < 256) {
                if (now - s_last_rules[senderId] < 5.0) return;
                s_last_rules[senderId] = now;
            }
        }
        std::vector<std::string> rules;
        {
            std::lock_guard<std::mutex> lk(g_rules_mtx);
            rules = g_rules;
        }
        if (rules.empty()) {
            say_to_player(gs, param_1, senderId, "No rules have been set on this server.");
            return;
        }
        std::vector<std::string> out;
        for (const auto &r : rules) wrap_line(r, 63, out);
        for (const auto &l : out) say_to_player(gs, param_1, senderId, l.c_str());
        return;
    }

    /* ── !mapvote [nr|name] / !showmv (private input) ─────────────────
     * A map vote from chat, for any map of the list (the vote menu can only
     * hold 256 entries). The vote itself is announced to everyone by mapvote;
     * the replies here go to the sender only. 2 s cooldown per player. */
    {
        bool mv = strncmp(lower, "!mapvote", 8) == 0 && (lower[8] == '\0' || lower[8] == ' ');
        bool sm = strcmp(lower, "!showmv") == 0;
        bool bo = strcmp(lower, "!botsoff") == 0, bn = strcmp(lower, "!botson") == 0;
        if (mv || sm || bo || bn) {
            log_chat(gs, senderId, text);
            if (senderId < 0 || senderId >= 256) return;   /* not from a player (server / bfsmd chat) */
            static double s_last_mv[256];
            double now = static_cast<double>(time(nullptr));
            if (senderId >= 0 && senderId < 256) {
                if (now - s_last_mv[senderId] < 2.0) return;
                s_last_mv[senderId] = now;
            }
            ::mapvote::Reply r;
            if (sm) {
                ::mapvote::chat_showmv(gs, r);
            } else if (bo || bn) {
                char name[36] = {0}, ip[24] = {0}, hash[48] = {0};
                if (!::playerinfo::lookup(senderId, name, sizeof name, ip, sizeof ip, hash, sizeof hash) || !name[0])
                    snprintf(name, sizeof name, "player %d", senderId);
                ::mapvote::chat_botvote(gs, senderId, name, bo, r);
            } else {
                char name[36] = {0}, ip[24] = {0}, hash[48] = {0};
                if (!::playerinfo::lookup(senderId, name, sizeof name, ip, sizeof ip, hash, sizeof hash) || !name[0])
                    snprintf(name, sizeof name, "player %d", senderId);
                ::mapvote::chat_mapvote(gs, senderId, name, lower + 8, r);
            }
            for (int i = 0; i < r.n; ++i) say_to_player(gs, param_1, senderId, r.line[i]);
            return;
        }
    }

    /* ── !addping <0-400> (private) ──────── */
    if (const char *arg = cmd_arg(lower, "!addping")) {
        log_chat(gs, senderId, text);
        char  reply[64];
        char *vend = nullptr;
        long  v    = std::strtol(arg, &vend, 10);
        if (vend == arg || v < 0 || v > 400) {
            say_to_player(gs, param_1, senderId, "Usage: !addping <0-400>  (extra ping ms)");
            return;
        }

        char name[36] = {0}, ip[24] = {0}, hash[48] = {0};
        if (!::playerinfo::lookup(senderId, name, sizeof name, ip, sizeof ip,
                                  hash, sizeof hash) || hash[0] == '\0') {
            say_to_player(gs, param_1, senderId, "!addping: couldn't identify you (no CD-key hash)");
            return;
        }

        ::bf_patch::setAddPing(hash, name, ip, static_cast<int>(v));
        snprintf(reply, sizeof(reply), "added ping set to %ld ms", v);
        say_to_player(gs, param_1, senderId, reply);
        ::gfprintf(stderr, "[bf42patch] addping: id=%d hash=%s ip=%s -> %ldms\n",
                   senderId, hash, ip, v);
        return;
    }

    /* ── !hz [on|off] (private) ────────────────────────────────────────
     * The higher update rate in listed vehicles (netfix_vehicle_hz, e.g. 30 Hz in the
     * Flettner) for this player. Default on. Persists by CD-key hash (player.txt vehhz=);
     * without a hash it lasts until the player reconnects. Takes effect at once. */
    if (const char *arg = cmd_arg(lower, "!hz")) {
        log_chat(gs, senderId, text);
        char a[16] = {0};                                   // argument without trailing blanks
        strncpy(a, arg, sizeof a - 1);
        for (size_t n = strlen(a); n && (a[n - 1] == ' ' || a[n - 1] == '\t' || a[n - 1] == '\r'); --n) a[n - 1] = '\0';
        arg = a;
        int hz = ::netfix::vehicle_hz();
        char reply[96];
        if (hz <= 0) {
            say_to_player(gs, param_1, senderId, "!hz: the vehicle update rate is off on this server");
            return;
        }
        bool on;
        if (*arg == '\0') {
            snprintf(reply, sizeof(reply), "%d Hz in helicopters: %s  (use !hz on / !hz off)", hz,
                     ::netfix::player_vehicle_hz(senderId) ? "ON" : "OFF");
            say_to_player(gs, param_1, senderId, reply);
            /* What the server sends this player right now, so the switch can be checked in a heli. */
            const char *veh = "";
            int now = ::netfix::player_current_hz(senderId, &veh);
            if (now > 0) {
                snprintf(reply, sizeof(reply), "you get %d Hz now%s%s", now,
                         veh[0] ? " in " : "", veh);
                say_to_player(gs, param_1, senderId, reply);
            }
            return;
        }
        if      (strcmp(arg, "on")  == 0 || strcmp(arg, "1") == 0) on = true;
        else if (strcmp(arg, "off") == 0 || strcmp(arg, "0") == 0) on = false;
        else {
            say_to_player(gs, param_1, senderId, "Usage: !hz on | !hz off  (faster updates in helicopters)");
            return;
        }
        char name[36] = {0}, ip[24] = {0}, hash[48] = {0};
        bool have = ::playerinfo::lookup(senderId, name, sizeof name, ip, sizeof ip,
                                         hash, sizeof hash) && hash[0] != '\0';
        if (have) ::bf_patch::setVehicleHz(hash, name, ip, on);
        ::netfix::set_player_vehicle_hz(senderId, on, !have);
        snprintf(reply, sizeof(reply), "%d Hz in helicopters %s%s", hz, on ? "ON" : "OFF",
                 have ? "" : " (until you reconnect)");
        say_to_player(gs, param_1, senderId, reply);
        return;
    }

    /* ── !latency <0-200> (private) ───────────────────────────────────
     * Set this player's OWN compensation latency (added on top of ping),
     * in milliseconds. This is the amount the server rewinds targets for
     * this player's shots. Default 100ms, max 200ms. Persists by CD-key. */
    if (const char *arg = cmd_arg(lower, "!latency")) {
        log_chat(gs, senderId, text);
        char  reply[80];

        /* No argument: report the player's current value. */
        while (*arg == ' ') ++arg;
        if (*arg == '\0') {
            char name[36] = {0}, ip[24] = {0}, hash[48] = {0};
            float cur = 0.100f;
            if (::playerinfo::lookup(senderId, name, sizeof name, ip, sizeof ip,
                                     hash, sizeof hash) && hash[0] != '\0')
                cur = ::bf_patch::getLatency(hash, 0.100f);
            snprintf(reply, sizeof(reply),
                     "your latency: %.0f ms (use !latency <0-200> to change)",
                     static_cast<double>(cur * 1000.0f));
            say_to_player(gs, param_1, senderId, reply);
            return;
        }

        char *vend = nullptr;
        long  v    = std::strtol(arg, &vend, 10);
        if (vend == arg || v < 0 || v > 200) {
            say_to_player(gs, param_1, senderId,
                          "Usage: !latency <0-200>  (added latency ms; default 100)");
            return;
        }

        char name[36] = {0}, ip[24] = {0}, hash[48] = {0};
        if (!::playerinfo::lookup(senderId, name, sizeof name, ip, sizeof ip,
                                  hash, sizeof hash) || hash[0] == '\0') {
            say_to_player(gs, param_1, senderId,
                          "!latency: couldn't identify you (no CD-key hash)");
            return;
        }

        float secs = static_cast<float>(v) / 1000.0f;
        ::bf_patch::setLatency(hash, name, ip, secs);
        snprintf(reply, sizeof(reply), "your latency set to %ld ms", v);
        say_to_player(gs, param_1, senderId, reply);
        ::gfprintf(stderr, "[bf42patch] latency: id=%d hash=%s ip=%s -> %ldms\n",
                   senderId, hash, ip, v);
        return;
    }

    /* ── Config-driven private commands ──────────────────────────────
     * If the message matches a prefix from private_commands in the conf,
     * suppress it: don't broadcast the player's text and don't EventLog.
     * The command text is echoed privately to the sender so they see
     * confirmation that it was received. */
    if (g_priv_cmd_count > 0 && is_private_command(lower)) {
        log_chat(gs, senderId, text);
        ::gprintf("[chat] private-suppressed: id=%d \"%s\"\n", senderId, text);
        return;
    }

    /* All other messages pass through unchanged. */
    g_orig(gs, param_1);
}

/* ------------------------------------------------------------------ */

void init()
{
    bool ok = install_hook(
        bfaddr::chat::handleChatMessage,
        reinterpret_cast<uintptr_t>(&hook_handleChatMessage));
    ::gfprintf(stderr, "[chatpatch] hook %s @ 0x%08x\n",
            ok ? "installed" : "FAILED",
            static_cast<unsigned>(bfaddr::chat::handleChatMessage));
}

} // namespace chat

/* ════════════════════════════════════════════════════════════════════
 * SERVER FRAME HOOK
 *
 * updateGameLogic (0x081505c0), plain cdecl (this is the first stack arg).
 * Runs every server frame after the original: keeps chat::g_server fresh
 * and drives plusver, maxplayers and crashlog.
 * ════════════════════════════════════════════════════════════════════ */

namespace gamestart {

/* updateGameLogic(void *thisptr, float dt) — both on stack */
using fn_update_t = void (*)(void *thisptr, float dt);
static uint8_t     g_tramp_update[16];
static fn_update_t g_orig_update = nullptr;

static void hook_updateGameLogic(void *thisptr, float dt)
{
    g_orig_update(thisptr, dt);   /* run original first */

    chat::g_server = thisptr;     /* keep the server ptr fresh for broadcasts */

    /* BF42 Plus: periodic out-of-date warnings + version persistence.
     * Runs every frame on the server main thread; internally throttled. */
    plusver::tick();

    /* max_players (maxplayers.cpp): keep the forced max players, whatever set it. */
    maxplayers::tick(thisptr);

    /* crash report handlers stay ours even if the engine installs its own later */
    crashlog::ensure(thisptr);

}

/* ── shared trampoline installer ───────────────────────────────── */

static bool install_trampoline(uintptr_t target, uint8_t *tramp,
                               void *hook_fn, void **orig_out)
{
    if (set_prot(reinterpret_cast<uintptr_t>(tramp), 16,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return false;

    memcpy(tramp, reinterpret_cast<void *>(target), 5);
    tramp[5] = 0xE9;
    int32_t back = static_cast<int32_t>(
        (target + 5) - (reinterpret_cast<uintptr_t>(tramp) + 5 + 5));
    memcpy(tramp + 6, &back, 4);
    *orig_out = tramp;

    if (set_prot(target, 5, PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return false;

    auto *p = reinterpret_cast<uint8_t *>(target);
    p[0] = 0xE9;
    int32_t fwd = static_cast<int32_t>(
        reinterpret_cast<uintptr_t>(hook_fn) - target - 5);
    memcpy(p + 1, &fwd, 4);
    return true;
}

void init()
{
    void *tmp;

    tmp = nullptr;
    bool ok = install_trampoline(bfaddr::gamestart::updateGameLogic,
                                   g_tramp_update,
                                   reinterpret_cast<void *>(&hook_updateGameLogic),
                                   &tmp);
    g_orig_update = reinterpret_cast<fn_update_t>(tmp);
    ::gfprintf(stderr, "[gamestart] update hook %s @ 0x%08x\n",
            ok ? "installed" : "FAILED",
            static_cast<unsigned>(bfaddr::gamestart::updateGameLogic));
}

} // namespace gamestart