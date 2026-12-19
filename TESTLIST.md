# bf42serverpatch 0.1-alpha: features and how to test them

Status: ✅ tested in game · 🔵 seems to work, not tested very well · 🟡 tested on the server only (log / query / gdb) · ⬜ not tested yet

Tests marked **(debug)** use the debug chat commands (`!pingcom`, `!addping`, `!latency`, `!hz`,
`!timers`, `!min`, `!max`). They are off by default: set `debug_commands_enabled = true`, run
or run `admin.debugCommands 1`. `!addping` and `!latency` only have an effect with
`per_player_latency_enabled = true`.

## Hit registration / ping compensation

| | Feature | Conf | How to test |
|---|---|---|---|
| ⬜ | Vehicle ping compensation: hits on tanks, planes, ships land where they were on your screen | `vehicle_compensation_enabled`, `max_rewind_seconds` | (debug) With high ping (`!addping 200` + a ping injection tool that reads player.txt, or a real 200 ms connection), shoot a moving tank or ship without leading: it should hit. Planes have their own cap (`vehicle_max_rewind_s.VTFighter` etc. = 0.1 s): at 200 ms ping you still lead them by the part of your ping above that, 100 ms less than in vanilla |
| ⬜ | Soldier ping compensation (patch's own history, total capped at `max_rewind_seconds`, default 0.3 s) replaces the game's own | `soldier_comp_mode = patch` | Shoot a running soldier with high ping without leading; compare with `soldier_comp_mode = engine` |
| ⬜ | Higher cap for soldiers too: `max_rewind_seconds = 0.5` compensates up to 400 ms ping on soldiers and vehicles; `soldier_max_rewind_s` caps soldiers only | `max_rewind_seconds`, `soldier_max_rewind_s` | 400 ms ping (ping tool), shoot a soldier running left-right without leading: hits with 0.5, misses with 0.3 |
| ⬜ | Sphere covers at least `swept_radius_min_s` (0.6 s): bomber gunner hits a fighter behind while the bomber turns | `swept_radius_min_s` | As a bomber gunner in a turn, shoot a fighter following you; compare with 0 |
| ⬜ | Soldier in a vehicle follows the vehicle's rewind (can't be shot out of the hull) | `soldier_comp_mode = patch` | Shoot a pilot / driver: hits only where the vehicle was, never beside it |
| ⬜ | Per-vehicle-type cap (planes 0.1 s by default = only the game's own 100 ms, no ping compensation on planes) | `vehicle_max_rewind_s.VT...` | (debug) With `!addping 150`, plane hits need a lead for your ping, as in vanilla; tanks still hit without lead |
| 🟡 | History length follows `max_rewind_seconds` (not a fixed 256 frames), resized live without a crash | `max_rewind_seconds` | Tested on the test server with ~1100 tracked objects: 1.0 → 64 samples, 5.0 → 256, 1000 → 1024 (limit), 0 / -3 → 32, `abc` → ignored; same server process, no crash |
| ⬜ | Gunner relative rewind: a gunner aims relative to their own moving vehicle | `gunner_relative_rewind_enabled` | As a bomber gunner, shoot a plane flying behind you |
| ⬜ | Co-moving rule: shooter and target moving together (same ship / convoy) | `comoving_tolerance_m`, `comoving_min_move_m` | Shoot someone standing on the same moving ship |
| ⬜ | Bomb compensation | `compensate_bombs_enabled` | Drop bombs on a moving tank with high ping |
| ⬜ | Swept hit radius (rewound vehicles stay in the hit test) | `swept_radius_enabled`, `swept_radius_min_s` | Covered by the vehicle test above |
| ⬜ | Added latency for everyone / per player (per player: debugging, off by default) | `latency_vehicles_value`, `per_player_latency_enabled` | (debug) `!latency 100`, `!addping 100`, reconnect: value kept (player.txt) |
| ⬜ | Dogfight warning in `!info` / `!pingcom` | – | (debug) Type `!info` and `!pingcom` |

## Network

| | Feature | Conf | How to test |
|---|---|---|---|
| ⬜ | Bigger update packets (1200 B), 20 Hz, 80 objects per tick | `net_packet_bytes` … `net_event_budget` | Busy map (Midway, 64 bots): fewer warping vehicles than vanilla |
| ⬜ | Fast join: 60 Hz / 1200 B while loading | `join_boost_enabled`, `join_hz` | Join time compared with the vanilla server |
| ⬜ | Flettner freeze fix (engine value clamp) | `netfix_engine_clamp` | Fly the Flettner hard: no freezes / rubber-banding |
| ⬜ | Faster updates in listed vehicles (30 Hz, Flettner) + `!hz on/off` | `netfix_vehicle_hz*` | (debug) `!hz` in the Flettner; `!hz off`, reconnect: still off. Not working for Desert Combat helicopters |
| 🟡 | Up to 255 players | `max_players_limit`, `max_players` | Tested with 100 bots. Still open: more than 64 **human** players |

## Round and game fixes

| | Feature | Conf | How to test |
|---|---|---|---|
| ⬜ | CTF time limit: most flag captures wins, equal = draw | `ctf_draw_fix_enabled` | CTF round ending on time with equal captures: draw |
| 🟡 | Assault maps: defenders win on the time limit (Omaha etc.) | `assault_team_fix_enabled` | Let the time run out on Omaha Beach: defenders win |
| 🟡 | Bots off doesn't end the map (empty team doesn't lose) | `empty_team_no_loss_enabled` | On conquest with the bot team holding no flags, turn bots off with `admin.bots 0` (bot votes are co-op only by default; or set `mapvote_bots_coop_only = false` and vote): map continues |
| 🟡 | Dropped CTF flag lands on buildings / ships, stays above water (uuuzbf) | `flag_drop_on_objects_enabled` | Die with the flag on a roof, a bridge, a ship, above water |
| 🟡 | Flag return countdown restarts on every pickup (uuuzbf) | `flag_respawn_reset_enabled` | Drop the flag, pick it up, drop it again: full countdown again |
| 🟡 | Custom flag return time + `admin.flagReturnTime` | `flag_return_time` | Set 10, drop the flag: home after 10 s. Also in a map's init.con |
| ⬜ | Artillery shells visible from artillery outside your view distance | `art_fix_enabled` | Second player fires artillery from far away (outside view distance): the shells are visible where they land |
| ⬜ | Bot projectile crash fix | `ai_projectile_fix_enabled` | Long bot rounds with artillery / tanks: no crash |
| 🟡 | Bot shot memory fix: "BotMain::reset hooked" and "bot reset: N remembered shot(s) removed" on Linux (Tobruk co-op) and Windows (El Alamein co-op), servers stay up | `ai_fire_memory_fix_enabled` | Tested without players: log lines, short bot runs |
| ⬜ | Bot shot memory fix: no more crash in BotMain::updateMemory (seen 2026-12-15 with 64 bots) | `ai_fire_memory_fix_enabled` | Long rounds with 64 bots on a co-op map |
| 🟡 | No crash when the bot manager is missing on a co-op map (crashed on Aberdeen, 2026-12-16): log "bot manager missing", the round runs | – | Co-op map change with 0 players (Aberdeen in the test list) |
| ⬜ | Emitter spawn fix | – | Maps with emitters (smoke / fire): no spawn errors |
| ⬜ | Vehicle kill credit: crash / burn / fall deaths credited to whoever damaged you | `vehicle_kill_credit_s` | Shoot a plane so it crashes: you get the kill |
| ⬜ | Hitbox timer randomizer + `!min` / `!max` | `hitbox_update_min_s`, `hitbox_update_max_s` | (debug) `!timers`, `!min 0.1` |

