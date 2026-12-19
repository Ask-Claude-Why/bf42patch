/*
 * bf42patch — FUNCTION HOOKS  (see hook.h)
 */

#include "hook.h"
#include "util.h"     // set_prot

#include <cstring>
#include <mutex>

namespace hook {

namespace {

/* Trampolines: up to 16 copied bytes + a 5-byte jmp each. */
constexpr std::size_t kSlot  = 32;
constexpr std::size_t kSlots = 64;
alignas(4096) std::uint8_t g_pool[kSlot * kSlots];
std::size_t g_used = 0;
std::mutex  g_mtx;

void put_jmp(std::uint8_t *at, std::uintptr_t to)
{
    at[0] = 0xE9;
    std::int32_t rel = static_cast<std::int32_t>(to - (reinterpret_cast<std::uintptr_t>(at) + 5));
    std::memcpy(at + 1, &rel, 4);
}

} // namespace

bool install(std::uintptr_t target, const void *replacement,
             const std::uint8_t *expect, std::size_t n, void **orig)
{
    if (n < 5 || n > 16) return false;
    if (std::memcmp(reinterpret_cast<const void *>(target), expect, n) != 0) return false;

    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_used == kSlots) return false;
    if (g_used == 0 && set_prot(reinterpret_cast<std::uintptr_t>(g_pool), sizeof g_pool,
                                PROT_READ | PROT_WRITE | PROT_EXEC) != 0)
        return false;
    std::uint8_t *tramp = g_pool + kSlot * g_used;

    std::memcpy(tramp, expect, n);
    put_jmp(tramp + n, target + n);

    if (set_prot(target, n, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return false;
    auto *p = reinterpret_cast<std::uint8_t *>(target);
    std::memset(p + 5, 0x90, n - 5);                     /* nop the rest */
    put_jmp(p, reinterpret_cast<std::uintptr_t>(replacement));
    set_prot(target, n, PROT_READ | PROT_EXEC);

    ++g_used;
    *orig = tramp;
    return true;
}

} // namespace hook
