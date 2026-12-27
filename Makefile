FW_DIR := $(HOME)/Library/Application Support/Steam/steamapps/common/Jupiter Hell/JupiterHell.app/Contents/Frameworks

# Point clang at the macOS SDK. Some Xcode/Command Line Tools setups (and macOS
# upgrades) leave clang unable to find <stdlib.h>; exporting SDKROOT fixes it.
# Exported here so every recipe's clang invocation (and tests/run_tests.sh) sees it.
SDKROOT := $(shell xcrun --show-sdk-path 2>/dev/null)
ifeq ($(strip $(SDKROOT)),)
$(error macOS SDK not found — run 'xcode-select --install', or if it is installed but broken 'sudo xcode-select --reset')
endif
export SDKROOT

CC      := clang
CFLAGS  := -arch x86_64 -fPIC -O2 -Wall -Wextra -Wno-unused-parameter -Wno-unused-function
LDFLAGS := -F"$(FW_DIR)" -framework SDL3 -framework OpenGL

.PHONY: all run test test-game clean

all: jh_gl41_shim.dylib jh_ugc_shim.dylib

jh_gl41_shim.dylib: jh_gl41_shim.c stubs.h
	$(CC) $(CFLAGS) -dynamiclib $(LDFLAGS) jh_gl41_shim.c -o $@
	@echo "built: $@"

jh_ugc_shim.dylib: jh_ugc_shim.c
	$(CC) $(CFLAGS) -dynamiclib jh_ugc_shim.c -o $@
	@echo "built: $@"

run: all
	bash run.sh

# Offline shader-rewrite tests: no GPU, no game needed.
test:
	bash tests/run_tests.sh

# End-to-end smoke test: launches the actual game for ~12s (needs display).
test-game: all
	bash tests/smoke_game.sh

clean:
	rm -f jh_gl41_shim.dylib jh_ugc_shim.dylib /tmp/jh_rwtest /tmp/jh_rwtest_out.glsl /tmp/jh_rwtest_err.txt
