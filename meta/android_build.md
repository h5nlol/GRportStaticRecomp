# Gravity Rush native port — Android build, test and tester guide

Status (2026-11-27): the real runtime + generated code (`gen/`) run on Android. Verified on the x86_64 emulator `grport`
(API 35, Vulkan via host GPU): health warning -> opening 3D scene (floating island, apple tree) -> "Tap the Apple"
(real touch input works) -> apple falls -> black frame (= the known avPlayer/movie stall, same as desktop).
Screenshots: `port/meta/shots/android_*.png`. The arm64 build also boots on the same emulator through its ARM translation
layer (reaches the JAPAN Studio logo and the opening; `android_arm64_translated.png`), which exercises the arm64 code paths (setjmp,
fibers asm, mmap reservation) but is no substitute for real hardware: the first run on the S25+ is the real test.
A forced SIGSEGV writes the runtime crash dump (guest registers, last 256 imports) into `gravityport.log`; the previous run's log
is kept as `gravityport.prev.log`. Share Log (FileProvider + ACTION_SEND), pause/resume (HOME + relaunch) work.

- Package `com.gravityport.app`, `NativeActivity` subclass `MainActivity` (landscape, immersive, "Share Log" button).
- ABIs `arm64-v8a` (device) and `x86_64` (emulator). minSdk 29, target/compile 35, NDK 27.0.12077973, CMake 3.31.6, JDK 21.

## 1. Tester guide (the friend with the Samsung S25+)

NEW (wave 5): **only the APK, no PC, no adb.** You need the APK, the game's own `.pkg` (Vita PSN package of Gravity Rush, PCSA00011
version 01.01, ~1.5 GB) and its license (a zRIF text string, or the `work.bin` / `.rif` file). Steps:
1. Install `app-debug-arm64.apk` (installing over an older build keeps data and saves) and open **Gravity Rush**.
2. Tap **1. Import game (.pkg)** and pick the package with the system file picker (Downloads, SD card, ... no storage permission needed).
3. License: paste the zRIF text into the box (or tap **Paste**), **or** tap **Pick work.bin / .rif file** (a text file holding the zRIF works too).
4. Tap **Start import**. A progress bar shows "Copying game files" then "Decrypting game data" (a few minutes; keep the screen on, free space
   needed ~4 GB during the import, ~1.6 GB remain). The `.pkg` can be deleted afterwards.
5. The launcher now shows **Play** (plus Re-import and Delete game data; saves are kept by Delete).
Errors are shown in a dialog: "This build supports PCSA00011 version 01.01 only" (other version/region), wrong/mismatching license,
incomplete .pkg, not enough space. A failed or cancelled import cleans up after itself.

The old manual method (adb + `install_and_push.bat`) still works, but is no longer needed: shaders and `functions.json` ship inside the
APK (`assets/shaders`, `assets/meta/functions.json`, extracted to `<files>/shaders` and `<files>/meta/functions.json` on first start after an
update), and the importer produces `eboot.bin.elf` + `ux0/app/PCSA00011`.

### 1.1 Files and where they go (written by the importer; for reference)
Everything lives in the app's external files dir `/sdcard/Android/data/com.gravityport.app/files/` (call it `FILES`):

| What | Where | Produced by |
|---|---|---|
| game data folder `PCSA00011` (Gravite.psarc, sce_sys, ... 214 files, byte-identical to a Vita3K install) | `FILES/ux0/app/PCSA00011/` | importer |
| decrypted eboot ELF `eboot.bin.elf` (SHA-256 e73b0aaa...a325 is verified) | `FILES/eboot.bin.elf` | importer |
| marker `import_complete.txt` (written last; launcher shows Play only when marker + elf + Gravite.psarc exist) | `FILES/` | importer |
| translated shaders (~1235 `*.spv`/`*.json`) | `FILES/shaders/` | APK assets |
| symbol names for crash reports `functions.json` (optional) | `FILES/meta/functions.json` | APK assets |
| optional knobs file (see 1.4) | `FILES/gr_env.txt` | user |

What the runtime reads at run time: the eboot ELF (`rt_boot`), `ux0/app/PCSA00011/**` (Gravite.psarc, sce_sys, sce_module, sysdata via fios),
`shaders/`, `meta/functions.json` (only for naming guest functions in crash dumps; absent = fine), `gr_settings.txt`/`gr_env.txt`, plus its own
writable `save/`, `ux0/`, `pipeline_cache.bin`. Nothing else.

### 1.2 Import internals (android/app/src/main/cpp/import, own implementation from the format descriptions)
`gr_import.c` (+ `gr_crypto.c`: AES-128/256, SHA-1/256, HMAC, inflate with preset dictionary; `jni_import.c`; built as `libgrimport.so`, loaded only
by the launcher process; `GameImporter.java` + `LauncherActivity` UI). Streaming, never loads the .pkg (SAF file descriptor + `pread`):
- zRIF = base64 + zlib(preset dictionary) -> 512-byte rif; klicensee = rif[0x50..0x60]; rif content id must equal the pkg content id.
- PKG: AES-128-CTR (key = AES-ECB(pkg key for key type 2/3/4, iv)), item table, files written into `<files>/import_tmp/PCSA00011`.
- Pass 1 extracts only `sce_pfs/files.db`, `unicv.db`, `eboot.bin`, `param.sfo`, PFS-decrypts the eboot, SELF -> ELF (NPDRM metadata decryption,
  AES-CTR segments, zlib), SHA-256 compared with the baked hash of the eboot the gen code was recompiled from: a different version aborts
  early with "This build supports PCSA00011 version 01.01 only".
