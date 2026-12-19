#pragma once
/*
 * bf42patch — PLAYER LOOKUP BY ID
 *
 * Wraps dice's PB_getPlayerInfo(int id, char* buf) (cdecl). That engine routine
 * fills a flat buffer from a player id:
 *     +0x00  display name (<=32 bytes, NUL at +0x20)
 *     +0x21  CD-key hash  (only when CD-key auth is on)
 *     +0x42  "ip:port"    (NUL at +0x62; "localhost" for the local player)
 *     +0x68  "team=%d"
 * It returns 1 on success, 0 otherwise, and is null-defensive internally. We use
 * it because it hands back plain C strings — no guessing the std::string return
 * ABI of the individual getName()/address getters.
 *
 * Header-only (inline): it has callers in several files.
 */

#include "addresses.h"

#include <cstddef>
#include <cstring>

namespace playerinfo {

// Fill name/ip/hash (each NUL-terminated). The name is sanitised to a single
// whitespace-free token (space/control -> '_') so it stays one field in the
// line-oriented player.txt format. Returns true on a successful lookup.
inline bool lookup(int id,
                   char* name, std::size_t nn,
                   char* ip,   std::size_t ni,
                   char* hash, std::size_t nh) {
    if (nn) name[0] = '\0';
    if (ni) ip[0]   = '\0';
    if (nh) hash[0] = '\0';
    unsigned char buf[256];
    std::memset(buf, 0, sizeof buf);
#ifdef _WIN32
    using PbFn = int (__attribute__((fastcall)) *)(int, char*);   /* id in ecx, buf in edx */
#else
    using PbFn = int (*)(int, char*);
#endif
    int ok = reinterpret_cast<PbFn>(bfaddr::playerinfo::PB_getPlayerInfo)(
                 id, reinterpret_cast<char*>(buf));
    if (!ok) return false;
    std::size_t i = 0;                              // name @ +0x00 (sanitised)
    for (; nn && i + 1 < nn && buf[i]; ++i) {
        unsigned char c = buf[i];
        name[i] = (c == ' ' || c == '\t' || c < 0x20) ? '_' : static_cast<char>(c);
    }
    if (nn) name[i] = '\0';
    if (nh) { std::strncpy(hash, reinterpret_cast<char*>(buf) + 0x21, nh - 1); hash[nh - 1] = '\0'; }
    if (ni) { std::strncpy(ip,   reinterpret_cast<char*>(buf) + 0x42, ni - 1); ip[ni - 1]   = '\0'; }
    return true;
}

} // namespace playerinfo
