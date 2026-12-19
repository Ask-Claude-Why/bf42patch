/*
 * bf42patch — game.listPlayers with the client version  (listplayers.cpp)
 *
 * GameServer::listPlayers (0x08157470) builds the reply of the console command game.listPlayers, one line per
 * player:  "Id: 3 - Name is remote ip: 1.2.3.4:14567 hash:<32 hex>"
 * Each remote (human) player's line gets the game version and the BF42 Plus version the client reported at connect
 * (plusver.cpp) appended after the hash:
 *     ... hash:<32 hex> version:1.61+ plus:1.3.4b15     (BF42 Plus client: "+" tag on the version)
 *     ... hash:<32 hex> version:1.61 plus:none          (vanilla client)
 *     ... hash:<32 hex> version:1.61 plus:unknown       (no handshake seen yet)
 * The game version is the server's (BFGameVersionNumber, 1610 = 1.61): NetServer::checkVersion lets only
 * clients with that exact version in, so it is every connected client's version too.
 *
 * bfsmd (and tools like it) parse the line up to the hash: "Id:", " - " name, "is remote", "ip:", then
 * "hash:" and exactly 32 characters after it. Text after the hash is not read, so this is safe for them.
 *
 * The function returns std::string by hidden pointer (`ret 4`).
 *   Linux (cdecl): the stub calls the original through a trampoline, then rewrites the returned string
 *   with the game's own std::string::assign (old COW ABI).
 *   Windows (thiscall): a hook::install hook calls the original, then destroys the returned string and
 *   builds the new one in its place with the game's own std::string functions (BFCPRT.dll, through the
 *   exe's import table), so allocation and freeing match.
 * Conf: listplayers_version_enabled (default true, read at start).
 */
#include "addresses.h"
#include "config.h"
#include "engine.h"   // BF_THISCALL
#include "plusver.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#ifdef _WIN32
#include "hook.h"
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace listplayers {
namespace {

#ifdef _WIN32
constexpr unsigned kGameVersionValue = 1610;   // the exe is checked to be 1.61 at start
#else

constexpr uintptr_t kListPlayers = 0x08157470;   // GameServer::listPlayers(std::string *ret, GameServer *this)
constexpr uintptr_t kStrAssign   = 0x0869e57c;   // std::string::assign(this, const char *, unsigned)
constexpr uintptr_t kGameVersion = 0x086b1580;   // BFGameVersionNumber, 1610 = 1.61
// push ebp ; mov edx,0x87e0cc8  (6 bytes, both position independent)
const uint8_t kExpect[6] = { 0x55, 0xBA, 0xC8, 0x0C, 0x7E, 0x08 };
#endif

/* The reply text with " version:... plus:..." appended to every remote human's line.
 * False when no line changed. */
bool rewrite(const char *s, unsigned len, std::string &out)
{
#ifdef _WIN32
    unsigned gv = kGameVersionValue;
#else
    unsigned gv = *(const unsigned *)kGameVersion;
#endif
    char gvs[16];
    std::snprintf(gvs, sizeof gvs, "%u.%02u", gv / 1000, (gv % 1000) / 10);

    out.clear();
    out.reserve(len + 64 * 40);
    bool changed = false;
    unsigned i = 0;
    while (i < len) {
        unsigned e = i;
        while (e < len && s[e] != '\n') e++;
        std::string line(s + i, e - i);
        // bots are listed as "... is remote  hash: is an AI bot." (no hash): left as they are
        if (line.compare(0, 3, "Id:") == 0 && line.find(" is remote ") != std::string::npos
            && line.find("hash:") != std::string::npos && line.find("is an AI bot") == std::string::npos) {
            int id = (int)std::strtol(line.c_str() + 3, nullptr, 10);
            bool plus = false;
            char ver[32];
            char add[96];
            if (!plusver::client_version(id, &plus, ver, sizeof ver))
                std::snprintf(add, sizeof add, " version:%s plus:unknown", gvs);
            else if (plus)
                std::snprintf(add, sizeof add, " version:%s+ plus:%s", gvs, ver);
            else
                std::snprintf(add, sizeof add, " version:%s plus:none", gvs);
            // log each player's fields once per change (bfsmd polls listPlayers every few seconds)
            static char s_last[256][sizeof add];
            if (id >= 0 && id < 256 && std::strncmp(s_last[id], add, sizeof s_last[id]) != 0) {
                std::snprintf(s_last[id], sizeof s_last[id], "%s", add);
                gprintf("[listplayers] %s%s\n", line.c_str(), add);
            }
            // keep a trailing '\r' (if any) at the end of the line
            if (!line.empty() && line.back() == '\r') line.insert(line.size() - 1, add);
            else line += add;
            changed = true;
        }
        out += line;
        if (e < len) out += '\n';
        i = e + 1;
    }
    return changed;
}

bool read_conf()
{
    bool on = true;
    if (FILE *f = fopen(g_conf_path_shared, "r")) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char k[64], v[64];
            if (sscanf(line, " %63[^= \t] = %63s", k, v) != 2 || k[0] == '#') continue;
            if (!strcmp(k, "listplayers_version_enabled")) on = !strcmp(v, "true") || !strcmp(v, "1");
        }
        fclose(f);
    }
    if (!on) gprintf("[listplayers] version in game.listPlayers: off\n");
    return on;
}

} // namespace

