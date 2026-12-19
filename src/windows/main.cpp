/*
 * bf42patch — WINDOWS ENTRY POINT (bf42patch.dll)
 *
 * Loaded into BF1942_w32ded.exe by the loader (winmm.dll, see loader/) from
 * preload.config, before the game's own startup code runs. Starts the
 * features that are built for Windows (see build-windows.sh).
 *
 * The conf is bf42patch.conf next to the exe (or BF42_CONF), so it does not
 * depend on the folder the server is started from.
 */

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "addresses.h"
#include "chat.h"           // chat::init, chat::reload, gamestart::init
#include "conf_watch.h"     // conf_watch::start
#include "config.h"         // g_conf_path_shared, resolve_conf_path, read_logging_flag, gprintf
#include "default_conf.h"   // ensure_default_config
#include "hook.h"           // hook::install
#include "serverconsole.h"  // serverconsole::init
#include "plusver.h"        // plusver::load_config, install_hook, reload_kick
#include "listplayers.h"    // listplayers::init
#include "maxplayers.h"     // maxplayers::init (more than 64 players)
#include "plustags.h"       // plustags::init (BF42Plus tags in the welcome message)
#include "mapvote.h"        // mapvote::init, reload (map vote entries, bots on/off, chat map vote)
#include "latency.h"        // latency::init, reload (hit registration / ping compensation)
#include "ctffix.h"         // ctffix::init (round winner fixes)
#include "flagfix.h"        // flagfix::init (CTF flag return time, pickup reset)
#include "killcredit.h"     // killcredit::init, reload (vehicle kill credit)
#include "netfix.h"         // netfix::init (vehicle network fixes)
#include "spectator.h"    // bf_patch::init (follow-bots spectator camera, player.txt)
#include "timer.h"        // timer::init / reload (hitbox update timer, !min / !max)
#include "emitter.h"      // emitter::init (spawn effects on the dedicated server)
#include "aifix.h"        // aifix::init / reload (bot projectile crash fix)
#include "artfix.h"       // artfix::init (artillery visible outside view distance)
#include "joinspeed.h"    // joinspeed::init / reload (join_* keys)
#include "net.h"          // net::read_config / apply / reload (net_* keys)
#include "crashlog.h"       // crashlog::init (bf42patch_crash.txt)
#include "stability.h"      // stability::init (crash and security fixes)
#include "version.h"

/* windows/console_bridge.cpp: console_window_full_access from the conf. */
namespace console_bridge { void reload_conf(const char *path); }

