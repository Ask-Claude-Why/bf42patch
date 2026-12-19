# bf42serverpatch 0.1-alpha

A server-side patch for the Battlefield 1942 1.61 dedicated server, on Linux
(`bf1942_lnxded.static`, loaded with `LD_PRELOAD`) and on Windows (`BF1942_w32ded.exe`, loaded
through a `winmm.dll` in the server folder). The game files are not changed. It has run without
problems on the test servers so far, but it has not been tested with many human players yet.

**Windows**: every feature of the Linux version is there too, except the network diagnostics
(`netdiag`); a few Linux-only settings do not apply (see [Windows](#windows)). The Windows
version is new: it has had short test runs with bots, and only about half an hour in game with
a player so far (stable in that time).

This is an alpha: see [TESTLIST.md](TESTLIST.md) for what has been tested (in game or on the
server only) and what has not been tested yet.

The server browser shows it as `v1.61 BSP 0.1-alpha`.

## Features

Every feature can be switched in `bf42patch.conf`; the conf explains each setting.

- **Ping compensation** for vehicles (tanks, planes, ships, bombs) and soldiers: hits land where
  the target was on the shooter's screen. The game itself only compensates soldiers; by default
  (`soldier_comp_mode = patch`) that is switched off and replaced by the patch's own rewind
  (soldiers and vehicles both capped by `max_rewind_seconds`, default 0.5 s = up to 400 ms
  ping), so a soldier in a vehicle moves with the vehicle.
  `engine` keeps the game's own soldier compensation. Per-vehicle-type limits. See the warnings
  below.
- **Network**: bigger update packets, a higher update rate, fast join while a player loads, a fix for
  the Flettner freeze, faster updates in listed vehicles.
- **More than 64 players**, up to 255 (`max_players_limit`). Tested with 100 bots; more than 64
  human players has not been tested yet.
- **Round fixes**: CTF time-out decided by captures (equal = draw), defenders win assault maps on
  time, a team without players does not lose the round when bots are switched off.
- **CTF flag fixes** (uuuzbf, see Credits) and a custom flag return time.
- **Stability and security fixes** from the community patch sets, see
  [below](#stability-and-security-fixes).
- **Crash fix**: a bot that dies while its shell is still flying no longer crashes the server
  (stock bug).
- **Vehicle kill credit**: a player who damaged a vehicle gets the kill when it crashes or burns
  out, or its crew dies from the fall after bailing out.
- **Artillery shells always visible**: manned artillery outside a player's view distance is still
  sent to that player, so its shells show up.
- **Map vote**: "Turn off bots" / "Turn on bots" entries (bots leave live, no map change), votes
  for any map of a long maplist from chat, optionally a won vote only sets the next map.
- **Team balance on humans only**: bots leaving do not move human players across.
- **Spectator** (while dead or spectating; the keys are the game's default bindings for move
  forward / back / left / right and the C key):
  - `C`: follow a player (on a server with free camera on, this leaves free-fly); pressed
    again: the next player
  - `D` / `A`: next / previous player (hold to scroll)
  - `W`: back to free-fly (free camera servers only)
  - `S`: bots in the follow list on / off (default on; a private chat line shows the state)

  Follow or free-fly and the bots on/off choice are kept per player in `player.txt`; a player who
  just joined starts at the map's normal camera.
- **Client mods**: BF42Plus tags (hidden welcome lines 6-10), BF1942 Enchanted tags, Plus version
  check with a warning, kick clients by version with your own kick message (`client_kick`, e.g. vanilla
  clients when the server needs a modded client executable, or a Plus version with a game-breaking bug).
- **Server browser**: version row `v1.61 BSP <version>`.
- **Admin**: player versions in `game.listPlayers`, crash reports (`bf42patch_crash.txt` in the server folder, the newest 1000 are kept), live
  conf reload, a launcher that can preload more libraries.

## Chat commands

The replies go only to the player who typed the command, and the command itself is not shown
to the others. Map and bot votes are announced to everybody as grey chat lines.

| Command | What it does |
|---|---|
| `!info`, `!com` | the patch's features / the command list |
| `!rules` | the server rules (`rules_line` in the conf) |
| `!comsettings` | the ping compensation settings: max rewind, latency, soldier settings and the max rewind per vehicle type |
| `!mapvote ...`, `!showmv`, `!botsoff`, `!botson` | map and bot votes, see [Map vote](#map-vote-long-map-lists-and-chat-votes) |

Debug / test commands, **off by default** (`debug_commands_enabled = false`, or live with
`admin.debugCommands 1`). While off, the text is normal chat.

| Command | What it does |
|---|---|
| `!pingcom` | the ping compensation settings |
| `!addping <0-400>` | stores an extra ping (ms) for yourself in `player.txt` (`addping=`). The patch adds no ping itself: this needs separate ping / lag injection software that reads `player.txt` |
| `!latency <0-200>` | added latency (ms) |
| `!hz on` / `!hz off` | faster updates in the listed vehicles |
| `!timers`, `!min <n>`, `!max <n>` | the hitbox timer randomizer (`!min` / `!max` change it for everybody) |

## Server console commands

These never write `bf42patch.conf` (it stays the default). Most last until the server restarts; `admin.bots` and `admin.botsSoftOff` are the exception: the bots on/off state is kept in `bf42patch_bots.state` and stays after a restart, the same as a won bot vote.

| Command | What it does |
|---|---|
| `admin.bots [0\|1]` | bots off / on now (and on the next maps) |
| `admin.botsSoftOff` | bots off; each bot leaves when it dies |
| `admin.botsSoftOffTimeout [s]` | soft off removes the remaining bots after this many seconds |
| `admin.mapVoteNextMap [0\|1]` | 1: a won map vote sets the next map instead of changing now |
| `admin.flagReturnTime [s]` | CTF flag return time, see below |
| `admin.debugCommands [0\|1]` | the debug chat commands on / off |
| `patch.privatemessage <id> <text>` | a private chat line to one player |

## Files

| File | What |
|---|---|
| `bf42patch.so` | the patch for Linux (prebuilt; attached to the GitHub release) |
| `bf42patch.dll`, `winmm.dll` | the patch and its loader for Windows (prebuilt; attached to the GitHub release) |
| `bf42patch.conf` | settings (tuned for an internet server); planes capped at 0.1 s, so ping is not compensated on planes (closest to vanilla dogfights) |
| `bf42patch.noplanecap.conf` | the same settings without the plane cap: planes are compensated like tanks and ships (up to 400 ms ping), which changes dogfights the most. Use it with `BF42_CONF=./bf42patch.noplanecap.conf`, or rename it to `bf42patch.conf` |
| `linux/bf1942_lnxded` | Linux launcher (in the Linux download: in the root): starts `bf1942_lnxded.static` with the libraries from `preload.config` |
| `linux/preload.config` | Linux (in the download: in the root): the libraries to preload, one per line (`bf42patch.so`, plus any others you add) |
| `windows/preload.config` | Windows (in the download: in the root): the libraries the loader loads, one per line (`bf42patch.dll`, plus any others) |
| `build-linux.sh`, `build-windows.sh` | build scripts, see [Build](#build) |
| `src/` | the source code, see [Source layout](#source-layout) |

## Install (Linux)

0. Make backups first. The patch does not change `bf1942_lnxded.static` (it patches the running
   server in memory only), but keep a copy anyway; when updating, also keep the old patch and conf:

   ```sh
   cp -p bf1942_lnxded.static bf1942_lnxded.static.bak
   [ -f bf42patch.so ]   && cp -p bf42patch.so bf42patch.so.bak
   [ -f bf42patch.conf ] && cp -p bf42patch.conf bf42patch.conf.bak
   ```

1. Copy `bf42patch.so`, `bf42patch.conf` and `preload.config` from the Linux download into the
   server folder (next to `bf1942_lnxded.static`). Every setting is explained in the conf. (In the
   source, the launcher and `preload.config` are in `linux/`.)
2. Rename the server's original launcher `bf1942_lnxded` (for example to `bf1942_lnxded.orig`;
   this is its backup) and copy the launcher `bf1942_lnxded` from the download in its place. Make it executable:

   ```sh
   mv bf1942_lnxded bf1942_lnxded.orig
   cp /path/to/download/bf1942_lnxded .
   chmod +x bf1942_lnxded
   ```

   To remove the patch, put the original back: `mv bf1942_lnxded.orig bf1942_lnxded`.

3. Start the server as usual (`./bf1942_lnxded +statusMonitor 1`, or through bfsmd). The launcher
   passes all arguments on. Server output goes to `server.log`; run `LOG= ./bf1942_lnxded ...` to
   keep it on the terminal.

To load other patches as well, add their `.so` files to `preload.config` (a path relative to the
server folder, or absolute). They are loaded in the order listed.

Without the launcher: `LD_PRELOAD=./bf42patch.so ./bf1942_lnxded.static +statusMonitor 1`.

Only the static server (`bf1942_lnxded.static`, 1.61) is supported.

## Windows

Everything except the network diagnostics (`netdiag`). On Windows:
- the chat commands `!info`, `!com` and `!rules`, and `private_commands`;
- the console commands `patch.privatemessage` and `admin.debugCommands`, typed in the server
  window or in a `.con` script such as `ServerSettings.con`;
- `console_window_full_access` (default on): a line typed in the server window may run every
  command, like `ServerSettings.con`. The stock server refuses most typed commands there with
  "Unauthorised method!" (for example `game.serverName`);
- the BF42 Plus version check (warnings, `client_kick`), the version in `game.listPlayers`,
  BF42Plus tags (`plus_*` keys), and more than 64 players (`max_players_limit`, `max_players`;
  `game.serverMaxPlayers` applies at once, as on Linux), and saving the version to `player.txt`;
- the map vote: `mapvote_item` entries (bots off, soft off, on, a console line), `mapvote_nextmap`,
  `!mapvote`, `!showmv`, `!botsoff`, `!botson`, the bot vote times and waits, team balance on
  humans (`teambalance_humans_only`), and the console commands `admin.bots`, `admin.botsSoftOff`,
  `admin.botsSoftOffTimeout` and `admin.mapVoteNextMap`;
- the hit registration: ping compensation for vehicles (bullets and bombs) and soldiers, with the
  same conf keys as on Linux (`vehicle_compensation_enabled`, `soldier_comp_mode`,
  `max_rewind_seconds`, the `vehicle_max_rewind_s.*` limits, ...) and `!pingcom`, `!comsettings`.
  Not on Windows: `soldier_bounding_radius` (the exe calculates the radius itself, as stock Linux
  does) and the obsolete `recorder_physics_node_enabled` / `broad_phase_inject_enabled`;
- the round winner fixes (`ctf_draw_fix_enabled`, `assault_team_fix_enabled`,
  `empty_team_no_loss_enabled`). The Windows exe has no `game.assaultTeam` command at all, so the
  assault maps' scripts could not set the defending team there; the patch adds the command
  (`game.assaultTeam` alone shows the value, `game.assaultTeam 1|2` sets it);
- the CTF flag fixes: a dropped flag lands on buildings, bridges and ships and stays above water
  (`flag_drop_on_objects_enabled`; on Windows a hook that does the same ray test as the Linux
  patch), the flag return time (`flag_return_time`, `admin.flagReturnTime`) and the countdown
  reset on every pickup (`flag_respawn_reset_enabled`);
- the vehicle kill credit (`vehicle_kill_credit_s`, `vehicle_kill_credit_teamkills`);
- the Flettner freeze fix and the update rate in listed vehicles (`netfix_engine_clamp`,
  `netfix_vehicle_hz`, `netfix_vehicle_hz_notify`, `netfix_vehicle_hz_list`) and `!hz`;
- the network rates (`net_*` keys), the fast join (`join_boost_enabled`, `join_hz`,
  `join_packet_bytes`, `join_event_budget`), the artillery ghosting fix (`art_fix_enabled`), the
  bot crash fixes (`ai_projectile_fix_enabled`, `ai_fire_memory_fix_enabled`), the spawn emitters on the dedicated
  server (`emitter_*`), the hitbox update timer (`hitbox_update_min_s`, `hitbox_update_max_s`,
  `!min`, `!max`, `!timers`) and the spectator camera on bots, with the debug commands `!addping`,
  `!latency` and `per_player_latency_enabled`;
- crash reports (`crash_report_enabled`): `bf42patch_crash.txt` in the server folder gets the
  exception (code, address), map, mod, players, registers, a backtrace and the raw stack with code
  addresses marked (`exe 0x...` in `BF1942_w32ded.exe`, `dll+0x...` in `bf42patch.dll`, other
  modules by name), the last 64 log lines and the loaded modules. The server then ends as before;
- the stability and security fixes (30 for the Windows exe, see
  [Stability and security fixes](#stability-and-security-fixes));
- live conf reload (logging, rules, `client_kick`, `console_window_full_access`, `mapvote_*`, the
  hit registration keys). The patch's messages, also the replies to the console commands, go to
`bf42patch.log` in the server folder: the server window shows only the game's own text.

Install: copy `winmm.dll`, `bf42patch.dll`, `bf42patch.conf` and `preload.config` (from the
Windows download; in the source: `windows/preload.config`) into the server folder, next to
`BF1942_w32ded.exe`.

How it loads: Windows loads `winmm.dll` from the exe's folder first. This `winmm.dll` passes every
call on to the real one in the Windows system folder, and in `BF1942_w32ded.exe` (only there) it
loads the libraries listed in `preload.config`, before the game starts. To remove the patch,
delete `winmm.dll`. The conf is read from the server folder (or `BF42_CONF`). Only
`BF1942_w32ded.exe` 1.61 is supported; on another exe the patch installs nothing and says so.

## Build

Linux, on the server itself (32-bit g++ needed, e.g. `apt install g++-multilib`):

```sh
sh build-linux.sh                         # -> build/linux/bf42patch.so
COPY_TO=/path/to/server sh build-linux.sh # and copy it into the server folder
```

Windows, with MinGW-w64 for 32-bit Windows: on Linux `apt install g++-mingw-w64-i686`, on Windows
the MSYS2 "MINGW32" shell with `pacman -S mingw-w64-i686-gcc` (then `CXX=g++`):

```sh
sh build-windows.sh                       # -> build/windows/bf42patch.dll and winmm.dll
```

The built-in conf (written when `bf42patch.conf` is missing) is made from `bf42patch.conf` by
both scripts.

## Source layout

| Folder | What |
|---|---|
| `src/common/` | shared by both builds: conf, logging, helpers, version, built-in conf |
| `src/features/` | the features (all built for Linux; the ported ones also for Windows) |
| `src/linux/` | Linux entry point, memory protection, the game addresses of `bf1942_lnxded.static` |
| `src/windows/` | Windows entry point, memory protection, the game addresses of `BF1942_w32ded.exe` |
| `src/windows/loader/` | the loader `winmm.dll` |

The game addresses have the same names on both (`addresses.h`); a feature is built for Windows
once all of its addresses are in `src/windows/addresses.h`. `platform_features.h` (in `linux/` and
`windows/`) lists which features a build has, so for example the chat commands of a feature that
is not ported yet are left out. Shared helpers: `common/hook.h` (function hooks with a byte check),
`common/engine.h` (calling the game's C++ functions on both compilers) and `engine_string.h` (a
game `std::string`, one per platform).

## Warnings

Ping compensation changes dogfight gameplay: hits are checked against where the target was on the
shooter's screen. When the rewind is large (a high cap and players with a high ping), high-ping
players get the advantage instead of low-ping players: a high-ping player hits where the target was
a moment ago, so a low-ping player can still be hit after already turning away or getting behind
cover on their own screen.

The rewind is the shooter's ping + `latency_vehicles_value` (0.1 s). That 0.1 s is not ping: it is
the delay the game itself builds in when it processes and shows the world (100 ms).

Planes are capped at 0.1 s by default (`vehicle_max_rewind_s.VTFighter`, `.VTDiveBomber`,
`.VTBomber`, `.VTLevelBomber`), so only that game delay is compensated, not ping: a pilot with 0 ping
no longer needs to lead, a pilot with ping leads for that ping only (in vanilla: ping + 100 ms).
A higher plane cap also compensates ping (0.3 = up to 200 ms) and changes dogfights more.
`bf42patch.noplanecap.conf` has no plane cap at all: planes then follow `max_rewind_seconds` like
every other vehicle.

The longest total rewind is `max_rewind_seconds` (default 0.5 s = up to 400 ms ping + that 100 ms).
Set `vehicle_compensation_enabled = false` to keep vanilla air combat.

`soldier_comp_mode = patch` (default) replaces a part of the game's own hit code and is new. It
may cause bugs, for example soldier hits that do not register or register where they should not.
If you see that, set `soldier_comp_mode = engine` (vehicles keep the patch's compensation) and
please report it.

## CTF flag return time

`flag_return_time` in the conf sets how long a dropped flag lies on the ground before it goes home
(0 = the mod's own value, stock 30 s). A map or mod can override it in its scripts with the console
command:

```
admin.flagReturnTime 45
```

- in a map's `init.con`: for that map only
- in the mod's startup scripts (`mods/<mod>/init.con`): for every map
- `admin.flagReturnTime -1` clears the override; without a number it shows the current value

## Map vote: long map lists and chat votes

The game sends the map number of a vote as one byte, so a client can only vote for menu
entries 0 to 255. With a longer maplist the entries after 255 wrapped around onto other maps
(a "Turn off bots" vote changed the map instead). When the maps and the `mapvote_item` entries
fit in 256 entries, the menu is the normal list (no chat entry, no `(!mapvote nr)` labels).
With a longer maplist the patch builds the vote menu like this:

- the first maps of the maplist (at most 256 minus the `mapvote_item` lines minus 1)
- the `mapvote_item` entries (for example "Turn off bots" / "Turn on bots")
- one "Chat map vote (!showmv)" entry (`mapvote_chat_label`)
- the maps past that (`mapvote_menu_all_maps = true`, default), so every map is visible

A menu click on entry 256 + N arrives at the server as N, so it cannot tell those two maps
apart. Both are listed as `name (!mapvote nr)`, and a menu click on them is refused: the player
gets a private chat line with the two map numbers to type. With 300 maps and 2 bot entries that
is #1-#47 and #254-#300;
#48-#253 can be voted in the menu as usual. `mapvote_menu_all_maps = false` lists only the
first maps (no refused entries; the rest can only be voted from chat).

Every map is still played in the rotation, and map changes by name (`admin.changeMap`,
the bfsmd manager) work for every map.

Players can vote for **any** map of the list from chat (`mapvote_chat_enabled = true`):

| Command | What it does |
|---|---|
| `!mapvote <nr>` | vote for map nr of the maplist (1 = the first line) |
| `!mapvote <name> [mode] [mod]` | vote by name; part of the name is enough. Mode: `cq` `ctf` `tdm` `coop` `obj`. Mod: part of the mod name. Several matches: a list with numbers |
| `!mapvote` | vote yes on the running chat vote |
| `!showmv` | shows the running vote (only to you) |
| `!mapvote help` | these explanations in game |
| `!botsoff` / `!botson` | start the "Turn off bots" / "Turn on bots" vote (the `mapvote_item` with `@bots_off`/`@bots_soft_off` or `@bots_on`); during that vote: vote yes |

Examples: `!mapvote 300`, `!mapvote kurs`, `!mapvote wake coop`, `!mapvote kursk cq dc`.

The messages do not say who started a vote ("Map vote started: #300 wake (COOP bf1942)");
set `mapvote_show_starter = true` to name the player. The server log always has the name.

A map that is in the menu gets a normal map vote. A map past the menu is voted on the
"Chat map vote" entry, which stands in for it: the server says in chat which map it is
(`!showmv` repeats it). Picking that entry in the menu yourself is refused. Everything else
works as for a vote from the menu: the game's own vote time, majority and the wait between
starting votes (stock 180 s per player; the bot votes use `mapvote_bots_*_wait`).

Bot votes only work on co-op maps (`mapvote_bots_coop_only = true`, the default); on other
game modes they are refused with a private message. Set it to `false` to allow them everywhere.

When a bots-off vote is won with `@bots_soft_off`, the bots leave as they die and the rest is
removed after `bots_soft_off_timeout` seconds (default 120). `@bots_off` removes them at once.

## Stability and security fixes

The patch includes stability and security fixes for the 1.61 server from the community patch
sets (SiMPLE, Team S.W.A.T) and newer ones: crashes and hangs from invalid network data, length
checks on the text and data fields of network messages, and server queries no longer list player
keyhashes. On by default (`stability_fixes_enabled`, read at server start).

Many server binaries in use already contain some of these fixes. A fix is only applied where the
server binary still has the stock 1.61 bytes; a fix that is already there is left as it is, and
where a binary has something else at that place the fix is skipped. The server log shows the
result, for example `[stability] 36 fixes: 20 applied, 16 already in the server binary, 0 skipped`.

On Windows (`BF1942_w32ded.exe` 1.61) the same problems were looked up in the Windows exe and
fixed there where it has them: 30 fixes (`[stability] 30 fixes: 30 applied`), including the death
bubble change (`death_bubble_crew_damage`). Some are not needed on Windows (that code already
checks, or works differently; the IP address byte order is already right there).

Changes you may notice:

- A vehicle in a death bubble (a zone with negative heal) is no longer destroyed: the crew takes
  the damage instead (`death_bubble_crew_damage = false` keeps stock).
- A player can no longer change kit while alive.
- Player names are cleaned up: control characters become spaces, no leading or trailing spaces,
  at most 2 spaces in a row, at least 2 characters (otherwise `BFPlayer`).
- Server queries no longer list player keyhashes.
- File downloads over the game connection are refused (the stock game does not use them).

## Credits

- **Stability and security fixes** by **Russ**, **tuia**, **henk (Arkyliën)** and **dierighty**
  (the SiMPLE and Team S.W.A.T patch sets for the Linux 1.61 server), with thanks.

- **CTF flag fixes** by **uuuzbf**: <https://github.com/uuuzbf/bf1942-patches>
  - dropped flags land on buildings, bridges and ships, and stay above water
    (`flag_drop_on_objects_enabled`)
  - the flag's return countdown restarts on every pickup (`flag_respawn_reset_enabled`)

  Used in `flagfix.cpp` with thanks. The static-server bytes of the flag-drop patch were corrected
  (`6a c0` → `31 c0`, as the patch's own comments describe).

## License

MIT License, Copyright (c) 2026 bf42serverpatch contributors. See [LICENSE](LICENSE).

Battlefield 1942 and its server are not part of this project and not covered by this license.
