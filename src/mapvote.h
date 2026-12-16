#pragma once
/*
 * bf42patch — CUSTOM MAP-VOTE ENTRIES   (namespace mapvote)
 *
 * Adds extra entries to the in-game map vote (Insert key) that run an action
 * instead of changing the map, e.g. "Turn off bots" / "Turn on bots", and can
 * make a won map vote set the NEXT map instead of changing the map at once.
 *
 * How the stock map vote works (bf1942_lnxded.static, see addresses.h, mapvote):
 *  - The client has no map list of its own: on join, GameServer::sendMapList
 *    sends one MapEvent per maplist entry and the client appends each to its
 *    Setup map list. The vote menu shows that list; a vote is the list INDEX.
 *    The stock MapEvent ctor never sets the "add" flag the client checks, so
 *    stock (and older custom-entry patches) only listed entries by luck.
 *  - GameServer::castVote rejects an index >= the server's map-list size.
 *  - A won vote calls GameServer::changeMap(index) = setNextLevel + runNextLevel.
 *
 * What this module does:
 *  A  sendMapList: all real maps (flag set) + one MapEvent per custom entry,
 *     so the client lists them at index realCount + k.
 *  B  castVote: the index bound check allows realCount + customCount.
 *  C  changeMap(int): a custom index runs the entry's action. A real map index
 *     in nextmap mode only gets Setup::setNextLevel (no runNextLevel), so the
 *     round continues and the round end loads the voted map.
 *  D  gameStatusPreGame: clears GameServer::autoSpawnBots while bots are off,
 *     so the server is not filled with bots on the next maps either.
 *
 * Bots on/off is LIVE (no map reload):
 *   off: autoSpawnBots = 0, every bot is killed and handed to the game's own
 *        removal queue (deactivateBot + GameServer+0x478, destroyed by update).
 *   soft off: autoSpawnBots = 0; bots that are dead / not spawned leave now,
 *        every other bot leaves the moment it dies (checked each frame in
 *        gameStatusPreGame / gameStatusPlaying), so nobody sees bots vanish.
 *   on:  autoSpawnBots = 1; gameStatusPlaying refills the server with bots.
 *   The state is kept in bf42patch_bots.state (the server re-execs per map).
 *
 * Team balance (teambalance_humans_only = true, default): the stock autobalance
 * counts bots + humans, so bots leaving one team moved humans across. Now:
 *  G  setTeam team choice: humans go to the team with fewer HUMANS (team
 *     ratio applied, a tie keeps the requested team); bots: stock.
 *  H  killPlayer autobalance: a dying human only moves when the HUMAN counts
 *     differ by more than 1; a dying bot still evens out the total (stock).
 *
 * Actions (text after the '|'):
 *   @bots_off      bots off now (and on the next maps)
 *   @bots_soft_off bots off; each bot leaves when it dies
 *   @bots_on       bots on now
 *   @restart_map   reload the current map
 *   anything else  executed as a server console line, e.g. admin.restartMap
 *
 * Config (bf42patch.conf, live reload):
 *   mapvote_custom_enabled = true
 *   mapvote_item = Turn off bots | @bots_off       (one line per entry, in order)
 *   mapvote_nextmap = false     true: a won map vote sets the next map
 *   bots_soft_off_timeout = 120 soft off: bots still playing after this many s are removed, 0 = never
 *   mapvote_bots_off_time = 0   vote length (s) for @bots_off/@bots_soft_off, 0 = admin.votingTime
 *   mapvote_bots_on_time = 0    vote length (s) for @bots_on, 0 = admin.votingTime
 *   teambalance_humans_only = true
 *
 * Server console: admin.mapVoteNextMap [0|1], admin.bots [0|1], admin.botsSoftOff
 *
 * Vote menu cap / chat map vote: a vote carries the map index in ONE byte, so
 * the client can only vote for entries 0..255. The menu lists at most
 * 256 - items - 1 real maps, then the custom items, then one "chat map vote"
 * entry. !mapvote <nr|name> starts a vote for any map of the list: a map in the
 * menu gets a normal vote, a map past it gets a vote on the chat entry, which
 * stands in for that map (the server says which in chat; !showmv repeats it).
 * Picking the chat entry in the menu is refused. Map changes by name
 * (admin.changeMap, bfsmd) and the rotation are not affected.
 *   mapvote_chat_enabled = true
 *   mapvote_menu_all_maps = true  list the maps past 255 too; menu votes on an
 *                                 index two maps share are refused (!mapvote)
 *   mapvote_chat_label = Chat map vote (!showmv)
 *   mapvote_show_starter = false  name who started a chat vote in the messages
 */

namespace mapvote {

void init();     /* install the hooks; called once from the constructor */
void reload();   /* re-read the mapvote_* keys; called by the config watcher */

bool nextmap_mode();
void set_nextmap_mode(bool on);   /* console: live until a server restart, conf not written */
bool bots_on();
void set_bots(bool on);           /* live; main thread only */
void set_bots_soft();             /* soft off: each bot leaves when it dies; main thread only */
bool bots_leaving();              /* soft off still running */
bool humans_balance();            /* teambalance_humans_only */
int  soft_off_timeout();          /* bots_soft_off_timeout: s until a soft off removes the rest, 0 = never */
void set_soft_off_timeout(int s); /* console: live until a server restart, conf not written; main thread */

/* Chat map vote. The private reply lines go to the player who typed it. */
struct Reply {
    static constexpr int kLines = 6;
    char line[kLines][64];
    int n = 0;
    void add(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
};
void chat_mapvote(void *gs, int player, const char *name, const char *arg, Reply &r);  /* !mapvote [nr|name] */
void chat_showmv(void *gs, Reply &r);
void chat_botvote(void *gs, int player, const char *name, bool off, Reply &r);         /* !botsoff / !botson */                                                   /* !showmv */

} // namespace mapvote
