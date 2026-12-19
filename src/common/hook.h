#pragma once
/*
 * bf42patch — FUNCTION HOOKS
 *
 * Replaces the start of a game function with a jmp to our function, and
 * returns a trampoline that runs the original: the replaced bytes, then a
 * jmp back. The replaced bytes are checked first, so a different game binary
 * gets no hook (and a log line from the caller) instead of a crash.
 */

#include <cstddef>
#include <cstdint>

namespace hook {

/* Hook the function at `target`. `expect` holds its first `n` bytes (5 to 16):
 * whole instructions, without relative jumps or calls (they would point
 * elsewhere once copied). On success *orig is the trampoline (call it to run
 * the original function) and true is returned. */
bool install(std::uintptr_t target, const void *replacement,
             const std::uint8_t *expect, std::size_t n, void **orig);

} // namespace hook
