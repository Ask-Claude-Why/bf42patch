/*
 * bf42patch — CRASH REPORT  (crashlog.cpp)
 *
 * No gdb needed. When the server crashes (SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT) this writes
 * bf42patch_crash.txt in the server folder (appended, one report per crash):
 *   - time, signal, fault address, the patch build; map, game mode, mod and players (humans + bots)
 *   - registers (eip, esp, ebp, ...)
 *   - a backtrace (frame-pointer walk, every read checked first; may stop early inside engine code)
 *   - the raw stack (256 words from esp) with every value that points into code marked: engine
 *     addresses (0x08......) are return addresses into bf1942_lnxded.static, "so+0x...." are offsets
 *     into bf42patch.so (look them up with: addr2line -e bf42patch.so -f -C 0x....)
 *   - the last 64 log lines (recorded even with logging_enabled = false)
 *   - the executable mappings from /proc/self/maps
 * Then the signal's default action runs (the process dies as before), so bfsmd still sees the crash.
 *
 * The handler only uses async-signal-safe calls (open/write/read/close, no malloc, no stdio).
 * It runs on its own stack (sigaltstack), so a stack overflow is reported too.
 * At server start the file is trimmed to the newest 999 reports when it holds 1000 or more
 * (trim_reports), so it never holds more than 1000.
 * Conf: crash_report_enabled (default true, read at start).
 */
#include "crashlog.h"
#include "version.h"
#include "config.h"

#include <atomic>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/ucontext.h>
#include <unistd.h>

#ifndef BF42PATCH_BUILD
#define BF42PATCH_BUILD __DATE__ " " __TIME__
#endif

namespace {

// ---- ring of recent log lines (filled by gprintf/gfprintf via crashlog_note) ----------------------------
constexpr int kLines = 64, kLineLen = 160;
char g_ring[kLines][kLineLen];
std::atomic<unsigned> g_ring_n{0};
std::atomic<bool> g_on{false};

// ---- state for the handler ------------------------------------------------------------------------------
uintptr_t g_so_lo = 0, g_so_hi = 0;          // bf42patch.so text range
char g_so_path[256] = "";

// ---- server state, copied from the game thread every ~100 frames (the handler never calls the engine) ---
struct Snap { char map[96]; char mod[96]; int mode, humans, bots, max; time_t t; };
Snap g_snap[2];                               // written alternately; g_snap_i = the complete one
std::atomic<int> g_snap_i{-1};

// Old-ABI std::string (a char* whose length is at data - 12): copy at most n-1 chars.
void copy_str(char *dst, size_t n, const void *str)
{
    dst[0] = 0;
    const char *d = str ? *(const char *const *)str : nullptr;
    if (!d) return;
    unsigned len = *(const unsigned *)(d - 12);
    if (len > 4096) return;
    if (len >= n) len = (unsigned)n - 1;
    memcpy(dst, d, len);
    dst[len] = 0;
}

void snapshot(void *gs_)
{
    uint8_t *gs = (uint8_t *)gs_;
    int i = g_snap_i.load() == 0 ? 1 : 0;
    Snap &s = g_snap[i];
    copy_str(s.map, sizeof s.map, gs + 0x1c0);               // GameServer::getGameLevelPath
    void *setup = *(void **)0x08716b64;                      // dice::bf::setup
    if (setup) copy_str(s.mod, sizeof s.mod, (uint8_t *)setup + 0x378);   // Setup::getCurrentModPath
    else s.mod[0] = 0;
    s.mode = *(int *)(gs + 0x10);
    s.max  = *(int *)(gs + 0x1c);
    int total = 0, bots = 0;
    if (void *pm = *(void **)0x0871dc2c)                     // dice::ref2::world::playerManager
        total = reinterpret_cast<int (*)(void *)>(0x08262410)(pm);          // getNumberOfPlayers
    if (void *bm = *(void **)0x0874ffe8)                     // IBotManager::instance
        bots = reinterpret_cast<int (*)(void *)>(0x08498e90)(bm);           // getNumberOfActiveBots
    s.bots = bots;
    s.humans = total > bots ? total - bots : 0;
    s.t = time(nullptr);
    g_snap_i.store(i);
}

const char *mode_name(int m)
{
    switch (m) { case 1: return "CTF"; case 2: return "Conquest"; case 3: return "TDM";
                 case 4: return "Co-op"; case 5: return "Objective"; }
    return "?";
}
uint8_t g_altstack[64 * 1024];
std::atomic<int> g_in_handler{0};
std::atomic<int> g_chained{0};   // signal being passed on to the previous handler (loop guard)
struct sigaction g_old[32];
const int kSigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };

