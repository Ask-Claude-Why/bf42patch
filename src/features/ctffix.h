#pragma once
/* bf42patch — round winner fixes (ctffix.cpp): CTF time limit by flag captures (equal = draw),
 * assault maps (game.assaultTeam), conquest teams without players do not lose. */
namespace ctffix {

void init();

/* Per frame (chat.cpp's frame hook), gs = GameServer: writes the assault team set by
 * game.assaultTeam into the server. Does nothing on Linux. */
void tick(void *gs);

#ifdef _WIN32
/* game.assaultTeam <1|2|0> (the Windows exe has no such command). false when the fix
 * is off (assault_team_fix_enabled = false). */
bool set_assault_team(int team);
int  assault_team();
#endif

} // namespace ctffix