- Pass 2 extracts the rest; every encrypted image file is matched to its `unicv.db` signature table (HMAC of the first sector) and decrypted in place
  (per-0x8000-sector AES-CBC with key = AES-dec(contract key, klicensee), tweak/IV from the table's dbseed); files not in `files.db`
  (sce_pfs, sce_sys/package) are dropped; then the staging dir is renamed to `ux0/app/PCSA00011`, the ELF moved to `eboot.bin.elf`, marker written.
- Key material (PKG keys, PFS constants, SELF metadata/NPDRM keys, zRIF dictionary) is ONLY in `import/keys_private.h` (git-ignored; generate with
  `python android/tools/gen_keys_private.py`, template `keys_example.h`). CMake and the header fail with a clear message when it is missing.
- Desktop test harness: `android/tools/import_test_build.sh out.exe` then `out.exe game.pkg license(work.bin|zrif.txt) dest_dir`.
  Verified 2026-11-28 with `reverse/GravityRush.pkg` + `work.bin` and with the zRIF: 214 files byte-identical to `vita/ux0/app/PCSA00011`
  (including eboot.bin), `eboot.bin.elf` SHA-256 identical to `reverse/PCSA00011/eboot.bin.elf`; ~12 s on the PC.

### 1.2b Launching and controls
First start takes ~10 s to initialise, the health warning appears after ~20 s, the opening 3D scene at ~30-40 s. The game is landscape and
letterboxes the 16:9 picture (widescreen option in the launcher). Controls: touch screen = Vita front touch, a Bluetooth/USB gamepad = Vita buttons
(A=cross, B=circle, X=square, Y=triangle, shoulders/triggers, sticks, d-pad, Start/Select), gyro/accelerometer = Vita motion sensors.

### 1.3 Sending logs back
- In the app: tap **Share Log** (top right) -> pick Messenger/Drive/e-mail. It sends `gravityport.log` (everything the
  runtime prints, plus the crash dump with guest function name/registers when it crashes).
- After a crash the same button still works after relaunch, but the relaunch overwrites `gravityport.log`; the previous run
  is kept as `FILES/gravityport.prev.log` (send that one: `adb pull
  /sdcard/Android/data/com.gravityport.app/files/gravityport.prev.log`).
- With a cable: `adb pull /sdcard/Android/data/com.gravityport.app/files/gravityport.log` (+ `gravityport.prev.log`,
  `runtime.log`), and `adb logcat -d -s GravityPort > logcat.txt`; `adb logcat -d | findstr /i "gravityport tombstone DEBUG"`
  also catches native crashes (signal 11 with a tombstone) that never reached our handler.
- Please also tell us: phone/Android version, whether the picture/sound is right, and the lines
  `GXM: GPU ...`, `framebuffer fetch path: A|B`, `AAudio stream: ...`, `surface caps: ...` from the log.

### 1.4 Optional knobs: `FILES/gr_env.txt`
One `KEY=VALUE` per line (`#` comments), applied as environment variables before boot. Useful ones:
`GR_SCALE=2` render scale (0.5..4, gxm default 2.0 = 1920x1088), `GXM_FBFETCH=A|B` force the framebuffer-fetch path,
`GR_TRACE_IMPORTS=1` (very verbose), `GXM_TRACE=1` (per draw), `GR_LOG_LEVEL=0` (debug), `GR_GYRO_SENS=1.0`,
`GR_GYRO_INVERT=<mask>`, `GR_ACCEL_SIGN=-1`, `GR_REAR_REGIONS=x0,y0,x1,y1` (screen region acting as the rear touch pad),
`GR_AUTOTOUCH` / `GR_AUTOPRESS` are desktop-only. Delete the file to go back to defaults.

## 2. Building

### 2.1 One command (both ABIs, Gradle runs CMake)
From ``: `.\build_android.ps1` (debug) / `-Configuration Release`; APK:
`port/android/app/build/outputs/apk/debug/app-debug.apk`. Single ABI: `cd android; .\gradlew.bat assembleDebug -Pabis=arm64-v8a`
(or `x86_64`). A full native build compiles the 113 MB of generated C: **~12 min per ABI on this PC** (full arm64 Gradle build measured: 11m43s), up to ~3 GB RAM per gen TU;
gen compiles are capped to 3 parallel jobs by `GR_MAX_GEN_JOBS` (set in `app/src/main/cpp/CMakeLists.txt`, override with
`-DGR_MAX_GEN_JOBS=N`); the generated code is built `-O1 -g0` (`GR_GEN_OPT`). Incremental rebuilds only recompile what changed
(except changes to `runtime/guest.h`, which every gen TU includes).

### 2.2 Structure
`app/src/main/cpp/CMakeLists.txt` does `add_subdirectory(<port>)` of the top-level `port/CMakeLists.txt` with
`GR_BUILD_DESKTOP=OFF` (no top-level edits), which provides `rt_core rt_gxm rt_media rt_input grgen`, and links them
whole-archive into `libgravityport.so` together with the Android shell:
- `main.cpp` — `android_main`: init, wait for the ANativeWindow, `rt_boot()`; the glue thread is the runtime's host main thread
  (it pumps `plat_pump_events()` every 4 ms: lifecycle, input, sensors).
- `platform_android.cpp` — `runtime/platform.h` for Android: paths, logging, `ANativeWindow` -> `VkSurfaceKHR`
  (`VK_KHR_android_surface`, created lazily; blocks until a window exists; TERM_WINDOW bumps `plat_surface_generation()` so the
  renderer rebuilds surface+swapchain), touch (letterbox-corrected, short taps held 120 ms so a game frame sees them), gamepad,
  gyro/accel (200 Hz `ASensorEventQueue`, converted with `inp_android_to_screen()` using the live display rotation),
  AAudio output (48 kHz s16 stereo, low latency, restarts on disconnect), JNI (display rotation, toast, log path).
- `gr_log.c` — logcat tag `GravityPort` + `FILES/gravityport.log` (every `rt_log` line goes here via `plat_log`; stderr is
  dup'ed into the same file so crash dumps are included); previous log rotated to `gravityport.prev.log`.
- `gr_crash.c` — early crash handler (before `rt_boot`); the runtime then installs its own guest-aware one.
- `MainActivity.java` — NativeActivity + Share Log overlay (FileProvider + ACTION_SEND), `showToast()` for the shell.
- `gr_vulkan.cpp`, `triangle_spv.h`, `shaders/` — the old shell-only triangle renderer; no longer built (kept for reference).

### 2.3 Fast dev loop (no Gradle-CMake)
`port/android/nativebuild/<abi>` holds my own CMake/Ninja build dirs; `port/android/dev_install.sh [abi]` runs ninja there, copies the
`.so` into `jnilibs-dev/`, builds the APK with `-Pprebuilt=<dir>` (skips CMake inside Gradle), installs on the connected
device/emulator and starts it. Data push for an emulator/phone with adb: `port/android/push_data.ps1`.
Configure once: `cmake -S app/src/main/cpp -B nativebuild/<abi> -G Ninja -DCMAKE_TOOLCHAIN_FILE=%NDK%/build/cmake/android.toolchain.cmake
-DANDROID_ABI=<abi> -DANDROID_PLATFORM=android-29 -DANDROID_STL=c++_static -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON -DCMAKE_BUILD_TYPE=Debug -DANDROID_NDK=%NDK%`.

### 2.4 Emulator (`grport`)
`emulator -avd grport -gpu host -no-snapshot -memory 6144` (WHPX; the AVD data partition is 6 GB: game data is 1.5 GB). Host
Vulkan is passed through (here: RTX 3060, no `VK_EXT_rasterization_order_attachment_access` -> fb_fetch path **B**; the Adreno
830 is expected to pick path **A** automatically: `gxm_vk_core.cpp` looks for the EXT/ARM extension). `adb shell` may only create
directories in `FILES` itself, not inside directories the app created (they are `rwxr-x---`); the app now creates dirs 0770, and
`push_data.ps1` is meant to run before the first launch. Drive virtual sensors: `adb emu sensor set gyroscope 0.4:-0.8:1.2`.
Touch: `adb shell input swipe X Y X Y 150` (a 150 ms press; the default `input tap` is very short).

## 3. Changes made outside `port/android`
- `runtime/core/fios.c`: `#include <unistd.h>` for `ftruncate` (bionic needs it).
- `runtime/guest.h`, `runtime/core/rt_setjmp.h`, `runtime/core/libc.c`, `runtime/core/kernel.c`: **clang-aarch64 has no
  `__builtin_setjmp/longjmp`** (the arm64 NDK build failed on every generated function using guest setjmp). New macros
  `RT_SJ_WORDS/RT_SJ_SET/RT_SJ_LONG`: unchanged `__builtin_*` everywhere except clang+aarch64, where bionic `_setjmp/_longjmp` with a
  40-word buffer is used. `RT_GUEST_SETJMP` (gen) keeps the same name and is still inline in the generated function's frame.
  (Requires the next recompiler run to keep using `RT_GUEST_SETJMP`; no gen/ edits.)
- No changes to the top-level CMakeLists, `runtime/gxm`, `runtime/media`, `shadertool`, `gen*`.

## 4. Known issues / notes for the other agents
- **Display rotation**: gxm picks `preTransform = caps.currentTransform` and renders unrotated. On a natural-portrait phone in a
  landscape activity that is `ROTATE_90`, which would give a sideways image. The Android platform layer therefore interposes the
  Vulkan loader entry points handed to gxm (`plat_vk_get_instance_proc_addr` returns a wrapper): it reports
  `currentTransform = IDENTITY` with the landscape window extent, and turns `VK_SUBOPTIMAL_KHR` from `vkQueuePresentKHR` into
  success (otherwise the swapchain was rebuilt every frame). The compositor does the 90 degree rotation. A cleaner, cheaper
  solution (render pre-rotated, or set `ci.preTransform` properly and ignore SUBOPTIMAL in `vk_present`) belongs in gxm
  (`gxm_vk_core.cpp` `create_swapchain`/`vk_present`) — I was told not to touch gxm, so this lives in the platform layer for now.
- Touch is mapped into the letterboxed 960x544 rect (aspect preserved by gxm's present blit). The picture is not stretched to 20:9.
- `plat_fatal` shows a toast and sets quit; `rt_fatal` then `_exit(3)`s.
- Android 13+ file managers cannot write to `Android/data`; adb is the supported copy method. Moving game data to a shared
  location would need MANAGE_EXTERNAL_STORAGE (not implemented).
- Data that must be copied is Sony-derived (eboot ELF, shaders, game files); never commit them or the friend package.
- Android lifecycle: the guest keeps running while paused; a lost window blocks the presenting thread in `plat_vk_create_surface`
  until a new window exists.
- Performance on Adreno 830 is untested; generated code is `-O1`. If it is CPU-bound try `-DGR_GEN_OPT="-O2 -g0"` (slower build)
  and `GR_SCALE=1`. The 60 fps patch sets are selectable: `gradlew assembleDebug -PgenDir=gen60` (or `gen60s2`) -> `-DGR_GEN_DIR` (top-level option; untested on Android).

## 5. Wave 2 (Nov 28): perf, controls, settings, packaging  (for the tester: install the new APK over the old one, data is kept)

What changed for the tester
- App is now called **Gravity Rush** with the cat icon on white. Opening it shows a small launcher/settings screen: **Play**, frame rate
  (30 / 60 fps), internal resolution (0.75x..3x, default 2x), PS4-style triggers on/off, left-stick multiplier (default 1.4x),
  FPS overlay, verbose performance log, "skip this screen next time". Settings are saved to `FILES/gr_settings.txt` (KEY=VALUE, same
  syntax as gr_env.txt, which still overrides it).
- **Exit/menu**: hold the **Back** button (or Back gesture held) in game -> menu: Resume / FPS overlay on-off / Recenter gyro / Share log /
  Graphics & control settings (restarts into the launcher) / Quit game. Quit kills the game process.
- **Controls**: Android L1 = Vita L, R1 = Vita R (R1 = gravity float). (Before, L1/R1 produced the PSTV L1/R1 bits that the game ignores,
  and the triggers were the Vita shoulders: that was the swap.) L2/R2 are the PS4 Remastered extras, implemented by synthesising the
  front-touch gestures the Vita game expects: **L2 + R2 held = Gravity Slide** (two fingers at the bottom corners, default
  (0.10,0.90) and (0.90,0.90) of the panel, override `GR_SLIDE_TOUCH=x1,y1,x2,y2`), **R2 alone (or tap) = dodge** (a 160 ms swipe from the screen centre in the
  left-stick direction, forward when the stick rests; R2 is held back 70 ms to see whether L2 follows). Left stick is multiplied by
  `GR_STICK_MULT` (1.4, clamped per axis) so diagonals reach full run speed. `GR_PS4_CONTROLS=0` turns the trigger gestures off (triggers then
  act as Vita L/R as well). The log shows "PS4 triggers: gravity slide touches DOWN/UP" and "dodge swipe dir" so we can see whether it fired.
  UNVERIFIED on hardware: the exact slide touch regions the game wants (taken from meta/gyro.md: "bottom-left + bottom-right").
- **FPS overlay**: top-left, from the launcher or the in-game menu (counts vkQueuePresentKHR).
- **60 fps**: the APK carries two native libs, `libgravityport.so` (gen, stock 30) and `libgravityport60.so` (gen60s2); the launcher picks
  `Game30Activity` or `Game60Activity` (both in process `:game`). APK ~80 MB (libs are compressed, `useLegacyPackaging=true`).
- **Perf**: the shipped libs are now `Release` (-O3 runtime incl. gxm/openh264/faad2; the old APK was a Debug CMake build = -O0 for everything
  but rt_core) with gen at `-O2 -g0`, stripped by Gradle, non-debuggable (still signed with the debug key so it installs over the old APK).
  The log now contains periodic perf summaries (every `GR_PERF` seconds, default 10, 0 = off):
  `PERF fps:` (presented fps avg/min/max), `PERF host CPU total ...top: <thread>[tid]=%` (all host threads, incl. the renderer),
  `PERF cpu freq: cpuN=MHz` (when readable), `PERF window: ...` + one `PERF   <guest thread> cpu % | guest-code % | <import> % | wait:<kind> %`
  line per busy guest thread (50 ms sampler: share of time executing recompiled code vs inside an import such as sceGxm*/sceDisplay* vs waiting on a
  semaphore/event/delay). That table is what tells us whether the game is CPU-bound or blocked. `GXM_PROFILE=1` (settings: verbose performance
  log, or gr_env.txt) additionally prints the gxm render-thread breakdown.
  Other perf changes: guest threads get host names, nice values (GraviteMain/DrawThread -8, gfx/display -6, audio -4, background +4; logged if
  refused) and CPU affinity (all cores >= 70% of the fastest core's frequency, GraviteMain/DrawThread on the >= 90% "prime" cores; topology is
  logged as `cpu topology:`); indirect guest calls (`rt_lookup`) use a hash instead of a 15-step binary search; the log file is buffered
  (it used to do a write() per line onto the FUSE-backed sdcard; WARN/ERROR lines and a 200 ms timer flush it) and logcat only gets WARN/ERROR + the first 400 info lines.
  No busy-waits / coarse sleeps were found in the core sync primitives (all condvar based; `kwait` uses `pthread_cond_timedwait`).
  The 4 GB guest space is a PROT_NONE+NORESERVE mapping committed with mprotect on demand, nothing is pre-touched.
- gyro: the earlier agent's `platform_android.cpp` edits compile and were reviewed (quaternion remap re-derived by hand for ROTATION_90, sensor
  queue, recenter); `meta/gyro_runtime_patch.diff` was applied to `runtime/platform.h` + `runtime/input/{input.h,input.c}` (the diff has CRLF line
  endings: `tr -d '\r' < diff | patch -p1`). Not yet verified on a real phone.

Build / package (arm64, no emulation): `android/build_native.sh arm64-rel gen` and `android/build_native.sh arm64-rel60 gen60s2`
(CMake+Ninja Release, `GR_GEN_OPT=-O2;-g0`, gen jobs capped at 3 each; ~25 min each from scratch), then `android/package_apk.sh` stages
both libs and runs Gradle `assembleRelease` -> `android/friend_package/app-debug-arm64.apk`. Icons: `python android/tools/make_icons.py`.
The Gradle-CMake route (`gradlew assembleDebug`) now also forces a Release native build (`-DGR_ANDROID_DEBUG=ON` to opt out) but only builds one gen variant.

## 6. Wave 3 (Nov 28): clocks / ADPF, GPU counters, tester defaults

Why: the S25+ log showed only ~156% of one core used and cpu0-5 sitting at 1152 MHz (max 3532), cpu6-7 at 1017-3283 MHz, fps 16-60: the
governor saw short, bursty, blocked threads and never ramped. Changes (android/ only, no gen/runtime edits):
- **ADPF** (`gr_perfhint.cpp`): an `APerformanceHint` session (libandroid, resolved with dlsym, Android 13+; older phones skip it) over the hot
  threads GraviteMain, DrawThread, HavokWorkerThread (both), SceGxmDisplayQueue, Gfx::Render*/VisibilityTest, GRAVITEANIM. Target work duration = frame
  time (33.3 ms at 30 fps, 16.7 ms at 60 fps, from `GR_FRAMERATE`); every `vkQueuePresentKHR` (the wrapper already in platform_android.cpp, so no
  gxm/platform.h hook was needed) reports the present-to-present interval as the actual duration (capped at 100 ms). Threads are re-scanned every
  2 s (guest threads start late) and the session is recreated when the set changes. `GR_HINT=0` disables it.
- **Game Mode**: manifest `appCategory="game"`, `isGame`, `res/xml/game_mode_config.xml` (performance mode supported, battery mode not), and
  `GameManager.setGameState(GAMEPLAY_UNINTERRUPTIBLE)` while the game is in front (API 33+). Screen is kept on (FLAG_KEEP_SCREEN_ON, already present).
- **Sustained performance mode** (optional, off by default since it can cap peak clocks): `GR_SUSTAINED=1` in `gr_env.txt` -> `Window.setSustainedPerformanceMode`.
- **Thread placement**: the existing policy in `runtime/core/kernel.c` (not touched, owned by the Havok agent) pins GraviteMain+DrawThread to the
  cores >= 90% of the fastest (cpu6-7 on the S25+), everything else to all 8 cores; with nothing else loaded that is already spread. The log now prints
  `PERF placement: <thread>[tid] last cpu N, allowed <list>` every ~15 s for the hot threads so we can see where they really run.
- **GPU line**: `PERF gpu busy X%, gpu clock Y MHz, battery temp, ADPF reports N` (kgsl `gpu_busy_percentage`, falls back to `gpubusy`; clock from
  `gpuclk` / devfreq / `clock_mhz`). Lines with unreadable GPU counters are reduced to battery temp + ADPF report count (a count that keeps rising = hints are flowing).
- **Defaults**: `GXM_RENDER_AREA=1` is now set natively when neither gr_settings.txt nor gr_env.txt sets it (set `GXM_RENDER_AREA=0` to compare).
- Build: `-O2 -g0` gen (cap 3 jobs), Release runtime, two libs (30 fps gen, 60 fps gen60s2) as in section 5.

Logs to send back (Share log in the in-game menu, or `gravityport.log`): the lines starting `ADPF:`, `cpu topology:`, `PERF fps`, `PERF host CPU`,
`PERF cpu freq`, `PERF gpu`, `PERF placement`, and the `PERF   <thread>` table, from a ~2 minute run in a heavy area (city + fighting). Please also note
the phone's Game Mode setting (Samsung: Game Booster / Settings > Advanced features > Game Launcher "performance"), whether battery saver was on, and if it
was warm. Try `GR_SUSTAINED=1` and `GR_HINT=0` in `gr_env.txt` as A/B runs if the clocks still stay low.

## 7. Wave 4 (Nov 28, 05:39): hang fix + gxm per-draw CPU pass + widescreen/touch  (APK only, install over the old one)

APK: `android/friend_package/app-debug-arm64.apk` (48 MB, release, debug-signed so it updates in place; keeps data/saves).
Built with both gen variants fully recompiled against the GSPIN/GBARRIER recomp (`gen` 30 fps and `gen60s2`, -O2 -g0, 3 jobs, no compile errors, no edits needed).
Contents: Havok spin-loop hang fix (GSPIN/GBARRIER, rt_spin_wait backoff), sceGxmDraw CPU pass (25 -> ~9 us/draw on desktop), widescreen gameplay
(launcher toggle "Widescreen gameplay", default ON, `GR_WIDESCREEN=1`; touch remapped via `gxm_present_rect`), ADPF/Game Mode from wave 3.

What the tester needs: **only the APK.** Shaders now ship inside the APK (`assets/shaders`, 1235 files = current `shadertool/out` *.spv/*.json, 14 widescreen
fragment shaders regenerated). `MainActivity.extractShaders()` (runs before the native thread starts) copies them to `<files>/shaders` whenever the APK
was updated (stamp file `shaders/.apkstamp` = package lastUpdateTime), overwriting the old ones. So the old `friend_package/support/shaders` folder
does NOT need re-copying (it was also refreshed from shadertool/out for completeness). `package_apk.sh` stages `shadertool/out/*.spv|json` into
`app/src/main/assets/shaders` (git-ignored) before Gradle; rebuild shaders -> rerun `package_apk.sh`.

Smoke test (x86_64 AVD `grport`, arm64 translation): installed over the old build, launcher OK, Play -> shaders extracted (1236 files + stamp),
gr_settings has GR_WIDESCREEN=1, log "GXM: widescreen on: aspect 2.2222", camera aspect patched at BeginScene, health warning -> opening island scene,
no crash/native signal in ~100 s (emulated fps is meaningless: 3-30). Not verified: touch alignment, anything on real hardware.

Logs to send back: Share Log after ~2 min of play in the city (fighting if possible) -> the `PERF fps`, `PERF host CPU`, `PERF cpu freq`, `PERF gpu`,
`PERF placement` lines and the `PERF   <thread>` table (compare DrawThread/VisibilityTestThread CPU% and sceGxmDraw % with the previous 69%/65%),
plus `GXM:` profile lines. Also report: any hang (screen frozen > 10 s), whether touch/HUD buttons line up in widescreen, floating reticle and comic panels.

## 8. Wave 5 (Nov 28): in-app import, icon, gxm crash fix, crash base address
- Import flow, formats and key handling: section 1 / 1.2. Emulator test (x86_64 AVD `grport`, arm64 APK through translation): pkg + work.bin pushed to
  Downloads, picked through the system picker, import finished in ~1 minute, 214 files + ELF sha OK, Play booted and streamed assets from the imported data.
- `libgrimport.so` is a separate small lib (build: `nativebuild/import-<abi>` standalone CMake, or via the main CMake `add_subdirectory(import)`); `package_apk.sh`
  stages it and `meta/functions.json` (-> `assets/meta`, git-ignored) into the APK.
- APK includes the gxm crash fix (fragment-program dedupe + HUD anchor inheritance): both gen variants relinked against the current rt_gxm before packaging.
- `crash_report` (runtime/core/rt_log.c) now also logs `CRASH: pc is in <lib>, load base <addr>, offset in lib <hex>` on Android (dladdr), so crash logs can be
  symbolised with `llvm-addr2line -e libgravityport.so <offset>` (use the unstripped lib from nativebuild).
- Icon: cat centred by the visual bounding box, adaptive foreground scaled 0.50 -> 0.54 of the 108 dp layer (farthest point stays inside the 72 dp visible circle).

## 9. Wave 6 (Nov 28): gxm perf round 2 + codegen speed  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (release, debug-signed -> updates in place, keeps data/saves/settings; no re-import needed).
Built with `android/build_native.sh arm64-rel gen`, `arm64-rel60 gen60s2` (both fully recompiled, -O2 -g0, because `runtime/guest_fp.h` is included by every gen TU), then `android/package_apk.sh`.
What changed for the tester (no new settings):
- gxm: uniform buffers the shader does not use are skipped per draw (needs `assets/shaders/*.json`, already bundled and re-extracted on update), direct depth sampling (about half the depth copies gone), submit batching (~13 -> ~7 submits/frame). Desktop: ~16 -> ~9-11 us per sceGxmDraw.
- codegen: native fp32 fast path for normal inputs (exact slow path otherwise; 0 mismatches over 1e9 pairs), direct-mapped `rt_lookup` table. Expected: less guest CPU in both 30 and 60 fps modes (GraviteMain/Havok/Draw threads).
- Includes everything from waves 3-5 (hang fix, widescreen, import, crash fixes).
Tester instructions: install the new APK over the old one (do NOT uninstall), Play as usual. Play ~2 min in the city (fighting if possible), then Back-hold menu -> Share Log and send it.
Compare in the log: `PERF fps`, `PERF host CPU`, `PERF cpu freq`, `PERF gpu` lines, the `PERF   <thread>` table (DrawThread / VisibilityTestThread CPU% and sceGxmDraw %, wave 4 city: 69%/65%), the `GXM:` profile lines; also report hangs (>10 s frozen) and crashes.
Build notes: no compile errors, no source edits needed. Libs grew (unstripped 65 -> 88 MB; in-APK 76 MB each) because of the inlined fp32 fast path, so the APK is ~64 MB (was 48 MB).
Smoke test (x86_64 AVD `grport`, installed over the wave 5 APK): launcher OK, Play -> "GXM: widescreen on", opening apple-tree scene rendering ~2.5 min in, no native crash signal. Not verified on hardware.

## 10. Wave 7 (Nov 28): controls round 2 (feedback_s25_6 items 7-11)
Settings are in the launcher (Controls section) and mirrored in the in-game Back-hold menu where noted.
- **Gravity Slide steering with the left stick (item 7)**: while L2+R2 (or the virtual L2/R2) are held, the two synthesised slide fingers move together
  horizontally with left stick X (`platform_android.cpp: synth_touches_locked`). Max travel = `GR_SLIDE_STEER` x panel width (default 0.20, `0` = fingers
  static as before; launcher slider "Gravity Slide stick steering", 0..60 %); the offset is slew-limited (1.6 panel widths/s) so the game sees a moving
  finger, and both fingers keep their spacing (clamped to 0.02..0.98). Log line (max 1/s while steering): `slide steer: stick .. -> fingers x=..,..`.
  CAVEAT: meta/gyro.md says the game's slide steering reads the device roll quaternion while both bottom corners are touched; the tester says the Vita steers by
  moving the fingers. The default slide fingers moved from (0.10,0.90)/(0.90,0.90) to (0.22,0.90)/(0.78,0.90) so the pair has room to move (`GR_SLIDE_TOUCH` still overrides). Which one the game really uses is unverified; if the fingers do nothing, roll injection is the next step.
- **Camera reset on R3 (item 8)**: `runtime/input/input.c put_ctrl`: R3 (without L3, so the L3+R3 gyro-recenter chord is unchanged) also sets the D-pad down bit,
  which is the Vita camera reset. D-pad down still works. The touch controls have a "Cam" button (= R3).
- **Cross = Yes on Yes/No popups (item 9)**: `runtime/input/input.c yn_cross_filter`. Detection: the game has two static instances of its YesNo window class
  (vtable 0x8150f944): `0x81687b78` (Lua `yesnoView` / `yesnoWithPreGemCnt`, used by `Fn_Common_Yesno_Start` = quest/mission start) and `0x81687d68`
  (`yesnoView_Sys`, pause menu "quit to title" and FUN_81118bf0). Popup is open when guest bytes `+0x0c` (scene built) and `+0x0d` (shown) are set, `+0x0f` (locked)
  is clear and the word `+0x1ec` (result) is 0. A fresh Cross press (not one held while the popup appeared) writes `+0xe8 = 1`, which the window's update
  (FUN_813cdb40) turns into result "Yes" exactly like the Yes tap; the game's own cancel (Circle, `DAT_81683ec8` bit 3) already answers No. Cross is masked from
  the game while a popup is open. `GR_CROSS_YES=0` disables. Log: `Cross -> Yes on popup instance N`. Derived from the decompilation + the Lua scripts in the psarc
  (sm01_a.lua / EventScript_Common.lua); NOT yet exercised in a running game (no quest popup reached on the desktop/emulator).
- **Hide overlay buttons (item 10)**: launcher toggle "Hide overlay buttons" (pref `hide_overlay`) or `GR_HIDE_OVERLAY=1` in gr_env.txt; also toggled live in the Back-hold menu.
  The menu always offers Share log / Recenter.
- **On-screen touch controls (item 11)**: `TouchControls.java` (+ JNI `nativeTouchButton/nativeTouchStick` in MainActivity -> `platform_android.cpp`
  g_vk_*/g_vstick, merged into `plat_get_input` like a gamepad, so L2+R2 slide, R2 dodge, stick multiplier, L3/R3 chords all work). One non-focusable PopupWindow per
  control (split touch), so touches outside the controls still reach the game as Vita front touch. Layout (landscape): left stick bottom-left, face buttons
  bottom-right, camera (right) stick left of them, "Cam" (R3) above it, L2/L1 and R2/R1 on the screen edges at 20-45 % height, Select/Start small at the bottom
  centre; sizes scale with screen height (min 44 dp), semi-transparent, centre of the screen free. Setting: Auto (default: shown only while no gamepad is
  connected, re-evaluated on plug/unplug), Always on, Off (launcher radio group, in-game Back-hold menu item cycles, `GR_TOUCH_CONTROLS=auto|1|0` in gr_env.txt).
  L1/R1 = Vita L/R (R1 = float).

## 11. Wave 7 tester build (Nov 28): HUD/aspect + render fixes + controls round 2  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (63.7 MB, release, debug-signed -> updates in place, keeps data/saves/settings; do NOT uninstall, no re-import).
Built with `android/build_native.sh arm64-rel gen`, `arm64-rel60 gen60s2` (both recompiled: `gen_002.c` changed by the widescreen marker patch), then `android/package_apk.sh`. No compile errors, no source edits. Shaders staged into the APK were verified byte-identical to `shadertool/out` (1235 files incl. the 14 regenerated fragpos shaders; push constants 112 B). `keys_private.h` present.
Contents (since wave 6):
- Widescreen: world-marker projection patch (FUN_8115751c always uses the 16:9 boot aspect); aspect selector in the launcher (Native / 16:9 / 21:9 / 4:3 / custom), narrow mode, per-widget HUD anchoring, perspective-UI (float reticle) fix.
- Render: visibility-query fixes (skipped test -> visible, split accumulation, `GXM_VIS_HOLD=2`), main-menu white edge fix.
- Controls: Gravity Slide stick steering (`GR_SLIDE_STEER`), R3 = camera reset, Cross = Yes on quest popup, hide-overlay option, on-screen touch controls (auto when no gamepad). Details in section 10.
What to test: (1) float reticle no longer stretched; (2) HP bar does not jump/escape inside the quest circle; (3) pop-in of distant geometry (sky, tracks) - if still present, enable `GXM_VISLOG=1` in gr_env.txt and send the log; (4) Nevi arm (missing/flickering sub-object); (5) slide steering with the left stick during L2+R2 (does the character actually steer?); (6) Cross answers Yes on the quest start popup; (7) touch controls (visible without a gamepad, all buttons/sticks work, Cam button, hide-overlay option); (8) each aspect option, HUD alignment and touch alignment.
Smoke test (x86_64 AVD `grport`, installed over wave 6): launcher shows Frame rate, Resolution, Aspect options (21:9, 4:3, custom...), Controls (slide steering, touch controls Auto/Always/Off); Play -> "GXM: widescreen on: aspect 2.2222", opening scene renders with the on-screen touch controls (no gamepad), no native crash signal after ~100 s. Not verified on hardware: reticle, HP bar, pop-in, slide steering, quest popup.
Note: `package_apk.sh` printed "ninja: build log version is too new; starting over" and rebuilt arm64-rel fully (~10 min extra); harmless.

## 12. 120 fps (experimental, Samsung S25+ 120 Hz panel)
- Third native lib `libgravityport120.so` (= `gen120/`, from `meta/patches_120fps.json` + `meta/patches_widescreen_markers.json`, regenerated with
  `python recomp/main.py --patches meta/patches_120fps.json --patches meta/patches_widescreen_markers.json --stage 2 --out gen120`), `Game120Activity`
  (process `:game`, `android.app.lib_name=gravityport120`) and a third launcher radio "120 fps (experimental, needs a 120 Hz display)" (pref `framerate=120`,
  `GR_FRAMERATE=120` in gr_settings.txt). 30/60 are unchanged.
- Display: `Game120Activity.onCreate` sets `preferredDisplayModeId` (same physical size, refresh >= 119 Hz) and `preferredRefreshRate=120`; natively
  `platform_android.cpp request_window_frame_rate()` calls `ANativeWindow_setFrameRateWithChangeStrategy(window, 120, FIXED_SOURCE, ONLY_IF_SEAMLESS)` (API 31, falls back
  to `ANativeWindow_setFrameRate`, API 30; resolved with dlsym since minSdk is 29) whenever `GR_FRAMERATE >= 90`; the log shows `setFrameRate(120, FIXED_SOURCE) -> 0`.
  Present mode is unchanged (gxm prefers MAILBOX > IMMEDIATE > FIFO; `GXM_PRESENT_MODE=fifo` forces FIFO). Pacing comes from the runtime's virtual vblank, not the swapchain.
- ADPF target = 1000/120 = 8.33 ms automatically (`gr_perfhint.cpp` already derived it from `GR_FRAMERATE`).
- APK size: 63.7 MB with 2 libs -> **91.5 MB with 3 libs** (each lib 76.7 MB uncompressed, ~14-27 MB compressed), far below the 200 MB limit, so ONE APK carries all
  three variants (no separate flavour needed). Built 2026-11-28 with `build_native.sh arm64-rel120 gen120` + `package_apk.sh` (also rebuilt 30/60 libs for the gxm_display/platform_android change); install over the old APK, data is kept.
  Desktop verification of gen120: 116.5-118 fps, normal game speed (meta/fps60_status.md). Untested on the S25+ itself. `android/package_apk.sh` stages `nativebuild/arm64-rel120` -> `libgravityport120.so` (falls back to the 60 fps lib with a warning).
- Build: `android/build_native.sh arm64-rel120 gen120` then `android/package_apk.sh`.

## 13. Wave 8 (Nov 29): slide steering by injected tilt + save import/export  (source only; APK NOT rebuilt, see below)
- **Gravity Slide steering = injected roll (tester: the Vita steers by TILTING the console).** The platform layer sets `PlatInput.slide_active` / `slide_stick` (left stick X, -1..+1)
  while the slide is active (Android: L2+R2 on a gamepad or the on-screen controls, in `synth_touches_locked`; desktop `platform_sdl.c`: gamepad L2+R2; test scripts: `GR_INPUT_SCRIPT=slide:T0-T1:stick`).
  `runtime/input/input.c motion_update_locked/sceMotionGetState` (shared by both hosts) then adds a roll about the screen normal on top of the real phone tilt: target = -stick x `GR_SLIDE_TILT_DEG`
  (stick right = clockwise roll = steer right; sign verified from decomp_018 `FUN_81435290`, gyro.md 3.2), smoothed (tau 60 ms in, 150 ms out, so it ramps in/out and is 0 after the slide).
  It is applied consistently to `deviceQuat` (post-multiplied roll), `acceleration` (gravity vector rotated by -roll) and `angularVelocity.z` (+ roll rate). If the game re-anchors its relative orientation
  (`DAT_8168c2b0`, camera-mode changes) while a roll is injected, the anchor is corrected so the injected roll does not become the new neutral.
  Game side (decomp_018.c:39288-39330): steer = sign(x) * (|x| - 0.1) / 0.9 with x = sin(roll), so full-stick roll of 35 deg gives steer ~0.52, 45 deg ~0.67, 60 deg ~0.85 (the roll is NOT clamped to a full turn
  before that formula; use a larger angle for sharper turns).
- Settings: `GR_SLIDE_TILT_DEG` default **35** (launcher slider "Gravity Slide stick tilt", 0..70, pref `slide_tilt_deg`, 0 = off), `GR_SLIDE_STEER` default **0** (finger-moving alternative kept, slider 0..60 %).
- **Save import / export** (Launcher -> "Save data"): "Import save (Vita3K / Vita folder or .zip)" opens a dialog -> `ACTION_OPEN_DOCUMENT_TREE` (folder) or `ACTION_OPEN_DOCUMENT` (zip);
  "Export save (zip)" uses `ACTION_CREATE_DOCUMENT` (`gravity_rush_save.zip`, entries `save/data0000.bin`, `save/data0020.bin`, `save/sce_sys/...`). Code: `SaveTransfer.java`.
  Import: finds the folder holding the save (any depth: the Vita3K `.../savedata/PCSA00011` folder, a parent of it, or the `save` folder of this port, also inside a zip), copies ONLY
  `data<NNNN>.bin`, `sce_sys/sdslot.dat`, `sce_sys/slot<N>.bin` (whitelist -> no path traversal; empty files are skipped; needs a non-empty data file), stages them in `<files>/save_import_tmp`, then moves the old
  `<files>/save` to `<files>/save_backup_<yyyyMMdd_HHmmss>/` (the 5 newest backups are kept) and renames the staged folder to `<files>/save`. Result dialog says what was imported / where the backup is.
  Run while the game is not running (launcher only). Untested on a phone (no SAF picker on the desktop); the logic compiles (javac against android-35) and the runtime half is verified on desktop (runtime_core_status.md).
- APK: not rebuilt in this wave, because meta/widescreen_status.md and meta/gxm_status.md have no section dated today (latest 2026-11-28), i.e. the other agents' runtime/gxm work is not confirmed finished. Build later with
  `android/build_native.sh arm64-rel gen`, `arm64-rel60 gen60s2`, `arm64-rel120 gen120`, then `android/package_apk.sh` (one APK, all three variants).

## 14. Wave 9 (Nov 29): tester APK rebuilt (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.5 MB, 3 native libs 30/60/120, release, debug-signed -> installs over the old APK, data/settings kept; do NOT uninstall).
Built with `build_native.sh arm64-rel gen`, `arm64-rel60 gen60s2`, `arm64-rel120 gen120` + packaging. Contains: section 13 (slide steering = injected tilt from the stick, launcher "Export save (zip)" / "Import save" via SaveTransfer.java),
Vita3K `sdslot.dat` support (runtime/core/stubs.c), START-skip media race fixes (runtime/media), and the final runtime/gxm of the HUD-anchoring and pop-in/120 draw-path agents (gxm lib compiled after their last edit, gxm_vk_draw.cpp 01:16). Shaders staged = byte-identical to `shadertool/out` (1235 files).
Tester: install over the old APK; to send his save use Launcher -> Save data -> "Export save (zip)" (Android blocks copying from Android/data) and send the zip; slide steering now uses the left stick as tilt (slider "Gravity Slide stick tilt", default 35 deg).
Build note: the ninja build logs were reset (version mismatch warnings) so the 30 fps build recompiled gen (without the .genlock, my mistake; the 60/120 builds held it). `package_apk.sh` would trigger another full rebuild for the same reason; the staging/gradle half was run by hand instead. Not tested on hardware.

## 15. Wave 10 (Nov 29): tester APK rebuilt (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.5 MB, 3 native libs 30/60/120, release, debug-signed -> install over the old APK, data/settings/saves kept; do NOT uninstall).
Built with `build_native.sh`-equivalent ninja -j3 under `.genlock`: `arm64-rel gen`, `arm64-rel60 gen60s2`, `arm64-rel120 gen120` (gen60s2 and gen120 fully recompiled: regenerated with 6 new projectile-speed patches; `gen/` unchanged), then packaged by hand (package_apk.sh minus its ninja steps, to avoid the stale-log full rebuild). No compile errors. Shaders staged = byte-identical to `shadertool/out` (1235 files).
Contains (since wave 9): runtime/gxm (exposure luminance writeback = Lost City Ruins brightness fix; comic-screen latch; 120 fps free-running pacing, 2.0 render-scale cap, query readback without WAIT; HUD cluster anchoring with skinned extents + marker fix); runtime/core kernel.c (WaitThreadEnd on self/uid 0 returns an error: fixes the Continue-after-death hang); android gr_perfhint.cpp (ADPF target 80% at >= 90 fps).
Tester: install over the old APK. What to test: (1) Lost City Ruins brightness (should no longer be too dark/bright); (2) projectile speed at 60 and at 120 fps (enemy shots should travel at the same speed as at 30); (3) 120 fps smoothness (frame pacing, no stutter, temperature); (4) comic scenes with a custom aspect; (5) HP bar / gravity gauge and world markers placement (all aspects); (6) Continue after death (no hang). Send logs via the usual path if anything misbehaves. Not tested on hardware.

## 16. UI redesign: launcher + in-game menu (Nov 29, feedback_s25_10 items 5-6)  (Java/resources only; APK `friend_package/app-ui-preview.apk`)
Built with Gradle `assembleRelease -Pprebuilt=jnilibs-rel` on the already staged wave-10 native libs (no native rebuild), written to `android/friend_package/app-ui-preview.apk` (main `app-debug-arm64.apk` untouched). Screenshots (x86_64 AVD, one instance, killed afterwards): `meta/tester/fb_1129b/ui_shots/` (home/saves/settings in portrait + landscape, loading, in-game panel). The in-game panel was only checked in a throw-away preview activity (the game itself cannot run on the emulator without real game data): panel, scrim, handle tap verified; Back callback / loading overlay / live toggles in the real game are UNTESTED on hardware.
- Design language taken from the tester concept (`ui_theme/pk`): navy radial background (#0f161e / #1a2a35), teal #6fd3db, wide-spaced light caps titles, 1 dp teal-bordered 2 dp-radius cards/buttons with chevrons, segmented controls, pill toggles, 2 dp progress bar, cat logo as vector drawables (`res/drawable/logo_cat*.xml`, from the concept SVG). System sans (light/medium + letter spacing), no font bundled. Title "GRAVITY RUSH", tag "NATIVE PORT" (never "Remastered"). Code: `Ui.java` (all widgets), `LauncherActivity.java` (rewritten), `GameMenu.java` (in-game panel), `SaveSlots.java`, `ShaderStore.java`.
- **Home**: logo, title, save card (latest save: slot name = slot param title, e.g. "Auto-Save", date/time, episode = subtitle), CONTINUE / NEW GAME / SETTINGS, caption "NATIVE BUILD · VULKAN", version tag. Tapping the card opens the **save list** (every slot from `save/sce_sys/slot<N>.bin` or Vita3K `sdslot.dat`, with name, date, episode, play time/detail; first row "Newest save"). The choice is stored in pref `load_slot` (-1 = newest) and written as `GR_LOAD_SLOT=N` to `gr_settings.txt` on Continue (cleared on New game and after a save import).
- **GR_LOAD_SLOT runtime hook**: `runtime/core/stubs.c sd_Result` (LOAD dialog): if `GR_LOAD_SLOT=N` is set and slot N is in the dialog's list and exists, it is the chosen slot instead of the newest (logs `savedata: GR_LOAD_SLOT=.. -> slot ..`). Needs the next native build of rt_core (not in this APK's libs: until then Continue loads the newest save; the picker UI and the setting are already in place).
- **NEW GAME**: the runtime has no new-game entry point, so it launches the game without `GR_LOAD_SLOT` and the game's own title menu is used (pick New Game there). Documented, no auto-tap.
- **Settings** (all earlier options kept, same pref keys): PERFORMANCE (frame rate 30/60/120, resolution 0.75x..3x segmented, FPS overlay, verbose perf log), DISPLAY (aspect Native/16:9/21:9/4:3/Custom + custom field, hide overlay buttons), CONTROLS (PS4 triggers, touch controls Auto/On/Off, left stick multiplier, slide tilt, slide finger steering sliders), DATA (import game .pkg, import save, export save zip, delete game data), ABOUT (skip the launcher toggle, version, help). Two columns in landscape >= 700 dp, single centred column otherwise. Import (PKG/license/progress) screens restyled, logic unchanged.
- **Portrait + landscape**: the launcher activity is `fullUser` and handles orientation/size changes itself (rebuilds the current screen, no state loss); insets/cutouts padded; the game activities stay `sensorLandscape`.
- **Loading screen**: "PREPARING SHADERS" with a real progress bar = extraction of the 1235 shader files (`ShaderStore.ensure`, same `.apkstamp` logic, now done by the launcher before the game starts; `MainActivity.extractShaders` stays as a no-op fallback), then "LAUNCHING". There is no per-pipeline progress from the runtime (the VkPipelineCache is filled lazily during play), so in the game process a start-up overlay (same look) covers the black boot period until the first frame is presented: "BUILDING SHADER CACHE" when `pipeline_cache.bin` does not exist yet, "STARTING GAME" otherwise (indeterminate bar, max 2 min).
- **In-game menu** (`GameMenu.java`): slide-in panel from the left (header, RESUME, live settings FPS overlay / hide overlay buttons / touch controls Auto-On-Off, Recenter gyro, Share log, Settings, Quit to launcher, Quit game; Settings and Quit to launcher ask for confirmation because the game process is killed). NativeActivity does not draw views in its decor, so it is a PopupWindow (full-screen scrim while open: tap outside / swipe left / Resume close it). Opening: (1) **Back gesture / button**: API 33+ `OnBackInvokedCallback` (+ manifest `enableOnBackInvokedCallback`), `onBackPressed` fallback, and (source only, needs a native rebuild) `platform_android.cpp` now also opens the menu on a short Back press (API < 33, where the key reaches the native input queue); long press still works. (2) a 20 dp edge strip at the left screen edge (split-touch popup, tiny teal handle, tap or drag right opens the panel); everything else keeps going to the game. With gesture navigation the system takes the very edge swipe as Back, which opens the same menu.
- Not changed: gen libs, gxm, input. Files outside `android/`: `runtime/core/stubs.c` (GR_LOAD_SLOT), `android/.../platform_android.cpp` (Back UP -> menu).

## 17. Wave 11 (Nov 29): tester APK with the new launcher + audio/120 fps/veiling/Kat-combo fixes  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB, 3 native libs 30/60/120 + importer, release, debug-signed -> install over the old APK, data/settings/saves kept; do NOT uninstall). `app-ui-preview.apk` deleted (the new launcher is now in the main APK).
Built under `.genlock` with ninja -j3: `arm64-rel gen`, `arm64-rel60 gen60s2`, `arm64-rel120 gen120`, packaged by hand (package_apk.sh minus its ninja steps; script `android/w11_build.sh` for the native part). gen60s2/gen120 were regenerated with the Kat combo patches (228 entries); only `gen_009.c` (holds the combo function f_81421828) differs in content, so ninja recompiled just that TU for each (the other gen TUs are byte-identical to the previous objects). No compile errors. Shaders staged = shadertool/out (1235 .spv/.json files; only the unstaged `glsl` source dir differs).
Contains: new launcher (Ui.java, LauncherActivity rewrite, GameMenu.java, SaveSlots.java, ShaderStore.java, MainActivity/AndroidManifest edits, section 16); runtime/gxm (120 fps pacing fix in gxm_display.cpp; veiling fixes: path-A blend flag on all pipelines in fb-fetch passes, depth store on splits); runtime/media audio_out.inc.c audio queue fix; runtime/core/stubs.c GR_LOAD_SLOT; platform_android.cpp (short Back press opens the menu); Kat combo patches (60/120 libs).
Not smoke-tested on the emulator (the game cannot run there without real game data, see section 16; the resource rules forbid starting it for more); untested on hardware.
Tester notes:
- Install over the old APK. New launcher: home shows a save card; tap it for the save list (pick a slot) -> CONTINUE loads the chosen slot (Newest save = default). NEW GAME just starts the game: pick New Game on the game's own title screen.
- Back gesture (or Back button) / the thin strip at the left screen edge opens the in-game menu (Resume, live toggles, Share log, Settings, Quit).
- What to test: (1) audio in all modes (30/60/120 fps), with and without screen recording, and over Bluetooth headphones; (2) 120 fps: capped at 120 and normal game speed (not fast); (3) Kat combo: spam Square and also press slowly; does the kick lunge feel right?; (4) veiling (haze/ghosting) around plants and effects: if still present, add `GXM_FBF_FLAG_ALL=0` to `gr_env.txt` and retest, then instead `GXM_DEPTH_STORE=2` (A/B, one at a time) and report which helps; (5) pop-in; (6) launcher save picker, Continue loading the chosen slot, menu opening by Back. Send logs via Share log if anything misbehaves.

## 18. In-game save slot picker (Nov 29, feedback_s25_10 item 7 / s25_11 item 3)  (source only; needs the next native build: rt_core + platform_android.cpp; gen unchanged)
The game's own Load list (Continue on the title) and Save list (save menu at Kat's house) now show a real slot picker over the running game instead of the runtime auto-picking. Protocol/runtime side: runtime_core_status.md "Savedata dialog: platform slot picker".
- **Native** (`platform_android.cpp`): `plat_savedata_pick` copies the slots into Java arrays and calls `MainActivity.showSavePicker(mode, focus, ids[], exists[], titles[], subtitles[], details[], dates[], icons[])` (returns PENDING; state machine idle/open/answered in atomics); `Java_..._MainActivity_nativePickResult(slot)` (-1 = cancel) stores the answer, the next GetStatus poll returns it. `plat_savedata_abort` -> `hideSavePicker()`. While the picker is open the native input handler routes gamepad keys to Java instead of the game: D-pad up/down/left/right and left stick / hat up-down (edge triggered) = move, Cross (BUTTON_A) / Start / Enter / D-pad centre = confirm, Circle (BUTTON_B) / Back / Esc = cancel (-> `MainActivity.pickerKey(cmd)`); other pad buttons are swallowed (key-up still passes so nothing sticks), hat is hidden from the game. Game keeps rendering (no pause).
- **Java**: `SavePicker.java` (new): full-screen PopupWindow (same mechanism as GameMenu / TouchControls, so the render loop is untouched), scrim + centred panel (<= 620 dp) in the Ui.java language (`Ui.Bg` background, logo + caps title "LOAD GAME" / "SAVE GAME", teal-bordered cards, selected card = primary gradient, Cancel button). Card = optional thumbnail (96x54 dp, only if the game wrote a slot icon file), slot name (slot param title, e.g. Auto-Save) caps, date/time right, episode text, play-time/detail line; save mode also shows "Empty slot / No data - save here". Touch: tap a card (scrolls); gamepad: see above, selection starts on the game's focused slot (save) or the first listed existing slot (load). Save mode on an existing slot opens an "Overwrite?" stage (default selection = Back; Overwrite / Back; Circle = back). `MainActivity`: `showSavePicker/hideSavePicker/pickerKey` (called from native on any thread, hop to UI thread), Back gesture / `onBackPressed` while the picker is open = cancel / step back instead of opening the in-game menu; in-game menu is closed when the picker opens.
- Compile-checked only: `gradlew :app:compileReleaseJavaWithJavac -Pprebuilt=jnilibs-rel` OK; `platform_android.cpp` and `stubs.c` compile for arm64 (nativebuild/arm64-rel objects). NOT run on the emulator (the game needs real game data; picker UI never seen rendered) and NOT on hardware: needs the tester to check that the dialog appears on Continue / the Kat's-house save menu, that touch and gamepad both work, and that the game resumes correctly after pick and after cancel (cancel path returns result = USER_CANCELED; the game's handling of it is untested).
- Desktop: `desktop/platform_sdl.c` hook = PLAT_PICK_AUTO (or `GR_SAVE_PICK=<slot>`), behaviour unchanged.
- Desktop regression (one 100 s run, build_lk rt_core + core-lib set of build_core, ruins_save, autotouch Continue): `sceSaveDataDialogInit: mode 2 disp 2 ... (auto-finished)` -> `GetResult: mode 2 -> picked slot 0 exists 1` -> `sceIoOpen(savedata0:data0000.bin) -> fd 100`: load via the auto-pick path unchanged. Save mode (Kat's house) and the picker UI were not exercised.

## 19. Wave 12 (Nov 29): tester APK with the in-game save picker, float camera, left-stick fixes, veiling debug tooling  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB, 3 native libs 30/60/120 + importer, release, debug-signed -> install over the old APK, data/settings/saves kept; do NOT uninstall).
Built under `.genlock` with `android/w11_build.sh` (ninja -j3: `arm64-rel gen`, `arm64-rel60 gen60s2`, `arm64-rel120 gen120`), packaged by hand (package_apk.sh minus its ninja steps). gen60s2/gen120 regenerated first with the 234-entry patch set (float camera + float bob) + the widescreen marker patch. No native compile errors; Java compiled clean (`:app:compileReleaseJavaWithJavac`, no edits needed). Shaders staged = shadertool/out (1235 .spv/.json files). Not run on emulator or hardware.
Contains: in-game save slot picker (section 18: SavePicker.java, MainActivity, platform_android.cpp JNI, stubs.c); veiling debug tooling (gxm draw ring `GXM_DRAWRING` / `GXM_CAPTURE_DIR`, in-game menu "Capture effects log", Share log with multiple attachments, launcher Settings > Graphics debug toggles); left-stick knee fix in `norm_axis_to_u8`; float camera + float bob patches in the 60/120 libs.
Tester notes:
- Install over the old APK. In-game Load (Continue on the title) and Save (Kat's house) now show a slot list: tap a card or use the gamepad (D-pad/left stick move, Cross confirm, Circle cancel); saving onto an existing slot asks "Overwrite?" first.
- Float camera and left-stick changes: check that the camera is smooth at 60/120 fps and that small left-stick movements walk slowly (no dead jump at the start).
- Veiling debug (hazy holes/ghosting after pulses at the flower): Settings > Graphics debug > Effects capture ON, restart the game. At the flower, open the in-game menu (Back gesture or left-edge strip) and tap "Capture effects log" right after a broken pulse, then "Share log" and send it. Then try the toggles one at a time (Graphics debug, restart each time): first `GXM_FBFETCH=B`, then `GXM_DEPTH_COPY=1`; report whether the holes vanish with each.

## 20. Wave 13 (Nov 29): tester APK with retuned float camera, floating stick gate, GXM_ROA_DS veiling candidate  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB, versionCode 13 / versionName 0.13.0 (was 2 / 0.2.0), 3 native libs 30/60/120 + libgrimport.so, release, debug-signed with the same debug key -> install over the old APK, data/settings/saves kept; do NOT uninstall).
Built under `.genlock` with `android/w11_build.sh` (ninja -j3; only `gen_000.c` recompiled per lib + runtime libs + platform_android.cpp), packaged by hand as in section 17. No compile errors (platform_android.cpp compiled clean for arm64, no edits needed); Java compiled clean. Shaders staged = shadertool/out (1235 files). Not run on emulator or hardware.
Contains: retuned float camera patches in gen60s2/gen120 (attack_timing.md s12: cam rate (30/fps)^(1/3)); `input_player_floating()` gate (rt_imports.c rt_call stamping): GR_STICK_MULT applies only while not floating/aiming; GXM_ROA_DS rasterization-order depth/stencil access on path A, ON by default, new launcher toggle Settings > Graphics debug "No ordered depth/stencil access" = `GXM_ROA_DS=0`; draw ring now logs self-sample (t0) / other-RT+depth (t1) texture masks in "Capture effects log".
Tester: check whether the veiling holes at the flower / float bubble are gone (default). If still there, capture an effects log; if new artefacts appear, retest with the `GXM_ROA_DS=0` toggle. Check float camera smoothness at 60/120 and that the left stick is 1:1 while floating (multiplier only on foot).

### 20b. Wave 13.1 (Nov 29): Java-only rebuild of the share/capture menu items  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB, versionCode 14 / versionName 0.13.1, same debug signing cert as wave 13 (SHA-256 c6db17d9...), install over it). Only MainActivity.java changed: "Share log" now shares just the log file; "Capture effects log" writes the gxm_trigger file, waits up to 20 s for the new gxm_drawlog_N.txt and then opens its own share chooser. Native libs NOT rebuilt: the 4 libs in jnilibs-rel from wave 13 were reused (CRCs identical to the wave 13 APK); 1235 shader assets. Built with `gradlew assembleRelease -Pabis=arm64-v8a -Pprebuilt=.../jnilibs-rel` (package_apk.sh minus ninja/staging); Java compiled clean. Not run on emulator or hardware.

### 20c. Wave 13.2 (Nov 29): gxm env toggles fix  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB, versionCode 15 / versionName 0.13.2, same debug signing cert as wave 13/13.1 (SHA-256 c6db17d9...), install over it). Bug: on Android the gr_settings.txt env vars are setenv()'d after the native lib is loaded, so file-scope `getenv()` initializers in runtime/gxm never saw launcher toggles (GXM_DRAWRING capture, GXM_DEPTH_COPY, GXM_DEPTH_STORE, ...). Fix: `gxm_env_reload()` in gxm_vk_draw.cpp re-reads them (three HUD flags lost `const`), called in gxm_vk_core.cpp device init right before the GXM_ROA_DS line; `g_batch` (GXM_BATCH_SUBMIT) is non-const and re-read there too. Built with `android/w11_build.sh` under `.genlock` (only gxm_vk_core.cpp/gxm_vk_draw.cpp recompiled per lib, no gen TUs, no compile errors), packaged as in 20b (package_apk.sh minus the gravityport ninja steps; first gradle run hit a transient packageRelease failure, plain rerun OK). Checked: 4 .so in lib/arm64-v8a (3 gravityport libs new CRCs, libgrimport unchanged), 1235 shader assets, all 3 libs contain "draw ring written". Desktop: both files compile with build_lk's flags (object written to a scratch dir). Not run on emulator or hardware.
Tester: launcher Settings > Graphics debug toggles (Effects capture, GXM_DEPTH_COPY, GXM_DEPTH_STORE, ...) now actually take effect after restarting the game; redo the wave 12/13 veiling A/B tests with them.

## 21. Wave 14 (Nov 30): tester APK with turn-blend/float-rotation patches + fb-fetch barrier  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB, versionCode 16 / versionName 0.14.0, same debug signing cert as 0.13.x (SHA-256 c6db17d9...), install over it; data/settings/saves kept). Built with `android/w11_build.sh` under `.genlock` (ninja -j3; a few gen TUs per lib + rt_core/rt_gxm), packaged as in 20b/20c (package_apk.sh minus its ninja steps). No compile errors. Checked: 4 .so in lib/arm64-v8a, 1235 shader assets, all 3 gravityport libs contain "framebuffer fetch barrier on path A". Not run on emulator or hardware.
Contains: gen60s2/gen120 with 243 patch entries (on-foot turn blend + float body rotation fix, attack_timing.md s13); runtime/gxm GXM_FBF_BARRIER (by-region barrier between fb-fetch draws on Qualcomm path A, default on) + render-area granularity alignment (gxm_status.md round 5); framedump.cpp debug probes (inert); new launcher toggle Settings > Graphics debug "No fetch barrier" = `GXM_FBF_BARRIER=0`.
Tester: check whether the veiling around plants/float bubble is gone (default); if new artefacts or a big fps drop appear, retest with "No fetch barrier". Check on-foot left-stick turning (no slow arc) and float left-stick spin speed at 60/120.

## 22. Wave 15 (Dec 1): tester APK with cutscene speed / attack facing / velocity decay patches + gxm round 6 + slide camera roll removal  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB, versionCode 17 / versionName 0.15.0, same debug signing cert as 0.13.x/0.14.0 (SHA-256 c6db17d9...), install over it; data/settings/saves kept). Built with `android/w11_build.sh` under `.genlock` (ninja -j3; per lib gen_000/001/003/004/009 + rt_imports.c, framedump.cpp, gxm_vk_draw.cpp), packaged as in 20b/20c (package_apk.sh minus its gravityport ninja steps). No compile errors. Checked: 4 .so in lib/arm64-v8a, 1235 shader assets, versionCode 17, all 3 gravityport libs contain "GR_SLIDE_CAM_ROLL" and "framebuffer fetch barrier on path A". Not run on emulator or hardware.
Contains: gen60s2/gen120 with 275 patch entries (cutscene clock 1250/625 ticks per frame, 8 attack facing-blend + 21 velocity-decay entries; attack_timing.md s14, timing_audit.md); runtime/gxm round 6: GXM_FBF_EXTDEP (fb-fetch passes' external deps gain INPUT_ATTACHMENT_READ, default on), HUD latch release (GR_HUD_LATCH_RELEASE), bottom-right Auto-saving anchor (GR_HUD_BOTTOM_RIGHT) (gxm_status.md round 6, widescreen_status.md s12); rt_imports.c slide camera roll removal (GR_SLIDE_CAM_ROLL=1 restores), GR_PROBE_CALLHIST probe and framedump.cpp probes (inert). No launcher toggles added for the new env vars (set them in gr_env.txt).
Tester: cutscene speed at 60/120 (should match 30 fps wall time); black/magenta rectangle near the horizon gone (if not, retest with `GXM_FBF_EXTDEP=0`); Auto-saving text bottom-right; no camera roll on gravity slide; attack lunges / knockback feel at 60/120.

## 23. Wave 16 (Dec 1): tester APK 0.16.0 - BGM fix, Adreno fb-fetch path B default, HUD/comic fixes  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB / 91598875 B, versionCode 18 / versionName 0.16.0, same debug signing cert as 0.13.x-0.15.0
(SHA-256 c6db17d973536dca5046390746af4091011309f6f9bc39dd2861693360f867f2), install over it; data/settings/saves kept). Built with `android/w11_build.sh`
under `.genlock` (ninja -j3; per lib only media_all.c, gxm_vk_core.cpp, gxm_vk_draw.cpp + relink; no gen TU recompiled, gen/gen60s2/gen120 unchanged
since 0.15.0, 275 patch entries), packaged as in 20b/20c (package_apk.sh minus its gravityport ninja steps). No compile errors.
Checked: 4 .so in lib/arm64-v8a (libgravityport/60/120 + libgrimport), 1235 shader assets, versionCode 18, all 3 gravityport libs contain
"GR_HUD_COMIC_STRICT", "GR_HUD_PROMPT_EDGE", "GR_HUD_WIDE_BAND", "framebuffer fetch: Adreno -> path B by default" and "sceAudioOutGetAdopt(type".
Contains:
* runtime/media/audio_out.inc.c: `sceAudioOutGetAdopt` returns 1 (was 0 = "system BGM owns the port" -> sndx muted all area BGM; feedback_s25_14 item 5).
  Logs `sceAudioOutGetAdopt(type N) -> 1` once; the 5 s `audio:` log line now also prints `out peak / rms` of the mixed output.
  Desktop check (build_pc60, ruins save): GetAdopt called with type 1 (BGM) at 10.3 s, output rms ~1500-1700 continuously from 80-115 s while Kat stands idle.
* runtime/gxm/gxm_vk_core.cpp: Qualcomm/Adreno now defaults to fb-fetch path B (self-dependency + by-region barrier); `GXM_FBFETCH=A` restores 0.15.0.
* runtime/gxm/gxm_vk_draw.cpp: GR_HUD_COMIC_STRICT, GR_HUD_PROMPT_EDGE, GR_HUD_WIDE_BAND (comic page / challenge prompt / tutorial card layout).
* Launcher: Settings > Graphics debug "Framebuffer fetch: barrier path" (GXM_FBFETCH=B) replaced by **"Old effects path (A)"** (new key `gfx_fbfetch_a`,
  writes `GXM_FBFETCH=A`, default off; the old `gfx_fbfetch_b` pref is ignored). "No fetch barrier" kept (default off, only meaningful with path A).
* Float-exit landing (feedback_s25_14 item 1): measured, no patch (attack_timing.md section 15).
Not run on emulator or hardware. Tester: area BGM in the city and the ruins; black box / static noise on effects and on the special-ability recharge UI
(if worse, try "Old effects path (A)"); comic pages, challenge prompt and tutorial cards in widescreen; whether the in-air hang happens after a plain
L cancel or only after a gravity kick rebound.

## 24. Wave 17 (Dec 2): tester APK 0.17.0 - graphics rounds 8/9, dialogue prompts at the edges, "Effects mode" setting  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB / 91602495 B, versionCode 19 / versionName 0.17.0, same debug signing cert
(SHA-256 c6db17d973536dca5046390746af4091011309f6f9bc39dd2861693360f867f2), install over 0.16.0; data/settings/saves kept). Built with `android/w11_build.sh`
under `.genlock` (per lib only gxm_vk_core.cpp + gxm_vk_draw.cpp + relink; no gen TU recompiled, gen/gen60s2/gen120 unchanged, 275 patch entries), packaged as
in 20b/20c. No compile errors. Checked: 4 .so in lib/arm64-v8a, 1235 shader assets, versionCode 19, all 3 gravityport libs contain "GXM_FBF_SPLIT",
"GR_HUD_DIALOG_EDGE", "fbf-split" (and still "sceAudioOutGetAdopt(type"); classes.dex contains "Effects mode" and no "gfx_fbfetch_a" / "gfx_fbf_barrier_off".
Contains: runtime/gxm rounds 8/9 (default fb-fetch path A without the in-pass barrier on every GPU; GXM_FBF_SPLIT pass splitting before fb_fetch draws, logged as
"fbf-split ..." every 300 frames), widescreen GR_HUD_DIALOG_EDGE (dialogue Continue prompts at the edges).
Launcher: Settings > Graphics debug "Old effects path (A)" and "No fetch barrier" removed; replaced by ONE segmented setting **"Effects mode"** (new pref key
`effects_mode_v17`, int, default 0; the old keys are no longer read or written):
| option | writes to gr_settings.txt |
| :-- | :-- |
| Default | nothing (path A, no barrier) |
| Split passes (try for veiling) | `GXM_FBF_SPLIT=1` |
| Split + path B | `GXM_FBF_SPLIT=1`, `GXM_FBFETCH=B` |
| 0.16 barrier (reference) | `GXM_FBF_BARRIER=1` |
Control patches (float right-stick +15 %, air-movement decay) NOT included: awaiting the user's direct approval (attack_timing.md s16).
Not run on emulator or hardware; the new settings row was not looked at on a device (4 segments with short labels, full meaning in the description).

## 25. Wave 17.1 (Dec 2): tester APK 0.17.1 - two approved control changes  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB / 91602555 B, versionCode 20 / versionName 0.17.1, same debug cert
(SHA-256 c6db17d973536dca5046390746af4091011309f6f9bc39dd2861693360f867f2)). Same as 0.17.0 plus the user-approved patches (attack_timing.md s16.3):
float right-stick +15 % (`s2x_floatcam_rate_sens_*`) and air-movement post-revert decay 0.85 -> k^(30/fps) (`s2x_air_vel_decay_*` @0x811a46f8/0x811a4700),
60 and 120 only (30 fps code unchanged). gen60s2/gen120 regenerated (277 entries; gen_000.c + gen_003.c changed), `android/w11_build.sh` under `.genlock`
recompiled exactly those 2 TUs for arm64-rel60 and arm64-rel120 (arm64-rel: no work). Checked: 4 .so, 1235 shaders, versionCode 20; libgravityport60/120 changed vs
0.17.0, libgravityport.so byte-identical; all 3 libs still contain "GXM_FBF_SPLIT", "GR_HUD_DIALOG_EDGE", "fbf-split"; dex contains "Effects mode".
Desktop 60 fps sanity passed (float, float camera turn, L cancel/landing, run + jump). Not run on hardware. Tester: float right-stick speed (should feel ~15 % faster),
float release near the ground (pause gone?), normal jumps / air control unchanged; gravity slide camera sensitivity should be unchanged (not verified on desktop).

