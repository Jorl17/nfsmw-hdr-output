#!/bin/sh
# Builds AppRecipes.HdrOutput.NFSMW.asi and its tests. The bin folder of llvm-mingw (i686) must be in PATH.
set -e
cd "$(dirname "$0")"
FLAGS='-std=c++17 -O2 -Wall -Wextra -Wno-missing-field-initializers -s -static'
llvm-windres mw_hdr.rc -O coff -o mw_hdr.res
i686-w64-mingw32-clang++ $FLAGS -Werror -shared mw_hdr.cpp mw_hdr.res -o AppRecipes.HdrOutput.NFSMW.asi -ld3d9 -ld3d11 -ldxgi -lgdi32
for test in label_text mirror rain_spray text_start; do
    i686-w64-mingw32-clang++ $FLAGS test_$test.cpp -o test_$test.exe -ld3d9 -ld3d11 -ldxgi -lgdi32
done
