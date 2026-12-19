#pragma once
/*
 * bf42patch — GAME ADDRESSES: BF1942_w32ded.exe 1.61 (Windows)
 *
 * The Windows counterpart of linux/addresses.h, with the same names. A feature
 * is built for Windows only when all of its addresses are here. Found with the
 * symbol list in output2 (bf1942_w32ded_symbols.csv) and checked by hand.
 */

#include <cstddef>
#include <cstdint>

namespace bfaddr {

/* The exe this table is for: BF1942_w32ded.exe 1.61 (19 Oct 2004),
 * md5 1f75eb8b55ab5bb4d6782dd6f3be2e45. Checked at start from the PE header;
 * on any other exe no feature is installed. */
namespace exe {
constexpr std::uint32_t timeDateStamp = 0x417565a6;
constexpr std::uint32_t sizeOfImage   = 0x0039b000;
constexpr std::uintptr_t imageBase    = 0x00400000;
}

/* The game's std::string (Microsoft, code in BFCPRT.dll): import table slots
 * of basic_string(const char*) and ~basic_string(), for engine_string.h. */
namespace engine {
constexpr std::uintptr_t stringCtorImport = 0x006d9098;
constexpr std::uintptr_t stringDtorImport = 0x006d908c;
}

/* chat.cpp. All checked against the code of handleChatMessage, which calls
 * each of them. (output2 names 0x455000 getClient: that is the map lookup
 * inside it; getClient is 0x455560.) */
namespace chat {
constexpr std::uintptr_t handleChatMessage = 0x004558a0;   /* thiscall(ChatMessage const&), ret 4 */
constexpr unsigned char  kHandleChatMessageCode[6] = {0x81, 0xec, 0x78, 0x01, 0x00, 0x00}; /* sub esp,0x178 */
constexpr std::uintptr_t getClient    = 0x00455560;   /* GameServer::getClient(int)        */
constexpr std::uintptr_t addStringMsg = 0x00479980;   /* StringManager::addStringMsg       */
constexpr std::uintptr_t beginEvent   = 0x00406f40;   /* EventLogger::beginEvent           */
constexpr std::uintptr_t addParamStr  = 0x00406670;   /* EventLogger::addEventParam(s, s)  */
constexpr std::uintptr_t addParamInt  = 0x00406730;   /* EventLogger::addEventParam(s, int)*/
constexpr std::uintptr_t endEvent     = 0x004065f0;   /* EventLogger::endEvent             */
constexpr std::uintptr_t setup        = 0x00747278;   /* Setup*                            */
constexpr std::uintptr_t mainConsole  = 0x00775610;   /* console with the print function   */

constexpr std::size_t stringMgrOffset   = 0x2c;   /* ClientConnection -> StringManager* */
constexpr std::size_t eventLoggerOffset = 0xa18;  /* *setup -> EventLogger*             */
constexpr std::size_t consolePrintSlot  = 0x0c;   /* mainConsole vtable: print(string)  */
}

/* Server console (windows/console_bridge.cpp). Checked against the code of
 * registerConsoleObjects and ConsoleObjectBaseImpl::execute; every caller of
 * registerConsoleObjects passes ecx = 0x775780. */
namespace console {
constexpr std::uintptr_t mainConsoleObjects     = 0x00775780;   /* ConsoleObjects singleton */
constexpr std::uintptr_t registerConsoleObjects = 0x0055fc60;   /* thiscall(list&), ret 4   */
constexpr std::uintptr_t baseExecute            = 0x0055ff20;   /* ConsoleObjectBaseImpl::execute */
/* In the console's key handler (0x55a380), on Enter: "push 0" = the last argument
 * of the line runner (vtable +4, 0x559e30), "from a script"; 1 = access mask 7. */
constexpr std::uintptr_t keyEnterScriptArg      = 0x0055a3c1;   /* 6a 00 */
}

/* The game's main(argc, argv, envp), cdecl: the CRT calls it after the static
 * initialisers (console singleton built), before any script runs. */
namespace gamemain {
constexpr std::uintptr_t main = 0x00403620;
constexpr unsigned char  kMainCode[6] = {0x81, 0xec, 0x40, 0x0b, 0x00, 0x00};   /* sub esp,0xb40 */
}

/* Server frame hook. */
namespace gamestart {
constexpr std::uintptr_t updateGameLogic = 0x00478210;   /* thiscall(float), ret 4 */
constexpr unsigned char  kUpdateGameLogicCode[10] = {0x55, 0x57, 0x8b, 0xf9, 0x8a, 0x87, 0x00, 0x01, 0x00, 0x00};
}

/* Player lookup (features/playerinfo.h). PB_getPlayerInfo takes the id in ecx and
 * the buffer in edx (fastcall); same buffer layout as Linux (name +0, hash +0x21,
 * "ip:port" +0x42). Returns 1 / 0. */
namespace playerinfo {
constexpr std::uintptr_t PB_getPlayerInfo = 0x0043d900;
}

/* BF42 Plus client version (features/plusver.cpp). */
namespace plusver {
/* NetServer::handleConnectAcceptAck(packet), thiscall, ret 4: byte 0 = player id,
 * state 1 -> 2, setConnectionId (0x5b3280). The CSV names 0x57fb70: wrong. The
 * hook goes on the entry (push ecx ; mov eax,[esp+8]) and reads the packet arg. */
constexpr std::uintptr_t ackHandler = 0x0057fd40;
constexpr unsigned char  kAckHandlerCode[5] = {0x51, 0x8b, 0x44, 0x24, 0x08};
/* GameServer::kickPlayer(int id, const char *reason), thiscall, virtual (vtable
 * 0x6e6d18 + 0x1c8). Its `this` is the GameServer's second base at +0x144. */
constexpr std::uintptr_t kickPlayerReason = 0x0047a670;
constexpr std::ptrdiff_t kickThisOffset   = 0x144;
}

/* game.listPlayers (features/listplayers.cpp). GameServer::listPlayers: thiscall,
 * returns std::string through a hidden pointer (ret 4, eax = that pointer). */
namespace listplayers {
constexpr std::uintptr_t listPlayers = 0x0046ed50;
constexpr unsigned char  kListPlayersCode[6] = {0x81, 0xec, 0xa4, 0x00, 0x00, 0x00};
}

/* More than 64 players (features/maxplayers.cpp). GameServer::setMaxNrOfPlayers(int n),
 * thiscall, ret 4: gs+0x1c = (int)(n * gs+0x38c), clamp 64, then
 * NetServer(gs+0x1d8)->vtable+0x4c(gs+0x1c) as a tail jump. */
namespace maxplayers {
constexpr std::uintptr_t setMaxNrOfPlayers = 0x0046def0;
constexpr unsigned char  kSetMaxCode[5] = {0xdb, 0x44, 0x24, 0x04, 0x56};   /* fild [esp+4] ; push esi */
constexpr std::size_t    maxOffset     = 0x1c;
constexpr std::size_t    factorOffset  = 0x38c;    /* float, 1.0 */
constexpr std::size_t    netOffset     = 0x1d8;    /* NetServer* */
constexpr std::size_t    netSetMaxSlot = 0x4c;     /* NetServer::setMaxNumberOfConnections */
/* The server-browser reply reads Setup's own copy of game.serverMaxPlayers:
 * *setup + 0x52c (formatted just before Setup::getCurrentLevel, 0x42d210). */
constexpr std::uintptr_t setupPtr          = 0x00747278;
constexpr std::size_t    setupMaxPlayers   = 0x52c;
/* The console object game.serverMaxPlayers (set, 0x415310) clamps to 64 itself before it
 * stores Setup+0x52c: "cmp eax,0x40 ; ... ; jle +5 ; mov eax,0x40". The jle (7e 05)
 * becomes jmp (eb 05); setMaxNrOfPlayers then applies max_players_limit. */
constexpr std::uintptr_t consoleClampJump  = 0x00415347;
/* That console object only stores Setup+0x52c; GameServer reads it once, when it is
 * created (0x438bcb, vtable +0x108). The frame tick applies a changed value. */
constexpr bool           applyFromSetup    = true;
}

/* BF42Plus tags in the welcome message (features/plustags.cpp).
 * GameServer::authentificationOk(int, int connId): thiscall, ret 8. It sends each
 * welcome line as a WelcomeMsgEvent through ClientConnection+0x20 (GameEventManager). */
namespace plustags {
constexpr std::uintptr_t authOk     = 0x00457a50;
constexpr unsigned char  kAuthOkCode[6] = {0x81, 0xec, 0x98, 0x00, 0x00, 0x00};   /* sub esp,0x98 */
constexpr std::uintptr_t addEvent   = 0x00478a50;   /* GameEventManager::addEvent(event const&), thiscall */
constexpr std::uintptr_t welcomeVt  = 0x006e8f98;   /* WelcomeMsgEvent vtable (its constructor 0x46ba40) */
constexpr std::uintptr_t setupPtr   = 0x00747278;
constexpr std::size_t    setupWelcomeLines = 0x6e4; /* number of welcome lines */
}

/* Map vote, bots on/off, chat map vote, team balance (features/mapvote.cpp).
 * Every address below was checked in the disassembly of this exe; the names
 * follow the Linux ones (linux/addresses.h, namespace mapvote). Game member
 * functions are thiscall here. */
namespace mapvote {
constexpr std::uintptr_t setupPtr         = 0x00747278;
/* Setup+0x254 = std::list<CampaignEntry> map list (Setup::getMapList 0x42f010):
 * +4 head node, +8 size. Node: next, prev, then the CampaignEntry at +8:
 * name std::string (28 bytes), GamePlayMode at +0x1c, mod std::string at +0x20. */
constexpr std::size_t    setupMapListHead = 0x258;
constexpr std::size_t    setupCurLevel    = 0x488;    /* Setup::getCurrentLevel 0x42d210 */
constexpr std::size_t    ceGpmOff         = 0x1c;
constexpr std::size_t    ceModOff         = 0x20;

/* GameServer::sendMapList(int), ret 4; replaced entirely (the original is not called). */
constexpr std::uintptr_t sendMapList      = 0x00455670;
constexpr unsigned char  kSendMapListCode[7] = {0x83, 0xec, 0x78, 0x8a, 0x44, 0x24, 0x7c};
/* GameServer::changeMap(int) = Setup::setNextLevel + Setup::runNextLevel, ret 4. */
constexpr std::uintptr_t changeMapIdx     = 0x0047af60;
constexpr unsigned char  kChangeMapCode[6] = {0x8b, 0x0d, 0x78, 0x72, 0x74, 0x00};
constexpr std::uintptr_t gameStatusPreGame = 0x0046f140;
constexpr unsigned char  kPreGameCode[5]  = {0x83, 0xec, 0x1c, 0x53, 0x55};
constexpr std::uintptr_t gameStatusPlaying = 0x00476110;
constexpr unsigned char  kPlayingCode[5]  = {0x83, 0xec, 0x54, 0x53, 0x55};
constexpr std::uintptr_t destroyPlayer    = 0x004571b0;   /* GameServer::destroyPlayer(BFPlayer*), ret 4 */
constexpr unsigned char  kDestroyPlayerCode[8] = {0x83, 0xec, 0x20, 0x56, 0x8b, 0x74, 0x24, 0x28};
constexpr std::size_t    autoSpawnBotsOff = 0x55c;        /* GameServer: bool, the bot fill in pregame/playing */

constexpr std::uintptr_t getClient        = 0x00455560;
/* MapEvent(bool add, string const& name, GamePlayMode, string const& mod), ret 0x10.
 * This build stores the bool itself (+0x0f); the names are copied into the event. */
constexpr std::uintptr_t mapEventCtor     = 0x0046b810;
constexpr std::size_t    mapEventAddOff   = 0x0f;
constexpr std::uintptr_t gemAddEvent      = 0x00478a50;

/* Votes. GameServer::castVote(VoteType, int player, int index, VoteOption, int team),
 * ret 0x14, returns al. The map vote is the Vote at GameServer+0x400:
 * +0x04 float end time (getExactTime clock), +0x34 int index (Vote::issueVote 0x479e10). */
constexpr std::uintptr_t castVote         = 0x0047a6f0;
constexpr std::uintptr_t voteInProgress   = 0x00479cd0;   /* Vote::voteInProgress(), thiscall, al */
constexpr std::uintptr_t getExactTime     = 0x0053ab30;   /* io::System::getExactTime() -> double */
constexpr std::size_t    mapVoteOff       = 0x400;
constexpr std::size_t    voteIdxOff       = 0x34;

/* castVote sites (esp-based frame: [esp+0x14] = BFPlayer*, ebp = vote type,
 * ebx = map index, edi = GameServer). */
/* map-index bound check: mov ecx,[eax+8]; dec ecx; cmp ebx,ecx; jbe ok */
constexpr std::uintptr_t voteBoundSite    = 0x0047a818;
constexpr unsigned char  kVoteBoundCode[12] = {0x8b, 0x48, 0x08, 0x49, 0x3b, 0xd9, 0x0f, 0x86, 0xf2, 0x00, 0x00, 0x00};
constexpr std::uintptr_t voteBoundBad     = 0x0047a824;
constexpr std::uintptr_t voteBoundOk      = 0x0047a916;
/* new vote, issueVote's time: mov edx,[edi+0x3fc] (admin.votingTime); eax is live */
constexpr std::uintptr_t voteTimeSite     = 0x0047a9b3;
constexpr unsigned char  kVoteTimeCode[6] = {0x8b, 0x97, 0xfc, 0x03, 0x00, 0x00};
constexpr std::uintptr_t voteTimeBack     = 0x0047a9b9;
/* the time in the event to the clients: mov eax,[edi+0x3fc]; ecx is live */
constexpr std::uintptr_t voteEventSite    = 0x0047aa54;
constexpr unsigned char  kVoteEventCode[6] = {0x8b, 0x87, 0xfc, 0x03, 0x00, 0x00};
constexpr std::uintptr_t voteEventBack    = 0x0047aa5a;
/* the wait between votes: mov ecx,[esp+0x14]; fld [ecx+ebp*4+0x218] */
constexpr std::uintptr_t voteWaitSite     = 0x0047a925;
constexpr unsigned char  kVoteWaitCode[11] = {0x8b, 0x4c, 0x24, 0x14, 0xd9, 0x84, 0xa9, 0x18, 0x02, 0x00, 0x00};
constexpr std::uintptr_t voteWaitStock    = 0x0047a930;   /* fcomp: the stock check goes on */
constexpr std::uintptr_t voteWaitOk       = 0x0047a97f;   /* past the check: the vote is issued */
constexpr std::uintptr_t voteFailNoSay    = 0x0047a847;   /* destroy the local string, return false */
/* after issueVote: mov eax,[esp+0x14]; fstp [eax+ebp*4+0x218] (the player's last vote time) */
constexpr std::uintptr_t voteStampSite    = 0x0047a9cc;
constexpr unsigned char  kVoteStampCode[11] = {0x8b, 0x44, 0x24, 0x14, 0xd9, 0x9c, 0xa8, 0x18, 0x02, 0x00, 0x00};
constexpr std::uintptr_t voteStampBack    = 0x0047a9d7;

/* Console line from a map-vote entry: OldConsole::executeLine (vtable +4,
 * 0x559e30), thiscall(string const& line, string* out, 1, 1, 1, 0, access), ret 0x1c.
 * The window passes access 0; 1 runs the line like a .con script. */
constexpr std::uintptr_t mainConsole      = 0x00775610;
constexpr std::size_t    consoleExecSlot  = 0x04;
constexpr std::uintptr_t executeLine      = 0x00559e30;
constexpr std::uintptr_t strDefaultCtorImport = 0x006d9094;
constexpr std::uintptr_t strDtorImport    = 0x006d908c;

constexpr std::uintptr_t setNextLevel     = 0x004326e0;   /* Setup::setNextLevel(CampaignEntry const&), ret 4 */

/* Live bot removal: killPlayer (0x473480) does IAIMain(0x7806c8)->vtable+0x10(id)
 * and then pushes the BFPlayer* on std::list GameServer+0x56c (+4 head, +8 size)
 * with list::push_back 0x45e050; GameServer::update destroys them. */
constexpr std::uintptr_t playerManager    = 0x0074c534;   /* vtable +0x2c getPlayers() -> std::list* (+4 head) */
constexpr std::size_t    pmGetPlayersSlot = 0x2c;
constexpr std::uintptr_t aiMain           = 0x007806c8;
constexpr std::size_t    aiDeactivateSlot = 0x10;
constexpr std::uintptr_t killPlayerFn     = 0x00473480;   /* GameServer::killPlayer(BFPlayer*, bool), ret 8 */
constexpr std::size_t    removeQueueOff   = 0x56c;
constexpr std::uintptr_t listPushBack     = 0x0045e050;
constexpr std::uintptr_t serverMessage    = 0;            /* not used: the chat path is always there */
/* BFPlayer: vtable +0x44 getId, +0x58 getIsAIPlayer; +0xa9 bool alive, +0xac team,
 * +0xa4 default camera (kickPlayers 0x47b136), +0x218 float[3] last vote time */
constexpr std::size_t    plGetIdSlot      = 0x44;
constexpr std::size_t    plIsAISlot       = 0x58;
constexpr std::size_t    plAliveOff       = 0xa9;
constexpr std::size_t    plTeamOff        = 0xac;
constexpr std::size_t    playerCameraOff  = 0xa4;
constexpr std::size_t    objNetInfoOff    = 0x68;
constexpr std::uintptr_t objectIdMgr      = 0x00775580;   /* vtable +0x24 = object by id */
constexpr std::size_t    objMgrByIdSlot   = 0x24;
constexpr std::uintptr_t destroyObjectId  = 0x00453b20;   /* GameServer::destroyObject(int), ret 4 */
/* The Linux bot-camera cleanup in destroyPlayer is not used here: destroying the
 * camera first stopped this server (access to freed memory) right after a live
 * bots off, and without it bots off/on/off/on reuse the player slots without a
 * "Duplicate descriptor" stop (tested 2026-12-18, 32 bots on Wake co-op). */
constexpr bool           cameraCleanup    = false;

/* gameStatusPlaying bot refill: ebp = AISettings maxNBots, eax = BotManager
 * getBotCount(); "sub ebp,eax; je skip; mov edx,[esi+0x388]" */
constexpr std::uintptr_t fillCheckSite    = 0x004761da;
constexpr unsigned char  kFillCheckCode[10] = {0x2b, 0xe8, 0x74, 0x6f, 0x8b, 0x96, 0x88, 0x03, 0x00, 0x00};
constexpr std::uintptr_t fillOk           = 0x004761e4;
constexpr std::uintptr_t fillSkip         = 0x0047624d;
constexpr std::uintptr_t botManager       = 0x007913b4;   /* IBotManager::instance */

/* Team balance. PlayerManager vtable +0x5c getNrOfPlayerInTeam(team),
 * +0x60 getTeamToAddPlayer(ratio1, ratio2); GameServer vtable +0x140 setTeam. */
constexpr std::size_t    pmTeamCountSlot  = 0x5c;
constexpr std::size_t    pmTeamToAddSlot  = 0x60;
constexpr std::size_t    gsSetTeamSlot    = 0x140;
constexpr std::size_t    teamRatio1Off    = 0x384;
constexpr std::size_t    teamRatio2Off    = 0x388;
/* setTeam 0x4542b0: mov eax,[edi+0x388] ... getTeamToAddPlayer; eax = team at the
 * back address. edi = GameServer, esi = BFPlayer*, ebp = requested team. */
constexpr std::uintptr_t joinTeamSite     = 0x004542f2;
constexpr std::uintptr_t joinTeamBack     = 0x0045430b;
constexpr unsigned char  kJoinTeamCode[6] = {0x8b, 0x87, 0x88, 0x03, 0x00, 0x00};
/* createPlayer 0x459fe0: ebx = GameServer, esi = new BFPlayer*, eax = requested team. */
constexpr std::uintptr_t createTeamSite   = 0x0045a25f;
constexpr std::uintptr_t createTeamBack   = 0x0045a278;
constexpr unsigned char  kCreateTeamCode[6] = {0x8b, 0x93, 0x88, 0x03, 0x00, 0x00};
/* killPlayer autobalance (autoBalance on): mov ecx,[PlayerManager]; edi = GameServer,
 * esi = BFPlayer*; done = the function's end. */
constexpr std::uintptr_t deathBalSite     = 0x00473ad7;
constexpr std::uintptr_t deathBalDone     = 0x00473b24;
constexpr unsigned char  kDeathBalCode[6] = {0x8b, 0x0d, 0x34, 0xc5, 0x74, 0x00};
}

/* ── hit registration / ping compensation (features/latency.cpp) ─────────
 * The names follow linux/addresses.h, namespace latency. Hook targets list
 * their first bytes (whole instructions, no relative jumps) for
 * hook::install. Object vtable slots are 4 lower than on Linux (one
 * destructor slot): getAbsolutePosition 0x34, getTransform 0x3c,
 * getBoundingRadius 0x44. */
namespace latency {

constexpr std::uintptr_t soldierLatency = 0x7377b0; /* BFSoldierTemplate::latency (float, 0.1) */
constexpr std::uintptr_t simFps         = 0x73717c; /* simulation fps (float, 30.0)            */
constexpr std::uintptr_t maxPingSeconds = 0x6f8618; /* max ping cap (float, 0.2), in .rdata    */
constexpr std::uintptr_t playerManager  = 0x74c534;
constexpr std::uintptr_t worldTime      = 0x76e498; /* _mWorldTime (double); triggerFallingAnimation */

/* The soldier bounding-radius constant exists only in a patched Linux
 * binary; the Windows exe calculates the radius itself. */
constexpr std::uintptr_t soldierBoundRSite = 0;
constexpr unsigned char  kSoldierBoundRCode[1] = { 0 };
constexpr std::uintptr_t soldierBoundR  = 0;

/* Template class ids (int globals): soldier 0x9493, projectile 0x9494, PCO
 * 0xc4c2. checkObjectVsObject compares the victim's template CID with
 * cidSoldier and the projectile's with cidProjectile; the recorder compares
 * with cidPco; PlayerControlObjectTemplate::getClassID (0x4f42a0) returns it. */
constexpr std::uintptr_t cidSoldier     = 0x6ea4a0;
constexpr std::uintptr_t cidProjectile  = 0x6ea4a8;
constexpr std::uintptr_t cidPco         = 0x6ebc10;
constexpr std::uintptr_t iidComposite   = 0x6ea370; /* IID_ICompositeObject */

/* performMobileCollisionUpdate(float dt, IPlayerObject*, bool): the build
 * passes the object in ECX, the bool in DL and dt on the stack (ret 4), so
 * it is hooked with an asm thunk (latency.cpp), not a C++ function. Called
 * from simulatePlayerCollisions (0x47bb27) and by itself for children. */
constexpr std::uintptr_t mobileUpdate   = 0x47c310;
constexpr unsigned char  kMobileUpdateCode[7] = { 0x53, 0x56, 0x8b, 0xf1, 0x8b, 0x46, 0x64 };

/* PointResponsePhysics::checkObjectVsObject: thiscall (this, projectile,
 * victim, float, float), ret 0x10. The shooter id is projectile+0x120. */
constexpr std::uintptr_t checkObj       = 0x530b90;
constexpr unsigned char  kCheckObjCode[5] = { 0x83, 0xec, 0x60, 0x53, 0x55 };

/* ResponsePhysics::checkObjectVsObject (bombs): thiscall (this, a, b, float,
 * float), ret 0x10. */
constexpr std::uintptr_t checkObjResp   = 0x52dc00;
constexpr unsigned char  kCheckObjRespCode[6] = { 0x81, 0xec, 0xb8, 0x01, 0x00, 0x00 };

/* The one call of BFSoldier::getLatencyPosition (thiscall: soldier, IPlayer*;
 * returns a pointer to 3 floats), inside checkObjectVsObject. */
constexpr std::uintptr_t getLatPosCall  = 0x530e10;
constexpr std::uintptr_t getLatPosFn    = 0x4bec40;

/* Root of a composite object: thiscall (ICompositeObject*), caches the root
 * at +0xec; walks +0x50 until flag bit 0x2000000 (byte +7 & 2). */
constexpr std::uintptr_t getRootParent  = 0x4cb6d0;

/* getBFPlayer is the identity here (0x403aa0: mov eax,ecx): an IPlayer* is
 * the BFPlayer. getIsRemote is IPlayer vtable +0x50 (getLatencyPosition
 * calls it on the shooter). Ping: BFPlayer+0xc8, int ms. */
constexpr std::uintptr_t getBFPlayer    = 0;
constexpr int  plIsRemoteSlot  = 0x50;
constexpr int  plPingOff       = 0xc8;
constexpr int  plControlSlot   = 0x38;   /* IPlayer: controlled object        */
constexpr int  pmGetPlayerSlot = 0x18;   /* PlayerManager::getPlayer(int id)  */
constexpr int  projShooterOff  = 0x120;  /* projectile: shooter player id     */

/* Object vtable slots (byte offsets). */
constexpr int  objPositionSlot  = 0x34;  /* getAbsolutePosition */
constexpr int  objTransformSlot = 0x3c;  /* getTransform        */

/* PlayerControlObjectTemplate keeps its PCO interface at +0x200 (vtable
 * 0x702930); getVehicleType is slot +0x80 there ([iface+0xf0]), after
 * set/getVehicleCategory (+0x74/+0x78, as ObjectTemplate.setVehicleCategory
 * calls it) and setVehicleType (+0x7c). */
constexpr int  pcoIfaceOff           = 0x200;
constexpr int  pcoGetVehicleTypeSlot = 0x80 / 4;

/* getBoundingRadius (thiscall, float in ST0). Linux has four; here the two
 * BObject versions are one function (4 vtables), so radius4 is 0.
 *   radius1 BCompositeObject<IPlayerObject>  (46 vtables, slot +0x44)
 *   radius2 BCompositeObject<ICompositeObject>
 *   radius3 BObject<...> */
constexpr std::uintptr_t radius1        = 0x468060;
constexpr std::uintptr_t radius2        = 0x4d1670;
constexpr std::uintptr_t radius3        = 0x4d06f0;
constexpr std::uintptr_t radius4        = 0;
constexpr unsigned char  kRadius12Code[6] = { 0x83, 0xec, 0x08, 0x57, 0x8b, 0xf9 };
constexpr unsigned char  kRadius3Code[6]  = { 0x56, 0x8b, 0xf1, 0x8b, 0x46, 0x04 };

/* ObjectManager::updateObjectInCuller: thiscall (this, IObject*), ret 4.
 * Called 3x from updateObjectsInGrid (0x4c7ad0). */
constexpr std::uintptr_t updateCuller   = 0x4c5bc0;
constexpr unsigned char  kUpdateCullerCode[5] = { 0x83, 0xec, 0x0c, 0x53, 0x56 };

/* getCollisionObjects(ICompositeObject*, float, float): the object in ECX,
 * the floats on the stack, ret 8, so a thiscall. */
constexpr std::uintptr_t getCollisionObjects = 0x5322f0;
constexpr unsigned char  kGetCollisionCode[6] = { 0x81, 0xec, 0x34, 0x01, 0x00, 0x00 };
/* The broad-phase injection (obsolete, off) is not ported. */
constexpr std::uintptr_t objectVector   = 0;
/* PhysicsNode::updatePositionalPhysics recorder (obsolete, off): not ported. */
constexpr std::uintptr_t physNode       = 0;

} // namespace latency

/* ── round winner fixes (features/ctffix.cpp) ─────────────────────────────
 * gameStatusPlaying (0x476110), esi = GameServer. ScoreManager 0x749c70:
 * getTeamScore(team) thiscall vtable +0x10; TeamScore +0x08 flag captures,
 * +0x20 score (handleScore 0x46e740 checks both against the limit). */
namespace ctffix {
constexpr std::uintptr_t scoreManager = 0x749c70;
/* 1. Time limit, CTF/TDM: 0x47705d `mov ecx,[scoreManager]` starts the score
 * compare; the winner goes to edi, then 0x47717a setWinner(edi). The stub
 * continues the original at 0x477063. */
constexpr std::uintptr_t ctfSite    = 0x47705d;
constexpr unsigned char  kCtfCode[6] = {0x8b, 0x0d, 0x70, 0x9c, 0x74, 0x00};
constexpr std::uintptr_t ctfResume  = 0x477063;
constexpr std::uintptr_t ctfDecided = 0x47717a;
/* 2. Assault team: GameServer+0x567 (read by the time-limit code at 0x476fcc
 * and 0x4770b6). This exe has no game.assaultTeam command at all (the name is
 * not in it), so nothing sets the byte: the patch adds the command. */
constexpr std::size_t    assaultTeamOff = 0x567;
/* 3. Conquest, a team without control points: the player walk 0x476bc4..
 * 0x476c1e clears "team 1 nobody alive" [esp+0x12] and "team 2" bl; the list
 * (MSVC std::list<IPlayer*>, head node at +4, node next/prev/value) is at
 * [esp+0x14]; IPlayer = BFPlayer, team +0xac. Patch at the loop exit 0x476c1e
 * `mov eax,[esp+0x24]; test eax,eax`, back to the jne at 0x476c24. */
constexpr std::uintptr_t emptySite  = 0x476c1e;
constexpr unsigned char  kEmptyCode[6] = {0x8b, 0x44, 0x24, 0x24, 0x85, 0xc0};
constexpr std::uintptr_t emptyBack  = 0x476c24;
constexpr std::size_t    plTeamOff  = 0xac;
}

/* ── CTF flag fixes (features/flagfix.cpp) ─────────────────────────────────
 * Flag: template +0x4c, return countdown +0x134 (float s), interface (vtable
 * 0x705394) at +0x11c. FlagTemplate: respawnTime +0x220 (float, -1 = never).
 * Flag::reSpawn 0x50a6b0 and Flag::handleUpdate (carried) copy respawnTime into
 * the countdown; handlePickup does not. */
namespace flagfix {
/* Flag::handleUpdate(float dt, unsigned flags): primary vtable 0x7053d8 slot
 * 20, thiscall, ret 8. */
constexpr std::uintptr_t handleUpdate = 0x50a7e0;
constexpr unsigned char  kHandleUpdateCode[7] = {0x8a, 0x44, 0x24, 0x08, 0x83, 0xec, 0x18};
/* Flag::handlePickup(IPlayer*, int): on the +0x11c interface (vtable slot 3),
 * thiscall, ret 8; does something only for a living player (BFPlayer+0xa9). */
constexpr std::uintptr_t handlePickup = 0x50a640;
constexpr unsigned char  kHandlePickupCode[8] = {0x56, 0x8b, 0x74, 0x24, 0x08, 0x57, 0x8b, 0xf9};
constexpr std::size_t    ifaceOff       = 0x11c;
constexpr std::size_t    templateOff    = 0x4c;
constexpr std::size_t    countdownOff   = 0x134;
constexpr std::size_t    respawnTimeOff = 0x220;
constexpr std::size_t    plAliveOff     = 0xa9;
/* The level path: game (0x73b494) queryInterface(0x1d4c0) -> vtable +0x7c
 * getGameLevelPath, returns a std::string* (as game.getGameLevelPath does,
 * 0x41b9c0). */
constexpr std::uintptr_t game          = 0x73b494;
constexpr int            gameIfaceId   = 0x1d4c0;
constexpr int            levelPathSlot = 0x7c;
/* Flag::handleDrop(IPlayer*, IPlayerObject*): on the +0x11c interface (vtable
 * slot 4), thiscall, ret 8. Drop branch: player [0x38] getVehicle -> [0x3c]
 * getAbsoluteTransformation, pos.y = terrain height + 1.5 (0x6e7544), then
 * the flag's [0x40] setAbsoluteTransformation. */
constexpr std::uintptr_t handleDrop = 0x50aa50;
constexpr unsigned char  kHandleDropCode[5] = {0x83, 0xec, 0x4c, 0x53, 0x56};
constexpr int            plVehicleSlot  = 0x38;   // IPlayer
constexpr int            objGetMatSlot  = 0x3c;   // IObject getAbsoluteTransformation
constexpr int            objSetMatSlot  = 0x40;   // IObject setAbsoluteTransformation
/* ObjectManager (global 0x74c52c; vtable 0x6f8e50) slot 0x48 intersectLine(
 * IObject*& hit, Vec3& hitPos, Vec3& normal, int& material, Pos3 const& start,
 * Vec3 const& dir, ObjectPredicator*), thiscall, returns al, ret 0x1c. The
 * ExplosionPredicator {vtable 0x6e95dc, ignore root object, flags} as used at
 * 0x471e00; predicate 0x4f43b0 is the same as on Linux. */
constexpr std::uintptr_t objectManager  = 0x74c52c;
constexpr int            intersectSlot  = 0x48;
constexpr std::uintptr_t explosionPredVt = 0x6e95dc;
/* Terrain (PatchTerrain, global 0x7757b0): slot 0x54 getHeightAndNormal(x, z,
 * Vec3&), slot 0x5c getWaterLevel(x, z); thiscall, float in st0. */
constexpr std::uintptr_t terrain        = 0x7757b0;
constexpr int            terrHeightSlot = 0x54;
constexpr int            terrWaterSlot  = 0x5c;
}

/* ── vehicle kill credit (features/killcredit.cpp) ─────────────────────────
 * Uses the bfaddr::latency names too (world time, CIDs, root, player manager). */
namespace killcredit {
/* GameServer::giveDamage: thiscall on a GameServer interface (it reads
 * [this-0xec]), the same 11 arguments as on Linux, returns al, ret 0x2c. */
constexpr std::uintptr_t giveDamage     = 0x475fe0;
constexpr unsigned char  kGiveDamageCode[5] = {0x53, 0x8b, 0x5c, 0x24, 0x08};
/* GameServer::_giveDamage: thiscall, 12 arguments, ret 0x30. */
constexpr std::uintptr_t giveDamageImpl = 0x475330;
constexpr unsigned char  kGiveDamageImplCode[6] = {0x81, 0xec, 0x9c, 0x00, 0x00, 0x00};
/* BFSoldier::setExitedFromVehicle(IObject* vehicle): thiscall, ret 4; stores
 * the vehicle at soldier+0x5d8 and posts message 0x16 (2 s). */
constexpr std::uintptr_t soldierExited  = 0x4b8ce0;
constexpr unsigned char  kSoldierExitedCode[6] = {0x56, 0x68, 0x00, 0x00, 0x00, 0x40};
/* Armor: component 0xc4a4, getComponent(id, iid) is ICompositeObject vtable
 * +0x24 (getBFPlayer 0x450930 calls it). Armor vtable (0x6e9f38) slots are the
 * Linux ones: +0x74 setLastHitPlayer (0x47f570) ... +0x88 getLastHitDamageType. */
constexpr int            armorCompId      = 0xc4a4;
constexpr int            getComponentSlot = 0x24;
/* PCO: the occupying player is [pco+0x13c] (getOccupingPlayer is "mov eax,
 * [ecx+0x20]" on the interface at +0x11c, vtable 0x702758 slot 3). */
constexpr std::size_t    vehSeatPlayerOff = 0x13c;
constexpr std::size_t    plTeamOff        = 0xac;
}

/* ── network fixes for vehicles (features/netfix.cpp) ──────────────────── */
namespace netfix {
/* EngineNetworkable::getNetUpdate(BitStream*, ?, mask, int, int): thiscall,
 * ret 0x14. Same layout as Linux: table this+0x54, index +0x28, 40-byte
 * entries; mask 0x80 -> +0x20, 0x100 -> +0x24, 0x200 -> +0x10, each
 * writeSignedFloat (0x53c1d0) with 12 bits, range 1.25; engine at this+0x3c. */
constexpr std::uintptr_t engGetNetUpdate = 0x519430;
constexpr unsigned char  kEngCode[5] = {0x83, 0xec, 0x10, 0x53, 0x55};
/* GameServer::updatePlayerControlObject(ClientConnection*): thiscall, ret 4. */
constexpr std::uintptr_t updPco = 0x453b70;
constexpr unsigned char  kUpdCode[5] = {0x56, 0x8b, 0x74, 0x24, 0x08};
/* ClientConnection: +0x04 BFPlayer*, +0x0c update Hz, +0x20 event manager,
 * +0x120 connection type (setConnectionType 0x45fc50 copies the 24-byte row
 * of g_connectionTypes 0x737538 to +0x124; Hz at row +4). */
constexpr std::size_t    ccTypeOff  = 0x120;
constexpr std::uintptr_t connTypes  = 0x737538;
/* UpdateRateEvent { vtable 0x6e6708, +8 0, +0xc u8 rate } sent with
 * GameEventManager::addEvent 0x478a50 (thiscall, as chokeBandwidth 0x454a00). */
constexpr std::uintptr_t updateRateEvVt = 0x6e6708;
constexpr std::uintptr_t gemAddEvent    = 0x478a50;
/* BFPlayer (IPlayer) vtable: controlled object +0x38, getId +0x44. */
constexpr int  plControlSlot = 0x38;
constexpr int  plGetIdSlot   = 0x44;
/* Game objects' vtables lie in the exe image. */
constexpr std::uintptr_t imageLo = 0x401000, imageHi = 0x79b000;
}

/* ── network / tick patches (features/net.cpp) ─────────────────────────────
 * g_connectionTypes 0x737538 (24-byte entries, +0x04 Hz, +0x0c packet bytes)
 * is filled by the static initialiser 0x6b01c0, which runs after our DLL is
 * loaded: net::apply() is called from hook_main. Type 5 = 20 Hz 640 B. */
namespace net {
constexpr std::uintptr_t type5Hz     = 0x7375b4;
constexpr std::uintptr_t type5Bytes  = 0x7375bc;
/* GhostManager::transmit: mov dword [esp+0x10], 0x28 (objects per tick) @ 0x45f008 */
constexpr std::uintptr_t objectsTick = 0x45f00c;
/* ClientConnection::transmitMsgs: push 0xfa (event budget) @ 0x4609fc */
constexpr std::uintptr_t eventBudget = 0x4609fd;
}

/* ── fast join / loading (features/joinspeed.cpp) ──────────────────────────
 * All thiscall. ClientConnection: +0x0c Hz, +0x10 packet bytes, +0x20
 * GameEventManager*, +0x120 type. GameServer+0x5e8 = max allowed type. */
namespace joinspeed {
/* GameServer::setConnectionType(char id, ConnectionType), ret 8; the
 * connect-time call (type 0) in processReceivedPackets returns to 0x45b6dc. */
constexpr std::uintptr_t setConnectionType = 0x456d60;
constexpr unsigned char  kSetCtCode[5]     = {0x8a, 0x44, 0x24, 0x04, 0x53};
constexpr std::uintptr_t connectRetAddr    = 0x45b6dc;
/* GameServer::handleGameEventManagerEvent(int id, GameEvent*), ret 8; event
 * vtable slot 0 = getType (53 = DatabaseCompleteAck). */
constexpr std::uintptr_t handleGameEvent   = 0x45a4c0;
constexpr unsigned char  kEventCode[6]     = {0x81, 0xec, 0x50, 0x05, 0x00, 0x00};
/* GameEventManager::transmit(BitStream*, PacketStatus&, unsigned budget):
 * vtable 0x6e9894 slot 7, ret 0xc. */
constexpr std::uintptr_t gemTransmit       = 0x479150;
constexpr unsigned char  kGemCode[5]       = {0x83, 0xec, 0x28, 0x53, 0x55};
constexpr std::uintptr_t getClient         = 0x455560;
constexpr std::size_t    gsMaxTypeOff      = 0x5e8;
constexpr std::size_t    ccTypeOff         = 0x120;
}

/* ── artillery ghost fix / vehicle logging (features/artfix.cpp) ──────────
 * All thiscall on the GameServer. */
namespace artfix {
/* GameServer::enterVehicle(BFPlayer*, IPlayerObject*, bool, bool), ret 0x10 */
constexpr std::uintptr_t enterVehicle       = 0x4700e0;
constexpr unsigned char  kEnterCode[6]      = {0x83, 0xec, 0x20, 0x53, 0x55, 0x56};
/* GameServer::exitVehicle(BFPlayer*, bool), ret 8 */
constexpr std::uintptr_t exitVehicle        = 0x46fdb0;
constexpr unsigned char  kExitCode[5]       = {0x83, 0xec, 0x28, 0x55, 0x56};
/* GameServer::getRelevantObjects(ClientConnection*, Mat4&, float), ret 0xc;
 * the descriptor list is a vector at gs+0x5ac (first +0x5b0, last +0x5b4);
 * conn+0x24 = GhostManager. */
constexpr std::uintptr_t getRelevantObjects = 0x456050;
constexpr unsigned char  kRelevantCode[6]   = {0x83, 0xec, 0x18, 0x53, 0x55, 0x56};
/* GhostManager::ghostObject(NetworkableDescriptor*, float, bool), ret 0xc */
constexpr std::uintptr_t ghostObject        = 0x45ec80;
constexpr std::uintptr_t getRootParent      = 0x4cb6d0;
/* PlayerControlObject::getArtPos exists only as the interface method 0x4f4180
 * (vtable 0x7027b0 slot 4: [this-0xd0] = template, byte +0x318). */
constexpr std::uintptr_t getArtPosDirect    = 0x4f4180;
constexpr std::uintptr_t getArtPosThunk     = 0x4f4180;
constexpr std::size_t    plVehicleSlot      = 0x38;
constexpr std::size_t    worldPosSlot       = 0x34;
constexpr std::size_t    objListBegin       = 0x5b0;
constexpr std::size_t    objListEnd         = 0x5b4;
}

/* ── bot projectile crash fix (features/aifix.cpp) ─────────────────────────
 * IAICollisionHandler::instance 0x7913b0 (set in the ctor 0x5f1d10):
 * +0x04 slot count, +0x08 slot array; slot +0 Projectile*, +4 active,
 * +5 passed (addBotProjectile 0x668100, updateBotProjectiles 0x668040). */
namespace aifix {
constexpr std::uintptr_t aiCollisionInstance = 0x7913b0;
/* world::Projectile primary vtable (ctor 0x4f8210); slot 3 = scalar deleting
 * destructor (thiscall, flags, ret 4), called by release() 0x4cca70. */
constexpr std::uintptr_t projectileVtable    = 0x702b28;
constexpr int            dtorSlot            = 3;
constexpr std::uintptr_t projectileDtor      = 0x4f7d00;

/* Bot shot memory: BotMain +0x158 std::list<pair<FireObject*, id>> (owns the
 * FireObjects), +0x170 std::map<id, FireObject*> (_Myhead +0x174, _Mysize
 * +0x178; node +0x10 FireObject*). BotMain::reset (thiscall, no args) frees the
 * list's FireObjects but keeps the map; updateMemory 0x651310 then reads the
 * freed FireObject's table (0x652185). Tree erase(&ret, node): thiscall, ret 8. */
constexpr std::uintptr_t botMainReset        = 0x650da0;
constexpr std::uintptr_t fireMapErase        = 0x45d040;
constexpr std::uintptr_t botMainFireMap      = 0x170;
}

/* ── emitter spawn fix (features/emitter.cpp) ──────────────────────────────
 * EmitterTemplate: +0x3e0 spawn template name (the only string), +0x4e2
 * isSpawnEffect. Game (0x73b494) vtable 0x6dade0: slot 0x48 spawnObject(tmpl,
 * Pos3, Vec3) (MSVC puts the overloads in another order), slot 0x4c the
 * by-name one. ObjectTemplateManager 0x74c530: slot 0x2c getTemplate(string&). */
namespace emitter {
constexpr std::uintptr_t bfGame             = 0x73b494;
constexpr std::uintptr_t iidGameServer      = 0x6db188;   /* int holding IID_IGameServer */
constexpr std::uintptr_t objTemplateManager = 0x74c530;
/* Emitter::mDebugNoParticles: startHostGame 0x438a2e sets it on a dedicated server */
constexpr std::uintptr_t debugNoParticles   = 0x75ef40;
/* Emitter::handleMessage: vtable 0x6f8fe0 slot 38 (the CSV's 0x4ce2d0 is not it) */
constexpr std::uintptr_t handleMessage      = 0x4cc040;
constexpr unsigned char  kHandleMessageCode[6] = {0x8b, 0x15, 0x88, 0xb1, 0x6d, 0x00};
/* Game::playEffect 0x40ae90: je over the "dedicated: return" (Setup+0x3ea) */
constexpr std::uintptr_t playEffect         = 0x40aea0;
}

/* ── hitbox update timer (features/timer.cpp) ──────────────────────────────
 * BFSoldier::handleUpdate: countdown = rand() % RAND_MAX / RAND_MAX + 0.5
 * (0x6f7cc8) into BFSoldier+0x5d4. The 12 bytes fadd [0x6f7cc8]; fstp
 * [ebp+0x5d4] at 0x4bf58c become a jmp to the trampoline. */
namespace timer {
constexpr std::uintptr_t patchSite = 0x4bf58c;
constexpr std::uintptr_t resume    = 0x4bf598;
}

/* ── follow-bots spectator camera (features/spectator.cpp) ─────────────────
 * FreeCamera: +0x13c owner IPlayer*, +0x174 spectate timer, +0x178 C latch,
 * +0x188 followed index. FreeCameraNetworkable+0x3c = FreeCamera*. */
namespace spectator {
constexpr std::uintptr_t freeCamFlag       = 0x75ef50;   /* FreeCamera::m_enableFreeCamera (byte) */
constexpr std::uintptr_t inputThreshold    = 0x6d9e74;   /* float 0.5, PlayerInput::isKeyPressed */
/* FreeCamera::followNextPlayer(char dir), thiscall, ret 4 */
constexpr std::uintptr_t followNextPlayer  = 0x4ce370;
/* its two bot checks: mov r,[esi]; mov ecx,esi; call [r+0x58] (isAI); test al,al; jne skip */
constexpr std::uintptr_t botCheck1         = 0x4ce3e5;
constexpr unsigned char  kBotCheck1Code[7] = {0x8b, 0x16, 0x8b, 0xce, 0xff, 0x52, 0x58};
constexpr std::uintptr_t botCheck2         = 0x4ce4a4;
constexpr unsigned char  kBotCheck2Code[7] = {0x8b, 0x06, 0x8b, 0xce, 0xff, 0x50, 0x58};
/* FreeCamera::handlePlayerInput(IPlayer*, PlayerInput const&, float) 0x4cf210 */
constexpr unsigned char  kFlagReadCode[5]  = {0xa0, 0x50, 0xef, 0x75, 0x00};   /* mov al,[flag] */
constexpr std::uintptr_t modeSelectA       = 0x4cf221;
constexpr std::uintptr_t modeSelectB       = 0x4cf2ba;
constexpr std::uintptr_t spectateInputHook = 0x4cf25f;   /* je 0x4cf6cc (no game server) */
constexpr unsigned char  kInputCode[6]     = {0x0f, 0x84, 0x67, 0x04, 0x00, 0x00};
constexpr std::uintptr_t cButtonCallSite   = 0x4cf282;   /* push 0; mov ecx,esi; call followNextPlayer */
constexpr unsigned char  kCButtonCode[9]   = {0x6a, 0x00, 0x8b, 0xce, 0xe8, 0xe5, 0xf0, 0xff, 0xff};
/* FreeCamera::updateDeathCamera 0x4ce890 starts with mov al,[flag] */
constexpr std::uintptr_t deathCamCheck     = 0x4ce890;
/* FreeCameraNetworkable::updateStateMask: mov cl,[flag] @ 0x513a3b (ebp = this) */
constexpr std::uintptr_t stateMaskHook     = 0x513a3b;
constexpr unsigned char  kStateMaskCode[6] = {0x8a, 0x0d, 0x50, 0xef, 0x75, 0x00};
}

} // namespace bfaddr
