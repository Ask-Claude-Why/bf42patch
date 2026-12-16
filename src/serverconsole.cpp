/*
 * bf42patch — SERVER CONSOLE COMMANDS  (definitions)
 *
 * See serverconsole.h for the "how to add a command" guide, and
 * CONSOLE_FINDINGS.md for the reverse-engineering behind the ABI below.
 *
 * Design (Option 2): we inherit the game's ConsoleObjectBaseImpl::execute by
 * pointing our vtable's execute slot (+0x44) at it. The game then marshals the
 * argument strings and calls our virtuals in this order:
 *     checkObjectRange(+0x64) -> setArgFromString(+0x54) per arg
 *     -> executeObjectMethod(+0x4c) -> getReturnValueAsString(+0x50)
 * Our code only READS argument strings and constructs an EMPTY return string via
 * the game's own std::string ctor, so it never has to build a bfs::string by
 * value or manage its lifetime — the crash-prone part is avoided entirely.
 */

#include "serverconsole.h"
#include "addresses.h"
#include "config.h"       // gprintf, gfprintf
#include "util.h"         // set_prot
#include "chat.h"         // chat::send_to_player — the delivery primitive
#include "mapvote.h"      // admin.mapVoteNextMap, admin.bots
#include "flagfix.h"      // admin.flagReturnTime

#include <cstdint>
#include <cstdio>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <strings.h>      // strcasecmp
#include <sys/mman.h>     // PROT_*

namespace serverconsole {

/* ── Game string ABI (old-GCC COW std::string = bfs::string) ───────────────
 * A bfs::string is a single pointer to char data; 12 bytes before the data is
 * { size_t length; size_t capacity; int refcount }. When the game passes us a
 * `bfs::string const&` it gives &(char*) — one dereference yields the C string. */
static const char *read_bfs(const void *bfs_ref) {
    if (!bfs_ref) return "";
    char *const *pp = reinterpret_cast<char *const *>(bfs_ref);
    return *pp ? *pp : "";
}

/* A stand-in for the game's bfs::string, purely for the ABI.
 *
 * It must be RETURNED BY VALUE from getReturnValueAsString, because on i386
 * SysV a struct return is passed as a hidden pointer BEFORE `this`, and the
 * CALLEE pops it (`ret $0x4`). The game's own execute proves the order:
 *     execute(sret, this, argv, argc) { ... (*(this+0x50))(sret, this); return sret; }
 * Declaring the virtual as `void f(void* out)` instead compiles to f(this, out)
 * — the args arrive SWAPPED, so we would construct the string into our own
 * object (clobbering its vtable) and leave the real return slot as garbage,
 * which the console then copies -> length_error -> abort.
 *
 * A 4-byte POD struct is enough: i386 SysV returns ALL structs via sret, and
 * NRVO makes GCC hand the sret slot straight to the engine ctor. */
struct BfsString { char *p; };

/* Game std::string default ctor: constructs an EMPTY string into `out`
 * (shared empty _Rep, refcounted — never actually freed). Signature is
 * __thiscall, i.e. cdecl(this) on Linux. */
using string_ctor_fn = void (*)(void *out);
static const auto engineStringDefaultCtor =
    reinterpret_cast<string_ctor_fn>(bfaddr::console::stringDefaultCtor);

/* ── ConsoleObject: data layout + virtual ORDER must match the game class.
 * Verified vtable offsets (CONSOLE_FINDINGS.md): getObjectName +0x0c,
 * getFunctionName +0x10, getType +0x14, getAccess +0x18, getMinNoArgs +0x24,
 * getMaxNoArgs +0x28, isObjectActive +0x2c, execute +0x44,
 * executeObjectMethod +0x4c, getReturnValueAsString +0x50,
 * setArgFromString +0x54, checkObjectRange +0x64.
 * Data: argcount @ this+0x1c, args[] @ this+0x20, argtype[] @ this+0x78. */
class ConsoleObject {
public:
    int         type;               /* +0x00 */
    const char *objectname;         /* +0x04 */
    const char *functionname;       /* +0x08 */
    int         access;             /* +0x0c (data offset) */
    int         minargcount;        /* +0x10 */
    int         maxargcount;        /* +0x14 */
    int         argcount;           /* +0x1c  (game writes arg count) */
    intptr_t    args[11];           /* +0x20  (game writes arg pointers) */
    const char *retdesc;
    const char *argdesc[10];
    int         argtype[10];        /* +0x78  (-1 => call setArgFromString) */
    bool        hasreturnvalue;
    bool        isdynamic;
    int8_t      returnbyte;

