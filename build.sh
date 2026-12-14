#!/bin/sh
# Cross-compile for Windows x64 with mingw-w64 (macOS: brew install mingw-w64, Linux: apt install mingw-w64).
# Output: bin/razer-tray.exe (tray app), bin/razerctl.exe (console tool), bin/tools/*.exe (research/test helpers)
set -eu
cd "$(dirname "$0")"
CC=${CC:-x86_64-w64-mingw32-gcc}
CFLAGS="-O2 -Wall -Wextra -static -s"
LIBS="-lhid -lsetupapi -lcfgmgr32"
mkdir -p bin/tools

$CC $CFLAGS -municode -mwindows -o bin/razer-tray.exe \
    src/razer-tray.c src/razer.c src/games.c src/nvdrs.c src/icon.c $LIBS -lgdi32 -lshell32 -luser32 -ladvapi32
$CC $CFLAGS -o bin/razerctl.exe src/razerctl.c src/razer.c src/games.c src/nvdrs.c $LIBS

$CC $CFLAGS -o bin/tools/nvdrs-dump.exe tools/nvdrs-dump.c src/nvdrs.c
$CC $CFLAGS -Wno-pedantic -o bin/tools/nvdrs-settings.exe tools/nvdrs-settings.c
$CC $CFLAGS -municode -mwindows -o bin/tools/fakegame.exe tools/fakegame.c
$CC $CFLAGS -o bin/tools/iconpreview.exe tools/iconpreview.c src/icon.c -lgdi32

ls -la bin/*.exe
