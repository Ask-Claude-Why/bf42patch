/*
 * bf42patch — SHARED UTILITY  (definitions)
 *
 * Small helpers shared by all files (case-insensitive prefix, strict float
 * parsing).
 */

#include "util.h"

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>

/* set_prot is in linux/platform.cpp and windows/platform.cpp. */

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
