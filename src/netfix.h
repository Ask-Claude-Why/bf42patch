#pragma once
/* bf42patch — network fixes for vehicles (netfix.cpp): engine value clamp (Flettner freeze) and a higher
 * update rate for players in listed vehicles (helicopters). */
namespace netfix {
void init();

/* The configured rate in listed vehicles (netfix_vehicle_hz; 0 = feature off). */
int  vehicle_hz();
/* A player's !hz choice (default on). Main thread only (chat handler). */
bool player_vehicle_hz(int id);
/* Apply a player's !hz choice now. The persistent copy (player.txt, by CD-key hash) is written by the caller
 * via bf_patch::setVehicleHz; runtime_only = the player has no hash, keep it by id until they reconnect. */
void set_player_vehicle_hz(int id, bool on, bool runtime_only);
/* The update rate the server sends this player right now (connection +0x0c), and the name of the vehicle
 * (root template) the player is in, "" if none known; -1 if the player has no connection seen yet. */
int  player_current_hz(int id, const char **vehicle);
}
