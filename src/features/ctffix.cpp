/*
 * bf42patch — ROUND WINNER FIXES  (ctffix.cpp): 1. CTF time limit, 2. assault maps, 3. empty teams
 *
 * Stock bug (server side): when a Capture The Flag round ends on the TIME LIMIT, the winner is
 * decided by the teams' total score, not by flag captures. Equal captures (a draw) still gives a
 * winner, and a team with fewer captures but more score can win.
 *
 * GameServer::gameStatusPlaying (Linux 0x08150df0), time limit reached, game mode not
 * CQ/COOP/OBJECTIVE (that is CTF = 1 and TDM = 3, gs+0x10), at 0x081515a8:
 *     mov eax,[scoreManager 0x0871bb58]; team(1) = sm->vfunc+0x10(1); ebx = team(1)+0x20
 *     team(2) ... cmp ebx, team(2)+0x20  -> winner 1 / 2 / 0 (draw), continue at 0x081515da
 * TeamScore+0x20 is the team score (TDM's own limit check uses it); TeamScore+0x08 is the flag
 * captures (GameServer::handleScore, 0x0814ac90, ends a CTF round when +0x08 reaches the limit
 * gs+0x1c8). So the time-out compare is right for TDM and wrong for CTF.
 *
 * Fix: a JMP over that `mov eax,[0x0871bb58]` (A1 58 BB 71 08). In CTF the stub sets the winner
 * by captures (equal = 0, a draw, which the stock code already handles: setWinner(0),
 * setVictoryType(0)) and continues at 0x081515da; any other mode runs the original instruction.
 * Windows: the same code at 0x47705d, winner in edi (windows/addresses.h, namespace ctffix).
 * Conf: ctf_draw_fix_enabled (default true, read at start).
 */
#include "ctffix.h"
#include "addresses.h"
#include "config.h"
#include "engine.h"   // BF_THISCALL
#include "util.h"     // set_prot

#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#  define CTF_EXTERN extern "C" __attribute__((used))
#else
#  define CTF_EXTERN extern "C" __attribute__((used, visibility("hidden")))
#endif

