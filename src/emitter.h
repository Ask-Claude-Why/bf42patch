#pragma once
/*
 * bf42patch — EMITTER SPAWN FIX
 *
 * Enables emitter-based object spawning (e.g. a wreck spawning a raft via a
 * spawn EffectBundle) on the dedicated server, which normally suppresses
 * particle/effect emitters. Reimplements Emitter::handleMessage, forces
 * mDebugNoParticles on, and NOPs the dedicated-server playEffect guard.
 *
 * Toggle: emitter_enabled = true|false in bf42patch.conf
 *         Read once at startup: the patch installs .text hooks/NOPs, so
 *         disabling it takes effect on the next server restart (when disabled,
 *         the stock functions run untouched).
 *
 * Debug:  emitter_debug_enabled = true|false in bf42patch.conf (default false)
 *         Gates the verbose per-spawn debug lines. Startup status lines still
 *         go through the master logging_enabled switch.
 */

namespace emitter {

/* Read config, and if emitter_enabled install the handleMessage hook,
 * mDebugNoParticles poke and playEffect NOP. Called once from the constructor. */
void init();

} // namespace emitter
