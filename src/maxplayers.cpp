/*
 * bf42patch — MORE THAN 64 PLAYERS  (maxplayers.cpp)
 *
 * Stock: GameServer::setMaxNrOfPlayers (0x08153790; game.serverMaxPlayers) stores
 *     gs+0x1c = (int)(n * gs+0x2c4)        (gs+0x2c4 = team percentage factor, 1.0)
 *     if (gs+0x1c > 64) gs+0x1c = 64       <- the only 64 limit on the server side
 *     netServer(gs+0x18c)->vfunc+0x4c(gs+0x1c)   = NetServer::setMaxNumberOfConnections (accepts up to 256)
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
 */
#include "config.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>

namespace maxplayers {
namespace {

constexpr uintptr_t kSetMax = 0x08153790;   // GameServer::setMaxNrOfPlayers(int), cdecl (this, n)
// push ebp ; mov ebp,esp ; push eax ; push eax
const uint8_t kExpect[5] = { 0x55, 0x89, 0xE5, 0x50, 0x50 };
int g_limit = 255;
int g_force = 0;                              // max_players: always use this (0 = off)

} // namespace

extern "C" __attribute__((used, visibility("hidden"))) void maxplayers_set(uint8_t *gs, int n)
{
    float f = *(float *)(gs + 0x2c4);
    int asked = g_force > 0 ? g_force : n;
    int v = (int)((float)asked * f);              // stock: fistp with truncation
    int was = *(int *)(gs + 0x1c);
    if (v > g_limit) v = g_limit;
    *(int *)(gs + 0x1c) = v;
    void *net = *(void **)(gs + 0x18c);
    if (net) {
        typedef void (*fn_t)(void *, unsigned);
        reinterpret_cast<fn_t>((*(void ***)net)[0x4c / 4])(net, (unsigned)v);
    }
    if (v != was)
        gprintf("[maxplayers] max players = %d (game.serverMaxPlayers %d%s, limit %d)\n", v, n,
                g_force > 0 ? ", overridden by max_players" : "", g_limit);
}

namespace { bool g_installed = false; }

void tick(void *gs)
{
    if (!g_installed || g_force <= 0 || !gs) return;
    uint8_t *g = (uint8_t *)gs;
    int want = (int)((float)g_force * *(float *)(g + 0x2c4));
    if (want > g_limit) want = g_limit;
    if (*(int *)(g + 0x1c) != want && *(void **)(g + 0x18c))
        maxplayers_set(g, *(int *)(g + 0x1c));
    // The server-browser reply (bfInfoCallback, 0x0804eab0) reports Setup's own copy of
    // game.serverMaxPlayers (dice::bf::setup + 0x280), not gs+0x1c: keep it the same.
    if (uint8_t *setup = *(uint8_t **)0x08716b64)
        if (*(int *)(setup + 0x280) != *(int *)(g + 0x1c)) *(int *)(setup + 0x280) = *(int *)(g + 0x1c);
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
    if (memcmp((void *)kSetMax, kExpect, 5) != 0) {
        gfprintf(stderr, "[maxplayers] unexpected bytes at 0x%08x, NOT installed\n", (unsigned)kSetMax);
        return;
    }
    long pg = getpagesize();
    if (mprotect((void *)(kSetMax & ~(uintptr_t)(pg - 1)), (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        gfprintf(stderr, "[maxplayers] mprotect failed, NOT installed\n");
        return;
    }
    uint8_t jmp[5] = { 0xE9 };
    int32_t rel = (int32_t)((uintptr_t)maxplayers_set - (kSetMax + 5));
    memcpy(jmp + 1, &rel, 4);
    memcpy((void *)kSetMax, jmp, 5);
    g_installed = true;
    if (g_force > 0)
        gprintf("[maxplayers] max players fixed at %d by max_players (limit %d)\n", g_force, g_limit);
    else
        gprintf("[maxplayers] game.serverMaxPlayers up to %d (stock 64)\n", g_limit);
}

} // namespace maxplayers
