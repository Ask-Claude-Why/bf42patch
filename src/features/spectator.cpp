/*
 * bf42patch — FOLLOW-BOTS SPECTATOR CAMERA  (definitions)
 *
 * Free-fly / follow camera for spectators, bots can be spectated, and the
 * per-player settings kept in player.txt.
 *
 * Windows (BF1942_w32ded.exe): the same eight patch sites (windows/addresses.h, spectator), with
 * fixed asm stubs in the DLL instead of generated trampolines (MSVC code has no frame pointer:
 * `this` is in esi and the input argument on the stack). The CD-key hash comes from
 * PB_getPlayerInfo there; FreeCamera and PlayerInput offsets differ (see addr below).
 */

#include "spectator.h"
#include "addresses.h"
#include "config.h"       // gprintf, gfprintf
#include "playerinfo.h"   // playerinfo::lookup
#include "chat.h"         // chat::send_to_player

#include <array>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <cerrno>
#include <chrono>
#include "engine.h"       // BF_THISCALL
#include "util.h"         // set_prot
#ifdef _WIN32
#  include <windows.h>    // MoveFileExA, GetCurrentDirectoryA
#else
#  include <unistd.h>     // getcwd
#endif

namespace bf_patch {


// ───────────────────────────── target addresses ─────────────────────────────
namespace addr {
    // Struct-layout offsets and magic constants only. Absolute addresses into
    // the game image live in addresses.h (bfaddr::spectator).
#ifdef _WIN32
    constexpr std::uint32_t kThisPlusOwner     = 0x13c;  // FreeCamera+0x13c: owning IPlayer* (stable key)
    constexpr std::uint32_t kThisPlusFollowIdx = 0x188;  // FreeCamera+0x188: followed target index (-1 = none)
    constexpr std::uint32_t kThisPlusTimer     = 0x174;  // FreeCamera+0x174: spectate timer (float)
    constexpr std::uint32_t kVtblGetId         = 0x44;   // IPlayer vtable offset: getId()
#else
    constexpr std::uint32_t kThisPlusOwner     = 0x120;  // FreeCamera+0x120: owning IPlayer* (stable key)
    constexpr std::uint32_t kThisPlusFollowIdx = 0x160;  // FreeCamera+0x160: followed target index (-1 = none)
    constexpr std::uint32_t kThisPlusTimer     = 0x14c;  // FreeCamera+0x14c: spectate timer (float)
    constexpr std::uint32_t kVtblGetId         = 0x48;   // IPlayer vtable offset: getId()
#endif
    constexpr std::uint32_t kNetableCamOffset  = 0x3c;   // FreeCameraNetworkable+0x3c: FreeCamera*
    constexpr std::uint32_t kGcdProduct        = 0x21d;  // BF1942 GameSpy product id
}

constexpr double kScrollRepeatInterval = 0.25; // seconds, A/D hold-to-scroll rate
constexpr double kTapMaxDuration       = 0.25; // seconds, max press length counted as a "tap"

// ───────────────────────────── low-level memory helpers ─────────────────────

class CodePatcher {
public:
    static void makeWritable(std::uint32_t addr, std::size_t len) {
        set_prot(addr, len, PROT_READ | PROT_WRITE | PROT_EXEC);
    }

    static void write(std::uint32_t addr, const std::uint8_t* bytes, std::size_t len) {
        makeWritable(addr, len);
        std::memcpy(reinterpret_cast<void*>(addr), bytes, len);
    }

    static void makeExecutable(void* buf, std::size_t len) {
        set_prot(reinterpret_cast<std::uintptr_t>(buf), len, PROT_READ | PROT_WRITE | PROT_EXEC);
    }

    // Installs a 5-byte relative JMP at `addr`, but only if the bytes currently
    // there match `expect` (a small safety net against analyzing the wrong build).
    static bool hookJmpVerified(std::uint32_t addr, const std::uint8_t* expect,
                                 std::size_t expectLen, void* trampoline) {
        if (std::memcmp(reinterpret_cast<void*>(addr), expect, expectLen) != 0) {
            ::gfprintf(stderr, "[bf_patch] hook skipped: byte mismatch at 0x%08x\n", addr);
            return false;
        }
        std::uint8_t jmp[5] = { 0xE9, 0, 0, 0, 0 };
        std::uint32_t rel = reinterpret_cast<std::uint32_t>(trampoline) - (addr + 5);
        std::memcpy(&jmp[1], &rel, 4);
        write(addr, jmp, 5);
        return true;
    }
};

// Minimal x86 byte-code emitter for hand-built trampolines.
class CodeBuffer {
public:
    explicit CodeBuffer(std::uint8_t* storage) : base_(storage), cur_(storage) {}

    std::uint32_t addr() const { return reinterpret_cast<std::uint32_t>(cur_); }
    std::uint8_t* cursor() const { return cur_; }

    void byte(std::uint8_t b) { *cur_++ = b; }
    void dword(std::uint32_t v) { std::memcpy(cur_, &v, 4); cur_ += 4; }

    // Emits a relative32 operand for an instruction that ends right after this dword.
    void rel32To(std::uint32_t target) {
        std::uint32_t from = addr() + 4;
        dword(target - from);
    }

    // Emits a short conditional jump opcode with a placeholder displacement,
    // returns the displacement byte's address for later patching via patchShortJump().
    std::uint8_t* shortJump(std::uint8_t opcode) {
        byte(opcode);
        std::uint8_t* slot = cur_;
        byte(0x00);
        return slot;
    }

    void patchShortJump(std::uint8_t* slot) {
        *slot = static_cast<std::uint8_t>(cur_ - (slot + 1));
    }

    // PUSH EBX, PUSH EBX, PUSH imm8, PUSH EAX  — original C-button call prologue shape
    void pushDirCall(std::uint8_t dirImm, std::uint32_t calleeAddr) {
        byte(0x53); byte(0x53);             // PUSH EBX ; PUSH EBX
        byte(0x6A); byte(dirImm);           // PUSH imm8
        byte(0x50);                         // PUSH EAX
        byte(0xE8); rel32To(calleeAddr);    // CALL calleeAddr
        byte(0x83); byte(0xC4); byte(0x10); // ADD ESP,0x10
    }

    // MOV byte ptr [absAddr], imm8
    void movByteAbsImm(std::uint32_t absAddr, std::uint8_t imm) {
        byte(0xC6); byte(0x05); dword(absAddr); byte(imm);
    }