## 26. Wave 18 (Dec 2): tester APK 0.18.0 - gxm round 10 MSAA RT scaling, widescreen fixes, save dialog, "Finish This" Triangle prompt, gravity-fall drift damping  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.6 MB / 91636783 B, SHA-256 bbad7c8dec5893edc2746160c2764527e1496cf6f8807b8e419982fd339919c9,
versionCode 21 / versionName 0.18.0, same debug cert (SHA-256 c6db17d973536dca5046390746af4091011309f6f9bc39dd2861693360f867f2), arm64-v8a only; install over 0.17.1).
Contains (source already in the tree, no edits needed to compile):
* runtime/gxm/*: round 10 MSAA render-target viewport scaling (gxm_vk_draw.cpp, gxm_api.cpp, gxm_internal.h; `GXM_MSAA_RT`) + widescreen
  GR_WIDE_OVERLAY / GR_WIDE_BACKDROP / GR_WIDE_LATCH2, dialog edge via wide_bg.
* runtime/core/stubs.c: save dialog SubStatus fix. runtime/core/fios.c: txb "Finish This" Triangle prompt patch (logs `fios txb patch: ...`) + lua framefix.
  runtime/input/input.c: Triangle finisher.
* tools/patches60.py: new `s2x_gravfall_drift_damp_811a4d48` (FUN_811a469c gravity-mode air drift 0.95/frame -> k^(30/fps) via vsqrt; ep01_c gravity-intro softlock,
  meta/opening_softlock.md). 278 entries, `python tools/patches60.py` -> 278/278 verified, both JSONs contain the entry; gen60s2/gen120 gen_003.c contain the
  `fp32_sqrt(c->vfp.s[2], ...)` after `r4 + 0x1dc` in f_811a469c. 30 fps code (gen/) unchanged.
Build: bumped app/build.gradle (21 / 0.18.0); `android/w11_build.sh` under `.genlock` (ninja -j3): every variant recompiled stubs.c, fios.c, input.c and all 7 gxm TUs;
arm64-rel60 additionally gen60s2/gen_003.c, arm64-rel120 gen120/gen_003.c (nativebuild dirs pick the gen dir via cached `GR_GEN_DIR`: gen / gen60s2 / gen120), relink.
~5 min total, no compile errors. Packaged with package_apk.sh minus its gravityport ninja steps (as in 20b/20c).
Checks: apksigner verify OK, cert SHA-256 matches; `zipalign -c -P 16 4` OK; aapt2 badging versionCode 21 / 0.18.0, native-code arm64-v8a only; 4 .so
(libgravityport/60/120 changed vs 0.17.1 - new CRCs, nativebuild .so dated 10:30/10:33/10:35 Dec 2; libgrimport unchanged), 1235 shader assets; all 3 gravityport libs
contain "fios txb patch", "GR_WIDE_OVERLAY", "GR_WIDE_BACKDROP", "GR_WIDE_LATCH2", "GXM_MSAA_RT", "lua framefix" (and still "GXM_FBF_SPLIT", "GR_HUD_DIALOG_EDGE");
dex contains "Effects mode".
Desktop smoke (build_pc60 rebuilt under `.genlock`: gxm + stubs/fios/input + relink; ruins save, GR_WIDESCREEN=1 GR_SCALE=2, Continue taps + CROSS presses,
160 s): no crash, steady 60.0 fps, `CreateRenderTarget ... multisample 2` lines present, `fios txb patch: /arc0/txb/Ingame_EP_Datafile1_EN.txb -> 90660 bytes`,
lua framefix lines; only warnings are the 8 pre-existing `gheap mspace: out of memory` lines (same count in older build_ws7 / build_pc60 logs).
Not run on emulator or hardware. Tester: "Finish This" prompt shows Triangle and the finisher works; save dialog; widescreen overlays/backdrops/dialog edges;
MSAA-target effects in widescreen; the gravity intro (ep01_c) no longer softlocks at 60/120 fps.

## 27. Wave 19 (Dec 5): tester APK 0.18.1 - widescreen round 16, L2+R2 slide texts, apple R2/tap prompt, comic gyro sign continuity, s2x land/slidecam patches  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (91.65 MB / 91651567 B, SHA-256 9fc982d94fa068f72f25001aa11db6f611ef60c66d91350b7520852b97ecaed7,
versionCode 22 / versionName 0.18.1, same debug cert (SHA-256 c6db17d973536dca5046390746af4091011309f6f9bc39dd2861693360f867f2), arm64-v8a only; install over 0.18.0).
Steps (as in section 26): `python tools/patches60.py` -> 297 verified, 0 rejected (new: s2x_land_probe_dt_*, s2x_land_upright_blend_811a444e, s2x_slidecam_*).
gen60s2 and gen120 regenerated under `.genlock`: gen60s2 changed gen_000/003/009; gen120 changed gen_000/002/003/009; gen/ (30 fps) untouched (md5 identical).
app/build.gradle bumped to 22 / 0.18.1. `android/w11_build.sh` (ninja -j3, log android/w13_build.log) ALLDONE, no compile errors; packaged with package_apk.sh minus its gravityport ninja steps.
Runtime compiled in: gxm_vk_draw.cpp (GR_WIDE_MAPFILL / BLACKWINGS / INTROCARD / GR_HUD_DIALOG_BACK), fios.c (txb patch table), input.c (apple R2 tap, comic gyro quaternion sign continuity).
Checks: apksigner verify OK, cert matches; `zipalign -c -P 16 4` OK; aapt2 versionCode 22 / 0.18.1, native-code arm64-v8a; libgravityport/60/120 (08:06 Dec 5) each contain
GR_WIDE_MAPFILL, GR_WIDE_BLACKWINGS, GR_WIDE_INTROCARD, GR_HUD_DIALOG_BACK, GR_APPLE_R2, GXM_MSAA_RT.
Desktop smoke (build_pc60 relinked under `.genlock` with regenerated gen60s2; ruins save in fresh data dir, GR_WIDESCREEN=1 GR_SCALE=2, Continue autotouch, 156 s, log build_pc60/out_smoke0181.txt):
no crash, steady 60.0 fps, `fios txb patch` lines present (UI_Datafile1_EN slide power-up texts -> 50988 bytes; Ingame_EP_Datafile1_EN finish / "apple tap prompt" / slide tutorial); only the 8 known `gheap mspace: out of memory` warnings.
Not run on emulator or hardware.

## 28. Share previous log + edge-pill touch remap

**Previous log.** `platform_android.cpp` (before `gr_log_init`) now rotates `gravityport.log -> gravityport_prev.log` and `runtime.log -> runtime_prev.log` (rt_boot truncates runtime.log later). The crash handler (`gr_crash.c`) already writes via the log fd and `fsync`s before re-raising, so a crash lands in the _prev file on the next launch. Launcher: Settings > new "Logs" section with "Share log" and "Share previous log" (`LauncherActivity.shareLogs`, ACTION_SEND_MULTIPLE through the `.fileprovider`, both gravityport*/runtime* files that exist; the shared text lists each file's last-modified time and size). Java compile checked with `compileDebugJavaWithJavac`.

