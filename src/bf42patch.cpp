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
 * BUILD: sh build.sh  (on the server; see build.sh for the flags)
 *
 * RUN:   LD_PRELOAD=./bf42patch.so ./bf1942_lnxded.static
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
 * DEFAULT CONFIG + STARTUP INTERPOSER + UNIFIED CONSTRUCTOR
 * ════════════════════════════════════════════════════════════════════ */

static void ensure_default_config()
{
    if (FILE *probe = fopen(g_conf_path_shared, "r")) { fclose(probe); return; }

    FILE *f = fopen(g_conf_path_shared, "w");
    if (!f) {
        gfprintf(stderr, "[bf42patch] cannot create default config %s\n",
                g_conf_path_shared);
        return;
    }
    static const char kDefault[] =
R"BF42CONF(# bf42patch.conf
# Merged configuration for bf42patch.so
# Variant: planes capped at 0.1 s (dogfight: ping is not compensated on planes).
# bf42patch.noplanecap.conf is the same without the plane caps.
# Lines starting with # are comments. Format is: key = value
# Most settings apply live within about a second of saving this file. Sections
# marked "read at server start" need a server restart.

# ============================================================================
# LOGGING
# ----------------------------------------------------------------------------
# Master switch for all console output (timer, chat, follow-bots and latency
# log lines). Set to false for a silent console. Does NOT affect saving of
# per-player follow-bots settings. Applied live within ~1s of editing.
logging_enabled = false
# ============================================================================
# NETWORK / TICK SECTION  (connection throughput limits)
# ----------------------------------------------------------------------------
# Applied after the game's static init (via a __libc_start_main hook) and
# re-applied live within ~1s when edited. Defaults are the stock values, so
# leaving them unchanged keeps vanilla behaviour.
#
#   net_packet_bytes      type-5 per-tick BitStream byte budget (packet size)
#                         range 64 - 16384, stock 640
#   net_tick_hz           type-5 update frequency / tick rate in Hz
#                         range 1 - 100, stock 20
#                         30 Hz (the same as the server simulation rate) was
#                         tried, but switched back to 20 because it caused
#                         client-side bugs (sound glitches, odd bomb drops).
#                         Not tested: whether a value a little below 30 works
#                         without those bugs.
#   net_objects_per_tick  max ghost objects serialised per transmit tick
#                         range 1 - 1024, stock 40
#   net_event_budget      GameEventManager per-transmit byte budget
#                         range 1 - 16384, stock 250
#
# NOTE: raising tick rate / packet size / budgets increases upstream bandwidth
# and CPU per client; changes take effect on the next tick for live clients.
net_packet_bytes = 1200
net_tick_hz = 20
net_objects_per_tick = 80
net_event_budget = 250

# ----------------------------------------------------------------------------
# VEHICLE NETWORK FIXES  (netfix.cpp, read at server start)
#   netfix_engine_clamp     true: an engine value outside +-1.25 (helicopters such
#                           as the Flettner) is clamped when sent, instead of the
#                           server dropping the pilot's whole state = no packets
#                           for up to 3 s (the "freeze"). Stock bug. Default true.
#   netfix_vehicle_hz       update rate (Hz) for players in a listed vehicle,
#                           0 = off. 30 = the server simulation rate: smooth
#                           helicopters. Others keep net_tick_hz (higher rates for
#                           everybody give client sound glitches / odd bomb drops).
#   netfix_vehicle_hz_notify true: also tell the client its new rate (the game's
#                           own UpdateRateEvent, as the bandwidth choke does).
#   netfix_vehicle_hz_list  vehicle template names (ObjectTemplate.create name),
#                           comma or space separated, case does not matter; every
#                           seat of a listed vehicle counts. The key may be repeated
#                           (lines add up). Default: Flettner.
#   NOTE: does not seem to work on Desert Combat helicopters (tested, no
#                           effect there); the DC helicopter names were removed.
#   Players can turn it off for themselves with the chat command !hz off
#                           (!hz on, !hz = show). Kept in player.txt (vehhz=).
#                           !hz is a debug command: off unless
#                           debug_commands_enabled = true.
netfix_engine_clamp = true
netfix_vehicle_hz = 30
netfix_vehicle_hz_notify = true
netfix_vehicle_hz_list = Flettner
# netdiag_enabled: send diagnostics (netdiag.cpp, for debugging lag). Hooks hot
# send paths and logs a lot: keep false on a live server.
netdiag_enabled = false

# ----------------------------------------------------------------------------
# ROUND WINNER FIXES  (ctffix.cpp, read at server start)
#   ctf_draw_fix_enabled    true: when a Capture The Flag round ends on the time
#                           limit, the team with the most flag captures wins and
#                           equal captures is a draw. Stock bug: the game picked
#                           the winner by total team score instead. Default true.
ctf_draw_fix_enabled = true
#   assault_team_fix_enabled true: assault maps (Omaha Beach, ...) give the round
#                           to the DEFENDING team when the time runs out. Stock
#                           bug: map scripts' `game.assaultTeam 2` was read as the
#                           character '2' and ignored, so tickets decided instead.
assault_team_fix_enabled = true
#   empty_team_no_loss_enabled true: in conquest a team with NO players at all
#                           (all bots removed by a bots-off vote or admin.bots 0)
#                           is not counted as lost. Stock: a team without control
#                           points and nobody alive loses at once, so turning the
#                           bots off ended the map.
empty_team_no_loss_enabled = true

# CTF FLAG FIXES  (flagfix.cpp, from uuuzbf/bf1942-patches, read at server start)
#   flag_drop_on_objects_enabled true: a dropped flag lands on buildings, bridges
#                           and ships instead of falling to the terrain below,
#                           and stays above water.
#   flag_respawn_reset_enabled  true: every pickup restarts the flag's return
#                           countdown (stock: the countdown kept running, so a
#                           flag dropped a second time went home early).
flag_drop_on_objects_enabled = true
flag_respawn_reset_enabled = true
#   flag_return_time        seconds a dropped flag lies on the ground before it
#                           goes home. 0 = the mod's own value (stock 30 s).
#                           A map or mod can override it with the console command
#                           admin.flagReturnTime N in its scripts: in a map's
#                           init.con for that map only, in the mod's startup
#                           scripts for every map. This value stays the default.
flag_return_time = 0

# GAME.LISTPLAYERS  (listplayers.cpp, read at server start)
#   listplayers_version_enabled true: game.listPlayers adds the client version to
#                           each remote player's line, after the hash:
#                           " version:1.61+ plus:1.3.4b15" (BF42 Plus client),
#                           " version:1.61 plus:none" (vanilla), "plus:unknown"
#                           (still connecting). bfsmd reads only up to the hash.
listplayers_version_enabled = true

# MAX PLAYERS  (maxplayers.cpp, read at server start)
#   max_players_limit       highest value game.serverMaxPlayers may set (1-255).
#                           Stock BF1942 cuts it to 64. Player ids are 8 bits in
#                           the network protocol, so up to 255 fits. The real
#                           number is still game.serverMaxPlayers in
#                           serversettings.con (bots count as players too).
#                           64 (with max_players = 0) = stock behaviour, the
#                           fix is then not installed.
#                           The server browser lists at most 64 player names;
#                           the player count it shows is not limited.
#                           Tested with 100 bots; real players above 64 are
#                           not tested yet.
max_players_limit = 255
#   max_players             0 = off. N = the server always uses N players max,
#                           whatever game.serverMaxPlayers says. Use this behind
#                           bfsmd: bfsmd rewrites serversettings.con at start
#                           (it wrote 32 when 100 was asked).
max_players = 0

# CRASH REPORT  (crashlog.cpp, read at server start; no gdb needed)
#   crash_report_enabled    true: when the server crashes, write
#                           bf42patch_crash.txt in the server folder (signal,
#                           registers, backtrace, stack, the last 64 log lines).
#                           Please send that file with a bug report. The
#                           server still stops as before, so bfsmd sees it.
#                           Each crash adds a report to the same file. It
#                           keeps the newest 1000: at server start the oldest
#                           reports are removed when there are more.
crash_report_enabled = true

# SERVER BROWSER VERSION ROW  (read at server start)
#   browser_version_tag     true: the browser's version row shows
#                           "v1.61 BSP <version>" instead of "v1.61".
#                           The vanilla client may draw a server whose version
#                           text differs from its own in grey (BF42Plus removes
#                           that check); joining is not affected. Set false if
#                           that matters on your server.
browser_version_tag = true

# ============================================================================
# BF42PLUS FEATURES  (plustags.cpp)
# ----------------------------------------------------------------------------
# The BF42Plus client mod turns these on when it finds tags in the welcome
# message. The patch sends the tags to every joining player as extra welcome
# lines 6-10 (the game shows only lines 1-5, so the tags stay hidden; keep
# your own game.setServerWelcomeMessage to 5 lines or the tags move after it).
# Read again for every join: a change applies to the next player who joins.
# Max 10 welcome lines in total.
#
#   plus_mine_markers           true: mines shown on the 3D map
#     plus_mine_markers_distance  metres (BF42Plus default 30)
#     plus_mine_markers_color     #rrggbb, #rgb or a color name (default #ff1493)
#     plus_mine_markers_text      marker text (default *MINE*)
#   plus_supply_depot_markers   true: supply depots shown on the 3D map
#   plus_control_point_markers  true: control points shown on the 3D map
#   plus_object_marker          markers on one object type, one line each:
#                               template, text, distance, color, all teams
#                               (yes/no), show distance (yes/no); only the
#                               template is required. Example:
#                               plus_object_marker = Flag, FLAG, 50, yellow, no, yes
#   plus_spawn_screen_on_death  false: do not open the spawn screen on death
#   plus_spawn_screen_on_join   false: do not open the spawn screen on join
#   plus_faster_restart         false: no faster round restart
#   plus_skip_briefing          true: skip the briefing window
#   plus_enemy_nametags         false: hide enemy name tags
#   plus_tag                    any other tag, sent as written (e.g. %XYZ~)
plus_mine_markers = false
plus_supply_depot_markers = false
plus_control_point_markers = false
plus_spawn_screen_on_death = true
plus_spawn_screen_on_join = true
plus_faster_restart = true
plus_skip_briefing = false
plus_enemy_nametags = true

# BF1942 ENCHANTED (client mod) tags, sent in the same hidden welcome lines.
#   enchanted_skid_marks     team | all | off
#                            team (= Enchanted default): only your own team leaves
#                            skid marks; all: enemy vehicles too; off: none.
#   too_high_speed_vertical_interpolation_fix  true | false
#                            The client smooths movement between two updates,
#                            but snaps an object that moved more than 4 m up or
#                            down in one update. A plane climbing or diving
#                            faster than ~80 m/s (at 20 Hz) is then snapped in
#                            every update and moves jerkily.
#                            true: never snapped, always smooth (a rare real
#                            height jump shows as a short slide).
#                            false: game default.
#                            (old name: enchanted_interpolation, still read)
#   Free camera (dead / spectating) always has the skip off, whatever is set here.
enchanted_skid_marks = team
too_high_speed_vertical_interpolation_fix = false

# ============================================================================
# TIMER SECTION  (hitbox collision-update timer range, in seconds)
# ----------------------------------------------------------------------------
# Every soldier has its own countdown in the game (BFSoldier::handleUpdate).
# The dedicated server does not animate soldiers every frame. Only when the
# countdown reaches 0 does it play the soldier's animations forward to now
# (AnimationStateMachineInstance::forceUpdateAnimations: running, crouching,
# prone, aiming, ...) and recalculate the skeleton's bone positions
# (Skeleton::transform). The soldier's hit zones sit on that skeleton, so
# between two updates they keep the last pose; the soldier's position itself
# still moves every frame. Then a new countdown starts, with a RANDOM length
# between hitbox_update_min_s and hitbox_update_max_s; the random spread keeps
# all soldiers from updating in the same frame.
#
#   Game default (no patch): 0.5 - 1.5 s  -> the hitbox shape can be up to
#                            1.5 s behind the soldier's pose (e.g. still standing
#                            while the soldier already went prone).
#   Patch default:           0.1 - 0.3 s  -> updated 5x more often: the hitbox
#                            shape follows the pose closely; a little more CPU.
#
# Lower = more accurate soldier hits, more CPU. Keep hitbox_update_min_s > 0
# and hitbox_update_max_s > hitbox_update_min_s; set 0.5 / 1.5 to get the stock
# behaviour back. (Old names: timer_min / timer_max, still read.)
# Live: changes apply within a second, no restart. The in-chat !min / !max /
# !timers commands do the same (debug commands, see debug_commands_enabled).
hitbox_update_min_s = 0.1
hitbox_update_max_s = 0.3

# ============================================================================
# VEHICLE PING-COMPENSATION SECTION
# ----------------------------------------------------------------------------
#
# WARNING: ping compensation CHANGES DOGFIGHT GAMEPLAY.
#   Hits are checked against where the target was on the shooter's screen.
#   Without a plane cap, pilots no longer lead their shots for ping, and a
#   plane can still be hit for a short time after it has turned away on its
#   own screen. Players used to vanilla dogfighting would notice this.
#   When the rewind is large (a high cap and players with a high ping),
#   high-ping players get the advantage instead of low-ping players: a
#   low-ping player can still be hit after already turning away or getting
#   behind cover on their own screen.
#
#   How far back the target is moved (the rewind) = the shooter's ping
#   + latency_vehicles_value (0.1 s). That 0.1 s is NOT ping: it is the delay the game
#   itself already builds in when it processes and shows the world (game
#   default 100 ms, BFSoldierTemplate::latency). So even a 0 ms player is
#   rewound 0.1 s, and a 150 ms player 0.25 s.
#
#   For planes the rewind is capped (vehicle_max_rewind_s.VTFighter etc.
#   below). The default cap 0.1 s only covers that 100 ms processing delay of
#   the game: the shooter's ping is NOT compensated on planes. A pilot with
#   0 ping does not need to lead at all any more; a pilot with ping leads only
#   for that ping. In vanilla every pilot leads for ping + 100 ms, so with the
#   patch every pilot leads 100 ms less. These are defaults: raise the cap to also compensate ping on
#   planes (e.g. 0.3 = up to 200 ms ping), or set
#   vehicle_compensation_enabled = false to keep vanilla air combat.

# Enable or disable vehicle ping compensation (tanks, planes, ships, ...)
# Values: true / false
vehicle_compensation_enabled = true

# --- Position recorder ------------------------------------------------------
#   recorder_mobile_collision_enabled : hooks performMobileCollisionUpdate.
#       Records every collision object (incl. children).
recorder_mobile_collision_enabled = true

# --- Latency (the added 0.1 s) ---------------------------------------------
# The rewind is: shooter's ping + latency. The latency part is NOT ping: the
# game itself adds it (BFSoldierTemplate::latency, game default 0.1 s) for
# the processing delay between what a player sees and the hit test on the
# server, which ping alone does not cover. Example: a 0 ms player is
# rewound 0.1 s, a 150 ms player 0.25 s.
#   latency_vehicles_value the latency for VEHICLE targets (seconds)
#                          (old name: latency_value, still read)
#   soldier_latency_value  the latency for SOLDIER targets (seconds); it
#                          replaces the game's own value
#   latency_override_enabled  true: vehicles use latency_vehicles_value.
#                          false: vehicles use the same value as soldiers.
# A soldier INSIDE a vehicle (pilot, driver, gunner, passenger) always gets
# the vehicle's rewind, so latency_vehicles_value, never soldier_latency_value:
# with different values the soldier still stays in the vehicle's hull.
# 0 = NO rewind at all (also no ping compensation), exactly as the game does
# for soldiers; it does not mean "ping only". Game default: 0.1.
latency_override_enabled = true
latency_vehicles_value = 0.1
soldier_latency_value = 0.1

# Per-player latency (FOR DEBUGGING, off by default): players can set their
# own latency for vehicle targets with !latency (0-200 ms; a debug command,
# off unless debug_commands_enabled = true). It is stored by CD-key in
# player.txt and, when this is true, used instead of latency_vehicles_value.
# false (default): latency_vehicles_value for everyone; stored values are
# ignored.
per_player_latency_enabled = false

# Longest total rewind on VEHICLES and (with soldier_comp_mode = patch) on
# SOLDIERS, in seconds: ping + latency together.
# Default 0.3: the latency (0.1 s) is processing, not ping, so 0.3 compensates
# players up to 200 ms ping fully. A player with more ping is rewound only
# 0.3 s and must lead for the rest, and a full lead (as in vanilla) then
# overshoots. Raise it (e.g. 0.5 = up to 400 ms ping) to compensate more
# players; that also makes the high-ping advantage bigger (see the WARNING).
# 0.3 is the same as the game's own soldier limit (0.2 s ping + 0.1 s).
# Own caps below: vehicle_max_rewind_s.<type> (planes 0.1) and
# soldier_max_rewind_s. 0 = the game's own limit (0.2 s ping + latency).
# soldier_comp_mode = engine: soldiers keep the game's own limit.
# The patch keeps a position history per tracked object that is long enough
# for this value and swept_radius_min_s (+0.5 s): 64 samples (~3 KB per
# object) with the defaults; a larger value costs more memory (5.0 = 256
# samples, 12 KB). Changes apply live: the histories are resized safely
# while the server runs. Upper limit: 1024 samples (~34 s at 30 fps).
max_rewind_seconds = 0.3

# --- Broad-phase enlargement -------------------------------------------------
# Before the precise hit test, the game first checks a bounding sphere around
# each object. This grows that sphere by how far the object moved during the
# rewind window (from its position history), so a shot at the rewound position
# is not dropped by that first check. It does not move an object to another
# cell of the game's collision grid. Leave true.
swept_radius_enabled = true

# The sphere always covers at least this many seconds of movement, also when
# the rewind is shorter (planes 0.1 s, soldiers 0.3 s). The gunner-relative
# rewind (a bomber gunner, the bomber turning) and the co-moving rule can put
# a target beside its own path; without this margin such a shot could be
# dropped by the sphere check although it hits the rewound target. The rewind
# itself does not change, only which shots reach the precise test. Higher =
# a little more CPU (a plane at 200 m/s gets a sphere of ~120 m at 0.6).
# 0 = the sphere covers only the rewind window.
swept_radius_min_s = 0.6


# --- Soldier bounding radius (collision-mesh radius constant) ----------------
# Only for a server binary with the Hit Registration Patch (by Soldierr): it
# replaced the game's own calculation of the soldier collision mesh radius with
# a fixed 3.0, to widen the hit envelope for lag compensation. This patch's
# rewind does not need that, and the inflated radius causes side effects
# (over-eager collisions). This patch writes this value over that 3.0, at
# server start and whenever this file changes. A binary without that patch
# calculates the radius itself and ignores this setting (the log says so).
# Keep it at 1.0 while the patch's ping compensation is used
# (soldier_comp_mode = patch, the default): the rewind already moves the
# soldier, a bigger radius only adds wrong hits.
# NOTE: the constant is read when a collision mesh is built (level load), so a
# change applies on the next map load, not mid-round.
soldier_bounding_radius = 1.0

# --- Bomb / non-point-physics projectile lag compensation -------------------
# The game's own hit rewind is only for soldiers (BFSoldier::getLatencyPosition):
# vehicles get no rewind in the stock game, the patch adds it. With
# soldier_comp_mode = patch (default, below) that game rewind is switched off
# and replaced by the patch's own for soldiers too. Bullets and
# shells hit through the point-physics collision path; bombs use a different
# collision function (ResponsePhysics::checkObjectVsObject) that never rewinds,
# so a bomb normally hits where a moving target is on the server, not where the
# bomber saw it. When true, the patch also wraps that function and rewinds the
# victim to the shooter's past position for projectile contacts. Set false to
# disable if it interacts badly with a particular mod's collision response.
#
# NOTE: the detour wraps the whole function, so the victim stays rewound during
# the collision RESPONSE too; this has been seen to apply a bad impulse (objects
# get launched). Set false if that happens on your server.
compensate_bombs_enabled = true

# --- Soldier lag compensation ------------------------------------------------
# The game has its own lag compensation for soldiers only
# (BFSoldier::getLatencyPosition, called from one place in the bullet
# collision code). The patch points that call at its own code:
#   patch  : DEFAULT. The game's own soldier lag compensation is disabled and
#            replaced: the patch rewinds soldiers with its own position
#            history. The amount: ping + soldier_latency_value, the total
#            capped at max_rewind_seconds (default 0.3 = the game's own
#            limit) and soldier_max_rewind_s. A soldier INSIDE a
#            vehicle moves with the vehicle's rewind, so the soldier can't be
#            shot out of the hull, and gets the vehicle type's limits below.
#   engine : the call goes to the game's own soldier lag compensation
#            (vanilla behaviour, unchanged). A soldier inside a vehicle is
#            then hit at the live position, not with the rewound vehicle.
#   off    : no soldier rewind.
#
# WARNING: patch mode replaces a part of the game's own hit code and is new
# (alpha). It may cause bugs, for example soldier hits that do not register or
# register where they should not. If you see that, set soldier_comp_mode =
# engine (vehicles keep the patch's compensation) and please report it.
soldier_comp_mode = patch

# Moving together: when the shooter moved along with the target during the
# rewind window (standing on or sitting in it, flying in formation), the
# shooter saw the target where it is RELATIVE to the shooter, so the target is
# rewound by that relative movement only (for the vehicle you stand on: no
# rewind, as in vanilla).
#   comoving_tolerance_m : how far (metres) the two movements may differ to
#                          count as moving together. 0 = off.
#   comoving_min_move_m  : the target must have moved at least this far
#                          (metres), otherwise the normal rewind is used.
comoving_tolerance_m = 2.0
comoving_min_move_m = 1.0

# --- Gunners / passengers --------------------------------------------------
# A player in a seat they do not drive (plane/heli gunner, passenger) sees
# their own vehicle as late as everything else, and aims relative to it. true: the
# target is rewound RELATIVE to the shooter's vehicle, position and rotation
# (a fighter holding still behind your bomber stays behind it, even when the
# bomber turns). Pilots/drivers and soldiers on foot are not affected.
gunner_relative_rewind_enabled = true

# --- Per vehicle type limits -------------------------------------------------
# vehicle_max_rewind_s.<type>  : max total rewind (ping + latency) in seconds
#                                for a target of this type. Not set = only
#                                max_rewind_seconds above limits it.
# vehicle_comp_fraction.<type> : multiplier on the rewind (1.0 = full,
#                                0.5 = half, 0 = no rewind for this type)
# Occupants of the vehicle get the same limits. Types (with or without "VT"):
#   HeavyTank LightTank Artillery Apc ScoutCar Fighter DiveBomber Bomber AAGun
#   StationaryMG Destroyer Battleship Carrier Submarine Lcvp DefGun
#   LevelBomber ArmoredCar TankHunter ATGun Unknown
# Planes: 0.1 s by default. The rewind is ping + latency_vehicles_value (0.1 s, the
# game's own processing delay), so a cap of 0.1 s covers only that delay and
# no ping: a pilot with 0 ping does not lead at all, a pilot with ping leads
# only for that ping (vanilla: ping + 100 ms). A higher cap
# also compensates ping (0.2 = up to 100 ms ping, 0.3 = up to 200 ms) and
# changes dogfight gameplay more.
vehicle_max_rewind_s.VTFighter = 0.1
vehicle_max_rewind_s.VTDiveBomber = 0.1
vehicle_max_rewind_s.VTBomber = 0.1
vehicle_max_rewind_s.VTLevelBomber = 0.1
#vehicle_comp_fraction.VTFighter = 0.5

# soldier_max_rewind_s: max total rewind (ping + latency) for soldiers on
# foot, like vehicle_max_rewind_s.<type> (soldier_comp_mode = patch only). Not
# set = only max_rewind_seconds limits it. A soldier inside a vehicle gets
# the vehicle's limits instead.
#soldier_max_rewind_s = 0.3

# ============================================================================
# ARTILLERY SHELL FIX / VEHICLE LOGGING
# ----------------------------------------------------------------------------
# Stock bug: the server only sends a player the objects within their view
# distance. An artillery gun outside it is unknown to that player's game, so
# its shells are not shown either: you get hit by shells you never saw coming.
# With this fix a manned artillery vehicle is always sent to every player, also
# outside view distance, so its shells are always visible. (Within view
# distance nothing changes.)
# Also logs every vehicle enter/exit (with logging_enabled = true).
# false: no fix (stock); the logging stays on.
# Re-read every 5 seconds, no restart needed.
art_fix_enabled = true

# ============================================================================
# EMITTER SPAWN FIX
# ----------------------------------------------------------------------------
# Enables emitter-based object spawning (e.g. a destroyed boat's wreck spawning
# a raft via a spawn EffectBundle) on the headless server, which otherwise
# suppresses particle/effect emitters. When true, the patch reimplements
# Emitter::handleMessage, forces mDebugNoParticles on, and NOPs the
# dedicated-server playEffect guard.
#
# This installs static-code hooks at startup, so a change takes effect on the
# next server restart (NOT live). When false, nothing is installed and the
# stock emitter functions run untouched.
emitter_enabled = true

# Verbose per-spawn debug logging for the emitter fix (one line per spawned
# object plus rotation-copy lines). Off by default; noisy on busy maps. Also
# requires logging_enabled = true above. Read once at startup with the toggle.
emitter_debug_enabled = false

# ============================================================================
# STABILITY AND SECURITY FIXES
# ----------------------------------------------------------------------------
# Fixes for the 1.61 server from the community patch sets (SiMPLE, Team
# S.W.A.T) and newer ones: crashes and hangs from invalid network data, length
# checks on network messages, and server queries no longer list player
# keyhashes. A fix is applied only where the server
# binary still has the stock 1.61 bytes; a binary that already contains a fix
# keeps it. Leave true. Read at server start.
stability_fixes_enabled = true

# A death bubble (a zone with negative heal) on a vehicle: true = the crew
# takes the damage and the vehicle stays (stock can leave a destroyed vehicle
# in the game); false = stock. Read at server start.
death_bubble_crew_damage = true

# ============================================================================
# DEBUG CHAT COMMANDS
# ----------------------------------------------------------------------------
# Debug / test chat commands: !pingcom !addping !latency !hz !timers !min !max.
# false (default): they do nothing, the text is normal chat. Admins can switch
# them on here or live with the console command admin.debugCommands 1 (until
# the server restarts; this file is not changed). Values players set before
# (!addping, !hz off) stay stored in player.txt.
# !addping <ms> only STORES an extra ping in player.txt (addping=); the patch
# does not add any ping itself. It needs separate software (a ping / lag
# injection tool) that reads player.txt and delays that player's packets.
debug_commands_enabled = false

# ============================================================================
# PRIVATE COMMANDS
# ----------------------------------------------------------------------------
# Comma-separated list of chat command prefixes that should be SILENCED:
# the player's command text is NOT broadcast to other players and is NOT
# EventLogged. The patch's own commands (!info, !com, !rules, !comsettings,
# !mapvote, !showmv, !botsoff, !botson and the debug commands) are always
# private and do not need to be listed here.
# Use this for commands handled by external tools/mods/scripts.
# Example: private_commands = !stats,!rank,!report
private_commands =

# ============================================================================
# !RULES
# ----------------------------------------------------------------------------
# A player who types !rules gets these lines privately; the other players do
# not see the command or the reply. One rules_line per rule, shown in this
# order (max 16). A rule longer than one chat line (63 characters) is split
# over several lines. No rules_line = "No rules have been set on this server."
# Applied live within ~1s of editing.
# Example:
# rules_line = 1. No cheating or exploiting bugs.
# rules_line = 2. No team killing or spawn killing.
# rules_line = 3. No racism, insults or spamming the chat.
# rules_line = 4. Listen to the admins.

# ============================================================================
# BF42 PLUS CLIENT-VERSION WARNINGS
# ----------------------------------------------------------------------------
# Each connecting client (vanilla or BF42 Plus) sends a version handshake the
# patch reads. It logs every client's version and saves it to player.txt (the
# "plus=" field, as maj.min.patch.build.proto, or "vanilla"). It then nudges
# two groups of players, each with two grey chat lines ending in
# "google: modb bf42 plus":
#   * No BF42 Plus  -> advised to INSTALL it, for bug fixes and added features.
#   * Plus older than the version set below -> warned to UPDATE for SECURITY.
# A player on the configured newest version (or newer) is left alone.
#
# How often (seconds) to repeat the warning for each player. The first one is
# sent shortly after they connect. 0 = no warning for that group (the version
# is still logged and saved to player.txt).
#   plus_warn_interval_s          players on a BF42 Plus older than below
#   plus_warn_vanilla_interval_s  players without BF42 Plus
# Read at server start (the version settings below too).
plus_warn_interval_s = 360
plus_warn_vanilla_interval_s = 360

# The current newest BF42 Plus version. A client strictly older than this
# (compared over major.minor.patch, then build, then proto) gets the security
# update warning. Defaults are today's newest release: v1.3.4, build 15,
# proto 2. When a newer Plus ships, just raise these and everyone behind it
# starts getting nudged to update — no rebuild needed.
plus_min_version = 1.3.4
plus_min_build   = 15
plus_min_proto   = 2
# The Plus version warnings are private grey chat lines: only the player
# concerned sees them (like the replies to !info, !rules and !mapvote).

# ============================================================================
# KICK CLIENTS BY VERSION (client_kick)
# ----------------------------------------------------------------------------
# Kicks clients by the version tag they send when they connect, with your
# own kick message. For example vanilla clients when the server needs a
# modded client (a changed game executable), or a client version with a
# game-breaking bug.
#
# Where the tag comes from: when a client connects, the server sends it a
# "connect accept" message and the client answers with a "connect accept ack":
# a small packet of exactly 8 bytes. Byte 0 is the connection number the game
# uses; the vanilla game does not use the other 7 bytes. A modded client
# executable can put its own tag in those 7 bytes, and the patch reads them:
#   * BF42 Plus writes "+" in byte 1 and its version (major, minor, patch,
#     build) in the next bytes. That is "plus" below.
#   * Another client mod can write its own tag byte in byte 1 (anything other
#     than 0 or "+"). That is "tag:" below. What it writes in bytes 2-7 is not
#     used; only BF42 Plus has a known version layout.
#   * Byte 1 = 0: a vanilla client (or a mod that adds no tag).
# The tag is one byte and the version numbers are 0-255 each: there is no room
# for a client name, so a rule uses the tag byte and not a name.
#
#   client_kick = <version> | <kick message>
#     version:  vanilla        every client without BF42 Plus (other client
#                              tags too: put tag: lines above it)
#               plus           every BF42 Plus client
#               plus 2.5       BF42 Plus 2.5 (any patch and build); also
#                              plus 2.5.1, plus 2.5.1b3. "plus" may be left out
#               plus <2.5      BF42 Plus older than 2.5
#               tag:0x45       a client that is not BF42 Plus and sends this
#                              tag byte (also tag:E or tag:69). The server log
#                              shows the tag of every such client that joins:
#                              "client tag 0x45 ... -> client_kick = tag:0x45"
#                              (remove plus from log_mute to see it)
#               (max 63 characters)
#     kick message: the reason the client gets with the kick (up to 255
#                   characters; a longer one is cut)
# The client is kicked at once when it joins, with the game's own kick; the
# message is the kick reason. A kicked player can try again but is kicked
# again. Repeat the line for more rules (max 16); the first rule that matches
# is used. Live: changes apply to the next clients that join.
# Safe against long tags: the game only reads the connect accept ack when
# the packet is exactly 8 bytes, so a client cannot send a longer tag; every
# conf value is cut to its maximum.
#
# Examples ("Nonexistent client" and its versions are made up):
#   client_kick = tag:0x45 | Nonexistent client is not supported on this server.
#   client_kick = vanilla | Vanilla BF1942 is not supported because of modding: download the Nonexistent client
#   client_kick = plus 2.5 | Nonexistent client 2.5 has game-breaking bugs. Update your Nonexistent client

# ============================================================================
# OTHER SETTINGS
# ----------------------------------------------------------------------------
# tracked_dump_enabled: true prints the state of every tracked object to the
# server console, many lines per frame. Debugging only: on a full server the
# log grows by gigabytes (it once filled a disk). Keep false.
tracked_dump_enabled = false

# Vehicle kill credit: a player who hit a vehicle gets the kill when, within
# this many seconds, the vehicle crashes, falls or burns out, or its occupants
# die that way (also after they bail out). Stock: only within 2 s, and never
# for the pilot of a plane that was shot and crashed.
#   vehicle_kill_credit_s          seconds after the last hit that still count;
#                                  0 = off (stock)
#   vehicle_kill_credit_teamkills  true: such a death also counts as a teamkill
#                                  when a teammate made the hit
vehicle_kill_credit_s = 10
vehicle_kill_credit_teamkills = false

# log_mute (FOR DEBUGGING): console lines whose tag (the word in [brackets] at
# the start) is in this list are not printed. At most 16 tags. Only matters with
# logging_enabled = true.
log_mute = artfix, tracked, dump, radius, rewind, posttest, soldier, bomb-rewind, bomb-posttest, emitter, bf42-spawn, chatpatch, plus, gamestart

# Fast join: while a player loads the map, the server sends the game state to
# that player faster (the stock game sends it at modem speed: up to ~50 s on a
# server with bots). When loading is done the player's own connection settings
# apply, as in the stock game.
#   join_boost_enabled  true / false
#   join_hz             packets per second while joining (0-1000)
#   join_packet_bytes   packet size while joining (64-16384; 0 = unchanged)
#   join_event_budget   game event bytes per packet while joining (0-16384)
join_boost_enabled = true
join_hz = 60
join_packet_bytes = 1200
join_event_budget = 1300
# Bot projectile crash fix: a bot that dies while its shell is still flying
# left a dangling pointer that crashed the server (stock bug). true = fixed.
ai_projectile_fix_enabled = true

# ============================================================================
# MAP VOTE
# ----------------------------------------------------------------------------
# Extra entries in the in-game map vote menu, after the maps.
#   mapvote_custom_enabled  true: add the mapvote_item entries below
#   mapvote_item = <menu text> | <action>    (max 16 lines)
#     actions: @bots_soft_off  no new bots or respawns; each bot leaves when
#                              it dies (see the timeout below)
#              @bots_off       all bots removed at once, no map reload
#              @bots_on        bots back on; the server fills up again
#              @restart_map    restart the current map
#              anything else   run as a server console command
#     Bots switched off stay off on the next maps and after a server restart
#     until they are turned on again (stored in bf42patch_bots.state).
#     The menu text is at most 63 characters.
#   Server console: admin.bots 0 / 1 and admin.botsSoftOff do the same.
mapvote_custom_enabled = true
mapvote_item = Turn off bots | @bots_soft_off
mapvote_item = Turn on bots | @bots_on

# Soft off time limit: after this many seconds the bots that are still playing
# are removed at once. 0 = no limit, bots only leave when they die.
# Server console: admin.botsSoftOffTimeout <seconds> changes it until the
# server restarts; this file is not changed (it stays the default).
bots_soft_off_timeout = 120

# Vote timing for the bot entries, in seconds. Map votes and kick votes keep
# the stock rules.
#   mapvote_bots_off_time : how long a @bots_off / @bots_soft_off vote runs
#   mapvote_bots_on_time  : how long a @bots_on vote runs
#                           (0 = the server's normal vote time, admin.votingTime)
#   mapvote_bots_off_wait : how long a player must wait before starting another
#                           bots-off vote (stock: 180 s for every vote)
#   mapvote_bots_on_wait  : the same for bots-on votes (0 = no wait)
# The bot votes have their own wait: a bot vote does not make a player wait
# for a map vote, and a map vote does not block a bot vote.
mapvote_bots_off_time = 0
mapvote_bots_on_time = 0
mapvote_bots_off_wait = 180
mapvote_bots_on_wait = 180

# Bot votes (@bots_off / @bots_soft_off / @bots_on entries, !botsoff, !botson)
# only on co-op maps. Bots normally only play co-op, so on other game modes
# (conquest, CTF, TDM, objective) these votes are refused with a private
# message to the player.
#   true (default) : bot votes only on co-op maps
#   false          : bot votes on every game mode
mapvote_bots_coop_only = true

# What a won vote for a normal MAP does:
#   false (default) : change to that map at once (stock behaviour)
#   true            : the round continues; the voted map is played next
# Server console: admin.mapVoteNextMap 1 / 0 changes it until the server
# restarts; this file is not changed (it stays the default).
mapvote_nextmap = false

# Chat map vote. A vote carries the map number in ONE byte, so the in-game vote
# menu can only hold 256 entries. With a longer map list the menu shows the first
# maps only (256 - mapvote_item lines - 1); the custom entries and one "chat map
# vote" entry follow. With fewer maps (all maps and mapvote_item lines fit in
# 256 entries) the menu is the normal list: no "chat map vote" entry and no
# "(!mapvote nr)" labels; !mapvote then simply starts a normal map vote.
# The other maps are still in the rotation and can be voted:
#   !mapvote <nr>    vote for map nr (1 = first line of the maplist)
#   !mapvote <name> [cq|ctf|tdm|coop|obj] [mod]
#                    by name; gamemode and mod are optional filters, e.g.
#                    !mapvote wake coop, !mapvote kursk cq dc. Several matches:
#                    a list with numbers (the mod is shown)
#   !mapvote         while a chat vote runs: vote yes
#   !showmv          shows the running vote (private)
#   !botsoff / !botson  start the vote of the bots off / on mapvote_item
#                    (same vote as in the menu; typed again = vote yes)
# A map past the menu is voted on the chat entry: the server says in chat which
# map it stands for. Picking that entry in the menu itself is refused.
# Map changes by name (admin.changeMap, bfsmd manager) are not affected.
mapvote_chat_enabled = true
# List the maps past the 256 entries too (after the chat entry), so players
# see every map. A menu click on one of them arrives as a lower number, so
# for those pairs (with 300 maps: #1-#47 and #254-#300) the menu shows
# "(!mapvote nr)" and a click is refused: vote them with !mapvote <nr>.
# false: only the first maps are listed, the rest is chat-only and unseen.
mapvote_menu_all_maps = true
mapvote_chat_label = Chat map vote (!showmv)
# Name who started a chat vote (!mapvote, !botsoff, !botson) in the messages
# to everybody and in !showmv. false: "Map vote started: ...". The server log
# always has the name.
mapvote_show_starter = false

# Team balance (when the server autobalance is on):
#   true (default) : balance on HUMAN players only. A joining player goes to
#                    the team with fewer humans; a human is only moved (on
#                    death) when one team has 2+ more humans. Bots are moved
#                    to even out the total, so bots leaving never moves humans.
#   false          : stock (bots and humans counted together)
teambalance_humans_only = true
)BF42CONF";
    fwrite(kDefault, 1, sizeof(kDefault) - 1, f);
    fclose(f);
    gfprintf(stderr, "[bf42patch] created default config: %s\n", g_conf_path_shared);
}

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
