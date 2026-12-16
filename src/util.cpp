/*
 * bf42patch — SHARED UTILITY  (definitions)
 *
 * Small helpers shared by all files (memory protection, case-insensitive
 * prefix, strict float parsing).
 */

#include "util.h"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <sys/mman.h>

int set_prot(std::uintptr_t addr, std::size_t len, int prot)
{
    std::uintptr_t page = addr & ~static_cast<std::uintptr_t>(0xfff);
    std::uintptr_t end  = (addr + len + 0xfff) & ~static_cast<std::uintptr_t>(0xfff);
    return mprotect(reinterpret_cast<void *>(page), end - page, prot);
}

const char *iprefix(const char *s, const char *prefix)
{
    while (*prefix) {
        if (tolower(static_cast<unsigned char>(*s)) !=
            tolower(static_cast<unsigned char>(*prefix)))
            return nullptr;
        ++s; ++prefix;
    }
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

bool parse_float_strict(const char *s, float *out)
{
    if (!s || !*s) return false;

    char *end = nullptr;
    errno = 0;
    double d = strtod(s, &end);

    /* Must have consumed at least one character */
    if (end == s) return false;

    /* Only whitespace / NUL may follow */
    while (*end) {
        if (*end != ' ' && *end != '\t' && *end != '\r' && *end != '\n')
            return false;
        ++end;
    }

    /* Reject overflow, underflow, inf, nan */
    if (errno != 0) return false;
    if (d != d) return false;              /* nan  */
    if (d > 1e18 || d < -1e18) return false; /* effectively inf */

    *out = static_cast<float>(d);
    return true;
}
