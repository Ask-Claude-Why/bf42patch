/*
 * bf42patch — TIMER STATE + TIMER PATCH  (definitions)
 *
 * The hitbox update timer (hitbox_update_min_s / max_s): the state, the
 * patch in BFSoldier::handleUpdate and the conf watcher for it. The chat
 * commands !min / !max / !timers use set_min / set_max.
 *
 * Windows (BF1942_w32ded.exe): the same code in BFSoldier::handleUpdate at 0x4bf58c
 * (fadd [0.5]; fstp [ebp+0x5d4]); the trampoline is asm in the DLL, and main.cpp's conf watcher
 * calls reload() (no own watcher thread).
 */

#include "timer.h"
#include "addresses.h"
#include "config.h"   // g_conf_path_shared, gprintf, gfprintf
#include "util.h"     // set_prot, parse_float_strict

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>   // getenv, atof
#include <climits>       // PATH_MAX, NAME_MAX
#ifdef _WIN32
#  ifndef PATH_MAX
#    define PATH_MAX 260
#  endif
/* Trampoline (asm below): st0 = the random fraction in [0, 1). */
extern "C" float timer_tramp_min, timer_tramp_max;
float timer_tramp_min = timer::DEFAULT_MIN, timer_tramp_max = timer::DEFAULT_MAX;
extern "C" void timer_tramp();
asm(".text\n"
    ".globl _timer_tramp\n"
    "_timer_tramp:\n"
    "    flds _timer_tramp_max\n"
    "    fsubs _timer_tramp_min\n"
    "    fmulp\n"
    "    fadds _timer_tramp_min\n"
    "    fstps 0x5d4(%ebp)\n"           // BFSoldier hitbox update countdown
    "    pushl $0x4bf598\n"             // bfaddr::timer::resume
    "    ret\n");
#else
#include <libgen.h>      // dirname, basename
#include <unistd.h>      // read
#include <pthread.h>
#include <sys/mman.h>    // mmap, mprotect, PROT_*, MAP_*
#include <sys/inotify.h>
#endif

namespace timer {

/* ── state ──────────────────────────────────────────────────────── */



/* Read by the trampoline, written atomically (x86 aligned float store). */
volatile float g_anim_min = DEFAULT_MIN;
volatile float g_anim_max = DEFAULT_MAX;

/* Pointers into the mmap'd trampoline buffer — set during init(). */
static float *tramp_min = nullptr;
static float *tramp_max = nullptr;

/* Apply a new min, clamping and validating against current max.
 * Returns an error string on failure, nullptr on success. */
const char *set_min(float v)
{
    if (v < 0.0f)              return "min must be >= 0";
    if (v >= g_anim_max)       return "min must be < current max";
    g_anim_min = v;
    if (tramp_min) *tramp_min = v;
    return nullptr;
}

/* Apply a new max, validating against current min. */
const char *set_max(float v)
{
    if (v <= g_anim_min)       return "max must be > current min";
    g_anim_max = v;
    if (tramp_max) *tramp_max = v;
    return nullptr;
}

/* ── trampoline + inotify hot-reload ────────────────────────────── */


constexpr size_t    PATCH_SIZE  = 10;


static char g_conf_path[PATH_MAX];

/* ------------------------------------------------------------------ */

static int load_conf(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        ::gfprintf(stderr, "[bf42patch] cannot open %s\n", path);
        return -1;
    }

    /* Start from the values currently in effect, so missing keys are kept. */
    float new_min = g_anim_min, new_max = g_anim_max;
    bool  got_min = false,      got_max = false;

