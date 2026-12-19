#pragma once
/*
 * bf42patch — SHARED UTILITY
 *
 * Low-level helpers with no game-engine dependencies.
 *
 * set_prot() is the one function here that depends on the OS: it is defined
 * in linux/platform.cpp (mprotect) and windows/platform.cpp (VirtualProtect).
 * The machine code the patch writes is the same on both (32-bit x86).
 */

#include <cstddef>
#include <cstdint>

#ifdef _WIN32
/* The Linux protection bits, so set_prot callers are the same on both. */
#  ifndef PROT_READ
#    define PROT_NONE  0
#    define PROT_READ  1
#    define PROT_WRITE 2
#    define PROT_EXEC  4
#  endif
#else
#  include <sys/mman.h>   // PROT_READ, PROT_WRITE, PROT_EXEC
#endif

/* Make [addr, addr+len) carry the given protection bits (PROT_*), whole
 * pages. Returns 0 on success. */
int set_prot(std::uintptr_t addr, std::size_t len, int prot);

/* Set / remove an environment variable of this process (setenv / unsetenv on
 * Linux, _putenv_s on Windows). */
void env_set(const char *name, const char *value);
void env_unset(const char *name);

/* Case-insensitive prefix match. Returns pointer past the prefix in `s`,
 * or nullptr if no match. Skips leading whitespace after the prefix. */
const char *iprefix(const char *s, const char *prefix);

/* Parse a float from `s` into `*out`. Returns true only if at least one digit
 * was consumed, no junk follows (only whitespace / NUL), and the result is
 * finite. Makes malformed chat input unable to produce a harmful value. */
bool parse_float_strict(const char *s, float *out);
