#!/bin/bash
# Builds jh_gl41_shim.dylib against the SDL3.framework that ships with the game.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FW_DIR="$HOME/Library/Application Support/Steam/steamapps/common/Jupiter Hell/JupiterHell.app/Contents/Frameworks"

if [ ! -d "$FW_DIR/SDL3.framework" ]; then
    echo "ERROR: game SDL3.framework not found at: $FW_DIR"
    exit 1
fi

clang -arch x86_64 -dynamiclib -fPIC -O2 \
      -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
      -F"$FW_DIR" -framework SDL3 -framework OpenGL \
      "$SCRIPT_DIR/jh_gl41_shim.c" \
      -o "$SCRIPT_DIR/jh_gl41_shim.dylib"

echo "built: $SCRIPT_DIR/jh_gl41_shim.dylib"
