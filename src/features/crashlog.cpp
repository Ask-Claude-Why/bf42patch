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
 *
 * Windows: the same report from an unhandled-exception filter (exception code
 * instead of the signal, "exe" / "dll+" / "<module>+" marks, the loaded modules
 * instead of /proc/self/maps). The filter is set again now and then (ensure),
 * and a filter set over ours by someone else is called after the report.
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
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#include "addresses.h"   // bfaddr::mapvote (setup, current level, player list)
#include "engine.h"      // BF_THISCALL
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/ucontext.h>
#include <unistd.h>
#endif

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

#ifdef _WIN32
// MSVC std::string (text at +4, inline below capacity 16; size +0x14, capacity +0x18): copy at most n-1 chars.
void copy_str(char *dst, size_t n, const void *str)
{
    dst[0] = 0;
    if (!str) return;
    const uint8_t *f = (const uint8_t *)str;
    uint32_t len = *(const uint32_t *)(f + 0x14), cap = *(const uint32_t *)(f + 0x18);
    const char *d = cap < 16 ? (const char *)(f + 4) : *(const char *const *)(f + 4);
    if (!d || len > 4096 || len > cap) return;
    if (len >= n) len = (unsigned)n - 1;
    memcpy(dst, d, len);
    dst[len] = 0;
}

void snapshot(void *gs_)
{
    namespace A = bfaddr::mapvote;
    uint8_t *gs = (uint8_t *)gs_;
    int i = g_snap_i.load() == 0 ? 1 : 0;
    Snap &s = g_snap[i];
    s.map[0] = s.mod[0] = 0;
    if (uint8_t *setup = *(uint8_t **)A::setupPtr) {           // Setup::getCurrentLevel: a CampaignEntry
        copy_str(s.map, sizeof s.map, setup + A::setupCurLevel);
        copy_str(s.mod, sizeof s.mod, setup + A::setupCurLevel + A::ceModOff);
    }
    s.mode = *(int *)(gs + 0x10);
    s.max  = *(int *)(gs + bfaddr::maxplayers::maxOffset);
    int humans = 0, bots = 0;
    if (void *pm = *(void **)A::playerManager) {               // PlayerManager::getPlayers(): std::list*
        typedef uint8_t *(BF_THISCALL *get_t)(void *);
        typedef bool (BF_THISCALL *ai_t)(void *);
        uint8_t *list = reinterpret_cast<get_t>((*(void ***)pm)[A::pmGetPlayersSlot / 4])(pm);
        struct Node { Node *next, *prev; void *value; };
        Node *head = list ? *(Node **)(list + 4) : nullptr;
        int guard = 0;
        for (Node *it = head ? head->next : nullptr; it && it != head && guard < 1024; it = it->next, ++guard) {
            if (!it->value) continue;
            if (reinterpret_cast<ai_t>((*(void ***)it->value)[A::plIsAISlot / 4])(it->value)) ++bots; else ++humans;
        }
    }
    s.bots = bots;
    s.humans = humans;
    s.t = time(nullptr);
    g_snap_i.store(i);
}
#else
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
#endif

const char *mode_name(int m)
{
    switch (m) { case 1: return "CTF"; case 2: return "Conquest"; case 3: return "TDM";
                 case 4: return "Co-op"; case 5: return "Objective"; }
    return "?";
}
std::atomic<int> g_in_handler{0};
#ifndef _WIN32
uint8_t g_altstack[64 * 1024];
std::atomic<int> g_chained{0};   // signal being passed on to the previous handler (loop guard)
struct sigaction g_old[32];
const int kSigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
#endif

// ---- async-signal-safe output helpers -------------------------------------------------------------------
struct Out {
#ifdef _WIN32
    HANDLE fd; char buf[1024]; int n = 0;
    void flush() { if (n > 0) { DWORD w = 0; WriteFile(fd, buf, (DWORD)n, &w, nullptr); n = 0; } }
#else
    int fd; char buf[1024]; int n = 0;
    void flush() { if (n > 0) { ssize_t r = ::write(fd, buf, n); (void)r; n = 0; } }
#endif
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

#ifndef _WIN32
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
#endif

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

#ifdef _WIN32
// ---- Windows: unhandled-exception filter ------------------------------------------------------------------

// A 4-byte read is safe if the pages are committed and readable (no guard page).
bool readable(uintptr_t a)
{
    for (uintptr_t p = a; ; p = a + 3) {
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((const void *)p, &mbi, sizeof mbi)) return false;
        if (mbi.State != MEM_COMMIT) return false;
        DWORD pr = mbi.Protect;
        if (pr & (PAGE_GUARD | PAGE_NOACCESS)) return false;
        if (!(pr & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                    PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY))) return false;
        if (p == a + 3) return true;
        if (((a + 3) & ~(uintptr_t)0xfff) == (a & ~(uintptr_t)0xfff)) return true;   // same page
    }
}