// ---- async-signal-safe output helpers -------------------------------------------------------------------
struct Out {
    int fd; char buf[1024]; int n = 0;
    void flush() { if (n > 0) { ssize_t r = ::write(fd, buf, n); (void)r; n = 0; } }
    void ch(char c) { if (n == (int)sizeof buf) flush(); buf[n++] = c; }
    void s(const char *p) { while (p && *p) ch(*p++); }
    void sn(const char *p, int len) { for (int i = 0; i < len && p[i]; ++i) ch(p[i]); }
    void hex(uintptr_t v, int digits = 8) {
        static const char d[] = "0123456789abcdef";
        s("0x");
        for (int i = digits - 1; i >= 0; --i) ch(d[(v >> (i * 4)) & 0xf]);
    }
    void dec(long v) {
        char t[24]; int i = 0; bool neg = v < 0; unsigned long u = neg ? -(unsigned long)v : (unsigned long)v;
        do { t[i++] = (char)('0' + u % 10); u /= 10; } while (u && i < 23);
        if (neg) ch('-');
        while (i) ch(t[--i]);
    }
    void dec2(int v) { ch((char)('0' + v / 10 % 10)); ch((char)('0' + v % 10)); }
};

// A 4-byte read is safe if write() from that address into our pipe works (EFAULT otherwise).
int g_probe[2] = { -1, -1 };
bool readable(uintptr_t a)
{
    if (g_probe[1] < 0) return false;
    if (::write(g_probe[1], (const void *)a, 4) != 4) return false;
    char t[4]; ssize_t r = ::read(g_probe[0], t, 4); (void)r;
    return true;
}

const char *sig_name(int sig)
{
    switch (sig) {
    case SIGSEGV: return "SIGSEGV (bad memory access)";
    case SIGBUS:  return "SIGBUS (bus error)";
    case SIGILL:  return "SIGILL (illegal instruction)";
    case SIGFPE:  return "SIGFPE (arithmetic error, e.g. divide by zero)";
    case SIGABRT: return "SIGABRT (abort)";
    }
    return "signal";
}

// UTC date/time from epoch seconds without localtime (not async-signal-safe).
void put_time(Out &o, time_t t)
{
    long days = (long)(t / 86400), sec = (long)(t % 86400);
    long z = days + 719468, era = z / 146097, doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp + (mp < 10 ? 3 : -9);
    if (m <= 2) ++y;
    o.dec(y); o.ch('-'); o.dec2((int)m); o.ch('-'); o.dec2((int)d); o.ch(' ');
    o.dec2((int)(sec / 3600)); o.ch(':'); o.dec2((int)(sec / 60 % 60)); o.ch(':'); o.dec2((int)(sec % 60));
    o.s(" UTC");
}

// Mark a value that points into code: the engine binary or our .so.
bool put_code_ref(Out &o, uintptr_t v)
{
    if (v >= 0x08048000 && v < 0x08700000) { o.s("  engine "); o.hex(v); return true; }
    if (g_so_lo && v >= g_so_lo && v < g_so_hi) { o.s("  so+"); o.hex(v - g_so_lo, 6); return true; }
    return false;
}

void copy_file(Out &o, const char *path, bool exec_only)
{
    int fd = ::open(path, O_RDONLY);
    if (fd < 0) { o.s("(cannot open "); o.s(path); o.s(")\n"); return; }
    char line[512]; int ln = 0; char b[512]; ssize_t r;
    while ((r = ::read(fd, b, sizeof b)) > 0) {
        for (ssize_t i = 0; i < r; ++i) {
            if (b[i] != '\n' && ln < (int)sizeof line - 1) { line[ln++] = b[i]; continue; }
            if (b[i] != '\n') continue;
            line[ln] = 0;
            // maps line: "lo-hi perms ...": keep the executable ones
            const char *sp = strchr(line, ' ');
            if (!exec_only || (sp && sp[3] == 'x')) { o.sn(line, ln); o.ch('\n'); }
            ln = 0;
        }
    }
    ::close(fd);
}

