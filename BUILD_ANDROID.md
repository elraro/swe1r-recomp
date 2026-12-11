# Android port build (SDL3 + Vulkan)

The Android port is the Linux port (`BUILD_LINUX_PORT.md`) built with the NDK: the same
`src/Port` code (SDL3 window/input/audio, DirectDraw/Direct3D on Vulkan), compiled as `libmain.so`
and started by SDL's Java activity. The Gradle project is in `android/`.

## What runs where

- **ABIs: `armeabi-v7a` and `x86` only.** The game keeps pointers in 32-bit slots (retail data
  layout, data relocations, the hook table), so there is no 64-bit build. A phone whose CPU can
  no longer run 32-bit apps cannot run it. That includes many recent arm64-only phones, such as
  Pixel 7 and later and others built on ARMv9 cores without AArch32. `x86` is for the emulator
  (an image that lists `x86` in `ro.product.cpu.abilist`) and x86 Chromebooks.
- Vulkan 1.0 is required (Android 7.0, API 24, and later).
- Game assets are not included. Copy `data/` and `SWEP1RCR.EXE` from an installed copy of the
  PC game into a folder named `SWE1R` at the top of the device's shared storage:

  ```
  /storage/emulated/0/SWE1R/      (/sdcard/SWE1R)
      data/
      SWEP1RCR.EXE
  ```

  Any file manager can do this, as can a computer over USB, or adb:

  ```sh
  adb shell mkdir -p /sdcard/SWE1R
  adb push data SWEP1RCR.EXE /sdcard/SWE1R/
  ```

  Reading that folder needs the storage permission. On first start the app opens the
  "All files access" setting (Android 11 and later) or asks for storage access (Android 6 to 10).
  Allow it, then start the app again.

  The app's own folder, `/storage/emulated/0/Android/data/org.swe1r.port/files/`, is used first if
  it holds the game, and needs no permission. On Android 11 and later, though, adb and most file
  managers cannot write there. (Tested on an Android 11 x86 emulator: `adb push` to `/sdcard/SWE1R`
  works; `adb push` into `Android/data/...` is denied.)

  If the game is in neither place, the app shows a message naming both folders. The port's log is
  always `swe1r.log` in the app's own folder. Saves go to `data/player` and `data/config` next to
  the game data, as on PC.

## Requirements

- JDK 17 or later
- Android SDK with platform `android-35`, NDK `27.2.12479018` and CMake `3.22.1`
  (`sdkmanager "ndk;27.2.12479018" "cmake;3.22.1" "platforms;android-35"`)
- Python 3 with `jinja2` (the code generators run at build time)
- The submodules: `git submodule update --init` (`third_party/SDL` is SDL 3.4.22,
  `third_party/smushplay` the video player)

The smushplay patch (`third_party/patches/smushplay-port.patch`) is applied by CMake when the
submodule is still unpatched.

## Build

```sh
cd android
./gradlew assembleDebug
```

If the `python3` CMake finds has no `jinja2`, name one that does:
`./gradlew assembleDebug -Pswr.python=/usr/bin/python3` (or `SWR_PYTHON=/usr/bin/python3`).

The APK is `android/app/build/outputs/apk/debug/app-debug.apk`, debug-signed, so it installs
directly:

```sh
adb install -r android/app/build/outputs/apk/debug/app-debug.apk
```

CI (`.github/workflows/android.yml`) builds it on every push and pull request and uploads it as
the workflow artifact `swe1r-android-<commit>`. A push of several commits builds its newest one.
Each CI run signs with a fresh debug key, so a CI APK does not install over one from another run:
uninstall first. Uninstalling deletes the app's own folder, but not `/sdcard/SWE1R`.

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

- The screen stays in landscape, fullscreen. The game's frame is letterboxed (aspect kept) into
  the screen, and touch and mouse positions map back to the game's coordinates.
- Vulkan: the swapchain takes the format and alpha mode the surface offers (Android surfaces often
  have only RGBA8/INHERIT), leaves rotation to the compositor, and is recreated when the app comes
  back from the background.
