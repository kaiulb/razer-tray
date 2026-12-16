#!/bin/sh
# Cross-compile for Windows x64 with mingw-w64.
#   macOS: brew install mingw-w64      Linux: apt install mingw-w64
#   Windows (MSYS2 MINGW64 shell): pacman -S mingw-w64-x86_64-gcc, then CC=gcc WINDRES=windres ./build.sh
# Output: bin/razer-tray.exe (tray app), bin/razerctl.exe (console tool), bin/tools/*.exe (research/test helpers)
# EXTRA_CFLAGS is appended (CI: -Werror). Unit tests run on the host compiler: tests/run.sh
set -eu
cd "$(dirname "$0")"
CC=${CC:-x86_64-w64-mingw32-gcc}
WINDRES=${WINDRES:-x86_64-w64-mingw32-windres}
# hardening: stack canaries, checked libc calls, ASLR (64-bit), DEP
HARDEN="-fstack-protector-strong -D_FORTIFY_SOURCE=2 -Wl,--dynamicbase,--nxcompat,--high-entropy-va"
CFLAGS="-O2 -Wall -Wextra $HARDEN -static -s ${EXTRA_CFLAGS:-}"
LIBS="-lhid -lsetupapi -lcfgmgr32 -ladvapi32"
CORE="src/razer.c src/razer_proto.c src/games.c src/gamelist.c src/nvdrs.c"
mkdir -p bin/tools

$WINDRES -I res res/razer-tray.rc -O coff -o bin/razer-tray.res
$WINDRES -I res res/razerctl.rc -O coff -o bin/razerctl.res

# the six programs are independent: build them in parallel, fail if any fails
pids=""
bg() { "$@" & pids="$pids $!"; }
bg $CC $CFLAGS -municode -mwindows -o bin/razer-tray.exe \
    src/razer-tray.c src/icon.c $CORE bin/razer-tray.res $LIBS -lgdi32 -lshell32 -luser32 -ladvapi32
bg $CC $CFLAGS -o bin/razerctl.exe src/razerctl.c $CORE bin/razerctl.res $LIBS
bg $CC $CFLAGS -o bin/tools/nvdrs-dump.exe tools/nvdrs-dump.c src/nvdrs.c
bg $CC $CFLAGS -Wno-pedantic -o bin/tools/nvdrs-settings.exe tools/nvdrs-settings.c
bg $CC $CFLAGS -municode -mwindows -o bin/tools/fakegame.exe tools/fakegame.c
bg $CC $CFLAGS -o bin/tools/iconpreview.exe tools/iconpreview.c src/icon.c -lgdi32
fail=0
for p in $pids; do wait "$p" || fail=1; done
[ "$fail" = 0 ] || { echo "build failed" >&2; exit 1; }

rm -f bin/*.res
ls -la bin/*.exe