namespace ctffix {
namespace A = bfaddr::ctffix;
namespace {

// TeamScore of team 1/2: ScoreManager vfunc +0x10 (this first; thiscall on Windows).
void *team_score(int team)
{
    void *sm = *(void **)A::scoreManager;
    if (!sm) return nullptr;
    typedef void *(BF_THISCALL *fn_t)(void *, int);
    return reinterpret_cast<fn_t>((*(void ***)sm)[0x10 / 4])(sm, team);
}

} // namespace

// Called from the stub in CTF only. Returns the winner: 1, 2, or 0 for a draw.
CTF_EXTERN int ctffix_winner()
{
    void *t1 = team_score(1), *t2 = team_score(2);
    if (!t1 || !t2) return 0;
    uint32_t c1 = *(uint32_t *)((uint8_t *)t1 + 0x08), c2 = *(uint32_t *)((uint8_t *)t2 + 0x08);
    int32_t  s1 = *(int32_t *)((uint8_t *)t1 + 0x20),  s2 = *(int32_t *)((uint8_t *)t2 + 0x20);
    int w = c1 > c2 ? 1 : (c2 > c1 ? 2 : 0);
    int stock = s1 > s2 ? 1 : (s2 > s1 ? 2 : 0);
    gprintf("[ctffix] CTF time limit: captures %u - %u, score %d - %d -> %s%s\n", c1, c2, s1, s2,
            w == 0 ? "draw" : (w == 1 ? "team 1 wins" : "team 2 wins"),
            w != stock ? " (stock would have picked by score)" : "");
    return w;
}

// ---- 2. Assault maps: the defending team never won on the time limit ------------------------------------
// Map scripts say `game.assaultTeam 2` (Omaha Beach, ...).
// Linux: that console command (ConsoleClass651, setArgFromString 0x080994e0) reads its argument with
// operator>>(istream&, unsigned char&), which stores the CHARACTER '2' = 50, not the number 2.
// GameServer::setAssultTeam (0x08158a70, sic) only accepts 1 or 2 and stores 0 for anything else, so
// gs+0x473 (the attacking team) was always 0. gameStatusPlaying's time-limit code (0x08151aa0) gives the
// round to the DEFENDERS only when gs+0x473 is 1 or 2; with 0 it falls back to the ticket comparison.
// Checked live: Omaha Beach loaded, gs+0x473 = 0. Fix: setAssultTeam replaced (it is 8 instructions):
// '1'/'2' are taken as 1/2, then the stock rule.
// Windows: the exe has no game.assaultTeam command at all, so gs+0x567 stays 0 (the same result). The patch
// adds the command (serverconsole.cpp); the value is written into the GameServer by tick() (the frame hook),
// since a map's init.con can run before the server pointer is known.

static uint8_t assault_value(unsigned int t)
{
    unsigned v = t & 0xff;
    if (v == '1' || v == '2') v -= '0';
    return (v == 1 || v == 2) ? (uint8_t)v : 0;
}

CTF_EXTERN void ctffix_set_assault(uint8_t *gs, unsigned int t)
{
    uint8_t team = assault_value(t);
    if (gs[A::assaultTeamOff] != team || team)
        gprintf("[ctffix] assault team = %u (from argument %u)%s\n", team, t & 0xff,
                team ? ": defenders (the other team) win when the time runs out" : "");
    gs[A::assaultTeamOff] = team;
}

#ifdef _WIN32
static bool g_assault_cmd = false;    // assault_team_fix_enabled: game.assaultTeam does something
static int  g_assault_pending = -1;   // value from game.assaultTeam, written by tick()

bool set_assault_team(int team)
{
    if (!g_assault_cmd) return false;
    g_assault_pending = (team == 1 || team == 2) ? team : 0;
    return true;
}

int assault_team() { return g_assault_pending < 0 ? 0 : g_assault_pending; }

void tick(void *gs)
{
    if (g_assault_pending < 0 || !gs) return;
    uint8_t *g = static_cast<uint8_t *>(gs);
    if (g[A::assaultTeamOff] != (uint8_t)g_assault_pending)
        ctffix_set_assault(g, (unsigned)g_assault_pending);
}
#else
void tick(void *) {}
#endif

// ---- 3. Conquest: an EMPTY team lost at once (bots turned off) ------------------------------------------
// gameStatusPlaying, conquest (modes 2/4/5, 0x08151ba7): when a team has no spawn groups (no control points),
// it walks the player list (0x081521a6): a living player (BFPlayer+0x79) of team 1/2 (+0x7c) clears the flag
// "team 1 has nobody alive" [ebp-0x1e3] / "team 2 ..." [ebp-0x1e4]. A set flag drains that team's tickets
// and ends the round. A team with NO players at all (all its bots removed by @bots_off / soft off) counts as
// "nobody alive", so turning the bots off ended the map. Fix: a JMP at the end of that walk: a team with no
// players at all gets its flag cleared, then the original instructions run. A team that has players, all
// dead, still loses (stock). Windows: the walk ends at 0x476c1e; flags [esp+0x12] (team 1) and bl (team 2).
// Conf: empty_team_no_loss_enabled (default true, read at start).

/* Count the players of team 1 and 2 in a std::list<IPlayer*>. */
static void count_teams(void *list, int *n1, int *n2)
{
    *n1 = *n2 = 0;
    if (!list) return;
#ifdef _WIN32
    void **head = *(void ***)((uint8_t *)list + 4);    // MSVC: sentinel node at +4
#else
    void **head = *(void ***)list;                      // GCC: [list] = end node
#endif
    if (!head) return;
    int guard = 0;
    for (void **node = (void **)*head; node && node != head && guard < 1024; node = (void **)*node, ++guard) {
        void *ip = node[2];                             // node: next, prev, data
        if (!ip) continue;
#ifdef _WIN32
        uint8_t *bp = static_cast<uint8_t *>(ip);       // IPlayer* is the BFPlayer
#else
        uint8_t *bp = reinterpret_cast<uint8_t *(*)(void *)>(A::getBFPlayer)(ip);
#endif
        if (!bp) continue;
        int t = *(int *)(bp + A::plTeamOff);
        if (t == 1) ++*n1; else if (t == 2) ++*n2;
    }
}

/* Clear the "nobody alive" flags of empty teams; log when that changes. */
static void empty_teams(void *list, uint8_t *flag1, uint8_t *flag2)
{
    static int last1 = -1, last2 = -1;
    int n1, n2;
    count_teams(list, &n1, &n2);
    int e1 = n1 == 0, e2 = n2 == 0;
    if (e1) *flag1 = 0;
    if (e2) *flag2 = 0;
    if (e1 != last1 || e2 != last2) {
        if (e1 || e2)
            gprintf("[ctffix] conquest: team %s has no players at all: not counted as a lost team\n",
                    e1 && e2 ? "1 and 2" : e1 ? "1" : "2");
        last1 = e1; last2 = e2;
    }
}

#ifdef _WIN32
/* regs: the stub's pushal frame (edi esi ebp esp ebx edx ecx eax); the function's esp is regs+32. */
CTF_EXTERN void ctffix_empty_team_w(uint32_t *regs)
{
    uint8_t *esp0 = reinterpret_cast<uint8_t *>(regs) + 32;
    empty_teams(*(void **)(esp0 + 0x14), esp0 + 0x12, reinterpret_cast<uint8_t *>(&regs[4]));  // bl
}

extern "C" uintptr_t ctffix_resume, ctffix_decided, ctffix_empty_back;
uintptr_t ctffix_resume = 0, ctffix_decided = 0, ctffix_empty_back = 0;

extern "C" void ctffix_stub();
extern "C" void ctffix_empty_stub();
asm(".text\n"
    /* 1. at 0x47705d; esi = GameServer */
    ".globl _ctffix_stub\n"
    "_ctffix_stub:\n"
    "    cmpl $1, 0x10(%esi)\n"           // game mode CTF?
    "    jne 1f\n"
    "    call _ctffix_winner\n"
    "    movl %eax, %edi\n"               // winner -> setWinner(edi)
    "    jmp *_ctffix_decided\n"
    "1:  movl 0x749c70, %ecx\n"           // the instruction we replaced
    "    jmp *_ctffix_resume\n"
    /* 3. at 0x476c1e */
    ".globl _ctffix_empty_stub\n"
    "_ctffix_empty_stub:\n"
    "    pushal\n"
    "    pushl %esp\n"
    "    call _ctffix_empty_team_w\n"
    "    addl $4, %esp\n"
    "    popal\n"
    "    movl 0x24(%esp), %eax\n"         // the instructions we replaced
    "    testl %eax, %eax\n"
    "    jmp *_ctffix_empty_back\n");     // jne at 0x476c24 uses these flags
#else
CTF_EXTERN void ctffix_empty_team(uint8_t *ebp)
{
    empty_teams(*(void **)(ebp - 0x1ac), ebp - 0x1e3, ebp - 0x1e4);
}

// esi = GameServer* here (gameStatusPlaying loaded it from [ebp+8] just before).
extern "C" void ctffix_stub();
asm(".pushsection .text\n"
    ".globl ctffix_stub\n"
    "ctffix_stub:\n"
    "    cmpl $1, 0x10(%esi)\n"          // game mode CTF?
    "    jne 1f\n"
    "    call ctffix_winner\n"
    "    movl %eax, %ebx\n"
    "    movl $0x081515da, %eax\n"
    "    jmp *%eax\n"
    "1:  movl 0x0871bb58, %eax\n"        // the instruction we replaced
    "    pushl $0x081515ad\n"
    "    ret\n"
    ".popsection\n");

extern "C" void ctffix_empty_stub();
asm(".pushsection .text\n"
    ".globl ctffix_empty_stub\n"
    "ctffix_empty_stub:\n"
    "    pushal\n"
    "    pushl %ebp\n"
    "    call ctffix_empty_team\n"
    "    addl $4, %esp\n"
    "    popal\n"
    "    testl %edi, %edi\n"              // the instructions we replaced
    "    jne 1f\n"
    "    cmpb $0, -0x1e4(%ebp)\n"         // 0x08151ce6, overwritten by the JMP
    "    pushl $0x08151ced\n"
    "    ret\n"
    "1:  pushl $0x08151cf8\n"
    "    ret\n"
    ".popsection\n");
#endif

/* A JMP to `to` at `at` over `n` bytes (rest NOPs), after checking them. */
static bool write_jmp(uintptr_t at, const void *to, const uint8_t *expect, size_t n, const char *what)
{
    if (memcmp((void *)at, expect, n) != 0) {
        gfprintf(stderr, "[ctffix] %s @ 0x%08" PRIxPTR ": unexpected bytes, NOT installed\n", what, at);
        return false;
    }
    if (set_prot(at, n, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        gfprintf(stderr, "[ctffix] %s: cannot make the code writable, NOT installed\n", what);
        return false;
    }
    uint8_t code[16];
    memset(code, 0x90, sizeof code);
    code[0] = 0xE9;
    int32_t rel = (int32_t)((uintptr_t)to - (at + 5));
    memcpy(code + 1, &rel, 4);
    memcpy((void *)at, code, n);
#ifdef _WIN32
    set_prot(at, n, PROT_READ | PROT_EXEC);
#endif
    return true;
}

void init()
{
    bool ctf = true, assault = true, empty = true;
    if (FILE *f = fopen(g_conf_path_shared, "r")) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char k[64], v[64];
            if (sscanf(line, " %63[^= \t] = %63s", k, v) != 2 || k[0] == '#') continue;
            bool b = !strcmp(v, "true") || !strcmp(v, "1");
            if (!strcmp(k, "ctf_draw_fix_enabled")) ctf = b;
            else if (!strcmp(k, "assault_team_fix_enabled")) assault = b;
            else if (!strcmp(k, "empty_team_no_loss_enabled")) empty = b;
        }
        fclose(f);
    }
#ifdef _WIN32
    ctffix_resume = A::ctfResume; ctffix_decided = A::ctfDecided; ctffix_empty_back = A::emptyBack;
#endif
    if (!ctf) gprintf("[ctffix] CTF winner fix: off (ctf_draw_fix_enabled = false)\n");
    else if (write_jmp(A::ctfSite, (const void *)ctffix_stub, A::kCtfCode, sizeof A::kCtfCode, "CTF winner fix"))
        gprintf("[ctffix] CTF winner fix: on (time limit: most flag captures wins, equal = draw)\n");
    if (!assault) gprintf("[ctffix] assault team fix: off (assault_team_fix_enabled = false)\n");
#ifdef _WIN32
    else {
        g_assault_cmd = true;
        gprintf("[ctffix] assault team fix: on (game.assaultTeam 1/2 added: defenders win on the time limit)\n");
    }
#else
    else if (write_jmp(A::setAssault, (const void *)ctffix_set_assault, A::kSetAssaultCode,
                       sizeof A::kSetAssaultCode, "assault team fix"))
        gprintf("[ctffix] assault team fix: on (game.assaultTeam 1/2 works: defenders win on the time limit)\n");
#endif
    if (!empty) gprintf("[ctffix] empty team fix: off (empty_team_no_loss_enabled = false)\n");
    else if (write_jmp(A::emptySite, (const void *)ctffix_empty_stub, A::kEmptyCode, sizeof A::kEmptyCode,
                       "empty team fix"))
        gprintf("[ctffix] empty team fix: on (conquest: a team with no players does not lose; bots off keeps the map)\n");
}

} // namespace ctffix
