# Gravity Rush - native static-recompilation port

A native port of the PlayStation Vita game *Gravity Rush* (PCSA00011) for Windows and Android (arm64).
There is **no emulator** in the shipped program: the game's ARMv7 code is statically recompiled to C
(`recomp/`), compiled natively, and linked against a from-scratch runtime (`runtime/`) that reimplements the
Vita system APIs the game imports (kernel, file I/O, SceGxm -> Vulkan, audio, video, input, motion).
Game shaders are translated offline from GXP (SGX543 USSE) to SPIR-V (`shadertool/`).

## Status

* Boots and is playable into the first chapter on desktop (Windows) and on a Samsung Galaxy S25+ (Android, Vulkan).
* 60 fps (binary patches to the game's frame timing, `tools/patches60.py`), resolution scaling, gamepad and touch input,
  gyro via Android sensors.
* Work in progress: later chapters are untested, expect bugs. See `meta/*_status.md` for per-subsystem notes.

## Legal notice - you must bring your own game

This repository contains **no game assets, no game code, no shaders, no encryption keys and no Sony material**.
To use it you must own *Gravity Rush* (PCSA00011) and supply your own legally dumped and **decrypted** copy
(`eboot.bin.elf`, the decrypted app directory with `Gravite.psarc`, etc.). Everything derived from the game
(generated C in `gen*/`, translated shaders, function tables) is produced locally from your copy by the tools here and is
git-ignored. This project is not affiliated with, endorsed by, or sponsored by Sony Interactive Entertainment.
"PlayStation" and "PS Vita" are trademarks of their owners. See `LICENSE` and `THIRD_PARTY_NOTICES.md`.

## Pipeline (from your own dump).

1. Analyse `eboot.bin.elf` (Ghidra scripts in `meta/scripts/`, `tools/imports.py`) to produce `meta/functions.json`,
   `meta/jumptables.json`, `meta/imports*.json` (git-ignored, game-derived). NID tables: `meta/db.yml`, `runtime/core/nid_*`.
2. `python recomp/main.py` (needs Python 3.11 + capstone; set `GR_ELF` where scripts ask for the ELF path) -> `gen/*.c`.
3. `python shadertool/scan.py <Gravite.psarc> <eboot.bin.elf>` then `python shadertool/build_all.py` -> SPIR-V
   (needs glslang in `third_party/glslang`).
4. Build the runtime + host (below).

## Build - desktop (Windows)

Requirements: CMake >= 3.20, Ninja, a MinGW-w64 GCC (UCRT, e.g. WinLibs), Vulkan SDK/headers, SDL2 development files
(`third_party/SDL2-*`), volk, Vulkan-Headers (placed under `third_party/`). Fetch the AAC decoder with
`powershell -ExecutionPolicy Bypass -File tools/fetch_aac.ps1` (downloads FAAD2 into `third_party/faad2`).

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build          # use -DGR_MAX_JOBS / -DGR_MAX_GEN_JOBS if the generated code exhausts RAM
```

Run `grport.exe` with `GR_APP_ROOT` pointing at your `ux0/app/PCSA00011` folder (see `meta/android_build.md` for the knobs).

## Build - Android

Requirements: Android SDK + NDK 27.0.12077973, CMake 3.31, JDK 21. Then:

```
./build_android.ps1            # or: cd android && ./gradlew assembleDebug -Pabis=arm64-v8a
```

Install the APK and push your game data and decrypted ELF with `adb` as described in `meta/android_build.md`.
Android binaries are distributed under GPLv3 terms (Apache-2.0 NDK/AndroidX components).

## Layout

`recomp/` recompiler - `runtime/` native runtime (`core`, `gxm`, `media`, `input`) - `shadertool/` GXP->SPIR-V -
`desktop/` Windows host - `android/` Android app - `tools/`, `meta/` analysis tooling and notes.

## Licence

GPL-2.0-or-later (`LICENSE`). Third-party components: `THIRD_PARTY_NOTICES.md`.
