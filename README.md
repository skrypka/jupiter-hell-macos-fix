# Jupiter Hell 1.9 — unofficial macOS fix

Jupiter Hell **1.9 "Terminus"** does not start on macOS at all — the update
switched the engine to SDL3 with an **OpenGL 4.3** renderer, and macOS has
been frozen at OpenGL 4.1 since 2010 (ChaosForge temporarily dropped Mac
support in this release; the Vulkan backend that powered earlier Mac builds
was removed).

This project makes 1.9 run natively anyway: a small injected library
(`jh_gl41_shim.dylib`) sits between the game and the system OpenGL and
**translates the GL 4.3 renderer down to GL 4.1 at runtime** — no game files
are patched, no Wine/VM involved. The game runs at full speed (x86_64 under
Rosetta 2, exactly like it always did on Apple Silicon).

A second injected library (`jh_ugc_shim.dylib`) restores Steam Workshop
mods. The shipped `libsteam_api.dylib` is internally mismatched, so the
game's UGC request never reaches Steam and subscribed mods stay unloaded.

Tested on: Apple Silicon (M4 Pro), macOS 26.5, Jupiter Hell 1.9 (Steam).
Workshop loading also verified on Apple Silicon (M1 Pro), macOS 27.4,
Jupiter Hell 1.9d.

## Quick start

Requirements:

* Jupiter Hell installed via Steam (default location)
* Xcode Command Line Tools (`xcode-select --install`) — needed once; this
  provides `clang` (to compile the shims on your machine) and `make`. Nothing
  else — no Homebrew, no external libraries.

Then:

```
bash run.sh
```

(`make run` does the same thing if you prefer make.)

That's it — there is no separate build step. `run.sh` does everything:
compiles the shims on first run (a few seconds, via `build.sh`), performs two
one-time repairs (see below), then launches the game. Subsequent runs start
instantly. Quit the game normally; re-run `bash run.sh` to play again.

Steam must be running if you want achievements / cloud saves (the game talks
to it through `steam_appid.txt`).

To launch from Steam's Play button, set Launch Options to the wrapper in
this repo (use the absolute path on your machine):

```
"/absolute/path/to/jupiter-hell-macos-fix/steam_launch.sh" %command%
```

Steam on macOS cannot set `DYLD_*` through launch options, and LaunchServices
strips those variables, so the wrapper sets them itself and execs `jh_mac`.
`run.sh` remains the simplest path if you do not need the Play button.

## What's actually broken in 1.9 on macOS (and what this fixes)

Six independent problems. The first five stop the game from starting or
rendering; the sixth leaves Workshop mods unloaded:

1. **Steam ships SDL3.framework flattened.** Steam depots can't store
   symlinks, so the framework's `Versions/A/` structure is missing and the
   game dies instantly in the dynamic linker. `run.sh` recreates the
   symlinks (also needed after "Verify integrity of game files").

2. **The engine requests an OpenGL 4.3 context.** macOS supports at most
   4.1. SDL2 used to silently hand back 4.1; SDL3 strictly fails. The shim
   clamps the request to 4.1 core.

3. **The GL loader calls `glXGetProcAddress`** — a Linux/X11 API that does
   not exist on macOS — and crashes. The shim provides a working macOS
   implementation.

4. **All 68 shaders are GLSL 430** and use 4.2/4.3-only features. The shim
   rewrites them in memory at load time: version pinned to 410, SSBO
   (`buffer`) blocks converted to texture-buffer lookups, explicit
   `layout(binding=N)` stripped and re-applied through the 4.1 API after
   linking, plus two Apple-GLSL strictness fixes (`const` initializers,
   `flat out` qualifier order).

5. **SSBO data uploads target `GL_SHADER_STORAGE_BUFFER`**, an enum that
   doesn't exist on 4.1, so all per-object data (terrain transforms, bone
   matrices) was silently discarded — invisible floors and characters. The
   shim remaps those buffer operations onto a valid 4.1 binding point and
   exposes the data to shaders as texture buffers.

6. **Steam Workshop mods do not load.** The Mac `libsteam_api.dylib` returns
   a `SteamClient017` object while its flat wrappers use `SteamClient018`
   vtable slots, so `GetISteamUGC` actually calls `GetISteamAppList` and
   fails. The game also asks for `STEAMUGC_INTERFACE_VERSION010`, while this
   library's UGC wrappers match `STEAMUGC_INTERFACE_VERSION013`. The result
   is `Failed to connect to UGC interface!` and `UGC mod count - 0`.
   `jh_ugc_shim.dylib` interposes `dlsym`, returns `SteamClient018`, and
   rewrites the UGC version so subscribed Workshop items load.

