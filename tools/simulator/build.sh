#!/bin/sh
# Builds the LOGOS browser simulator (dist/logos-sim.html) on Linux/macOS.
# Requires the Emscripten SDK: source <emsdk>/emsdk_env.sh first.
set -e
here=$(cd "$(dirname "$0")" && pwd)
lib=$(cd "$here/../.." && pwd)
mkdir -p "$here/dist"
em++ -std=c++17 -O2 -Wall -Wextra -Wno-unused-parameter \
  -I "$lib/src" -I "$lib/tools/sim" \
  "$here/sim_api.cpp" "$lib"/src/logos/*.cpp \
  --shell-file "$here/shell.html" --pre-js "$here/ui.js" \
  -sSINGLE_FILE=1 -sENVIRONMENT=web -sALLOW_MEMORY_GROWTH=1 \
  -sEXPORTED_RUNTIME_METHODS=UTF8ToString \
  -o "$here/dist/logos-sim.html"
echo "Built $here/dist/logos-sim.html"
