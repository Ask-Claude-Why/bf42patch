#pragma once
/*
 * bf42patch — CENTRAL ADDRESS TABLE
 *
 * Every absolute address the patch pokes at lives here, and nowhere else.
 *
 * ─── WHAT BELONGS IN THIS FILE ────────────────────────────────────────────
 *   Absolute addresses into the game executable's image: function entry
 *   points, hook sites, resume targets, and global variables. These are
 *   facts about ONE SPECIFIC BINARY, not about BF1942 in general.
 *
 * ─── WHAT DOES NOT BELONG HERE ────────────────────────────────────────────
 *   Struct field offsets (FreeCamera+0x120), vtable slot offsets, and magic
 *   constants like the GameSpy product id. Those are relative and describe
 *   object layout, not image layout — they stay next to the code that uses
 *   them.
 *
 * ─── PORTING ──────────────────────────────────────────────────────────────
 *   All values below are offsets into the 32-bit Linux dedicated server
 *   `bf1942_lnxded.static`. The Windows dedicated server is a different
 *   executable with an entirely different layout: every single number here
 *   would have to be re-found in it. That re-derivation, not the mprotect ->
 *   VirtualProtect swap, is the bulk of a Windows port.
 *
 *   When a second binary is supported, add a sibling `namespace win_ded`
 *   with the same member names, and switch the `using namespace` below.
 *
 * ─── CONVENTION ───────────────────────────────────────────────────────────
 *   Reference these as `bfaddr::<subsystem>::<name>`, e.g.
 *       bfaddr::chat::handleChatMessage
 *
 *   NOTE: `bfaddr` is deliberately NOT named `addr` — the spectator section
 *   already owns a `bf_patch::addr` namespace for its struct offsets.
 */

#include <cstddef>
#include <cstdint>

