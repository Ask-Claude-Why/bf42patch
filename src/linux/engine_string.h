#pragma once
/*
 * bf42patch — A GAME std::string ON THE STACK (Linux)
 *
 * The Linux server was built with an old GCC: a std::string is one pointer to
 * the characters, with { length, capacity, refcount } just before them. The
 * game only reads strings we pass, so a stack copy with a huge refcount (never
 * freed) is enough. Same interface as windows/engine_string.h.
 */

#include <cstddef>
#include <cstdint>
#include <cstring>

class EngineString {
public:
    /* At most `max` characters of `text` (default 63, one chat line). */
    explicit EngineString(const char *text, std::size_t max = 63)
    {
        std::size_t n = std::strlen(text);
        if (n > max) n = max;
        if (n > sizeof data_ - 1) n = sizeof data_ - 1;
        length_   = static_cast<std::uint32_t>(n);
        capacity_ = sizeof data_ - 1;
        refcount_ = 0x7FFFFFFF;
        std::memcpy(data_, text, n);
        data_[n] = '\0';
        ptr_ = data_;
    }
    EngineString(const EngineString &) = delete;
    EngineString &operator=(const EngineString &) = delete;

    /* Pass this where the game wants a `std::string const&`. */
    void *ref() { return &ptr_; }

private:
    char         *ptr_;
    std::uint32_t length_;
    std::uint32_t capacity_;
    std::int32_t  refcount_;
    char          data_[256];
};
