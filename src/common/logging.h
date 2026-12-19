#pragma once
/*
 * bf42patch — RUNTIME LOGGING TOGGLE
 *
 * One flag gates ALL console output from every section (timer, chat,
 * follow-bots, latency). Driven by the logging_enabled key in bf42patch.conf
 * and live-reloadable. Functional file writes (player settings DB, latency
 * debug log) are NOT affected by this flag.
 *
 *     logging_enabled = true   (default) -> normal output
 *     logging_enabled = false            -> silent console
 *     log_mute = artfix, tracked         -> hide only lines starting [artfix] / [tracked]
 *
 * gprintf/gfprintf are `inline` (not `static inline`) so all translation units
 * share one definition. They stay in the header because there are ~80 call
 * sites and the flag check should not cost a cross-TU call.
 */

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern std::atomic<bool> g_log_enabled;

/* crashlog.cpp: keeps the last 64 lines (logged or not) for bf42patch_crash.txt. */
void crashlog_note(const char *fmt, va_list ap);

#ifdef _WIN32
/* windows/platform.cpp: every printed line also goes to bf42patch.log in the
 * server folder (the Windows server's console may be hidden). */
void log_file_write(const char *fmt, va_list ap);
#endif

/* Per-tag mute list (conf: log_mute = artfix, tracked, radius ...). A line is
 * muted when its format string starts with "[tag]" and tag is in the list.
 * Stored as up to LOG_MUTE_MAX FNV-1a hashes (0 = end of list), written by
 * read_logging_flag() on the config thread and read lock-free here; a reload
 * racing a print can at worst let one line through. */
constexpr int LOG_MUTE_MAX = 16;
extern std::atomic<uint32_t> g_log_mute[LOG_MUTE_MAX];

inline uint32_t log_tag_hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) { h ^= (unsigned char)s[i]; h *= 16777619u; }
    return h | 1u;                       /* never 0 (0 terminates the list) */
}

inline bool log_muted(const char *fmt)
{
    if (!fmt || fmt[0] != '[') return false;
    if (g_log_mute[0].load(std::memory_order_relaxed) == 0) return false;  /* nothing muted */
    const char *e = strchr(fmt + 1, ']');
    if (!e) return false;
    uint32_t h = log_tag_hash(fmt + 1, (size_t)(e - fmt - 1));
    for (int i = 0; i < LOG_MUTE_MAX; ++i) {
        uint32_t v = g_log_mute[i].load(std::memory_order_relaxed);
        if (v == 0) break;
        if (v == h) return true;
    }
    return false;
}

inline void gprintf(const char *fmt, ...)
{
    { va_list cp; va_start(cp, fmt); crashlog_note(fmt, cp); va_end(cp); }
    if (!g_log_enabled.load(std::memory_order_relaxed) || log_muted(fmt)) return;
    va_list ap; va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    fflush(stdout);
#ifdef _WIN32
    { va_list cp; va_start(cp, fmt); log_file_write(fmt, cp); va_end(cp); }
#endif
}

inline void gfprintf(FILE *stream, const char *fmt, ...)
{
    { va_list cp; va_start(cp, fmt); crashlog_note(fmt, cp); va_end(cp); }
    if (!g_log_enabled.load(std::memory_order_relaxed) || log_muted(fmt)) return;
    va_list ap; va_start(ap, fmt); vfprintf(stream, fmt, ap); va_end(ap);
    fflush(stream);
#ifdef _WIN32
    { va_list cp; va_start(cp, fmt); log_file_write(fmt, cp); va_end(cp); }
#endif
}