void handler(int sig, siginfo_t *si, void *uc_)
{
    /* Reached again through the handler we passed the signal on to (two
     * libraries that each keep the other as "previous": a loop). The report
     * is written; let the crash end with the default action. */
    if (g_chained.load() == sig) {
        g_chained.store(0);
        signal(sig, SIG_DFL);
        return;
    }
    if (g_in_handler.exchange(1)) _exit(128 + sig);   // crashed inside the handler: give up at once
    int fd = ::open("bf42patch_crash.txt", O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        Out o; o.fd = fd;
        o.s("\n==================== " BF42PATCH_NAME " crash report ====================\n");
        o.s("time   : "); put_time(o, time(nullptr)); o.ch('\n');
        o.s("build  : " BF42PATCH_NAME " " BF42PATCH_VERSION ", built "); o.s(BF42PATCH_BUILD); o.ch('\n');
        o.s("signal : "); o.dec(sig); o.ch(' '); o.s(sig_name(sig));
        if (si && si->si_code <= 0) {                   // SI_USER / SI_TKILL: sent with kill, not a fault
            o.s("  sent by process "); o.dec((long)si->si_pid); o.s(" (kill), not a real fault\n");
        } else {
            o.s("  code "); o.dec(si ? si->si_code : 0);
            o.s("  fault address "); o.hex(si ? (uintptr_t)si->si_addr : 0); o.ch('\n');
        }
        o.s("patch  : "); o.s(g_so_path); o.s(" loaded at "); o.hex(g_so_lo); o.ch('\n');
        int si_ = g_snap_i.load();
        if (si_ >= 0) {
            const Snap &s = g_snap[si_];
            o.s("map    : "); o.s(s.map[0] ? s.map : "?"); o.s("  ("); o.s(mode_name(s.mode)); o.s(")\n");
            o.s("mod    : "); o.s(s.mod[0] ? s.mod : "?"); o.ch('\n');
            o.s("players: "); o.dec(s.humans); o.s(" humans + "); o.dec(s.bots); o.s(" bots, max ");
            o.dec(s.max); o.s("  (as of "); o.dec((long)(time(nullptr) - s.t)); o.s(" s before the crash)\n");
        } else {
            o.s("map    : (crashed before the first game frame)\n");
        }

        uintptr_t esp = 0, ebp = 0, eip = 0;
        if (uc_) {
            ucontext_t *uc = (ucontext_t *)uc_;
            greg_t *g = uc->uc_mcontext.gregs;
            eip = (uintptr_t)g[REG_EIP]; esp = (uintptr_t)g[REG_ESP]; ebp = (uintptr_t)g[REG_EBP];
            o.s("\n---- registers ----\n");
            o.s("eip "); o.hex(eip); put_code_ref(o, eip); o.ch('\n');
            o.s("eax "); o.hex((uintptr_t)g[REG_EAX]); o.s("  ebx "); o.hex((uintptr_t)g[REG_EBX]);
            o.s("  ecx "); o.hex((uintptr_t)g[REG_ECX]); o.s("  edx "); o.hex((uintptr_t)g[REG_EDX]); o.ch('\n');
            o.s("esi "); o.hex((uintptr_t)g[REG_ESI]); o.s("  edi "); o.hex((uintptr_t)g[REG_EDI]);
            o.s("  ebp "); o.hex(ebp); o.s("  esp "); o.hex(esp); o.ch('\n');
        }

        o.flush();

        // Frame-pointer walk from the crashed frame: [ebp] = caller's ebp, [ebp+4] = return address.
        // Every read is checked first, so a broken stack ends the walk instead of crashing the handler.
        // Engine code without frame pointers ends it early; the raw stack below still has the addresses.
        o.s("\n---- backtrace (frame pointers) ----\n");
        o.s("#0 "); o.hex(eip); put_code_ref(o, eip); o.ch('\n');
        uintptr_t fp = ebp;
        for (int i = 1; i < 32 && fp && (fp & 3) == 0 && readable(fp) && readable(fp + 4); ++i) {
            uintptr_t next = *(const uintptr_t *)fp, ret = *(const uintptr_t *)(fp + 4);
            o.s("#"); o.dec(i); o.ch(' '); o.hex(ret); put_code_ref(o, ret); o.ch('\n');
            if (next <= fp) break;                          // the stack grows down: callers are higher
            fp = next;
        }
        o.flush();

        if (esp) {
            o.s("\n---- stack from esp (code addresses marked) ----\n");
            o.flush();
            for (int i = 0; i < 256; ++i) {
                uintptr_t a = esp + (uintptr_t)i * 4, v;
                if (!readable(a)) { o.s("(end of readable stack)\n"); break; }
                v = *(const uintptr_t *)a;
                o.s("esp+"); o.hex((uintptr_t)i * 4, 3); o.ch(' '); o.hex(v);
                put_code_ref(o, v); o.ch('\n');
            }
        }

        o.s("\n---- last log lines ----\n");
        unsigned end = g_ring_n.load(), start = end > kLines ? end - kLines : 0;
        for (unsigned i = start; i < end; ++i) {
            const char *l = g_ring[i % kLines];
            int len = (int)strnlen(l, kLineLen);
            o.sn(l, len);
            if (len == 0 || l[len - 1] != '\n') o.ch('\n');
        }
        o.flush();

        o.s("\n---- executable mappings ----\n");
        o.flush();
        copy_file(o, "/proc/self/maps", true);
        o.s("==================== end of report ====================\n");
        o.flush();
        ::close(fd);
    }
    // Let the crash continue as before: the previous handler (if any) or the default action.
    struct sigaction &old = g_old[sig & 31];
    if ((old.sa_flags & SA_SIGINFO) && old.sa_sigaction) {
        g_in_handler.store(0);
        g_chained.store(sig);
        sigaction(sig, &old, nullptr);
        old.sa_sigaction(sig, si, uc_);
        g_chained.store(0);
        return;
    }
    if (!(old.sa_flags & SA_SIGINFO) && old.sa_handler != SIG_DFL && old.sa_handler != SIG_IGN && old.sa_handler) {
        g_in_handler.store(0);
        g_chained.store(sig);
        sigaction(sig, &old, nullptr);
        old.sa_handler(sig);
        g_chained.store(0);
        return;
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

/* A handler of another preloaded library (not the engine, not ours, not
 * SIG_DFL / SIG_IGN), e.g. a fault guard of another preloaded library. */
static bool foreign_handler(const struct sigaction &cur)
{
    uintptr_t a = (cur.sa_flags & SA_SIGINFO) ? (uintptr_t)cur.sa_sigaction : (uintptr_t)cur.sa_handler;
    if (cur.sa_handler == SIG_DFL || cur.sa_handler == SIG_IGN || !a) return false;
    return a < 0x08048000 || a >= 0x08900000;        // outside the static server binary
}

/* first = at start: always ours. Later (ensure): the engine's own handler is
 * replaced again (ours runs first and calls it), but a handler another
 * library put over ours is left in place: it passes crashes on to ours, and
 * taking first place back from it would make the two call each other in a
 * loop (such a library may re-install its handler every frame). */
static void install(bool first)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = handler;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int s : kSigs) {
        struct sigaction cur;
        if (sigaction(s, nullptr, &cur) != 0) continue;
        if ((cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == handler)
            continue;                                   // already ours
        if (!first && foreign_handler(cur)) {
            static bool s_said[32];
            if (!s_said[s & 31]) {
                s_said[s & 31] = true;
                gprintf("[crashlog] signal %d: another library's handler is first, left in place (it passes crashes on)\n", s);
            }
            continue;
        }
        sigaction(s, &sa, &g_old[s & 31]);
    }
}

// Keep at most kMaxReports reports in bf42patch_crash.txt: at server start, when the file already
// holds kMaxReports or more, the oldest are removed so that the next crash makes it kMaxReports.
// Done here (normal code at start) and not in the handler, which may only use async-signal-safe calls.
// A report starts with a line "==================== <name> crash report ====================" (also
// reports from older builds with another name). The file is rewritten through a temp file + rename,
// so a failure leaves the old file as it was.
constexpr int kMaxReports = 1000;

void trim_reports()
{
    const char *path = "bf42patch_crash.txt", *tmp = "bf42patch_crash.txt.tmp";
    FILE *f = fopen(path, "rb");
    if (!f) return;                                       // no file yet
    std::string data;
    char buf[65536];
    size_t r;
    while ((r = fread(buf, 1, sizeof buf, f)) > 0) data.append(buf, r);
    fclose(f);

    // start offsets of the report header lines
    std::vector<size_t> starts;
    size_t pos = 0;
    while (pos < data.size()) {
        size_t eol = data.find('\n', pos);
        size_t len = (eol == std::string::npos ? data.size() : eol) - pos;
        if (len > 40 && data.compare(pos, 21, "==================== ") == 0 &&
            data.find(" crash report ====", pos) < pos + len)
            starts.push_back(pos);
        if (eol == std::string::npos) break;
        pos = eol + 1;
    }
    if ((int)starts.size() < kMaxReports) return;

    size_t drop = starts.size() - (kMaxReports - 1);     // keep the newest kMaxReports - 1
    size_t from = starts[drop];
    if (from > 0 && data[from - 1] == '\n') --from;      // keep the blank line before the header
    FILE *o = fopen(tmp, "wb");
    if (!o) { gfprintf(stderr, "[crashlog] cannot write %s, crash file not trimmed\n", tmp); return; }
    bool ok = fwrite(data.data() + from, 1, data.size() - from, o) == data.size() - from;
    ok = (fclose(o) == 0) && ok;
    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        gfprintf(stderr, "[crashlog] trimming %s failed, file left as it was\n", path);
        return;
    }
    gprintf("[crashlog] %s: removed the %u oldest crash reports (kept %d)\n",
            path, (unsigned)drop, kMaxReports - 1);
}

} // namespace

