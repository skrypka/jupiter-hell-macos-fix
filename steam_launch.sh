#!/bin/bash
# Steam Launch Options wrapper for Jupiter Hell on macOS.
# In Steam: Jupiter Hell → Properties → Launch Options:
#   "/absolute/path/to/jupiter-hell-macos-fix/steam_launch.sh" %command%
#
# Steam on macOS cannot set DYLD_* via launch options, and LaunchServices
# strips those variables. This wrapper sets them itself and execs jh_mac
# directly so the GL and Workshop shims stay loaded. The game app bundle is
# not modified except for restoring the SDL3.framework symlink layout Steam's
# depot drops.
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
STEAM_MACOS="$HOME/Library/Application Support/Steam/Steam.AppBundle/Steam/Contents/MacOS"
STEAMLOADER="$STEAM_MACOS/steamloader.dylib"
OVERLAY="$STEAM_MACOS/gameoverlayrenderer.dylib"
WRAP_LOG=/tmp/jh_steam_launch.log

{
  echo "===== steam_launch $(date) ====="
  echo "args: $*"
  echo "DYLD_INSERT_LIBRARIES(before)=[${DYLD_INSERT_LIBRARIES:-}]"
} >> "$WRAP_LOG"

if [ ! -x "$MACOS_DIR/jh_mac" ]; then
  echo "steam_launch: Jupiter Hell not found at $MACOS_DIR/jh_mac" >&2
  exit 1
fi

if [ -z "${SDKROOT:-}" ] || [ ! -d "${SDKROOT:-}" ]; then
  SDKROOT="$(xcrun --show-sdk-path 2>/dev/null || true)"
fi
export SDKROOT

# Steam depots cannot store framework symlinks.
if [ -f "$FW_DIR/SDL3.framework/SDL3" ] && [ ! -e "$FW_DIR/SDL3.framework/Versions/A/SDL3" ]; then
  echo "[setup] repairing SDL3.framework symlinks" >> "$WRAP_LOG"
  mkdir -p "$FW_DIR/SDL3.framework/Versions/A"
  ln -sf ../../SDL3 "$FW_DIR/SDL3.framework/Versions/A/SDL3"
  ln -sfh A "$FW_DIR/SDL3.framework/Versions/Current"
fi

if [ ! -f "$SHIM_DYLIB" ] || [ "$SHIM_C" -nt "$SHIM_DYLIB" ] || \
   [ ! -f "$UGC_DYLIB" ] || [ "$UGC_C" -nt "$UGC_DYLIB" ]; then
  echo "[setup] building shims" >> "$WRAP_LOG"
  bash "$SCRIPT_DIR/build.sh" >> "$WRAP_LOG" 2>&1
fi

# bash is SIP-protected, so Steam's DYLD injection is already gone. Re-add
# the GL shim, Steam's loader/overlay, and the Workshop fix so Play still
# talks to Steam. The UGC shim is last so its dlsym hook runs first and then
# chains into the other inserted libraries.
NEW_DYLD="$SHIM_DYLIB"
[ -f "$STEAMLOADER" ] && NEW_DYLD="${NEW_DYLD}:${STEAMLOADER}"
[ -f "$OVERLAY" ] && NEW_DYLD="${NEW_DYLD}:${OVERLAY}"
if [ -n "${DYLD_INSERT_LIBRARIES:-}" ]; then
  NEW_DYLD="${NEW_DYLD}:${DYLD_INSERT_LIBRARIES}"
fi
[ -f "$UGC_DYLIB" ] && NEW_DYLD="${NEW_DYLD}:${UGC_DYLIB}"
export DYLD_INSERT_LIBRARIES="$NEW_DYLD"
export JH_PREF_PATH="$HOME/Library/Application Support/ChaosForge/JupiterHell/"
export JH_SHIM_LOG=/tmp/jh_gl41_shim.log
export JH_UGC_LOG=/tmp/jh_ugc_shim.log
mkdir -p "$JH_PREF_PATH"

# Steam may pass jhapp, the .app, or jh_mac. Always exec the real binary so
# the shim is not stripped by another bash launcher.
target="${1:-$MACOS_DIR/jh_mac}"
shift || true
case "$target" in
  *.app|*/jhapp|*/JupiterHell.app)
    target="$MACOS_DIR/jh_mac"
    ;;
esac
if [ ! -x "$target" ]; then
  target="$MACOS_DIR/jh_mac"
fi

{
  echo "DYLD_INSERT_LIBRARIES(after)=[$DYLD_INSERT_LIBRARIES]"
  echo "exec target=[$target]"
  echo "remaining args: $*"
} >> "$WRAP_LOG"

cd "$MACOS_DIR"
exec "$target" "$@"
