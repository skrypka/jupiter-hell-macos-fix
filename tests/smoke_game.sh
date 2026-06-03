#!/bin/bash
# End-to-end smoke test: launches the real game through the shim for ~12s,
# then asserts from the shim log that all shaders compiled, all programs
# linked, and non-black frames were presented. Needs the game installed and a
# display; the window will appear briefly.
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(dirname "$SCRIPT_DIR")"
LOG=/tmp/jh_gl41_shim.log

GAME="$HOME/Library/Application Support/Steam/steamapps/common/Jupiter Hell/JupiterHell.app/Contents/MacOS/jh_mac"
[ -x "$GAME" ] || { echo "SKIP: game not installed"; exit 0; }

rm -f "$LOG"
# Double-fork so the game is reparented to launchd and fully detached from the
# caller's process group -- running under `make` otherwise delivers it a quit
# a few seconds in.
( bash "$ROOT/run.sh" >/dev/null 2>&1 & ) &
sleep 12

fail=0
if pgrep -x jh_mac >/dev/null; then echo "  ok    - game process alive after 12s"
else echo "  FAIL  - game exited early"; fail=1; fi

compile_fails=$(grep -c 'COMPILE FAIL' "$LOG" 2>/dev/null || true)
link_fails=$(grep -c 'LINK FAIL' "$LOG" 2>/dev/null || true)
frames=$(grep -c 'FRAME' "$LOG" 2>/dev/null || true)
nonblack=$(grep -E 'FRAME' "$LOG" 2>/dev/null | grep -cv 'non-black px=0/' || true)

[ "${compile_fails:-1}" -eq 0 ] && echo "  ok    - 0 shader compile failures" || { echo "  FAIL  - $compile_fails shader compile failures"; fail=1; }
[ "${link_fails:-1}" -eq 0 ]    && echo "  ok    - 0 program link failures"   || { echo "  FAIL  - $link_fails program link failures"; fail=1; }
[ "${frames:-0}" -ge 1 ]        && echo "  ok    - frames presented ($frames probes)" || { echo "  FAIL  - no frames presented"; fail=1; }
[ "${nonblack:-0}" -ge 1 ]      && echo "  ok    - non-black frames rendered" || { echo "  FAIL  - all probed frames black"; fail=1; }

pkill -x jh_mac 2>/dev/null
[ "$fail" -eq 0 ] && echo "SMOKE TEST PASSED" || echo "SMOKE TEST FAILED"
exit "$fail"