// Called by gprintf/gfprintf (logging.h) for every line, logged or not.
void crashlog_note(const char *fmt, va_list ap)
{
    if (!g_on.load(std::memory_order_relaxed) || !fmt) return;
    // per-frame debug lines would push the useful context out of the 64 lines
    if (fmt[0] == '[' && (!strncmp(fmt, "[radius]", 8) || !strncmp(fmt, "[dump]", 6) ||
                          !strncmp(fmt, "[tracked]", 9))) return;
    unsigned i = g_ring_n.fetch_add(1, std::memory_order_relaxed) % kLines;
    vsnprintf(g_ring[i], kLineLen, fmt, ap);
}

namespace crashlog {

void init()
{
    bool on = true;
    if (FILE *f = fopen(g_conf_path_shared, "r")) {
        char line[512];
        while (fgets(line, sizeof line, f)) {
            char k[64], v[64];
            if (sscanf(line, " %63[^= \t] = %63s", k, v) != 2 || k[0] == '#') continue;
            if (!strcmp(k, "crash_report_enabled")) on = !strcmp(v, "true") || !strcmp(v, "1");
        }
        fclose(f);
    }
    if (!on) { gprintf("[crashlog] crash report: off (crash_report_enabled = false)\n"); return; }
    trim_reports();

    Dl_info di;
    if (dladdr((void *)&crashlog::init, &di) && di.dli_fbase) {
        g_so_lo = (uintptr_t)di.dli_fbase;
        snprintf(g_so_path, sizeof g_so_path, "%s", di.dli_fname ? di.dli_fname : "bf42patch.so");
        // end of the .so: the last mapping of the same file in /proc/self/maps
        g_so_hi = g_so_lo + 1;
        if (FILE *m = fopen("/proc/self/maps", "r")) {
            char l[512];
            while (fgets(l, sizeof l, m)) {
                unsigned long lo, hi;
                if (sscanf(l, "%lx-%lx", &lo, &hi) == 2 && strstr(l, g_so_path) && hi > g_so_hi)
                    g_so_hi = hi;
            }
            fclose(m);
        }
    }
    if (pipe(g_probe) == 0) {               // for readable(): non-blocking so a probe can never hang
        fcntl(g_probe[0], F_SETFL, O_NONBLOCK);
        fcntl(g_probe[1], F_SETFL, O_NONBLOCK);
        fcntl(g_probe[0], F_SETFD, FD_CLOEXEC);
        fcntl(g_probe[1], F_SETFD, FD_CLOEXEC);
    }

    stack_t ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_sp = g_altstack; ss.ss_size = sizeof g_altstack;
    sigaltstack(&ss, nullptr);
    install(true);
    g_on.store(true);
    gprintf("[crashlog] crash report: on (bf42patch_crash.txt in the server folder, build %s)\n", BF42PATCH_BUILD);
}

void ensure(void *gs)
{
    static unsigned n = 0;
    if (!g_on.load(std::memory_order_relaxed)) return;
    if ((n % 2000) == 0) install(false);
    g_chained.store(0, std::memory_order_relaxed);   // a handler we passed to may have jumped back (recovered)
    if ((n % 100) == 0 && gs) snapshot(gs);          // every ~100 frames: map, mod, players
    ++n;
}

} // namespace crashlog
