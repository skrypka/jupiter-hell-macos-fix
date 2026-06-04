#!/bin/bash
# Offline tests for the shader-rewrite pipeline. No GPU and no game needed:
# the shim compiles in JH_REWRITE_TEST mode into a stdin->stdout filter and we
# assert on the transformed output.
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(dirname "$SCRIPT_DIR")"
RWTEST=/tmp/jh_rwtest
OUT=/tmp/jh_rwtest_out.glsl
ERR=/tmp/jh_rwtest_err.txt

# Point clang at the macOS SDK (see build.sh) so the tester compiles even when
# clang would not otherwise find <stdlib.h>. Honors an SDKROOT already in env.
if [ -z "${SDKROOT:-}" ] || [ ! -d "${SDKROOT:-}" ]; then
    if ! SDKROOT="$(xcrun --show-sdk-path 2>/dev/null)" || [ ! -d "$SDKROOT" ]; then
        echo "ERROR: macOS SDK / Command Line Tools not found (xcode-select --install)"
        exit 1
    fi
fi
export SDKROOT

echo "== building rewrite tester"
clang -arch x86_64 -DJH_REWRITE_TEST -O0 -w "$ROOT/jh_gl41_shim.c" -o "$RWTEST" || exit 1

echo "== running pipeline on tests/sample.glsl"
"$RWTEST" < "$SCRIPT_DIR/sample.glsl" > "$OUT" 2> "$ERR" || { echo "FAIL: rwtest crashed"; exit 1; }

pass=0; fail=0
ok()   { pass=$((pass+1)); echo "  ok    - $1"; }
bad()  { fail=$((fail+1)); echo "  FAIL  - $1"; }
must()      { grep -qE "$1" "$2" && ok "$3" || bad "$3"; }
must_not()  { grep -qE "$1" "$2" && bad "$3" || ok "$3"; }

echo "== assertions (stdout: rewritten shader)"
must     '#version 410'                              "$OUT" "version pinned 430 -> 410"
must_not '#version 430'                              "$OUT" "no 430 left"
must_not 'GL_KHR_vulkan_glsl'                        "$OUT" "vulkan glsl extension line removed"
must_not 'buffer +shader_data_block'                 "$OUT" "SSBO block declaration removed"
must     'uniform samplerBuffer ssbo_shader_data_block' "$OUT" "TBO sampler synthesized"
must     'texelFetch'                                "$OUT" "texelFetch accessors synthesized"
must     'sd_model\('                                "$OUT" "sdata[i].model rewritten to accessor"
must     'sd_boffset\('                              "$OUT" "sdata[i].boffset rewritten to accessor"
must_not 'sdata\[nv_draw_id\]'                       "$OUT" "no direct SSBO array reads left"
must_not 'binding *='                                "$OUT" "all explicit layout bindings stripped"
must     'layout\(location = 7\) in uint nv_draw_id' "$OUT" "attrib location qualifiers preserved"
must     'flat out float light_index'                "$OUT" "'out flat' reordered to 'flat out'"
must_not 'out flat'                                  "$OUT" "no storage-then-interp order left"
must     'vec3 w += linearize3'                      "$OUT" "const stripped from non-const initializer"
must_not 'const vec3 w'                              "$OUT" "no rejected const declaration left"
must_not 'readonly'                                  "$OUT" "readonly qualifier removed"
must_not '\[\];'                                     "$OUT" "no unsized arrays left"

echo "== assertions (stderr: captured binding metadata)"
must     'BLOCK +nv_common_block_01 +unit=11'        "$ERR" "UBO block binding captured for post-link replay"
must     'SAMPLER +nv_t_diffuse +unit=1'             "$ERR" "sampler binding captured"
must     'shader_data_block @binding 0'              "$ERR" "SSBO block registered for TBO unit setup"

echo
echo "$pass passed, $fail failed"
[ "$fail" -eq 0 ] && { echo "ALL TESTS PASSED"; exit 0; } || exit 1