    virtual ~ConsoleObject() {}
    virtual void* getObject() const { return nullptr; }               /* +0x08: null => direct-execute path */
    virtual const char* getObjectName() const { return objectname; }  /* +0x0c */
    virtual const char* getFunctionName() const { return functionname; } /* +0x10 */
    virtual int getType() const { return type; }                     /* +0x14 */
    virtual int getAccess() const { return access; }                 /* +0x18 */
    virtual const char* getReturnType() const { return retdesc; }
    virtual const char* getArgType(int a) const { return argdesc[a]; }
    virtual int getMinNoArgs() const { return minargcount; }         /* +0x24 */
    virtual int getMaxNoArgs() const { return maxargcount; }         /* +0x28 */
    /* isObjectActive sits at slot 11 (+0x2c) on the SERVER — this is where the
     * server's virtual order differs from the client's console.h (which puts it
     * after execute). Verified: handleCommand calls +0x2c and prints "Method is
     * not active!" when it returns false. Do NOT move this. */
    virtual bool isObjectActive() const { return false; }            /* +0x2c (slot 11) */
    virtual bool hasRange() const { return false; }
    virtual int getRange() const { return 0; }
    virtual void* getRangeAsString() const { return nullptr; }
    virtual bool hasReturnValue() const { return hasreturnvalue; }
    virtual bool isDynamic() const { return isdynamic; }
    virtual void* execute(void *argv, int argc);                     /* +0x44 (slot 17): patched to game base-execute */
    virtual bool isActive() const { return true; }                   /* slot 18 (unused by dispatcher) */
    virtual void* executeObjectMethod() { return nullptr; }          /* +0x4c (slot 19) */
    /* +0x50 (slot 20). Returns by value on purpose — see BfsString above.
     * NRVO constructs the empty string directly into the caller's return slot,
     * so the console gets a valid (empty) string it can copy and destroy. */
    virtual BfsString getReturnValueAsString() {
        BfsString s;
        engineStringDefaultCtor(&s);
        return s;
    }
    virtual void setArgFromString(int, const void *) {}              /* +0x54 */
    virtual bool objectHasRange() const { return false; }
    virtual void* getObjectRange() const { return nullptr; }
    virtual void* getObjectRangeAsString() const { return nullptr; }
    virtual bool checkObjectRange(bool) { return false; }            /* +0x64 */
};
/* Never invoked from C++ (the slot is overwritten with the game's address at
 * registration); a definition is needed only so the vtable is complete. */
void* ConsoleObject::execute(void *, int) { return nullptr; }

/* ── Command: subclass this to add a command (see serverconsole.h) ── */
class Command : public ConsoleObject {
public:
    Command(const char *object, const char *method, int minArgs, int maxArgs) {
        /* access 0 like the game's own commands (e.g. admin.runNextLevel never
         * sets it). OldConsole::executeLine calls handleCommand with access
         * type 1 for rcon / remote console / in-code lines (7 only for config
         * scripts); handleCommand rejects an object with access 1 there. */
        type = 0; access = 0;
        objectname = object; functionname = method;
        minargcount = minArgs; maxargcount = maxArgs;
        retdesc = "void";
        /* argdesc[] is only what the console PRINTS as the usage line
         * ("patch.privatemessage  int string -> void"); override per-argument
         * with set_arg_desc(). argtype[] must stay -1 so the game calls our
         * setArgFromString for each argument — 0 would make it copy the raw
         * bfs::string pointer into args[] instead. */
        for (int i = 0; i < 10; ++i) { argdesc[i] = "std::string"; argtype[i] = -1; }
        argcount = 0; hasreturnvalue = false; isdynamic = true; returnbyte = 0;
        for (int i = 0; i < 10; ++i) arg_c[i] = "";
    }

    /* Override this. Args are already parsed; do the work. */
    virtual void run(int argc) = 0;

    /* Describe an argument for the console's usage line, e.g.
     *     set_arg_desc(0, "int"); set_arg_desc(1, "string");
     * -> "patch.privatemessage  int string -> void" */
    void set_arg_desc(int i, const char *desc) {
        if (i >= 0 && i < 10 && desc) argdesc[i] = desc;
    }

