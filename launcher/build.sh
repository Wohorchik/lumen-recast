#!/bin/bash
# Builds the Lumen Recast launcher and its tests with the project's llvm-mingw (no MSYS2).
# Output: build/lumen-launcher/LumenRecast.exe, test_ini.exe, stub_lumen.exe (at the repository root).
set -e
HERE=$(cd "$(dirname "$0")" && pwd -W)
ROOT=$(cd "$HERE/.." && pwd -W)
# llvm-mingw is not in this repository: put it in toolchain/llvm-mingw (see docs/building.md).
BIN="$ROOT/toolchain/llvm-mingw/bin"
CXX="$BIN/x86_64-w64-mingw32-clang++.exe"
CC="$BIN/x86_64-w64-mingw32-clang.exe"
OUT="$ROOT/build/lumen-launcher"
OBJ="$OUT/obj"
mkdir -p "$OBJ"
FLAGS=(-O2 -std=c++17 -Wall -Wno-unused-function "-I$HERE" "-I$HERE/third_party/imgui" -DUNICODE -D_UNICODE)
build() {   # build <source> <object> [extra flags]: skip when the object is newer
  local src="$1" obj="$2"; shift 2
  [ "$obj" -nt "$src" ] || "$CXX" "${FLAGS[@]}" "$@" -c "$src" -o "$obj"
}
for f in imgui imgui_draw imgui_tables imgui_widgets; do build "$HERE/third_party/imgui/$f.cpp" "$OBJ/$f.o" -w; done
for f in imgui_impl_win32 imgui_impl_dx11; do build "$HERE/third_party/imgui/backends/$f.cpp" "$OBJ/$f.o" -w; done
"$CXX" "${FLAGS[@]}" -c "$HERE/ini.cpp" -o "$OBJ/ini.o"
"$CXX" "${FLAGS[@]}" -c "$HERE/launcher.cpp" -o "$OBJ/launcher.o"
"$CXX" -municode -mwindows -static -o "$OUT/LumenRecast.exe" "$OBJ/launcher.o" "$OBJ/ini.o" \
  "$OBJ/imgui.o" "$OBJ/imgui_draw.o" "$OBJ/imgui_tables.o" "$OBJ/imgui_widgets.o" \
  "$OBJ/imgui_impl_win32.o" "$OBJ/imgui_impl_dx11.o" \
  -ld3d11 -ldxgi -ld3dcompiler -ldwmapi -lole32 -luuid -lwindowscodecs -lshell32 -lgdi32 -luser32
"$CXX" "${FLAGS[@]}" -static -o "$OUT/test_ini.exe" "$HERE/tests/test_ini.cpp" "$OBJ/ini.o"
"$CC" -O2 -static -o "$OUT/stub_lumen.exe" "$HERE/tests/stub_totk.c"
echo "built: $OUT"
