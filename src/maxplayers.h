#pragma once
/* bf42patch — game.serverMaxPlayers above 64 (maxplayers.cpp; conf max_players_limit, default 255). */
namespace maxplayers {
void init();
/* Per frame (chat.cpp hook_updateGameLogic, gs = GameServer*): with max_players set, puts it back when the
 * live value differs (a server started by bfsmd never runs game.serverMaxPlayers through the setter). */
void tick(void *gs);
}