    /* ── helpers for run() ── */

    /* The i-th argument (0-based) as a C string, or "" if out of range. */
    const char *arg_str(int i) const { return (i >= 0 && i < argcount) ? arg_c[i] : ""; }

    /* Strict integer parse of the i-th argument.
     *
     * Do NOT use atoi() here: it returns 0 for junk, so `patch.privatemessage
     * dfss 2` would silently target player 0 rather than reporting an error.
     * Mirrors util.h's parse_float_strict — at least one digit consumed, no
     * trailing junk, no overflow. Returns false if the argument is not a clean
     * integer. */
    bool arg_int(int i, int *out) const {
        const char *s = arg_str(i);
        if (!s || !*s) return false;
        char *end = nullptr;
        errno = 0;
        long v = strtol(s, &end, 10);
        if (end == s) return false;                       /* no digits at all  */
        while (*end == ' ' || *end == '\t') ++end;
        if (*end) return false;                           /* trailing junk     */
        if (errno == ERANGE || v < -2147483647L - 1 || v > 2147483647L) return false;
        *out = static_cast<int>(v);
        return true;
    }

    /* Join arguments [from..argcount) with single spaces into `buf`. Lets a
     * command take a free-text tail (a chat message) without the caller having
     * to quote it. */
    const char *arg_tail(int from, char *buf, size_t n) const {
        buf[0] = '\0';
        size_t used = 0;
        for (int i = from; i < argcount; ++i) {
            const char *w = arg_str(i);
            size_t wl = strlen(w);
            if (used && used + 1 < n) buf[used++] = ' ';
            if (used + wl >= n) wl = (used < n - 1) ? (n - 1 - used) : 0;
            memcpy(buf + used, w, wl);
            used += wl;
            buf[used] = '\0';
            if (used >= n - 1) break;
        }
        return buf;
    }

    /* ConsoleObject overrides driving the game's execute flow */
    bool isObjectActive() const override { return true; }

    void setArgFromString(int arg /*1-based*/, const void *value) override {
        int idx = arg - 1;
        if (idx < 0 || idx >= 10) return;
        const char *s = read_bfs(value);
        strncpy(arg_buf[idx], s, sizeof(arg_buf[idx]) - 1);
        arg_buf[idx][sizeof(arg_buf[idx]) - 1] = '\0';
        arg_c[idx] = arg_buf[idx];
    }

