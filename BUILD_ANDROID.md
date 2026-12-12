# Android port build (SDL3, SDL GPU on Vulkan)

The Android port is the Linux port (`BUILD_LINUX_PORT.md`) built with the NDK: the same
`src/Port` code (SDL3 window/input/audio, DirectDraw/Direct3D drawn with SDL's GPU API), compiled as `libmain.so`
and started by SDL's Java activity. The Gradle project is in `android/`.

## What runs where

- **ABIs: `arm64-v8a`, `armeabi-v7a`, `x86_64`, `x86`.** The game keeps pointers in 32-bit slots
  (retail data layout, asset files patched in place, the hook table). The 32-bit ABIs compile it
  natively. The 64-bit ABIs compile it for wasm32, where pointers are 32 bits too, translate that
  to C with wasm2c and build the C natively (see "The 64-bit build" below). Every current phone
  runs one of them, including arm64-only ones (Pixel 7 and later, ARMv9 cores without AArch32);
  Android picks `arm64-v8a` there.
- Vulkan 1.0 is required (Android 7.0, API 24, and later), with what SDL's GPU API cannot do
  without: the `independentBlend`, `imageCubeArray` and `sampleRateShading` features and
  `VK_KHR_maintenance1`. Phones meeting Android's 2021 baseline have them; some older GPUs do
  not, and there the game shows a message saying so instead of starting.
- Game assets are not included. On first start the app asks for the CD image of the PC game
  (`SetupActivity`): the player picks the `.iso` (or a raw 2352-byte-sector `.bin`/`.img`) in the
  system file picker, and the app copies `SWEP1RCR.EXE` and `data/` out of it (about 480 MB, from
  `/gnome` on the Racer CD) into its own folder:

  ```
  /storage/emulated/0/Android/data/org.swe1r.port/files/
      data/
      SWEP1RCR.EXE
  ```

  That needs no permission, and the image is not needed afterwards. The CD image is read in
  place (`IsoImage.java`, ISO 9660 with or without Joliet), so it can stay in Downloads or on an
  SD card. Files go to a staging folder and are moved into place at the end, the EXE last, so an
  interrupted import is not taken for a game; the next start cleans it up and asks again.
  Importing again keeps the saves in `data/player` and `data/config`. Later starts go straight
  to the game. The importer can be tried on a desktop:

  ```sh
  javac -d /tmp/gi android/app/src/main/java/org/swe1r/port/{IsoImage,GameImport}.java
  java -cp /tmp/gi org.swe1r.port.GameImport racer.iso outdir
  ```

  The game can instead be copied by hand from an installed copy into a folder named `SWE1R` at
  the top of shared storage, with a file manager, over USB, or with adb:

  ```sh
  adb shell mkdir -p /sdcard/SWE1R
  adb push data SWEP1RCR.EXE /sdcard/SWE1R/
  ```

  Reading that folder needs the storage permission: the setup screen's "Use the SWE1R folder"
  opens the "All files access" setting (Android 11 and later) or asks for storage access
  (Android 6 to 10). The app's own folder is used first when it holds the game.

  If the game is in neither place, the native side shows a message naming both folders. The
  port's log is always `swe1r.log` in the app's own folder. Saves go to `data/player` and
  `data/config` next to the game data, as on PC.

## Requirements

- JDK 17 or later
- Android SDK with platform `android-35`, NDK `27.2.12479018` and CMake `3.22.1`
  (`sdkmanager "ndk;27.2.12479018" "cmake;3.22.1" "platforms;android-35"`)
- Python 3 with `jinja2` (the code generators run at build time)
- The submodules: `git submodule update --init` (`third_party/SDL` is SDL 3.4.22,
  `third_party/smushplay` the video player, `third_party/zlib` zlib 1.3.1 for the wasm build)
- For `arm64-v8a` and `x86_64`: [wasi-sdk](https://github.com/WebAssembly/wasi-sdk/releases) 34
  and [WABT](https://github.com/WebAssembly/wabt/releases) 1.0.42 (its `wasm2c` must match the
  runtime in `third_party/wasm2c-rt`), unpacked anywhere. Without them Gradle warns and builds the
  32-bit ABIs only.

The smushplay patch (`third_party/patches/smushplay-port.patch`) is applied by CMake when the
submodule is still unpatched.

## Build

```sh
cd android
WASI_SDK_PATH=/path/to/wasi-sdk-34.0-x86_64-linux WABT_PATH=/path/to/wabt-1.0.42 \
  ./gradlew assembleDebug
```

(`-Pswr.wasiSdk=...` and `-Pswr.wabt=...` work too.)

If the `python3` CMake finds has no `jinja2`, name one that does:
`./gradlew assembleDebug -Pswr.python=/usr/bin/python3` (or `SWR_PYTHON=/usr/bin/python3`).

The APK is `android/app/build/outputs/apk/debug/app-debug.apk`, debug-signed, so it installs
directly:

```sh
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

CI (`.github/workflows/android.yml`) downloads pinned wasi-sdk and WABT releases, builds the APK
with all four ABIs on every push and pull request, and uploads it as the workflow artifact
`swe1r-android-<commit>`. A push of several commits builds its newest one.

### Signing

Android installs a new APK over an old one only when both are signed with the same key and the
new `versionCode` is not lower. CI signs every APK with the project's key and uses the run number
as `versionCode` (`versionName` `0.1.<run>`), so each CI APK updates the last one in place,
keeping the imported game and the saves.

- The key is a PKCS12 keystore, alias `swe1r`, kept out of the repository (`*.jks` is ignored).
  Its certificate's SHA-256 is
  `5e2f36702b557a545ccb9793a2189193f057be0d9a578ffcbea56ac0324a246a`; CI checks each APK
  against it.
- CI reads it from two repository secrets: `ANDROID_KEYSTORE_BASE64` (the keystore file in
  base64) and `ANDROID_KEYSTORE_PASSWORD`. Without them (pull requests from forks) the build is
  debug-signed, with a warning, and that APK cannot update a key-signed one.
- A local build signs with the key when given `SWR_KEYSTORE` (path), `SWR_KEYSTORE_PASSWORD` and
  `SWR_KEY_ALIAS=swe1r` (or `-Pswr.keystore=...`, `-Pswr.keystorePassword=...`,
  `-Pswr.keyAlias=...`), and `SWR_VERSION_CODE` above the installed one. Without them it is
  debug-signed, as before.
- Losing the key means no more updates: every device would have to uninstall (losing the
  imported game) and install again. Keep a copy of the keystore and its password.

Going from an APK signed another way (any build before the key, or a local debug build) to a
key-signed one needs one uninstall. Uninstalling deletes the app's own folder, including the
imported game, but not `/sdcard/SWE1R`.

## How the build differs from Linux

- CMake's `ANDROID` branch builds `main` (a shared library) instead of `swe1r_port`, and builds SDL3
  from `third_party/SDL` as `libSDL3.so`.
- `swr_global_sizes` cannot run on the build machine, so it is compiled for the target instead.
  `gen_owned_globals.py sizes-obj` writes the size table into its own ELF section, and
  `sizes-from-obj` reads it back out of the object file. The sizes come out identical for
  `armeabi-v7a` and `x86`.
- x87 math (`-march=pentiumpro -mfpmath=387`) is used on `x86` only (with `-mno-sse`, which the
  NDK's clang needs for it). On ARM, the retail x87 instructions (`fsin`, `fcos`, `fsqrt`, the FPU
  control word) fall back to libm, so float results can differ from retail in the last bits.
- `-fsigned-char`: ARM's `char` is unsigned by default; the game assumes x86's signed `char`.

## The 64-bit build

`cmake/WasmPort.cmake` (option `SWR_PORT_WASM`, on for 64-bit Android ABIs):

1. An inner CMake build of this repository with wasi-sdk (`SWR_GUEST`) compiles the game, its
   Win32/DirectX stand-ins (`port_ddraw.c`, `port_w32.c`, `port_a3d.c`, ...) and smushplay for
   wasm32: `swe1r_guest.wasm`. Struct layouts, pointer sizes and data relocations are those of
   the 32-bit builds.
2. `wasm2c` turns it into C (16 files).
3. That C is compiled for the target with the wasm2c runtime (`third_party/wasm2c-rt`) and the
   native side: SDL, `port_gpu.c`, `port_input.c`, `port_android.c` and `src/Port/wasm/host_*.c`.
   What the game imports from it is listed in `src/Port/wasm/imports.txt`: SDL calls (SDL objects
   become handles, events are copied in), rendering, touch/gamepad state, and WASI
   for files and clocks, on the device's own file system.

Differences from the 32-bit builds:

- One thread. The audio mixer and the game's music-streaming thread run from the game's event
  loop (`port_a3d_pump`, `Port_RunWaitingThreads`) instead of their own threads.
- The game runs on a thread with a 64 MiB native stack. A memory access outside the wasm memory
  crashes like a native one would (guard pages, no trap handler); one inside it, such as through
  a null pointer, reads or writes wasm memory instead of crashing.
- wasm checks the type of every call through a function pointer; the decompiled game makes some
  with a different parameter list, which native builds just perform. `src/Port/wasm/patch_w2c.py`
  edits wasm2c's output so these go ahead too, each reported once in `swe1r.log`
  (`indirect call to function N with another type`).
- The guest's stack is 24 MiB and comes first, so the game's own data and heap start at 24 MiB.
  Anything in 0x4ac000-0xece000 is taken for a retail address and remapped into the data image,
  so no guest pointer may lie there; `src/Port/wasm/guest_main.c` checks this at start-up.
- Some CPU cost for the translation; the game is from 1999.
- The 64-bit libraries are 16 KB-aligned (`ANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES`), for devices with
  16 KB pages.
- `swr_global_sizes` is read back from the wasm object (`gen_owned_globals.py` reads wasm objects
  as well as ELF ones). Its 1764 sizes are identical to the `armeabi-v7a` build's.

The same path builds a 64-bit Linux port: `cmake -DSWR_PORT_LINUX=ON -DSWR_PORT_WASM=ON
-DWASI_SDK_PATH=... -DWABT_PATH=...` (needs a 64-bit SDL3 instead of the i686 one).

## Controls

Both kinds of control press the keys of the game's default keyboard bindings, so the game's own
control settings still apply (`src/Port/port_input.c`).

**Touch** (shown while no gamepad is connected). The controls sit in the bars left and right of
the 4:3 picture:

| Control | Key | |
|---|---|---|
| Stick (lower left) | arrow keys, analog | steer and pitch; walks through menus |
| THRUST | Enter | thrust; selects in menus |
| BOOST | Left Shift | boost |
| BRAKE | S | brake |
| SLIDE | Space | slide |
| FIX | R | repair |
| pause sign | Escape | pause; back in menus |
| CAM / BACK | Grave accent / Tab | camera / look back |

A touch anywhere else acts as the mouse in the picture.

**Gamepad**: left stick or D-pad to steer, pitch and move through menus; A to thrust and select;
B to go back; right trigger to thrust; left trigger to brake; X to boost; Y to repair; LB to slide;
RB to look back; right stick to roll; Back for camera; Start to pause. Gamepads work in the Linux
port too.

The back button acts as Escape.

## Runtime notes

- Tested with the retail game (the 1.0 CD's `gnome` folder) on an Android 14 x86_64 emulator,
  which runs 64-bit code only: the `x86_64` build plays the intro videos, shows the menus with
  their text, takes the on-screen controls (THRUST confirms in menus), goes through player, pod
  and track selection, and runs a race on Tatooine with the HUD, timer and minimap. `arm64-v8a`
  is built the same way but was not run on a device. No 32-bit build was run with game data
  after the changes of December 2026 (`-fwrapv`, the texture `QueryInterface` fix).
- In that test the intro videos did not skip on a tap, Enter, Escape or the BACK control.

- The screen stays in landscape, fullscreen (immersive: no status or navigation bar; a swipe
  from an edge shows them for a moment). The game's frame is letterboxed (aspect kept) into the
  window's safe area, the part no camera cutout, gesture zone or visible system bar covers, and
  the touch controls are laid out in the same area; touch and mouse positions map back to the
  game's coordinates. (From Android 15 an app's window always extends under the system bars;
  before the 64-bit build asked for fullscreen, the game was drawn under them there.)
- Android recreates an activity for some changes it cannot declare as handled, such as the
  resource overlays loaded a few seconds after the device boots. SDL cannot carry on in a new
  activity, so the game closes; starting it again works. Seen on the emulator when the game was
  started right after boot.
- Rendering (`src/Port/port_gpu.c`, after Thraen's SDL GPU renderer) goes through SDL's GPU
  API, on Vulkan. SDL picks the swapchain's format and alpha mode, leaves rotation to the
  compositor and rebuilds the swapchain when the app comes back from the background. Tested on
  the Android 14 x86_64 emulator (SwiftShader, which has every Vulkan feature): menus, the
  pre-race video and a race render letterboxed with the touch controls, and the picture comes
  back after Home and reopening.
