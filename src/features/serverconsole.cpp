/*
 * bf42patch — SERVER CONSOLE COMMANDS  (definitions)
 *
 * The commands themselves, the same on Linux and Windows. Each is a Command
 * (console_command.h); the platform's console bridge (linux/ or
 * windows/console_bridge.cpp) registers them with the game's console. See
 * serverconsole.h for how to add a command.
 */

#include "serverconsole.h"
#include "console_command.h"
#include "config.h"              // gprintf, gfprintf
#include "chat.h"                // chat::send_to_player, debug commands
#include "platform_features.h"   // BF_HAVE_*
#if BF_HAVE_MAPVOTE
#include "mapvote.h"             // admin.mapVoteNextMap, admin.bots
#endif
#if BF_HAVE_FLAGFIX
#include "flagfix.h"             // admin.flagReturnTime
#endif
#if BF_HAVE_CTFFIX && defined(_WIN32)
#include "ctffix.h"              // game.assaultTeam
#endif

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace serverconsole {

/* ═══════════════════════════ Commands ═══════════════════════════════════ */

/* patch.privatemessage <playerId> <message> */
struct PrivateMessage : Command {
    /* max 10 args so the message can be several words without quoting;
     * everything from arg 1 onwards is joined back together. */
    PrivateMessage() : Command("patch", "privatemessage", 2, 10) {
        set_arg_desc(0, "int");        /* player id */
        set_arg_desc(1, "string");     /* message   */
    }
    void run(int argc) override {
        if (argc < 2) {
            ::gprintf("[serverconsole] usage: patch.privatemessage <id> <message>\n");
            return;
        }
        int id = 0;
        if (!arg_int(0, &id)) {
            /* Previously atoi() turned junk into 0 and quietly PM'd player 0. */
            ::gprintf("[serverconsole] patch.privatemessage: '%s' is not a player id\n"
                      "                usage: patch.privatemessage <id> <message>\n",
                      arg_str(0));
            return;
        }
        if (id < 0 || id > 255) {
            ::gprintf("[serverconsole] patch.privatemessage: player id %d out of range (0-255)\n", id);
            return;
        }
        char msg[256];
        arg_tail(1, msg, sizeof msg);
        if (!msg[0]) { ::gprintf("[serverconsole] patch.privatemessage: empty message\n"); return; }

        chat::send_to_player(id, msg);
        ::gprintf("[serverconsole] patch.privatemessage %d '%s'\n", id, msg);
    }
};

/* "1/0", "true/false", "on/off" (any case) -> 1/0; anything else -> -1 */
static int parse_onoff(const char *s)
{
    char w[8] = {0};
    for (int i = 0; i < 7 && s[i]; ++i) w[i] = static_cast<char>(tolower(static_cast<unsigned char>(s[i])));
    if (!strcmp(w, "1") || !strcmp(w, "true") || !strcmp(w, "on"))   return 1;
    if (!strcmp(w, "0") || !strcmp(w, "false") || !strcmp(w, "off")) return 0;
    return -1;
}

#if BF_HAVE_MAPVOTE
/* admin.mapVoteNextMap [0|1] — 1: a won map vote sets the next map (the round
 * continues); 0: it changes the map at once (stock). No argument: show it.
 * Lasts until the server restarts (also over map changes); bf42patch.conf
 * (mapvote_nextmap) is not changed, it stays the default. */
struct MapVoteNextMap : Command {
    MapVoteNextMap() : Command("admin", "mapVoteNextMap", 0, 1) { set_arg_desc(0, "bool"); }
    void run(int argc) override {
        if (argc >= 1) {
            int v = parse_onoff(arg_str(0));
            if (v < 0) { ::gprintf("[serverconsole] usage: admin.mapVoteNextMap [0|1]\n"); return; }
            mapvote::set_nextmap_mode(v != 0);
        }
        ::gprintf("[serverconsole] admin.mapVoteNextMap = %d (%s)\n", mapvote::nextmap_mode() ? 1 : 0,
                  mapvote::nextmap_mode() ? "won map vote sets the next map" : "won map vote changes the map now");
    }
};

#endif

/* admin.debugCommands [0|1] — the debug chat commands (!pingcom !addping
 * !latency !hz !timers !min !max) on/off. No argument: show it. Lasts until the
 * server restarts (also over map changes); bf42patch.conf is not written. */
struct DebugCommands : Command {
    DebugCommands() : Command("admin", "debugCommands", 0, 1) { set_arg_desc(0, "bool"); }
    void run(int argc) override {
        if (argc >= 1) {
            int v = parse_onoff(arg_str(0));
            if (v < 0) { ::gprintf("[serverconsole] usage: admin.debugCommands [0|1]\n"); return; }
            ::chat::set_debug_commands_console(v != 0);
        }
        ::gprintf("[serverconsole] admin.debugCommands = %d\n", ::chat::debug_commands() ? 1 : 0);
    }
};

#if BF_HAVE_MAPVOTE
/* admin.bots [0|1] — switch bots off/on right now, no map reload. No argument:
 * show it. Remembered for the next maps (bf42patch_bots.state). */
struct Bots : Command {
    Bots() : Command("admin", "bots", 0, 1) { set_arg_desc(0, "bool"); }
    void run(int argc) override {
        if (argc >= 1) {
            int v = parse_onoff(arg_str(0));
            if (v < 0) { ::gprintf("[serverconsole] usage: admin.bots [0|1]\n"); return; }
            mapvote::set_bots(v != 0);
        }
        ::gprintf("[serverconsole] admin.bots = %d\n", mapvote::bots_on() ? 1 : 0);
    }
};

/* admin.botsSoftOff — bots off without killing them: no new bots or respawns,
 * each bot leaves the game when it dies (dead / unspawned ones right away).
 * admin.bots 1 brings them back, admin.bots 0 removes the rest at once. */
struct BotsSoftOff : Command {
    BotsSoftOff() : Command("admin", "botsSoftOff", 0, 0) {}
    void run(int) override {
        mapvote::set_bots_soft();
        ::gprintf("[serverconsole] admin.botsSoftOff: %s\n",
                  mapvote::bots_leaving() ? "bots leave when they die" : "no bots left");
    }
};

/* admin.botsSoftOffTimeout [seconds] — how long a soft off (admin.botsSoftOff,
 * @bots_soft_off) waits for bots to die; then the bots still playing are removed
 * at once. 0 = no limit, bots only leave when they die. No argument: show it.
 * Lasts until the server restarts (also over map changes); bf42patch.conf
 * (bots_soft_off_timeout) is not changed, it stays the default. */
struct BotsSoftOffTimeout : Command {
    BotsSoftOffTimeout() : Command("admin", "botsSoftOffTimeout", 0, 1) { set_arg_desc(0, "int"); }
    void run(int argc) override {
        if (argc >= 1) {
            const char *s = arg_str(0);
            char *end = nullptr;
            long v = strtol(s, &end, 10);
            if (!*s || (end && *end) || v < 0 || v > 86400) {
                ::gprintf("[serverconsole] usage: admin.botsSoftOffTimeout [seconds]  (0 = no limit)\n");
                return;
            }
            mapvote::set_soft_off_timeout(int(v));
        }
        int t = mapvote::soft_off_timeout();
        if (t) ::gprintf("[serverconsole] admin.botsSoftOffTimeout = %d (soft off removes the rest after %d s)\n", t, t);
        else   ::gprintf("[serverconsole] admin.botsSoftOffTimeout = 0 (no limit)\n");
    }
};

#endif

#if BF_HAVE_FLAGFIX
/* admin.flagReturnTime [seconds] — how long a dropped CTF flag lies on the ground
 * before it goes home. In a map's init.con it lasts for that map only; in a mod's
 * startup scripts (before the first map) for every map. 0 = the mod's own value,
 * -1 = clear (back to bf42patch.conf flag_return_time). No argument: show it.
 * bf42patch.conf is not changed. */
struct FlagReturnTime : Command {
    FlagReturnTime() : Command("admin", "flagReturnTime", 0, 1) { set_arg_desc(0, "int"); }
    void run(int argc) override {
        if (!flagfix::timer_active()) { ::gprintf("[serverconsole] admin.flagReturnTime: not available (hook not installed)\n"); return; }
        if (argc >= 1) {
            const char *s = arg_str(0);
            char *end = nullptr;
            long v = strtol(s, &end, 10);
            if (!*s || (end && *end) || v < -1 || v > 3600) {
                ::gprintf("[serverconsole] usage: admin.flagReturnTime [seconds]  (0 = mod value, -1 = conf value)\n");
                return;
            }
            flagfix::set_return_time(float(v));
        }
        float t = flagfix::return_time();
        if (t > 0) ::gprintf("[serverconsole] admin.flagReturnTime = %.0f s\n", t);
        else       ::gprintf("[serverconsole] admin.flagReturnTime = 0 (the mod's own value)\n");
    }
};
#endif

#if BF_HAVE_CTFFIX && defined(_WIN32)
/* game.assaultTeam <1|2> — the attacking team on an assault map (map scripts set it:
 * `game.assaultTeam 2` on Omaha Beach). The Linux server has this command; the Windows
 * exe does not, so without it the defenders never win on the time limit. 0 = none.
 * No argument: show it. */
struct AssaultTeam : Command {
    AssaultTeam() : Command("game", "assaultTeam", 0, 1) { set_arg_desc(0, "int"); }
    void run(int argc) override {
        if (argc >= 1) {
            int t = -1;
            if (!arg_int(0, &t) || t < 0 || t > 2) {
                ::gprintf("[serverconsole] usage: game.assaultTeam <1|2>  (0 = no attacking team)\n");
                return;
            }
            if (!ctffix::set_assault_team(t)) {
                ::gprintf("[serverconsole] game.assaultTeam: off (assault_team_fix_enabled = false)\n");
                return;
            }
        }
        ::gprintf("[serverconsole] game.assaultTeam = %d\n", ctffix::assault_team());
    }
};
#endif

/* ── registry: add new commands here ──────────────────────────────────────
 * Function-local statics: constructed on the first call (inside init()), so
 * they never depend on the order of static initialisation. */
static Command *const *commands(int *count)
{
    static PrivateMessage s_privatemessage;
    static DebugCommands  s_debugcommands;
#if BF_HAVE_MAPVOTE
    static MapVoteNextMap s_mapvotenextmap;
    static Bots           s_bots;
    static BotsSoftOff    s_botssoftoff;
    static BotsSoftOffTimeout s_botssoftofftimeout;
#endif
#if BF_HAVE_FLAGFIX
    static FlagReturnTime s_flagreturntime;
#endif
#if BF_HAVE_CTFFIX && defined(_WIN32)
    static AssaultTeam    s_assaultteam;
#endif

    static Command *const table[] = {
        &s_privatemessage,
        &s_debugcommands,
#if BF_HAVE_MAPVOTE
        &s_mapvotenextmap,
        &s_bots,
        &s_botssoftoff,
        &s_botssoftofftimeout,
#endif
#if BF_HAVE_FLAGFIX
        &s_flagreturntime,
#endif
#if BF_HAVE_CTFFIX && defined(_WIN32)
        &s_assaultteam,
#endif
    };
    *count = int(sizeof(table) / sizeof(table[0]));
    return table;
}

void init()
{
    int count = 0;
    Command *const *cmds = commands(&count);
    int n = console_bridge::install(cmds, count);
    if (n > 0) ::gprintf("[serverconsole] registered %d console command(s)\n", n);
}

} // namespace serverconsole
