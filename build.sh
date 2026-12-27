#!/bin/bash
# Builds jh_gl41_shim.dylib against the SDL3.framework that ships with the game.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FW_DIR="$HOME/Library/Application Support/Steam/steamapps/common/Jupiter Hell/JupiterHell.app/Contents/Frameworks"

if [ ! -d "$FW_DIR/SDL3.framework" ]; then
    echo "ERROR: game SDL3.framework not found at: $FW_DIR"
    exit 1
fi

# Point clang at the macOS SDK. It usually finds it on its own, but with some
# Xcode/Command Line Tools setups (and after a macOS upgrade) it does not, and
# the build dies with "'stdlib.h' file not found". Exporting SDKROOT fixes it.
# (An SDKROOT already valid in the environment is honored as-is.)
if [ -z "${SDKROOT:-}" ] || [ ! -d "${SDKROOT:-}" ]; then
    if ! SDKROOT="$(xcrun --show-sdk-path 2>/dev/null)" || [ ! -d "$SDKROOT" ]; then
        echo "ERROR: macOS SDK / Command Line Tools not found."
        echo "  Install:  xcode-select --install"
        echo "  Or reset (if installed but broken, e.g. after a macOS upgrade):"
        echo "            sudo xcode-select --reset"
        exit 1
    fi
fi
export SDKROOT

clang -arch x86_64 -dynamiclib -fPIC -O2 \
      -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
      -F"$FW_DIR" -framework SDL3 -framework OpenGL \
      "$SCRIPT_DIR/jh_gl41_shim.c" \
      -o "$SCRIPT_DIR/jh_gl41_shim.dylib"

echo "built: $SCRIPT_DIR/jh_gl41_shim.dylib"

clang -arch x86_64 -dynamiclib -fPIC -O2 \
      -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
      "$SCRIPT_DIR/jh_ugc_shim.c" \
      -o "$SCRIPT_DIR/jh_ugc_shim.dylib"

echo "built: $SCRIPT_DIR/jh_ugc_shim.dylib"