    void* executeObjectMethod() override {
        run(argcount);
        hasreturnvalue = false;      /* reply goes to the server log, not a return string */
        return nullptr;
    }
    /* getReturnValueAsString inherited: constructs an empty string into out. */

private:
    char        arg_buf[10][240];
    const char *arg_c[10];
};

/* Point a command's execute slot (+0x44 => index 17) at the game's base
 * execute. Every Command SUBCLASS has its own vtable, so this is done per
 * object (it is idempotent). Patching only the first one left the other
 * commands on the stub execute(), which returns an unconstructed reply
 * string: handleCommand then fails and executeLine aborts appending it. */
static bool patch_execute_slot(ConsoleObject *obj) {
    void **vtable = *reinterpret_cast<void ***>(obj);
    void *base = reinterpret_cast<void *>(bfaddr::console::baseExecute);
    if (vtable[17] == base) return true;
    if (set_prot(reinterpret_cast<uintptr_t>(&vtable[17]), sizeof(void *),
                 PROT_READ | PROT_WRITE) != 0) {
        ::gfprintf(stderr, "[serverconsole] set_prot failed on vtable; command disabled\n");
        return false;
    }
    vtable[17] = base;
    return true;
}

/* ═══════════════════════════ Commands ═══════════════════════════════════ */

/* patch.privatemessage <playerId> <message> */
struct PrivateMessage : Command {
    /* max 10 args so the message can be several words without quoting;
     * everything from arg 1 onwards is joined back together. */
    PrivateMessage() : Command("patch", "privatemessage", 2, 10) {
        set_arg_desc(0, "int");        /* player id */
        set_arg_desc(1, "string");     /* message   */
    }
    void run(int argc) override {
        if (argc < 2) {
            ::gprintf("[serverconsole] usage: patch.privatemessage <id> <message>\n");
            return;
        }
        int id = 0;
        if (!arg_int(0, &id)) {
            /* Previously atoi() turned junk into 0 and quietly PM'd player 0. */
            ::gprintf("[serverconsole] patch.privatemessage: '%s' is not a player id\n"
                      "                usage: patch.privatemessage <id> <message>\n",
                      arg_str(0));
            return;
        }
        if (id < 0 || id > 255) {
            ::gprintf("[serverconsole] patch.privatemessage: player id %d out of range (0-255)\n", id);
            return;
        }
        char msg[256];
        arg_tail(1, msg, sizeof msg);
        if (!msg[0]) { ::gprintf("[serverconsole] patch.privatemessage: empty message\n"); return; }

        chat::send_to_player(id, msg);
        ::gprintf("[serverconsole] patch.privatemessage %d '%s'\n", id, msg);
    }
};

/* "1/0", "true/false", "on/off" -> 1/0; anything else -> -1 */
static int parse_onoff(const char *s)
{
    if (!strcasecmp(s, "1") || !strcasecmp(s, "true") || !strcasecmp(s, "on"))   return 1;
    if (!strcasecmp(s, "0") || !strcasecmp(s, "false") || !strcasecmp(s, "off")) return 0;
    return -1;
}

/* admin.mapVoteNextMap [0|1] — 1: a won map vote sets the next map (the round
 * continues); 0: it changes the map at once (stock). No argument: show it.
 * Lasts until the server restarts (also over map changes); bf42patch.conf
 * (mapvote_nextmap) is not changed, it stays the default. */
struct MapVoteNextMap : Command {
    MapVoteNextMap() : Command("admin", "mapVoteNextMap", 0, 1) { set_arg_desc(0, "bool"); }
    void run(int argc) override {
        if (argc >= 1) {
            int v = parse_onoff(arg_str(0));
            if (v < 0) { ::gprintf("[serverconsole] usage: admin.mapVoteNextMap [0|1]\n"); return; }
            mapvote::set_nextmap_mode(v != 0);
        }
        ::gprintf("[serverconsole] admin.mapVoteNextMap = %d (%s)\n", mapvote::nextmap_mode() ? 1 : 0,
                  mapvote::nextmap_mode() ? "won map vote sets the next map" : "won map vote changes the map now");
    }
};

/* admin.debugCommands [0|1] — the debug chat commands (!pingcom !addping
 * !latency !hz !timers !min !max) on/off. No argument: show it. Lasts until the
 * server restarts (also over map changes); bf42patch.conf is not written. */
struct DebugCommands : Command {
    DebugCommands() : Command("admin", "debugCommands", 0, 1) { set_arg_desc(0, "bool"); }
    void run(int argc) override {
        if (argc >= 1) {
            int v = parse_onoff(arg_str(0));
            if (v < 0) { ::gprintf("[serverconsole] usage: admin.debugCommands [0|1]\n"); return; }
            ::chat::set_debug_commands_console(v != 0);
        }
        ::gprintf("[serverconsole] admin.debugCommands = %d\n", ::chat::debug_commands() ? 1 : 0);
    }
};

/* admin.bots [0|1] — switch bots off/on right now, no map reload. No argument:
 * show it. Remembered for the next maps (bf42patch_bots.state). */
struct Bots : Command {
    Bots() : Command("admin", "bots", 0, 1) { set_arg_desc(0, "bool"); }
    void run(int argc) override {
        if (argc >= 1) {
            int v = parse_onoff(arg_str(0));
            if (v < 0) { ::gprintf("[serverconsole] usage: admin.bots [0|1]\n"); return; }
            mapvote::set_bots(v != 0);
        }
        ::gprintf("[serverconsole] admin.bots = %d\n", mapvote::bots_on() ? 1 : 0);
    }
};

/* admin.botsSoftOff — bots off without killing them: no new bots or respawns,
 * each bot leaves the game when it dies (dead / unspawned ones right away).
 * admin.bots 1 brings them back, admin.bots 0 removes the rest at once. */
struct BotsSoftOff : Command {
    BotsSoftOff() : Command("admin", "botsSoftOff", 0, 0) {}
    void run(int) override {
        mapvote::set_bots_soft();
        ::gprintf("[serverconsole] admin.botsSoftOff: %s\n",
                  mapvote::bots_leaving() ? "bots leave when they die" : "no bots left");
    }
};

/* admin.botsSoftOffTimeout [seconds] — how long a soft off (admin.botsSoftOff,
 * @bots_soft_off) waits for bots to die; then the bots still playing are removed
 * at once. 0 = no limit, bots only leave when they die. No argument: show it.
 * Lasts until the server restarts (also over map changes); bf42patch.conf
 * (bots_soft_off_timeout) is not changed, it stays the default. */
struct BotsSoftOffTimeout : Command {
    BotsSoftOffTimeout() : Command("admin", "botsSoftOffTimeout", 0, 1) { set_arg_desc(0, "int"); }
    void run(int argc) override {
        if (argc >= 1) {
            const char *s = arg_str(0);
            char *end = nullptr;
            long v = strtol(s, &end, 10);
            if (!*s || (end && *end) || v < 0 || v > 86400) {
                ::gprintf("[serverconsole] usage: admin.botsSoftOffTimeout [seconds]  (0 = no limit)\n");
                return;
            }
            mapvote::set_soft_off_timeout(int(v));
        }
        int t = mapvote::soft_off_timeout();
        if (t) ::gprintf("[serverconsole] admin.botsSoftOffTimeout = %d (soft off removes the rest after %d s)\n", t, t);
        else   ::gprintf("[serverconsole] admin.botsSoftOffTimeout = 0 (no limit)\n");
    }
};

/* admin.flagReturnTime [seconds] — how long a dropped CTF flag lies on the ground
 * before it goes home. In a map's init.con it lasts for that map only; in a mod's
 * startup scripts (before the first map) for every map. 0 = the mod's own value,
 * -1 = clear (back to bf42patch.conf flag_return_time). No argument: show it.
 * bf42patch.conf is not changed. */
struct FlagReturnTime : Command {
    FlagReturnTime() : Command("admin", "flagReturnTime", 0, 1) { set_arg_desc(0, "int"); }
    void run(int argc) override {
        if (!flagfix::timer_active()) { ::gprintf("[serverconsole] admin.flagReturnTime: not available (hook not installed)\n"); return; }
        if (argc >= 1) {
            const char *s = arg_str(0);
            char *end = nullptr;
            long v = strtol(s, &end, 10);
            if (!*s || (end && *end) || v < -1 || v > 3600) {
                ::gprintf("[serverconsole] usage: admin.flagReturnTime [seconds]  (0 = mod value, -1 = conf value)\n");
                return;
            }
            flagfix::set_return_time(float(v));
        }
        float t = flagfix::return_time();
        if (t > 0) ::gprintf("[serverconsole] admin.flagReturnTime = %.0f s\n", t);
        else       ::gprintf("[serverconsole] admin.flagReturnTime = 0 (the mod's own value)\n");
    }
};

/* ── registry: add new commands here ──────────────────────────────────────
 *
 * IMPORTANT: these are FUNCTION-LOCAL statics, not namespace-scope statics, and
 * that is load-bearing. bf42patch_init() is an __attribute__((constructor)),
 * and ld.so runs it BEFORE this file's static initialisers:
 *
 *     .init_array: [0] frame_dummy
 *                  [1] bf42patch_init()            <-- our constructor
 *                  [2] _GLOBAL__sub_I_latency.cpp
 *                  [3] _GLOBAL__sub_I_serverconsole.cpp   <-- too late
 *
 * A namespace-scope `static PrivateMessage s_pm;` would therefore still have a
 * NULL vtable pointer when init() handed it to registerConsoleObjects — the
 * game would do `mov (%ebx),%eax; call *0xc(%eax)` on a null vtable and
 * segfault. Function-local statics are constructed on FIRST CALL instead, i.e.
 * inside init(), which is exactly when we need them.
 *
 * So: declare new commands inside commands(), never at namespace scope. */
static ConsoleObject **commands(int *count) {
    static PrivateMessage s_privatemessage;
    static MapVoteNextMap s_mapvotenextmap;
    static Bots           s_bots;
    static BotsSoftOff    s_botssoftoff;
    static BotsSoftOffTimeout s_botssoftofftimeout;
    static FlagReturnTime s_flagreturntime;
    static DebugCommands  s_debugcommands;
    /* static Kick        s_kick; */

    static ConsoleObject *table[] = {
        &s_privatemessage,
        &s_mapvotenextmap,
        &s_bots,
        &s_botssoftoff,
        &s_botssoftofftimeout,
        &s_flagreturntime,
        &s_debugcommands,
        /* &s_kick, */
    };
    *count = int(sizeof(table) / sizeof(table[0]));
    return table;
}

/* ═══════════════════════ Registration ═══════════════════════════════════ */

/* ── The game's std::list ABI (old SGI-style STL, NOT modern libstdc++) ────
 * This is the detail that matters: in this STL a std::list does NOT embed its
 * sentinel node — it holds a POINTER to a separately-allocated one. So the list
 * object is one word: { ListNode *node; }.
 *
 * registerConsoleObjects walks it as:
 *     S    = *listref          <-- one dereference to reach the sentinel
 *     node = S->next
 *     while (node != S) { value = node->value; node = node->next; }
 *
 * Node layout is { next@+0x00, prev@+0x04, value@+0x08 } (value read at +0x08
 * by the faulting `mov 0x8(%eax),%ebx`).
 *
 * Passing &sentinel directly (instead of &list) makes the game treat our first
 * data node as the sentinel, so the walk runs onto the real sentinel, reads its
 * null value, and segfaults on `mov (%ebx),%eax`. Pass &list. */
struct ListNode { void *next; void *prev; void *value; };
struct List     { ListNode *node; };   /* the whole std::list object: one word */

using register_fn = void (*)(void *self, void *listref);

void init() {
    int count = 0;
    ConsoleObject **cmds = commands(&count);   /* constructs the objects NOW */

    static ListNode sentinel;
    static ListNode nodes[16];
    static List     list;

    if (count > int(sizeof(nodes) / sizeof(nodes[0]))) {
        ::gfprintf(stderr, "[serverconsole] too many commands (%d); raise nodes[]\n", count);
        return;
    }

    /* empty list: sentinel rings to itself */
    sentinel.next  = &sentinel;
    sentinel.prev  = &sentinel;
    sentinel.value = nullptr;      /* end marker; must never be dereferenced */
    list.node      = &sentinel;

    int added = 0;
    for (int i = 0; i < count; ++i) {
        ConsoleObject *c = cmds[i];
        if (!c) continue;
        /* Guard against the very bug this file was crashing on: if an object's
         * vtable pointer is null it was not constructed, and handing it to the
         * game would segfault inside registerConsoleObjects. */
        if (*reinterpret_cast<void **>(c) == nullptr) {
            ::gfprintf(stderr, "[serverconsole] command %d unconstructed (null vtable); skipped\n", i);
            continue;
        }
        if (!patch_execute_slot(c)) continue;  /* per-class vtable fix */
        nodes[added].value = c;
        /* append before the sentinel */
        ListNode *tail   = static_cast<ListNode *>(sentinel.prev);
        nodes[added].prev = tail;
        nodes[added].next = &sentinel;
        tail->next        = &nodes[added];
        sentinel.prev     = &nodes[added];
        ++added;
    }

    if (added == 0) { ::gfprintf(stderr, "[serverconsole] no commands to register\n"); return; }

    /* Refuse to register into an unconstructed singleton.
     *
     * mainConsoleObjects is a static object in the EXECUTABLE; ld.so runs a
     * preloaded library's constructors BEFORE the executable's static
     * initialisers, so at constructor time this object is still zeroed BSS and
     * registerConsoleObjects would segfault deep inside _Rb_tree::insert_equal.
     * init() is therefore called from patched_main (post static-init) — this
     * check makes that requirement self-reporting rather than a mystery crash.
     *
     * +0x0c is the nameToObject std::map; its first word is the tree header,
     * which a constructed map never leaves null. */
    void *singleton = reinterpret_cast<void *>(bfaddr::console::mainConsoleObjects);
    void *map_root  = *reinterpret_cast<void **>(
                          static_cast<char *>(singleton) + 0x0c);
    if (!map_root) {
        ::gfprintf(stderr, "[serverconsole] console singleton not constructed yet "
                           "(map @ +0x0c is null) — skipping registration.\n"
                           "                init() must run after the game's static "
                           "init (from patched_main), not from the .so constructor.\n");
        return;
    }

    auto reg = reinterpret_cast<register_fn>(bfaddr::console::registerConsoleObjects);
    reg(reinterpret_cast<void *>(bfaddr::console::mainConsoleObjects), &list);

    ::gprintf("[serverconsole] registered %d console command(s)\n", added);
}

} // namespace serverconsole