## Map vote, bots, teams

| | Feature | Conf | How to test |
|---|---|---|---|
| ✅ | "Turn off bots" / "Turn on bots" in the map vote | `mapvote_item`, `mapvote_bots_*` | Vote both; bots leave (soft off: when they die, max 120 s) and come back |
| 🟡 | Bots-off state kept over maps and restarts | `bf42patch_bots.state` | Bots off, change map / restart: still off |
| ⬜ | Won map vote sets the NEXT map (round continues) | `mapvote_nextmap` | Win a map vote: current round keeps going |
| 🟡 | Vote menu with >253 maps: bot entries and the "Chat map vote" entry stay below 256, so they never wrap onto a map | – | 300-map list: vote "Turn off bots": the map keeps running (gdb: 253/254 = bot entries, 255 = chat entry) |
| ⬜ | Short maplist (maps + bot entries fit in 256): normal menu, no "Chat map vote" entry, no `(!mapvote nr)` labels; `!mapvote <nr>` starts a normal map vote | `mapvote_chat_enabled` | Maplist of ~20 maps: open the vote menu, then `!mapvote 5` |
| ✅ | Maps past 255 listed in the menu as `name (!mapvote nr)` | `mapvote_menu_all_maps` | 300-map list: the menu shows #254–#300 after the chat entry; #1–#47 also carry `(!mapvote nr)` |
| ✅ | Click on a shared menu line (#1–#47 / #254–#300) refused: 3 private grey lines with both map numbers, no yellow message, no vote | `mapvote_menu_all_maps` | Click any `(!mapvote nr)` line in the menu |
| ⬜ | Click on "Chat map vote" in the menu refused: private grey lines, no vote | `mapvote_chat_label` | Pick "Chat map vote (!showmv)" in the menu |
| ✅ | `!mapvote <nr>`: vote for any map of the list; past the menu the vote runs on the "Chat map vote" entry | `mapvote_chat_enabled` | `!mapvote 300`, win the vote: wake loads (in game: #297 and #19 voted and loaded) |
| ⬜ | `!mapvote <name> [mode] [mod]`: part of the name is enough; several matches give a numbered list | `mapvote_chat_enabled` | `!mapvote kurs`, `!mapvote wake coop`, `!mapvote kursk cq bf` |
| ⬜ | `!mapvote` alone = yes on the running chat vote | – | Second player types `!mapvote` during a chat vote |
| ⬜ | Vote messages as grey chat lines for everybody (vote started, won, bots on/off), long ones split over 2 lines | – | `!mapvote 300` with a second player watching: grey, not yellow |
| ⬜ | `!botsoff` / `!botson` start the bots off / on vote from chat; typed during that vote = yes; "already off/on" when nothing to do | `mapvote_item` | `!botsoff`, second player `!botsoff`: bots leave. Then `!botson` |
| ⬜ | Bot votes refused on a non-co-op map (menu entry and `!botsoff`/`!botson`): "only for co-op maps"; `false` allows them | `mapvote_bots_coop_only` | Conquest map: vote bots off in the menu and with `!botsoff`. Co-op map: works |
| ⬜ | Vote messages don't name who started the vote, unless `mapvote_show_starter = true` | `mapvote_show_starter` | `!mapvote 300`: "Map vote started: ..."; set true: "NAME started a map vote: ..." |
| ⬜ | Bot vote again too soon: private grey line with the seconds left | `mapvote_bots_off_wait`, `mapvote_bots_on_wait` | Vote "Turn off bots" twice within 180 s |
| ⬜ | Team balance on humans only | `teambalance_humans_only` | Humans 4–1 with bots: the next dying human gets moved |
| ⬜ | Bot spectating / follow-bots camera (S key) | – | Spectate: S toggles bots in the follow list; kept on reconnect |

## Chat and console commands

| | Feature | How to test |
|---|---|---|
| ✅ | `!info`, `!com`, `!pingcom`, `!addping`, `!latency`, `!hz`, `!timers`, `!min`, `!max`: private (others don't see them) | (debug) Type each with a second player watching the chat |
| ⬜ | Debug commands off by default (`debug_commands_enabled`); `admin.debugCommands 1` switches them on, kept over map changes | `!min 0.1` with it off: normal chat, nothing changes. `admin.debugCommands 1`: works; change map: still on |
| ⬜ | `!comsettings`: private lines with ping-comp settings and the per-vehicle-type max rewind, grouped | Type `!comsettings`; change `vehicle_max_rewind_s.*` and type it again |
| ✅ | `!rules` from `rules_line` keys, private, 5 s cooldown | Add 2 `rules_line`, type `!rules` twice quickly: second ignored |
| ⬜ | `!showmv`, `!mapvote help`: private; `!mapvote` / `!showmv` 2 s cooldown | Type both with a second player watching the chat |
| 🟡 | Console: `admin.bots 0/1`, `admin.botsSoftOff`, `admin.botsSoftOffTimeout`, `admin.mapVoteNextMap`, `admin.flagReturnTime`, `admin.debugCommands`, `patch.privatemessage` | Run via bfsmd console / a .con file |

## Server browser, client mods

| | Feature | Conf | How to test |
|---|---|---|---|
| ✅ | Version row `v1.61 BSP 0.1-alpha` | `browser_version_tag` | Server info in the browser (vanilla client: is the server greyed out?) |
| ⬜ | BF42Plus tags on hidden welcome lines 6–10 | `plus_*` | Join with BF42Plus: mine markers / nametags as set; normal client sees only your 5 lines |
| ⬜ | BF1942 Enchanted tags `%SK`, `%IP` | `enchanted_skid_marks`, `too_high_speed_vertical_interpolation_fix` | Join with Enchanted, `enchanted_skid_marks = off`: no skid marks |
| ⬜ | BF42Plus version check + warning, kept in player.txt | `plus_min_version`, `plus_warn_interval_s`, `plus_warn_vanilla_interval_s` | Join with an old Plus version and without Plus: warning every 360 s; `plus_warn_vanilla_interval_s = 0`: no warning without Plus |
| ✅ | `client_kick`: a matching client (vanilla / Plus version) is kicked at once on join and sees the kick message; other clients stay; no Plus warnings for them | `client_kick` | `client_kick = vanilla \| test message` (or your Plus version), join: kicked, the client shows "test message". Join with a client that does not match: stays |
| 🟡 | `client_kick` bad input: version longer than 63 characters, message longer than 255, a 2000-character conf line, `tag:0`, `tag:+`: logged, no crash | `client_kick` | Put them in the conf, check the log, the server keeps running |
| 🟡 | `game.listPlayers` shows `version:1.61[+] plus:<ver>` | `listplayers_version_enabled` | bfsmd player list with one human (Plus and vanilla) |

## Admin / tools

| | Feature | How to test |
|---|---|---|
| 🔵 | Crash report without gdb (`bf42patch_crash.txt`) | Already worked on the internet server (161 reports) |
| 🟡 | Crash report with another library that has its own crash handler (a second library in `preload.config`): one report per crash, the other library's handler is left first (`crash_report_enabled`) | Preload both; log shows "another library's handler is first, left in place" |
| 🟡 | Stability fixes: the log shows "36 fixes: ... applied, ... already in the server binary, 0 skipped"; nothing is applied where the binary has other bytes | Tested: stock 1.61 binary (36 applied, maps load), Hit Registration Patch binary (20 applied, 16 present, map change) |
| 🔵 | Stability fixes in game: join, change map, change team, rename, radio messages; no crash, names cleaned up | Tested (first 19 fixes): join + map change with the client reconnecting. Still open: join with all 36, team change, rename, radio messages |
| ⬜ | Length checks in game: join, chat, long player name (32+ characters), weapon switch and zoom, enter and leave vehicles; no crash, nothing cut off that fits | Join with the client and play a round |
| 🟡 | Stock 1.61 binary (no Hit Registration Patch): server starts and loads maps; `soldier_bounding_radius` is not used (log line) | Start with the stock `bf1942_lnxded.static` |
| ⬜ | Death bubble on a vehicle: the crew takes damage, the vehicle is not destroyed (`death_bubble_crew_damage`) | Drive a vehicle into a death bubble |
| 🟡 | Generated conf (no bf42patch.conf): byte for byte the same as release/bf42patch.conf (emitter keys, netdiag_enabled = false) | Start with BF42_CONF pointing to a missing file, compare md5 |
| ⬜ | Live conf reload (most settings, ~1 s) | (debug) Change `hitbox_update_max_s`, check `!timers` |
| 🟡 | Launcher + `preload.config` | Tested with a stand-in binary; start the real server with it |
| ⬜ | Chat commands after the Windows port changes (shared hook installer, game strings): `!info`, `!rules`, `!mapvote`, `!comsettings` on Linux | Join, type the commands |

## Windows (BF1942_w32ded.exe 1.61)

| | Feature | How to test |
|---|---|---|
| 🟡 | Loader `winmm.dll`: loads the libraries from `preload.config` into `BF1942_w32ded.exe`, the server starts and opens its ports | Tested: log "[loader] loaded bf42patch.dll", UDP 14567 open |
| 🟡 | `bf42patch.dll`: recognises the 1.61 exe, conf next to the exe (created when missing) | Tested: log lines, conf created in the server folder |
| ⬜ | Loader in `DedicatedServer.exe`: loads nothing there, the server it starts gets the patch | Start the server through `DedicatedServer.exe` |
| 🟡 | Chat and frame hooks installed (`[chatpatch] hook installed`, `[gamestart] update hook installed`), server keeps running | Tested: log lines, server up |
| 🟡 | Live conf reload on Windows (`rules_line` added: "!rules: 1 line(s)") | Tested: log line |
| 🟡 | Console commands on Windows: `admin.debugCommands [0\|1]`, `patch.privatemessage <id> <message>`, typed in the server window and in `ServerSettings.con`; wrong input gives the usage line | Tested without players: replies in `bf42patch.log` |
| ⬜ | `patch.privatemessage` reaches the player on Windows | Join, send yourself a message from the server window |
| 🟡 | `console_window_full_access` on Windows: typed `game.serverName "x"` works; set to false (live) it is refused again with "Unauthorised method!" | Tested without players |
| 🟡 | More than 64 players on Windows: typed `game.serverMaxPlayers 100` -> server and browser query 100; 300 -> 255 | Tested without players: log + status query |
| ⬜ | More than 64 players on Windows with real joins (or bots) past 64 | Fill the server |
| ⬜ | BF42 Plus version on Windows: "[plus] player N" line on join (unmute `plus` in log_mute), warnings, `client_kick`, `game.listPlayers` shows `version:1.61+ plus:...` | Join with and without Plus, type `game.listPlayers` in the server window |
| ⬜ | BF42Plus tags on Windows: the welcome lines with the tags reach the client | Join with Plus, check the tagged features |
| ⬜ | Client join on the Windows server with the patch loaded | Join over LAN |
| ⬜ | `!info`, `!com`, `!rules` on Windows: private grey replies; `private_commands` hidden | Join, type the commands |
| 🟡 | Map vote hooks on Windows: "[mapvote] hooks installed (...) OK", all sites matched | Tested: log line |
| 🟡 | Bots on/off live on Windows: `admin.bots 0` removes all 32 bots on Wake co-op, `admin.bots 1` refills; twice in a row; `admin.botsSoftOff` with `admin.botsSoftOffTimeout 20` removes the rest after 20 s | Tested without players: log + `game.listPlayers` |
| 🟡 | `admin.mapVoteNextMap 0/1` on Windows | Tested: log lines |
| ⬜ | Map vote menu on Windows: the maps, the `mapvote_item` entries and the chat entry are listed; voting an entry runs its action (bots off/on, a console line) | Join, open the vote menu, vote |
| ⬜ | Map vote on Windows: a won map vote changes the map; with `mapvote_nextmap = true` it sets the next map and the round continues | Join, vote a map with each setting |
| ⬜ | `!mapvote`, `!showmv`, `!botsoff`, `!botson` on Windows; bot votes use `mapvote_bots_*_time` / `_wait` | Join, type the commands |
| ⬜ | Team balance on humans on Windows (`teambalance_humans_only`): joining humans go to the team with fewer humans; autobalance on death moves humans only on a human imbalance | Join with bots on, autobalance on |
| 🟡 | Hit registration hooks on Windows: hooks 1, 2, 2b, 3, 3b, 4, 5, 7, 8 "OK" in `bf42patch.log` | Tested: log lines |
| 🟡 | Hit registration on Windows with 32 bots on Wake co-op: objects recorded (vehicles, soldiers), vehicle types read (Destroyer, DiveBomber, Fighter, LightTank), bullet rewinds, bomb rewinds, in-vehicle soldier rewinds, radius growth; live conf reload; server stays up | Tested without players: debug lines in the log |
| ⬜ | Hit registration on Windows with a human shooter: hits on moving vehicles and soldiers at ping; `!pingcom`, `!comsettings` | Join over LAN (with added ping), shoot bots |
| ⬜ | Hit registration on Linux after the Windows port changes (shared vtable helpers, recorder split) | Join the Linux server, shoot moving vehicles and soldiers |
| ⬜ | Map vote on Linux after the Windows port changes (shared hook installer, list and string helpers): menu entries, bots off/on, `!mapvote`, team balance | Join the Linux server, vote |
| 🟡 | CTF time-out on Windows: Wake CTF with `game.timeLimit 1`, "captures 0 - 0 -> draw", round ends normally | Tested without players: log lines |
| 🟡 | `game.assaultTeam` on Windows (the exe has no such command; the patch adds it): shows the value, `game.assaultTeam 2` sets it, bad input gives the usage line; Omaha Beach's scripts set it (1 and 2 logged) | Tested without players: log lines |
| ⬜ | Assault time-out on Windows: the defending team wins when the time runs out on Omaha Beach | Play Omaha Beach to the time limit |
| ⬜ | Empty team on Windows (`empty_team_no_loss_enabled`): conquest map, `admin.bots 0`, the map keeps running | Conquest map with bots, turn them off with no humans on one team |
| 🟡 | `admin.flagReturnTime` on Windows (show / set per map); level path read ("bf1942/levels/Wake/") | Tested: log lines |
| ⬜ | Flag pickup on Windows restarts the return countdown (`flag_respawn_reset_enabled`) | Join a CTF map, drop the flag, pick it up again near the end of the countdown |
| 🟡 | Flag drop on objects on Windows: hook installs on Bocage CTF; the ray test, terrain height and water level it uses were checked under 32 bots on Wake co-op (ships, a plane, a passenger on a ship: right heights, own vehicle skipped) | Tested without players: log lines |
| ✅ | Flag drop on objects on Windows in game (user, Bocage CTF, 2026-12-19): die with the flag on a roof, a bridge, a ship, in the water; the log says `[flagfix] flag dropped at ...: put on an object / the water / the terrain` | Join a CTF map on the Windows server |
| 🟡 | Vehicle kill credit on Windows with 32 bots on Wake co-op: "vehicle hit ... remembered", bail-out marked, environment damage credited | Tested without players: log lines |
| ⬜ | Vehicle kill credit on Windows with a human shooter: kill shown in the kill feed and the score | Join, shoot a vehicle so its crew crashes or bails out |
| 🟡 | Netfix hooks on Windows: "engine value clamp ... on", "30 Hz in listed vehicles: on"; server up 8 minutes with 32 bots | Tested: log lines (the hooks run only for client connections) |
| ⬜ | Netfix on Windows with a client: listed vehicle (set `netfix_vehicle_hz_list` to a vehicle of the map) gets the higher rate, the client is told | Join, enter the listed vehicle, check the rate (netdiag or the log) |
| 🟡 | Crash report on Windows: an access violation in a new thread and on the game thread both write `bf42patch_crash.txt` (exception, map, mode, players, registers, backtrace into the exe, stack, log lines, modules); the server then ends | Tested: forced crashes |
| 🟡 | Stability fixes on Windows: "30 fixes: 30 applied"; server runs with 32 bots on Wake co-op (weapons fire, round end with `game.timeLimit 1`, map change) | Tested without players: log line, 6 minutes, no crash |
| ⬜ | Death bubble on Windows: a vehicle in a negative-heal zone is not destroyed, its crew takes damage | Drive into a death bubble (a map with one) |
| ⬜ | Stability fixes on Windows in game: join, change map, change team, rename (names cleaned up), radio messages; no "second create player ignored" for a normal join | Join over LAN, play a round, change team and name |
| 🟡 | Network rates on Windows: "[net] applied: type5 1200 bytes @ 20 Hz \| 80 ghosts/tick \| event budget 250" | Tested: log line |
| ⬜ | Network rates and fast join on Windows with a client: the join loads faster (`join_boost_enabled`), the rate drops back after the join | Join over LAN with the setting on and off |
| 🟡 | Fast join hooks on Windows: "setConnectionType OK \| handleGameEventManagerEvent OK \| GameEventManager::transmit OK" | Tested: log line (the hooks act only on client joins) |
| 🟡 | Artillery ghosting fix on Windows with bots on El Alamein co-op: enter / exit / getRelevantObjects hooks OK, a bot in an artillery seat is marked (`hasArt=1`) | Tested without players: log lines |
| ⬜ | Artillery ghosting fix on Windows in game: artillery shells hit targets far away that only the spotter sees | Join, fire artillery at a spotted target |
| 🟡 | Bot projectile crash fix on Windows: "Projectile destructor hooked (vtable 0x00702b28 [3]) OK"; bots fire for 10+ minutes on El Alamein co-op without a crash | Tested without players |
| 🟡 | Spawn emitters on Windows: "3/3 patches applied" | Tested: log lines (stock maps have no spawn emitters) |
| ⬜ | Spawn emitters on Windows with a mod that has them (e.g. a wreck that spawns a raft) | Run such a mod, destroy the object |
| 🟡 | Hitbox update timer on Windows: "hitbox update timer: 0.100-0.300 s"; bots play El Alamein co-op without a crash | Tested without players: log lines |
| ⬜ | Hitbox update timer on Windows in game: `!timers`, `!min`, `!max` change it live | Join, turn on `admin.debugCommands 1`, type the commands |
| 🟡 | Spectator camera on bots on Windows: "8/8 hooks installed" | Tested: log line |
| ⬜ | Spectator camera on bots on Windows: a spectator can follow bots, the death camera works | Join, spectate with bots on the server |
| ⬜ | `!addping`, `!latency`, `!hz`, `per_player_latency_enabled` and the Plus version in `player.txt` on Windows | Join, turn on `admin.debugCommands 1`, type the commands |
| ⬜ | Linux after the Windows port of net, fast join, artillery, bot projectile, emitter, timer and spectator (shared code changed) | Run the Linux server with bots, then join |
| 🟡 | Round winner fixes, flag fixes, kill credit, netfix, crash report and stability fixes on Linux after the Windows port changes: all hooks and patches install ("36 fixes: 20 applied, 16 already"), bots on co-op give kill-credit events, server stays up | Tested without players: log lines |
| ⬜ | The same on Linux in game: CTF time-out, flag drop on a building, Flettner | Join the Linux server |
