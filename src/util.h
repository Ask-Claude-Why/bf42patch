#pragma once
/*
 * bf42patch — SHARED UTILITY
 *
 * Low-level helpers with no game-engine dependencies.
 *
 * PORTING NOTE: set_prot() is the one function here that is OS-specific — it
 * wraps mprotect(). When Windows support lands, this is the seam: set_prot
 * becomes a thin wrapper over a platform layer (VirtualProtect on Windows).
 * The x86 machine-code generation elsewhere in the patch is NOT OS-specific
 * (both dedicated servers are 32-bit x86); only making memory writable is.
 */

#include <cstddef>
#include <cstdint>

/* Make [addr, addr+len) carry the given protection bits, page-aligned.
 * Thin wrapper over mprotect — the intended Windows seam. */
int set_prot(std::uintptr_t addr, std::size_t len, int prot);

/* Case-insensitive prefix match. Returns pointer past the prefix in `s`,
 * or nullptr if no match. Skips leading whitespace after the prefix. */
const char *iprefix(const char *s, const char *prefix);

/* Parse a float from `s` into `*out`. Returns true only if at least one digit
 * was consumed, no junk follows (only whitespace / NUL), and the result is
 * finite. Makes malformed chat input unable to produce a harmful value. */
bool parse_float_strict(const char *s, float *out);
