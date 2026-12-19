#pragma once
/*
 * bf42patch — A GAME std::string ON THE STACK (Windows)
 *
 * The Windows server uses the Microsoft std::string (28 bytes), whose code is
 * in BFCPRT.dll. Instead of copying that layout, this calls the game's own
 * constructor and destructor through the exe's import table, so allocation and
 * freeing always match. Same interface as linux/engine_string.h.
 */

#include "addresses.h"
#include "engine.h"     // BF_THISCALL

#include <cstddef>
#include <cstring>

class EngineString {
public:
    /* At most `max` characters of `text` (default 63, one chat line). */
    explicit EngineString(const char *text, std::size_t max = 63)
    {
        char buf[256];
        std::size_t n = std::strlen(text);
        if (n > max) n = max;
        if (n > sizeof buf - 1) n = sizeof buf - 1;
        std::memcpy(buf, text, n);
        buf[n] = '\0';
        using ctor_fn = void *(BF_THISCALL *)(void *self, const char *s);
        (*reinterpret_cast<ctor_fn *>(bfaddr::engine::stringCtorImport))(obj_, buf);
    }
    ~EngineString()
    {
        using dtor_fn = void (BF_THISCALL *)(void *self);
        (*reinterpret_cast<dtor_fn *>(bfaddr::engine::stringDtorImport))(obj_);
    }
    EngineString(const EngineString &) = delete;
    EngineString &operator=(const EngineString &) = delete;

    /* Pass this where the game wants a `std::string const&`. */
    void *ref() { return obj_; }

private:
    alignas(8) unsigned char obj_[32];   /* sizeof(std::string) = 28 */
};
