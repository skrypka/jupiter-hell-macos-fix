#!/bin/bash
# Jupiter Hell 1.9 macOS launcher — runs the game through the GL 4.3 -> 4.1
# translation shim and the Steam Workshop UGC shim. See README.md.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
GAME_DIR="$HOME/Library/Application Support/Steam/steamapps/common/Jupiter Hell"
APP="$GAME_DIR/JupiterHell.app"
MACOS_DIR="$APP/Contents/MacOS"
FW_DIR="$APP/Contents/Frameworks"
SHIM_C="$SCRIPT_DIR/jh_gl41_shim.c"
SHIM_DYLIB="$SCRIPT_DIR/jh_gl41_shim.dylib"
UGC_C="$SCRIPT_DIR/jh_ugc_shim.c"
UGC_DYLIB="$SCRIPT_DIR/jh_ugc_shim.dylib"

# ---------------------------------------------------------------------------
# 0. sanity checks
# ---------------------------------------------------------------------------
if [ ! -d "$MACOS_DIR" ]; then
    echo "ERROR: Jupiter Hell not found at:"
    echo "  $GAME_DIR"
    echo "Install it via Steam first (app id 811320)."
    exit 1
fi
# Resolve the macOS SDK up front (and export it for build.sh). Checking only
# that clang exists is not enough: /usr/bin/clang is always present, but if the
# Command Line Tools / SDK are missing or stale (common after a macOS upgrade)
# the compile fails later with "'stdlib.h' file not found". Verifying the SDK
# here catches that with a clear message, and exporting SDKROOT makes clang
# find it during the build.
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

# ---------------------------------------------------------------------------
# 1. repair the SDL3.framework symlink structure
#    (Steam's depot system cannot store symlinks, so the framework ships
#    flattened and the game dies at startup with:
#    "Library not loaded: @rpath/SDL3.framework/Versions/A/SDL3")
# ---------------------------------------------------------------------------
if [ -f "$FW_DIR/SDL3.framework/SDL3" ] && [ ! -e "$FW_DIR/SDL3.framework/Versions/A/SDL3" ]; then
    echo "[setup] repairing SDL3.framework symlinks (broken by Steam depot)"
    mkdir -p "$FW_DIR/SDL3.framework/Versions/A"
    ln -sf ../../SDL3 "$FW_DIR/SDL3.framework/Versions/A/SDL3"
    ln -sfh A "$FW_DIR/SDL3.framework/Versions/Current"
fi

# ---------------------------------------------------------------------------
# 2. steam_appid.txt lets the game initialize the Steam API when launched
#    outside of the Steam client (achievements/cloud still work if Steam runs)
# ---------------------------------------------------------------------------
if [ ! -f "$MACOS_DIR/steam_appid.txt" ]; then
    echo "[setup] writing steam_appid.txt"
    echo "811320" > "$MACOS_DIR/steam_appid.txt"
fi

# ---------------------------------------------------------------------------
# 3. build the shims if missing or out of date
# ---------------------------------------------------------------------------
if [ ! -f "$SHIM_DYLIB" ] || [ "$SHIM_C" -nt "$SHIM_DYLIB" ] || \
   [ ! -f "$UGC_DYLIB" ] || [ "$UGC_C" -nt "$UGC_DYLIB" ]; then
    echo "[setup] building shims"
    bash "$SCRIPT_DIR/build.sh"
fi

# ---------------------------------------------------------------------------
# 4. launch
# ---------------------------------------------------------------------------
pkill -x jh_mac 2>/dev/null || true
export JH_PREF_PATH="$HOME/Library/Application Support/ChaosForge/JupiterHell/"
mkdir -p "$JH_PREF_PATH"
cd "$MACOS_DIR"
exec env JH_SHIM_LOG=/tmp/jh_gl41_shim.log \
         JH_UGC_LOG=/tmp/jh_ugc_shim.log \
         DYLD_INSERT_LIBRARIES="$SHIM_DYLIB:$UGC_DYLIB" \
         ./jh_mac "$@"
