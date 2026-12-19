/*
 * bf42patch — STABILITY AND SECURITY FIXES  (see stability.h)
 *
 * Fixes for the 1.61 server from the community patch sets (SiMPLE, Team
 * S.W.A.T), by Russ, tuia, henk (Arkyliën) and dierighty, with thanks, and
 * newer length checks on network messages.
 *
 * Two kinds:
 *  - byte fixes: a list of byte changes in the game code (address, the stock
 *    1.61 bytes, the fixed bytes). Applied only when every place still has the
 *    stock bytes; a server binary that already contains it is left as it is;
 *    any other bytes: skipped and logged (another binary).
 *  - checks: a jump from the game code to a small handler in this library
 *    (jmp *[slot], so the distance does not matter). The handler redoes the
 *    replaced instructions with the check added and jumps back. Installed only
 *    when the replaced bytes are the stock bytes.
 *
 * Conf (read at start): stability_fixes_enabled (default true),
 * death_bubble_crew_damage (default true).
 */

#include "stability.h"
#include "config.h"      // g_conf_path_shared, gprintf
#include "util.h"        // set_prot
#include "engine.h"      // BF_THISCALL
#ifdef _WIN32
#include "hook.h"        // hook::install (death bubble)
#endif

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#ifndef _WIN32
#include <sys/mman.h>
#endif
#include <vector>

#ifndef _WIN32
/* ── checks: handlers ────────────────────────────────────────────────────
 * Reached by jmp from the game code: same registers and stack as the
 * replaced instructions had. Each one redoes those instructions with the
 * check added, then jumps back with push/ret. */