**Edge-pill touch remap.** The renderer moves the bottom answer bubbles (GR_HUD_PROMPT_EDGE) and the Kaiwa Continue/Back pills (GR_HUD_DIALOG_EDGE) to the screen edges but the game hit-tests the original 16:9 positions. `gxm_vk_draw.cpp` records each shifted cluster (`edge_pill_note`: original NDC rect in the 16:9 box + signed shift in box widths = +-hud_off()/box width, mutex-guarded, 4 slots, timestamped) and exports `gxm_hud_edge_pills()`. `input.c` `edge_touch_remap()` (pure math in `runtime/input/edge_remap.h`) runs in build_touches after the widescreen box mapping and BEFORE clamping, so a touch on the wing (box-normalised x < 0 or > 1) inside the drawn (shifted) rect is mapped back by the inverse shift. Rects expire 0.25 s after the last refresh; the vacated original area is left alone. `GR_TOUCH_EDGE_REMAP=0` disables; first remap per cluster type logs `edge-pill touch remap (...)`. Verification: standalone assert test of the math (ok) and a clean `ninja -C build_pc60 -j3`; not tested on a live Kaiwa scene (needs in-game confirmation; the NDC y-up orientation is assumed from the existing anchor comments).

## 29. Wave 20 (Dec 6): tester APK 0.19.0 - gxm rounds 11/12 (dual-source-blend fb-fetch), widescreen menu edge + edge-pill touch remap, Gaiji L2/R2 + pill txb patches, slide camera level patches, log rotation  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (93.2 MB / 93225666 B, SHA-256 4806bed886a88dbe9ba70b2e0b14c6ab3bd368bb43bd74ab5336fec58e0fd4b4,
versionCode 23 / versionName 0.19.0, same debug cert (SHA-256 c6db17d973536dca5046390746af4091011309f6f9bc39dd2861693360f867f2), arm64-v8a only; install over 0.18.1).
Steps (as in sections 26-28): `python shadertool/build_all.py` (617 shaders, now also runs dsb.py: 327 `*.dsb.spv`; `package_apk.sh` copies `out/*.spv` so they are packaged: 327 dsb.spv in assets/shaders, 1562 shader assets total).
`python tools/patches60.py` -> 301 verified, 0 rejected. gen60s2 and gen120 re-generated into scratch and compared: byte-identical to the tree (only recomp_stats.json differs), so already current; gen/ (30 fps) untouched.
app/build.gradle 23 / 0.19.0. `android/w11_build.sh` under `.genlock` (ninja -j3, log android/w14_build.log) ALLDONE in ~6.5 min, no compile errors, all 3 nativebuild dirs rebuilt from source
(no prebuilt .a; rt_core/rt_gxm/rt_input relinked + platform_android.cpp). `package_apk.sh` (its ninja steps were no-ops) -> APK.
Checks: apksigner verify OK, cert matches; `zipalign -c -P 16 4` OK; aapt2 versionCode 23 / 0.19.0, native-code arm64-v8a; 4 .so; libgravityport/60/120 contain GR_WIDE_MENU_EDGE, gravityport_prev, "edge-pill touch remap", GXM_FBF_DSB; dex contains the "Share previous log" strings.
Desktop smoke (build_pc60 relinked under `.genlock`, ninja up to date for sources; ruins save in fresh data dir `data_smoke0190`, GR_WIDESCREEN=1 GR_SCALE=2, Continue autotouch, 131 s, log build_pc60/out_smoke0190.txt):
no crash, steady 60.0 fps, `GXM: framebuffer fetch via dual-source blending: 1`, 0 `non-affinely` lines, only the 8 known `gheap mspace: out of memory` warnings.
Not run on emulator or hardware.

