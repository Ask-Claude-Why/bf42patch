#pragma once
/*
 * bf42patch — VEHICLE KILL CREDIT   (namespace killcredit)
 *
 * You shoot a plane, the pilot bails out and dies on landing — or the plane
 * crashes / burns out a few seconds later — and you get no kill. This section
 * makes the game credit those deaths to the player who shot the vehicle.
 *
 * Config (bf42patch.conf, live reload):
 *   vehicle_kill_credit_s         = 10     seconds a hit keeps counting; 0 = off
 *   vehicle_kill_credit_teamkills = false  also carry hits from teammates
 */

namespace killcredit {

/* Read the config and install the giveDamage / exitPlayer hooks. Called once
 * from the constructor, after latency::init(). */
void init();

/* Re-read the vehicle_kill_credit_* keys. Called by the shared config watcher
 * (latency::apply_config) on every file change. */
void reload();

} // namespace killcredit
