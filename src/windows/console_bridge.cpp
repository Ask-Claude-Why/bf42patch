/*
 * bf42patch — SERVER CONSOLE BRIDGE (Windows)
 *
 * Wraps each Command (features/console_command.h) in a game ConsoleObject as
 * the Windows server (MSVC) lays it out, and registers them with the game's
 * console.
 *
 * The object and its vtable are built by hand instead of by a C++ class: our
 * compiler (MinGW) makes vtables the GCC way (two destructor slots), the game
 * expects the MSVC way (one). Verified against the game's code:
 *   ConsoleObjectBaseImpl::execute (0x55ff20), thiscall(result, argv, argc),
 *   ret 0xc: writes argcount at +0x1c, args[] at +0x20, reads argtype[] at
 *   +0x78, calls checkObjectRange +0x60, setArgFromString(i, string*) +0x50
 *   per argument (argv strings are 28 bytes apart), executeObjectMethod +0x48,
 *   getReturnValueAsString(result) +0x4c.
 *   ConsoleObjects::registerConsoleObjects (0x55fc60), thiscall(list&): the
 *   list's sentinel node is at list+4, a node is { next, prev, value@+8 };
 *   the name is getObjectName (+0x08) + getFunctionName (+0x0c).
 * Every slot is 4 bytes lower than on Linux (one destructor slot instead of
 * two); the data offsets are the same.
 *
 * Like on Linux, execute is the game's own base execute, so the game marshals
 * the arguments; we only read argument strings and construct an empty return
 * string with the game's own string constructor.
 */

#include "console_command.h"
#include "addresses.h"
#include "config.h"       // gprintf, gfprintf
#include "engine.h"       // BF_THISCALL
#include "util.h"       // set_prot

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>