## 30. Exit-reason capture (crash diagnosis)
`CrashDiag.java`: on app start (MainActivity.onCreate and LauncherActivity.onCreate, BEFORE the native thread rotates gravityport.log -> _prev.log) appends to gravityport.log
the last 5 `ApplicationExitInfo` entries newer than the marker `exitreason_last.txt` (API 30+): time, process, reason name, status, importance, pss/rss, description; for ANR / CRASH_NATIVE also the first 300 lines / 64 KB of the trace
(tombstones may be protobuf, non-printables shown as '.'). So "Share previous log" now ends with `==== exit reason ...`. A Java uncaught-exception handler writes the stack to `crash_java.txt` (fsync) + native log, then chains on; the
next start folds crash_java.txt into the same block. onTrimMemory/onLowMemory are logged (native `nativeLogLine`). Native log is now flushed (fsync) at LOST_FOCUS, PAUSE, STOP, TERM_WINDOW, DESTROY; Java onPause/onStop call nativeFlushLog too.
Java compile verified; native change (platform_android.cpp: flush calls + JNI nativeLogLine) not compiled here.

## 31. Wave 21 (Dec 7): tester APK 0.20.0 - s2x_floatcam_level_roll (302 patches), CrashDiag exit-reason capture, libc/fios/boot/input/gxm_vk_draw/mp4 runtime changes  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (93261114 B, SHA-256 4885f80115dc631836db74e4ff87819ef0b1812d319f4874fdec130fc7a19ff4, versionCode 24 / versionName 0.20.0, same debug cert SHA-256 c6db17d973536dca5046390746af4091011309f6f9bc39dd2861693360f867f2, arm64-v8a only).
Build: app/build.gradle 24 / 0.20.0; `android/w11_build.sh` under `.genlock` (ninja -j3, log android/w15_build.log) ALLDONE, no errors; arm64-rel 07:15, arm64-rel60 07:20 (gen60s2), arm64-rel120 07:24 (gen120) all relinked; libgrimport unchanged (recopied). `package_apk.sh` -> APK.
Checks: apksigner verify OK + cert match; `zipalign -c -P 16 4` OK; aapt2 versionCode 24 / 0.20.0; 4 .so; 327 `*.dsb.spv`, 1565 asset entries; dex contains CrashDiag.
Desktop smoke (build_pc60 rebuilt under `.genlock`; ruins save, data_smoke0200, GR_WIDESCREEN=1 GR_SCALE=2, Continue autotouch, ~125 s, log build_pc60/out_smoke0200.txt): no crash, steady 60.0 fps (7200 frames), 0 `non-affinely`, only the 8 known `gheap mspace: out of memory` warnings. Not run on hardware.

