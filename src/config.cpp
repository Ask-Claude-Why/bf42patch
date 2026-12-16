/*
 * bf42patch — SHARED CONFIG  (definitions)
 *
 * The config path, the logging switch and the log output shared by all files.
 */

#include "config.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

/* Definition of the flag declared in logging.h. */
std::atomic<bool> g_log_enabled{true};
std::atomic<uint32_t> g_log_mute[LOG_MUTE_MAX];   /* zero-initialised: nothing muted */

char g_conf_path_shared[4096];

void resolve_conf_path()
{
    const char *env = getenv("BF42_CONF");
    const char *p   = (env && *env) ? env : "bf42patch.conf";
    strncpy(g_conf_path_shared, p, sizeof g_conf_path_shared - 1);
    g_conf_path_shared[sizeof g_conf_path_shared - 1] = '\0';
}

void read_logging_flag()
{
    FILE *f = fopen(g_conf_path_shared, "r");
    if (!f) return;
    uint32_t mute[LOG_MUTE_MAX] = {0};   /* rebuilt each reload; key absent -> unmute all */
    int      nmute = 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = p, *v = eq + 1;
        char *ke = k + strlen(k);
        while (ke > k && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = '\0';
        while (*v == ' ' || *v == '\t') ++v;
        if (strcmp(k, "logging_enabled") == 0) {
            bool on = (strncmp(v, "true", 4) == 0 || v[0] == '1' ||
                       strncmp(v, "yes", 3) == 0 || strncmp(v, "on", 2) == 0);
            g_log_enabled.store(on, std::memory_order_relaxed);
        }
        else if (strcmp(k, "log_mute") == 0) {
            /* comma/space separated tags, with or without brackets */
            const char *q = v;
            while (*q && nmute < LOG_MUTE_MAX) {
                while (*q == ' ' || *q == '\t' || *q == ',' || *q == '[' || *q == ']') ++q;
                const char *t = q;
                while (*q && *q != ' ' && *q != '\t' && *q != ',' && *q != '[' &&
                       *q != ']' && *q != '\n' && *q != '\r') ++q;
                if (q > t) mute[nmute++] = log_tag_hash(t, (size_t)(q - t));
                if (*q == '\n' || *q == '\r') break;
            }
        }
    }
    fclose(f);
    for (int i = 0; i < LOG_MUTE_MAX; ++i)
        g_log_mute[i].store(mute[i], std::memory_order_relaxed);
}
