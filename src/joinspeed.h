#pragma once
/*
 * bf42patch — FAST JOIN / LOADING   (namespace joinspeed)
 *
 * When a client connects, the stock server puts the connection on connection
 * type 0 (the 56k-modem profile: 4 packets/s of 260 bytes) and caps game
 * events at 250 bytes per packet. The whole object database (every vehicle,
 * object and player — thousands of events on a full bot server) is sent at
 * that speed, about 1 KB/s, so a join takes 20-60 seconds of pure waiting.
 *
 * This section gives a joining client a fast "join profile" (rate, packet
 * size and event budget, all configurable) from the moment it connects until
 * it reports that it has loaded the map and the database (DatabaseCompleteAck).
 * Then the connection type the client asked for is applied, exactly as stock.
 *
 * Config (bf42patch.conf, live reload):
 *   join_boost_enabled  = true
 *   join_hz             = 60     packets per second while joining   (0 = type's rate)
 *   join_packet_bytes   = 1400   bytes per packet while joining     (0 = type's size)
 *   join_event_budget   = 1300   event bytes per packet while joining (0 = stock 250)
 */

namespace joinspeed {

/* Read config and install the hooks. Called once from the constructor. */
void init();

/* Re-read the join_* keys. Called by the shared config watcher. */
void reload();

} // namespace joinspeed