    // CMP byte ptr [absAddr], 0
    void cmpByteAbsZero(std::uint32_t absAddr) {
        byte(0x80); byte(0x3D); dword(absAddr); byte(0x00);
    }

private:
    std::uint8_t* base_;
    std::uint8_t* cur_;
};

// ───────────────────────────── shared state ──────────────────────────────────

#ifdef _WIN32
}  // namespace bf_patch
extern "C" { volatile std::uint8_t bf_spec_allow_bots = 0; }   // read by the asm stubs
namespace bf_patch {
inline volatile std::uint8_t &g_allowBots = bf_spec_allow_bots;
#else
inline volatile std::uint8_t g_allowBots = 0;
#endif

// ───────────────────────────── debug logging ─────────────────────────────────
// Set to 0 to silence all logging once things work.
constexpr int kLogEnabled = 1;

inline void plog(const char* fmt, ...) {
    if (!::g_log_enabled.load(std::memory_order_relaxed)) return;
    std::va_list ap;
    va_start(ap, fmt);
    std::fprintf(stderr, "[bf_patch] ");
    std::vfprintf(stderr, fmt, ap);
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
    va_end(ap);
}

inline double nowSeconds() {
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

inline bool globalFreeCamEnabled() {
    return *reinterpret_cast<volatile std::uint8_t*>(bfaddr::spectator::freeCamFlag) != 0;
}

// Read an input axis the way the engine does: input[0x37] is a bitmask of which
// axes are valid this frame; input[idx] is only meaningful if bit `idx` is set,
// otherwise it holds stale garbage. Returns 0 when the axis isn't pressed/valid.
inline float axisVal(const float* input, int idx) {
#ifdef _WIN32
    // Windows: a 64-bit mask at +0xe0 (PlayerInput::isKeyPressed 0x404ca0)
    std::uint64_t mask = *reinterpret_cast<const std::uint64_t*>(reinterpret_cast<const char*>(input) + 0xe0);
    if (((mask >> idx) & 1u) == 0u) return 0.0f;
#else
    std::uint32_t mask = *reinterpret_cast<const std::uint32_t*>(input + 0x37);
    if (((mask >> idx) & 1u) == 0u) return 0.0f;
#endif
    return input[idx];
}

using FollowFn = void(BF_THISCALL *)(void* thiz, char dir);
inline FollowFn followNextPlayer = reinterpret_cast<FollowFn>(bfaddr::spectator::followNextPlayer);

inline void followWithBots(void* thiz, char dir, bool allowBots) {
    g_allowBots = allowBots ? 1 : 0;
    followNextPlayer(thiz, dir);
    g_allowBots = 0;
    int followIdx = *reinterpret_cast<int*>(reinterpret_cast<char*>(thiz) + addr::kThisPlusFollowIdx);
    if (followIdx != -1) {
        // reset spectate timer (engine value: 10.0f) so the view doesn't time out immediately
        *reinterpret_cast<std::uint32_t*>(reinterpret_cast<char*>(thiz) + addr::kThisPlusTimer) = 0x41200000u;
    }
}

// ───────────────────────────── persistent settings (keyhash DB) ─────────────
// Saved durably per CD-key hash. Dead-simple design: load player.txt once at
// startup into a fixed in-memory array, and rewrite the whole file synchronously
// whenever a setting changes. NO background thread, NO unordered_map, NO
// std::string — nothing on the heap. (Heap use from inside engine hook contexts
// has repeatedly corrupted this engine's allocator, so the store avoids it
// entirely: every record and the path live in fixed buffers.)

inline constexpr const char* kSettingsFile = "player.txt";

struct Prefs {
    bool follow      = false;  // start mode: false = free-fly, true = follow a player
    bool includeBots = true;   // include bots as valid spectate targets
    // Captured for the external ping-injection script (set via !addping). name is
    // sanitised to a single whitespace-free token; ip is "a.b.c.d:port". These sit
    // alongside the spectator settings and are preserved across spectator changes.
    char name[36]   = {0};     // last known display name (whitespace -> '_')
    char ip[24]     = {0};     // last known "ip:port"
    int  addping_ms = 0;       // extra ping to inject, milliseconds (0..400)
    char plus[24]   = {0};     // BF42 Plus version "maj.min.patch.build.proto" or "vanilla"
    // Per-player compensation latency added ON TOP of ping (seconds). This is
    // the rewind amount used by the ping-comp math (see latency::get_latency_position).
    // Default 0.1 (100ms), player max 0.2 (200ms). Set via !latency.
    float latency_s = 0.100f;  // added latency, seconds (0.0..0.2); default 100ms
    // Higher update rate in listed vehicles (netfix_vehicle_hz). 1 = on (default), 0 = off. Set via !hz.
    int  vehicle_hz = 1;
    // To add a setting later: add a field+default here, plus one parse line in
    // load() and one field in the fprintf in writeFile(). Old files still load
    // (missing keys keep their defaults).
};

class PrefsStore {
public:
    static constexpr int kMaxRecords = 1024;   // distinct players remembered

    void load(const char* path) {
        // Resolve to an absolute path now (before the server may chdir), into a
        // fixed buffer so it can't go stale across a later fork/exec.
        if (path[0] == '/') {
            std::strncpy(path_, path, sizeof path_ - 1);
            path_[sizeof path_ - 1] = '\0';
        } else {
            char cwd[4096];
#ifdef _WIN32
            if (GetCurrentDirectoryA(sizeof cwd, cwd))
#else
            if (getcwd(cwd, sizeof cwd))
#endif
                std::snprintf(path_, sizeof path_, "%s/%s", cwd, path);
            else {
                std::strncpy(path_, path, sizeof path_ - 1);
                path_[sizeof path_ - 1] = '\0';
            }
        }
        count_ = 0;
        if (FILE* f = std::fopen(path_, "rb")) {
            char line[512];
            while (std::fgets(line, sizeof line, f) && count_ < kMaxRecords) {
                if (line[0] == '#' || line[0] == '\n' || line[0] == '\r' || line[0] == '\0') continue;
                char* tok = std::strtok(line, " \t\r\n");
                if (!tok) continue;
                Record& r = recs_[count_];
                std::strncpy(r.keyhash, tok, sizeof r.keyhash - 1);
                r.keyhash[sizeof r.keyhash - 1] = '\0';
                r.prefs = Prefs{};
                while ((tok = std::strtok(nullptr, " \t\r\n"))) {
                    if      (std::strncmp(tok, "startmode=", 10) == 0) r.prefs.follow      = (std::strcmp(tok + 10, "follow") == 0);
                    else if (std::strncmp(tok, "bots=",       5) == 0) r.prefs.includeBots = (tok[5] != '0');
                    else if (std::strncmp(tok, "name=",       5) == 0) { std::strncpy(r.prefs.name, tok + 5, sizeof r.prefs.name - 1); r.prefs.name[sizeof r.prefs.name - 1] = '\0'; }
                    else if (std::strncmp(tok, "ip=",         3) == 0) { std::strncpy(r.prefs.ip,   tok + 3, sizeof r.prefs.ip   - 1); r.prefs.ip[sizeof r.prefs.ip     - 1] = '\0'; }
                    else if (std::strncmp(tok, "addping=",    8) == 0) { int v = std::atoi(tok + 8); r.prefs.addping_ms = v < 0 ? 0 : (v > 400 ? 400 : v); }
                    else if (std::strncmp(tok, "plus=",       5) == 0) { std::strncpy(r.prefs.plus, tok + 5, sizeof r.prefs.plus - 1); r.prefs.plus[sizeof r.prefs.plus - 1] = '\0'; }
                    else if (std::strncmp(tok, "vehhz=",      6) == 0) r.prefs.vehicle_hz = (tok[6] != '0');
                    else if (std::strncmp(tok, "latency=",    8) == 0) { float v = (float)std::atof(tok + 8); r.prefs.latency_s = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
                    // unknown keys ignored -> forward compatible
                }
                ++count_;
            }
            std::fclose(f);
        }
        // Touch the file now so the path is visible and we learn immediately
        // whether the directory is writable.
        if (writeFile())
            plog("settings: %d record(s); file ready at %s", count_, path_);
        else
            plog("settings: WARNING cannot write %s — settings will NOT persist", path_);
    }

    Prefs get(const char* keyhash) {
        int i = find(keyhash);
        return i >= 0 ? recs_[i].prefs : Prefs{};
    }

    // True if a record exists for this key hash.
    bool has(const char* keyhash) {
        return find(keyhash) >= 0;
    }

    // Synchronous: update the in-memory record and rewrite the file. Only called
    // when a player CHANGES a setting (rare, human-paced), so the small write is
    // cheap and — unlike a background thread — survives the server forking.
    void set(const char* keyhash, const Prefs& p) {
        int i = find(keyhash);
        if (i < 0) {
            if (count_ >= kMaxRecords) {
                plog("settings: WARNING record table full (%d), not storing new key %s",
                     kMaxRecords, keyhash);
                return;
            }
            i = count_++;
            std::strncpy(recs_[i].keyhash, keyhash, sizeof recs_[i].keyhash - 1);
            recs_[i].keyhash[sizeof recs_[i].keyhash - 1] = '\0';
        }
        recs_[i].prefs = p;
        writeFile();
    }

private:
    struct Record {
        char  keyhash[40] = {0};
        Prefs prefs;
    };

    int find(const char* keyhash) const {
        for (int i = 0; i < count_; ++i)
            if (std::strcmp(recs_[i].keyhash, keyhash) == 0) return i;
        return -1;
    }

    bool writeFile() {
        char tmp[8300];
        std::snprintf(tmp, sizeof tmp, "%s.tmp", path_);
        FILE* f = std::fopen(tmp, "wb");
        if (!f) {
            plog("settings: WARNING open '%s' failed (errno=%d %s)",
                 tmp, errno, std::strerror(errno));
            return false;
        }
        std::fprintf(f, "# bf42 player settings v1\n");
        for (int i = 0; i < count_; ++i)
            std::fprintf(f, "%s startmode=%s bots=%d name=%s ip=%s addping=%d plus=%s latency=%.3f vehhz=%d\n",
                         recs_[i].keyhash,
                         recs_[i].prefs.follow ? "follow" : "freefly",
                         recs_[i].prefs.includeBots ? 1 : 0,
                         recs_[i].prefs.name,
                         recs_[i].prefs.ip,
                         recs_[i].prefs.addping_ms,
                         recs_[i].prefs.plus,
                         recs_[i].prefs.latency_s,
                         recs_[i].prefs.vehicle_hz);
        std::fflush(f);
        std::fclose(f);
#ifdef _WIN32
        if (!MoveFileExA(tmp, path_, MOVEFILE_REPLACE_EXISTING)) {   // rename() does not replace on Windows
            errno = EACCES;
#else
        if (std::rename(tmp, path_) != 0) {   // atomic replace
#endif
            plog("settings: WARNING rename '%s' -> '%s' failed (errno=%d %s)",
                 tmp, path_, errno, std::strerror(errno));
            return false;
        }
        return true;
    }

    char   path_[8192] = {0};
    Record recs_[kMaxRecords];
    int    count_ = 0;
};

inline PrefsStore g_prefs;

// Resolve a player's durable CD-key hash into `out` (owner IPlayer* at +0x120 ->
// getId() vtable[0x48] -> gcd_getkeyhash). Returns false when there is no hash
// (bot, local/listen player, or CD-key auth off) -> runtime-only, not persisted.
inline bool resolveKeyHash(void* freeCam, char* out, std::size_t outsz) {
    std::uint32_t owner = *reinterpret_cast<std::uint32_t*>(
                              reinterpret_cast<char*>(freeCam) + addr::kThisPlusOwner);
    if (!owner) return false;
    void** vtbl = *reinterpret_cast<void***>(owner);
    void* idFn  = *reinterpret_cast<void**>(reinterpret_cast<char*>(vtbl) + addr::kVtblGetId);
    using GetIdFn = int(BF_THISCALL *)(void*);
    int id = reinterpret_cast<GetIdFn>(idFn)(reinterpret_cast<void*>(owner));
#ifdef _WIN32
    char name[36], ip[24];
    if (!::playerinfo::lookup(id, name, sizeof name, ip, sizeof ip, out, outsz) || !out[0]) return false;
    return true;
#else
    using GcdFn = const char*(*)(int, int);
    const char* h = reinterpret_cast<GcdFn>(bfaddr::spectator::gcdGetKeyHash)(addr::kGcdProduct, id);
    if (!h || reinterpret_cast<std::uint32_t>(h) == bfaddr::spectator::keyHashDefault || h[0] == '\0')
        return false;
    std::strncpy(out, h, outsz - 1);
    out[outsz - 1] = '\0';
    return true;
#endif
}

// ───────────────────────────── per-player runtime state ─────────────────────
// Keyed by the owning IPlayer* (FreeCamera+0x120), which survives respawns.
// IMPORTANT: this is a FIXED array with a fixed-size keyhash buffer and does NOT
// allocate or free heap memory. Freeing heap nodes from inside engine hook
// contexts (e.g. a removePlayer entry hook) corrupted the engine's allocator and
// crashed it, so we deliberately avoid the heap here. When full, the
// least-recently-used slot is reused (LRU), which bounds memory AND reclaims
// disconnected players without needing a disconnect hook.
class CameraStateTable {
public:
    struct Slot {
        std::uint32_t key   = 0;
        void*  cameraPtr    = nullptr;  // current FreeCamera object (camera-entry detection)
        bool   following    = false;    // live: spectating vs free-fly
        bool   cDownMode    = false;    // C edge (mode gate)
        bool   wDownMode    = false;    // W edge (mode gate)
        bool   cDownNav     = false;    // C edge (navigator)
        bool   sDownNav     = false;    // S edge (bot toggle)
        bool   adHeld       = false;
        double nextScrollOk = 0.0;
        // cached preferences, resolved once the keyhash is known
        char   keyhash[40]  = {0};      // CD-key hash (<=32 hex chars) — fixed, no heap
        bool   keyResolved  = false;    // identity settled (resolved or gave up) this session
        bool   persistable  = false;    // has a real keyhash (write to disk)
        bool   includeBots  = true;
        bool   startFollow  = false;
        bool   startApplied = false;    // start mode applied for this camera session
        bool   joinSession  = true;     // this camera session is the player's first
                                        // after joining -> keep the map's default
                                        // camera, don't auto-follow
        char   prevHash[40] = {0};      // identity of the previous camera session
        bool   localChanged = false;    // player changed a setting before identity resolved
        double nextHashTry  = 0.0;      // throttle keyhash resolution attempts
        double sessionStart = 0.0;      // when this camera session began (for resolve timeout)
        std::uint64_t tick  = 0;        // last-access tick, for LRU reuse
    };

    // Owner IPlayer* (0 = camera not yet bound to a player).
    static std::uint32_t keyOf(void* thiz) {
        return *reinterpret_cast<std::uint32_t*>(
                   reinterpret_cast<char*>(thiz) + addr::kThisPlusOwner);
    }

    Slot& get(void* ptr) {
        std::uint32_t key = keyOf(ptr);
        if (key == 0) { scratch_ = Slot{}; return scratch_; }  // transient unbound camera

        Slot* freeSlot = nullptr;
        Slot* lru      = &slots_[0];
        for (auto& s : slots_) {
            if (s.key == key) { s.tick = ++tick_; return s; }       // existing player
            if (s.key == 0 && !freeSlot) freeSlot = &s;             // first empty
            if (s.tick < lru->tick) lru = &s;                        // track LRU
        }
        Slot* dst = freeSlot ? freeSlot : lru;   // reuse empty, else evict LRU
        *dst = Slot{};
        dst->key  = key;
        dst->tick = ++tick_;
        return *dst;
    }

private:
    std::array<Slot, 256> slots_{};
    Slot scratch_;
    std::uint64_t tick_ = 0;
};

inline CameraStateTable g_cameraStates;

// g_cameraStates is touched from TWO threads — the main thread (input hooks) and
// the network thread (updateStateMask serializer -> effectiveFlagForCamera). The
// array never allocates, so a race can't corrupt the heap, but this mutex still
// keeps slot selection / LRU updates consistent. Critical sections are short.
inline std::mutex g_camMtx;

// Bind the runtime slot to the current camera session and resolve the player's
// durable identity. Re-resolves whenever a NEW FreeCamera object appears (a new
// connection or a respawn), so settings reload correctly on reconnect and never
// bleed between players that reuse a freed IPlayer address. If the CD-key hash
// isn't ready yet (auth still completing) it retries briefly, then settles as
// runtime-only (bot / local / no-cd-key).
inline void bindPlayerSession(CameraStateTable::Slot& slot, void* thiz) {
    if (slot.cameraPtr != thiz) {              // new camera object => new session
        // A session is the JOIN session when this slot never had a camera
        // before (new player), or when the identity turns out to differ from
        // the previous session's (a new player reusing a freed IPlayer address
        // — checked again below once the hash resolves). Respawns of the same
        // player keep the previous hash and are not join sessions.
        std::memcpy(slot.prevHash, slot.keyhash, sizeof slot.prevHash);
        slot.prevHash[sizeof slot.prevHash - 1] = '\0';
        slot.joinSession  = (slot.cameraPtr == nullptr);
        slot.cameraPtr    = thiz;
        slot.keyResolved  = false;
        slot.persistable  = false;
        slot.startApplied = false;
        slot.keyhash[0]   = '\0';
        slot.localChanged = false;
        slot.nextHashTry  = 0.0;
        slot.sessionStart = nowSeconds();
    }
    if (slot.keyResolved) return;
    std::uint32_t owner = *reinterpret_cast<std::uint32_t*>(
                              reinterpret_cast<char*>(thiz) + addr::kThisPlusOwner);
    if (!owner) return;                        // camera not bound to a player yet
    double t = nowSeconds();
    if (t < slot.nextHashTry) return;          // throttle resolution attempts
    slot.nextHashTry = t + 0.5;

    if (resolveKeyHash(thiz, slot.keyhash, sizeof slot.keyhash)) {
        slot.keyResolved = true;
        slot.persistable = true;
        if (slot.prevHash[0] == '\0' || std::strcmp(slot.prevHash, slot.keyhash) != 0)
            slot.joinSession = true;           // different (or first) player on this slot
        if (slot.localChanged) {
            // Player already changed a setting THIS session before we knew who
            // they were. Keep their change (don't clobber it with the stored/
            // default value) and persist it now that we finally can.
            plog("settings: resolved hash=%s AFTER a local change -> saving current state key=0x%08x",
                 slot.keyhash, slot.key);
            Prefs p; p.follow = slot.startFollow; p.includeBots = slot.includeBots;
            g_prefs.set(slot.keyhash, p);
        } else {
            Prefs p = g_prefs.get(slot.keyhash);
            slot.includeBots = p.includeBots;
            slot.startFollow = p.follow;
        }
        plog("settings: loaded hash=%s startmode=%s bots=%d key=0x%08x",
             slot.keyhash, slot.startFollow ? "follow" : "freefly", slot.includeBots, slot.key);
    } else if (t - slot.sessionStart > 20.0) {
        slot.keyResolved = true;               // give up: bot / local / no cd-key
        slot.persistable = false;
        plog("settings: no keyhash for key=0x%08x (runtime-only)", slot.key);
    }
}

// Persist this player's current prefs (no-op for non-persistable players).
inline void savePrefs(const CameraStateTable::Slot& slot) {
    if (!slot.persistable) return;
    Prefs p = g_prefs.get(slot.keyhash);   // keep name/ip/addping already on file
    p.follow      = slot.startFollow;
    p.includeBots = slot.includeBots;
    g_prefs.set(slot.keyhash, p);
}

// Set/update a player's addping (and refresh name/ip) without disturbing their
// spectator settings. Called from the chat handler's !addping command. Keyed by
// the durable CD-key hash, same as the spectator settings. Single-threaded with
// the input hooks (both run on the server main thread), matching savePrefs.
void setAddPing(const char* keyhash, const char* name,
                const char* ip, int addping_ms) {
    if (!keyhash || keyhash[0] == '\0') return;
    if (addping_ms < 0)   addping_ms = 0;
    if (addping_ms > 400) addping_ms = 400;
    Prefs p = g_prefs.get(keyhash);        // keep startmode/bots already on file
    if (name && name[0]) { std::strncpy(p.name, name, sizeof p.name - 1); p.name[sizeof p.name - 1] = '\0'; }
    if (ip   && ip[0])   { std::strncpy(p.ip,   ip,   sizeof p.ip   - 1); p.ip[sizeof p.ip     - 1] = '\0'; }
    p.addping_ms = addping_ms;
    g_prefs.set(keyhash, p);
}

// Set/update a player's per-player compensation latency (added on top of ping),
// keyed by durable CD-key hash. Value in seconds, clamped to [0, 1]. Called from
// the chat handler's !latency command. Same threading contract as setAddPing.
void setLatency(const char* keyhash, const char* name,
                const char* ip, float latency_s) {
    if (!keyhash || keyhash[0] == '\0') return;
    if (latency_s < 0.0f) latency_s = 0.0f;
    if (latency_s > 0.2f) latency_s = 0.2f;   // player max 200ms
    Prefs p = g_prefs.get(keyhash);        // keep other settings on file
    if (name && name[0]) { std::strncpy(p.name, name, sizeof p.name - 1); p.name[sizeof p.name - 1] = '\0'; }
    if (ip   && ip[0])   { std::strncpy(p.ip,   ip,   sizeof p.ip   - 1); p.ip[sizeof p.ip     - 1] = '\0'; }
    p.latency_s = latency_s;
    g_prefs.set(keyhash, p);
}

// Look up a player's stored compensation latency by CD-key hash (seconds).
// Returns the stored value (capped at the 200ms player max), or the supplied
// fallback if the player is unknown.
float getLatency(const char* keyhash, float fallback) {
    if (!keyhash || keyhash[0] == '\0') return fallback;
    if (!g_prefs.has(keyhash)) return fallback;
    float v = g_prefs.get(keyhash).latency_s;
    if (v < 0.0f) v = 0.0f;
    if (v > 0.2f) v = 0.2f;                    // enforce cap on hand-edited files
    return v;
}

// Set/get a player's vehicle update-rate choice (!hz), keyed by CD-key hash. Same threading contract as
// setAddPing. getVehicleHz returns `fallback` for unknown players.
void setVehicleHz(const char* keyhash, const char* name, const char* ip, bool on) {
    if (!keyhash || keyhash[0] == '\0') return;
    Prefs p = g_prefs.get(keyhash);
    if (name && name[0]) { std::strncpy(p.name, name, sizeof p.name - 1); p.name[sizeof p.name - 1] = '\0'; }
    if (ip   && ip[0])   { std::strncpy(p.ip,   ip,   sizeof p.ip   - 1); p.ip[sizeof p.ip     - 1] = '\0'; }
    p.vehicle_hz = on ? 1 : 0;
    g_prefs.set(keyhash, p);
}

bool getVehicleHz(const char* keyhash, bool fallback) {
    if (!keyhash || keyhash[0] == '\0' || !g_prefs.has(keyhash)) return fallback;
    return g_prefs.get(keyhash).vehicle_hz != 0;
}

// Persist a player's BF42 Plus version (and refresh name/ip) without disturbing
// their spectator/addping settings. Called from plusver::tick() on the main
// thread (same threading contract as setAddPing/savePrefs).
void setPlusVersion(const char* keyhash, const char* name,
                    const char* ip, const char* plus) {
    if (!keyhash || keyhash[0] == '\0') return;
    Prefs p = g_prefs.get(keyhash);
    if (name && name[0]) { std::strncpy(p.name, name, sizeof p.name - 1); p.name[sizeof p.name - 1] = '\0'; }
    if (ip   && ip[0])   { std::strncpy(p.ip,   ip,   sizeof p.ip   - 1); p.ip[sizeof p.ip     - 1] = '\0'; }
    if (plus && plus[0]) { std::strncpy(p.plus, plus, sizeof p.plus - 1); p.plus[sizeof p.plus - 1] = '\0'; }
    g_prefs.set(keyhash, p);
}

// ───────────────────────────── C-callable hook bodies ────────────────────────
// These run as normal C++ functions, called from small asm trampolines.

extern "C" {

// Player navigator: C = next (single step), hold A = previous, hold D = next.
// Runs whenever the engine is on the follow path (free-cam OFF, or free-cam ON
// once the player has entered spectate mode). Per-player edge/scroll state lives
// in the slot, so simultaneous spectators no longer interfere.
// Returns 1 if handled (caller should return), 0 to fall through to engine code.
int spectatorTick(float* input, void* thiz) {
    std::lock_guard<std::mutex> camlk(g_camMtx);
    float threshold = *reinterpret_cast<float*>(bfaddr::spectator::inputThreshold);
    auto& slot = g_cameraStates.get(thiz);
    bindPlayerSession(slot, thiz);

    float cVal   = axisVal(input, 0x1a);   // C
    float strafe = axisVal(input, 0);      // A/D strafe axis
    float wsVal  = axisVal(input, 3);      // W/S axis (S = negative)

    bool cDown = cVal   >  threshold;
    bool aDown = strafe < -threshold;
    bool dDown = strafe >  threshold;
    bool sDown = wsVal  < -threshold;

    // S: toggle include-bots while spectating (persists). Single source of truth
    // for the bot toggle, so it works in both global free-cam modes.
    if (sDown) {
        if (!slot.sDownNav) {
            slot.sDownNav = true;
            slot.includeBots = !slot.includeBots;
            slot.localChanged = true;
            savePrefs(slot);
            plog("toggle bots -> %d key=0x%08x", slot.includeBots, slot.key);
            // Send the toggle state privately to the player who pressed S.
            {
                std::uint32_t owner = *reinterpret_cast<std::uint32_t *>(
                    reinterpret_cast<char *>(thiz) + addr::kThisPlusOwner);
                if (owner) {
                    void **vtbl = *reinterpret_cast<void ***>(owner);
                    auto idFn = reinterpret_cast<int(BF_THISCALL *)(void *)>(
                        *reinterpret_cast<void **>(
                            reinterpret_cast<char *>(vtbl) + addr::kVtblGetId));
                    int pid = idFn(reinterpret_cast<void *>(owner));
                    ::chat::send_to_player(pid,
                        slot.includeBots ? "follow-bots spectate: ON"
                                         : "follow-bots spectate: OFF");
                }
            }
        }
    } else {
        slot.sDownNav = false;
    }

    if (cDown) {
        if (!slot.cDownNav) { slot.cDownNav = true; followWithBots(thiz, 0, slot.includeBots); }
        return 1;
    }
    slot.cDownNav = false;

    if (aDown || dDown) {
        double t = nowSeconds();
        if (!slot.adHeld || t >= slot.nextScrollOk) {
            followWithBots(thiz, aDown ? 1 : 0, slot.includeBots);  // A = previous, D = next
            slot.adHeld = true;
            slot.nextScrollOk = t + kScrollRepeatInterval;
        }
        return 1;
    }
    slot.adHeld = false;
    return 0;
}

// Mode gate, used at the primary handlePlayerInput free-cam read.
// Free-cam ON:  tap C enters spectate mode (and selects a first target),
//               tap W returns to free-fly. Navigation itself is left to
//               spectatorTick so there is a single source of truth.
// Free-cam OFF: this does nothing; the effective flag is always 0 (follow),
//               so players can only spectate — exactly the original behaviour.
// Returns the effective free-cam flag (0 => engine runs follow/death-cam code).
int modeSelectWithToggle(float* input, void* thiz) {
    std::lock_guard<std::mutex> camlk(g_camMtx);
    auto& slot = g_cameraStates.get(thiz);
    bool gfc = globalFreeCamEnabled();

    if (gfc) {
        float threshold = *reinterpret_cast<float*>(bfaddr::spectator::inputThreshold);
        bindPlayerSession(slot, thiz);

        // Apply the saved start mode once, as soon as identity has settled
        // (resolves same-frame in the common case where the hash is ready).
        // A player who has just JOINED always starts at the map's default
        // camera position, like the unpatched server — the saved start mode is
        // only used from his next camera session (after he has died) onwards.
        if (slot.keyResolved && !slot.startApplied) {
            slot.startApplied = true;
            if (slot.joinSession) {
                slot.following = false;
                plog("start mode -> default camera (just joined, saved=%s) key=0x%08x",
                     slot.startFollow ? "follow" : "free-fly", slot.key);
            } else {
                slot.following = slot.startFollow;
                if (slot.following) {
                    followWithBots(thiz, 0, slot.includeBots);
                    slot.cDownNav = true;   // don't double-step in spectatorTick this frame
                }
                plog("start mode -> %s key=0x%08x", slot.following ? "follow" : "free-fly", slot.key);
            }
        }

        float cVal  = axisVal(input, 0x1a);   // C
        float wsVal = axisVal(input, 3);       // W/S axis: W = +, S = - (S handled in spectatorTick)
        bool cDown = cVal  >  threshold;
        bool wDown = wsVal >  threshold;

        bool changed = false;
        // C: enter spectate from free-fly
        if (cDown && !slot.cDownMode && !slot.following) {
            slot.following = true;
            slot.startFollow = true;          // auto-learn: remember preferred start mode
            followWithBots(thiz, 0, slot.includeBots);
            slot.cDownNav = true;
            changed = true;
            plog("ENTER spectate -> following=1 key=0x%08x", slot.key);
        }
        // W: back to free-fly (only while spectating)
        if (wDown && !slot.wDownMode && slot.following) {
            slot.following = false;
            slot.startFollow = false;         // auto-learn
            changed = true;
            plog("LEAVE spectate -> following=0 key=0x%08x", slot.key);
        }
        if (changed) { slot.localChanged = true; savePrefs(slot); }

        slot.cDownMode = cDown;
        slot.wDownMode = wDown;
    }

    return gfc && !slot.following;
}

// Per-player effective free-camera flag, read-only (no input handling).
// Used at the secondary handlePlayerInput read and at updateDeathCamera's
// early-return check.
int modeSelectEffective(void* thiz) {
    std::lock_guard<std::mutex> camlk(g_camMtx);
    auto& slot = g_cameraStates.get(thiz);
    return globalFreeCamEnabled() && !slot.following;
}

// Per-player free-cam value to REPLICATE to the client, computed from a given
// FreeCamera object. Returns 0 when that player is following someone (so their
// client leaves free-cam and runs smooth spectator interpolation), else mirrors
// the global flag. Called from the network serializer (updateStateMask) hook.
unsigned char effectiveFlagForCamera(void* freeCam) {
    bool gfc = globalFreeCamEnabled();
    if (!freeCam) return gfc ? 1 : 0;
    std::lock_guard<std::mutex> camlk(g_camMtx);
    bool following = g_cameraStates.get(freeCam).following;
    return (gfc && !following) ? 1 : 0;
}

} // extern "C"

// ───────────────────────────── trampoline construction ──────────────────────

#ifdef _WIN32
// ───────────────────────────── Windows: asm stubs + installation ────────────
// Each stub is jumped to (or called) from a patched site in the exe; see windows/addresses.h,
// spectator. FreeCamera::handlePlayerInput (0x4cf210): `this` in esi, the PlayerInput& at
// [esp+0x40] at the patched sites (after its sub esp,0x34 / push esi).
}  // namespace bf_patch
extern "C" void spec_isai_esi();
extern "C" void spec_mode_a();
extern "C" void spec_mode_b();
extern "C" void spec_input();
extern "C" void spec_cbutton();
extern "C" void spec_deathcam();
extern "C" void spec_statemask();
asm(".text\n"
    // followNextPlayer bot checks (0x4ce3e5 / 0x4ce4a4: mov r,[esi]; mov ecx,esi; call [r+0x58] isAI):
    // al = isAI(esi) && !bf_spec_allow_bots
    ".globl _spec_isai_esi\n_spec_isai_esi:\n"
    "    movl %esi, %ecx\n"
    "    movl (%esi), %edx\n"
    "    call *0x58(%edx)\n"
    "    testb %al, %al\n"
    "    jz 1f\n"
    "    cmpb $0, _bf_spec_allow_bots\n"
    "    je 1f\n"
    "    xorl %eax, %eax\n"
    "1:  ret\n"
    // handlePlayerInput 0x4cf221: mov al,[m_enableFreeCamera] -> modeSelectWithToggle(input, this)
    ".globl _spec_mode_a\n_spec_mode_a:\n"
    "    pushl %esi\n"
    "    pushl 0x44(%esp)\n"
    "    call _modeSelectWithToggle\n"
    "    addl $8, %esp\n"
    "    pushl $0x4cf226\n"
    "    ret\n"
    // handlePlayerInput 0x4cf2ba: the second read -> modeSelectEffective(this)
    ".globl _spec_mode_b\n_spec_mode_b:\n"
    "    pushl %esi\n"
    "    call _modeSelectEffective\n"
    "    addl $4, %esp\n"
    "    pushl $0x4cf2bf\n"
    "    ret\n"
    // handlePlayerInput 0x4cf25f: je return (no game server) -> spectatorTick(input, this) first
    ".globl _spec_input\n_spec_input:\n"
    "    testl %eax, %eax\n"
    "    jz 2f\n"
    "    pushl %esi\n"
    "    pushl 0x44(%esp)\n"
    "    call _spectatorTick\n"
    "    addl $8, %esp\n"
    "    testl %eax, %eax\n"
    "    jnz 2f\n"
    "    pushl $0x4cf265\n"              // the engine's own C-button code
    "    ret\n"
    "2:  pushl $0x4cf6cc\n"              // pop esi; add esp,0x34; ret 0xc
    "    ret\n"
    // handlePlayerInput 0x4cf282: the engine's followNextPlayer(0) call, with bots allowed
    ".globl _spec_cbutton\n_spec_cbutton:\n"
    "    movb $1, _bf_spec_allow_bots\n"
    "    pushl $0\n"
    "    movl %esi, %ecx\n"
    "    movl $0x4ce370, %eax\n"
    "    call *%eax\n"
    "    movb $0, _bf_spec_allow_bots\n"
    "    pushl $0x4cf28b\n"
    "    ret\n"
    // updateDeathCamera 0x4ce890: mov al,[m_enableFreeCamera] -> modeSelectEffective(this = ecx)
    ".globl _spec_deathcam\n_spec_deathcam:\n"
    "    pushl %ecx\n"
    "    pushl %ecx\n"
    "    call _modeSelectEffective\n"
    "    addl $4, %esp\n"
    "    popl %ecx\n"
    "    pushl $0x4ce895\n"
    "    ret\n"
    // FreeCameraNetworkable::updateStateMask 0x513a3b: mov cl,[m_enableFreeCamera]
    //   -> cl = effectiveFlagForCamera([ebp+0x3c]); eax/edx are live
    ".globl _spec_statemask\n_spec_statemask:\n"
    "    pushl %eax\n"
    "    pushl %edx\n"
    "    pushl 0x3c(%ebp)\n"
    "    call _effectiveFlagForCamera\n"
    "    addl $4, %esp\n"
    "    movb %al, %cl\n"
    "    popl %edx\n"
    "    popl %eax\n"
    "    pushl $0x513a41\n"
    "    ret\n");
namespace bf_patch {

// Replace `n` checked bytes at `at` with a jmp (or call) to `to`, nops after it.
inline bool patchSite(std::uint32_t at, const std::uint8_t* expect, std::size_t n, void (*to)(), bool call) {
    if (std::memcmp(reinterpret_cast<void*>(at), expect, n) != 0) {
        ::gfprintf(stderr, "[bf_patch] hook skipped: byte mismatch at 0x%08x\n", at);
        return false;
    }
    std::uint8_t pb[16];
    pb[0] = call ? 0xE8 : 0xE9;
    std::uint32_t rel = reinterpret_cast<std::uint32_t>(to) - (at + 5);
    std::memcpy(&pb[1], &rel, 4);
    std::memset(pb + 5, 0x90, n - 5);
    CodePatcher::write(at, pb, n);
    return true;
}

inline void installAllHooks() {
    namespace S = bfaddr::spectator;
    int ok = 0;
    ok += patchSite(S::botCheck1, S::kBotCheck1Code, sizeof S::kBotCheck1Code, spec_isai_esi, true);
    ok += patchSite(S::botCheck2, S::kBotCheck2Code, sizeof S::kBotCheck2Code, spec_isai_esi, true);
    ok += patchSite(S::modeSelectA, S::kFlagReadCode, sizeof S::kFlagReadCode, spec_mode_a, false);
    ok += patchSite(S::modeSelectB, S::kFlagReadCode, sizeof S::kFlagReadCode, spec_mode_b, false);
    ok += patchSite(S::spectateInputHook, S::kInputCode, sizeof S::kInputCode, spec_input, false);
    ok += patchSite(S::cButtonCallSite, S::kCButtonCode, sizeof S::kCButtonCode, spec_cbutton, false);
    ok += patchSite(S::deathCamCheck, S::kFlagReadCode, sizeof S::kFlagReadCode, spec_deathcam, false);
    ok += patchSite(S::stateMaskHook, S::kStateMaskCode, sizeof S::kStateMaskCode, spec_statemask, false);
    ::gprintf("[spectator] follow-bots spectator camera: %d/8 hooks installed (free camera %s)\n",
              ok, globalFreeCamEnabled() ? "on" : "off");
}
#else
inline std::uint8_t gTrampSpectateInput[96];
inline std::uint8_t gTrampCButtonCall[64];
inline std::uint8_t gTrampBotCheck1[48];
inline std::uint8_t gTrampBotCheck2[48];
inline std::uint8_t gTrampModeSelectA[64];
inline std::uint8_t gTrampModeSelectB[48];
inline std::uint8_t gTrampDeathCam[64];
inline std::uint8_t gTrampStateMask[64];

inline void buildSpectateInputTrampoline() {
    // Hook site (kSpectateInputHook) is a 6-byte near JZ:
    //   0F 84 xx xx xx xx   JZ kSpectateInputRet
    // Entry register state: EAX = result of a preceding null-check (server ptr).
    CodeBuffer cb(gTrampSpectateInput);
    cb.byte(0x85); cb.byte(0xC0);                       // TEST EAX,EAX
    auto okJump = cb.shortJump(0x75);                   // JNZ ok
    cb.byte(0xE9); cb.rel32To(bfaddr::spectator::spectateInputRet);  // JMP return (server null)
    cb.patchShortJump(okJump);

    cb.byte(0xFF); cb.byte(0x75); cb.byte(0x08);         // PUSH [EBP+0x8]   (this)
    cb.byte(0xFF); cb.byte(0x75); cb.byte(0x10);         // PUSH [EBP+0x10]  (input)
    cb.byte(0xE8); cb.rel32To(reinterpret_cast<std::uint32_t>(&spectatorTick));
    cb.byte(0x83); cb.byte(0xC4); cb.byte(0x08);         // ADD ESP,8

    cb.byte(0x85); cb.byte(0xC0);                        // TEST EAX,EAX
    auto fallthroughJump = cb.shortJump(0x74);           // JZ to_normal (not handled)
    cb.byte(0xE9); cb.rel32To(bfaddr::spectator::spectateInputRet);  // JMP return (handled)
    cb.patchShortJump(fallthroughJump);
    cb.byte(0xE9); cb.rel32To(bfaddr::spectator::spectateCFallthru); // JMP engine's own C-button handling
}

inline void buildCButtonCallTrampoline() {
    // Wraps the engine's own followNextPlayer(this, 0) call so bots are allowed
    // for the duration of that single call.
    CodeBuffer cb(gTrampCButtonCall);
    cb.movByteAbsImm(reinterpret_cast<std::uint32_t>(&g_allowBots), 1);
    cb.pushDirCall(0x00, bfaddr::spectator::followNextPlayer);
    cb.movByteAbsImm(reinterpret_cast<std::uint32_t>(&g_allowBots), 0);
    cb.byte(0xE9); cb.rel32To(bfaddr::spectator::cButtonResume);
}

inline void buildBotCheckTrampoline(std::uint8_t* storage, std::uint32_t skipTarget,
                                     std::uint32_t resumeTarget) {
    // Original 5 bytes at the hook site: TEST AL,AL / JNZ skipTarget (clobbered).
    // We re-implement: skip the bot unless g_allowBots is set.
    CodeBuffer cb(storage);
    cb.byte(0x84); cb.byte(0xC0);                        // TEST AL,AL
    auto notBot1 = cb.shortJump(0x74);                   // JZ not_bot (AL==0: not a bot)
    cb.cmpByteAbsZero(reinterpret_cast<std::uint32_t>(&g_allowBots));
    auto notBot2 = cb.shortJump(0x75);                   // JNZ not_bot (bots allowed)
    cb.byte(0xE9); cb.rel32To(skipTarget);                // JMP skip-bot (original behavior)
    cb.patchShortJump(notBot1);
    cb.patchShortJump(notBot2);
    cb.byte(0x83); cb.byte(0xEC); cb.byte(0x0C);          // SUB ESP,0xC (re-run clobbered instr)
    cb.byte(0xE9); cb.rel32To(resumeTarget);
}

inline void buildModeSelectATrampoline() {
    // Hook site: MOV AL,[freecam flag]. Entry: [EBP+0x10]=input, [EBP+0x8]=this.
    // cdecl args are pushed right-to-left, so for modeSelectWithToggle(input, thiz)
    // we push thiz (this) FIRST, then input LAST. (Getting this backwards makes the
    // function read input[] out of the FreeCamera object -> garbage mask.)
    CodeBuffer cb(gTrampModeSelectA);
    cb.byte(0xFF); cb.byte(0x75); cb.byte(0x08);          // PUSH [EBP+0x8]  (this  -> thiz)
    cb.byte(0xFF); cb.byte(0x75); cb.byte(0x10);          // PUSH [EBP+0x10] (input -> input)
    cb.byte(0xE8); cb.rel32To(reinterpret_cast<std::uint32_t>(&modeSelectWithToggle));
    cb.byte(0x83); cb.byte(0xC4); cb.byte(0x08);          // ADD ESP,8  (result in AL)
    cb.byte(0xE9); cb.rel32To(bfaddr::spectator::modeSelectAResume);
}

inline void buildModeSelectBTrampoline() {
    CodeBuffer cb(gTrampModeSelectB);
    cb.byte(0xFF); cb.byte(0x75); cb.byte(0x08);          // PUSH [EBP+0x8] (this)
    cb.byte(0xE8); cb.rel32To(reinterpret_cast<std::uint32_t>(&modeSelectEffective));
    cb.byte(0x83); cb.byte(0xC4); cb.byte(0x04);
    cb.byte(0xE9); cb.rel32To(bfaddr::spectator::modeSelectBResume);
}

inline void buildDeathCamTrampoline() {
    // Original 5 bytes: CMP byte[flag],0 / JNZ kDeathCamReturn (clobbered).
    // effective != 0  -> behave as JNZ taken -> return
    // effective == 0  -> proceed into follow-camera positioning code
    CodeBuffer cb(gTrampDeathCam);
    cb.byte(0xFF); cb.byte(0x75); cb.byte(0x08);          // PUSH [EBP+0x8] (this)
    cb.byte(0xE8); cb.rel32To(reinterpret_cast<std::uint32_t>(&modeSelectEffective));
    cb.byte(0x83); cb.byte(0xC4); cb.byte(0x04);
    cb.byte(0x84); cb.byte(0xC0);                         // TEST AL,AL
    auto toReturn = cb.shortJump(0x75);                   // JNZ to_return
    cb.byte(0xE9); cb.rel32To(bfaddr::spectator::deathCamProceed);
    cb.patchShortJump(toReturn);
    cb.byte(0xE9); cb.rel32To(bfaddr::spectator::deathCamReturn);
}

inline void buildStateMaskTrampoline() {
    // Hook site (kStateMaskHook): MOV AL,[m_enableFreeCamera] (5 bytes).
    // Live at entry: ECX = this (FreeCameraNetworkable), EDX = snapshot base,
    // EDI/EBX = snapshot offsets — all used right after, so preserve ECX/EDX
    // (EDI/EBX/ESI are callee-saved by the C call). We compute AL = per-player
    // effective free-cam flag from this entity's FreeCamera = [ECX+0x3c].
    CodeBuffer cb(gTrampStateMask);
    cb.byte(0x51);                                  // PUSH ECX  (save this)
    cb.byte(0x52);                                  // PUSH EDX  (save snapshot base)
    cb.byte(0x8B); cb.byte(0x41); cb.byte(addr::kNetableCamOffset); // MOV EAX,[ECX+0x3c] (FreeCamera)
    cb.byte(0x50);                                  // PUSH EAX  (arg: freeCam)
    cb.byte(0xE8); cb.rel32To(reinterpret_cast<std::uint32_t>(&effectiveFlagForCamera));
    cb.byte(0x83); cb.byte(0xC4); cb.byte(0x04);    // ADD ESP,4
    cb.byte(0x5A);                                  // POP EDX   (restore snapshot base)
    cb.byte(0x59);                                  // POP ECX   (restore this)
    cb.byte(0xE9); cb.rel32To(bfaddr::spectator::stateMaskResume); // AL holds result; resume at the store
}

// ───────────────────────────── installation ──────────────────────────────────

inline void installAllHooks() {
    buildSpectateInputTrampoline();
    buildCButtonCallTrampoline();
    buildBotCheckTrampoline(gTrampBotCheck1, bfaddr::spectator::botCheck1Skip, bfaddr::spectator::botCheck1Resume);
    buildBotCheckTrampoline(gTrampBotCheck2, bfaddr::spectator::botCheck2Skip, bfaddr::spectator::botCheck2Resume);
    buildModeSelectATrampoline();
    buildModeSelectBTrampoline();
    buildDeathCamTrampoline();
    buildStateMaskTrampoline();

    CodePatcher::makeExecutable(gTrampSpectateInput, sizeof gTrampSpectateInput);
    CodePatcher::makeExecutable(gTrampCButtonCall,   sizeof gTrampCButtonCall);
    CodePatcher::makeExecutable(gTrampBotCheck1,     sizeof gTrampBotCheck1);
    CodePatcher::makeExecutable(gTrampBotCheck2,     sizeof gTrampBotCheck2);
    CodePatcher::makeExecutable(gTrampModeSelectA,   sizeof gTrampModeSelectA);
    CodePatcher::makeExecutable(gTrampModeSelectB,   sizeof gTrampModeSelectB);
    CodePatcher::makeExecutable(gTrampDeathCam,      sizeof gTrampDeathCam);
    CodePatcher::makeExecutable(gTrampStateMask,     sizeof gTrampStateMask);

    // Spectate input hook: 6-byte near JZ -> 5-byte JMP + 1 NOP
    {
        std::uint8_t pb[6] = { 0xE9, 0,0,0,0, 0x90 };
        std::uint32_t rel = reinterpret_cast<std::uint32_t>(gTrampSpectateInput)
                           - (bfaddr::spectator::spectateInputHook + 5);
        std::memcpy(&pb[1], &rel, 4);
        CodePatcher::write(bfaddr::spectator::spectateInputHook, pb, sizeof pb);
    }

    // C-button call site: 10 bytes -> 5-byte JMP + 5 NOP
    {
        std::uint8_t pb[10] = { 0xE9, 0,0,0,0, 0x90,0x90,0x90,0x90,0x90 };
        std::uint32_t rel = reinterpret_cast<std::uint32_t>(gTrampCButtonCall)
                           - (bfaddr::spectator::cButtonCallSite + 5);
        std::memcpy(&pb[1], &rel, 4);
        CodePatcher::write(bfaddr::spectator::cButtonCallSite, pb, sizeof pb);
    }

    // Bot checks: 5-byte JMP, no padding needed
    {
        std::uint8_t pb[5] = { 0xE9, 0,0,0,0 };
        std::uint32_t rel = reinterpret_cast<std::uint32_t>(gTrampBotCheck1) - (bfaddr::spectator::botCheck1 + 5);
        std::memcpy(&pb[1], &rel, 4);
        CodePatcher::write(bfaddr::spectator::botCheck1, pb, sizeof pb);
    }
    {
        std::uint8_t pb[5] = { 0xE9, 0,0,0,0 };
        std::uint32_t rel = reinterpret_cast<std::uint32_t>(gTrampBotCheck2) - (bfaddr::spectator::botCheck2 + 5);
        std::memcpy(&pb[1], &rel, 4);
        CodePatcher::write(bfaddr::spectator::botCheck2, pb, sizeof pb);
    }

    // Mode-select / death-cam hooks: verified before patching (5-byte MOV AL / CMP-byte patterns)
    static const std::uint8_t movAlPattern[5]  = { 0xA0, 0xA0, 0x0D, 0x72, 0x08 }; // MOV AL,[flag]
    static const std::uint8_t cmpBytePattern[5]= { 0x80, 0x3D, 0xA0, 0x0D, 0x72 }; // CMP byte[flag],0...

    bool okA = CodePatcher::hookJmpVerified(bfaddr::spectator::modeSelectA, movAlPattern,  5, gTrampModeSelectA);
    bool okB = CodePatcher::hookJmpVerified(bfaddr::spectator::modeSelectB, movAlPattern,  5, gTrampModeSelectB);
    bool okD = CodePatcher::hookJmpVerified(bfaddr::spectator::deathCamCheck, cmpBytePattern, 5, gTrampDeathCam);
    bool okS = CodePatcher::hookJmpVerified(bfaddr::spectator::stateMaskHook, movAlPattern,  5, gTrampStateMask);

    plog("hooks installed: ModeSelectA=%d ModeSelectB=%d DeathCam=%d StateMask=%d (0=byte mismatch, NOT hooked)",
         okA, okB, okD, okS);
    plog("patch ready. free-cam flag @0x%08x = %d", bfaddr::spectator::freeCamFlag, (int)globalFreeCamEnabled());
}
#endif

/* ── Section entry point ─────────────────────────────────────────────────
 * Was two statements inlined in the constructor:
 *     bf_patch::g_prefs.load(bf_patch::kSettingsFile);
 *     bf_patch::installAllHooks();
 * Wrapping them here keeps PrefsStore and kSettingsFile out of the header.
 * Same calls, same order. */
void init()
{
    g_prefs.load(kSettingsFile);
    installAllHooks();
}

} // namespace bf_patch
