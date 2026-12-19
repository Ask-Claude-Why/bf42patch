/*
 * BF42 SERVER PATCH — comprehensive game & network improvements
 *
 * FEATURES:
 *   • Spectator camera: free-fly & follow modes, toggle bots (S key)
 *   • Ping compensation: lag-corrected vehicle hits, rewind tracking
 *   • Network tuning: tick rate, packet sizes, ghost distance per-client
 *   • Timer system: randomized collision-update delays (anti-sync)
 *   • Artillery ghost fix: force-send art vehicles to all clients
 *   • Vehicle logging: per-vehicle enter/exit tracking
 *   • BF42 Plus version detection: warn outdated clients (private)
 *
 * COMMANDS (in-game chat):
 *   Private (sender only):
 *   ```
 *   !info       — list features
 *   !com        — list commands
 *   !pingcom    — show ping-comp status
 *   !addping    — add extra ping ms (0-400)
 *   !latency    — set your own compensation latency ms (0-200, default 100)
 *   !hz         — on|off: faster updates (netfix_vehicle_hz) in listed vehicles
 *   ```
 *
 *   Broadcast (all players):
 *   ```
 *   !timers     — show timer min/max
 *   !min <val>  — set timer minimum (e.g. !min 0.30)
 *   !max <val>  — set timer maximum (e.g. !max 1.50)
 *   ```
 *
 * SPECTATOR CAMERA (in-game keys):
 *   While spectating:
 *   ```
 *   W+C    — enter/exit free-cam mode (360° free-fly camera)
 *   C      — next player (follow mode, or navigate in free-cam)
 *   A      — previous player (hold to scroll back through list)
 *   D      — next player (hold to scroll forward through list)
 *   S      — toggle bots in spectate targets (persist on reconnect)
 *   ```
 *
 * CONFIG: bf42patch.conf in the server working dir (or BF42_CONF). Checked for
 *         changes about once a second; keys marked "read at server start" in
 *         the conf need a restart; art_fix_enabled is re-read every 5 seconds.
 *
 * BUILD: sh build-linux.sh in the repository root (on the server; see it for
 *        the flags)
 *
 * RUN:   LD_PRELOAD=./bf42patch.so ./bf1942_lnxded.static (or the linux/
 *        launcher with preload.config)
 *
 * This file is the Linux entry point: the constructor that starts every
 * feature, and the __libc_start_main interposer.
 */

#include <cctype>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cinttypes>
#include <cmath>
#include <ctime>
#include <string>
#include <string_view>
#include <sstream>
#include <fstream>
#include <array>
#include <vector>
#include <unordered_map>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <csignal>
#include <pthread.h>
#include <unistd.h>
#include <limits.h>
#include <libgen.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/inotify.h>
#include <sys/stat.h>

#include "addresses.h"

/* Shared core: util, config, logging */
#include "util.h"     // set_prot, iprefix, parse_float_strict
#include "config.h"   // g_conf_path_shared, resolve_conf_path, read_logging_flag,
                      // and (via logging.h) g_log_enabled, gprintf, gfprintf
#include "default_conf.h"   // ensure_default_config

/* Network/tick patches */
#include "net.h"

/* Artillery ghost fix / vehicle logging */
#include "artfix.h"

/* Emitter spawn fix. Installs its .text hooks/NOPs from
 * the constructor, gated by emitter_enabled in the config. */
#include "emitter.h"

/* Player lookup by id (header-only) */
#include "playerinfo.h"

/* BF42 Plus client-version detection. tick() runs per-frame
 * from the game-start section's hook_updateGameLogic. */
#include "plusver.h"

/* Mobile/vehicle ping compensation. The chat handler reads
 * its report_* accessors for the !pingcom command. */
#include "latency.h"

/* Vehicle kill credit: bail-out / crash deaths credited to the shooter. */
#include "killcredit.h"

/* Fast join / loading: joining clients get a fast connection profile. */
#include "joinspeed.h"
#include "netdiag.h"
#include "netfix.h"
#include "ctffix.h"
#include "flagfix.h"
#include "listplayers.h"
#include "maxplayers.h"
#include "crashlog.h"
#include "plustags.h"