namespace bfaddr {
namespace linux_static {   /* bf1942_lnxded.static */

/* ─────────────────────────────────────────────────────────────────────────
 * Player lookup
 * ───────────────────────────────────────────────────────────────────────── */
namespace playerinfo {

/* PB_getPlayerInfo(int id, char* buf) — cdecl. Fills a flat buffer:
 *   +0x00  display name (<=32 bytes, NUL at +0x20)
 *   +0x21  CD-key hash  (only when CD-key auth is on)
 *   +0x42  "ip:port"    (NUL at +0x62; "localhost" for the local player)
 *   +0x68  "team=%d"
 * Returns 1 on success, 0 otherwise. Null-defensive internally. */
constexpr std::uintptr_t PB_getPlayerInfo = 0x080d83e0;

} // namespace playerinfo

/* ─────────────────────────────────────────────────────────────────────────
 * Chat
 * ───────────────────────────────────────────────────────────────────────── */
namespace chat {

constexpr std::uintptr_t handleChatMessage = 0x08134a70;
constexpr unsigned char  kHandleChatMessageCode[5] = {0x55, 0x89, 0xe5, 0x57, 0x56};

/* Per-connection chat delivery.
 * Layout (confirmed from Ghidra decompilation of handleChatMessage):
 *   ClientConnection + 0x2c  -> StringManager* (per-connection outbox)
 *   addStringMsg(stringMgr, &text, channel, senderId, srvFlag, flag2)
 *     text is an old-GCC-ABI std::string const& (pointer to a char* backed
 *     by a { length, capacity, refcount } header 12 bytes before the data).
 *     channel 1 = global, senderId -1 = server, srvFlag 1 = grey line. */
constexpr std::uintptr_t getClient    = 0x08134250; /* ClientConnection* by player id  */
constexpr std::uintptr_t addStringMsg = 0x0815d280; /* queue chat line to ONE conn     */

/* EventLogger + console engine bindings.
 * All __thiscall on Linux = cdecl with `this` first. String parameters are
 * old-GCC-ABI std::string const&. */
constexpr std::uintptr_t beginEvent   = 0x08057e10;
constexpr std::uintptr_t addParamStr  = 0x080582e0;
constexpr std::uintptr_t addParamInt  = 0x08058480;
constexpr std::uintptr_t endEvent     = 0x08058180;
constexpr std::uintptr_t setup        = 0x08716b64;
constexpr std::uintptr_t mainConsole  = 0x087b8adc;
constexpr std::uintptr_t getPlayer    = 0x08116050; /* ClientConnection::getPlayer      */

/* Offsets used by chat.cpp. */
constexpr std::size_t stringMgrOffset   = 0x2c;   /* ClientConnection -> StringManager*   */
constexpr std::size_t eventLoggerOffset = 0x410;  /* *setup -> EventLogger*               */
constexpr std::size_t consolePrintSlot  = 0x10;   /* mainConsole vtable: print(string)    */

} // namespace chat

/* ─────────────────────────────────────────────────────────────────────────
 * Server frame hook
 * ───────────────────────────────────────────────────────────────────────── */
namespace gamestart {

/* Plain cdecl (`this` is the first stack arg). */
constexpr std::uintptr_t updateGameLogic        = 0x081505c0;
constexpr unsigned char  kUpdateGameLogicCode[5] = {0x55, 0x89, 0xe5, 0x57, 0x56};

} // namespace gamestart

/* ─────────────────────────────────────────────────────────────────────────
 * Timer (randomized collision-update delay)
 * ───────────────────────────────────────────────────────────────────────── */
namespace timer {

constexpr std::uintptr_t patchSite = 0x08272fc6; /* 10 bytes overwritten */
constexpr std::uintptr_t resume    = 0x08272fd2; /* patchSite + PATCH_SIZE */

} // namespace timer

/* ─────────────────────────────────────────────────────────────────────────
 * Follow-bots spectator camera
 *
 * Struct offsets (FreeCamera+0x120 etc.), the GameSpy product id, and vtable
 * slots are NOT here — see bf_patch::addr in the spectator source.
 * ───────────────────────────────────────────────────────────────────────── */
namespace spectator {

constexpr std::uintptr_t freeCamFlag       = 0x08720da0; /* FreeCamera::m_enableFreeCamera (byte)   */
constexpr std::uintptr_t inputThreshold    = 0x086b05e8; /* float, analog press threshold           */
constexpr std::uintptr_t followNextPlayer  = 0x081b0150; /* FreeCamera::followNextPlayer(this, dir) */

constexpr std::uintptr_t botCheck1         = 0x081b01e8; /* TEST AL,AL / JNZ skip-bot (loop 1) */
constexpr std::uintptr_t botCheck1Skip     = 0x081b01cb;
constexpr std::uintptr_t botCheck1Resume   = 0x081b01ef;

constexpr std::uintptr_t botCheck2         = 0x081b02d2; /* TEST AL,AL / JNZ skip-bot (loop 2) */
constexpr std::uintptr_t botCheck2Skip     = 0x081b02b4;
constexpr std::uintptr_t botCheck2Resume   = 0x081b02d9;

constexpr std::uintptr_t spectateInputHook = 0x081afbb5; /* handlePlayerInput: near JZ before C-check */
constexpr std::uintptr_t spectateInputRet  = 0x081af1a6; /* handlePlayerInput: function return        */
constexpr std::uintptr_t spectateCFallthru = 0x081afbbb; /* handlePlayerInput: normal C-button code   */

constexpr std::uintptr_t cButtonCallSite   = 0x081afc06; /* PUSH../CALL followNextPlayer (C button) */
constexpr std::uintptr_t cButtonResume     = 0x081afc10;

constexpr std::uintptr_t modeSelectA       = 0x081af1b0; /* handlePlayerInput: MOV AL,[freecam flag] #1 */
constexpr std::uintptr_t modeSelectAResume = 0x081af1b5;

constexpr std::uintptr_t modeSelectB       = 0x081afc4b; /* handlePlayerInput: MOV AL,[freecam flag] #2 */
constexpr std::uintptr_t modeSelectBResume = 0x081afc50;

constexpr std::uintptr_t deathCamCheck     = 0x081b035c; /* updateDeathCamera: CMP byte[flag],0 / JNZ ret */
constexpr std::uintptr_t deathCamProceed   = 0x081b0369;
constexpr std::uintptr_t deathCamReturn    = 0x081b09ed;

/* FreeCameraNetworkable::updateStateMask — the server-side serializer that
 * replicates each FreeCamera's state to clients. At stateMaskHook it reads the
 * GLOBAL free-cam flag into the outgoing snapshot; we replace that read with
 * the per-player effective flag so a following player's client receives
 * free-cam=OFF (and thus runs smooth spectator interpolation). */
constexpr std::uintptr_t stateMaskHook     = 0x08229a1f; /* MOV AL,[m_enableFreeCamera] */
constexpr std::uintptr_t stateMaskResume   = 0x08229a24; /* MOV [EDX+EDI+0x34],AL       */

/* Durable player identity (CD-key hash), used as the persistence key. */
constexpr std::uintptr_t gcdGetKeyHash     = 0x0810d640; /* gcd_getkeyhash(product, id) -> char* */
constexpr std::uintptr_t keyHashDefault    = 0x086afc96; /* gcd_getkeyhash "not found" return ptr */

} // namespace spectator

/* ─────────────────────────────────────────────────────────────────────────
 * BF42 Plus client-version detection
 * ───────────────────────────────────────────────────────────────────────── */
namespace plusver {

/* Hook site inside the function at 0x08436560; at hookSite the packet pointer
 * is live. The 5 stolen bytes are MOV BL,[EAX] (8A 18) + LEA EDX,[EDI+8]
 * (8D 57 08). Execution resumes at `resume`. */
constexpr std::uintptr_t hookSite = 0x08436574;
constexpr std::uintptr_t resume   = 0x08436579;

/* GameServer::kickPlayer(this, int id, const char *reason): stores the reason in
 * the BFPlayer (+0x19c std::string) and queues the kick; GameServer::kickPlayers
 * then closes the connection with type 22 and that reason
 * (closeClientConnection -> NetServer::sendDisconnect, up to 512 chars). */
constexpr std::uintptr_t kickPlayerReason = 0x08148dc0;
constexpr std::ptrdiff_t kickThisOffset   = 0;      /* `this` = the GameServer itself */

} // namespace plusver

/* ─────────────────────────────────────────────────────────────────────────
 * Artillery ghost fix / vehicle logging
 * ───────────────────────────────────────────────────────────────────────── */
namespace artfix {

constexpr std::uintptr_t enterVehicle        = 0x0814e860;
constexpr std::uintptr_t exitVehicle         = 0x0814e2c0;
constexpr std::uintptr_t getRelevantObjects  = 0x08137390;
constexpr std::uintptr_t ghostObject         = 0x08141820;
constexpr std::uintptr_t getRootParent       = 0x0818d4b0;
constexpr std::uintptr_t getArtPosDirect     = 0x08318c10;
constexpr std::uintptr_t getArtPosThunk      = 0x0831abc0;
constexpr std::size_t    plVehicleSlot       = 0x3c;   /* IPlayer getVehicle                    */
constexpr std::size_t    worldPosSlot        = 0x38;   /* IObject getAbsolutePosition           */
constexpr std::size_t    objListBegin        = 0x494;  /* GameServer: NetworkableDescriptor* list */
constexpr std::size_t    objListEnd          = 0x498;

} // namespace artfix

/* ─────────────────────────────────────────────────────────────────────────
 * Emitter spawn fix  (EffectBundle object spawning on dedicated servers)
 *
 * Lets emitter-based spawns (e.g. wreck -> raft via a spawn EffectBundle) fire
 * on the headless server, which normally suppresses particle/effect emitters.
 * handleMessage is fully replaced by our reimplementation (a 5-byte jmp over
 * the prologue), so the original entry bytes must match { 55 89 E5 57 56 }.
 *
 * Struct/vtable offsets (Emitter+0x4c template, +0x41a isSpawnEffect,
 * +0x330 spawn-template name, +0x50 parent, the local-transform matrix at
 * +0x74, and the queryInterface/spawnObject/getPosition vtable slots) are
 * object-layout facts and live next to the code in emitter.cpp, not here.
 * ───────────────────────────────────────────────────────────────────────── */
namespace emitter {

constexpr std::uintptr_t bfGame             = 0x0870d918; /* == rules::gameGlobal (same singleton) */
constexpr std::uintptr_t iidGameServer      = 0x086b1cf8; /* IID_IGameServer (int)                 */
constexpr std::uintptr_t objTemplateManager = 0x0871dc28; /* ObjectTemplateManager* (ptr)          */
constexpr std::uintptr_t debugNoParticles   = 0x08725780; /* mDebugNoParticles (byte)              */
constexpr std::uintptr_t getTemplate        = 0x081d5f10; /* ObjectTemplateManager::getTemplate    */
constexpr std::uintptr_t handleMessage      = 0x081e5b70; /* Emitter::handleMessage (hook site)    */
constexpr std::uintptr_t playEffect         = 0x0805db78; /* dedi-guard JNZ, NOP'd (6 bytes)       */

} // namespace emitter

/* ─────────────────────────────────────────────────────────────────────────
 * Mobile / vehicle ping compensation
 * ───────────────────────────────────────────────────────────────────────── */
namespace latency {

/* ── Confirmed game globals ─────────────────────────────────────────────── */
constexpr std::uintptr_t soldierLatency = 0x0872ede4; /* BFSoldierTemplate::latency (float) */
constexpr std::uintptr_t simFps         = 0x08716b5c; /* g_simulationFps (float, = 30.0)    */
constexpr std::uintptr_t maxPingSeconds = 0x086c4f74; /* max ping cap (float, in seconds)   */
constexpr std::uintptr_t playerManager  = 0x0871dc2c; /* ptr                                */

/* Soldier collision-mesh bounding radius (this+0x34) in computeBoundingValues.
 * Stock 1.61 CALCULATES it here (x87 code); the Hit Registration Patch
 * (Soldierr) replaced that code with "fld [0x083afcb3]; jmp" and an inline
 * float constant at 0x083afcb3. Only that variant has a constant to write:
 * soldierBoundRSite must hold kSoldierBoundRCode first. */
constexpr std::uintptr_t soldierBoundRSite = 0x083afca2;
constexpr unsigned char  kSoldierBoundRCode[16] = {
    0xdd, 0xd8, 0xdd, 0xd8, 0xdd, 0xd8, 0xdd, 0xd8,   /* fstp st(0) x4          */
    0xd9, 0x05, 0xb3, 0xfc, 0x3a, 0x08,               /* fld dword [0x083afcb3] */
    0xeb, 0x05 };                                     /* jmp over the constant  */
constexpr std::uintptr_t soldierBoundR  = 0x083afcb3;

constexpr std::uintptr_t cidSoldier     = 0x086c2b88; /* CID_BFSoldierTemplate (int) */
constexpr std::uintptr_t cidPco         = 0x086d3c44; /* CID_PlayerControlObjectTemplate (int) */

/* FIXED: cidPco used to be 0x086c2b90, which is CID_ProjectileTemplate, not the
 * PCO CID. Confirmed in Ghidra: PlayerControlObjectTemplate::getClassID()
 * (0x083199f0) returns [0x086d3c44], and performMobileCollisionUpdate compares
 * against 0x086d3c44 as CID_PlayerControlObjectTemplate. 0x086c2b90 is what
 * checkObjectVsObject / fireBarrel / handleCollision use as the projectile CID.
 * With the old value no tank/plane was ever classified as a vehicle. */
constexpr std::uintptr_t cidProjectile  = 0x086c2b90;

/* ── Hook targets ───────────────────────────────────────────────────────── */
constexpr std::uintptr_t mobileUpdate   = 0x08147580; /* performMobileCollisionUpdate           */
constexpr std::uintptr_t physNode       = 0x08253570; /* PhysicsNode::updatePositionalPhysics   */
constexpr std::uintptr_t checkObj       = 0x08257030; /* PointResponsePhysics::checkObjectVsObject */

/* Engine soldier lag-comp, replaced by the patch. checkObjectVsObject calls
 * BFSoldier::getLatencyPosition(this, IPlayer*) from exactly one place: the
 * 5-byte `CALL rel32` (E8 9c a5 01 00) at getLatPosCall. The patch re-points
 * that call at its own function (same cdecl/thiscall signature, returns a
 * pointer to a 3-float position). The engine saves the soldier's node position
 * before the call and restores it after the hit test, so no save/restore is
 * needed on our side. */
constexpr std::uintptr_t getLatPosCall  = 0x0825765f; /* CALL BFSoldier::getLatencyPosition */
constexpr std::uintptr_t getLatPosFn    = 0x08271c00; /* BFSoldier::getLatencyPosition      */

/* getRootParent(ICompositeObject const*) — cdecl. Walks +0x50 (parent) until
 * the root flag (byte +7 & 2); caches the result at +0xd4. */
constexpr std::uintptr_t getRootParent  = 0x0818d4b0;
constexpr std::uintptr_t iidComposite   = 0x086c2a58; /* IID_ICompositeObject (int)          */
constexpr std::uintptr_t worldTime      = 0x087435a0; /* _mWorldTime (double, seconds)       */

/* PlayerControlObjectTemplate vtable slot of getVehicleType() (returns
 * [tmpl+0x1e0], set by ObjectTemplate.setVehicleType). Primary vtable at
 * 0x0873eba8 (offset-to-top 0): slot 3 = getClassID, slot 68 (0x0873ecb8) =
 * getVehicleType 0x0831b9c0 (the non-thunk version). */
constexpr int pcoGetVehicleTypeSlot   = 68;
constexpr int pcoIfaceOff             = 0;     /* the slot is in the primary vtable */

/* Offsets and vtable slots (bytes) shared with the Windows port. */
constexpr int plIsRemoteSlot   = 0x54;   /* IPlayer: getIsRemote (shooter gate) */
constexpr int plPingOff        = 0x94;   /* BFPlayer: ping, int ms              */
constexpr int plControlSlot    = 0x3c;   /* IPlayer: controlled object          */
constexpr int pmGetPlayerSlot  = 0x18;   /* PlayerManager::getPlayer(id, 0, 0)  */
constexpr int projShooterOff   = 0x108;  /* projectile: shooter player id       */
constexpr int objPositionSlot  = 0x38;   /* getAbsolutePosition                 */
constexpr int objTransformSlot = 0x40;   /* getTransform                        */

/* ResponsePhysics::checkObjectVsObject — the non-point-physics sibling bombs
 * take. Signature (this, IObject* a, IObject* b, float, float); GCC thiscall =
 * cdecl with `this` first. Entry prologue is PUSH EBP / MOV EBP,ESP / PUSH EDI
 * / PUSH ESI = a clean 5-byte boundary for the trampoline. */
constexpr std::uintptr_t checkObjResp   = 0x08259690;

constexpr std::uintptr_t getBFPlayer    = 0x08052ac0; /* getBFPlayer(IPlayer*) -> BFPlayer* */

/* BFPlayer::getIsRemote() const -> byte at BFPlayer+0x14a (non-zero = remote
 * network client; zero = bot / local). Callable as fn(bfplayer) on Linux GCC. */
constexpr std::uintptr_t getIsRemote    = 0x08056150;

/* Four getBoundingRadius variants, hooked to cover all object classes.
 * All return longdouble via x87 ST0, __thiscall (`this` on stack). */
constexpr std::uintptr_t radius1        = 0x08165630; /* BCompositeObject<IPlayerObject>::getBoundingRadius    */
constexpr std::uintptr_t radius2        = 0x08194600; /* BCompositeObject<ICompositeObject>::getBoundingRadius */
constexpr std::uintptr_t radius3        = 0x08193860; /* BObject<IPlayerObject>::getBoundingRadius             */
constexpr std::uintptr_t radius4        = 0x08195c60; /* BObject<ICompositeObject>::getBoundingRadius          */

constexpr std::uintptr_t updateCuller   = 0x0819c590; /* ObjectManager::updateObjectInCuller(this, IObject*) */

/* Broad-phase candidate injection. objectVector is
 * std::vector<IObject*> { _M_start, _M_finish, _M_eos }. */
constexpr std::uintptr_t getCollisionObjects = 0x0825d5c0;
constexpr std::uintptr_t objectVector        = 0x0879cfc0;

/* ── Reference only: not currently poked, kept for orientation ───────────── */
/*   0x08271c00  BFSoldier::getLatencyPosition                                */
/*   0x08271e30  BFSoldier::handleUpdate  (ring buffer writer)                */
/*   0x087435a0  _mWorldTime (double)                                         */
/*   0x08259d04  narrow-phase test site  (rewind point, response path)        */
/*   0x08259d1f  physics response site   (restore point, response path)       */
/*                                                                            */
/* DISCREPANCY: an older comment in the original source listed playerManager  */
/* as 0x086b1cf8, while the live constant is 0x0871dc2c (above). The constant */
/* is what the running code used; the comment was stale. Preserved here so    */
/* the disagreement isn't silently lost.                                      */

} // namespace latency

/* ─────────────────────────────────────────────────────────────────────────
 * Vehicle kill credit   (killcredit.cpp)
 * Also uses bfaddr::latency:: iidComposite, getRootParent, worldTime, cidPco,
 * cidSoldier, playerManager, getBFPlayer.
 * ───────────────────────────────────────────────────────────────────────── */
namespace killcredit {

/* GameServer::giveDamage(this, IObject*, float dmg, int attackerId, int,
 *   int damageType, Pos3, int, bool, bool) — the only damage entry point (its
 *   sole caller is the vtable thunk 0x08159960, slot 0xf4). With attackerId ==
 *   -1 it falls back to the target Armor's getLastHitPlayer(): that is how a
 *   fall/crash death gets credited. Prologue 55 89e5 57 56 = 5-byte boundary.
 *
 * BFSoldier::setExitedFromVehicle(this = soldier, IObject *vehicleRoot) — the
 *   bail-out point: GameServer::exitVehicle -> PCO vfunc +0x24 =
 *   PlayerControlObject::exit(bool) (0x08317d00) calls it with
 *   getRootParent(seat). Stores the vehicle at soldier+0x580, but the engine
 *   clears that after 2 s (message 0x16), so it can't be used later.
 *   Prologue 55 89e5 53 51 = 5-byte boundary.
 *   (PlayerControlObject::exitPlayer 0x083183d0 is NOT on the bail-out path.)
 *
 * Armor (component id 0xc4a4, via ICompositeObject vfunc +0x28, walked up the
 * +0x50 parents exactly like _giveDamage). Armor vtable 0x0871d228:
 *   +0x74 setLastHitPlayer(int)  (sets +0x14, timer +0x2c = 2.0; ignored if dead)
 *   +0x78 getLastHitPlayer()     +0x7c setLastHitCanTK(bool) +0x80 getLastHitCanTK()
 *   +0x84 setLastHitDamageType() +0x88 getLastHitDamageType()
 * Armor::update counts the +0x2c timer down for vehicles always, but for a
 * soldier ONLY while he touches the ground — so a mark given at bail-out
 * survives the whole fall. */
constexpr std::uintptr_t giveDamage     = 0x0814b2e0; /* GameServer::giveDamage            */
/* GameServer::_giveDamage(this, IObject*, float, int attacker, int, int dmgType,
 *   Pos3, int, bool, bool, bool). Called by giveDamage AND directly by
 *   gameStatusPlaying (0x081510d3) for the queued player projectile hits — the
 *   only place bullet hits pass. Prologue 55 89e5 57 56 = 5-byte boundary. */
constexpr std::uintptr_t giveDamageImpl = 0x0814b870; /* GameServer::_giveDamage           */
constexpr std::uintptr_t soldierExited  = 0x08277220; /* BFSoldier::setExitedFromVehicle   */
constexpr int            armorCompId    = 0xc4a4;
/* Shared with the Windows port. */
constexpr int            getComponentSlot = 0x28;     /* ICompositeObject::getComponent(id, iid) */
constexpr std::size_t    vehSeatPlayerOff = 0x124;    /* PCO: occupying IPlayer* (getOccupingPlayer) */
constexpr std::size_t    plTeamOff        = 0x7c;     /* BFPlayer: team */

} // namespace killcredit

/* ─────────────────────────────────────────────────────────────────────────
 * Network / tick patches
 *
 * The type-5 table is populated by a static initialiser in the game binary at
 * 0x0813adf0, which runs AFTER our .so constructor — hence the deferred first
 * apply via the __libc_start_main interposer. The rest are immediates baked
 * into .text (self-modifying-code writes).
 * ───────────────────────────────────────────────────────────────────────── */
namespace net {

constexpr std::uintptr_t type5Hz      = 0x087881FC; /* g_connectionTypes entry+0x04 freq     */
constexpr std::uintptr_t type5Bytes   = 0x08788204; /* g_connectionTypes entry+0x0C pkt size */
constexpr std::uintptr_t objectsTick  = 0x0814315C; /* transmit immediate                    */
constexpr std::uintptr_t eventBudget  = 0x081155FB; /* PUSH 0xFA imm (250)                   */
constexpr std::uintptr_t dlWindow1    = 0x08117940; /* MOV [ECX+0xB8] imm                    */
constexpr std::uintptr_t dlWindow2    = 0x081183A6; /* MOV [EDI+0xB8] imm                    */
constexpr std::uintptr_t dlFragment   = 0x08119A0D; /* MOV EAX imm (128)                     */

/* Reference only: 0x0813adf0  static initialiser that fills g_connectionTypes */

} // namespace net

/* ─────────────────────────────────────────────────────────────────────────
 * Fast join / loading   (joinspeed.cpp)
 *
 * g_connectionTypes (0x08788180, 24-byte entries, filled by 0x0813adf0):
 *   +0x04 update Hz, +0x0c packet bytes.  type 0/1: 4 Hz 260 B, 2: 10 Hz 350 B,
 *   3: 20 Hz 400 B, 4: 20 Hz 512 B, 5 (CTLanT1): 20 Hz 640 B.
 * GameServer::processReceivedPackets calls setConnectionType(id, 0) when a
 *   client connects (call at 0x08138556, return address 0x0813855b): the whole
 *   database is then sent at type 0 = ~1 KB/s.
 * ClientConnection (GameServer::getClient): +0x0c Hz, +0x10 packet bytes,
 *   +0x20 GameEventManager*, +0x12c connection type.
 * ClientConnection::transmitMsgs passes a 250-byte budget (push 0xfa @
 *   0x081155fa) as the 4th argument of GameEventManager::transmit.
 * GameServer+0x4c8 = max allowed connection type.
 * Event vtable slot 0 = getType(): 15 ConnectionType, 53 DatabaseCompleteAck.
 * All three hooked prologues are 55 89e5 57 56 (5-byte boundary).
 * ───────────────────────────────────────────────────────────────────────── */
namespace joinspeed {

constexpr std::uintptr_t setConnectionType   = 0x08132f60; /* GameServer::setConnectionType(int, ConnectionType) */
constexpr std::uintptr_t connectRetAddr      = 0x0813855b; /* return address of the connect-time call            */
constexpr std::uintptr_t handleGameEvent     = 0x08135cb0; /* GameServer::handleGameEventManagerEvent(int, GameEvent*) */
constexpr std::uintptr_t gemTransmit         = 0x0812d770; /* GameEventManager::transmit(BitStream*, PacketStatus&, uint) */
constexpr std::uintptr_t getClient           = 0x08134250; /* GameServer::getClient(int) const                    */
constexpr std::size_t    gsMaxTypeOff        = 0x4c8;      /* GameServer: max allowed connection type            */
constexpr std::size_t    ccTypeOff           = 0x12c;      /* ClientConnection: connection type                  */

} // namespace joinspeed

/* ─────────────────────────────────────────────────────────────────────────
 * Bot projectile crash fix   (aifix.cpp)
 *
 * IAICollisionHandler::instance -> AICollisionHandler: +0x04 slot count,
 *   +0x08 slot array (one slot* per bot). Slot: +0x00 Projectile*,
 *   +0x04 active, +0x05 passed. updateBotProjectiles (0x084650e0) calls
 *   proj->vtable[0x38] for every active && !passed slot.
 * Slots are cleared only by removeBotProjectile (0x08465260), from
 *   BotMain::event_shotTimeOut / planExecution — never when the bot is
 *   deactivated (handleProjectileTimeout 0x08464450 skips it).
 * vtable for world::Projectile (no subclasses): [5] = ~Projectile complete
 *   (0x0831e010), [6] = ~Projectile deleting (0x0831e040).
 * ───────────────────────────────────────────────────────────────────────── */
namespace aifix {

constexpr std::uintptr_t aiCollisionInstance = 0x0874fb1c; /* IAICollisionHandler::instance (pointer) */
constexpr std::uintptr_t projectileVtable    = 0x0873f2c0; /* vtable for world::Projectile           */
constexpr std::uintptr_t projectileDtorD1    = 0x0831e010; /* vtable[5] expected value               */
constexpr std::uintptr_t projectileDtorD0    = 0x0831e040; /* vtable[6] expected value               */

/* Bot shot memory: BotMain +0x11c std::list<pair<FireObject*, id>> (owns the
 * FireObjects), +0x12c std::map<id, FireObject*> (header node pointer at +0,
 * node count +4; node base: color, parent +4, left +8, right +0xc).
 * BotMain::reset frees the list's FireObjects but keeps the map; updateMemory
 * (0x085244e0) then reads the freed FireObject's table (0x085252be).
 * _M_erase(tree, node): cdecl, frees a whole subtree. */
constexpr std::uintptr_t botMainReset        = 0x0852c1a0;
constexpr std::uintptr_t fireMapEraseNodes   = 0x0852f7a0;
constexpr std::uintptr_t botMainFireMap      = 0x12c;

} // namespace aifix

/* ─────────────────────────────────────────────────────────────────────────
 * Custom map-vote entries
 *  Setup (at *setupPtr): +0x180 std::list<CampaignEntry> map list (header
 *  node pointer at +0), +0x23c current CampaignEntry.
 *  list node: +0 next, +4 prev, +8 CampaignEntry { std::string name;
 *  int gamePlayMode; std::string mod }.
 * ───────────────────────────────────────────────────────────────────────── */
namespace mapvote {

constexpr std::uintptr_t setupPtr      = 0x08716b64; /* Setup* (pointer)                              */
constexpr std::uintptr_t sendMapList   = 0x08134360; /* GameServer::sendMapList(int)       55 89 e5 57 56 */
constexpr std::uintptr_t changeMapIdx  = 0x081496b0; /* GameServer::changeMap(int)         55 89 e5 56 53 */
/* Coop bots: gameStatusPreGame fills the server up to max players with bots
 * (createUnspawnedAIPlayer + AIMain::activateBot) while GameServer+0x468
 * (autoSpawnBots, set true by the constructor) is non-zero. */
constexpr std::uintptr_t gameStatusPreGame = 0x08150950; /* GameServer::gameStatusPreGame(float) 55 89 e5 57 56 */
constexpr std::uintptr_t autoSpawnBotsOff  = 0x468;      /* GameServer member offset (bool)                    */
constexpr std::uintptr_t getClient     = 0x08134250; /* GameServer::getClient(int) -> ClientConnection*   */
constexpr std::uintptr_t mapEventCtor  = 0x0811eaa0; /* MapEvent(bool, string const&, GPM, string const&) */
constexpr std::uintptr_t gemAddEvent   = 0x0812d610; /* GameEventManager::addEvent(StreamableEvent const&) */
/* castVote: map-index bound check "add $0x10,%esp; dec %eax; cmp %eax,0x14(%ebp);
 * jbe ok" (83 c4 10 48 39 45 14 76 4a) — replaced by a jmp to a thunk. */
constexpr std::uintptr_t voteBoundSite = 0x081499ad;
constexpr std::uintptr_t voteBoundBad  = 0x081499b6; /* index out of range: "map not found" reply */
constexpr std::uintptr_t voteBoundOk   = 0x08149a00; /* index accepted                            */
/* castVote, a NEW vote: "mov 0x31c(%eax),%eax; push %eax" (eax = GameServer,
 * gs+0x31c = admin.votingTime as float) = the time argument of the following
 * Vote::issueVote call at 0x08149a7f. 7 bytes; we come back at the push %ebx.
 * 0xc(%ebp) = vote type (0 = map, 1 = kick player, 2 = kick team player),
 * 0x14(%ebp) = map index. eax/ecx/edx are dead here (the call clobbers them). */
constexpr std::uintptr_t voteTimeSite  = 0x08149a77;
constexpr std::uintptr_t voteTimeBack  = 0x08149a7e;
/* castVote, the copy of the vote time put in the event to the clients (their
 * countdown), only for a new vote: "mov 0x31c(%edi),%eax" (edi = GameServer),
 * 6 bytes; then "mov %eax,-0xf7(%ebp)". */
constexpr std::uintptr_t voteEventSite = 0x08149b47;
constexpr std::uintptr_t voteEventBack = 0x08149b4d;
/* castVote, the per-player "Minimum 180 seconds between issuing votes" check:
 * "mov -0x26c(%ebp),%eax" (BFPlayer*), 6 bytes, then flds 0x1a0(eax,type*4)
 * = the player's last vote time. voteWaitOk = past the check (vote issued),
 * voteWaitFail = the shared "formatString(esi, fmt, ...); sayClient" path
 * (stock pushes edx, 0xb4, fmt 0x086c07a0 and esi = lea -0x168(%ebp) first). */
constexpr std::uintptr_t voteWaitSite  = 0x08149a25;
constexpr std::uintptr_t voteWaitStock = 0x08149a2b;
constexpr std::uintptr_t voteWaitOk    = 0x08149a45;
constexpr std::uintptr_t voteWaitFail  = 0x081498d8;
/* The same fail path just after its sayClient call: destroys the string at
 * -0x168(%ebp) and -0x158(%ebp), returns false. Entered with 8 words to pop. */
constexpr std::uintptr_t voteFailNoSay = 0x081498f0;
constexpr std::uintptr_t formatString  = 0x08374050; /* ref2::formatString(char const*, ...) -> std::string (hidden ptr, ret $4) */
/* castVote, after issueVote + getExactTime: "fstps 0x1a0(%edx,%edi,4)" stores
 * the player's last vote time (7 bytes). */
/* Chat map vote (!mapvote). A client vote carries the map index in one byte
 * (VoteEvent +0x0c, handleGameEventManagerEvent 0x0813682b), hence the menu cap.
 * castVote(gs, type, playerId, index, option 0, team 0 = the player's team):
 * a new vote, or a yes vote when the same index is running. The map vote is
 * the Vote at GameServer+0x320 (getVoteObjectFromType type 0): +0x04 float end
 * time (getExactTime clock), +0x30 int index. */
constexpr std::uintptr_t castVote       = 0x081497c0; /* GameServer::castVote(VoteType,int,int,VoteOption,int) */
constexpr std::uintptr_t voteInProgress = 0x0815de60; /* Vote::voteInProgress()                            */
constexpr std::uintptr_t getExactTime   = 0x08418160; /* io::System::getExactTime() -> double              */
constexpr std::uintptr_t mapVoteOff     = 0x320;      /* GameServer: the map Vote                          */
constexpr std::uintptr_t voteStampSite = 0x08149a92;
constexpr std::uintptr_t voteStampBack = 0x08149a99;
constexpr std::uintptr_t mainConsole   = 0x087b8adc; /* io::Console* ; vtable[2] = executeLine     */
constexpr std::uintptr_t ignoredString = 0x087b8ae4; /* io::Console::ignoredString_ (out param)    */
constexpr std::uintptr_t strDefaultCtor = 0x0869d29a; /* std::string::basic_string() (old COW ABI)  */
constexpr std::uintptr_t strDtor        = 0x0869da80; /* std::string::~basic_string()               */

/* Next map without changing now: stock GameServer::changeMap(int) is
 * setNextLevel(setup, entry) + runNextLevel(). setNextLevel alone sets
 * Setup+0x190 and calls storeMaplist (the file the server loads after its
 * re-exec), so the round end loads that map. Hooking nextLevelInMaplist is
 * NOT enough: it only names the map, the level comes from the stored file. */
constexpr std::uintptr_t setNextLevel = 0x080bf160; /* Setup::setNextLevel(CampaignEntry const&), cdecl(setup, entry) */

/* Live bot removal. The game's own path (killPlayer, when the server is over
 * capacity): IAIMain::deactivateBot(id), then queue the BFPlayer* in the
 * std::list at GameServer+0x478; GameServer::update destroys every queued
 * player that is no longer alive (vtable +0x470 destroyPlayer). gameStatusPlaying
 * also refills bots while autoSpawnBots (+0x468) is set, so setting it back to 1
 * brings bots back without a reload. */
constexpr std::uintptr_t playerManager  = 0x0871dc2c; /* PlayerManager**; getPlayers() list at pm+0x0c   */
constexpr std::uintptr_t aiMain         = 0x0874fb8c; /* IAIMain** ; vtable +0x18 deactivateBot(int)       */
constexpr std::uintptr_t killPlayerFn   = 0x0814d920; /* GameServer::killPlayer(BFPlayer*, bool)           */
constexpr std::uintptr_t removeQueueOff = 0x478;      /* GameServer: std::list<BFPlayer*>* (to destroy)    */
constexpr std::uintptr_t gameAlloc      = 0x0869a558; /* __default_alloc_template::allocate(unsigned)      */
constexpr std::uintptr_t serverMessage  = 0x0813a090; /* GameServer::serverMessage(string const&) to all   */
/* BFPlayer: vtable +0x48 getId, +0x5c getIsAIPlayer; +0x79 bool alive */

/* gameStatusPlaying refills bots only while AISettings::getMaxNBots() !=
 * BotManager::getBotCount(). getBotCount() is the size of the slot vector
 * (+0x20/+0x24), which deactivateBot never shrinks (the bot moves from the
 * active std::list at BotManager+0x30 to the pool at +0x34, reused by
 * reactivateBot). So after removing bots the stock check never refills.
 * Site: "add $0x10,%esp; cmp %eax,%ebx" (83 c4 10 39 c3), then je fillSkip. */
constexpr std::uintptr_t fillCheckSite  = 0x08150ebe;
constexpr std::uintptr_t fillOk         = 0x08150ec9; /* add a bot            */
constexpr std::uintptr_t fillSkip       = 0x08150f52; /* enough bots          */
constexpr std::uintptr_t botManager     = 0x0874ffe8; /* IBotManager::instance */
/* GameServer::destroyPlayer(BFPlayer*), prologue 55 89e5 57 56. Called by
 * update() for every player in the destroy queue (gs+0x478). It does NOT
 * destroy the player's MultiPlayerFreeCamera (BFPlayer+0x68, made by
 * createPlayer); stock kickPlayers() destroys it first with
 * destroyObject(*(u16*)(*(player+0x74)+0x68)+4)). Without that the camera keeps its network id,
 * and a later bot in the same player slot dies in NetworkManager::assignId
 * ("Duplicate descriptor detected"). */
constexpr std::uintptr_t destroyPlayer   = 0x08133e80;
constexpr std::uintptr_t destroyObjectId = 0x081341f0; /* GameServer::destroyObject(int id)          */
constexpr std::uintptr_t objectIdMgr     = 0x0874c0d4; /* ** ; vtable +0x28 = object by id (u16)       */
constexpr std::uintptr_t playerCameraOff = 0x74;       /* BFPlayer: default camera (setDefaultCamera)      */
constexpr bool           cameraCleanup   = true;       /* destroyPlayer hook: destroy a leaving bot's camera */
constexpr std::uintptr_t objNetInfoOff   = 0x68;       /* object: network info; its +4 = u16 network id    */
constexpr std::uintptr_t activeBotsOff  = 0x30;       /* std::list<Bot*>* of active bots */

/* Soft bots-off: a bot leaves when it dies (or is not spawned). Checked every
 * frame from gameStatusPlaying / gameStatusPreGame. */
constexpr std::uintptr_t gameStatusPlaying = 0x08150df0; /* GameServer::gameStatusPlaying(float) 55 89 e5 57 56 */

/* Team balance. Stock counts bots + humans together:
 *  join/switch: GameServer::setTeam(BFPlayer*, int) — requested team 0, or
 *    autoBalance (GameServer+0x1d0) on: team = PlayerManager vtable +0x60
 *    getTeamToAddPlayer(ratio1 = gs+0x2bc, ratio2 = gs+0x2c0), counts ALL players.
 *    Site 0x08131844 "mov 0x8(%ebp),%ecx; sub $0x14,%esp" (8b 4d 08 83 ec 14);
 *    continues at 0x08131866 with eax = team and 8 extra bytes on the stack.
 *  death: GameServer::killPlayer, autoBalance on: if |all(team1) - all(team2)| > 1
 *    (PlayerManager vtable +0x5c getNrOfPlayerInTeam) the dying player, human
 *    or bot, is moved with GameServer vtable +0x144 setTeam(BFPlayer*, int).
 *    Site 0x0814dc30 "mov 0x871dc2c,%eax" (a1 2c dc 71 08); done -> 0x0814dc28.
 * BFPlayer +0x7c = team. */
constexpr std::uintptr_t joinTeamSite   = 0x08131844;
constexpr std::uintptr_t joinTeamBack   = 0x08131866;
/* GameServer::createPlayer(name, id, team, pos, rot, bool): a joining player
 * (team 0 from the client) gets getTeamToAddPlayer too. Same bytes and stack
 * layout as above; esi = the new BFPlayer*, team arg at 0x10(%ebp). */
constexpr std::uintptr_t createTeamSite = 0x08131520;
constexpr std::uintptr_t createTeamBack = 0x08131542;
constexpr std::uintptr_t deathBalSite   = 0x0814dc30;
constexpr std::uintptr_t deathBalDone   = 0x0814dc28;
constexpr std::uintptr_t teamRatio1Off  = 0x2bc;      /* float */
constexpr std::uintptr_t teamRatio2Off  = 0x2c0;      /* float */

/* Layout and prologue names shared with the Windows port (mapvote.cpp). */
constexpr std::size_t    setupMapListHead = 0x180;    /* Setup: std::list<CampaignEntry> head node* */
constexpr std::size_t    setupCurLevel    = 0x23c;    /* Setup::getCurrentLevel                      */
constexpr std::size_t    ceGpmOff         = 4;        /* CampaignEntry: name (COW string), gpm, mod  */
constexpr std::size_t    ceModOff         = 8;
constexpr std::size_t    mapEventAddOff   = 0x0c;     /* the "add" flag the stock ctor never sets    */
constexpr std::size_t    voteIdxOff       = 0x30;     /* Vote: int map index                          */
constexpr unsigned char  kSendMapListCode[5]   = {0x55, 0x89, 0xe5, 0x57, 0x56};
constexpr unsigned char  kChangeMapCode[5]     = {0x55, 0x89, 0xe5, 0x56, 0x53};
constexpr unsigned char  kPreGameCode[5]       = {0x55, 0x89, 0xe5, 0x57, 0x56};
constexpr unsigned char  kPlayingCode[5]       = {0x55, 0x89, 0xe5, 0x57, 0x56};
constexpr unsigned char  kDestroyPlayerCode[5] = {0x55, 0x89, 0xe5, 0x57, 0x56};
constexpr std::size_t    aiDeactivateSlot = 0x18;     /* IAIMain vtable: deactivateBot(int)           */
constexpr std::size_t    plGetIdSlot      = 0x48;     /* BFPlayer vtable                              */
constexpr std::size_t    plIsAISlot       = 0x5c;
constexpr std::size_t    plAliveOff       = 0x79;
constexpr std::size_t    plTeamOff        = 0x7c;
constexpr std::size_t    objMgrByIdSlot   = 0x28;
constexpr std::size_t    pmTeamCountSlot  = 0x5c;     /* PlayerManager vtable: getNrOfPlayerInTeam    */
constexpr std::size_t    pmTeamToAddSlot  = 0x60;     /* PlayerManager vtable: getTeamToAddPlayer     */
constexpr std::size_t    gsSetTeamSlot    = 0x144;    /* GameServer vtable: setTeam(BFPlayer*, int)   */

} // namespace mapvote

/* ─────────────────────────────────────────────────────────────────────────
 * Patch version in server rules
 * ───────────────────────────────────────────────────────────────────────── */
namespace rules {

constexpr std::uintptr_t gameGlobal = 0x0870d918;
/* dice::bf::bfRulesCallback(void*, void*): builds the server-browser rules
 * (GameSpy \rules\). Prologue 55 89 e5 57 56. The symbol is NOT dynamic in
 * the static binary, so LD_PRELOAD interposition never fires: JMP-hook it. */
constexpr std::uintptr_t bfRulesCallback   = 0x0804d730;
/* dice::matchmaking::ServerData::addData(keyType, const char*, const char*);
 * stock calls it as addData(*(this+8) + 0x1c, 4, key, value) for each rule. */
constexpr std::uintptr_t serverDataAddData = 0x08107390;

} // namespace rules

/* ─────────────────────────────────────────────────────────────────────────
 * Server console-command system (dice::ref2::ConsoleObjects / ConsoleObject)
 *
 * The dedicated server exposes an "object.method arg..." console, dispatched by
 * OldConsole::handleCommand. Custom commands are registered by handing a
 * std::list<ConsoleObject*> to registerConsoleObjects on the mainConsoleObjects
 * singleton; the existing dispatcher then routes matching command lines to our
 * object's virtuals. See CONSOLE_FINDINGS.md for the full RE writeup and the
 * verified vtable/member offsets.
 * ───────────────────────────────────────────────────────────────────────── */
namespace console {

/* mainConsoleObjects singleton (28-byte dice::ref2::ConsoleObjects instance).
 *   +0x0c  std::map<string,ConsoleObject*> nameToObject (NoCaseStringCompare)
 *   +0x18  std::list<ConsoleObject*>       objects                          */
constexpr std::uintptr_t mainConsoleObjects = 0x087b0ba0;

/* ConsoleObjects::registerConsoleObjects(this, std::list<ConsoleObject*>&).
 * Walks the list; for each object keys it by getObjectName()+getFunctionName()
 * (vtable +0x0c and +0x10) and inserts into the +0x0c map and +0x18 list. */
constexpr std::uintptr_t registerConsoleObjects = 0x083598a0;

/* ConsoleObjectBaseImpl::execute(this, bfs::string* argv, int argc).
 * The base command-execution flow. We point our own vtable's execute slot
 * (+0x44) at this so the game marshals args for us; it then calls, in order,
 * our checkObjectRange (+0x64), setArgFromString (+0x54) per arg,
 * executeObjectMethod (+0x4c), and getReturnValueAsString (+0x50).
 * Verified: this function's body dispatches exactly those offsets, and reads
 * argcount at this+0x1c, args[] at this+0x20, argtype[] at this+0x78. */
constexpr std::uintptr_t baseExecute = 0x08359460;

/* std::string default constructor: basic_string(this) -> constructs an EMPTY
 * COW string (shares the global empty _Rep, refcounted so it is never actually
 * freed). We use this to construct our reply slot in getReturnValueAsString
 * WITHOUT allocating — the game then owns and destroys it normally. This is the
 * crash-free way to hand back a return value across the bfs::string-by-value
 * boundary. (Reply *text* would need the (const char*, allocator) ctor or
 * assign; deferred — the command reports via the server log instead.) */
constexpr std::uintptr_t stringDefaultCtor = 0x0869d29a;

} // namespace console

} // namespace linux_static

/* ── Active binary selection ──────────────────────────────────────────────
 * Exactly one `using namespace` here. A future Windows port adds
 * `namespace win_ded` above and switches on a build flag. */
using namespace linux_static;

/* More than 64 players (features/maxplayers.cpp). GameServer::setMaxNrOfPlayers(int n),
 * cdecl (this, n): gs+0x1c = (int)(n * gs+0x2c4), clamp 64, then
 * NetServer(gs+0x18c)->vtable+0x4c(gs+0x1c). */
namespace maxplayers {
constexpr std::uintptr_t setMaxNrOfPlayers = 0x08153790;
constexpr unsigned char  kSetMaxCode[5] = {0x55, 0x89, 0xE5, 0x50, 0x50};   /* push ebp ; mov ebp,esp ; push eax ; push eax */
constexpr std::size_t    maxOffset     = 0x1c;
constexpr std::size_t    factorOffset  = 0x2c4;
constexpr std::size_t    netOffset     = 0x18c;
constexpr std::size_t    netSetMaxSlot = 0x4c;
/* The server-browser reply (bfInfoCallback, 0x0804eab0) reads Setup's own copy of
 * game.serverMaxPlayers (dice::bf::setup + 0x280). */
constexpr std::uintptr_t setupPtr          = 0x08716b64;
constexpr std::size_t    setupMaxPlayers   = 0x280;
constexpr std::uintptr_t consoleClampJump  = 0;      /* no 64 clamp in the console object on Linux */
constexpr bool           applyFromSetup    = false;  /* the console object calls setMaxNrOfPlayers itself */
}

/* BF42Plus tags in the welcome message (features/plustags.cpp).
 * GameServer::authentificationOk(this, int, int connId), cdecl. */
namespace plustags {
constexpr std::uintptr_t authOk     = 0x08139950;
constexpr unsigned char  kAuthOkCode[5] = {0x55, 0x89, 0xE5, 0x57, 0x56};   /* push ebp; mov ebp,esp; push edi; push esi */
constexpr std::uintptr_t addEvent   = 0x0812d610;   /* GameEventManager::addEvent(this, StreamableEvent const&) */
constexpr std::uintptr_t welcomeVt  = 0x0871a088;   /* WelcomeMsgEvent vtable (its constructor 0x0811f8c0) */
constexpr std::uintptr_t setupPtr   = 0x08716b64;   /* dice::bf::setup */
constexpr std::size_t    setupWelcomeLines = 0x318;
}

/* ── round winner fixes (features/ctffix.cpp; the details are there) ───── */
namespace ctffix {
constexpr std::uintptr_t scoreManager = 0x0871bb58;
constexpr std::uintptr_t ctfSite    = 0x081515a8;   /* mov eax,[scoreManager] */
constexpr unsigned char  kCtfCode[5] = {0xa1, 0x58, 0xbb, 0x71, 0x08};
constexpr std::uintptr_t ctfResume  = 0x081515ad;
constexpr std::uintptr_t ctfDecided = 0x081515da;
constexpr std::uintptr_t setAssault = 0x08158a70;   /* GameServer::setAssultTeam, replaced */
constexpr unsigned char  kSetAssaultCode[5] = {0x55, 0x89, 0xe5, 0x8b, 0x55};
constexpr std::size_t    assaultTeamOff = 0x473;
constexpr std::uintptr_t emptySite  = 0x08151ce2;
constexpr unsigned char  kEmptyCode[5] = {0x85, 0xff, 0x75, 0x12, 0x80};
constexpr std::uintptr_t getBFPlayer = 0x08052ac0;
constexpr std::size_t    plTeamOff  = 0x7c;
}

/* ── network fixes for vehicles (features/netfix.cpp; details there) ────── */
namespace netfix {
constexpr std::uintptr_t engGetNetUpdate = 0x082279d0;
constexpr unsigned char  kEngCode[5] = {0x55, 0x89, 0xe5, 0x57, 0x56};
constexpr std::uintptr_t updPco = 0x081377d0;
constexpr unsigned char  kUpdCode[5] = {0x55, 0x89, 0xe5, 0x53, 0x53};
constexpr std::size_t    ccTypeOff  = 0x12c;
constexpr std::uintptr_t connTypes  = 0x08788180;
constexpr std::uintptr_t updateRateEvVt = 0x0871a3c8;
constexpr std::uintptr_t gemAddEvent    = 0x0812d610;   /* cdecl (gem, ev) */
constexpr std::size_t    plVehicleOff = 0x4c;           /* BFPlayer::getVehicle */
constexpr std::size_t    plIdOff      = 0x58;           /* BFPlayer::getId      */
constexpr std::uintptr_t imageLo = 0x08048000, imageHi = 0x08900000;
}

} // namespace bfaddr
