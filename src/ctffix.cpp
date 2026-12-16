/*
 * bf42patch — ROUND WINNER FIXES  (ctffix.cpp): 1. CTF time limit, 2. assault maps (see below)
 *
 * Stock bug (server side): when a Capture The Flag round ends on the TIME LIMIT, the winner is
 * decided by the teams' total score, not by flag captures. Equal captures (a draw) still gives a
 * winner, and a team with fewer captures but more score can win.
 *
 * GameServer::gameStatusPlaying (0x08150df0), time limit reached, game mode not CQ/COOP/OBJECTIVE
 * (that is CTF = 1 and TDM = 3, gs+0x10), at 0x081515a8:
 *     mov eax,[scoreManager 0x0871bb58]; team(1) = sm->vfunc+0x10(1); ebx = team(1)+0x20
 *     team(2) ... cmp ebx, team(2)+0x20  -> winner 1 / 2 / 0 (draw), continue at 0x081515da
 * TeamScore+0x20 is the team score (TDM's own limit check uses it); TeamScore+0x08 is the flag
 * captures (GameServer::handleScore, 0x0814ac90, ends a CTF round when +0x08 reaches the limit
 * gs+0x1c8). So the time-out compare is right for TDM and wrong for CTF.
 *
 * Fix: a 5-byte JMP over that `mov eax,[0x0871bb58]` (A1 58 BB 71 08). In CTF the stub sets
 * ebx = winner by captures (equal = 0, a draw, which the stock code already handles: setWinner(0),
 * setVictoryType(0)) and continues at 0x081515da; any other mode runs the original instruction.
 * Conf: ctf_draw_fix_enabled (default true, read at start).
 */
#include "config.h"

#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace ctffix {
namespace {

constexpr uintptr_t kPatch     = 0x081515a8;   // mov eax, ds:0x871bb58
constexpr uintptr_t kResume    = 0x081515ad;   // next instruction (original path)
constexpr uintptr_t kDecided   = 0x081515da;   // cmp ebx,-1 ; setWinner(ebx) ...
constexpr uintptr_t kScoreMgr  = 0x0871bb58;   // dice::ref2::world::scoreManager
const uint8_t kExpect[5] = { 0xA1, 0x58, 0xBB, 0x71, 0x08 };

// TeamScore of team 1/2: ScoreManager vfunc +0x10 (cdecl, this first).
void *team_score(int team)
{
    void *sm = *(void **)kScoreMgr;
    if (!sm) return nullptr;
    typedef void *(*fn_t)(void *, int);
    return reinterpret_cast<fn_t>((*(void ***)sm)[0x10 / 4])(sm, team);
}

} // namespace

// Called from the stub in CTF only. Returns the winner: 1, 2, or 0 for a draw.
extern "C" __attribute__((used, visibility("hidden"))) int ctffix_winner()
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

// esi = GameServer* here (gameStatusPlaying loaded it from [ebp+8] just before).
extern "C" void ctffix_stub();
asm(".text\n"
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
    "    ret\n");

// ---- 2. Assault maps: the defending team never won on the time limit ------------------------------------
// Map scripts say `game.assaultTeam 2` (Omaha Beach, ...). That console command (ConsoleClass651,
// setArgFromString 0x080994e0) reads its argument with operator>>(istream&, unsigned char&), which stores the
// CHARACTER '2' = 50, not the number 2. GameServer::setAssultTeam (0x08158a70, sic) only accepts 1 or 2 and
// stores 0 for anything else, so gs+0x473 (the attacking team) was always 0. gameStatusPlaying's time-limit
// code (0x08151aa0) gives the round to the DEFENDERS only when gs+0x473 is 1 or 2; with 0 it falls back to
// the ticket comparison. Checked live: Omaha Beach loaded, gs+0x473 = 0.
// Fix: setAssultTeam replaced (it is 8 instructions): '1'/'2' are taken as 1/2, then the stock rule.
constexpr uintptr_t kSetAssault = 0x08158a70;   // GameServer::setAssultTeam(unsigned char), cdecl (this, t)
const uint8_t kExpectAssault[5] = { 0x55, 0x89, 0xE5, 0x8B, 0x55 };

extern "C" __attribute__((used, visibility("hidden"))) void ctffix_set_assault(uint8_t *gs, unsigned int t)
{
    unsigned v = t & 0xff;
    if (v == '1' || v == '2') v -= '0';
    uint8_t team = (v == 1 || v == 2) ? (uint8_t)v : 0;
    if (gs[0x473] != team || team)
        gprintf("[ctffix] assault team = %u (from argument %u)%s\n", team, t & 0xff,
                team ? ": defenders (the other team) win when the time runs out" : "");
    gs[0x473] = team;
}