#ifdef _WIN32
namespace {
/* Microsoft std::string: size at +0x14, capacity at +0x18; text inline at +4 while the
 * capacity is below 16, else +4 points to it. */
using list_fn = void *(BF_THISCALL *)(void *self, void *ret);
list_fn g_orig = nullptr;

void *BF_THISCALL hook_list(void *self, void *ret)
{
    void *r = g_orig(self, ret);
    if (!ret) return r;
    auto *b = static_cast<unsigned char *>(ret);
    unsigned len = *reinterpret_cast<unsigned *>(b + 0x14);
    unsigned cap = *reinterpret_cast<unsigned *>(b + 0x18);
    if (len == 0 || len > (1u << 20)) return r;
    const char *s = cap < 16 ? reinterpret_cast<const char *>(b + 4) : *reinterpret_cast<const char **>(b + 4);
    if (!s) return r;
    std::string out;
    if (!rewrite(s, len, out)) return r;
    using dtor_fn = void (BF_THISCALL *)(void *self);
    using ctor_fn = void *(BF_THISCALL *)(void *self, const char *s);
    (*reinterpret_cast<dtor_fn *>(bfaddr::engine::stringDtorImport))(ret);
    (*reinterpret_cast<ctor_fn *>(bfaddr::engine::stringCtorImport))(ret, out.c_str());
    return r;
}
} // namespace

void init()
{
    if (!read_conf()) return;
    void *orig = nullptr;
    if (!hook::install(bfaddr::listplayers::listPlayers, reinterpret_cast<const void *>(&hook_list),
                       bfaddr::listplayers::kListPlayersCode, sizeof bfaddr::listplayers::kListPlayersCode,
                       &orig)) {
        gfprintf(stderr, "[listplayers] unexpected bytes at 0x%08x, NOT installed\n",
                 (unsigned)bfaddr::listplayers::listPlayers);
        return;
    }
    g_orig = reinterpret_cast<list_fn>(orig);
    gprintf("[listplayers] version in game.listPlayers: on (\" version:1.61[+] plus:<ver>|none\" after the hash)\n");
}

#else /* Linux */

// The original's first 6 bytes, then jmp 0x08157476. Called like the original (sret, callee pops it).
extern "C" { __attribute__((used, visibility("hidden"))) uint8_t listplayers_tramp[16]; }

// After the original: append the version fields to every remote player's line.
extern "C" __attribute__((used, visibility("hidden"))) void listplayers_after(char **ret)
{
    if (!ret || !*ret) return;
    const char *s = *ret;
    unsigned len = *(const unsigned *)(s - 12);        // COW rep: length, capacity, refcount, then data
    if (len == 0 || len > (1u << 20)) return;

    std::string out;
    bool changed = rewrite(s, len, out);
    if (!changed) return;
    typedef void *(*assign_t)(char **, const char *, unsigned);
    reinterpret_cast<assign_t>(kStrAssign)(ret, out.data(), (unsigned)out.size());
}

// Entry: [esp+4] = ret (std::string*), [esp+8] = GameServer*.
extern "C" void listplayers_stub();
asm(".pushsection .text\n"
    ".globl listplayers_stub\n"
    "listplayers_stub:\n"
    "    pushl 8(%esp)\n"                 // this
    "    pushl 8(%esp)\n"                 // ret
    "    call listplayers_tramp\n"        // the original pops ret (ret 4)
    "    addl $4, %esp\n"
    "    pushl 4(%esp)\n"
    "    call listplayers_after\n"
    "    addl $4, %esp\n"
    "    movl 4(%esp), %eax\n"            // sret pointer back in eax, as the original
    "    ret $4\n"
    ".popsection\n");

void init()
{
    if (!read_conf()) return;
    if (memcmp((void *)kListPlayers, kExpect, 6) != 0) {
        gfprintf(stderr, "[listplayers] unexpected bytes at 0x%08x, NOT installed\n", (unsigned)kListPlayers);
        return;
    }
    long pg = getpagesize();
    uintptr_t tp = (uintptr_t)listplayers_tramp & ~(uintptr_t)(pg - 1);
    if (mprotect((void *)tp, (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC) != 0 ||
        mprotect((void *)(kListPlayers & ~(uintptr_t)(pg - 1)), (size_t)pg * 2,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        gfprintf(stderr, "[listplayers] mprotect failed, NOT installed\n");
        return;
    }
    memcpy(listplayers_tramp, kExpect, 6);
    listplayers_tramp[6] = 0xE9;
    int32_t back = (int32_t)((kListPlayers + 6) - ((uintptr_t)listplayers_tramp + 11));
    memcpy(listplayers_tramp + 7, &back, 4);

    uint8_t jmp[6] = { 0xE9, 0, 0, 0, 0, 0x90 };
    int32_t fwd = (int32_t)((uintptr_t)listplayers_stub - (kListPlayers + 5));
    memcpy(jmp + 1, &fwd, 4);
    memcpy((void *)kListPlayers, jmp, 6);
    gprintf("[listplayers] version in game.listPlayers: on (\" version:1.61[+] plus:<ver>|none\" after the hash)\n");
}

#endif /* _WIN32 */

} // namespace listplayers
