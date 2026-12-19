#pragma once
/*
 * bf42patch — BF42 PLUS CLIENT-VERSION DETECTION / WARNING / PERSISTENCE
 *
 * Hooks the client-handshake path to read each connecting client's BF42 Plus
 * version, persists it to player.txt, and periodically nudges players running
 * an outdated Plus (or no Plus at all) with a private chat line.
 *
 * Config keys (bf42patch.conf): plus_warn_interval_s,
 * plus_warn_vanilla_interval_s, plus_min_version, plus_min_build, plus_min_proto.
 */

namespace plusver {

/* Runs once per server frame, from the game-start section's
 * hook_updateGameLogic. Emits periodic out-of-date warnings. */
void tick();

/* Install the handshake trampoline. Called once from the constructor. */
void install_hook();

/* Read the plus_* keys from the given config file. Called from the
 * constructor; re-callable to re-read. */
void load_config(const char* path);

/* What the client with this player id reported at connect: returns false if no handshake was seen for the id.
 * has_plus = BF42 Plus client; ver = "1.3.4b15" for Plus, "" for vanilla. Any thread. */
bool client_version(int id, bool *has_plus, char *ver, unsigned n);

/* Re-read the client_kick keys (config watcher; logs only on a change). */
void reload_kick(const char *path);

} // namespace plusver