    /* Unified "key = value" format (same file the latency section reads).
     * Only the timer_min / timer_max keys are consumed here; every other key
     * (latency_*, recorder_*, ...) is ignored and handled by the latency
     * subsystem. Comments (#) and blank lines are skipped. */
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == '\n' || *p == '\r' || *p == '\0') continue;

        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = p;
        char *val = eq + 1;

        /* trim trailing whitespace on key */
        char *ke = key + strlen(key);
        while (ke > key && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = '\0';
        /* skip leading whitespace on value */
        while (*val == ' ' || *val == '\t') ++val;

        float fv;
        /* hitbox_update_min_s / _max_s; timer_min / timer_max are the old names (still read). */
        if (strcmp(key, "hitbox_update_min_s") == 0 || strcmp(key, "timer_min") == 0) {
            if (parse_float_strict(val, &fv)) { new_min = fv; got_min = true; }
        } else if (strcmp(key, "hitbox_update_max_s") == 0 || strcmp(key, "timer_max") == 0) {
            if (parse_float_strict(val, &fv)) { new_max = fv; got_max = true; }
        }
    }
    fclose(f);

    if (!got_min && !got_max) {
        /* No timer keys present — keep current values, not an error. */
        return 0;
    }
    if (new_min < 0.0f) new_min = 0.0f;
    if (new_max <= new_min) {
        ::gfprintf(stderr, "[bf42patch] hitbox_update_max_s <= hitbox_update_min_s in %s, ignoring\n", path);
        return -1;
    }

    /* Apply both atomically (and update the live trampoline slots). */
    g_anim_min = new_min;
    g_anim_max = new_max;
    if (tramp_min) *tramp_min = new_min;
    if (tramp_max) *tramp_max = new_max;

    ::gfprintf(stderr, "[bf42patch] timer reloaded: min=%.3fs max=%.3fs\n",
            static_cast<double>(new_min), static_cast<double>(new_max));
    return 0;
}

/* ------------------------------------------------------------------ */

#ifdef _WIN32
void reload() { load_conf(g_conf_path_shared); }