## 32. Wave 22 (Dec 12): tester APK 0.21.0 - fb20 dialogue/side-bar wings (BLACKWINGS3/BOXCOVER/CAMPLANE), popup PAWFIX/POPSLIDE, TOUCHFX sparkle, button press latch GR_BTN_LATCH, round-13 NaN-safe DSB shaders, map stick nav marker projection + left-stick tabs, Setup.lua boot skip  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (95300876 B, SHA-256 14a6af4cbec10f4430567c876b3b906c6e3a96e3149a7608f75f7e6025cf32b8, versionCode 25 / versionName 0.21.0, same debug cert SHA-256 c6db17d973536dca5046390746af4091011309f6f9bc39dd2861693360f867f2, arm64-v8a only).
Build: app/build.gradle 25 / 0.21.0; `android/w11_build.sh` under `.genlock` (ninja -j3, log android/w16_build.log) ALLDONE, no errors; arm64-rel, arm64-rel60 (gen60s2), arm64-rel120 (gen120) all relinked with the changed runtime files (gxm_vk_draw.cpp, gxm_gxp.cpp, gxm_internal.h, input.c, fios.c, platform_android.cpp); the real `rt_mp4_live` from runtime/media/mp4.inc.c is linked (no stub). `package_apk.sh` -> APK.
Checks: apksigner verify OK + cert match; `zipalign -c -P 16 4` OK; aapt2 versionCode 25 / 0.21.0; 4 .so; shaders 327 `*.dsb.spv` and 327 `*.dsb0.spv`; 1892 `assets/` zip entries (1979 entries total).
Desktop smoke (build_pc60 rebuilt under `.genlock`, log android/w16_pc60.log; ruins save, data_smoke0210, GR_WIDESCREEN=1 GR_SCALE=2, Continue autotouch, ~125 s, log build_pc60/data_smoke0210/out.txt): no crash, steady 60.0 fps (7200 frames), 0 `non-affinely`, 0 `NaN/Inf blend term`, only the 8 known `gheap mspace: out of memory` warnings. Not run on hardware.

## 33. Wave 23 (Dec 12): tester APK 0.21.1 - fiber.c frees mem_region_alloc'd fiber stacks on re-init/finalize (fixes guest-memory leak that crashed the game after ~28 min)  (APK only, install over the old one)
APK: `android/friend_package/app-debug-arm64.apk` (95301376 B, SHA-256 2bda26991f144432f027b74018c1aafa2eebeedab1cce27cece5a1370e03e207, versionCode 26 / versionName 0.21.1, same debug cert SHA-256 c6db17d973536dca5046390746af4091011309f6f9bc39dd2861693360f867f2, arm64-v8a only).
Build: app/build.gradle 26 / 0.21.1; `android/w11_build.sh` under `.genlock` (ninja -j3, log android/w17_build.log) ALLDONE, no errors; arm64-rel, arm64-rel60, arm64-rel120 all relinked with the new runtime/core/fiber.c. `package_apk.sh` -> APK.
Checks: apksigner verify + cert match; `zipalign -c -P 16 4` OK; aapt2 versionCode 26 / 0.21.1; 4 .so; 327 `*.dsb.spv` and 327 `*.dsb0.spv`; 1892 `assets/` entries (1979 total). No desktop smoke (user was playing); not run on hardware.
