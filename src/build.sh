#!/bin/sh
#
# bf42patch build — compiles the sources into bf42patch.so
#
# Adding a source file? Add its .cpp to SOURCES below. That is the only edit.
#
# Each flag matters:
#   -m32                    the server is 32-bit; the .so must match
#   -O0                     the patch writes 5-byte jmps over live function
#                           prologues and takes the addresses of hook functions;
#                           optimisation could inline or reorder and break the
#                           trampolines. Do not raise this.
#   -g -fno-omit-frame-pointer
#                           debug symbols + frame pointers, so gdb can produce a
#                           readable backtrace when the server crashes
#   -D_GNU_SOURCE           RTLD_NEXT, for the __libc_start_main interposer
#   -pthread / -lpthread    the config-watcher and eviction threads
#   -ldl                    dlsym, for the interposer
#   -fstack-protector-strong, -Wformat-security (an error)
#                           hardening: stack overwrite checks, no non-literal
#                           printf formats
#   -z relro -z now         full RELRO: the GOT is read-only after loading
#   -z noexecstack          non-executable stack marker for this .so
#   The hook thunks in inline asm use absolute addresses, so the linker warns
#   "creating DT_TEXTREL": expected. ld.so makes the code writable only while
#   it loads the .so.
#
# Usage:  sh build.sh                  -> builds ./bf42patch.so and copies it
#                                          to the parent folder (../bf42patch.so)
#         OUT=/path/to/bf42patch.so sh build.sh   -> custom build output
#         COPY_TO=/some/dir sh build.sh           -> copy somewhere else
#         COPY_TO= sh build.sh                    -> no copy
#
# Build it ON THE SERVER: the .so must match that machine's libc and loader.

set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${OUT:-$HERE/bf42patch.so}"            # build output (next to the sources)
COPY_TO="${COPY_TO-$(dirname "$HERE")}"      # then copied here: one folder up (unset); set but empty = no copy

SOURCES="
bf42patch.cpp
chat.cpp
timer.cpp
spectator.cpp
latency.cpp
killcredit.cpp
joinspeed.cpp
aifix.cpp
mapvote.cpp
plusver.cpp
artfix.cpp
emitter.cpp
net.cpp
netdiag.cpp
netfix.cpp
ctffix.cpp
flagfix.cpp
listplayers.cpp
maxplayers.cpp
crashlog.cpp
stability.cpp
plustags.cpp
serverconsole.cpp
util.cpp
config.cpp
"

cd "$HERE"

command -v g++ >/dev/null || { echo "[build] ERROR: g++ not found" >&2; exit 1; }

# shellcheck disable=SC2086
g++ -m32 -shared -fPIC -O0 -g -fno-omit-frame-pointer -std=c++17 \
    -D_GNU_SOURCE -pthread \
    -fstack-protector-strong -Wformat -Wformat-security -Werror=format-security \
    -o "$OUT" $SOURCES \
    -ldl -lpthread \
    -Wl,-z,relro,-z,now -Wl,-z,noexecstack

echo "[build] built $OUT"

if [ -n "$COPY_TO" ]; then
    cp -f "$OUT" "$COPY_TO/bf42patch.so"
    echo "[build] copied to $COPY_TO/bf42patch.so"
fi