/* Bot projectile crash fix: stock AI use-after-free. */
#include "aifix.h"
#include "mapvote.h"

/* Follow-bots spectator camera + persistent player settings
 * out). chat.cpp's !addping and !latency commands call its setters/getters. */
#include "spectator.h"


/* Timer state + patch. chat.cpp's !min/!max/!timers
 * commands call timer::set_min/set_max and read timer::g_anim_min/max. */
#include "timer.h"

/* Chat handler + game-start announce. The
 * constructor calls chat::init() and gamestart::init(). */
#include "chat.h"

/* Server console commands (patch.privatemessage, ...), registered with the
 * dedicated server's own console. */
#include "serverconsole.h"
#include "stability.h"









/* ════════════════════════════════════════════════════════════════════
 * STARTUP INTERPOSER + UNIFIED CONSTRUCTOR
 * ════════════════════════════════════════════════════════════════════ */

/* __libc_start_main interposition: this is the very first thing that runs, so
 * it does the bare minimum — capture the real main and chain to the real
 * __libc_start_main with our patched_main wrapper. The real __libc_start_main
 * then runs every constructor (ours installs the hooks and resolves the
 * config path; the game's static init fills g_connectionTypes) and finally
 * calls patched_main. By then libc is fully initialised and the table exists,
 * so reading the config and applying the net patches is safe there. */
using real_main_t = int (*)(int, char **, char **);
static real_main_t g_real_main = nullptr;

static int patched_main(int argc, char **argv, char **envp)
{
    net::read_config();           /* conf path already resolved by our constructor */
    net::apply();                 /* table populated now (post static-init) */

    /* Server console commands. MUST be here, not in the constructor: the game's
     * ConsoleObjects singleton (mainConsoleObjects) is a static object in the
     * EXECUTABLE, and ld.so runs a preloaded library's constructors BEFORE the
     * executable's own static initialisers. Registering from the constructor
     * therefore hands our command to a singleton whose std::map is still zeroed
     * BSS — _Rb_tree::insert_equal reads a null tree header and segfaults.
     * By patched_main the game's static init has run and the map is live. */
    serverconsole::init();

    return g_real_main(argc, argv, envp);
}

using libc_start_main_t = int (*)(real_main_t, int, char **,
                                  void (*)(), void (*)(), void (*)(), void *);

extern "C" int __libc_start_main(real_main_t main_fn, int argc, char **argv,
                                 void (*init)(), void (*fini)(),
                                 void (*rtld_fini)(), void *stack_end)
{
    g_real_main = main_fn;
    auto real = reinterpret_cast<libc_start_main_t>(
        dlsym(RTLD_NEXT, "__libc_start_main"));
    if (!real) {
        static const char msg[] = "[bf42patch] FATAL: cannot resolve __libc_start_main\n";
        ssize_t r = write(2, msg, sizeof(msg) - 1); (void)r;
        _exit(127);
    }
    return real(patched_main, argc, argv, init, fini, rtld_fini, stack_end);
}

/* ════════════════════════════════════════════════════════════════════
 * SERVER BROWSER VERSION ROW
 *
 *   The extra rules rows (!bots, !teambalance, hooked on bfRulesCallback)
 *   were removed; only the patch tag on the stock "version" row is left.
 * ════════════════════════════════════════════════════════════════════ */

#include "version.h"

/* ── The patch tag on the server browser's "version" row ─────────────
 * A separate !patch_version row did not show in the client's server info,
 * so the tag goes on the stock row instead: every reply key goes through
 * dice::matchmaking::ServerData::addData(this, keyType, key, value)
 * (0x08107390); for key "version" the value "v1.61" becomes
 * "v1.61 BSP 0.1-alpha". Conf: browser_version_tag (default true). */
using sdAddData_fn = void (*)(void *, int, const char *, const char *);
static uint8_t g_adddata_tramp[16];

