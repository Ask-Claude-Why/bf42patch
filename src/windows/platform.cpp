/*
 * bf42patch — WINDOWS PLATFORM LAYER
 *
 * The OS-specific helpers declared in common/util.h.
 */

#include "util.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

void env_set(const char *name, const char *value) { _putenv_s(name, value); }
void env_unset(const char *name) { _putenv_s(name, ""); }

int set_prot(std::uintptr_t addr, std::size_t len, int prot)
{
    DWORD p;
    const bool w = prot & PROT_WRITE, x = prot & PROT_EXEC, r = prot & PROT_READ;
    if (x)      p = w ? PAGE_EXECUTE_READWRITE : (r ? PAGE_EXECUTE_READ : PAGE_EXECUTE);
    else if (w) p = PAGE_READWRITE;
    else if (r) p = PAGE_READONLY;
    else        p = PAGE_NOACCESS;

    std::uintptr_t page = addr & ~static_cast<std::uintptr_t>(0xfff);
    std::uintptr_t end  = (addr + len + 0xfff) & ~static_cast<std::uintptr_t>(0xfff);
    DWORD old;
    if (!VirtualProtect(reinterpret_cast<void *>(page), end - page, p, &old)) return -1;
    if (x) FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void *>(page), end - page);
    return 0;
}

/* bf42patch.log next to the exe, opened on the first line (appended, with a
 * start line, so earlier runs stay readable). */
void log_file_write(const char *fmt, va_list ap)
{
    static FILE *f = nullptr;
    static bool  tried = false;
    if (!tried) {
        tried = true;
        char path[MAX_PATH];
        DWORD len = GetModuleFileNameA(nullptr, path, MAX_PATH);
        char *slash = (len && len < MAX_PATH) ? std::strrchr(path, '\\') : nullptr;
        if (slash && (slash - path) + 16 < MAX_PATH) {
            std::strcpy(slash + 1, "bf42patch.log");
            f = std::fopen(path, "a");
            if (f) {
                std::time_t now = std::time(nullptr);
                char when[32];
                std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", std::localtime(&now));
                std::fprintf(f, "---- server start %s ----\n", when);
            }
        }
    }
    if (!f) return;
    std::vfprintf(f, fmt, ap);
    std::fflush(f);
}