The shim also emulates the GL 4.3 separate vertex format
(`glVertexAttribFormat`/`glBindVertexBuffer`), `glMultiDraw*Indirect`,
base-instance draws, and `GL_PRIMITIVE_RESTART_FIXED_INDEX`, and it no-op
stubs harmless 4.3+ functions (debug labels, DSA variants) that the engine
resolves but does not depend on.

## How the injection works

`run.sh` launches the game binary with
`DYLD_INSERT_LIBRARIES=jh_gl41_shim.dylib:jh_ugc_shim.dylib`. The GL shim
interposes exactly three things:

* `dlsym` — to intercept the engine's GL function resolution (this is the
  choke point: every GL call the engine makes goes through pointers it
  resolves at startup, so the shim can hand back wrappers selectively);
* `SDL_GL_SetAttribute` — to clamp the context version request;
* `SDL_GL_SwapWindow` — a frame probe used for diagnostics.

Everything else (shader rewriting, buffer remapping, draw emulation) hangs
off those wrappers. Diagnostics are appended to `/tmp/jh_gl41_shim.log` —
include that file if you report a problem.

The Workshop shim is listed last so its `dlsym` hook runs first, then chains
into the GL shim. It wraps `SteamClient` and the UGC getters; other lookups
pass through. Diagnostics go to `/tmp/jh_ugc_shim.log`. A successful load
shows a non-null UGC interface there, and the game log shows a non-zero
`UGC mod count`.

## Files

| File | Purpose |
|---|---|
| `run.sh` | one-command launcher: repairs, builds if needed, runs |
| `steam_launch.sh` | Steam Play wrapper; set this as Launch Options |
| `build.sh` | compiles both shims; GL shim links the game's SDL3.framework |
| `Makefile` | build / run / test targets (see Development) |
| `jh_gl41_shim.c` | the GL 4.3 → 4.1 shim, one C file |
| `jh_ugc_shim.c` | Steam Workshop / UGC interface fix, one C file |
| `stubs.h` | generated no-op stubs with first-call logging |
| `tests/` | offline rewrite tests + end-to-end smoke test |

## Development

```
make            # build jh_gl41_shim.dylib and jh_ugc_shim.dylib
make run        # build if needed, launch the game
make test       # offline shader-rewrite tests (no GPU, no game needed)
make test-game  # end-to-end smoke test: launches the game ~12s, asserts
                # 0 shader/link failures and non-black rendered frames
make clean
```

`make test` compiles the shim in its `JH_REWRITE_TEST` mode — a stdin→stdout
filter exposing the exact in-memory shader transformation the game gets — and
runs 20 assertions against a representative shader (`tests/sample.glsl`)
modeled on the real Jupiter Hell shaders. Use it whenever you touch the
rewrite pipeline; it needs nothing but clang.

## Troubleshooting

* **Game won't start after a Steam update / verify** — run `bash run.sh`
  again; it re-applies the SDL3 symlink repair and rebuilds if needed. If
  ChaosForge ships a new build, the shim may need adjustments (or may be
  obsolete — they have said Vulkan/macOS support will return "soonish").
* **Wrong language menu** — the game must find your existing profile;
  `run.sh` sets `JH_PREF_PATH` to the standard
  `~/Library/Application Support/ChaosForge/JupiterHell/` for that.
* **Crash or visual glitch** — check `/tmp/jh_gl41_shim.log` for
  `[STUB-CALLED]`, `COMPILE FAIL`, or `LINK FAIL` lines; those identify
  exactly which GL feature the engine tripped on.
* **Workshop mods missing** — check `/tmp/jh_ugc_shim.log` and the game
  log at `~/Library/Application Support/ChaosForge/JupiterHell/log.txt`.
  A working load shows `UGC mod count` matching the subscribed items.
  `Failed to connect to UGC interface!` means the Workshop shim was not
  injected.

## Caveats

* Unofficial and unaffiliated with ChaosForge. Use at your own risk; it has
  worked through full play sessions, but minor rendering differences vs.
  Windows/Linux are possible.
* The shims never modify game files. The only writes near the game are the
  SDL3 symlinks and `steam_appid.txt`, both of which Steam recreates or
  ignores.
* When ChaosForge restores official macOS support, delete this and use that.