const char *exc_name(DWORD c)
{
    switch (c) {
    case EXCEPTION_ACCESS_VIOLATION:      return "ACCESS_VIOLATION (bad memory access)";
    case EXCEPTION_STACK_OVERFLOW:        return "STACK_OVERFLOW";
    case EXCEPTION_ILLEGAL_INSTRUCTION:   return "ILLEGAL_INSTRUCTION";
    case EXCEPTION_PRIV_INSTRUCTION:      return "PRIV_INSTRUCTION";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:    return "INT_DIVIDE_BY_ZERO";
    case EXCEPTION_INT_OVERFLOW:          return "INT_OVERFLOW";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:    return "FLT_DIVIDE_BY_ZERO";
    case EXCEPTION_FLT_INVALID_OPERATION: return "FLT_INVALID_OPERATION";
    case EXCEPTION_FLT_OVERFLOW:          return "FLT_OVERFLOW";
    case EXCEPTION_FLT_STACK_CHECK:       return "FLT_STACK_CHECK";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "ARRAY_BOUNDS_EXCEEDED";
    case EXCEPTION_IN_PAGE_ERROR:         return "IN_PAGE_ERROR";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "DATATYPE_MISALIGNMENT";
    case 0xE06D7363:                      return "C++ exception not caught (throw)";
    }
    return "exception";
}

uintptr_t g_exe_lo = 0x400000, g_exe_hi = 0x400000;   // the exe image (SizeOfImage at init)
LPTOP_LEVEL_EXCEPTION_FILTER g_prev = nullptr;        // filter that was there before ours: called after the report

uintptr_t image_size(uintptr_t base)
{
    auto *dos = (const IMAGE_DOS_HEADER *)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return 0;
    auto *nt = (const IMAGE_NT_HEADERS32 *)(base + dos->e_lfanew);
    return nt->OptionalHeader.SizeOfImage;
}

// Loaded modules, listed at crash time (for the marks and the module list).
struct Mod { uintptr_t lo, hi; char name[40]; };
Mod g_mods[192];
int g_nmods = 0;

void list_modules()
{
    g_nmods = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    MODULEENTRY32 me; me.dwSize = sizeof me;
    for (BOOL ok = Module32First(snap, &me); ok && g_nmods < (int)(sizeof g_mods / sizeof g_mods[0]);
         ok = Module32Next(snap, &me)) {
        Mod &m = g_mods[g_nmods++];
        m.lo = (uintptr_t)me.modBaseAddr; m.hi = m.lo + me.modBaseSize;
        snprintf(m.name, sizeof m.name, "%s", me.szModule);
    }
    CloseHandle(snap);
}

// Mark a value that points into code: the exe, our dll or another module.
bool put_code_ref(Out &o, uintptr_t v)
{
    if (v >= g_exe_lo && v < g_exe_hi) { o.s("  exe "); o.hex(v); return true; }
    if (g_so_lo && v >= g_so_lo && v < g_so_hi) { o.s("  dll+"); o.hex(v - g_so_lo, 6); return true; }
    for (int i = 0; i < g_nmods; ++i)
        if (v >= g_mods[i].lo && v < g_mods[i].hi && !(g_mods[i].lo == g_exe_lo)) {
            o.s("  "); o.s(g_mods[i].name); o.ch('+'); o.hex(v - g_mods[i].lo, 6); return true;
        }
    return false;
}