static void detour_adddata(void *sd, int type, const char *key, const char *val)
{
    auto orig = reinterpret_cast<sdAddData_fn>(static_cast<void *>(g_adddata_tramp));
    if (key && val && key[0] == 'v' && std::strcmp(key, "version") == 0 && !std::strstr(val, " " BF42PATCH_SHORT " ")) {
        char buf[96];
        std::snprintf(buf, sizeof buf, "%s " BF42PATCH_SHORT " %s", val, BF42PATCH_VERSION);
        orig(sd, type, key, buf);
        return;
    }
    orig(sd, type, key, val);
}

static void install_version_tag_hook()
{
    bool on = true;
    if (FILE *f = std::fopen(g_conf_path_shared, "r")) {
        char line[512];
        while (std::fgets(line, sizeof line, f)) {
            char k[64], v[64];
            if (std::sscanf(line, " %63[^= \t] = %63s", k, v) != 2 || k[0] == '#') continue;
            if (!std::strcmp(k, "browser_version_tag")) on = !std::strcmp(v, "true") || !std::strcmp(v, "1");
        }
        std::fclose(f);
    }
    if (!on) { gprintf("[bf42patch] server browser version tag: off\n"); return; }
    const uintptr_t t = 0x08107390;
    static const uint8_t expect[5] = { 0x55, 0x89, 0xe5, 0x57, 0x56 };
    if (memcmp(reinterpret_cast<void *>(t), expect, 5) != 0) {
        gfprintf(stderr, "[bf42patch] ServerData::addData: unexpected prologue, version tag NOT added\n");
        return;
    }
    long pg = getpagesize();
    auto page = [pg](uintptr_t a) { return reinterpret_cast<void *>(a & ~static_cast<uintptr_t>(pg - 1)); };
    if (mprotect(page(t), pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC) != 0 ||
        mprotect(page(reinterpret_cast<uintptr_t>(g_adddata_tramp)), pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        gfprintf(stderr, "[bf42patch] ServerData::addData: mprotect failed, version tag NOT added\n");
        return;
    }
    memcpy(g_adddata_tramp, expect, 5);
    g_adddata_tramp[5] = 0xE9;
    int32_t back = static_cast<int32_t>((t + 5) - (reinterpret_cast<uintptr_t>(g_adddata_tramp) + 10));
    memcpy(g_adddata_tramp + 6, &back, 4);
    uint8_t jmp[5] = { 0xE9 };
    int32_t fwd = static_cast<int32_t>(reinterpret_cast<uintptr_t>(&detour_adddata) - (t + 5));
    memcpy(jmp + 1, &fwd, 4);
    memcpy(reinterpret_cast<void *>(t), jmp, 5);
    gprintf("[bf42patch] server browser version row: \"v1.61 %s %s\"\n", BF42PATCH_SHORT, BF42PATCH_VERSION);
}

/* ════════════════════════════════════════════════════════════════════ */

__attribute__((constructor))
static void bf42patch_init()
{
    resolve_conf_path();
    ensure_default_config();
    read_logging_flag();          /* set console logging on/off before anything logs */
    crashlog::init();             /* crash report (bf42patch_crash.txt), before the hooks go in */
    stability::init();            /* community stability / security fixes, before the hooks */

    /* timer + chat + game-start announce */
    chat::init();
    gamestart::init();
    timer::init();

    /* follow-bots spectator camera */
    bf_patch::init();

    /* mobile / vehicle ping compensation */
    latency::init();

    /* vehicle kill credit (after latency: its config watcher calls our reload) */
    killcredit::init();

    /* fast join / loading (its reload is driven by latency's config watcher too) */
    joinspeed::init();

    /* send diagnostics: why packets to a client are skipped (Flettner pauses) */
    netfix::init();
    ctffix::init();
    flagfix::init();
    listplayers::init();
    maxplayers::init();
    plustags::init();
    netdiag::init();

    /* bot projectile crash fix (stock use-after-free in the AI) */
    aifix::init();
    mapvote::init();
    install_version_tag_hook();  /* "v1.61 bf42patch <version>" on the browser's version row */

    /* artillery ghost fix / vehicle logging */
    artfix::init();

    /* emitter spawn fix (dedicated-server EffectBundle spawning) */
    emitter::init();

    /* BF42 Plus client-version detection, warnings, persistence */
    plusver::load_config(g_conf_path_shared);
    plusver::install_hook();
}