// ---- 3. Conquest: an EMPTY team lost at once (bots turned off) ------------------------------------------
// gameStatusPlaying, conquest (modes 2/4/5, 0x08151ba7): when a team has no spawn groups (no control points),
// it walks the player list (0x081521a6): a living player (BFPlayer+0x79) of team 1/2 (+0x7c) clears the flag
// "team 1 has nobody alive" [ebp-0x1e3] / "team 2 ..." [ebp-0x1e4]. A set flag drains that team's tickets
// and ends the round. A team with NO players at all (all its bots removed by @bots_off / soft off) counts as
// "nobody alive", so turning the bots off ended the map. Fix: a 5-byte JMP at 0x08151ce2 (test edi,edi;
// jne 0x08151cf8; cmpb [ebp-0x1e4],0 is redone in the stub, then 0x08151ced): a team with no players at all gets its flag
// cleared, then the original instructions run. A team that has players, all dead, still loses (stock).
// Conf: empty_team_no_loss_enabled (default true, read at start).
constexpr uintptr_t kEmptyPatch = 0x08151ce2;
const uint8_t kExpectEmpty[5] = { 0x85, 0xFF, 0x75, 0x12, 0x80 };
constexpr uintptr_t kGetBFPlayer = 0x08052ac0;   // dice::bf::getBFPlayer(IPlayer*)

extern "C" __attribute__((used, visibility("hidden"))) void ctffix_empty_team(uint8_t *ebp)
{
    static int last1 = -1, last2 = -1;
    void **list = *(void ***)(ebp - 0x1ac);          // std::list<IPlayer*>*: [list] = end node
    if (!list) return;
    void **end = (void **)*list;
    int n1 = 0, n2 = 0, guard = 0;
    for (void **node = (void **)*end; node && node != end && guard < 1024; node = (void **)*node, ++guard) {
        void *ip = node[2];                           // node: next, prev, data
        if (!ip) continue;
        uint8_t *bp = reinterpret_cast<uint8_t *(*)(void *)>(kGetBFPlayer)(ip);
        if (!bp) continue;
        int t = *(int *)(bp + 0x7c);
        if (t == 1) ++n1; else if (t == 2) ++n2;
    }
    int e1 = n1 == 0, e2 = n2 == 0;
    if (e1) ebp[-0x1e3] = 0;
    if (e2) ebp[-0x1e4] = 0;
    if (e1 != last1 || e2 != last2) {
        if (e1 || e2)
            gprintf("[ctffix] conquest: team %s has no players at all: not counted as a lost team\n",
                    e1 && e2 ? "1 and 2" : e1 ? "1" : "2");
        last1 = e1; last2 = e2;
    }
}

extern "C" void ctffix_empty_stub();
asm(".text\n"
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
    "    ret\n");

bool write_jmp(uintptr_t at, const void *to, const uint8_t *expect, const char *what)
{
    if (memcmp((void *)at, expect, 5) != 0) {
        gfprintf(stderr, "[ctffix] %s @ 0x%08" PRIxPTR ": unexpected bytes, NOT installed\n", what, at);
        return false;
    }
    long pg = getpagesize();
    if (mprotect((void *)(at & ~(uintptr_t)(pg - 1)), (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        gfprintf(stderr, "[ctffix] %s: mprotect failed, NOT installed\n", what);
        return false;
    }
    uint8_t jmp[5] = { 0xE9 };
    int32_t rel = (int32_t)((uintptr_t)to - (at + 5));
    memcpy(jmp + 1, &rel, 4);
    memcpy((void *)at, jmp, 5);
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
    (void)kResume; (void)kDecided;
    if (!ctf) gprintf("[ctffix] CTF winner fix: off (ctf_draw_fix_enabled = false)\n");
    else if (write_jmp(kPatch, (const void *)ctffix_stub, kExpect, "CTF winner fix"))
        gprintf("[ctffix] CTF winner fix: on (time limit: most flag captures wins, equal = draw)\n");
    if (!assault) gprintf("[ctffix] assault team fix: off (assault_team_fix_enabled = false)\n");
    else if (write_jmp(kSetAssault, (const void *)ctffix_set_assault, kExpectAssault, "assault team fix"))
        gprintf("[ctffix] assault team fix: on (game.assaultTeam 1/2 works: defenders win on the time limit)\n");
    if (!empty) gprintf("[ctffix] empty team fix: off (empty_team_no_loss_enabled = false)\n");
    else if (write_jmp(kEmptyPatch, (const void *)ctffix_empty_stub, kExpectEmpty, "empty team fix"))
        gprintf("[ctffix] empty team fix: on (conquest: a team with no players does not lose; bots off keeps the map)\n");
}

} // namespace ctffix
