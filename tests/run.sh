#!/bin/sh
# Unit tests for the portable logic (tests/unit.c): host compiler, no Windows, no hardware.
#   HOSTCC=clang tests/run.sh       SAN= tests/run.sh  (without sanitizers, e.g. on MSYS2)
set -eu
cd "$(dirname "$0")/.."
HOSTCC=${HOSTCC:-cc}
SAN=${SAN--fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}
mkdir -p bin
$HOSTCC -std=c11 -g -O1 -Wall -Wextra -Werror $SAN -Isrc -o bin/unit tests/unit.c src/razer_proto.c src/gamelist.c
./bin/unit
