#pragma once
/*
 * bf42patch — FOLLOW-BOTS SPECTATOR CAMERA   (namespace bf_patch)
 *
 * Free-fly and follow spectator modes, per-player bot toggling, and the
 * persistent player settings store (player.txt) keyed by CD-key hash.
 *
 * In-game keys while spectating:
 *   W+C  enter/exit free-cam (360 degree free-fly camera)
 *   C    next player (follow mode, or navigate in free-cam)
 *   A    previous player (hold to scroll back)
 *   D    next player (hold to scroll forward)
 *   S    toggle bots in spectate targets (persists on reconnect)
 *
 * Hooks are installed with a byte-pattern check; a mismatch logs a single
 * warning to stderr and that hook is skipped rather than corrupting code.
 *
 * NOTE ON THE PLAYER SETTINGS STORE: PrefsStore / g_prefs and kSettingsFile
 * stay internal to spectator.cpp; init() loads it. Exposing the store would
 * mean leaking the whole PrefsStore class through this header.
 *
 * PORTING NOTE: the hook installer uses mprotect (via the shared set_prot).
 * The generated trampolines are x86 machine code, portable between the two
 * 32-bit x86 dedicated servers.
 */

namespace bf_patch {

/* Load the persistent player settings from player.txt, then install every
 * spectator hook. Called once from the constructor.
 *
 * Equivalent to the old constructor pair:
 *     bf_patch::g_prefs.load(bf_patch::kSettingsFile);
 *     bf_patch::installAllHooks();
 */
void init();

/* ── Persistent per-player settings, keyed by CD-key hash ─────────────────
 * Each of these merges one field into a player's record without disturbing
 * the others, refreshing name/ip along the way. Called from the chat handler
 * (!addping, !latency) and from plusver's version detection. */

/* Merge name/ip/addping into a player's record. Used by !addping. */
void setAddPing(const char* keyhash, const char* name,
                const char* ip, int addping_ms);

/* Persist a player's BF42 Plus version string (or "vanilla"). Used by plusver. */
void setPlusVersion(const char* keyhash, const char* name,
                    const char* ip, const char* plus);

/* Set a player's per-player compensation latency, in seconds.
 * Used by the !latency command. */
void setLatency(const char* keyhash, const char* name,
                const char* ip, float latency_s);

/* Get a player's compensation latency in seconds, or `fallback` if the player
 * has no stored value. Used by !latency and the ping-comp math. */
float getLatency(const char* keyhash, float fallback);

/* A player's choice for the higher update rate in listed vehicles (netfix_vehicle_hz), set by !hz.
 * getVehicleHz returns `fallback` if the player has no record. */
void setVehicleHz(const char* keyhash, const char* name, const char* ip, bool on);
bool getVehicleHz(const char* keyhash, bool fallback);

} // namespace bf_patch
