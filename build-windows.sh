#!/bin/sh
#
# bf42patch Windows build: compiles src/ into bf42patch.dll and the loader
# winmm.dll, for BF1942_w32ded.exe (32-bit).
#
# Needs MinGW-w64 for 32-bit Windows:
#   Linux (Debian/Ubuntu): apt install g++-mingw-w64-i686   (cross compiler;
#                          the i686-w64-mingw32-g++-posix variant is used)
#   Windows: MSYS2, "MINGW32" shell: pacman -S mingw-w64-i686-gcc, then CXX=g++
#
# Adding a feature to Windows? Add its .cpp to SOURCES below, once all of its
# addresses are in src/windows/addresses.h.
#
# Flags:
#   -O0 -g -fno-omit-frame-pointer   same reasons as in build-linux.sh (hooks
#                                    and trampolines; readable crash stacks)
#   -ftoplevel-reorder               top-level asm stubs first: a stub's ".text"
#                                    (COFF has no .pushsection) must not leave
#                                    the variables after it in .text (read-only)
#   -static -static-libgcc -static-libstdc++
#                                    no MinGW runtime DLLs to ship
#   --dynamicbase --nxcompat         ASLR and DEP markers for our DLLs
#
# Usage:  sh build-windows.sh          -> build/windows/bf42patch.dll, winmm.dll
#         CXX=g++ sh build-windows.sh  -> another compiler name (MSYS2 MINGW32)

set -eu

HERE="$(cd "$(dirname "$0")" && pwd)"
BUILD="$HERE/build/windows"
# The "posix" thread model is needed (std::thread, std::mutex).
if [ -z "${CXX:-}" ]; then
    if command -v i686-w64-mingw32-g++-posix >/dev/null; then CXX=i686-w64-mingw32-g++-posix
    else CXX=i686-w64-mingw32-g++; fi
fi

SOURCES="
windows/main.cpp
windows/platform.cpp
windows/console_bridge.cpp
common/conf_watch.cpp
common/config.cpp
common/default_conf.cpp
common/hook.cpp
common/util.cpp
features/chat.cpp
features/net.cpp
features/joinspeed.cpp
features/artfix.cpp
features/aifix.cpp
features/emitter.cpp
features/timer.cpp
features/spectator.cpp
features/serverconsole.cpp
features/plusver.cpp
features/listplayers.cpp
features/maxplayers.cpp
features/plustags.cpp
features/mapvote.cpp
features/latency.cpp
features/ctffix.cpp
features/flagfix.cpp
features/killcredit.cpp
features/netfix.cpp
features/crashlog.cpp
features/stability.cpp
"

command -v "$CXX" >/dev/null || { echo "[build] ERROR: $CXX not found (see the top of this file)" >&2; exit 1; }
mkdir -p "$BUILD"

# The built-in conf: bf42patch.conf as a C++ raw string.
{ printf 'R"BF42CONF('; cat "$HERE/bf42patch.conf"; printf ')BF42CONF"\n'; } > "$BUILD/default_conf.inc"

# The loader's winmm exports: one thunk per function (jmp to the real one),
# the name table, and the .def file with the same ordinals as the system DLL.
EXPORTS="$HERE/src/windows/loader/winmm_exports.txt"
awk 'BEGIN { n = 0 }
    /^#/ || NF != 2 { next }
    { ord[n] = $1; name[n] = $2; n++ }
    END {
        print "    .text"
        for (i = 0; i < n; i++)
            printf ".globl _bfw_%s\n_bfw_%s: jmp *_bfw_real+%d\n", name[i], name[i], i * 4
        print "    .data"
        print ".globl _bfw_real"
        printf "_bfw_real: .fill %d,4,0\n", n
        print ".globl _bfw_count"
        printf "_bfw_count: .long %d\n", n
        print "    .section .rdata,\"dr\""
        for (i = 0; i < n; i++) printf "bfw_str%d: .asciz \"%s\"\n", i, name[i]
        print "    .align 4"
        print ".globl _bfw_names"
        printf "_bfw_names:"
        for (i = 0; i < n; i++) printf "%s bfw_str%d", (i ? "," : " .long"), i
        print ""
    }' "$EXPORTS" > "$BUILD/winmm_thunks.S"
awk '
    BEGIN { print "LIBRARY winmm.dll"; print "EXPORTS" }
    /^#/ || NF != 2 { next }
    { printf "    %s=bfw_%s @%s\n", $2, $2, $1 }' "$EXPORTS" > "$BUILD/winmm.def"

cd "$HERE/src"

# shellcheck disable=SC2086
"$CXX" -shared -O0 -ftoplevel-reorder -g -fno-omit-frame-pointer -std=c++17 \
    -Wformat -Wformat-security -Werror=format-security \
    -I"$BUILD" -Icommon -Iwindows -Ifeatures \
    -o "$BUILD/bf42patch.dll" $SOURCES \
    -static -static-libgcc -static-libstdc++ \
    -Wl,--dynamicbase,--nxcompat
echo "[build] built $BUILD/bf42patch.dll"

"$CXX" -shared -O1 -s -std=c++17 \
    -o "$BUILD/winmm.dll" windows/loader/winmm.cpp "$BUILD/winmm_thunks.S" "$BUILD/winmm.def" \
    -static -static-libgcc -static-libstdc++ \
    -Wl,--dynamicbase,--nxcompat
echo "[build] built $BUILD/winmm.dll"