namespace console_bridge {

namespace {

/* The game's ConsoleObject data, after the vtable pointer. */
struct GameObject {
    void      **vtbl;            /* +0x00 */
    int         type;            /* +0x04 */
    const char *objectname;      /* +0x08 */
    const char *functionname;    /* +0x0c */
    int         access;          /* +0x10 */
    int         minargcount;     /* +0x14 */
    int         maxargcount;     /* +0x18 */
    int         argcount;        /* +0x1c  written by execute */
    intptr_t    args[11];        /* +0x20  written by execute (argtype 0) */
    const char *retdesc;         /* +0x4c */
    const char *argdesc[10];     /* +0x50 */
    int         argtype[10];     /* +0x78  -1: execute calls setArgFromString */
    bool        hasreturnvalue;  /* +0xa0 */
    bool        isdynamic;
    signed char returnbyte;
    Command    *cmd;             /* ours, after the game's data */
};
static_assert(offsetof(GameObject, argcount) == 0x1c, "ConsoleObject layout");
static_assert(offsetof(GameObject, args)     == 0x20, "ConsoleObject layout");
static_assert(offsetof(GameObject, argtype)  == 0x78, "ConsoleObject layout");

/* A game std::string const& (Microsoft): capacity at +0x18; under 16 the
 * characters are in the object at +4, otherwise +4 points to them. */
const char *read_string(const void *s)
{
    if (!s) return "";
    auto *b = static_cast<const unsigned char *>(s);
    std::uint32_t cap = *reinterpret_cast<const std::uint32_t *>(b + 0x18);
    const char *p = cap < 16 ? reinterpret_cast<const char *>(b + 4)
                             : *reinterpret_cast<const char *const *>(b + 4);
    return p ? p : "";
}

/* ── the virtual functions (thiscall: `this` in ECX, callee pops) ── */
using G = GameObject;
void *BF_THISCALL v_dtor(G *self, unsigned)          { return self; }   /* never deleted */
void *BF_THISCALL v_getObject(G *)                   { return nullptr; } /* null: direct execute */
const char *BF_THISCALL v_objectName(G *s)           { return s->objectname; }
const char *BF_THISCALL v_functionName(G *s)         { return s->functionname; }
int  BF_THISCALL v_type(G *s)                        { return s->type; }
int  BF_THISCALL v_access(G *s)                      { return s->access; }
const char *BF_THISCALL v_returnType(G *s)           { return s->retdesc; }
const char *BF_THISCALL v_argType(G *s, int a)       { return (a >= 0 && a < 10) ? s->argdesc[a] : ""; }
int  BF_THISCALL v_minArgs(G *s)                     { return s->minargcount; }
int  BF_THISCALL v_maxArgs(G *s)                     { return s->maxargcount; }
bool BF_THISCALL v_true(G *)                         { return true; }
bool BF_THISCALL v_false(G *)                        { return false; }
int  BF_THISCALL v_zero(G *)                         { return 0; }
void *BF_THISCALL v_null(G *)                        { return nullptr; }
bool BF_THISCALL v_hasReturnValue(G *s)              { return s->hasreturnvalue; }
bool BF_THISCALL v_isDynamic(G *s)                   { return s->isdynamic; }
void *BF_THISCALL v_executeObjectMethod(G *s)
{
    if (s->cmd) s->cmd->execute(s->argcount);
    s->hasreturnvalue = false;   /* the reply goes to the server log, not a return string */
    return nullptr;
}
/* Returns a std::string by value: the caller passes where to construct it. */
void *BF_THISCALL v_returnValueAsString(G *, void *result)
{
    using ctor_fn = void *(BF_THISCALL *)(void *self, const char *s);
    (*reinterpret_cast<ctor_fn *>(bfaddr::engine::stringCtorImport))(result, "");
    return result;
}
void BF_THISCALL v_setArgFromString(G *s, int arg /*1-based*/, const void *value)
{
    if (s->cmd) s->cmd->set_arg(arg - 1, read_string(value));
}
bool BF_THISCALL v_checkObjectRange(G *, bool)       { return false; }

/* Slot order of the Windows server (offset = index * 4). */
void *g_vtable[25] = {
    reinterpret_cast<void *>(&v_dtor),               /* +0x00 scalar deleting destructor */
    reinterpret_cast<void *>(&v_getObject),          /* +0x04 */
    reinterpret_cast<void *>(&v_objectName),         /* +0x08 */
    reinterpret_cast<void *>(&v_functionName),       /* +0x0c */
    reinterpret_cast<void *>(&v_type),               /* +0x10 */
    reinterpret_cast<void *>(&v_access),             /* +0x14 */
    reinterpret_cast<void *>(&v_returnType),         /* +0x18 */
    reinterpret_cast<void *>(&v_argType),            /* +0x1c */
    reinterpret_cast<void *>(&v_minArgs),            /* +0x20 */
    reinterpret_cast<void *>(&v_maxArgs),            /* +0x24 */
    reinterpret_cast<void *>(&v_true),               /* +0x28 isObjectActive */
    reinterpret_cast<void *>(&v_false),              /* +0x2c hasRange */
    reinterpret_cast<void *>(&v_zero),               /* +0x30 getRange */
    reinterpret_cast<void *>(&v_null),               /* +0x34 getRangeAsString (only with a range) */
    reinterpret_cast<void *>(&v_hasReturnValue),     /* +0x38 */
    reinterpret_cast<void *>(&v_isDynamic),          /* +0x3c */
    reinterpret_cast<void *>(bfaddr::console::baseExecute), /* +0x40 execute: the game's own */
    reinterpret_cast<void *>(&v_true),               /* +0x44 isActive */
    reinterpret_cast<void *>(&v_executeObjectMethod),/* +0x48 */
    reinterpret_cast<void *>(&v_returnValueAsString),/* +0x4c */
    reinterpret_cast<void *>(&v_setArgFromString),   /* +0x50 */
    reinterpret_cast<void *>(&v_false),              /* +0x54 objectHasRange */
    reinterpret_cast<void *>(&v_null),               /* +0x58 getObjectRange */
    reinterpret_cast<void *>(&v_null),               /* +0x5c getObjectRangeAsString */
    reinterpret_cast<void *>(&v_checkObjectRange),   /* +0x60 */
};

/* The game's std::list<ConsoleObject*> (Microsoft): the sentinel node at +4. */
struct ListNode { ListNode *next; ListNode *prev; void *value; };
struct List     { void *alloc; ListNode *head; std::size_t size; };

} // namespace

int install(Command *const *cmds, int count)
{
    static GameObject objs[16];
    static ListNode   sentinel;
    static ListNode   nodes[16];
    static List       list;

    if (count > 16) {
        ::gfprintf(stderr, "[serverconsole] too many commands (%d); raise objs[]\n", count);
        return 0;
    }

    /* Only after the game's own startup code: its console map is built then
     * (the map's head node at singleton +0x10 is set by its constructor). */
    auto *singleton = reinterpret_cast<unsigned char *>(bfaddr::console::mainConsoleObjects);
    if (!*reinterpret_cast<void **>(singleton + 0x10)) {
        ::gfprintf(stderr, "[serverconsole] the game's console is not built yet: commands not registered\n");
        return 0;
    }

    sentinel.next = sentinel.prev = &sentinel;
    sentinel.value = nullptr;
    list.alloc = nullptr;
    list.head  = &sentinel;
    list.size  = 0;

    int added = 0;
    for (int i = 0; i < count; ++i) {
        Command *c = cmds[i];
        if (!c) continue;
        GameObject &o = objs[added];
        o.vtbl = g_vtable;
        /* access is a bit mask on Windows; a caller needs a shared bit, 0 is refused as
         * "Unauthorised method!". 1 = typed console (the game's Admin group), 2 = .con
         * scripts such as ServerSettings.con. */
        o.type = 0; o.access = 3;
        o.objectname = c->object; o.functionname = c->method;
        o.minargcount = c->min_args; o.maxargcount = c->max_args;
        o.argcount = 0;
        for (auto &a : o.args) a = 0;
        o.retdesc = "void";
        for (int k = 0; k < 10; ++k) { o.argdesc[k] = c->arg_desc[k]; o.argtype[k] = -1; }
        o.hasreturnvalue = false; o.isdynamic = true; o.returnbyte = 0;
        o.cmd = c;

        ListNode &n = nodes[added];
        n.value = &o;
        n.prev = sentinel.prev; n.next = &sentinel;
        sentinel.prev->next = &n; sentinel.prev = &n;
        ++list.size;
        ++added;
    }
    if (added == 0) return 0;

    using register_fn = bool (BF_THISCALL *)(void *self, void *list);
    reinterpret_cast<register_fn>(bfaddr::console::registerConsoleObjects)(singleton, &list);
    return added;
}

/* Full access for the server window. The console's key handler (0x55a380) runs a
 * line typed in the server window with "from a script" = 0, so the game checks it
 * with access mask 1 and refuses most commands ("Unauthorised method!", for example
 * game.serverName). .con scripts such as ServerSettings.con run with 1 (mask 7).
 * The byte is the push of that argument in the key handler: 0 = stock, 1 = like
 * a script. Only the server window goes through this handler. */
void set_window_full_access(bool on)
{
    const std::uintptr_t at = bfaddr::console::keyEnterScriptArg;
    auto *p = reinterpret_cast<unsigned char *>(at);
    if (p[0] != 0x6a || (p[1] != 0x00 && p[1] != 0x01)) {
        ::gfprintf(stderr, "[serverconsole] console_window_full_access: unknown code at %#x, not changed\n",
                   static_cast<unsigned>(at));
        return;
    }
    const unsigned char want = on ? 0x01 : 0x00;
    if (p[1] == want) return;
    if (set_prot(at, 2, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        ::gfprintf(stderr, "[serverconsole] console_window_full_access: cannot write the code\n");
        return;
    }
    p[1] = want;
    set_prot(at, 2, PROT_READ | PROT_EXEC);
    ::gprintf("[serverconsole] server window: %s\n",
              on ? "every command allowed (console_window_full_access = true)"
                 : "stock access (console_window_full_access = false)");
}

void reload_conf(const char *path)
{
    std::ifstream f(path);
    if (!f.is_open()) return;
    bool on = true;                     /* default when the key is missing */
    std::string line;
    while (std::getline(f, line)) {
        size_t a = line.find_first_not_of(" \t");
        if (a == std::string::npos || line[a] == '#') continue;
        if (line.compare(a, 26, "console_window_full_access") != 0) continue;
        size_t eq = line.find('=', a);
        if (eq == std::string::npos) continue;
        size_t v = line.find_first_not_of(" \t", eq + 1);
        on = v != std::string::npos && (line.compare(v, 4, "true") == 0 || line[v] == '1');
    }
    set_window_full_access(on);
}

} // namespace console_bridge