#define STAB_HANDLER(name, body)                                            \
    extern "C" void name();                                                 \
    __asm__(".pushsection .text\n.globl " #name "\n.hidden " #name "\n"    \
            ".type " #name ",@function\n" #name ":\n" body ".popsection\n")

/* length byte (8 bit) -> stored in a byte member; replaced: add esp,0xc ; mov al,OFF(ebx) */
#define STAB_LEN8(name, LIM, OFF, RES)                                      \
    STAB_HANDLER(name, "    andl $0xff, %eax\n    cmpl $" #LIM ", %eax\n"   \
        "    jbe 1f\n    movl $" #LIM ", %eax\n1:\n    addl $0xc, %esp\n"   \
        "    movb %al, " #OFF "(%ebx)\n    pushl $" #RES "\n    ret\n")

/* replaced: mov al,OFF(ebx) ; and eax,0xff */
#define STAB_LEN8_AND(name, LIM, OFF, RES)                                  \
    STAB_HANDLER(name, "    andl $0xff, %eax\n    cmpl $" #LIM ", %eax\n"   \
        "    jbe 1f\n    movl $" #LIM ", %eax\n1:\n"                       \
        "    movb %al, " #OFF "(%ebx)\n    pushl $" #RES "\n    ret\n")

/* replaced: mov al,OFF(ebx) ; pop A ; pop B ; push 8 */
#define STAB_LEN8_POPS(name, LIM, OFF, POPS, RES)                           \
    STAB_HANDLER(name, "    andl $0xff, %eax\n    cmpl $" #LIM ", %eax\n"   \
        "    jbe 1f\n    movl $" #LIM ", %eax\n1:\n"                       \
        "    movb %al, " #OFF "(%ebx)\n" POPS "    pushl $0x8\n"            \
        "    pushl $" #RES "\n    ret\n")

/* replaced: add esp,0xc ; mov OFF(ebx),eax (32-bit member) */
#define STAB_LEN32(name, LIM, OFF, RES)                                     \
    STAB_HANDLER(name, "    cmpl $" #LIM ", %eax\n    jbe 1f\n"             \
        "    movl $" #LIM ", %eax\n1:\n    addl $0xc, %esp\n"              \
        "    movl %eax, " #OFF "(%ebx)\n    pushl $" #RES "\n    ret\n")

/* Packet queue: length at most 2048 bytes. replaced: and eax,0xffff ; mov -0x10(ebp),eax */
STAB_HANDLER(stab_recv_length,
    "    andl $0xffff, %eax\n    cmpl $0x800, %eax\n    jbe 1f\n"
    "    movl $0x800, %eax\n1:\n    movl %eax, -0x10(%ebp)\n"
    "    pushl $0x843c15f\n    ret\n");
/* Player name: at most 32 bytes. */
STAB_LEN32(stab_name_length, 0x20, 0x2d, 0x811fb3b);
/* PB fragment: at most 128 bytes. replaced: add esp,0xc ; mov 0x13(esi),ax */
STAB_HANDLER(stab_pb_length,
    "    andl $0xffff, %eax\n    cmpl $0x80, %eax\n    jbe 1f\n"
    "    movl $0x80, %eax\n1:\n    addl $0xc, %esp\n    movw %ax, 0x13(%esi)\n"
    "    pushl $0x81211d5\n    ret\n");
/* PB fragments joined: copy at most the size in 0x11(ebx). replaced: and edx,0xffff */
STAB_HANDLER(stab_pb_copy_length,
    "    movzwl %dx, %edx\n    cmpw 0x11(%ebx), %dx\n    cmovaw 0x11(%ebx), %dx\n"
    "    andl $0xffff, %edx\n    pushl $0x8147186\n    ret\n");
/* Checksum event: 64 and 32 bytes. */
STAB_LEN8(stab_checksum_length,   0x40, 0x4c, 0x811c51b);
STAB_LEN8(stab_checksum_length_2, 0x20, 0x6d, 0x811c53b);
/* Map event: 64 bytes, 31 + end zero. */
STAB_LEN8_POPS(stab_map_length,   0x40, 0x0d, "    popl %eax\n    popl %edx\n", 0x811ebb8);
STAB_LEN8_POPS(stab_map_length_2, 0x1f, 0x0e, "    popl %ecx\n    popl %eax\n", 0x811ebc5);
/* Game status event: 31 + end zero. */
STAB_LEN8_AND(stab_status_length, 0x1f, 0x12, 0x811db5e);
/* Challenge event: 16 bytes (the length member follows). */
STAB_LEN8(stab_challenge_length, 0x10, 0x26, 0x811f165);
/* Welcome message event: 64 bytes. */
STAB_LEN32(stab_welcome_length, 0x40, 0x50, 0x811f94b);
/* Server info event: three fields of 16 bytes. */
STAB_LEN8(stab_serverinfo_length,       0x10, 0x1c, 0x81207db);
STAB_LEN8(stab_serverinfo_length_2,     0x10, 0x2d, 0x8120808);
STAB_LEN8_AND(stab_serverinfo_length_3, 0x10, 0x3e, 0x812083a);
/* Server info event 2: 32 bytes. */
STAB_LEN8(stab_serverinfo2_length, 0x20, 0x2c, 0x8120ceb);
/* Download event: refused (returns false). Replaces the function entry. */
STAB_HANDLER(stab_download_event, "    xorl %eax, %eax\n    ret\n");
/* Weapon stow: skip the call on the parent object, go on with the time stamp. */
STAB_HANDLER(stab_weapon_stow, "    pushl $0x8293e20\n    ret\n");

#else  /* _WIN32: BF1942_w32ded.exe 1.61 */

/* Same idea on Windows (COFF: C names get a leading underscore). */
#define STAB_HANDLER(name, body)                                            \
    extern "C" void name();                                                 \
    __asm__(".text\n.globl _" #name "\n_" #name ":\n" body)

/* replaced: mov OFF(REG),eax ; shl eax,3 (32-bit length member) */
#define STABW_LEN32(name, LIM, OFF, REG, RES)                               \
    STAB_HANDLER(name, "    cmpl $" #LIM ", %eax\n    jbe 1f\n"             \
        "    movl $" #LIM ", %eax\n1:\n    movl %eax, " #OFF "(" REG ")\n"   \
        "    shll $3, %eax\n    pushl $" #RES "\n    ret\n")
/* replaced: movzx ecx,al ; shl ecx,3 (the byte member is stored from al later) */
#define STABW_LEN8_ECX(name, LIM, RES)                                      \
    STAB_HANDLER(name, "    movzbl %al, %ecx\n    cmpl $" #LIM ", %ecx\n"   \
        "    jbe 1f\n    movl $" #LIM ", %ecx\n1:\n    movl %ecx, %eax\n"    \
        "    shll $3, %ecx\n    pushl $" #RES "\n    ret\n")
/* replaced: mov OFF(esi),al ; movzx eax,al */
#define STABW_LEN8_STORE(name, LIM, OFF, RES)                               \
    STAB_HANDLER(name, "    movzbl %al, %eax\n    cmpl $" #LIM ", %eax\n"   \
        "    jbe 1f\n    movl $" #LIM ", %eax\n1:\n"                       \
        "    movb %al, " #OFF "(%esi)\n    pushl $" #RES "\n    ret\n")

/* Player name: 32 bytes. Welcome message: 64 bytes. */
STABW_LEN32(stab_name_length,    0x20, 0x2d, "%edi", 0x46b017);
STABW_LEN32(stab_welcome_length, 0x40, 0x50, "%edi", 0x46af47);
/* Game status: 31 + end zero. Challenge: 16 bytes. */
STABW_LEN8_ECX(stab_status_length,    0x1f, 0x46a0ca);
STABW_LEN8_ECX(stab_challenge_length, 0x10, 0x46aae1);
/* Server info: three fields of 16 bytes. Server info 2: 32 bytes. */
STABW_LEN8_STORE(stab_serverinfo_length,   0x10, 0x1c, 0x46b278);
STABW_LEN8_STORE(stab_serverinfo_length_2, 0x10, 0x2d, 0x46b2a0);
STABW_LEN8_STORE(stab_serverinfo_length_3, 0x10, 0x3e, 0x46b2c6);
STABW_LEN8_STORE(stab_serverinfo2_length,  0x20, 0x2c, 0x46b437);
/* PB fragment: 128 bytes. replaced: mov 0x13(edi),ax ; movzx eax,ax */
STAB_HANDLER(stab_pb_length,
    "    movzwl %ax, %eax\n    cmpl $0x80, %eax\n    jbe 1f\n"
    "    movl $0x80, %eax\n1:\n    movw %ax, 0x13(%edi)\n"
    "    pushl $0x46b7c7\n    ret\n");
/* Map event: 64 bytes, 31 + end zero. replaced: mov 0xf(esi),al ; movzx eax,byte 0xd(esi) */
STAB_HANDLER(stab_map_length,
    "    movb %al, 0xf(%esi)\n"
    "    cmpb $0x40, 0xd(%esi)\n    jbe 1f\n    movb $0x40, 0xd(%esi)\n1:\n"
    "    cmpb $0x1f, 0xe(%esi)\n    jbe 2f\n    movb $0x1f, 0xe(%esi)\n2:\n"
    "    movzbl 0xd(%esi), %eax\n    pushl $0x46a9ab\n    ret\n");
/* Packet queue: length at most 2048 bytes. replaced: movzx edx,cx ; mov ecx,[esp+0x14] */
STAB_HANDLER(stab_recv_length,
    "    movzwl %cx, %edx\n    cmpl $0x800, %edx\n    jbe 1f\n"
    "    movl $0x800, %edx\n1:\n    movl 0x14(%esp), %ecx\n"
    "    pushl $0x5b35cc\n    ret\n");
/* PB fragments: the first one copies at most the announced total (0x11).
 * replaced: movzx ecx,word 0x13(ebp) ; mov edi,eax */
STAB_HANDLER(stab_pb_copy_length,
    "    movzwl 0x13(%ebp), %ecx\n    movzwl 0x11(%ebp), %edi\n"
    "    cmpl %edi, %ecx\n    jbe 1f\n    movl %edi, %ecx\n1:\n"
    "    movl %eax, %edi\n    pushl $0x479a9a\n    ret\n");
/* Radio message: check the player before the AI radio uses it.
 * replaced: mov eax,[AIRadio] ; test eax,eax ; je end */
STAB_HANDLER(stab_radio_player,
    "    testl %ebx, %ebx\n    jz 1f\n    movl 0x791328, %eax\n"
    "    testl %eax, %eax\n    jz 1f\n    pushl $0x456787\n    ret\n"
    "1:\n    pushl $0x4567c3\n    ret\n");
/* Ghost removal: also clear the network descriptor.
 * replaced: mov eax,[eax+0x10] ; mov ecx,[priority constant] */
STAB_HANDLER(stab_ghost_remove,
    "    movl 0x10(%eax), %eax\n    movl $0, 0x40(%eax)\n"
    "    movl 0x6e73d4, %ecx\n    pushl $0x45db3f\n    ret\n");
/* Player actions: skip while the connection has no player.
 * replaced: test eax,eax ; mov ecx,[edi+0x70] ; mov edx,[edi+0x68] */
STAB_HANDLER(stab_action_player,
    "    movl 0x70(%edi), %ecx\n    testl %ecx, %ecx\n    jz 1f\n"
    "    movl 0x68(%edi), %edx\n    testl %eax, %eax\n    pushl $0x47c639\n    ret\n"
    "1:\n    xorb %al, %al\n    popl %edi\n    ret $4\n");
/* Soldier update: check the kit item before use.
 * replaced: mov ebx,eax ; mov eax,[IID_IItemObject] ; mov edx,[ebx] */
STAB_HANDLER(stab_soldier_kit,
    "    movl %eax, %ebx\n    xorl %esi, %esi\n    testl %ebx, %ebx\n    jz 1f\n"
    "    movl 0x6ea3e8, %eax\n    movl (%ebx), %edx\n    pushl $0x4bfe2e\n    ret\n"
    "1:\n    pushl $0x4bfe3c\n    ret\n");

/* Firearms message 21: forget the fire callbacks (they may point to objects
 * that are gone) before the bundle handles it. The vector is at +0x244
 * (first +0x248, last +0x24c): emptied, its memory kept.
 * replaced: mov eax,[esp+0x14] (message) ; push ebp ; push eax */
STAB_HANDLER(stab_fire_callback,
    "    movl 0x14(%esp), %eax\n    cmpl $0x15, %eax\n    jne 1f\n"
    "    movl 0x248(%esi), %ecx\n    movl %ecx, 0x24c(%esi)\n1:\n"
    "    pushl %ebp\n    pushl %eax\n    pushl $0x508eb6\n    ret\n");

/* Game event cases (create player, set player name, set team): the switch's
 * jump table slot points here. stab_case(which, gs, connection id, event)
 * returns where to go on: the stock case or the default (ignore). */
extern "C" uintptr_t stab_case(int which, void *gs, int id, unsigned char *ev);
#define STABW_CASE(name, WHICH)                                             \
    STAB_HANDLER(name, "    pushal\n    pushl %edi\n    pushl %ebx\n"       \
        "    pushl %esi\n    pushl $" #WHICH "\n    call _stab_case\n"      \
        "    addl $16, %esp\n    movl %eax, 28(%esp)\n    popal\n"         \
        "    jmp *%eax\n")
STABW_CASE(stab_case_create, 0);
STABW_CASE(stab_case_name, 1);
STABW_CASE(stab_case_team, 2);

#endif

namespace stability {

namespace {

struct Check {
    const char *name;
    std::uintptr_t site;
    const char *stock;          /* the replaced bytes (at least 6) */
    void (*handler)();
    void *slot;                 /* jmp *[&slot] reads the handler address from here */
};

#ifndef _WIN32
Check kChecks[] = {
    { "recv_length",           0x0843c157, "25ffff00008945f0",   stab_recv_length,           nullptr },
    { "name_length",           0x0811fb35, "83c40c89432d",       stab_name_length,           nullptr },
    { "pb_length",             0x081211ce, "83c40c66894613",     stab_pb_length,             nullptr },
    { "pb_copy_length",        0x08147180, "81e2ffff0000",       stab_pb_copy_length,        nullptr },
    { "checksum_length",       0x0811c515, "83c40c88434c",       stab_checksum_length,       nullptr },
    { "checksum_length_2",     0x0811c535, "83c40c88436d",       stab_checksum_length_2,     nullptr },
    { "map_length",            0x0811ebb1, "88430d585a6a08",     stab_map_length,            nullptr },
    { "map_length_2",          0x0811ebbe, "88430e59586a08",     stab_map_length_2,          nullptr },
    { "status_length",         0x0811db56, "88431225ff000000",   stab_status_length,         nullptr },
    { "challenge_length",      0x0811f15f, "83c40c884326",       stab_challenge_length,      nullptr },
    { "welcome_length",        0x0811f945, "83c40c894350",       stab_welcome_length,        nullptr },
    { "serverinfo_length",     0x081207d5, "83c40c88431c",       stab_serverinfo_length,     nullptr },
    { "serverinfo_length_2",   0x08120802, "83c40c88432d",       stab_serverinfo_length_2,   nullptr },
    { "serverinfo_length_3",   0x08120832, "88433e25ff000000",   stab_serverinfo_length_3,   nullptr },
    { "serverinfo2_length",    0x08120ce5, "83c40c88432c",       stab_serverinfo2_length,    nullptr },
    { "download_event",        0x08116d70, "5589e5565383ec0c",   stab_download_event,        nullptr },
    { "weapon_stow",           0x08293e35, "8b0252ff5018",       stab_weapon_stow,           nullptr },
};
#else
Check kChecks[] = {
    { "name_length",           0x0046b011, "89472dc1e003",       stab_name_length,           nullptr },
    { "welcome_length",        0x0046af41, "894750c1e003",       stab_welcome_length,        nullptr },
    { "status_length",         0x0046a0c4, "0fb6c8c1e103",       stab_status_length,         nullptr },
    { "challenge_length",      0x0046aadb, "0fb6c8c1e103",       stab_challenge_length,      nullptr },
    { "serverinfo_length",     0x0046b272, "88461c0fb6c0",       stab_serverinfo_length,     nullptr },
    { "serverinfo_length_2",   0x0046b29a, "88462d0fb6c0",       stab_serverinfo_length_2,   nullptr },
    { "serverinfo_length_3",   0x0046b2c0, "88463e0fb6c0",       stab_serverinfo_length_3,   nullptr },
    { "serverinfo2_length",    0x0046b431, "88462c0fb6c0",       stab_serverinfo2_length,    nullptr },
    { "pb_length",             0x0046b7c0, "668947130fb7c0",     stab_pb_length,             nullptr },
    { "map_length",            0x0046a9a4, "88460f0fb6460d",     stab_map_length,            nullptr },
    { "recv_length",           0x005b35c5, "0fb7d18b4c2414",     stab_recv_length,           nullptr },
    { "pb_copy_length",        0x00479a94, "0fb74d138bf8",       stab_pb_copy_length,        nullptr },
    { "radio_player",          0x0045677e, "a12813790085c0743c", stab_radio_player,          nullptr },
    { "ghost_remove",          0x0045db36, "8b40108b0dd4736e00", stab_ghost_remove,          nullptr },
    { "action_player",         0x0047c631, "85c08b4f708b5768",   stab_action_player,         nullptr },
    { "soldier_kit",           0x004bfe25, "8bd8a1e8a36e008b13", stab_soldier_kit,           nullptr },
    { "fire_callback",         0x00508eb0, "8b4424145550",       stab_fire_callback,         nullptr },
};
#endif

struct Hunk { std::uintptr_t addr; const char *stock; const char *fixed; };
struct Fix  { const char *name; const Hunk *hunks; std::size_t n; };

#ifndef _WIN32

/* Server query: leave out player keyhashes. */
const Hunk k_query_keyhash[] = {
        { 0x0804d5e0, "0f85b0000000",
                      "909090909090" },
};

/* Radio message: check the player before use. */
const Hunk k_radio_player[] = {
        { 0x0813a223, "85",
                      "95" },
        { 0x0813a228, "8b9590feffff",
                      "85d274469090" },
};

/* Ghost removal: also clear the network descriptor. */
const Hunk k_ghost_remove[] = {
        { 0x08143d30, "5589e58b450cc7400403000000c7404800401c465d",
                      "8b44240831c9894840b103894804c7404800401c46" },
};

/* Object update: destroy objects before their messages. */
const Hunk k_object_messages[] = {
        { 0x0819be7b, "e8706000008b06893424ff5060",
                      "8b06ff5060893424e868600000" },
};

/* Address conversion: keep network byte order. */
const Hunk k_address_order[] = {
        { 0x0813abeb, "c8508b45cc508b45d0508b45d4",
                      "d4508b45d0508b45cc508b45c8" },
        { 0x081576f7, "b8508b45bc508b45c0508b45c4",
                      "c4508b45c0508b45bc508b45b8" },
        { 0x0843f561, "66c1cb08c1cb1066c1cb08e917feffff",
                      "e922feffff9090909090909090909090" },
        { 0x0843f5f3, "668b45ba66c1c80825ffff00008d75c8500fb6c2500fb6c6c1ea10500fb6c2c1ea085052",
                      "8b45ba25ffff000066c1c8085031c0c1ca1088f05088d050c1ca1088f05088d0508d75c8" },
};

/* Player names: control characters to spaces, trim spaces, at least 2 characters. */
const Hunk k_player_name[] = {
        { 0x08135d41, "8b108955b88b50048955bc8b4008",
                      "8945b88d430f50e8e34e21005890" },
        { 0x08135d6e, "8d",
                      "8b" },
        { 0x08136606, "0c8b008db558feffff53ff50488b4d1083c40c8841318d8588feffff5089c883c00c50",
                      "048db558feffff8b43588b4d108841318d8588feffff5089c883c00c50e80846210090" },
        { 0x0834ac33, "57565383ec6c8b750c8b068b008945943b060f84c50000008b45088d7804b8c80c7e08f08300016a028d55d88b45945283c0085057c745d8cc0c7e08e86c4500005a598d4dd88945c88d45cc5150e8462835008b55108b02c70424100000008945a8e8bef8340089c383c41083f8f874188b45c88d4dcc89430850508d430c5150e81328350083c4108b45a889038b45a88b40048943048b45a88b400489188b45a8895804895db88b45cc83cbff89d98d50f4f00fc148fc85c97e428b55d889d88d4af4f00fc142fc85c07e208b45948b008945943b060f8541ffffff8d65f4b8010000005b5e5f5dc38d76008d559853535251e8705c350083c410ebcf50508d45985052e85f5c350083c410ebad8db426000000008dbc27000000005589e557565383ec3c8b5d0c8b038b008945c43b03744d8b4508be010000008d7804f00135c80c7e086a028d55d88b45c45283c0085057c745d8cc0c7e08e84d44000083c8ff8b55d883c4108d4af4f00fc142fc85c07e198b45c48b008945c43b0375be8d65f4b8010000005b5e5f5dc350508d45c85051e8cf",
                      "83ec20c745f802000000c745fc020000008b450883c01fc60000c745e800000000eb2d8b55e88b450801d00fb6003c1f760f8b55e88b450801d00fb6003c7f750b8b55e88b450801d0c600208345e8018b55e88b450801d00fb60084c075c4c745e800000000eb048345e8018b55e88b450801d00fb6003c2074edc745ec00000000c745f000000000c745f400000000eb618b55e88b450801d00fb6003c2075068345f001eb07c745f0000000008b45f03b45f87f398b55e88b450801d00fb6003c2074098b45ec83c0018945f48b45e83b45ec74158b55e88b450801d08b4dec8b550801ca0fb60088028345ec018345e8018b55e88b450801d00fb60084c075908b45e83b45ec75088b45f43b45e8740b8b55f48b450801d0c60000837df40074088b45f43b45fc7d698b4508c600428b450883c001c600468b450883c002c600508b450883c003c6006c8b450883c004c600618b450883c005c600798b450883c006c600658b450883c007c600728b450883c008c600008b450883c009c600008b450883c00ac600008b450883c00bc6000090c9c3" },
};

/* Negative heal on a vehicle: damage the crew instead (death_bubble_crew_damage). */
const Hunk k_death_bubble[] = {
        { 0x081727a0, "5589e55383ec148b5d0880bb2a01000000750980bb100100000174498b0df81c6b085050a118d970088b105150ff520883c41085c0742e",
                      "59585ad1e2730f740dd1ea8b4034525051e9ba641a00d1ea5250515589e55383ec1489c380bb2a01000000750980bb1001000001742f90" },
};

/* Firearms message: check the target before use. */
const Hunk k_fire_callback[] = {
        { 0x08289825, "87dcf1ff",
                      "17070c00" },
        { 0x08349f40, "5531d289e550508b4d0c8d41ff83f80b760689ec89d05dc38b45088b55108d84887401000051515250e892443500ba0100000083c410ebda",
                      "8b44240883f81575288b44240405180200008b48088b1029d1c1e902505152e89c68f4ff58585831c98908894804894808e93ad5e5ff9090" },
};

/* Save list entry: initialise all fields. */
const Hunk k_savelist_init[] = {
        { 0x08142fb6, "c70000000000c7400400000000c7400cffffffff",
                      "31d289108950044a89500c895010909090909090" },
};

/* Soldier update: check the kit item before use. */
const Hunk k_soldier_kit[] = {
        { 0x082723e5, "5331ff538b8ab80300008b025152ff90ec0000005989c358",
                      "31ff8b8ab80300008b025152ff90ec00000089c385c07416" },
};

/* Team change: only team 0, 1 or 2. */
const Hunk k_team_range[] = {
        { 0x08136d47, "c08a460d8b1f50508b852cfdffff50e8f5f2fdff595e5057ff9344010000e9aef2ffff",
                      "c98a4e0d8b1f51515e505783fe027706ff9344010000e9b6f2ffff9090909090909090" },
};

/* Receive queue: drop an empty data packet. */
const Hunk k_recv_empty[] = {
        { 0x0843c150, "b8",
                      "bb" },
        { 0x0843c156, "c3",
                      "3e" },
};

/* Create player: once per connection. */
const Hunk k_create_once[] = {
        { 0x08135d17, "b8000000008b5d108945c88945cc8945d08d7598505031c0",
                      "8b430483f80175eb31c08945c88945cc8945d08d75985050" },
};

/* Kit change event from a client: ignored. */
const Hunk k_kit_event[] = {
        { 0x086c0454, "8070",
                      "2060" },
};

/* Debug event from a client: ignored. */
const Hunk k_debug_event[] = {
        { 0x086c0368, "9064",
                      "2060" },
};

/* Player actions: skip while the connection has no player. */
const Hunk k_action_player[] = {
        { 0x0814847e, "85d274338b4d0885d28b4170",
                      "8b4d088b417085c0742d85d2" },
};

/* Game events: check the event id range. */
const Hunk k_event_id[] = {
        { 0x0812e2f1, "31c989e5ba01000000575653bb4000000081ec4c0100008b7d0c8b751089f64189d0d3e04839c377f650505157e8edbc2a00890424e875dbfeff89c283c41085c0740d83ec0c8b0052ff1083c41089068b0631d285c0750a8d65f489d05b5e5f5dc353538b00578b0e51ff501483c41084c00f95c031d288c2ebdd",
                      "565389e58b5c24146a0753e80fbd2a0089ec50e897dbfeff89ec85c0741a508b00ff1089ec85c0740f8b742418890653508b00ff501489ec5b5e5dc3909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090909090" },
};

/* Download manager packets: refused. */
const Hunk k_download[] = {
        { 0x081380a8, "ff5014",
                      "31c090" },
};

/* Map list: skip an entry without a mod name. */
const Hunk k_maplist_entry[] = {
        { 0x080618f0, "5589e5565381ec440100008d85e8feffff8db5f8feffff8d9dd8",
                      "508b0085c058740a508b420450e9bc2a0d0083c404e9ca2a0d00" },
        { 0x081343b9, "508b420450",
                      "e932d5f2ff" },
};

const Fix kFixes[] = {
    { "query_keyhash", k_query_keyhash, sizeof k_query_keyhash / sizeof k_query_keyhash[0] },
    { "radio_player", k_radio_player, sizeof k_radio_player / sizeof k_radio_player[0] },
    { "ghost_remove", k_ghost_remove, sizeof k_ghost_remove / sizeof k_ghost_remove[0] },
    { "object_messages", k_object_messages, sizeof k_object_messages / sizeof k_object_messages[0] },
    { "address_order", k_address_order, sizeof k_address_order / sizeof k_address_order[0] },
    { "player_name", k_player_name, sizeof k_player_name / sizeof k_player_name[0] },
    { "death_bubble", k_death_bubble, sizeof k_death_bubble / sizeof k_death_bubble[0] },
    { "fire_callback", k_fire_callback, sizeof k_fire_callback / sizeof k_fire_callback[0] },
    { "savelist_init", k_savelist_init, sizeof k_savelist_init / sizeof k_savelist_init[0] },
    { "soldier_kit", k_soldier_kit, sizeof k_soldier_kit / sizeof k_soldier_kit[0] },
    { "team_range", k_team_range, sizeof k_team_range / sizeof k_team_range[0] },
    { "recv_empty", k_recv_empty, sizeof k_recv_empty / sizeof k_recv_empty[0] },
    { "create_once", k_create_once, sizeof k_create_once / sizeof k_create_once[0] },
    { "kit_event", k_kit_event, sizeof k_kit_event / sizeof k_kit_event[0] },
    { "debug_event", k_debug_event, sizeof k_debug_event / sizeof k_debug_event[0] },
    { "action_player", k_action_player, sizeof k_action_player / sizeof k_action_player[0] },
    { "event_id", k_event_id, sizeof k_event_id / sizeof k_event_id[0] },
    { "download", k_download, sizeof k_download / sizeof k_download[0] },
    { "maplist_entry", k_maplist_entry, sizeof k_maplist_entry / sizeof k_maplist_entry[0] },
};
#else  /* _WIN32 */

/* Server query: leave out player keyhashes. */
const Hunk k_query_keyhash[] = {
        { 0x00401639, "7424", "eb24" },
};
/* Receive queue: drop an empty data packet (instead of returning it again and again). */
const Hunk k_recv_empty[] = {
        { 0x005b360f, "5eb8090000005b", "bb09000000ebe9" },
};
/* Download event: refused (returns false). */
const Hunk k_download_event[] = {
        { 0x0047ca60, "568b742408", "32c0c20400" },
};
/* Game events: an unknown event id is an error (the stock code then used its own bit stream as the event). */
const Hunk k_event_id[] = {
        { 0x00478e64, "8b7c2428", "31ff9090" },
};
/* Kit change and debug events from a client: ignored (the switch's default case). */
const Hunk k_kit_event[] = {
        { 0x0045b23c, "12", "13" },
};
const Hunk k_debug_event[] = {
        { 0x0045b201, "01", "13" },
};
/* Object update: destroy objects before their messages. */
const Hunk k_object_messages[] = {
        { 0x004c94d6, "8bcfe8b3f3ffff8b178bcfff5260",
                      "8b178bcfff52608bcfe8acf3ffff" },
};
/* Save list entry: initialise all fields. */
const Hunk k_savelist_init[] = {
        { 0x0045eed3, "c70000000000c740040000000089780c",
                      "8320008360040089780c897810909090" },
};
/* Download manager packets: refused. */
const Hunk k_download[] = {
        { 0x0045b436, "518bcdff5014", "31c090909090" },
};

const Fix kFixes[] = {
    { "query_keyhash", k_query_keyhash, sizeof k_query_keyhash / sizeof k_query_keyhash[0] },
    { "recv_empty", k_recv_empty, sizeof k_recv_empty / sizeof k_recv_empty[0] },
    { "download_event", k_download_event, sizeof k_download_event / sizeof k_download_event[0] },
    { "event_id", k_event_id, sizeof k_event_id / sizeof k_event_id[0] },
    { "kit_event", k_kit_event, sizeof k_kit_event / sizeof k_kit_event[0] },
    { "debug_event", k_debug_event, sizeof k_debug_event / sizeof k_debug_event[0] },
    { "object_messages", k_object_messages, sizeof k_object_messages / sizeof k_object_messages[0] },
    { "savelist_init", k_savelist_init, sizeof k_savelist_init / sizeof k_savelist_init[0] },
    { "download", k_download, sizeof k_download / sizeof k_download[0] },
};

/* Game event cases: jump table slots of GameServer::handleGameEventManagerEvent. */
struct Slot { const char *name; std::uintptr_t addr; std::uint32_t stock; void (*handler)(); };
const Slot kSlots[] = {
    { "create_once", 0x0045b1b8, 0x0045a51f, stab_case_create },   /* CreatePlayerEvent (8)     */
    { "player_name", 0x0045b1bc, 0x0045af46, stab_case_name },     /* SetPlayerNameEvent (13)   */
    { "team_range",  0x0045b1ec, 0x0045aacf, stab_case_team },     /* SetTeamEvent (57)         */
};
constexpr std::uintptr_t kCaseDefault = 0x0045b191;
std::uintptr_t g_case_orig[3];
#endif

std::vector<std::uint8_t> unhex(const char *s)
{
    std::vector<std::uint8_t> v;
    for (; s[0] && s[1]; s += 2) {
        auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
        v.push_back(static_cast<std::uint8_t>(nib(s[0]) << 4 | nib(s[1])));
    }
    return v;
}

bool conf_bool(const char *key, bool def)
{
    bool v = def;
    if (FILE *f = std::fopen(g_conf_path_shared, "r")) {
        char line[512];
        while (std::fgets(line, sizeof line, f)) {
            char k[64], val[64];
            if (std::sscanf(line, " %63[^= \t] = %63s", k, val) != 2 || k[0] == '#') continue;
            if (!std::strcmp(k, key)) v = !std::strcmp(val, "true") || !std::strcmp(val, "1");
        }
        std::fclose(f);
    }
    return v;
}

enum class State { Stock, Fixed, Other };

State state_of(const Fix &fx)
{
    bool all_stock = true, all_fixed = true;
    for (std::size_t i = 0; i < fx.n; ++i) {
        const Hunk &h = fx.hunks[i];
        auto s = unhex(h.stock), n = unhex(h.fixed);
        const void *at = reinterpret_cast<const void *>(h.addr);
        if (std::memcmp(at, s.data(), s.size()) != 0) all_stock = false;
        if (std::memcmp(at, n.data(), n.size()) != 0) all_fixed = false;
    }
    return all_fixed ? State::Fixed : all_stock ? State::Stock : State::Other;
}

bool apply(const Fix &fx)
{
    for (std::size_t i = 0; i < fx.n; ++i) {
        const Hunk &h = fx.hunks[i];
        auto n = unhex(h.fixed);
        if (set_prot(h.addr, n.size(), PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return false;
        std::memcpy(reinterpret_cast<void *>(h.addr), n.data(), n.size());
        set_prot(h.addr, n.size(), PROT_READ | PROT_EXEC);
    }
    return true;
}

/* Install one check: jmp *[&slot] + nops over the stock bytes. */
bool install(Check &c)
{
    auto stock = unhex(c.stock);
    const std::size_t n = stock.size();
    auto *site = reinterpret_cast<std::uint8_t *>(c.site);
    if (std::memcmp(site, stock.data(), n) != 0) return false;
    if (set_prot(c.site, n, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return false;
    c.slot = reinterpret_cast<void *>(c.handler);
    std::uint8_t hook[16];
    hook[0] = 0xff; hook[1] = 0x25;                         /* jmp *[&slot] */
    void **slot = &c.slot;
    std::memcpy(hook + 2, &slot, 4);
    std::memset(hook + 6, 0x90, n - 6);
    std::memcpy(site + 1, hook + 1, n - 1);                  /* the opcode byte last */
    __sync_synchronize();
    site[0] = hook[0];
    set_prot(c.site, n, PROT_READ | PROT_EXEC);
    return true;
}

#ifdef _WIN32
/* Point one jump table slot at our handler (only while it holds the stock case). */
bool install(const Slot &sl, std::uintptr_t &orig)
{
    auto *at = reinterpret_cast<std::uint32_t *>(sl.addr);
    if (*at != sl.stock) return false;
    if (set_prot(sl.addr, 4, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return false;
    orig = sl.stock;
    *at = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(sl.handler));
    set_prot(sl.addr, 4, PROT_READ | PROT_EXEC);
    return true;
}

/* Negative heal on a vehicle (death bubble): damage the crew instead
 * (death_bubble_crew_damage). Stock: the vehicle's hit points dropped below
 * zero without the clean-up of a destroyed vehicle. Armor::heal(float) is
 * thiscall; damageAllAttachedSoldiers takes the object in ecx and the damage
 * on the stack (ret 4), so it is called as thiscall too. */
typedef void (BF_THISCALL *heal_t)(void *armor, float hp);
typedef void (BF_THISCALL *damage_crew_t)(void *object, float damage);
void *g_heal_orig = nullptr;

void BF_THISCALL heal_detour(void *armor, float hp)
{
    if (hp < 0.0f) {
        void *obj = *reinterpret_cast<void **>(static_cast<std::uint8_t *>(armor) + 0x34);   /* the armor's object */
        if (obj) reinterpret_cast<damage_crew_t>(0x004f41b0)(obj, -hp);
        return;
    }
    reinterpret_cast<heal_t>(g_heal_orig)(armor, hp);
}

bool install_death_bubble()
{
    static const std::uint8_t kHealCode[9] = { 0x56, 0x8b, 0xf1, 0x8a, 0x86, 0x2a, 0x01, 0x00, 0x00 };
    return hook::install(0x0047f7f0, reinterpret_cast<const void *>(&heal_detour), kHealCode, sizeof kHealCode,
                         &g_heal_orig);
}
#endif

} // namespace

#ifdef _WIN32
/* Police player names: control characters to spaces, no leading or trailing
 * spaces, at most 2 spaces together, at least 2 characters (else "BFPlayer").
 * `name` is a 32-byte field; the result always ends with a zero inside it. */
void fix_player_name(unsigned char *name)
{
    name[31] = 0;
    for (int i = 0; name[i]; ++i) {
        if (name[i] < ' ' || name[i] == 0x7f || name[i] == 0xa0) name[i] = ' ';
        else if (name[i] == 0x8a) name[i] = 0x9a;     /* not shown right in game messages */
    }
    int i = 0, j = 0, run = 0, last = 0;
    while (name[i] == ' ') ++i;
    for (; name[i]; ++i) {
        run = name[i] == ' ' ? run + 1 : 0;
        if (run > 2) continue;
        if (name[i] != ' ') last = j + 1;
        name[j++] = name[i];
    }
    name[last] = 0;
    if (last < 2) std::memcpy(name, "BFPlayer\0\0\0", 12);
}
#endif

void init()
{
    if (!conf_bool("stability_fixes_enabled", true)) {
        gprintf("[stability] fixes: off (stability_fixes_enabled = false)\n");
        return;
    }
    const bool crew = conf_bool("death_bubble_crew_damage", true);
    int applied = 0, present = 0, skipped = 0, off = 0;
    for (const Fix &fx : kFixes) {
        State st = state_of(fx);
        if (st == State::Fixed) { ++present; continue; }
        if (!crew && !std::strcmp(fx.name, "death_bubble")) { ++off; continue; }
        if (st == State::Other) {
            ++skipped;
            gprintf("[stability] fix %s skipped: the server binary has other bytes there\n", fx.name);
            continue;
        }
        if (apply(fx)) ++applied;
        else { ++skipped; gprintf("[stability] fix %s skipped: memory not writable\n", fx.name); }
    }
    for (Check &c : kChecks) {
        if (install(c)) ++applied;
        else { ++skipped; gprintf("[stability] fix %s skipped: the server binary has other bytes there\n", c.name); }
    }
#ifdef _WIN32
    if (!crew) ++off;
    else if (install_death_bubble()) ++applied;
    else { ++skipped; gprintf("[stability] fix death_bubble skipped: the server binary has other bytes there\n"); }
    for (int i = 0; i < 3; ++i) {
        if (install(kSlots[i], g_case_orig[i])) ++applied;
        else { ++skipped; gprintf("[stability] fix %s skipped: the server binary has other bytes there\n", kSlots[i].name); }
    }
    const int total = static_cast<int>(sizeof kFixes / sizeof kFixes[0] + sizeof kChecks / sizeof kChecks[0] + 3 + 1);
#else
    const int total = static_cast<int>(sizeof kFixes / sizeof kFixes[0] + sizeof kChecks / sizeof kChecks[0]);
#endif
    gprintf("[stability] %d fixes: %d applied, %d already in the server binary, %d skipped, %d off\n",
            total, applied, present, skipped, off);
}

#ifdef _WIN32
/* The game event cases (see STABW_CASE): 0 create player, 1 set player name,
 * 2 set team. Returns the stock case to run it, or the default case to drop
 * the event. Registers at the case: esi = GameServer, ebx = connection id,
 * edi = the event. */
std::uintptr_t event_case(int which, void *gs, int id, unsigned char *ev)
{
    typedef void *(BF_THISCALL *get_client_t)(void *, int);
    typedef void *(BF_THISCALL *get_player_t)(void *);
    switch (which) {
    case 0: {                               /* CreatePlayerEvent: name at +0xf, once per connection */
        fix_player_name(ev + 0xf);
        void *cc = reinterpret_cast<get_client_t>(0x00455560)(gs, id);           /* GameServer::getClient */
        if (cc && reinterpret_cast<get_player_t>(0x00697510)(cc)) {               /* ClientConnection::getPlayer */
            static int s_said;
            if (s_said < 20) { ++s_said; gprintf("[stability] connection %d: second create player ignored\n", id); }
            return kCaseDefault;
        }
        return g_case_orig[0];
    }
    case 1:                                 /* SetPlayerNameEvent: name at +0xc */
        fix_player_name(ev + 0xc);
        return g_case_orig[1];
    case 2:                                 /* SetTeamEvent: team at +0xd, only 0, 1 or 2 */
        if (ev[0xd] > 2) {
            static int s_said;
            if (s_said < 20) { ++s_said; gprintf("[stability] connection %d: team %d ignored\n", id, ev[0xd]); }
            return kCaseDefault;
        }
        return g_case_orig[2];
    }
    return kCaseDefault;
}
#endif

} // namespace stability

#ifdef _WIN32
extern "C" uintptr_t stab_case(int which, void *gs, int id, unsigned char *ev)
{
    return stability::event_case(which, gs, id, ev);
}
#endif
