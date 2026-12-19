/*
 * bf42patch — LINUX PLATFORM LAYER
 *
 * The OS-specific helpers declared in common/util.h.
 */

#include "util.h"

#include <cstdlib>
#include <sys/mman.h>

void env_set(const char *name, const char *value) { setenv(name, value, 1); }
void env_unset(const char *name) { unsetenv(name); }

int set_prot(std::uintptr_t addr, std::size_t len, int prot)
{
    std::uintptr_t page = addr & ~static_cast<std::uintptr_t>(0xfff);
    std::uintptr_t end  = (addr + len + 0xfff) & ~static_cast<std::uintptr_t>(0xfff);
    return mprotect(reinterpret_cast<void *>(page), end - page, prot);
}
