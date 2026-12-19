#!/bin/sh
#
# bf42patch Linux build: compiles src/ into bf42patch.so
#
# Adding a source file? Add it to SOURCES below. A feature that also builds for
# Windows goes in build-windows.sh too.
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
# Usage:  sh build-linux.sh                   -> build/linux/bf42patch.so
#         OUT=/path/to/bf42patch.so sh build-linux.sh   -> custom build output
#         COPY_TO=/server/dir sh build-linux.sh        -> also copy it there
#
# Build it ON THE SERVER: the .so must match that machine's libc and loader.

set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="$HERE/build/linux"
OUT="${OUT:-$BUILD/bf42patch.so}"
COPY_TO="${COPY_TO-}"

SOURCES="
linux/main.cpp
linux/platform.cpp
linux/console_bridge.cpp
common/config.cpp
common/default_conf.cpp
common/hook.cpp
common/util.cpp
features/chat.cpp
features/timer.cpp
features/spectator.cpp
features/latency.cpp
features/killcredit.cpp
features/joinspeed.cpp
features/aifix.cpp
features/mapvote.cpp
features/plusver.cpp
features/artfix.cpp
features/emitter.cpp
features/net.cpp
features/netdiag.cpp
features/netfix.cpp
features/ctffix.cpp
features/flagfix.cpp
features/listplayers.cpp
features/maxplayers.cpp
features/crashlog.cpp
features/stability.cpp
features/plustags.cpp
features/serverconsole.cpp
"

mkdir -p "$BUILD" "$(dirname "$OUT")"

# The built-in conf: bf42patch.conf as a C++ raw string.
{ printf 'R"BF42CONF('; cat "$HERE/bf42patch.conf"; printf ')BF42CONF"\n'; } > "$BUILD/default_conf.inc"

cd "$HERE/src"

command -v g++ >/dev/null || { echo "[build] ERROR: g++ not found" >&2; exit 1; }

# shellcheck disable=SC2086
g++ -m32 -shared -fPIC -O0 -g -fno-omit-frame-pointer -std=c++17 \
    -D_GNU_SOURCE -pthread \
    -fstack-protector-strong -Wformat -Wformat-security -Werror=format-security \
    -I"$BUILD" -Icommon -Ilinux -Ifeatures \
    -o "$OUT" $SOURCES \
    -ldl -lpthread \
    -Wl,-z,relro,-z,now -Wl,-z,noexecstack

echo "[build] built $OUT"

if [ -n "$COPY_TO" ]; then
    cp -f "$OUT" "$COPY_TO/bf42patch.so.new" && mv -f "$COPY_TO/bf42patch.so.new" "$COPY_TO/bf42patch.so"
    echo "[build] copied to $COPY_TO/bf42patch.so"
fi
