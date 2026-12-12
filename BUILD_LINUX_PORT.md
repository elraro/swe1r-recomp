# Linux port build (SDL3, SDL GPU)

This documents the Linux port target (`swe1r_port`) in `swe1r-recomp`.

## Requirements

- 32-bit x86 toolchain (`-m32`, i686 target) and 32-bit libs
- CMake (project was tested with `~/.local/opt/cmake/bin/cmake`)
- Python 3
- SDL3 (32-bit, pkg-config: `sdl3`)
- A Vulkan driver (32-bit), which SDL's GPU API loads itself
- zlib (32-bit)
- pthread, dl, m (system)
- Game data from the GOG install (`SWEP1RCR.EXE` + `data/`)

The port compiles with `-m32 -fshort-wchar -march=pentiumpro -mfpmath=387`.

## Configure + build

From `swe1r-recomp/`:

```sh
PKG_CONFIG_PATH=/usr/lib32/pkgconfig \
  ~/.local/opt/cmake/bin/cmake -S . -B /tmp/swe1r-build \
  -DSWR_PORT_LINUX=ON \
  -DPYTHON_EXECUTABLE=/usr/bin/python3

cmake --build /tmp/swe1r-build -j4
```

Output binary:

- `/tmp/swe1r-build/swe1r_port`

## Run

Run from the GOG game directory (or pass `SWR_EXE` / use the helper script):

```sh
cd '/home/thraen/Jeux/gog/star-wars-episode-i-racer/STAR WARS Racer'
SWR_EXE='./SWEP1RCR.EXE' /tmp/swe1r-build/swe1r_port
```

Helper script (requires `SWR_GAME_DIR`):

```sh
SWR_GAME_DIR='/home/thraen/Jeux/gog/star-wars-episode-i-racer/STAR WARS Racer' \
  ./scripts/run-port-linux.sh
```

## CMake options

Port-relevant options:

- `SWR_PORT_LINUX=ON|OFF` (default `OFF`)
  - Build the Linux/SDL3 port target (`swe1r_port`), rendering with SDL's GPU API.
- `SWR_STANDALONE_OWNED_GUARDED=ON|OFF` (default `OFF`)
  - Adds guard/canary layout checks for owned globals (standalone/port data ownership debugging).

Existing options also used by normal builds (kept as-is):

- `SWR_PROFILING=ON|OFF` (default `OFF`)
- `SWR_FORCE_NO_HOOKS=ON|OFF` (default `OFF`)
- `SWR_REPLACE_GLOBALS=ON|OFF` (default `OFF`)
- `SWR_LOG=ON|OFF` (default `ON`)

## Runtime environment variables

- `SWR_EXE` (or `SWR_EXE_PATH`): path to `SWEP1RCR.EXE` (default fallback is `./SWEP1RCR.EXE` / cwd lookup).
- `SWR_GAME_DIR`: used by `scripts/run-port-linux.sh`; run directory containing game data.

Multiplayer (minimal TCP/IP LAN / direct-IP shim):

- `SWR_DP_HOST`: host IP to join (overrides prompt). On join, if unset the port shows an IP prompt (zenity/kdialog/yad, then terminal fallback) and defaults to `127.0.0.1`.
- `SWR_DP_PORT`: UDP port for the DirectPlay shim (default `23196`).

## Notes / current status

- Port target is Linux i686, single-player-focused bring-up with a minimal multiplayer shim.
- Smush videos are played through the patched `third_party/smushplay` submodule (patch in `third_party/patches/smushplay-port.patch`).
- Multiplayer is a minimal LAN/direct-IP DirectPlay shim (not full DirectPlay compatibility/sync/reliability).