LONG WINAPI filter(EXCEPTION_POINTERS *ep)
{
    if (g_in_handler.exchange(1)) return EXCEPTION_CONTINUE_SEARCH;   // crashed inside the report: give up
    HANDLE fd = CreateFileA("bf42patch_crash.txt", FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (fd != INVALID_HANDLE_VALUE) {
        list_modules();
        static Out o; o.fd = fd; o.n = 0;                 // static: little stack left after a stack overflow
        const EXCEPTION_RECORD *er = ep ? ep->ExceptionRecord : nullptr;
        o.s("\n==================== " BF42PATCH_NAME " crash report ====================\n");
        o.s("time   : "); put_time(o, time(nullptr)); o.ch('\n');
        o.s("build  : " BF42PATCH_NAME " " BF42PATCH_VERSION " (Windows), built "); o.s(BF42PATCH_BUILD); o.ch('\n');
        o.s("crash  : ");
        if (er) {
            o.hex(er->ExceptionCode); o.ch(' '); o.s(exc_name(er->ExceptionCode));
            if ((er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || er->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
                er->NumberParameters >= 2) {
                ULONG_PTR k = er->ExceptionInformation[0];
                o.s(k == 0 ? "  reading " : k == 1 ? "  writing " : k == 8 ? "  executing " : "  at ");
                o.hex((uintptr_t)er->ExceptionInformation[1]);
            }
            o.s("  at "); o.hex((uintptr_t)er->ExceptionAddress); put_code_ref(o, (uintptr_t)er->ExceptionAddress);
        } else o.s("?");
        o.ch('\n');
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
        if (ep && ep->ContextRecord) {
            const CONTEXT *c = ep->ContextRecord;
            eip = c->Eip; esp = c->Esp; ebp = c->Ebp;
            o.s("\n---- registers ----\n");
            o.s("eip "); o.hex(eip); put_code_ref(o, eip); o.ch('\n');
            o.s("eax "); o.hex(c->Eax); o.s("  ebx "); o.hex(c->Ebx);
            o.s("  ecx "); o.hex(c->Ecx); o.s("  edx "); o.hex(c->Edx); o.ch('\n');
            o.s("esi "); o.hex(c->Esi); o.s("  edi "); o.hex(c->Edi);
            o.s("  ebp "); o.hex(ebp); o.s("  esp "); o.hex(esp); o.ch('\n');
        }
        o.flush();

        o.s("\n---- backtrace (frame pointers) ----\n");
        o.s("#0 "); o.hex(eip); put_code_ref(o, eip); o.ch('\n');
        uintptr_t fp = ebp;
        for (int i = 1; i < 32 && fp && (fp & 3) == 0 && readable(fp) && readable(fp + 4); ++i) {
            uintptr_t next = *(const uintptr_t *)fp, ret = *(const uintptr_t *)(fp + 4);
            o.s("#"); o.dec(i); o.ch(' '); o.hex(ret); put_code_ref(o, ret); o.ch('\n');
            if (next <= fp) break;
            fp = next;
        }
        o.flush();

        if (esp) {
            o.s("\n---- stack from esp (code addresses marked) ----\n");
            for (int i = 0; i < 256; ++i) {
                uintptr_t a = esp + (uintptr_t)i * 4, v;
                if (!readable(a)) { o.s("(end of readable stack)\n"); break; }
                v = *(const uintptr_t *)a;
                o.s("esp+"); o.hex((uintptr_t)i * 4, 3); o.ch(' '); o.hex(v);
                put_code_ref(o, v); o.ch('\n');
            }
            o.flush();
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

        o.s("\n---- loaded modules ----\n");
        for (int i = 0; i < g_nmods; ++i) {
            o.hex(g_mods[i].lo); o.ch('-'); o.hex(g_mods[i].hi); o.ch(' '); o.s(g_mods[i].name); o.ch('\n');
        }
        o.s("==================== end of report ====================\n");
        o.flush();
        CloseHandle(fd);
    }
    g_in_handler.store(0);
    // Let the crash continue as before: the filter that was there before ours, or the default.
    if (g_prev) return g_prev(ep);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* first = at start. Later (ensure): a filter someone set over ours becomes
 * the previous one (called after our report) and ours goes first again. */
void install(bool first)
{
    LPTOP_LEVEL_EXCEPTION_FILTER cur = SetUnhandledExceptionFilter(filter);
    if (cur == filter) return;
    if (cur) g_prev = cur;
    if (!first) {
        static bool s_said = false;
        if (!s_said) {
            s_said = true;
            gprintf("[crashlog] another exception filter was set over ours: ours goes first again and calls it\n");
        }
    }
}
#else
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
#endif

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
#ifdef _WIN32
    if (ok) ok = MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;   // rename() does not replace on Windows
    if (!ok) {
#else
    if (!ok || rename(tmp, path) != 0) {
#endif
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

#ifdef _WIN32
    HMODULE self = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(void *)&crashlog::init, &self) && self) {
        g_so_lo = (uintptr_t)self;
        g_so_hi = g_so_lo + image_size(g_so_lo);
        if (!GetModuleFileNameA(self, g_so_path, sizeof g_so_path)) snprintf(g_so_path, sizeof g_so_path, "bf42patch.dll");
    }
    if (HMODULE exe = GetModuleHandleA(nullptr)) { g_exe_lo = (uintptr_t)exe; g_exe_hi = g_exe_lo + image_size(g_exe_lo); }
    install(true);
#else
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
#endif
    g_on.store(true);
    gprintf("[crashlog] crash report: on (bf42patch_crash.txt in the server folder, build %s)\n", BF42PATCH_BUILD);
}

void ensure(void *gs)
{
    static unsigned n = 0;
    if (!g_on.load(std::memory_order_relaxed)) return;
#ifdef _WIN32
    if (n == 0) {   // room on the game thread's stack for the report after a stack overflow (Vista and later)
        typedef BOOL (WINAPI *sg_t)(PULONG);
        if (auto sg = (sg_t)(void *)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetThreadStackGuarantee")) {
            ULONG sz = 32 * 1024; sg(&sz);
        }
    }
    if ((n % 2000) == 0) install(n == 0);
#else
    if ((n % 2000) == 0) install(false);
    g_chained.store(0, std::memory_order_relaxed);   // a handler we passed to may have jumped back (recovered)
#endif
    if ((n % 100) == 0 && gs) snapshot(gs);          // every ~100 frames: map, mod, players
    ++n;
}

} // namespace crashlog
