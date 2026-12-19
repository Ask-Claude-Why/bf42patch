#pragma once
/*
 * bf42patch — MOBILE / VEHICLE PING COMPENSATION   (namespace latency)
 *
 * Adds ping compensation to mobile objects (vehicles, PCOs), mirroring
 * BFSoldier::getLatencyPosition / BFSoldier::handleUpdate. Tracked object
 * positions are recorded into a ring buffer each tick and rewound to the
 * shooter's view at collision time.
 *
 * NOTE ON SCOPE (Linux): init() also starts the process-wide config watcher thread.
 * That watcher is shared — it drives net::reload(), chat::load_private_commands()
 * and read_logging_flag() as well as this section's own keys. It lives here for
 * historical reasons (this was the first part to need live reload); it could
 * move to config.cpp.
 *
 * PORTING NOTE: the watcher polls the config file (~1s) rather than using
 * inotify, so it is already portable. The hooks use mprotect via install_hook()
 * — that is this section's only OS-specific call.
 */

namespace latency {

/* Install the position-recorder and collision hooks, read the config, and start
 * the shared config-watcher and eviction threads. Called from the constructor. */
void init();

/* Read this section's keys from bf42patch.conf again. On Linux the watcher
 * started by init() calls it; on Windows main.cpp's reload_conf (driven by
 * common/conf_watch.cpp) does, and init() starts no watcher. */
void reload();

/* Status accessors for the !pingcom chat command. Read live values. */
float report_max_rewind_s();     /* effective rewind cap, seconds   */
float report_added_latency_s();  /* added latency on top of ping, s */
bool  report_enabled();          /* ping-comp master switch         */
int   report_settings(char (*out)[64], int max);  /* !comsettings lines */

} // namespace latency
