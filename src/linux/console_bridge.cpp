/*
 * bf42patch — SERVER CONSOLE BRIDGE (Linux)
 *
 * Wraps each Command (features/console_command.h) in a game ConsoleObject with
 * the old-GCC layout of the Linux server, and registers them with the game's
 * console. See CONSOLE_FINDINGS.md for the reverse-engineering behind the ABI.
 *
 * Design: we inherit the game's ConsoleObjectBaseImpl::execute by pointing
 * our vtable's execute slot (+0x44) at it. The game then marshals the
 * argument strings and calls our virtuals in this order:
 *     checkObjectRange(+0x64) -> setArgFromString(+0x54) per arg
 *     -> executeObjectMethod(+0x4c) -> getReturnValueAsString(+0x50)
 * Our code only READS argument strings and constructs an EMPTY return string
 * via the game's own std::string ctor, so it never builds a game string by
 * value or manages its lifetime.
 */

#include "console_command.h"
#include "addresses.h"
#include "config.h"       // gprintf, gfprintf
#include "util.h"         // set_prot

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace console_bridge {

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


/* ── Bridge: a game ConsoleObject that runs one Command ── */
class Bridge : public ConsoleObject {
public:
    Bridge() {}
    void attach(Command *c) {
        cmd = c;
        /* access 0 like the game's own commands (e.g. admin.runNextLevel never
         * sets it). OldConsole::executeLine calls handleCommand with access
         * type 1 for rcon / remote console / in-code lines (7 only for config
         * scripts); handleCommand rejects an object with access 1 there. */
        type = 0; access = 0;
        objectname = c->object; functionname = c->method;
        minargcount = c->min_args; maxargcount = c->max_args;
        retdesc = "void";
        /* argdesc[] is only what the console PRINTS as the usage line.
         * argtype[] must stay -1 so the game calls our setArgFromString for each
         * argument; 0 would make it copy the raw string pointer into args[]. */
        for (int i = 0; i < 10; ++i) { argdesc[i] = c->arg_desc[i]; argtype[i] = -1; }
        argcount = 0; hasreturnvalue = false; isdynamic = true; returnbyte = 0;
    }

    bool isObjectActive() const override { return true; }
    void setArgFromString(int arg /*1-based*/, const void *value) override {
        if (cmd) cmd->set_arg(arg - 1, read_bfs(value));
    }
    void* executeObjectMethod() override {
        if (cmd) cmd->execute(argcount);
        hasreturnvalue = false;      /* the reply goes to the server log, not a return string */
        return nullptr;
    }
    /* getReturnValueAsString inherited: constructs an empty string into the return slot. */

private:
    Command *cmd = nullptr;
};

/* Point the execute slot (+0x44 => index 17) of the bridge vtable at the
 * game's base execute (one vtable: every command is a Bridge). */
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

int install(Command *const *cmds, int count) {
    static Bridge bridges[16];

    static ListNode sentinel;
    static ListNode nodes[16];
    static List     list;

    if (count > int(sizeof(nodes) / sizeof(nodes[0]))) {
        ::gfprintf(stderr, "[serverconsole] too many commands (%d); raise nodes[]\n", count);
        return 0;
    }

    /* empty list: sentinel rings to itself */
    sentinel.next  = &sentinel;
    sentinel.prev  = &sentinel;
    sentinel.value = nullptr;      /* end marker; must never be dereferenced */
    list.node      = &sentinel;

    int added = 0;
    for (int i = 0; i < count; ++i) {
        if (!cmds[i]) continue;
        Bridge *c = &bridges[added];
        c->attach(cmds[i]);
        if (!patch_execute_slot(c)) continue;
        nodes[added].value = c;
        /* append before the sentinel */
        ListNode *tail   = static_cast<ListNode *>(sentinel.prev);
        nodes[added].prev = tail;
        nodes[added].next = &sentinel;
        tail->next        = &nodes[added];
        sentinel.prev     = &nodes[added];
        ++added;
    }

    if (added == 0) { ::gfprintf(stderr, "[serverconsole] no commands to register\n"); return 0; }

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
        return 0;
    }

    auto reg = reinterpret_cast<register_fn>(bfaddr::console::registerConsoleObjects);
    reg(reinterpret_cast<void *>(bfaddr::console::mainConsoleObjects), &list);

    return added;
}

} // namespace console_bridge
