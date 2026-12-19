#pragma once
/*
 * bf42patch — A SERVER CONSOLE COMMAND
 *
 * The platform-independent part of a console command: its name, argument
 * range, the parsed arguments and run(). The game's console needs its own
 * ConsoleObject class (a different layout on Linux and Windows); the bridge
 * (linux/console_bridge.cpp, windows/console_bridge.cpp) wraps each Command
 * in one of those. See serverconsole.h for how to add a command.
 */

#include <cerrno>
#include <cstddef>
#include <cstdlib>
#include <cstring>

class Command {
public:
    Command(const char *object, const char *method, int minArgs, int maxArgs)
        : object(object), method(method), min_args(minArgs), max_args(maxArgs)
    {
        for (int i = 0; i < 10; ++i) { arg_desc[i] = "std::string"; arg_c_[i] = ""; }
    }
    virtual ~Command() = default;

    /* Override this. The arguments are already parsed; do the work. */
    virtual void run(int argc) = 0;

    const char *object;          /* "patch" in patch.privatemessage */
    const char *method;          /* "privatemessage"                */
    int         min_args, max_args;
    const char *arg_desc[10];    /* the console's usage line        */

    /* Describe an argument for the console's usage line, e.g.
     *     set_arg_desc(0, "int"); set_arg_desc(1, "string");
     * -> "patch.privatemessage  int string -> void" */
    void set_arg_desc(int i, const char *desc) { if (i >= 0 && i < 10 && desc) arg_desc[i] = desc; }

    /* ── for the bridge: one command line ── */
    void set_arg(int idx, const char *s)
    {
        if (idx < 0 || idx >= 10) return;
        std::strncpy(arg_buf_[idx], s ? s : "", sizeof arg_buf_[idx] - 1);
        arg_buf_[idx][sizeof arg_buf_[idx] - 1] = '\0';
        arg_c_[idx] = arg_buf_[idx];
    }
    void execute(int argc) { argc_ = argc; run(argc); }

    /* ── helpers for run() ── */

    /* The i-th argument (0-based) as a C string, or "" if out of range. */
    const char *arg_str(int i) const { return (i >= 0 && i < argc_ && i < 10) ? arg_c_[i] : ""; }

    /* Strict integer parse of the i-th argument: at least one digit, no
     * trailing junk, no overflow. (atoi would turn junk into 0, so
     * "patch.privatemessage dfss 2" would message player 0.) */
    bool arg_int(int i, int *out) const
    {
        const char *s = arg_str(i);
        if (!s || !*s) return false;
        char *end = nullptr;
        errno = 0;
        long v = std::strtol(s, &end, 10);
        if (end == s) return false;
        while (*end == ' ' || *end == '\t') ++end;
        if (*end) return false;
        if (errno == ERANGE || v < -2147483647L - 1 || v > 2147483647L) return false;
        *out = static_cast<int>(v);
        return true;
    }

    /* Arguments [from..argc) joined with single spaces into `buf`, so a
     * command can take a free-text tail (a chat message) without quotes. */
    const char *arg_tail(int from, char *buf, std::size_t n) const
    {
        buf[0] = '\0';
        std::size_t used = 0;
        for (int i = from; i < argc_; ++i) {
            const char *w = arg_str(i);
            std::size_t wl = std::strlen(w);
            if (used && used + 1 < n) buf[used++] = ' ';
            if (used + wl >= n) wl = (used < n - 1) ? (n - 1 - used) : 0;
            std::memcpy(buf + used, w, wl);
            used += wl;
            buf[used] = '\0';
            if (used >= n - 1) break;
        }
        return buf;
    }

private:
    int         argc_ = 0;
    char        arg_buf_[10][240];
    const char *arg_c_[10];
};

namespace console_bridge {

/* Register the commands with the game's console (per platform). Returns the
 * number registered. */
int install(Command *const *cmds, int count);

}
