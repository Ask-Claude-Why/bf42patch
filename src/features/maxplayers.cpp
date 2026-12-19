/*
 * bf42patch — MORE THAN 64 PLAYERS  (maxplayers.cpp)
 *
 * Stock: GameServer::setMaxNrOfPlayers (game.serverMaxPlayers) stores
 *     gs+0x1c = (int)(n * factor)          (factor = team percentage, 1.0)
 *     if (gs+0x1c > 64) gs+0x1c = 64       <- the only 64 limit on the server side
 *     NetServer->vfunc+0x4c(gs+0x1c)       = NetServer::setMaxNumberOfConnections (accepts up to 256)
 * gs+0x1c is the "server full" check in GameServer::createPlayer (count gs+0x14 < max). Player ids are 8 bits
 * in every network message (CreatePlayerEvent and the others write them with writeUnsigned(id, 8)), and the
 * player table is a map, so ids up to 255 fit. The ASE (server browser) query lists at most 64 player names;
 * the player count it reports is not limited.
 *
 * Fix: setMaxNrOfPlayers replaced with the same code and a configurable limit:
 *     max_players_limit = 255     (64 = stock; 1..255)
 * game.serverMaxPlayers (serversettings.con or the console) still sets the actual number, unless
 *     max_players = N             (0 = off): the server always uses N, whatever game.serverMaxPlayers asks.
 * bfsmd writes its own game.serverMaxPlayers into serversettings.con when it starts the server and does not
 * keep a value above 64 (it wrote 32 for a 100 in servermanager.con), so behind bfsmd use max_players.
 *
 * Addresses and GameServer offsets: bfaddr::maxplayers (Linux: cdecl, factor at +0x2c4, NetServer at
 * +0x18c; Windows: thiscall, factor at +0x38c, NetServer at +0x1d8).
 */
#include "addresses.h"
#include "config.h"
#include "engine.h"   // BF_THISCALL
#include "hook.h"
#include "util.h"     // set_prot

#include <cstdint>
#include <cstdio>
#include <cstring>

namespace maxplayers {
namespace {

namespace A = bfaddr::maxplayers;
int g_limit = 255;
int g_force = 0;                              // max_players: always use this (0 = off)
bool g_installed = false;

/* Replaces GameServer::setMaxNrOfPlayers (same calling convention as the game's). */
void BF_THISCALL maxplayers_set(uint8_t *gs, int n)
{
    float f = *(float *)(gs + A::factorOffset);
    int asked = g_force > 0 ? g_force : n;
    int v = (int)((float)asked * f);              // stock: truncation
    int was = *(int *)(gs + A::maxOffset);
    if (v > g_limit) v = g_limit;
    *(int *)(gs + A::maxOffset) = v;
    void *net = *(void **)(gs + A::netOffset);
    if (net) {
        typedef void (BF_THISCALL *fn_t)(void *, unsigned);
        reinterpret_cast<fn_t>((*(void ***)net)[A::netSetMaxSlot / 4])(net, (unsigned)v);
    }
    if (v != was)
        gprintf("[maxplayers] max players = %d (game.serverMaxPlayers %d%s, limit %d)\n", v, n,
                g_force > 0 ? ", overridden by max_players" : "", g_limit);
}

} // namespace

void tick(void *gs)
{
    if (!g_installed || !gs) return;
    uint8_t *g = (uint8_t *)gs;
    if (g_force <= 0) {
        uint8_t *setup = *(uint8_t **)A::setupPtr;
        if (!setup) return;
        int asked = *(int *)(setup + A::setupMaxPlayers);
        // Windows: game.serverMaxPlayers only stores Setup's copy; apply a changed value now.
        if (A::applyFromSetup && asked > 0 && *(void **)(g + A::netOffset)) {
            int want = (int)((float)asked * *(float *)(g + A::factorOffset));
            if (want > g_limit) want = g_limit;
            if (*(int *)(g + A::maxOffset) != want) maxplayers_set(g, asked);
        }
        // game.serverMaxPlayers above the limit: the browser copy shows the limit, as the server uses.
        if (asked > g_limit) *(int *)(setup + A::setupMaxPlayers) = g_limit;
        return;
    }
    int want = (int)((float)g_force * *(float *)(g + A::factorOffset));
    if (want > g_limit) want = g_limit;
    if (*(int *)(g + A::maxOffset) != want && *(void **)(g + A::netOffset))
        maxplayers_set(g, *(int *)(g + A::maxOffset));
    // The server-browser reply reports Setup's own copy of game.serverMaxPlayers, not
    // gs+0x1c: keep it the same.
    if (uint8_t *setup = *(uint8_t **)A::setupPtr)
        if (*(int *)(setup + A::setupMaxPlayers) != *(int *)(g + A::maxOffset))
            *(int *)(setup + A::setupMaxPlayers) = *(int *)(g + A::maxOffset);
}

void init()
{
    if (FILE *f = fopen(g_conf_path_shared, "r")) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char k[64]; int v;
            if (sscanf(line, " %63[^= \t] = %d", k, &v) != 2 || k[0] == '#') continue;
            if (!strcmp(k, "max_players_limit")) g_limit = v < 1 ? 1 : (v > 255 ? 255 : v);
            else if (!strcmp(k, "max_players")) g_force = v < 0 ? 0 : (v > 255 ? 255 : v);
        }
        fclose(f);
    }
    if (g_limit == 64 && g_force == 0) { gprintf("[maxplayers] limit 64 (stock)\n"); return; }
    void *unused = nullptr;   /* the original is never called: maxplayers_set does all of it */
    if (!hook::install(A::setMaxNrOfPlayers, reinterpret_cast<const void *>(&maxplayers_set),
                       A::kSetMaxCode, sizeof A::kSetMaxCode, &unused)) {
        gfprintf(stderr, "[maxplayers] unexpected bytes at 0x%08x, NOT installed\n",
                 (unsigned)A::setMaxNrOfPlayers);
        return;
    }
    g_installed = true;
    if (A::consoleClampJump) {
        auto *j = reinterpret_cast<unsigned char *>(A::consoleClampJump);
        if (j[0] == 0x7e && j[1] == 0x05 && set_prot(A::consoleClampJump, 2, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) {
            j[0] = 0xeb;                                   // jle -> jmp: no 64 clamp in game.serverMaxPlayers
            set_prot(A::consoleClampJump, 2, PROT_READ | PROT_EXEC);
        } else {
            gfprintf(stderr, "[maxplayers] game.serverMaxPlayers: unexpected bytes at 0x%08x, still clamps to 64"
                     " (max_players still works)\n", (unsigned)A::consoleClampJump);
        }
    }
    if (g_force > 0)
        gprintf("[maxplayers] max players fixed at %d by max_players (limit %d)\n", g_force, g_limit);
    else
        gprintf("[maxplayers] game.serverMaxPlayers up to %d (stock 64)\n", g_limit);
}

} // namespace maxplayers