namespace {

void conf_next_to_exe()
{
    const char *env = std::getenv("BF42_CONF");
    if (env && *env) return;                    /* resolve_conf_path took it */
    char path[MAX_PATH];
    DWORD len = GetModuleFileNameA(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;
    char *slash = std::strrchr(path, '\\');
    if (!slash) return;
    slash[1] = '\0';
    std::snprintf(g_conf_path_shared, sizeof g_conf_path_shared, "%sbf42patch.conf", path);
}

/* The game's main: our console commands are registered here, after the
 * game's static initialisers (its console exists) and before any script
 * runs, like patched_main on Linux. */
using main_fn = int (*)(int, char **, char **);
main_fn g_orig_main = nullptr;

int hook_main(int argc, char **argv, char **envp)
{
    net::read_config();    /* the connection type table is filled now (static init has run) */
    net::apply();
    serverconsole::init();
    return g_orig_main(argc, argv, envp);
}

/* bf42patch.conf changed: the settings that reload live. */
void reload_conf()
{
    read_logging_flag();
    chat::reload();
    console_bridge::reload_conf(g_conf_path_shared);
    plusver::reload_kick(g_conf_path_shared);   /* live client_kick rules */
    mapvote::reload();                          /* live mapvote_* entries */
    latency::reload();                          /* live hit registration keys */
    killcredit::reload();                       /* live vehicle_kill_credit_* keys */
    net::reload();                              /* live net_* keys */
    joinspeed::reload();                        /* live join_* keys */
    aifix::reload();                            /* live ai_projectile_fix_enabled */
    timer::reload();                            /* live hitbox_update_min_s / _max_s */
}

/* Is this BF1942_w32ded.exe 1.61, the exe the addresses are for? */
bool known_exe()
{
    auto *base = reinterpret_cast<const unsigned char *>(GetModuleHandleA(nullptr));
    if (reinterpret_cast<std::uintptr_t>(base) != bfaddr::exe::imageBase) return false;
    auto *dos = reinterpret_cast<const IMAGE_DOS_HEADER *>(base);
    auto *nt  = reinterpret_cast<const IMAGE_NT_HEADERS32 *>(base + dos->e_lfanew);
    return nt->FileHeader.TimeDateStamp == bfaddr::exe::timeDateStamp &&
           nt->OptionalHeader.SizeOfImage == bfaddr::exe::sizeOfImage;
}

void init()
{
    resolve_conf_path();
    conf_next_to_exe();
    ensure_default_config();
    read_logging_flag();

    gprintf("[bf42patch] %s %s (Windows), conf: %s\n", BF42PATCH_NAME, BF42PATCH_VERSION, g_conf_path_shared);
    if (!known_exe()) {
        gprintf("[bf42patch] this is not BF1942_w32ded.exe 1.61: nothing installed\n");
        return;
    }
    gprintf("[bf42patch] BF1942_w32ded.exe 1.61\n");

    crashlog::init();      /* crash report (bf42patch_crash.txt), before the hooks go in */
    stability::init();     /* crash and security fixes of the exe, before the hooks */

    chat::init();          /* chat commands: !info !com !rules, private commands */
    gamestart::init();     /* server frame hook */
    chat::reload();
    console_bridge::reload_conf(g_conf_path_shared);   /* console_window_full_access */
    plusver::load_config(g_conf_path_shared);          /* BF42 Plus version: warnings, client_kick */
    plusver::install_hook();
    listplayers::init();                               /* version in game.listPlayers */
    maxplayers::init();                                /* max_players_limit, max_players */
    plustags::init();                                  /* plus_* keys -> welcome message tags */
    mapvote::init();                                   /* map vote entries, bots on/off, chat map vote, team balance */
    latency::init();                                   /* hit registration: vehicle + soldier ping compensation */
    ctffix::init();                                    /* CTF time limit, game.assaultTeam, conquest empty team */
    flagfix::init();                                   /* flag_return_time, admin.flagReturnTime, pickup reset */
    killcredit::init();                                /* kills of shot vehicles' crews (crash, bail-out) */
    netfix::init();                                    /* Flettner freeze clamp, per-vehicle update rate */
    joinspeed::init();                                 /* fast join: join_* keys */
    artfix::init();                                    /* artillery outside view distance, enter/exit log */
    aifix::init();                                     /* bot projectile use-after-free */
    emitter::init();                                   /* emitter spawn effects (e.g. wreck -> raft) */
    timer::init();                                     /* hitbox update timer: hitbox_update_min_s / _max_s */
    bf_patch::init();                                  /* follow-bots spectator camera, player.txt */

    void *orig = nullptr;
    if (hook::install(bfaddr::gamemain::main, reinterpret_cast<const void *>(&hook_main),
                      bfaddr::gamemain::kMainCode, sizeof bfaddr::gamemain::kMainCode, &orig))
        g_orig_main = reinterpret_cast<main_fn>(orig);
    else
        gfprintf(stderr, "[bf42patch] main: unexpected bytes, console commands not registered\n");

    conf_watch::start(reload_conf);
    gprintf("[bf42patch] features on Windows: chat commands (!info !com !rules), console commands "
            "(patch.privatemessage, admin.debugCommands), BF42 Plus version check (warnings, client_kick), "
            "version in game.listPlayers, more than 64 players, BF42Plus tags, map vote (custom entries, bots on/off, "
            "!mapvote, team balance), hit registration (ping compensation), round winner fixes (CTF, assault, empty team), CTF flag fixes, vehicle kill credit, Flettner freeze fix and vehicle update rate, crash reports, stability fixes, "
            "network rates, fast join, artillery ghosting fix, bot projectile fix, spawn emitters, "
            "hitbox update timer, spectator camera on bots (not on Windows: netdiag)\n");
}

} // namespace

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        init();
    }
    return TRUE;
}