void init()
{
    strncpy(g_conf_path, g_conf_path_shared, PATH_MAX - 1);
    g_conf_path[PATH_MAX - 1] = '\0';
    tramp_min = &timer_tramp_min;
    tramp_max = &timer_tramp_max;
    *tramp_min = g_anim_min;
    *tramp_max = g_anim_max;
    load_conf(g_conf_path);

    static const uint8_t expect[12] = {0xd8, 0x05, 0xc8, 0x7c, 0x6f, 0x00, 0xd9, 0x9d, 0xd4, 0x05, 0x00, 0x00};
    uint8_t *site = reinterpret_cast<uint8_t *>(bfaddr::timer::patchSite);
    if (memcmp(site, expect, sizeof expect) != 0) {
        ::gfprintf(stderr, "[timer] hitbox update timer: unexpected bytes @ 0x%08x, NOT installed\n",
                   (unsigned)bfaddr::timer::patchSite);
        return;
    }
    if (set_prot(bfaddr::timer::patchSite, sizeof expect, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) return;
    int32_t rel = (int32_t)((uintptr_t)&timer_tramp - (bfaddr::timer::patchSite + 5));
    site[0] = 0xE9;
    memcpy(site + 1, &rel, 4);
    memset(site + 5, 0x90, sizeof expect - 5);
    set_prot(bfaddr::timer::patchSite, sizeof expect, PROT_READ | PROT_EXEC);
    ::gfprintf(stderr, "[timer] hitbox update timer: %.3f-%.3f s (hitbox_update_min_s / _max_s, !min / !max)\n",
               (double)g_anim_min, (double)g_anim_max);
}
#else
static void *watcher_thread(void * /*arg*/)
{
    /* Watch the directory so rename/replace-style saves are caught too. */
    char dir[PATH_MAX];
    snprintf(dir,   PATH_MAX, "%s", g_conf_path);
    char *dname = dirname(dir);

    char fname[PATH_MAX];
    snprintf(fname, PATH_MAX, "%s", g_conf_path);
    char *bname = basename(fname);

    int ifd = inotify_init1(IN_CLOEXEC);
    if (ifd < 0) { perror("[bf1942_patch] inotify_init"); return nullptr; }

    int wd = inotify_add_watch(ifd, dname,
                               IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
    if (wd < 0) {
        perror("[bf1942_patch] inotify_add_watch");
        close(ifd);
        return nullptr;
    }

    ::gfprintf(stderr, "[bf1942_patch] watching %s for changes\n", g_conf_path);

    alignas(struct inotify_event)
    char buf[sizeof(struct inotify_event) + NAME_MAX + 1];

    while (true) {
        ssize_t n = read(ifd, buf, sizeof(buf));
        if (n <= 0) break;

        auto *ev = reinterpret_cast<struct inotify_event *>(buf);
        if (ev->len > 0 && strcmp(ev->name, bname) == 0) {
            usleep(50000);   // let the editor finish writing
            load_conf(g_conf_path);
        }
    }

    close(ifd);
    return nullptr;
}

/* ------------------------------------------------------------------ */

void init()
{
    /* Use the shared merged-config path resolved in the constructor. */
    strncpy(g_conf_path, g_conf_path_shared, PATH_MAX - 1);
    g_conf_path[PATH_MAX - 1] = '\0';

    /* Seed defaults from env vars; the config file overrides these if its
     * timer_min / timer_max keys are present. */
    const char *env_min = getenv("BF_ANIM_MIN");
    const char *env_max = getenv("BF_ANIM_MAX");
    if (env_min) g_anim_min = static_cast<float>(atof(env_min));
    if (env_max) g_anim_max = static_cast<float>(atof(env_max));

    /*
     * Trampoline layout, two pages: code and data apart, so no page is
     * writable and executable at the same time.
     *   page 0 [0x00 .. 0x2F]  generated x86 machine code (read + exec once built)
     *   page 1 [0x00]          flt_min  ← written live by set_min() / watcher
     *   page 1 [0x04]          flt_max  ← written live by set_max() / watcher
     *   page 1 [0x08]          jmp slot (absolute ptr to the code page)
     */
    auto *buf = static_cast<uint8_t *>(
        mmap(nullptr, 0x2000,
             PROT_READ | PROT_WRITE,
             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    if (buf == MAP_FAILED) { perror("[bf1942_patch] mmap"); return; }
    uint8_t *data = buf + 0x1000;

    /* Expose the float slots to set_min / set_max. */
    tramp_min = reinterpret_cast<float *>(data + 0x00);
    tramp_max = reinterpret_cast<float *>(data + 0x04);

    uint32_t addr_min     = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(data + 0x00));
    uint32_t addr_max     = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(data + 0x04));
    uint32_t addr_jmpslot = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(data + 0x08));

    /* Load config (calls set_min/set_max which write tramp_min/tramp_max). */
    load_conf(g_conf_path);

    /* Write the jmp slot (points back to the start of this buffer). */
    uint32_t tramp_addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(buf));
    memcpy(data + 0x08, &tramp_addr, 4);

    /* Emit trampoline machine code. */
    uint8_t *p = buf;
    uint32_t u;
    int32_t  r;

    /* flds  [flt_max]    */ *p++ = 0xD9; *p++ = 0x05; u = addr_max; memcpy(p, &u, 4); p += 4;
    /* fsubs [flt_min]    */ *p++ = 0xD8; *p++ = 0x25; u = addr_min; memcpy(p, &u, 4); p += 4;
    /* fmulp             */ *p++ = 0xDE; *p++ = 0xC9;
    /* fadds [flt_min]    */ *p++ = 0xD8; *p++ = 0x05; u = addr_min; memcpy(p, &u, 4); p += 4;
    /* fstps [ebx+0x57c] */ *p++ = 0xD9; *p++ = 0x9B; *p++ = 0x7C; *p++ = 0x05; *p++ = 0x00; *p++ = 0x00;
    /* jmp bfaddr::timer::resume   */
    r = static_cast<int32_t>(bfaddr::timer::resume - static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p + 5)));
    *p++ = 0xE9; memcpy(p, &r, 4); p += 4;

    /* Code page done: read + exec from here on (the data page stays read + write). */
    if (mprotect(buf, 0x1000, PROT_READ | PROT_EXEC) != 0) {
        perror("[bf1942_patch] mprotect trampoline"); return;
    }

    /* Patch the game site: FF 25 [jmpslot] + 4× NOP */
    if (set_prot(bfaddr::timer::patchSite, PATCH_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        perror("[bf1942_patch] mprotect"); return;
    }
    auto *site = reinterpret_cast<uint8_t *>(static_cast<uintptr_t>(bfaddr::timer::patchSite));
    site[0] = 0xFF; site[1] = 0x25;
    memcpy(site + 2, &addr_jmpslot, 4);
    site[6] = site[7] = site[8] = site[9] = 0x90;
    set_prot(bfaddr::timer::patchSite, PATCH_SIZE, PROT_READ | PROT_EXEC);

    /* Start detached inotify watcher thread. */
    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_create(&tid, &attr, watcher_thread, nullptr);
    pthread_attr_destroy(&attr);

    ::gfprintf(stderr,
            "[bf1942_patch] running. "
            "edit %s or use !min/!max in chat to change timers live.\n",
            g_conf_path);
}
#endif

} // namespace timer
