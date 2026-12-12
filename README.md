# swe1r-recomp

Star Wars Episode I: Racer (PC, 1999) rebuilt from its reverse-engineered source as a native
Windows executable, `swe1r_standalone.exe`. No retail code runs: every function is compiled from
`src/`, the reimplementation maintained in [SW_RACER_RE](https://github.com/tim-tim707/SW_RACER_RE).

The game's initial data (the retail EXE's `.rdata` / `.data`) is C source too, in `src/data/`.
Assets are **not** included: run it from an installed copy of the game, which provides `data/`
and the DLLs it loads (Smush, IFORCE2, A3D). `SWEP1RCR.EXE` itself is not needed.

## How it works

- `src/` holds the game code, one body per retail function, each tagged with its retail address.
- `src/data/*.c` holds every retail global's initial value, converted from the EXE by
  `standalone/tools/gen_data_c.py` (types from the compiler's DWARF, values from the EXE).
  A global with storage of its own is `SWR_DATA(name)`; a global followed by unnamed bytes, or
  several overlapping names, is one packed struct `SWR_BLOCK(swr_own_<name>)` whose unnamed bytes
  are `DAT_<address>` members. Pointers are written as the globals, functions and strings they
  point at. `src/data/imports_data.c` lists retail's imports; the loader resolves them at startup.
- Every named global is a real variable (`standalone/tools/gen_owned_globals.py`); nothing sits at
  a retail address, and the EXE is built with ASLR.
- `SWR_STANDALONE_VERIFY_DATA=1` makes the loader also read `SWEP1RCR.EXE` from the working
  directory and check every global in `src/data` against it (copied, pointers relocated, code
  pointers moved to our bodies); `standalone.log` then reports `N checked, 0 differ`, or each
  `data mismatch`.
- `standalone/standalone_crt.c` serves the C runtime the game imported; `standalone_compat.c`
  and `standalone_ddraw.c` cover the DirectInput data formats and DirectDraw loading.

The game still renders through DirectDraw/Direct3D, reads input through DirectInput, plays audio
through A3D, and plays movies through `Smush.dll`, exactly as retail does. A DirectDraw wrapper such as
DDrawCompat or dgVoodoo in the game folder is recommended on modern Windows.

## Ports

The same sources also build as an SDL3 port (rendering on SDL's GPU API) for Linux (`BUILD_LINUX_PORT.md`) and
Android (`BUILD_ANDROID.md`: `arm64-v8a`, `armeabi-v7a`, `x86_64`, `x86`; the 64-bit ABIs run the
game as wasm32 translated to C; CI builds the APK on every commit).

## Build

Requirements: an i686 MinGW toolchain (WinLibs GCC 13.2 i686, or clang via
`cmake/toolchains/clang-mingw-i686.cmake`), CMake >= 3.16, Python 3 with `jinja2`.

```
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

The generated sources (`src/generated/`) are produced by `scripts/GenerateHooks.py` and
`scripts/GenerateGlobalHeaderFromSymbols.py`; run both once before the first configure.

To regenerate `src/data` (after a build, which provides `build/owned/global_sizes.txt`):

```
python standalone/tools/gen_data_c.py <path to SWEP1RCR.EXE> build src/data
```

## Run

Start `build/swe1r_standalone.exe` with the game directory (the folder that holds `data/`) as
the working directory. It writes `standalone.log` there.

Selecting a profile writes save files under `data/player` and `data/config`, as the retail game does.
