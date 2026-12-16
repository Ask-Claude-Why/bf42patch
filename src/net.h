#pragma once
/*
 * bf42patch — NETWORK / TICK PATCHES  (connection throughput limits)
 *
 * Several hard-coded network throughput limits, all tunable live via
 * bf42patch.conf. type-5 packet size / tick rate live in g_connectionTypes
 * (filled by a static initialiser in the game binary that runs AFTER our .so
 * constructor); the rest are immediates baked into .text.
 *
 * Because the type-5 table is populated post-constructor, the FIRST apply is
 * deferred to the __libc_start_main interposer (bf42patch.cpp). Live edits are re-applied
 * by the config watcher through reload().
 */

namespace net {

/* Read the net_* keys from the shared config into internal atomics. */
void read_config();

/* Write the current config values into the game image. Safe to call only once
 * the game's static initialiser has populated g_connectionTypes (i.e. from the
 * post-init interposer, or from reload() after the first apply). */
void apply();

/* Called by the config watcher on file change. Re-reads and re-applies, but
 * only after the initial post-init apply, so an early watcher tick can never
 * write the type-5 table before the game has populated it. */
void reload();

} // namespace net
