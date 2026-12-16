/*
 * bf42patch — NETWORK / TICK PATCHES  (definitions)
 *
 * The net_* keys: packet size, tick rate, objects per tick and event budget.
 */

#include "net.h"
#include "addresses.h"
#include "config.h"   // g_conf_path_shared, gprintf, gfprintf

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <sys/mman.h>

namespace net {



static std::atomic<int32_t> cfg_bytes      {640};   /* stock type-5 packet size      */
static std::atomic<int32_t> cfg_hz         {20};    /* stock type-5 tick rate        */
static std::atomic<int32_t> cfg_objects    {40};    /* stock ghosts per tick         */
static std::atomic<int32_t> cfg_eventbudget{250};   /* stock GameEventManager budget */
/* net_dl_window / net_dl_fragment (DownloadManager) were removed: the game has no working file
 * download, so they did nothing useful. The stock values stay. */
static std::atomic<bool>    g_applied      {false}; /* true after first post-init apply */

/* Takes uintptr_t (not void*) so the bfaddr:: constants pass through without a
 * cast at each of the seven call sites. */
static bool write_patched(uintptr_t a, int32_t val, const char *label)
{
    uintptr_t page = a & ~uintptr_t{0xFFF};
    size_t    span = (a + sizeof(val) - page + 0xFFF) & ~uintptr_t{0xFFF};
    if (mprotect(reinterpret_cast<void *>(page), span,
                 PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        gfprintf(stderr, "[net] mprotect failed for %s @ %p (errno=%d)\n",
                 label, reinterpret_cast<void *>(a), errno);
        return false;
    }
    memcpy(reinterpret_cast<void *>(a), &val, sizeof(val));
    return true;
}

static bool in_range(int32_t v, int32_t lo, int32_t hi, const char *k)
{
    if (v < lo || v > hi) {
        gfprintf(stderr, "[net] %s=%d out of range (%d-%d), ignoring\n", k, v, lo, hi);
        return false;
    }
    return true;
}

void read_config()
{
    FILE *f = fopen(g_conf_path_shared, "r");
    if (!f) return;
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
        char *end = nullptr;
        long n = strtol(v, &end, 10);
        if (end == v) continue;                 /* value isn't an integer */
        int32_t iv = static_cast<int32_t>(n);
        if      (strcmp(k, "net_packet_bytes")     == 0) { if (in_range(iv, 64, 16384, k)) cfg_bytes.store(iv);   }
        else if (strcmp(k, "net_tick_hz")          == 0) { if (in_range(iv, 1,   100,  k)) cfg_hz.store(iv);      }
        else if (strcmp(k, "net_objects_per_tick") == 0) { if (in_range(iv, 1,   1024, k)) cfg_objects.store(iv); }
        else if (strcmp(k, "net_event_budget")     == 0) { if (in_range(iv, 1,   16384,k)) cfg_eventbudget.store(iv); }
    }
    fclose(f);
}

void apply()
{
    int32_t hz = cfg_hz.load(), by = cfg_bytes.load(), ob = cfg_objects.load();
    int32_t eb = cfg_eventbudget.load();
    write_patched(bfaddr::net::type5Hz,     hz, "type5 tick hz");
    write_patched(bfaddr::net::type5Bytes,  by, "type5 packet bytes");
    write_patched(bfaddr::net::objectsTick, ob, "objects/tick");
    write_patched(bfaddr::net::eventBudget, eb, "event budget");
    g_applied.store(true);
    gprintf("[net] applied: type5 %d bytes @ %d Hz | %d ghosts/tick | "
            "event budget %d\n",
            by, hz, ob, eb);
}

/* Called by the config watcher on file change. Re-reads the keys and
 * re-applies, but only once the initial post-init apply has happened, so a
 * watcher tick during early startup can never write the type-5 table before
 * the game's static initialiser has populated it. */
void reload()
{
    read_config();
    if (g_applied.load()) apply();
}

} // namespace net
