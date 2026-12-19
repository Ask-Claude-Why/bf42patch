/*
 * bf42patch — WINDOWS LOADER (winmm.dll)
 *
 * Windows has no LD_PRELOAD. BF1942_w32ded.exe imports winmm.dll, and Windows
 * loads a DLL with that name from the exe's own folder first. This winmm.dll
 * goes there:
 *
 *   1. Every winmm function is passed on to the real winmm.dll in the system
 *      folder (thunks made by build-windows.sh from winmm_exports.txt).
 *   2. In BF1942_w32ded.exe only (not in DedicatedServer.exe or other
 *      programs), the libraries listed in preload.config (next to the exe, one
 *      per line, # for comments) are loaded, just like the Linux launcher.
 *
 * The libraries are not loaded from DllMain (Windows holds its loader lock
 * there): the exe's entry point gets a jump to load_preloads(), which puts
 * the entry point's bytes back, loads the libraries and then runs the entry
 * point as normal. That is before the game's own startup code, like a
 * preloaded library's constructor on Linux.
 */

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
/* From the generated thunks (build/windows/winmm_thunks.S). */
extern void       *bfw_real[];          /* the real functions, filled in below */
extern const char *const bfw_names[];   /* their names, same order */
extern const int   bfw_count;

/* Entry-point hook (asm below). */
void        bfw_entry_stub();
void       *bfw_entry = nullptr;        /* the exe's entry point */
void        bfw_load_preloads();
}

namespace {

unsigned char g_saved[5];               /* the entry point's first bytes */

/* A winmm function this Windows version does not have. Nothing in the game
 * calls those; this only keeps the pointer valid. */
extern "C" unsigned bfw_missing() { return 1; /* MMSYSERR_ERROR */ }

void log(const char *fmt, const char *a = "", unsigned long b = 0)
{
    std::printf(fmt, a, b);
    std::fflush(stdout);
}

bool load_real_winmm()
{
    char path[MAX_PATH];
    UINT n = GetSystemDirectoryA(path, MAX_PATH);   /* SysWOW64 for a 32-bit process */
    if (n == 0 || n + 12 >= MAX_PATH) return false;
    std::strcat(path, "\\winmm.dll");
    HMODULE real = LoadLibraryA(path);
    if (!real) return false;
    for (int i = 0; i < bfw_count; ++i) {
        FARPROC p = GetProcAddress(real, bfw_names[i]);
        bfw_real[i] = p ? reinterpret_cast<void *>(p) : reinterpret_cast<void *>(&bfw_missing);
    }
    return true;
}

/* The folder of the exe, with a trailing backslash. */
void exe_dir(char *out, size_t n)
{
    DWORD len = GetModuleFileNameA(nullptr, out, (DWORD)n);
    if (len == 0 || len >= n) { out[0] = '\0'; return; }
    char *slash = std::strrchr(out, '\\');
    if (slash) slash[1] = '\0'; else out[0] = '\0';
}

bool is_game_server()
{
    char path[MAX_PATH];
    DWORD len = GetModuleFileNameA(nullptr, path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;
    const char *base = std::strrchr(path, '\\');
    base = base ? base + 1 : path;
    return lstrcmpiA(base, "BF1942_w32ded.exe") == 0;
}

bool hook_entry_point()
{
    auto *base = reinterpret_cast<unsigned char *>(GetModuleHandleA(nullptr));
    auto *dos  = reinterpret_cast<IMAGE_DOS_HEADER *>(base);
    auto *nt   = reinterpret_cast<IMAGE_NT_HEADERS32 *>(base + dos->e_lfanew);
    auto *entry = base + nt->OptionalHeader.AddressOfEntryPoint;
    bfw_entry = entry;

    DWORD old;
    if (!VirtualProtect(entry, sizeof g_saved, PAGE_EXECUTE_READWRITE, &old)) return false;
    std::memcpy(g_saved, entry, sizeof g_saved);
    entry[0] = 0xE9;                                        /* jmp bfw_entry_stub */
    LONG rel = (LONG)(reinterpret_cast<uintptr_t>(&bfw_entry_stub) - (reinterpret_cast<uintptr_t>(entry) + 5));
    std::memcpy(entry + 1, &rel, 4);
    VirtualProtect(entry, sizeof g_saved, old, &old);
    FlushInstructionCache(GetCurrentProcess(), entry, sizeof g_saved);
    return true;
}

} // namespace

/* Runs once, on the main thread, in place of the exe's entry point. */
extern "C" void bfw_load_preloads()
{
    auto *entry = static_cast<unsigned char *>(bfw_entry);
    DWORD old;
    VirtualProtect(entry, sizeof g_saved, PAGE_EXECUTE_READWRITE, &old);
    std::memcpy(entry, g_saved, sizeof g_saved);
    VirtualProtect(entry, sizeof g_saved, old, &old);
    FlushInstructionCache(GetCurrentProcess(), entry, sizeof g_saved);

    char dir[MAX_PATH], conf[MAX_PATH + 32];
    exe_dir(dir, sizeof dir);
    std::snprintf(conf, sizeof conf, "%spreload.config", dir);
    FILE *f = std::fopen(conf, "r");
    if (!f) { log("[loader] no preload.config next to the exe, nothing loaded\n"); return; }

    char line[MAX_PATH];
    while (std::fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') ++s;
        char *e = s + std::strlen(s);
        while (e > s && (e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t')) *--e = '\0';
        if (*s == '\0' || *s == '#') continue;

        char path[MAX_PATH * 2];
        const bool absolute = (s[0] && s[1] == ':') || s[0] == '\\' || s[0] == '/';
        std::snprintf(path, sizeof path, "%s%s", absolute ? "" : dir, s);
        if (LoadLibraryA(path)) log("[loader] loaded %s\n", s);
        else                    log("[loader] could not load %s (error %lu)\n", s, GetLastError());
    }
    std::fclose(f);
}

/* Entry-point stub: keep every register, load the libraries, then continue
 * at the (restored) entry point as if nothing happened. */
__asm__(
    ".text\n"
    ".globl _bfw_entry_stub\n"
    "_bfw_entry_stub:\n"
    "    pushal\n"
    "    pushfl\n"
    "    call _bfw_load_preloads\n"
    "    popfl\n"
    "    popal\n"
    "    jmp *_bfw_entry\n");

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        if (!load_real_winmm()) return FALSE;       /* without it the game cannot run */
        if (is_game_server() && !hook_entry_point())
            log("[loader] could not hook the entry point, nothing loaded\n");
    }
    return TRUE;
}
