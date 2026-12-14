# GXM -> Vulkan status (runtime/gxm)

Build: static lib `rt_gxm` (alias `gr_gxm`), exports `rt_exports_gxm[]` (85 SceGxm + 3 SceDisplay imports, all implemented).
Standalone test: see below. ABI for shaders: runtime/gxm/SHADER_ABI.md.

## Implemented
- Init/terminate, contexts, render targets, sync objects, color/depth surfaces (own guest struct layout), scenes (one Vulkan slot+submit per scene,
  render pass variants, depth force load/store, clear/load policy, mid-scene split on ring/descriptor exhaustion), notifications (written by completion thread),
  display queue thread (guest callback via rt_call_guest on a core guest thread created with kthread_create/start), sceDisplaySetFrameBuf -> letterboxed blit+present,
  60 Hz virtual vblank for sceDisplayWaitSetFrameBuf[Multi], FIFO swapchain.
- State: viewport (negative-height Vulkan viewport, depth transform via push constants zv), region clip -> scissor, cull, polygon mode, depth func/write/bias, stencil, blend/color mask
  (from fragment program), fragment program disable, visibility queries (occlusion query -> visibility buffer on completion), vertex streams + indexed draws (all prim types).
- Uniforms: default + user buffers 0..6 copied per draw into one 128 MiB ring (SSBO set0), offsets in push constants; dedupe of unchanged buffers.
- GXP header parsing, all program/parameter queries, sceGxmSetUniformDataF (type conversion + array stride rules), shader patcher (programs, vertex input from attributes/streams, blend info).
- Textures: init/set/get API on raw control words; decode U8/S8/U8U8/U16/F16/F32/RGBA8/S8x4/16bit-x4/F32F32/2-10-10-10/F11F11F10/SE5M9M9M9, 565/4444/5551/332, U8U8U8, P4/P8,
  UBC1-5, PVRTC (see caveat), X8U24, F32M, YUV420/422 (best effort), swizzled/tiled/linear/strided/cube/arbitrary, mip chains, swizzle->VkComponentMapping, sRGB gamma;
  texture cache (content hash re-checked once per scene), sampler cache, render-target-as-texture by guest address, LRU eviction (1.5 GB budget).
- Pipeline cache (VkPipelineCache persisted in <data_root>/pipeline_cache.bin), sub-allocator for GPU memory, deferred destruction per slot.

## Tests
`gxm_test` (runtime/gxm/test): drives the exports through a fake GuestCtx with fabricated GXP programs + GLSL test shaders; render-to-texture, swizzled texture, blending,
default uniform buffers, display queue + callback; pixel checks via gxm_debug_readback. Result on RTX 3060 (Windows): ALL TESTS PASSED, ~48 fps incl. startup.
Note: on this PC third-party implicit Vulkan layers (Epic/Overwolf/Steam/OBS) break enumeration; the test sets VK_LOADER_LAYERS_DISABLE=~implicit~.

## Framebuffer fetch (done)
fb_fetch fragment programs (327 of 505 real shaders): input attachment at set1/binding32, blending disabled, render pass "fbf" variant, path A (rasterization-order
attachment access) or B (self-dependency + by-region barrier) chosen at device creation and logged; see SHADER_ABI.md section 10. Runtime reads `fb_fetch` from the shader JSON.
Tests: gxm_test has an fb_fetch draw (verified, path B on RTX 3060). `gxm_test --smoke <shadertool/corpus> <shadertool/out>` registers all 617 GXPs
(hash == file name for all), creates 616 pipelines (0 failures) and draws once with each: SMOKE PASSED (47 s on RTX 3060 = ~75 ms per pipeline -> pipeline
compilation will hitch in game; needs prewarm/async compile or the persisted pipeline cache; vertex/fragment pairing in the smoke test is arbitrary).
No validation layer was available on this PC, so Vulkan validation of these paths is still outstanding.

## Stubbed / caveats / next steps
- Draws with a missing `<hash>.spv` are skipped (logged to missing_shaders.txt). Real shaders load fine (smoke test); no real-game rendering seen yet.
- gxm_pvrtc.c (cheap-model written) interpolation positions are approximate, never verified against real data; BC4/5 signed, U32/S32 textures, U2F10F10F10 swizzle unverified.
- Depth buffers cannot be sampled as textures (dummy bound). MSAA, precomputed draws, deferred contexts, instanced draws: not implemented (not imported).
- Static vertex data is copied every draw (no vertex cache) - optimise if bandwidth shows up on Adreno. Pipelines are compiled synchronously (possible hitches; consider prewarm).
- Not yet run on Android/Adreno; descriptor/limits assumed: maxStorageBufferRange >= 128 MiB, push constants 96 B, fillModeNonSolid optional.
- JSON sidecar: only `fb_fetch` is read.
- Viewport z: default viewport at BeginScene = offset 0.5 scale 0.5 (GL-style clip z); shaders must apply the pc.zv transform (see ABI).

## Build/test
  set PATH=<WinLibs mingw64\bin>;<Android cmake 3.31.6\bin>;%PATH%
  cmake -S port/runtime/gxm -B port/build_gxm -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++
  cmake --build port/build_gxm && cd port/build_gxm/test && gxm_test.exe [--frames N] [--scale S] [--hold]
  gxm_test.exe --smoke shadertool/corpus shadertool/out
Also built through the top-level port CMake (rt_gxm is linked automatically).

## Issues from boot (resolved)
1. sceGxmGetRenderTargetMemSizes is 2-arg in this game's SDK: gxm no longer writes ARG(2) (the core override in runtime/core/overrides.c can be removed).
2. Black frames: ROOT CAUSE = the Vita ABI is HARD-FLOAT (eabihf): float args to imports arrive in s0.. (VFP), not in r1-r3/stack. sceGxmSetViewport and
   sceGxmDepthStencilSurfaceSetBackgroundDepth read garbage -> 0x0 viewport, every draw rasterised nothing. Fixed by reading c->vfp.f[0..5] / f[0].
   NOTE FOR ALL SUBSYSTEMS: any import with float/double args (audio volume, motion, libm wrappers...) must read s0../d0.. from c->vfp and return floats in s0.
   DESIGN.md's "softfp for imports" is wrong (gen code sets c->vfp.s[0..5] right before rt_import(0x3eb3380b)).
   Verified: meta/shots/frame_t012.0s.png is the real "WARNING: IF YOU HAVE A HISTORY OF EPILEPSY..." screen (also frame_t006/t009, frame_surf_*.png).
Debug aid: env `GXM_TRACE=1` logs every BeginScene and draw (programs, prim, index range, viewport, scissor, state, target size) and skip reasons.
Later frames: some scenes still read max 0-7 (e.g. fb 70140000 at 24 s); the game then exits via the Lua panic (core issue), so only the warning screens were checked.
3. **Broken geometry/textures in the opening scene** - RESOLVED (gxm, 2026-11-27). ROOT CAUSE: most vertex attributes use `SCE_GXM_ATTRIBUTE_FORMAT_UNTYPED`
   (raw PA-register contents, e.g. position = 2 words holding 4 packed halfs, param type F16 comps 4). I mapped UNTYPED + game comps (=32-bit words) to
   R32G32_SFLOAT / R32_UINT, i.e. garbage positions. Now UNTYPED attributes are reinterpreted from the program's parameter type + component count
   (F16 -> R16G16B16A16_SFLOAT, U16/S16/U8/S8/U32/S32 -> matching UINT/SINT, F32 -> R32*). Also: memory-read user uniform buffers (skinning palettes, no container
   size) now copy up to 4096 words (clamped to committed guest pages) instead of 1024.
   Verified: meta/shots/frame_t030.0s.png (the opening: apple tree on floating rock island, castle, clouds) and frame_t060.0s.png (close-up apple,
   leaves, "Tap the Apple" prompt) are recognisable. Remaining visual issues: colours look over-contrasty/over-bright (cyan-tinted rocks, white holes in foliage,
   hard outlines) - suspects: untested lighting/tone paths (fb_fetch blends, gamma, alpha-test/discard, depth-replace, MRT/F16 offscreen targets, 2D-after-3D
   blending), not yet investigated. Debug: `GXM_TRACE=2` also prints vertex attribute formats/bindings and program attributes per draw.

## Rendering-correctness pass (2026-11-27, gxm)
Frames: before = `meta/shots/before/`, after = `meta/shots/after/` (t030 opening, t060/t090 apple). Intermediate targets: `meta/shots/targets/` (HDR F16 scene buffer,
bloom atlas, final).
Findings and fixes (all in runtime/gxm):
1. **Colour surface gamma** (`sceGxmColorSurfaceSetGammaMode`, 1 call site) is now honoured: RGBA8 targets are created MUTABLE_FORMAT and rendered through an
   R8G8B8A8_SRGB view when gamma is set; sampling a target with texture gamma set uses the sRGB view. (Removed the cyan, over-contrasty look.)
2. **Render-target sub-rectangles as textures.** The game packs its bloom chain into one 768x384 U2U10U10U10 surface (0x70d00000) and samples sub-rects of it as
   LINEAR_STRIDED textures (e.g. 128x64 at 0x70dc0800). Textures are now matched to the *containing* surface (offset -> x,y via pitch) and a cropped copy is made in the
   upload command buffer once per render pass. A draw that samples the surface it renders into (ping-pong blur inside one scene, which relied on tile memory on the Vita)
   flushes the pass first (scene split) so the region can be copied out.
3. **Depth and stencil buffers sampled as textures** (fog / DoF composite reads depth as F32M and stencil as U8 `1RRR` at the depth surface's data addresses):
   depth/stencil aspects are copied into R32F/R16/R8 colour images on demand (once per scene) via a ring staging buffer.
4. UNTYPED attribute reinterpretation + memory-read uniform buffer sizes (earlier today). fb_fetch/Path B, blend mapping, swizzles, discard: no errors found in
   these paths during this pass (fb_fetch scenes produce plausible output; the HDR target 0x70400000 dumps look right: dark, correctly lit, sky holes show blue).
Result: the opening (frame_t030) now looks like the game's hazy, bright intro with the "JAPAN Studio" logo; the apple frames are recognisable but the final
composite (shader 7f34dd7446bbf9ce: tone map + bloom + mask) is still much brighter/flatter than the HDR input - the exposure/bloom *uniform values* (computed on the CPU
by the game, possibly from a luminance readback we do not provide) are the next suspect, followed by U2U10U10U10 target precision. Not verified against a real Vita frame.
Tools: `GXM_DUMP_TARGETS=<present counts>` + `GXM_DUMP_DIR` dumps every live colour target (HDR scaled by `GXM_DUMP_SCALE`) and depth buffers (PPM) when the first display
scene of that frame starts; `GXM_TRACE=3` adds per-draw texture bindings; depth/stencil/RT-as-texture usage is logged once with `GXM_TRACE>=1`.
Build note: the shared build/ dir was in use by another agent; this pass used `build_gxm_fast/` (relinks grport.exe from build/'s objects with the gxm lib built in
build_gxm/: `build_gxm_fast/link.sh`, run with `build_gxm_fast/run.sh <secs>`); `build_gxm_game/` holds a top-level configure whose full gen build was abandoned.

## Exposure / readback / pacing / Android swapchain pass (2026-11-27, gxm)
**Exposure hypothesis (CPU readback of a luminance target) was not confirmed.** For the final composite (shader 7f34dd7446bbf9ce) the uniform buffer
`u_toneExposureParam` is constant over time (halfs 70e2 70e2 4500 3c00 -> the shader uses .z = 5.0 and .w = 1.0), `u_bloomParam` = (0,0,0,0.19): game constants, not an auto-exposure
feedback; no SetUniformDataF is used for it (written straight into the buffer). So the very bright look of the apple scene is probably the intended high-key composite
(HDR input is dark: max ~3.5, x5 exposure + Reinhard-like tone map). Not verified against a real Vita frame.
**GPU->guest writeback implemented** (opt-in, `GXM_WRITEBACK=1` small non-display linear targets <= 400k px at final scene end, `=all` every supported target, default 0):
copies the render target into the ring in the scene's command buffer and the completion thread converts (point-sampled to Vita resolution, swizzle4 packing, F16/R8/RG8/R32F/
A2B10G10R10) into guest memory *before* notifications fire. Test: gxm_test checks the guest-memory pixels of the offscreen RTT (passes). It is OFF by default because
enabling it changed the game's behaviour/timing (run stalled around the first 3D scene, then logo screens at 60-90 s) and no CPU read of a surface was found.
**30 fps pacing / stall fix.** Profiling (`GXM_PROFILE=1`, prints every 300 presents; `GXM_TRACE_UNIFORM=<name>` traces SetUniformDataF) showed the render thread 100 % waiting on the display
queue and the display callback costing ~3 vblanks: the game calls `sceDisplayWaitSetFrameBufMulti(2)` in the callback and then `sceDisplayWaitSetFrameBuf()` (n=1) right after; I treated the latter as another 1-vblank
wait (3 vblanks/frame = 20 fps). Now: `WaitSetFrameBuf()` returns when the last set frame buffer is on screen (no extra pacing); `Multi(n)` returns at max(prev_flip + n, set_vblank + 1) so the period is
ceil(frame time / 16.7 ms) vblanks, at least n, and present time is not added on top; sleeping uses a high-resolution waitable timer on Windows (std sleep granularity 15.6 ms
overshot whole vblanks); present mode is MAILBOX when available (else IMMEDIATE, else FIFO; `GXM_PRESENT_MODE=fifo|immediate`) so a blocking vsync present no longer stacks on the virtual vblank.
Result: ~25-26 fps in the opening 3D scene (was ~19) on the RTX 3060 while another agent was compiling; no sync-wait timeouts except 2 at the scene change. A 30 fps lock needs frame time < 33 ms; remaining cost is mostly
render-thread CPU (up to 500 draws/frame, ~8 scene splits/frame from the bloom ping-pong, 75 ms pipeline compiles on first use).
**Android swapchain** (code only, not run on a device): `create_swapchain` now requests `preTransform = IDENTITY` when the surface reports a rotated `currentTransform` (the compositor rotates; extent
is swapped to the display orientation), and `vk_present` ignores `VK_SUBOPTIMAL_KHR` unless the surface extent actually changed (no per-frame rebuild). The workaround in
android/app/src/main/cpp/platform_android.cpp (loader wrapper that fakes IDENTITY and swallows SUBOPTIMAL) can therefore be removed once verified on a phone (I did not edit android/).
**exit(1) at ~24 s:** not reproduced in 8+ later runs (it appeared mostly while the debug-dump option raced with the display thread, now fixed by running the dump on the render thread); the Lua panic path
(core) remains the only known source: nothing render-related was found.
Helper scripts: `build_gxm_fast/link.sh` (relink grport.exe from build/ objects + gxm lib built in build_gxm/), `build_gxm_fast/run.sh <secs>` (runs with its own data dir; env must be set in the same shell command).

## Performance pass (2026-11-27, gxm; interrupted by the usage limit - code on disk compiles and runs)
Setup: gen60s2 objects from build60/ relinked with the gxm lib via `build_gxm_fast60/link.sh`, run with `build_gxm_fast60/run.sh <secs>` (env GR_AUTOTOUCH etc. must be exported in the same command;
`GXM_PROFILE=1` is on by default in run.sh and prints every 300 presents).
Baseline (before this pass, opening 3D scene, RTX 3060, another agent compiling): 55-59 fps with 60 fps pacing; render-thread CPU ~7 ms/frame (draw 4 ms, end-scene 2.4 ms, ~330-500 draws,
~3.3 bloom-chain scene splits/frame); pipeline compile only 0.7 s total (63 pipelines, ~10 ms each) - not the bottleneck; sync-wait (render thread waiting for the display queue) dominates.
Done:
- Fence pool (no vkCreateFence per submit), lazily begun upload command buffer (ucb only submitted when used), quick descriptor-set cache keyed by raw texture words + pass id
  (descriptor-set time per draw 3.8 -> ~2.5 us), finer profile counters (idx-scan/copy, uniform copy, descriptor sets, state+record, begin/end scene).
- VkPipelineCache is saved every ~900 presents when new pipelines appeared (temp file + rename), plus at shutdown; path = `<plat_data_root>/pipeline_cache.bin` (platform-configurable). Verified the file is written (974 KB).
- Each guest thread now owns its scene state and recording slot (`thread_local Scene S`, `g_cur_slot`), shared caches are protected by `g_be_mu` per call. The game renders from DrawThread and Gfx::VisibilityTestThread with
  different contexts; the old global scene state was a data race and a likely cause of the intermittent display-queue stalls / NotificationWait hangs (an earlier scene-wide lock instead deadlocked: the game waits for the other
  thread between Begin and End, so do NOT hold a lock across a scene). Final run: 54-57 fps in the 3D scene, 2 transient sync timeouts.
- Experimental, OFF by default (`GXM_HAZARD_TRACKING=1`): only split the pass when the sampled sub-rect of the bloom atlas was already written in the pass (cuts splits from 3.3 to 1.4 per frame), but it coincided
  with hangs in 3 of 5 runs (probably the same threading bug; retest with the thread-local scenes).
Measured but not optimised: uniform copy+hash is ~40 % of draw CPU (memory-read skinning buffers copy 4096 words per draw; JSON `uniform_buffers[].words` could size them exactly), 1.4 splits/frame minimum costs
a full load/store of the 1536x768 atlas on tilers.
Next steps (in order): 1) retest `GXM_HAZARD_TRACKING=1` now that scenes are thread-local; if stable make it default. 2) render-area-limited passes (renderArea = draw scissor) so atlas splits are cheap on Adreno.
3) read `uniform_buffers[].words` from the shader JSON to size memory-read buffers; skip the content hash for buffers the game never rewrites. 4) async pipeline creation (worker thread + skip draw) if hitches appear on a
cold cache on the phone. 5) re-run the standalone `gxm_test` (not re-run after the thread-local change) and `--smoke`.

## Pass 2026-11-28 (gxm, after S25+ feedback #1)
Setup: `build_gxm_fast_main/` relinks the clean build's gen/core/media objects (copied from build/, Nov 27 11:58) with the gxm lib built in `build_gxm/`
(`sh build_gxm_fast_main/link.sh`, run with `sh build_gxm_fast_main/run.sh <secs>`; own data dir; `link_t.sh/link_u.sh/link_v.sh` build side exes so a run can continue while relinking).
`build_gxm_fast60` (gen60s2, 60 fps patches) hangs in Havok (HavokWorkerThread spins, GraviteMain waits on hkSem) when gameplay starts at ~296 s - not a gxm problem, but it makes
that build useless for gameplay checks; the clean build reaches gameplay. Reproducible desktop gameplay script (needs librt_input with GR_INPUT_SCRIPT): tap the apple at 90 s, tap+CROSS
every 4 s until 330 s, then CROSS + stick pulses: `GR_INPUT_SCRIPT=... GR_DUMP_FRAMES=380,420,... GR_DUMP_DIR=...` gives Kat in the playground from ~380 s (shots in `meta/shots/run4` (before the PVRTC fix), `run5` (before), `run8` (after; `run5/montage_before.png`, `run8/montage_after.png`)).
Gameplay internal resolution is 720x408 for the HDR/final targets (x2 = 1440x816 in the dumps).

### 1. Duplicated scene in the top-left corner (phone only so far)
NOT reproducible on the desktop (RTX 3060, fb-fetch path B, scale 2): gameplay frames from 300-540 s (`meta/shots/run4/`, `run5/`, `run8/`) have a clean top-left. So it is Adreno/Android specific
(path A, libc++, drivers). What I found by reading/instrumenting and fixed (each is a plausible source of "a smaller copy of the scene appears where a sub-rect texture should be"):
- `find_rt()` (guest address -> render target containing it, used when the game samples a sub-rectangle of a surface, e.g. the bloom atlas) iterated `std::unordered_map` and returned the
  FIRST surface whose estimated extent covers the address. The extents are over-estimated (Vulkan texel size, not the guest's), so several surfaces can match, and the iteration order is
  libstdc++ (desktop, happens to work) vs libc++ (Android, different) dependent. A wrong match samples the HDR scene instead of the atlas/mask = a copy of the scene in the composite.
  Now deterministic: exact base address wins, else the surface with the greatest base address below the address; surfaces not rendered for 600 presents are ignored for interior matches
  (stale surfaces used to shadow real textures that reuse their memory).
- Hidden colour target of depth-only scenes (shadow maps) is now keyed per size (see 2.).
- New log line `device caps: ... mirrorClampToEdge=.. imageFormatList=..` at start-up: if the Adreno driver does not expose VK_KHR_sampler_mirror_clamp_to_edge, GXM MIRROR_CLAMP falls back to
  MIRRORED_REPEAT (UVs beyond [0,1] show mirrored copies of the picture). Check that line in the next phone log.
If it still happens: set in `gr_env.txt` `GXM_DUMP_TARGETS=<present count>` (counts are the `presented N frames` log numbers, e.g. 1500,1800) and `GXM_DUMP_DIR=<files dir>` to dump every live
colour target as PPM when the first display scene of that frame starts - the atlas/HDR/final dumps show which surface contains the copy; `GXM_TRACE=3` logs every texture binding per draw
(`RT-as-texture 0x.. : surface 0x..` lines show wrong matches). Also try `GXM_FBFETCH=B` (force the barrier path instead of rasterization-order attachment access) to see if path A is involved.

### 2. Performance (phone 6-10 fps with a cold phone)
No device profile was available, so this pass removed everything in the gxm backend that could serialise or waste time and made the next phone log self-explanatory:
- Findings: no vkQueueWaitIdle/vkDeviceWaitIdle/fence waits on the render path (waits are: BeginScene on the display-queue sync objects with a 250 ms timeout, ring/slot recycling,
  display thread waiting for the GPU serial before the guest callback). The profile line (now ALWAYS logged every 300 presents, no env needed) shows where a phone frame goes:
  `sync-wait` (render thread waiting for the display queue), `slot-wait`/`ring-wait` (GPU too far behind), `present internals` (acquire/queuePresent), `display: gpu-wait/vblank-wait/callback`.
  Desktop numbers for reference (30 fps patched-off build, 75 s): render-thread CPU ~ 5 ms/frame in the opening (draw 4.1, begin 0.3, end 0.4) and ~7 ms/frame in gameplay (draw 6.8; 3.2 M draws in 460 s),
  6.3 scenes + 6.6 scene splits per presented frame (all splits are self-sampling of the bloom atlas), 3 depth/stencil copies per frame (~17 MB), ~7 sub-rect crop copies, i.e. ~13 vkQueueSubmit + 1 present per frame.
  If the phone profile shows small sync-wait/gpu-wait and a long `callback`/`draw`, the time is in guest code (thread priorities / -O level), see "For the Android agent".
- Shadow-map scenes (depth-only, 2048x2048 at scale 2, ~1.7/frame): the hidden colour target was keyed by one constant, but the game alternates 1024x1024 and 256x384 shadow targets, so the
  16 MB colour image was destroyed and recreated EVERY scene, and loaded+stored 16 MB per scene on top of that. Now keyed per size, DONT_CARE load/store (nobody reads it).
- Mutable-format RGBA8 targets (sRGB view) are created with VkImageFormatListCreateInfo (VK_KHR_image_format_list enabled when present) so tilers can keep their compression.
- Async pipeline creation (`gxm_vk_draw.cpp`): worker thread builds the pipeline, the draw is skipped until it is ready. `GXM_ASYNC_PIPELINES=0|1`; default AUTO: switches on when the running
  average of synchronous compiles exceeds 70 ms after 10 compiles (desktop: ~1-40 ms, a burst of heavy gameplay shaders reached an average of 32 ms, so it stays synchronous; Adreno cold cache expected 50-300 ms). Log line "switching to asynchronous pipeline creation".
  Tested forced on (65 pipelines, no stalls). The persisted `pipeline_cache.bin` still applies.
- Skinning/memory-read uniform buffers are sized from the shader JSON (`uniform_buffers[].words`, mostly 3072 instead of 4096 words); both stages parse the JSON now.
- `GXM_HAZARD_TRACKING=1` retest (scenes are per-thread now): stable (2 x 75 s, plus a gameplay run), but only 12 % fewer splits in the opening (13873 -> 12132) - left opt-in.
- Per-draw render area (`GXM_RENDER_AREA=1`, default OFF): a split caused by a draw that samples the surface it renders into starts the next pass with renderArea = that draw's
  viewport/scissor rectangle (restarted as a full-area pass if a later draw leaves it). All 6680 atlas splits in 45 s were area-limited and the image looks identical on the RTX 3060 (`meta/shots/ra_cmp.png`: off | on).
  Expected win on Adreno: the 1536x768(x2) atlas is no longer loaded+stored in full 6x per frame (~200 MB/frame). Default OFF because I could not run it on a tiler: please try it on
  the phone (`GXM_RENDER_AREA=1` in gr_env.txt) and compare the fps / look for corrupted bloom.
- `gxm_test` (all pass) and `--smoke` (617 draws, 616 pipelines, 0 failed, 38.6 s) re-run after the thread-local scene change and these edits (the test forces GXM_ASYNC_PIPELINES=0).
- Not done: sampling depth textures directly instead of the image->ring->image copy (3/frame, 17 MB), multi-command-buffer submits (fewer vkQueueSubmit per frame), framebuffer cache.

### For the Android agent (compiler flags / thread priorities)
gxm creates 2 native threads: the fence/completion thread (`comp_main`, must not be starved: guest notifications wait for it) and the optional pipeline worker; the guest threads that render
are DrawThread and Gfx::VisibilityTestThread (they call into gxm, all CPU cost of draw recording ~8 ms/frame on a desktop core is on those), plus the display-queue guest thread
("SceGxmDisplayQueue", runs the game's present callback). They should be on the big cores with normal/above-normal priority; `rt_time_us`-based pacing sleeps in that thread.
The gxm sources compile clean with the NDK clang (`-fsyntax-only`, aarch64-android29); gxm_vk_draw.cpp wants -O2 (it is the hot path), gen code -O2/-g0.

### 3. Black spots on Kat's clothes - PVRTC-II normal maps decoded wrongly (fixed)
Texture formats seen in the game (first 60 s + gameplay): UBC1 (0x25) and UBC3 (0x27) colour maps (BC decoders reviewed, correct), U8U8U8U8 (0xc), U2U10U10U10 (0xe), U8 (0x0), and
**PVRTII 4bpp (0x23): the tangent-space normal maps** (128x128 .. 512x512, gamma 0). Dumped with the new `GXM_DUMP_TEX=<dir>` (+ `GXM_DUMP_TEX_FMT=23`): the decoded normal maps were
noise (`meta/shots/pvrtc_normalmap_before_after.png`, left = before, right = after). Three bugs, all in the PVRTC path:
1. `tex_decode` ran the generic block un-swizzle on the PVRTC data before the PVRTC decoder, but PVRTC blocks are stored in the format's own Morton order (Vita3K feeds the raw stream
   to the decoder): every block landed in the wrong place. Now the raw stream is passed (`conv == C_PVR`).
2. The old `gxm_pvrtc.c` had the Morton order with X/Y swapped, the wrong "opaque" flag bit for endpoint B, and no PVRTC-II (hard-transition / palette / mode bits) at all.
   New decoder written from the format description, **bit-exact against Vita3K's reference decoder** (reference only) on random blocks for 4bpp/2bpp, I/II, small and non-square sizes:
   `runtime/gxm/test/pvrtc_test.cpp` (build: `g++ -std=c++17 -I<vita3k>/vita3k/renderer/include pvrtc_test.cpp <vita3k>/vita3k/renderer/src/texture/pvrt-dec.cpp gxm_pvrtc.o`; prints PASSED; seeds 1-5 pass).
3. PVRTC mip levels always occupy at least 2x2 blocks (8x8 / 16x8 texels): `level_bytes` now accounts for it (offsets of the small mips were wrong).
Garbage normals feed the lighting of every PVRTII-textured material (hard per-pixel dark/bright patches on cloth = the "black spots"). I cannot show a before/after on Kat herself: the
desktop gameplay frames before the fix (`meta/shots/run4`, `run5`) and after (`run8`) both look clean at 720x408, the spots are probably sub-pixel at that size and need the phone's 2x/1080p view.
The new decoder costs ~ 2x the old per texel; textures are decoded once and cached (texture-create total 11.7 s over 461 s of play, 5105 textures).

### 4. Lighting that changes with the camera angle
No separate cause found; the most likely one is the wrong normal maps above (view-dependent specular/rim terms amplify a wrong normal; the camera angle changes which texels face the light).
Checked and ruled out: uniform dedupe (keyed by pointer + size + content hash of the current bytes, cannot go stale), UNTYPED attribute formats, push-constant/scale handling.
Experiment `GXM_UB_LATE=1` (debug, slow): re-compares every uniform buffer copy at the end of its pass against guest memory (the Vita GPU reads uniform buffers when the scene executes,
we snapshot at draw time). Result in 1.68 M checks over the opening + first gameplay minutes: default uniform buffers 0 changed, user buffers 36063 (2.1 %) changed after the draw
(most likely in-place reuse of per-object buffers for the NEXT draw, which a snapshot handles correctly; `GXM_UB_LATE=2` re-uploads the end-of-pass value instead, to test the other
hypothesis visually on the phone). Snapshot at draw time stays the default.

### 5. Pop-in (visibility buffer)
- `sceGxmSetVisibilityBuffer` / occlusion queries work: gameplay run (clean build, 460 s): 250581 queries, 155157 returned zero (62 % culled), opening scene 0.6 % zero.
  The old code had a hard limit of 512 queries per slot and silently dropped the rest, leaving the buffer entry stale or zero (= "not visible" for objects tested after the 512th: zoomed-out
  city scenes test thousands of objects) -> pool raised to 2048 and over-budget tests now report VISIBLE (counter `over-budget` in the profile line; 0 so far on desktop).
- Results are written by the completion thread right after the scene's fence, before the scene's notification, so the game never sees half-written results; the latency in frames grows
  with the render time, so at 6-10 fps on the phone the game reads results that are several frames old: fast camera moves in zoomed-out cutscenes then show pop-in even with a correct
  implementation. Improving the phone frame rate is the real fix; asset streaming speed (LoadModelQueue/CreateModelQueue threads, fios reads) is the other contributor and is not gxm.
- `sceGxmSetVisibilityBuffer(ctx, buf, stridePerCore)`: we write core 0 only (index*4); the game sums per-core entries (stale core 1-3 entries would only add visibility, never remove it).

### New debug/env summary (all optional)
`GXM_RENDER_AREA=1`, `GXM_HAZARD_TRACKING=1`, `GXM_ASYNC_PIPELINES=0|1`, `GXM_UB_LATE=1|2`, `GXM_DUMP_TEX=<dir>` + `GXM_DUMP_TEX_FMT=<hex base format>`, profile line always on (now also: split reasons,
area-limited passes, depth/stencil taps and sub-rect crop copies with MB, visibility queries/zero results/over-budget, UB re-check counters), `device caps:` line at start-up.
Open items for the next gxm pass: phone profile numbers (read the `profile` lines of a phone log first); sample depth textures directly (3 copies/frame, ~17 MB each on desktop); batch the
command buffers of one scene into one vkQueueSubmit (13 submits/frame today); uniform copy+hash is now the largest render-thread item (45 s of 94 s draw CPU in a 461 s gameplay run);
intermittent Havok hang on the desktop at gameplay start (see below).

### Core issue found while testing (not gxm)
Gameplay start (~296 s, after the movie) hangs in about half of the desktop runs: both HavokWorkerThreads stay "running" inside guest code with no import call for minutes, GraviteMain
waits on `hkSem`, everything else idles (seen in build_gxm_fast60 and twice in the clean build; two other runs passed). Looks like a guest-code spin on a shared flag that the recompiled C
does not re-read (needs volatile/atomic loads in the gen for such loops) or a lost wake-up; thread dump in the log shows `last import fabsf/memcpy ... 251 s ago`.

## Draw-path CPU pass (2026-11-28, gxm, after S25+ log4: DrawThread 69 % CPU / sceGxmDraw 65 %, VisibilityTestThread 29 %)
Setup: `build_gxmperf/` (own build: `sh build_gxmperf/link.sh [out.exe]` builds `build_gxmperf/gxm` and relinks grport from copied objects; gen/core libs = build_hang/b (Havok-hang fix), so gameplay is reachable).
Repeatable gameplay scenario: `sh build_gxmperf/scen.sh <exe> <secs> <label>` = Continue from the saved game in `build_gxmperf/data_s` (tap on the Continue card at ~45 s, CROSS presses), Kat in the first alley from ~85 s, stick walk script
afterwards; `python build_gxmperf/prof.py out_<label>.txt -4` prints per-draw CPU us over the last 30 s window from the `GXM: profile` lines (draws are ~590/frame, 30 fps build).
**Measurement (what the S25 profile line really said):** of 72 s render-thread draw CPU in 152 s, 50 s was "uniform copy" (= hash + copy), 16 s descriptor sets, 2 s index/vertex copy, 1 s state+record.
`GXM_UBSTAT=1` showed why: every draw hashed ~70 KB of uniform buffers (declared container sizes: skinning palettes 12-16 KB, light/material tables 16 KB, ...) with a latency-bound one-word-at-a-time multiply
hash, and 96 % of them were unchanged (copy only 4 % of the time). Descriptor-set time was 70 % texture content re-hash (30 us each, 280k times in 110 s, 0.1 % of them ever changed).
**Changes (all in runtime/gxm draw/uniform/texture paths, no other agent's code touched):**
1. Uniform change detection: per (stage, slot) CPU-side shadow of the last ring copy; an unchanged buffer is recognised with one `memcmp` against the shadow (early-out on first difference, no hashing, ring never read back);
   on a miss the guest bytes are snapshotted into the shadow first and the ring is filled from the shadow (shadow and ring always agree). Behaviour identical to before (snapshot at draw time, same dedupe granularity).
2. Lock-free pre-pass (`predraw()` in `vk_draw`): index min/max scan, uniform sizes and the shadow compare run BEFORE `g_be_mu` is taken (they only read guest memory + thread-local state), so DrawThread and
   Gfx::VisibilityTestThread no longer serialise on the 70 %-of-draw part. Profile line now shows the pre-pass share ("of which lock-free pre-pass").
3. Texture content re-validation (`tex_get`): hash re-check once per scene as before, but a texture that was unchanged for 3+ checks in a row is trusted for 3/6/12 presented frames; textures that were ever seen to
   change (`s_dyn_tex`) are always checked every scene. Hash itself (`tex_hash_guest`) now uses 8 independent multiply chains (also 4x fewer dependent steps in the sampled large-texture path). Cost 10.5 s -> 0.4 s per 150 s.
4. `fnv()` (descriptor quick key, texture key) processes 8 bytes per step instead of 1; `find_rt()` (render-target-as-texture lookup, called per texture per draw by the self-sample hazard check) has a 64-entry direct-mapped
   cache invalidated by a generation counter (surface created/retired) and every 32 presented frames.
5. Debug: `GXM_UBSTAT=1` logs per-slot uniform sizes/miss rates, texture re-hash stats and pre-pass timings.
**Result (same scenario, same machine state, 30 s window in gameplay, ~590 draws/frame at 30 fps, desktop RTX 3060 host; us/draw, whole sceGxmDraw CPU):**
| | before | after |
|---|---|---|
| total draw | 25.8 | 9.4 |
| uniform (hash+copy / compare+copy) | 16.2 | 4.9 (pre-pass 3.6, outside the lock) |
| descriptor sets / tex-hash | 4.2 | 0.9 |
| index scan + vertex/index ring copy | 1.65 | 1.3 |
| state + pipeline lookup + record | ~1.2 | 1.2 |
CPU per second of gameplay: 457 ms -> 166 ms (a loaded-machine run of the old build showed 36.6 us/draw, i.e. up to 3.9x). On the S25 profile ratios (uniform copy 69 %, descriptors 20 %) the same changes should take sceGxmDraw from ~25 us to ~7-9 us per draw
(Oryon cores hash/compare faster than this desktop). Verified: `gxm_test` ALL TESTS PASSED, `gxm_test --smoke` SMOKE PASSED (617 draws, 616 pipelines, 0 failed), gameplay frames identical by eye (`build_gxmperf/cmp_140.png`: before | after; per-pixel diffs
are only animation timing, the same frame number differs by max 2/255 where the game state matches), opening apple scene renders as before (`build_gxmperf/shots_open`).
**Not done / ideas left:** (a) the shadow compare still reads ~70 KB per draw (3.6 us here): the only sound way to skip it is guest write tracking (page protection was rejected: fios reads into protected pages would fail); a per-buffer
"used extent" from SPIR-V analysis would shrink it for constant-indexed containers. (b) Android builds gxm with -O2 (Release is forced in android/app/src/main/cpp/CMakeLists.txt, target option -O2) - nothing to change.
(c) per-scene descriptor/pipeline caches are still rebuilt per slot; pipeline lookup is a std::unordered_map (0.2 us). (d) 6 scenes/frame still start with empty uniform caches (each shared buffer is copied once per scene).

## S25+ crash fix + widescreen HUD cluster anchoring (2026-11-28)
**Crash (s25_crash1.log, DrawThread, "host pc ... (image 0), fault address 0x6d7e814000 (guest address 00000000)"):** root cause = runtime guest heap exhaustion, not a draw-path race.
`sceGxmShaderPatcherCreateFragmentProgram` was called by the game for almost every draw (log shows consecutive calls with the same args); each call did `new FragmentProgram` + `new_handle()` = 32 B (+header, 0x40 stride:
handles 80ffff50, 80ffff90 ...) from the 16 MB runtime heap (0x80010000..0x81000000). After ~3 min of gameplay the heap was full (last handle 0x80ffff90), `rt_galloc` returned 0 and `memset(H(0),...)` hit the PROT_NONE
page at guest address 0 (fault address == g_mem base). "image 0" is just the Android build having no image-base translation in crash_report (pc is in runtime code, `guest function 00000000`).
Fixes (runtime/gxm/gxm_api.cpp): (1) CreateFragmentProgram dedupes by (program, out fmt, msaa, blend word) like the real SDK (same handle returned, no growth); (2) `new_handle` returns 0 + logs
"GXM: runtime guest heap exhausted" once instead of memset(0), and Create{Vertex,Fragment}Program return GXM_ERR_OUT_OF_MEMORY on failure. Desktop: 600 s gameplay run (Continue repro, `build_crash/scen.sh`), no crash.
Not done: ASan build, multiple 10-minute runs (one 600 s run only); the phone's pc offset could not be mapped (no load base in the log) - the heap-exhaustion diagnosis fits fault address and handle values exactly.
**HUD cluster anchoring (gxm_vk_draw.cpp, `draw_xmap`):** likely cause of the gauge ring beside its frame: the frame is measurable (VS_UI, <=600 indices) and gets anchored left, while the animated fill (skinned VS / large mesh /
other VS) fell back to "centred". Now (a) the index limit for extent measurement is 8192, (b) a HUD draw without a measurable extent inherits the anchor class of the last anchored draw if it comes within 6 HUD draws (frame, fill, icon of
a widget are consecutive), logged by `GXM_WIDE_TRACE` as "unmeasured -> inherit". NOT visually verified: the saved game (early story) does not show the gravity gauge on desktop (R1 float did not engage), so only a no-regression
check (same 3 anchored draws, no crash, GR_ASPECT=2.1667 frames) was possible. Test with a later save on the phone/desktop.
Item 3 (perf dips) not started. Build dir: build_crash (link.sh, scen.sh, scen2.sh).

## gxm perf pass 2 (2026-11-28; build dir build_gxmperf2: `sh link.sh [exe]`, `sh scen.sh <exe> <secs> <label>`, `python prof.py out_<label>.txt -4`)
A previous agent died mid-way through this pass; the tree was checked (lib builds, batching code reviewed and kept). Everything below is switchable at run time for A/B in one exe.
1. **Uniform compare shrink** (`shadertool/ubextent.py` writes `used_words` into shadertool/out/*.json; runtime `Program::ub_used`, `ub_listed`, `ub_json`; `GXM_NO_UB_EXTENT=1` = old behaviour).
   Finding: the 70 KB/draw was NOT mostly oversized containers. The game binds buffers a shader never reads (JSON `uniform_buffers` does not list them) and those fell into the "unknown size = 4096 words" fallback (16 KB each,
   F slot 3/4/5, V slot 0/2...). Now: a buffer that is bound but not listed in the shader's JSON is skipped (no compare, no copy; ABI says unbound slots are never read), and listed constant-indexed ones use `used_words`.
   Memory-read skinning palettes (V slot 2, 12 KB, 44 shaders) stay full size (dynamic index). Uniform bytes compared per 160 s run: 130 GB -> 0.65 GB (~70 KB -> ~0.4 KB per draw).
2. **Depth/stencil sampled directly** (`g_depth_direct`, `GXM_DEPTH_COPY=1` = old copy path): depth image views + layout transitions (DEPTH_STENCIL_READ_ONLY while sampled, restored at scene end); ~3300 direct samples vs 6500 -> 3100 copies left
   (copies are still used when a pass needs the target at the same time / stencil-only cases); `gxm perf:` log line every 300 frames shows the counters.
3. **Submit batching** (`GXM_BATCH_SUBMIT=0` disables): mid-scene split command buffers without notification/sync object are queued (max 6, slot stays `recording` so it is not reused / ring tail does not move) and go out in
   the next submit of the scene together with their SubmitRec parts (`rec.subs`, completed recursively by the completion thread); ring-full flushes the queue; vk_finish flushes. Present submits do not touch the queue.
   vkQueueSubmit per scene 2.32 -> 1.34 (160 s run: 53.7k -> 31.0k submits, 23k pieces merged); per frame ~13 -> ~7.
4. Per-slot descriptor/pipeline caches: NOT done (after 1-3 the descriptor-set + pipeline lookup part is ~1.9 + ~2 us of ~9-10 us per draw with a loaded host; pipeline lookup was 0.2 us; no cheap safe win found, left for the phone profile).
**Measurement** (Continue repro, 30 s window in gameplay, ~665 draws/frame at 30 fps, desktop; the host was shared with another agent's builds so absolute numbers vary +-50 %, the A/B pairs ran back to back in the same exe):
| us/draw | old (flags off, loaded host) | new (loaded host) | new (quiet-ish) | pre-pass-2 reference (quiet, earlier run) |
|---|---|---|---|---|
| total sceGxmDraw | 16.1 | 8.7 | 10.8 | 9.2 |
| uniform copy/compare | 7.6 | 1.7 | 2.1 | 4.9 |
| lock-free pre-pass | 5.7 | 1.0 | 1.1 | 3.5 |
On the phone the compare cost (memory-bandwidth bound on big containers) should drop in proportion to bytes (~100x fewer). Frame dumps: n vs old differ only by animation timing (same magnitude as two runs of the old build against each other, n3-b3 vs n3-n4), the
frames look identical by eye (`build_gxmperf2/cmp_v3.png`: top = new | old at t=100 s, bottom = new | old exe at t=140 s). `gxm_test` ALL TESTS PASSED, `--smoke` SMOKE PASSED (617 draws, 616 pipelines, 0 failed). No new validation-layer run (not available).
Not verified: phone; pass-2 changes in uniform skipping depend on the shader JSON sidecars being shipped to the phone (shadertool/out/*.json with `uniform_buffers`): without them the old size logic is used (ub_json=false).

## Feedback 6 render items (pop-in, Nevi arm, menu white line) - 2026-11-28, gxm
Builds in `build_render/` (`link.sh`, `run.sh <exe> <secs> <label>`: Continue + stick pans, env passes through).
**Menu white line (item 3) - FIXED.** Widescreen only: the black wings of the main menu had a 2 px white column at both screen edges. Cause: the page-border piece (VS_UI, 30 indices, 32x32 texture,
x = +-1.063 NDC, i.e. 0.063 of white margin that is off-screen on the Vita) was caught by the "blended full-screen quad = dim/vignette overlay, map over the whole widened target" rule in the
widescreen x-mapping (`x1-x0 >= 1.95`), so its outer margin landed on the target edges. The rule now needs `count <= 6` (a single quad); the border stays in the centred 16:9 box and is clipped there.
Verified: pixels x=0..2 and 1765..1767 are black, box edge at x=164 white. (Found with `GXM_WIDE_DUMP=<log s>` + new `GXM_SKIP_VS=<hex vs hash>` bisection.)
**Pop-in (item 1) - not reproduced on desktop, hardened.** What the visibility test is (traced with new `GXM_VISLOG=1`: one `VISQ` line per query at record time, `VISR` per result): the
VisibilityTestThread renders into a 256x384 target (D32F, 1 scene per frame, no store): occluder meshes with colour disabled (depth LESS, write on) at 180x102 and 256x256 viewports (hi-z levels), then
one 8-vertex / 36-index bounding box per candidate object with depth LESS_EQUAL, write off, query index = object slot, op SET. A/B with `GXM_VIS_FORCE=1` (every test reports visible) in the first
alley with the sticks panning: no visible difference between normal and forced frames, so the query itself (depth, viewport, scissor, widened aspect, far-plane: `GXM_DEPTH_CLAMP=1` changed zero results
only 82 -> 81 %) is not culling visible geometry on desktop. Latency/robustness fixes applied (all in `vkd_complete_rec` / vk_draw wrapper):
 1. test draws that are skipped (pipeline still compiling, missing module, ring exhaustion, ...) now still produce a 'visible' result (before: buffer entry left untouched = stale/zero = culled);
 2. a test cut by a mid-scene split (query ended, restarted in the next pass with the same index) accumulates instead of SET overwriting the first part with the (usually smaller/zero) second part;
 3. temporal hysteresis `GXM_VIS_HOLD` (default 2, 0 = off): per (buffer, index) a zero result is reported as visible for up to 2 consecutive cycles after the last non-zero one - hides arriving a
    cycle late is invisible, showing late (what the tester sees at the screen edge when the camera swings, with the phone's extra result latency) is not. Zero ratio in the alley 82 % -> 71 %.
Cannot be confirmed without the phone: if pop-in remains, send a log with `GXM_VISLOG=1` (set in gr_settings) and a video with the camera swing; remaining suspects are frame-level result latency
(completion thread writes results after the scene fence, before the notification) and asset streaming (not gxm).
**Nevi missing arm (item 2) - not reproduced** (no save reaches a Nevi; first alley only). Checked: all 617 shaders translate (no fallback), memory-read palettes (skinning, JSON `words` 3072 = array_size 12288
BYTES = 256 bones x 3 rows, consistent with the container sizes), blend indices are S16x4 / F32 weights. Most likely explanation given the visibility finding above: the arm is a separately culled sub-object
whose bounding box is tested through the occlusion buffer, and the fast attack animation moves it outside the box tested a cycle earlier -> hidden; item 3 of the pop-in fix (hold) covers that.
If it persists: capture `GXM_TRACE=2` while a Nevi attacks, look for draws of the Nevi vertex program with missing/short uniform buffer (`ub[vert][2]`) or index out of the 3072-word palette.
New debug env: `GXM_VISLOG=1`, `GXM_VIS_FORCE=1`, `GXM_VIS_HOLD=n`, `GXM_DEPTH_CLAMP=1`, `GXM_SKIP_VS=<hash>`.

## Pop-in + 120 fps draw-path pass (2026-11-29, gxm; build dir build_render2: `sh link.sh [exe]`, `sh run2.sh <exe> <secs> <label> data_s4`, `python prof2.py out_<label>.txt -12 -1 4`)
Libs copied from build120 (gen120) except librt_core.a from build_lk (current core: needs the sdslot.dat reader). **Test save:** the tester's port_save.zip is empty (0-byte files); the Vita3K sample save
(`meta/tester/vita3k_fmt/.../data0000.bin, data0020.bin, sce_sys/sdslot.dat` copied to `build_render2/data_s4/save/`) loads via Continue (taps: apple at 30/33/36 s, Continue at 45-70 s via GR_INPUT_SCRIPT `tap:`) and,
walking forward with the stick from ~75 s + CROSS presses, reaches the open town (stairs, Dusty chase, quest markers, `shots_e4/`) at 110-200 s. That is gameplay at ~600-700 draws/frame, not the zoomed-out city.
**S25 log7 (120 fps) reading:** PERF windows 76-119 fps (worst 10 s window 53-60). In the slow windows: DrawThread 60-69 % of a core (sceGxmDraw itself 45 %: 450-566 ms/s at 3.2-4.7 us/draw, 100-176 k draws/s = 830-1700 draws/frame),
GraviteMain 40-50 %, GRAVITEANIM 2x30 %, GPU busy 78 % at 900 MHz, `gpu-wait` up to 500 ms/s (display thread waiting for the GPU) when vblank-wait collapses. So two limits at once: the DrawThread
(~8.7 ms/frame of CPU per frame at 100 % -> cannot exceed ~115 fps even before any wait) and the GPU (7-8 pass splits/frame from self-sample = 800/s, 1300 sub-rect crops/s, 200 depth taps/s: every split is a tiler resolve + reload).
Per-draw cost on the phone was not dominated by the uniform path any more; what was left per draw is spread over the API stubs and the draw wrapper.
**Changes (all gxm):**
1. `get_h` (handle lookup behind every sceGxmSet*/Draw call, 15+ per draw, two threads): took a global mutex + unordered_map lookup per call; now a per-thread 8-entry cache validated by a generation counter bumped in `free_handle`.
2. `sceGxmSetUniformDataF`: no `std::vector` heap allocation per call (stack buffer), F32 parameters are a plain memcpy instead of a per-element switch.
3. Draw wrapper: profile clock reads (11 per draw) are now sampled 1 in 4 and scaled x4 (`pnow/pd`); the three per-draw `std::vector`s for vertex binding are stack arrays; push constants are skipped when identical to the last ones in the same pass;
   pipeline lookup first compares with the last used key (80 B memcmp) before hashing; texture descriptor set: per-Ctx memo (`Ctx::tex_gen` bumped by every set-texture call, same programs/pass/attachment -> same set, skips the key hash + map lookup);
   self-sample test (`tex_parse`+`find_rt` over 32 units per draw) memoised the same way (`Ctx::smemo`).
4. Visibility completion: one batched `vkGetQueryPoolResults` per scene (was one driver call per query, ~25 k/s at 120 fps).
**Measured (desktop, shared/loaded host, same scenario, best 4-profile-line windows, us/draw sceGxmDraw CPU):** old 7.55 (idx 1.65 ub 1.31 desc 1.38 rec 1.72) -> new 7.09 (idx 1.18 ub 1.59 desc 1.31 rec 1.70) i.e. ~6 % on this desktop;
the host was heavily loaded by other builds (46 % CPU) and numbers vary +-20 % between runs, so treat as indicative. The handle-lock/alloc savings are in the API stubs (outside the `draw` counter), so the phone gain is expected to be larger than the table.
Not done: per-slot pipeline caches (the memo handles the common case), GPU-side split/crop reduction (needs the phone to judge), index scan vectorisation.
**Pop-in:** still not reproducible on desktop. A/B in the town scene (normal vs `GXM_VIS_FORCE=1`, `shots_e4` vs `shots_f1`): game state diverges between runs (timing), but forced frames show no geometry that normal frames lack, so the query results are not
culling visible geometry in steady state. Changes made for the phone's latency: (a) the temporal hold (`GXM_VIS_HOLD`, default 2 cycles) is now x4 when GR_FRAMERATE >= 90 (2 cycles was ~33 ms at 60 fps, only 17 ms at 120);
(b) batched query readback. Remaining suspects unchanged: late results at screen edges and asset streaming (LoadModelQueue). Test on phone with `GXM_VISLOG=1` + `GXM_VIS_FORCE=1` A/B (if forced removes it: query path; if not: game-side LOD/streaming).

## Lost City Ruins white-out: auto-exposure readback (2026-11-29, gxm, build dir build_fb8: `sh link.sh [exe]`, `sh run.sh <secs> <label> [dumpfrom]` with DATA=data_r for the ruins save)
**Root cause (very likely):** the game computes auto-exposure on the CPU. FUN_8115e5d0/FUN_8115e4a4 read the previous frame's 32x16 luminance block of the 768x384 U2U10U10U10 bloom atlas
(guest ptr set at decomp_005.c:18521, ~ (512,320)) from GUEST memory, weight R*299+G*587+B*114, and smooth it into exposure (DAT+0x2668/0x266c, Min/Max/Add/DecRatio from xml/area_post_*.xml `<Exposure>`).
We never wrote GPU render targets back (`GXM_WRITEBACK` default 0), so the guest always saw zeros: exposure sat at the start value (u_toneExposureParam.z = 5.0 = 1/0.2, which the 2026-11-27 pass
saw as "constant") in EVERY area. Dark alleys look acceptable that way, the sunlit ruins (ambient 2.7 / sun 4.9 / sky 5.5) clip to cream-white.
**Evidence:** Auldnoir alley, same save, `GXM_WRITEBACK=1` (full copy of all small targets): frame mean 92 -> 37..51, clearly darker/correct contrast (shots_w1 vs shots_a1); `GXM_EXPO_RECT=0,0,768,384` (only the atlas, whole image): mean 92 -> 56 (shots_w3).
**Fix:** new default-on, atlas-only writeback (`end_pass_and_submit`, `WbJob` rect fields): copies just a region of the atlas into the ring and the completion thread converts it into guest memory before notifications. Region default (480,256,96,96) Vita px
(superset of the decoded read rect; the exact rows are not certain: a first try with (512,320,32,16) did NOT take effect, mean stayed 92). `GXM_EXPOSURE_WB=0` disables, `GXM_EXPO_RECT=x,y,w,h` overrides, `GXM_EXPO_DBG=1` logs the luma the guest will compute for rows 256/272/320 ("expo luma").
**Not yet verified:** the default superset rect on desktop and in the ruins (grport_next.exe built, desktop run pending because only the human's instance may run); then tighten the rect to the rows that carry data.
Also seen: the title/map screens etc. unaffected; the tester-side `wb_mode` path (GXM_WRITEBACK=1) stalls timing, this one copies <= 150 KB/frame at 2x.

## 120 fps regression (2026-11-29, gxm; exe `build_120fix/grport.exe` = `sh build_120fix/link.sh grport.exe`, NOT run)
**What the logs say.** `tester/fb_1129/gravityport_tester_1129.log` is a **60 fps** run (GR_FRAMERATE=60, 02:00, no virtual vblank 120): there is NO phone log of 120 fps after the 11-29 draw-path pass, so "worse after the pass" is unproven; the only 120 data is `s25_log7.log` (before it), which already dips.
PERF comparison (S25+, GR_SCALE=3.0 = 2880x1632 in both): 60 fps log: 59.5-60.1 fps, GPU busy 69-79 % at 160-525 MHz, DrawThread 36-53 % (sceGxmDraw 6-36 %), GraviteMain 23-33 %. log7 (120): 85-119 fps (per-second mins 53-107), GPU busy 70-98 % at 607-1200 MHz,
DrawThread 53-70 % (sceGxmDraw 32-59 %), GraviteMain 31-50 %, A55/X4 clocks swing 1.0-3.3 GHz. So at 120 the GPU is saturated (needs ~2x the 60 fps GPU time inside 8.3 ms, even at 1.2 GHz) and the DrawThread is near 70 % of a core.
**Causes found (ranked):**
1. **Vblank grid quantisation** (`gxm_display.cpp`): `display_wait_vblank` and `display_wait_displayed` snap every frame to the next 8.33 ms grid line. At 60 fps a frame of 10-14 ms still fits one 16.7 ms slot; at 120 the same frame misses its 8.3 ms slot and waits for the line after = 16.7 ms (60 fps) and
   a frame past 16.7 ms = 25 ms (40 fps = the "dips to the 40s"). The game's step is fixed (1/120), so every extra vblank is also slow motion. Fix: free-running pacing when g_vhz > 60 (frame boundary = previous boundary + n x 8.33 ms; late -> resync to now, never wait for a grid line; `wait_displayed` returns at once, MAILBOX presents immediately). `GXM_VBLANK_GRID=1` = old grid. Expected: 100 fps-capable frames give ~100 fps instead of snapping to 60/40.
2. **Render scale 3.0 at 120 fps** (GPU bound): default cap in 120 mode to 2.0 (2.25x fewer pixels; log `120 fps: render scale 3.00 capped to 2.00`), `GXM_SCALE_120=<x>` to change, `0` = no cap (`gxm_vk_core.cpp`).
3. **ADPF target** (`android/.../gr_perfhint.cpp`, needs an APK rebuild, NOT built here): the reported work duration is the present-to-present interval, which the pacing sleep pins at exactly the frame time, so a target equal to the frame time looks "on time" and the clocks are not raised (log7: clocks fall to 600 MHz GPU / 1.0 GHz cpu mid-scene). At >= 90 fps the target is now 80 % of the frame (`GR_HINT_TARGET_PCT`, 40-100).
4. Query readback: the batched `vkGetQueryPoolResults` used `VK_QUERY_RESULT_WAIT_BIT` over the whole [qlo,qhi] range; a query allocated in the range but never ended (skipped test draw) would block the completion thread forever (and the display queue behind it). Now no WAIT (the scene fence is already signalled) and unavailable entries stay at the preset "visible". Also the per-query `hold[...]` hash lookup is hoisted.
**Reviewed, not the cause (no change):** per-thread `get_h` cache (generation bumped only by Destroy* calls, rare); descriptor/self-sample memos (keyed on tex_gen/pass/programs; stale-set risk is visual, not perf); visibility hold x4 (only delays hiding, does not add draws of its own; adds a few % more visible objects at most); submit batching (queue max 6, flushed at ring-full/vk_finish, present submits untouched).
**A/B on the phone (one log each, same scene, 60 s of the same walk, send gravityport.log):** (a) new exe default (free-run + scale cap 2.0); (b) `GXM_VBLANK_GRID=1` (old pacing, cap on) isolates pacing; (c) `GXM_SCALE_120=0` (pacing on, scale 3.0) isolates scale; (d) `GXM_SCALE_120=1.5` for the floor. Compare `PERF fps` per-second min/avg, GPU busy %/clock, `gpu-wait` and `vblank-wait` in the GXM profile line. If (c) is still slow the GPU, not pacing, is the limit -> lower scale or 90 fps (GR_FRAMERATE=90 maps to the 120 Hz vblank, so a true 90 needs a separate g_vhz; not done). The ADPF change only takes effect with a rebuilt APK.
Desktop (build_fb8 run, 30 fps scene) gave no 120 data; the new exe was not run (user's instance is the only allowed one).

## 120 fps uncapped + double speed: fix (2026-11-29, gxm_display.cpp; exes build_audio/grport120.exe (gen120) + grport30.exe)
**Root cause:** the 60/120 patch sets zero the cap flag, so the game NEVER calls `sceDisplayWaitSetFrameBufMulti` (see timing.md: only `WaitSetFrameBuf()` paces both threads). The free-running change made `display_wait_displayed()` return at once and put the pacing only in `display_wait_vblank` (Multi) -> no wait at all -> ~256 fps and 2x logic speed (fixed step per frame).
**Fix:** in free mode `display_wait_displayed()` is the pacing point: boundary = previous boundary + 8.33 ms; late -> resync to now (late frames shown late, never early, no grid snapping, no catch-up). If `Multi(n)` paced the frame (30 fps style cap), the following WaitSetFrameBuf skips (`s_multi_paced`). 30/60 modes (g_free off) untouched. `sceDisplayWaitVblankStart*`/`GetVcount` are not imported by the game (timing.md), nothing to change. New `GXM_FPSLOG=1` logs the presented fps per second.
**Desktop check (gen120, GR_FRAMERATE=120, 60 s):** `present fps` 120.0 steady (dips only in loading). Before: uncapped.

## Feedback 10 item 3: "veiling" around the Nevi flower (2026-11-29, gxm, build dir build_veil: `sh link.sh [exe]`, `sh run.sh <secs> <label> [dumpfrom]`, DATA=data_r; NOT reproduced on desktop)
Tester video (fb_1129b/veil_audio.mp4, Lost City Ruins Nevi plant with a glow halo, S25+ = Adreno 830, render scale 3, fb-fetch **path A**). Desktop (RTX 3060) runs fb-fetch **path B**, scale 2 - the ruins save reaches the plant (corridor fight at ~105-150 s with
`XS="tap:40:0.5,0.5;tap:44:0.5,0.5;tap:48:0.5,0.5;stick:125-131:128,0" PRESS_END=118`), but at 1x/2x/3x scale the plant and its surroundings render cleanly; the glow halo only appears close up. A/B env knobs were not needed (nothing to bisect on desktop).
Checked and ruled out by reading the code: blend factor/op/mask mapping (matches SceGxmBlendInfo), depth write/func bits, load ops (colour LOAD, depth LOAD on continued passes), crop refresh per pass, depth-tap source != current depth.
**Found, fixed (both Adreno-only classes of bug that desktop drivers forgive):**
1. **Path A: only fetch pipelines carried the RASTERIZATION_ORDER_ATTACHMENT_ACCESS colour-blend flag, but the subpass that all passes of an fb-fetch target use has the subpass flag** (VUID-VkGraphicsPipelineCreateInfo-flags-06484: every pipeline used
   in such a subpass must carry it). Ordinary blended draws (glows, particles, sky effects) drawn after the first programmable-blend draw of a target therefore ran without the ordering guarantee on Adreno -> wrong/unordered blends (veiling, blocky tiles).
   Now `cb.flags` is set for every pipeline of an fbf pass when `fbf_mode == 1` (pipeline key already contains S.fbf). `GXM_FBF_FLAG_ALL=0` restores the old behaviour for an A/B on the phone.
2. **Depth STORE_OP_DONT_CARE on mid-scene splits**: the store op came only from the guest's forceStore flag (`ds.flags & 4`) but a split continues with depth LOAD. A tiler really drops the tile depth then. New: a scene is forced to STORE depth when its
   (colour, depth) target pair was seen for the first time or ever split (`g_split_hist`), `GXM_DEPTH_STORE=0` old / `1` default / `2` always. Measured on desktop: 11480 splits in a 140 s run, **zero** with a missing store flag (`GXM: scene .. split with a DONT_CARE depth store` warning, counter `dlost`), so this was
   probably not the cause here; it is a safety net for other scenes.
**Please test on the phone** (video scene): default build; if still veiled try `GXM_FBF_FLAG_ALL=0` (is fix 1 the change?) and `GXM_DEPTH_STORE=2`, and send the log (`GXM: framebuffer fetch path: A` line + any `DONT_CARE depth` warning). Pop-in itself: untouched here (see the earlier pop-in sections; try `GXM_VIS_FORCE=1`).

## Veiling on the phone, round 2 (2026-11-29, gxm + android; build_veil2/grport_ring.exe; NOT FIXED, tooling + analysis)
**Facts.** Desktop (path B, RTX 3060) renders the Nevi-flower vortex correctly (tester captured the reference draw list `build_veil2/gxm_drawlog_0.txt`, 536 frames, ~560 draws/frame); phone (Adreno 830, path A, scale 3) veils it
(tester video: soft violet halo over the dark rock backdrop is fine, over the bright orange sky the same effect turns into hard-edged purple patches + sky-coloured holes + a square box around the flower glow, i.e. destination-colour dependent).
**Draw-list reading (frame 4650):** HDR main target 0x70400000 (720x408 widened, A2B10G10R10) = non-fetch scene (~120 draws) -> split -> one full-screen fetch draw (vs 38573302/fs 8373230b: u_Near/u_NearFar/FogColor, samples colour + MAIN DEPTH + MAIN STENCIL textures, zfunc ALWAYS) -> split -> ~90 fb-fetch draws in
ONE pass (all depth-tested LESS, no depth write): 60 sprite quads fs cbaf635a/ceb0e350 (u_param0, u_txColor), batches fs 3f1e224e/02120bd9/51bad128/eac5133b/ece2bec0/8a3901b0/77c8b540/0a69af17 (u_f4Param, u_txTex1; 240-360 idx), and last the distortion draw fs 25ff3f3f (u_fDistortionScale, u_bgTex = scene colour, u_normalTex; 360 idx).
Then half-res 0x70c40000 (360x204) and the 768x384 bloom/exposure atlas 0x70d00000. The draw SET is identical in pulse and non-pulse frames (only uniforms change), so the vortex cannot be isolated by draw presence; the distortion draw (25ff3f3f) and the u_f4Param glow batches are the candidates.
Shader checks: none of the fetch SPIR-V carries RelaxedPrecision (so fp16 execution on Adreno is not the cause); fetch shaders read the subpass input via OpImageRead x4 + PackHalf2x16 emulation (fine).
**Not fixed.** Remaining Adreno-specific suspects (all untestable on desktop): (1) the distortion draw's self-sampled scene copy (get_crop in the upload CB of the new pass, A2B10G10R10 crop image) vs tile-local fetch ordering; (2) depth/stencil direct sampling for the fog fetch draw (layout DEPTH_STENCIL_READ_ONLY while the same depth image is an attachment of the following passes);
(3) fetch-pass render-pass/subpass flag combination (path A flag on all pipelines was wave 11; depth/stencil access flags are NOT set: VK_PIPELINE_DEPTH_STENCIL_STATE_CREATE_RASTERIZATION_ORDER_ATTACHMENT_*_ACCESS_BIT and the matching subpass bits are absent although the fetch draws depth-test).
**Phone A/B tooling (needs APK rebuild, not built here):** Settings > Graphics debug (launcher) toggles write GXM_FBF_FLAG_ALL=0, GXM_DEPTH_STORE=2, GXM_FBFETCH=B, GXM_DEPTH_COPY=1, GXM_EXPOSURE_WB=0, GXM_NO_UB_EXTENT=1, GXM_VIS_FORCE=1, GXM_DRAWRING=1(+GXM_CAPTURE_DIR) into gr_settings.txt.
In-game menu "Capture effects log" creates <files>/gxm_trigger; the native draw ring (`GXM_DRAWRING=1`, last 150k draws, run-length encoded text, `GXM_CAPTURE_DIR`) writes gxm_drawlog_N.txt there and "Share log" attaches the newest one (ACTION_SEND_MULTIPLE).
Pop-in: not investigated further (VIS_FORCE toggle is in the list above).
**Round 3 (same day, after wave-12 phone log fb_1129d):** the phone log has GXM_DRAWRING=1/GXM_CAPTURE_DIR set but NO 'draw ring written' line (capture never triggered; no gxm_drawlog_N.txt received yet). Video veil3.mp4: veiling also on Kat's float bubble (faint blue sphere) and as concentric purple distortion rings at the flower.
New default-on candidate fix (path A only): rasterization-order access for DEPTH/STENCIL (device features rasterizationOrderDepth/StencilAttachmentAccess enabled when exposed, subpass flags 0x2/0x4 on fbf render passes with a depth attachment, VkPipelineDepthStencilStateCreateInfo.flags 0x1/0x2 on fbf pipelines; `V.roaa_ds`, log line 'rasterization-order depth/stencil access bits: N'; `GXM_ROA_DS=0` = old). Desktop (path B) unchanged (bits 0). Needs the phone to judge. Desktop float-bubble capture attempt (build_veil/grport_ring.exe, ruins save) hit a cutscene at 100 s; no bubble draw list yet (a human R1-float capture via build_veil2/run_human.bat would give it).
**Round 4 (float-bubble desktop capture, build_veil2/gxm_drawlog_float_bubble.txt, 868 frames):** the float bubble adds two fb-fetch draws per frame from frame ~1693 (when floating starts): vs 6707cec1/fs 6d67a7cdac9544f3 (u_f4Scale, u_colorTex; 2472 idx, depth func ALWAYS, no depth write) and vs a78bf575/fs aadea7dc09030196 (u_f4Param, u_f4LineColor, u_txColor, u_txNormal; 2160 idx, depth LESS, no write), in the same main fetch pass (tgt 0x70400000) as the flower glow draws.
The distortion draw fs 25ff3f3f439935ff (vs 14922e5c, u_bgTex = scene copy) is present in BOTH the flower and the float capture (float: frames 1687-1719 and 1792+), as are the sprite batches cbaf635a/ceb0e350/3f1e224e/eac5133b/ece2bec0 and the fog/depth fetch draw 8373230b. Intersection = fb-fetch + depth-tested/no-write draws in the main HDR pass + the scene-colour self-sample of 25ff3f3f (+ probably 6d67a7cd's u_colorTex). Best suspects remain the self-sample copy (get_crop) and fetch ordering with depth.
Draw ring now logs which texture units are the current target / other RTs / depth: t0 = bitmask of fragment tex units sampling the CURRENT colour target (self-sample), t1 = bit16+u other render target, bit24+u depth/stencil (grport_ring2.exe; desktop-checked). Next phone capture will therefore show exactly which fetch draws self-sample.

## Veiling round 5: first phone draw capture (2026-11-30, gxm; meta/tester/fb_1130/gxm_drawlog_phone.txt, 600 frames, Lost City Ruins flower, 120 fps, scale 2, path A, ROA_DS 3)
**Phone vs desktop draw list (python signature count over both rings; desktop = build_veil2/gxm_drawlog_float_bubble.txt, whose t0/t1 columns predate the masks and read 1/1 everywhere):** the same ~65 (vs, fs, target, size, fetch, blend, zfunc, zwrite) signatures,
same order per frame, same targets/sizes (main HDR 0x70400000 720x408 widened, half-res 0x70c40000, bloom atlas 0x70d00000, shadow 0xf0400400, vis 0xf0100180). No draw is missing or moved to another target; the phone capture has no float bubble
(6d67a7cd absent), it is the flower scene. Main frame: opaque scene -> fog fetch scene (8373230b: t1=06010000 = other RT on unit 0 + depth on units 1/2) -> ONE effect pass of ~90 fb_fetch draws (sprites cbaf635a/ceb0e350, batches 3f1e224e/77c8b540/0a69af17/eac5133b/ece2bec0/8a3901b0/91008fb0,
all depth LESS, no write, blending off = programmable blend) ending with the distortion draw 25ff3f3f.
**Masks rule out the round-2 suspects:** NO draw on the main target self-samples (t0=0 for every 0x70400000 draw); the distortion u_bgTex is ANOTHER render target (t1=00010000), so no get_crop copy happens in the effect pass; no fetch draw of the effect pass samples
depth (no bit 24+). Self-sampling exists only in the bloom atlas chain (752f93df x6 t0=1, 3a18beab t0=f, 6ba9fc58 t0=1) = the 8 self-sample splits/frame. So the only hazard left inside the effect pass is the attachment feedback of the fetch draws themselves.
**Root cause (most likely):** path A trusts the driver's rasterization-order guarantee for input-attachment reads between consecutive fetch draws; the symptom ("one effect erases the effects behind it", sky-coloured holes cut into the vortex, blocky tile-shaped artefacts,
destination-colour dependent) is exactly a later fetch draw reading the colour from before an earlier overlapping fetch draw and writing it back. Desktop path B has an explicit by-region barrier before every fetch draw and is correct.
Other phone-only difference found: `GXM_RENDER_AREA=1` is set natively by the Android launcher (platform_android.cpp), so every self-sample split on the phone starts an area-limited pass (log: `area-limited passes` == self-sample splits, 121921; desktop 0). Only the bloom atlas is affected.
Phone log: no pipeline failures / missing shaders / async-pipeline switch (pipeline 18 ms total), no DONT_CARE-depth warning, visibility queries 232118 with 0 over budget and all results returned (6 % zero), 2 sync-wait timeouts only; nothing in gxm explains pop-in (game-side LOD/streaming remains the suspect; `GXM_VIS_FORCE=1` A/B still the test).
**Fix (default on Adreno):** `V.fbf_barrier`: on path A with a Qualcomm GPU (vendorID 0x5143) fb-fetch render passes also get the path-B self-dependency and every fetch draw gets the by-region colour/input-attachment barrier, while the rasterization-order flags stay (they still cover overlap inside one draw).
`GXM_FBF_BARRIER=0` = old path A, `=1` forces it on any path-A GPU; read at device creation (after the launcher env). Log line `framebuffer fetch barrier on path A: N`. Hardening: area-limited passes are now aligned to vkGetRenderAreaGranularity (area only grows; tiler partial-bin paths avoided).
`GXM_RENDER_AREA=0` in gr_env.txt / gr_settings.txt (they win over the native default) turns area passes off for an A/B.
**Desktop:** compile-checked (scratchpad build of rt_gxm + gxm_test), gxm_test ALL TESTS PASSED (path B, barrier flag 0, logic unchanged: desktop has no ROA extension so path A code is never reached). A desktop game run cannot exercise path A, so the fix is unverified until the phone.
**Phone test:** flower + float bubble with the default build; if still veiled: `GXM_FBFETCH=B` (pure barrier path, no ROA) and `GXM_RENDER_AREA=0`; report the `framebuffer fetch barrier` log line and GPU time/fps (≈90 extra by-region barriers per frame in the effect pass).

## Veiling round 6 (2026-11-30, gxm; tester fb_1130b (barrier OFF) + fb_1130c (barrier ON); build dir build_ws6: `sh link.sh`, `sh run.sh <secs> <label>` (ruins save, DUMPS="t,t,..")
**fb_1130b "veiling starts after the flower cutscene": no persistent runtime state flips.** Evidence: (1) phone log has no render-target re-creation after boot (all ColorSurfaceInit at 10.4-10.6 s), no new pipelines failing, no DONT_CARE-depth warning;
per-2.5 s profile counters are identical before (log 45-70 s) and after (98-123 s) the cutscene: 2400 self-sample splits = 2400 area-limited passes (8/frame, bloom atlas only), same visibility-query rate. The 23 s "light" segment (log 73-96, 1 scene/frame) is the
"Rift Flowers" HUD_Info window (69.66), the autosave follows at 96.88 = video 35.5-36.5. (2) The draw ring taken after the cutscene contains fb-fetch draws that exist in NO earlier capture (phone fb_1130, desktop build_veil2): vs b6a70fd4 + fs 02120bd9 / 51bad128 (and the
ece2bec0/eac5133b/8a3901b0 batches) = the "Follow the light from the flowers" ribbons the game spawns only after the bloom. (3) Video frames 55 s (30 fps crops): an axis-aligned box around the flower glow ring cuts the ribbons out (sky-coloured hole with straight edges) =
the 6-index glow sprite quads (cbaf635a/ceb0e350, drawn after the ribbons in the same fetch pass) read the colour from BEFORE the ribbons and write it back. That is exactly the round-5 path-A ordering hazard, and this run had GXM_FBF_BARRIER=0. So the trigger is game
content (new overlapping fetch effects after the bloom), not a cutscene state. The brighter/flatter orange look afterwards is the area itself (desktop ruins frames look the same, build_markers2/shots_s, shots_d).
**fb_1130c (barrier on): veiling + pop-in fixed, new artefact**: from ~8 s, a world-anchored (moves with the camera) region over the far terrain/horizon is dark and unfogged with blocky magenta garbage, edges straight. Reading: the fog fetch pass writes the fogged colour,
the effect pass right after it starts with fetch draws whose input-attachment reads see the colour from BEFORE the fog pass / stale cache lines (dark unfogged + garbage = UBWC/stale lines read through the texture path), inside the quads of the first fetch draws.
**Root cause:** every render pass's external dependency (`get_rp` dep[0]/dep[1]) had dstAccessMask without `VK_ACCESS_INPUT_ATTACHMENT_READ_BIT`, so the spec never made the previous pass's colour writes visible to fb-fetch reads. Path B on NVIDIA and path A in GMEM mode
forgive it; with the in-pass by-region barriers (round 5) the Adreno driver can render such passes in sysmem/bypass mode, where input attachments are read through the texture cache, and the first fetch draws of a pass read stale data (the in-pass barriers only cover writes of the same pass).
**Fix (default on):** fbf render passes add INPUT_ATTACHMENT_READ to the external dependency access masks (stages already include FRAGMENT_SHADER). `GXM_FBF_EXTDEP=0` = old masks (read in gxm_env_reload at device init, before any render pass). Barrier (round 5) kept.
The render-area alignment (round 5) was considered and ruled out as the source: area-limited passes only occur in the bloom atlas self-sample chain (count == self-sample splits in both logs) and are colour LOAD passes; the artefact is in the main HDR target.
**Verified:** compiles; gxm_test ALL TESTS PASSED; desktop ruins run (build_ws6 n3, path B) renders as before, no validation errors in the log. Phone-only, NOT verified: needs fb_1130c-style retest (same spot on the ledge facing the horizon). If the rectangle remains:
A/B `GXM_FBF_EXTDEP=0` (should bring it back), `GXM_FBFETCH=B` (launcher "Framebuffer fetch: barrier path": pure barrier path without ROA flags), `GXM_RENDER_AREA=0`. "Very saturated pink vortex" with the barrier: probably the correct accumulated look (before, later draws
erased earlier ones); compare with a desktop frame of the bloomed flower before treating it as a bug.
Note: one desktop run of this round (n2) overlapped another agent's build_core grport instance by mistake; its result was discarded and re-run alone (n3).

## Round 7: green/magenta discs + black boxes on Adreno (2026-12-01, gxm; tester fb_1201 (APK 0.15.0, 60 fps); build dir build_r7: `sh link.sh` (60 fps gen60s2 libs from build_pc60), `sh run.sh <secs> <label>` (ruins save, GXM_DRAWRING on, TRIG="t1 dt.." writes captures))
**Symptom (v1_blackbox.mp4, v2_floatexit.mp4):** effect primitives (sphere/ring discs, sprite quads, debris decals) are filled with solid green + magenta noise or with displaced/stale scene pieces, with straight bin-like edges inside the primitive (ffmpeg frames 0.9 s / 2.6 s). The fill has the effect's shape, so it is the effect's own colour read = the fb_fetch input-attachment read returning garbage/uninitialised attachment data.
**Phone capture (fb_1201/gxm_capture.txt, 371 frames) vs desktop:** every (vs, fs, target, fetch, t0/t1) signature also exists in desktop captures; per-5 s split/crop/tap counters are constant (8 self-sample splits = area passes, 13 crops, 2 stencil taps per frame, bloom chain only) -> no new draw, split, crop or RT-as-texture path appears with the effects; the capture window does not contain the ring effect itself. Desktop RT-as-texture trace (GXM_TRACE=1, ruins): only main HDR / half-res / bloom-atlas crops / loading / comic targets are sampled, nothing undefined. Not reproducible on desktop (path B, no artefact); no Vulkan validation layer on this PC.
**Root cause (by elimination + history):** the garbage first appeared in fb_1130c, the first build with the round-5 in-pass by-region barrier on top of path A (rasterization-order flags); it survived round 6 (EXTDEP). Pure path A (fb_1130b) veils instead. So on the Adreno 830 driver the combination ROA subpass/pipeline flags + self-dependency + vkCmdPipelineBarrier inside the pass breaks fb-fetch reads (bin-shaped garbage = GMEM content not loaded/stale),, and pure A is not ordered correctly (veiling). Not provable without the device.
**Fix (default):** on Qualcomm (vendorID 0x5143) the fb-fetch path now defaults to plain spec path B (self-dependency + by-region barrier, NO rasterization-order flags/extension, ROA_DS 0) - the combination all desktop runs use. Log line `framebuffer fetch: Adreno -> path B by default`. `GXM_FBFETCH=A` = 0.15.0 behaviour (A + barrier), `GXM_FBFETCH=A GXM_FBF_BARRIER=0` = pure A (0.13, veiling). Read at device creation (after launcher env), not in gxm_env_reload (render-pass/pipeline/device-extension choice cannot change at runtime).
**Verified:** compiles; gxm_test ALL TESTS PASSED; desktop ruins run (build_r7 v1, 60 fps) unchanged (desktop was already path B). **NOT verified:** the phone. Phone test: same ruins fight with special-ability recharge ring + gravity kick; check for green discs/boxes AND the Nevi-flower veiling. If boxes remain on B, the in-pass barrier itself is the problem on Adreno (then compare `GXM_FBFETCH=A GXM_FBF_BARRIER=0`; next step would be per-overlap pass splits with render areas instead of barriers). Launcher note: the existing "Framebuffer fetch: barrier path" toggle (GXM_FBFETCH=B) is now the default; an `A` choice needs gr_env.txt/gr_settings.txt `GXM_FBFETCH=A` or a launcher option. GXM_RENDER_AREA=1 (Android native) left as is: area passes are only the bloom-atlas chain (count == self-sample splits).

## Round 8: "unplayable" corruption on 0.16.0 (quarter screen, striped distortion, green rings) (2026-12-02, gxm; tester fb_1202 (Hekseville, 120 fps, scale 2 after the 120 cap, GXM_FBFETCH=A); build_r7)
**Correction to round 7:** 0.16.0 "path A" (GXM_FBFETCH=A) still ran WITH the in-pass barrier (log: `framebuffer fetch barrier on path A: 1`), and path B always has it. So the tester's "both paths" are the two barrier configurations; pure path A (no barrier, <= 0.14 / fb_1130b) was not retested. History: no corruption reports in feedback 1-12 (only flower veiling + "blocky" flower); the black/magenta rectangles start with fb_1130c = the first barrier build and have persisted since in every barrier build (fb_1201 path A+barrier, fb_1202 A+barrier and B).
**Evidence the RT/texture address path is not it:** (1) desktop (RTX 3060, path B, widescreen 2.1667) at GR_SCALE=3 in the ruins with real gameplay (script: CROSS for dialogues, then `press:R2` = Vita R trigger every 3 s: float, fall, speed-line/distortion effects, fight): shots_s3 / shots_r2 are clean, no quadrant, strips or green; (2) phone capture fb_1202 has the same draw/target sequence as desktop (main 0x70400000 -> fog fetch -> effect fetch pass (distortion 0373011f samples the half-res 0x70c40000) -> half-res copy d0f07a14 -> bloom 0x70d00000 -> display), all targets the right size, no recreated surfaces, crops 2 / 2.5 s, area passes only in the bloom chain; (3) the artefacts are bin-shaped: the top-left screen QUARTER (exactly half width/height, s26/s27) holds stale/older content, discs/boxes in effect shapes hold garbage = a GMEM bin of the main pass whose fb-fetch reads (every frame has the full-screen fog fetch draw 8373230b) return stale memory. Desktop cannot run the Adreno tiler path; no validation layer here.
**Change (default):** `V.fbf_barrier` defaults OFF on every GPU (Adreno path A = rasterization-order flags only, the <= 0.14 configuration); the round-7 "Adreno -> path B" default is reverted (path A again on Adreno). Toggles (device creation): `GXM_FBF_BARRIER=1` = 0.15/0.16 path A+barrier, `GXM_FBFETCH=B` = barrier path B, `GXM_ROA_DS=0` drop depth/stencil ROA bits. Expected trade-off: the flower veiling (+ "blocky" flower) may return; that was cosmetic and local, the barrier corruption is everywhere.
**Verified:** compiles, gxm_test ALL TESTS PASSED, desktop GR_SCALE=3 ruins run unchanged (desktop path B unaffected). **NOT verified on the phone.** If corruption remains with the default (log must say `fetch path: A` and `barrier on path A: 0`), the fb-fetch input-attachment mechanism itself is broken on this driver and the next step is a fetch-free fallback (end the pass before fetch draws that overlap earlier writes and read the colour through the external dependency, area-limited to the primitive's real bounds) - not implemented (needs per-draw vertex extents; full-screen splits would cost ~37 MB load/store each at scale 2).

## Round 9: GXM_FBF_SPLIT opt-in (fetch reads through pass boundaries instead of in-pass barriers) (2026-12-02, gxm; build_r7)
Default unchanged from round 8 (Adreno: path A, no barrier). New toggle, read in gxm_env_reload (runtime-switchable, no render-pass/pipeline changes):
- `GXM_FBF_SPLIT=1`: no in-pass fb-fetch barriers on any path. Before an fb_fetch draw, if anything was drawn in the current render pass and the draw's rectangle
  (viewport x region clip; 3D draws = usually the whole target, no vertex bbox) overlaps a rectangle written in this pass (`S.written`), the pass is ended and a new one begins
  with LOAD (`split_scene()`, full area). The previous pass's writes reach the input-attachment read through the external dependency (COLOR_ATTACHMENT_WRITE -> INPUT_ATTACHMENT_READ;
  GXM_FBF_EXTDEP is forced on). No split when the pass is empty (fetch-switch / previous split just happened). Works with path A (ROA flags kept: still order overlap inside one draw) and path B.
- `GXM_FBF_SPLIT=2` (coalesce): split only if a NON-fetch draw wrote in this pass. Measured: 0 splits/frame in the ruins, because the effect pass is fetch-only, so on Adreno
  this behaves like plain path A (overlapping fetch->fetch draws = the veiling case are NOT covered). Kept for completeness; mode 1 is the one to test against veiling.
- Log: `fbf-split (GXM_FBF_SPLIT=n): X pass splits per frame before fb_fetch draws (last 300 frames), N total` every 300 frames (= 5 s at 60 fps), next to the `gxm perf` line.
**Desktop (RTX 3060, path B, widescreen, GR_SCALE=3, ruins fight/fall script, runs s3 = off vs p3 = SPLIT=1 vs q3 = SPLIT=2):** images unchanged (shots_p3: effects, speed lines, Nevi, HUD fine).
SPLIT=1: 23-27 splits/frame in the fight/fall; fps in the GPU-heavy stretch 39-48 vs 47-49 off (desktop is GPU-limited there at scale 3); 60 fps sections stay 60. SPLIT=2: 0 splits, fps as off.
gxm_test ALL TESTS PASSED with and without GXM_FBF_SPLIT=1. **Phone cost unknown:** each split is a full-target store+load on the tiler (~37 MB at scale 2 with depth), ~25/frame in effect-heavy scenes; try it at scale 2 / 60 fps first.
**Phone A/B matrix (one APK):** default (A, no barrier) | `GXM_FBF_SPLIT=1` | `GXM_FBF_SPLIT=1 GXM_FBFETCH=B` | `GXM_FBF_BARRIER=1` (old corrupting default, reference only). Judge: veiling at the Nevi flower / effects overlapping effects, the corruption (quarter screen, green discs, boxes), and the fbf-split + PERF fps lines.

## Round 10: the top-left quarter = MSAA half-res effect render target drawn at surface scale (2026-12-02, gxm; build_r7: `sh link.sh`, `sh run.sh`; repro save = softlock agent's New Game save copied to build_r7/data_e)
**Cause (found, desktop-reproduced).** The game renders some effect passes (night-sky clouds, landing dust/particles, smoke; the fetch effect pass of the main HDR target) with a separate GXM render target
`CreateRenderTarget 360x204 flags 0x1 multisample 2 (4x)` on the full 720x408 colour surface 0x70400000 + main depth, colour surface scaleMode NONE. In that mode every sample is one surface pixel, so the
guest's coordinates are in RT pixels: right after `BeginScene` it calls `sceGxmSetViewport(180,180,102,-102)` (lr 0x811568bb, the same helper that sets 360/360/204 for the normal RT). The backend
ignored the render target object and applied the viewport (and region clip, and the fragpos push constants) in surface pixels -> the whole pass landed in the top-left quarter (exactly 1/2 x 1/2 of the
target, at every render scale, widened or not). Evidence: GXM_TRACE_FRAME trace of the "Save Eugie!" fall at GR_SCALE=2: 34 draws of scene 90721 (fs 9a6d2c5a clouds, 22b5b506, c2b13f36, 7a9aebac,
0373011f distortion, all fetch) with `vp=[0 408 720 -408]` on the 1440x816 target; `BeginScene api: rt 360x204 ms 2 flags 0x1 color 0x70400000 720x408 scale|reg 0x100`. Screens before the fix
(build_r7/shots_e2, the softlock agent's run_h60 shots, phone v1_opening_freeze.mp4): clouds only inside the top-left rectangle, rest of the sky black. This is also what the phone shows in Hekseville
(shot_33 top-left quarter with a half-scale ghost copy, s26/s27): the game seems to choose this half-res effect target dynamically (desktop ruins runs never used it; the opening/night scenes do), which
is why it looked phone/Adreno-only and why the fb-fetch barrier/split experiments (rounds 5-9) never changed it.
**Change (default on, `GXM_MSAA_RT=0` reverts):** `vk_begin_scene_impl` computes `S.msx/msy` = surface size / RT size when the RT is multisampled and the surface is exactly 1x or 2x the RT per axis
(only this 360x204-4x-on-720x408 case occurs); guest viewport offsets/scales and region-clip rectangles are multiplied by it (draw viewport, scissor, `draw_rect` used for split/area decisions), and
fragpos is divided by it (`pc.fb.y = 1/(scale*msy)`, `zv.w` adjusted) so shaders keep RT-pixel fragment positions. Other targets: msx = msy = 1, unchanged.
**Logging (phone confirmation):** `GXM: CreateRenderTarget WxH flags .. scenes .. multisample N` for every RT at boot, and once per (surface, RT) pair
`GXM: MSAA render target 360x204 (ms 2) on surface 0x70400000 720x408: viewport/region clip/fragpos x2,x2 (round 10; GXM_MSAA_RT=0 disables)`. Also new: `color target 0x.. re-created: ..` (size/format
change of a surface address, none seen) and debug `GXM_TRACE_FRAME=<present n>` (GXM_TRACE=2 for presents n, n+1 only, plus SetViewport/BeginScene-api lines with ctx and lr).
**Verified (desktop RTX 3060, path B):** same save/script at GR_SCALE=2 non-widescreen (shots_e6) and widescreen 2.1667 (shots_e7): clouds over the whole sky, no quarter seam, trace shows no
720-wide viewport on the main target any more; gxm_test ALL TESTS PASSED. Not verified on the phone (expect the top-left quarter/ghost/mirror reports, and probably the "black holes"/rings drawn in that
effect pass, to be gone; veiling is a separate fb-fetch ordering issue, rounds 5-9).
**Side findings (not gxm, not changed):** shot_34 (cat cutscene, pink/green smears) is the FMV (720x416 YUV textures from 57.9 s, `avPlayer Demux` thread logs `gheap mspace: out of memory` at the same
moment - the same warning also appears on desktop) -> media decoder, not the GPU path. shot_32: a lighter 16:9 box over the widened 3D = a full-screen overlay drawn in the centred HUD box (widescreen agent's area).
Note: another agent's `grport_probe.exe` is not matched by the `grep grport.exe` wait loop in the run scripts.

## Round 11: full size/scale audit of the corruption + race marker flicker (2026-12-06, gxm; build_r7: `sh link.sh grport_r11b.exe`, `sh run.sh`; data_e = opening save, data_a = ruins)
**Audit result (no second size bug found; the round-10 cause explains every pre-0.18 symptom):**
- **Where the quarter/ghost/rings came from.** The game has two effect-pass modes and switches between them on its own while playing: (a) full-res: the effect pass goes into the 720x408 RT, using the `1/720,1/408` shader variants (25ff3f3f distortion, 06eb5a92...); (b) half-res MSAA: the effect pass goes into the `360x204 flags 0x1 (custom sample locations) ms 4x` RT on the 720x408 SCALE_NONE main surface + main depth, using separate shader variants with the constants `1/360,1/204` built in (0373011f distortion, e5c8b47a; scan of all fragpos shaders: 2 half-res, 12 full-res). Phone captures prove the switching: fb_1202 (0.16.0) frame sequence `HHHHHH....F.FFF..` = 6 frames in mode (b), then mode (a). Mode (b) is what round 10 fixed (before it, the pass landed in the top-left quarter: the half-scale ghost copy (distortion sampling the whole half-res copy into the quarter), seams at half width/height, effects drawn at half scale and depth-tested against full-size depth -> rings/boxes, "mirroring"). Every quarter/ghost screenshot (shot_26/27/30/33) comes from a pre-round-10 build (0.16.0/0.17.1: those logs have no `GXM: CreateRenderTarget` lines). The switching depends on effect load, which is why it changed with the camera, and why the barrier/split builds (slower GPU) showed it far more often than the no-barrier default (feedback 16 item 6).
- **Is round 10 exact?** `CreateRenderTarget 360x204 flags 0x1 ms 2 locations 0xccc44c44`: the custom sample positions are (0.25,0.25),(0.75,0.25),(0.25,0.75),(0.75,0.75) = the centres of the 2x2 surface pixels behind each RT pixel, so drawing the pass at surface resolution (round 10) gives the same coverage/depth as the Vita (only shading is per-sample instead of per-pixel = slightly sharper). Viewport (180,180,102,-102 -> x2), default viewport, region clip, fragpos (fb.y=1/(sc*msy), zv.w=(sc*msy)/(xm.sc*msx)-1, yv) were checked against shadertool's fragpos formula: fragpos = RT pixels in every case, including on widened targets.
- **Display RTs `720x408 ms 2`** (the phone log's extra MSAA RTs): paired with the display buffers 0x70000000/0x70140000/0x70280000 using **scaleMode 1 (MSAA_DOWNSCALE)**, viewport 360/360/204 = surface size -> msx=1, which is correct (resolve, nothing to scale). The game uses them in comic/Kaiwa screens and the ms0 RTs in gameplay.
- **Other paths checked, no mismatch:** every RT-as-texture sampled in all desktop traces matches its surface size or is an exact sub-rect (bloom atlas crops 128x64/256x128); find_rt sub-rects use vstride (display stride 768 vs width 720 never sampled as a sub-rect); get_crop scales x by r->sx (widened) and y by r->sy; the half-res target is widened like the main one (normalized UVs stay valid); depth images are keyed (addr, size): main depth 0x70640000 is only used with 720x408 surfaces (the MSAA scene included), shadow 0x70840000 1024x1024, vis 0x70e40000 256x384, so nothing shares depth between sizes; depth taps/direct samples go through the upload CB of the scene that samples them, which is submitted after the scenes that wrote them; widened-target clear/load, black wings (display only), area passes (draw_rect uses msx) fine.
- **0.18.1 phone log (fb_1206):** no `MSAA render target` line = the game never entered mode (b) in those 7.5 min (capture: no 0x70c40000 or 1/360 shaders either), so round 10 was not even used in that session; race.mp4 frames show no quarter/ghost. No 0.18.x screenshot of the corruption exists. What can still show on 0.18.x with the default (path A, no barrier) is the **veiling** (overlapping fb-fetch effect draws on Adreno, rounds 5-9: gone with GXM_FBF_SPLIT=1 at a large perf cost) - a different mechanism from the quarter.
**New diagnostics (all default on, for the next phone log):** `scene pairing: rt WxH ms flags | color addr WxH stride scaleMode | depth` once per distinct pairing (<= 48); `CreateRenderTarget ... locations 0x..`; `MSAA-RT effect mode: N scenes in M of the last ~300 presents` (how often mode (b) runs); GXM_TRACE: `SetRegionClip` lines; debug `GXM_TRACE_MSAA=<n>` = trace presents n, n+1 after the first mode-(b) scene. If the tester still sees a quarter/ghost on 0.18.2, the log must show a pairing other than those listed above (e.g. an ms0 RT smaller than its surface) or the MSAA line must be missing while the 1/360 shaders run.
**Race checkpoint/arrow flicker (coordinator item, meta/race_flicker.md verified):** FUN_81156aee (decomp_005:11518) sums the 4 per-core slots of the visibility buffer into `*ptrs[i]` (ptr table = vis struct [5], count [4], struct = `*(u32*)0x8152659c + 0x3ce8`) and resets the count every cycle: the visibility index is a per-cycle sequence number, not an object id. The backend hysteresis `hold[vis_buf][idx]` (vkd_complete_rec) was keyed by that index, so it held/drained the wrong objects (occluded objects re-tested every frame, visible ones in frame%5 cohorts): a thin marker with one zero result was culled at once. **Fix:** hysteresis keyed by the object's result address read from the guest pointer table at completion time (before the notification the guest waits on), validated against the record's buffer address, else per-index fallback; hold default scaled with the frame rate (g_vis_hold*fps/30: 4 tests at 60, 8 at 120; was 2 at 60). Toggles: `GXM_VIS_KEY=0` (old index key), `GXM_VIS_HOLD=n` (fixed), `GXM_VIS_FORCE=1` (never cull). Log once: `visibility hysteresis: keyed by object result address (hold 4 tests ...)` (desktop: table found in both saves). Depth clamp for the visibility pass not changed (GXM_DEPTH_CLAMP exists; no evidence the AABBs hit the far plane). Not verified on the race itself (no race save on desktop).
**Verified:** gxm_test ALL TESTS PASSED, `--smoke` 617/617 pipelines; desktop GR_SCALE=3 widescreen 2.1667 runs: opening save (r11a-d, mode (b) active from ~50 s, frames correct, trace shows full-surface viewport in the MSAA scenes) and ruins (r11e), no errors; build_pc60 `rt_gxm` built with these changes (librt_gxm.a contains the new strings). **Not verified:** the phone (no corruption reproducible on desktop; desktop path B), the race flicker fix in the race.

## Round 12 — fb-fetch without in-pass attachment reads (fb_1206b, APK 0.18.1)

**Evidence.** The phone shows magenta slivers, dark-brown square patches in the sky and a veiled sky, all in the main colour target.
- Area-limited passes are only the bloom chain's self-sample splits (14360), so they do not cause the squares.
- The squares and slivers match stale or undefined input-attachment reads: on Adreno, `subpassLoad` inside the same pass has no ordering against earlier draws (or overlapping primitives of the same draw) unless rasterization-order access is used. Sprite and fog quads then write back pre-fog or garbage destination colour.
- No uninitialised/DONT_CARE load feeds the main target. The garbage comes from the in-pass read itself.

**Design (new default wherever supported).** Every fb-fetch fragment shader the game uses computes `out = f(dst)`, and in practice f is affine in dst (lerp, add, multiply). The shader turns that into fixed-function blending, so the hardware does the ordered read-modify-write.
- `shadertool/dsb.py` (run at the end of `build_all.py`) makes a `<hash>.dsb.spv` variant of each fb-fetch shader (327/327 built). The original body becomes `gxm_body(dst)`.
- The variant outputs X = body(0) at index 0 and Y = body(1) − X at index 1.
- The pipeline blends with ONE·src0 + SRC1_COLOR·dst (alpha: ONE / SRC1_ALPHA) and keeps the GXM write mask. The result equals body(dst) whenever body is per-channel affine in dst.
- Safety probe: each fragment also evaluates body(P) with P = (3, 0.25, 6, 0.5) and compares it with X + Y·P. On a mismatch it does `atomicOr` into `fbf_bad[hash & 4095]`, a 16 KB host-coherent SSBO at set 0 binding 1.
- The runtime checks the flag before each draw. A flagged shader is logged once ("uses the destination non-affinely") and moved permanently to the old input-attachment path.
- Draws that already have GXM fixed-function blending also keep the old path.
- Files changed: `shadertool/dsb.py`, `shadertool/build_all.py`, `runtime/gxm/gxm_internal.h` (Program::dsb_module/dsb_bad), `gxm_vk_internal.h` (V.dsb, fbf_flags), `gxm_gxp.cpp` (loads `.dsb.spv`), `gxm_vk_core.cpp` (features, set-0 binding 1, flags buffer, logs), `gxm_vk_draw.cpp` (path choice, pipeline key bit 33, blend state, stats).

**Toggles.**
- `GXM_FBF_DSB=0` restores the round-11 behaviour exactly.
- `GXM_FBFETCH`, `GXM_FBF_BARRIER` and `GXM_FBF_SPLIT` still control the fallback path.
- The new path is on for every GPU with dualSrcBlend + fragmentStoresAndAtomics + maxFragmentDualSrcAttachments ≥ 1, not only Adreno. Adreno 830 should have all three; confirm from the log.

**Shipping.** The APK needs the `shadertool/out/*.dsb.spv` files. `android/package_apk.sh` already copies `*.spv`, so rebuilding shaders and repackaging is enough. Without them the runtime silently uses the old path, and the stats line shows input-attachment > 0.

**Phone log lines to check (one-time unless noted).**
- `fb-fetch related device extensions: ...` (rasterization_order / dynamic_rendering(_local_read) / tile_image / VK_QCOM_* / blend_operation_advanced / fragment_shader_interlock)
- `framebuffer fetch via dual-source blending: 1 (...)`
- Every ~300 presents: `fb-fetch draws (last ~300 presents): dual-source N, input-attachment M`. Expect M ≈ 0.
- Any `fb-fetch dual-source: fs ... non-affinely` lines. Report these hashes.

**Verification (desktop, NVIDIA, GR_SCALE=3, widescreen, ruins save, 135 s).**
- r12a (DSB on): every fb-fetch draw went dual-source (≈5.8–6k per 300 presents), 0 input-attachment, 0 non-affine flags.
- r12b (`GXM_FBF_DSB=0`): 0 dual-source, ≈5.8k input-attachment.
- Frame rate: average 59.0 fps for r12a vs 59.5 for r12b, both vsync-capped. The extra dips line up with first-use pipeline compiles of the new variants (one 50.7 vs 57.1 dip at the same moment). After that the two runs match (58.3–60 both).
- Image comparison:
  - t100, t120 and t130 differ by a mean of ~0.5 per channel (<1% of pixels above 16), i.e. visually identical.
  - t090 and t110 differ only because of camera and HUD timing (the "Defeat the Nevi!" banner is shown in one run but not the other). The sky, fog and sprites look identical.
- gxm_test: ALL TESTS PASSED. Smoke run: 617 draws, 616 pipelines, 0 failed. build_pc60 rt_gxm rebuilt.
- **Not verified on the phone.**

## Round 13 — NaN/Inf-safe dual-source fb-fetch variants (fb_1209, APK 0.20.0: flower-beam / apple-tree magenta blobs + flickering rainbow rings; build dir build_rings: `sh link.sh <exe>`, `sh run.sh <secs> <label>` with `XS="$(cat xs_veil.txt)"`)

**Reading of the evidence (phone drawlog 2_5244515111229501609.txt + frames).**
- The draw list is identical in every frame of the tree capture (same 23 fb-fetch draws, same targets). No draw appears or disappears with the rings, so the flicker comes from values, not from a draw or RT path.
- Hypothesis (2) of fb20_rings_bubble.md is **not a port bug**. The distortion draw 25ff3f3f (u_bgTex = 0x70c40000, t1=00010000) samples the half-res copy before d0f07a14 rewrites it. That order is the game's own command order on both phone and desktop, so the Vita does the same thing. Not changed.
- The 191843_1 frames show the "Follow the Light" ribbons (fetch shaders 51bad128/02120bd9 family) filled with flat, destination-independent magenta. The flatness is the signature of a non-finite blend term rather than a wrong destination read.
- These rim/fresnel shaders do `inversesqrt` of an fp16 dot product (0 -> Inf, then 0·Inf = NaN) and then clamp with GLSL `min`/`max`. GLSL leaves the NaN result of `min`/`max` undefined: NVIDIA drops it, and Adreno can propagate it. Dual-source blending also turns +Inf into NaN (Y = body(1) − body(0) = Inf − Inf).
- The round-12 probe cannot see either case, because comparisons with NaN are false. A NaN written into 0x70400000 then also passes the d0f07a14 [0,100] clamp (same min/max issue), feeds back into the next frame's distortion and spreads through the bloom atlas. That is the likely source of the rings/halos around the bright apples, which come and go with the frame-dependent NaN pixels.
- This is an inference: desktop NVIDIA never produced a non-finite term (see below), and the phone is the only place it shows.

**Change (shadertool/dsb.py, runtime only selects the file).**
- `<hash>.dsb.spv` is now the safe variant. After the probe, X and Y are sanitised per channel:
  - NaN becomes X=0 / Y=1, which keeps the destination at that pixel.
  - ±Inf becomes ±65504.
  - A sanitised fragment ORs bit 1 (value 2) into its `fbf_bad` slot.
- The probe now ignores channels where body(P) or the prediction is outside the fp16 range. An overflow at the probe point is not evidence of non-affinity.
- The runtime treats only bit 0 as non-affine (fallback). Bit 1 is telemetry and is logged once per shader: `fb-fetch dual-source: fs X produced a NaN/Inf blend term (sanitised, round 13)`.
- The exact round-12 variant is still generated as `<hash>.dsb0.spv` (byte-identical to the old .dsb.spv for 327/327).
- Count: 327/327 fb-fetch shaders regenerated, 654 .spv files. `android/package_apk.sh` already copies `*.spv`. Files changed: shadertool/dsb.py, runtime/gxm/gxm_gxp.cpp (variant choice + log), gxm_internal.h (Program::dsb_nf), gxm_vk_draw.cpp (bit test at the dsb decision; debug `GXM_DUMP_TARGETS` HDR dumps now log nan/inf/neg counts).

**Toggles.**
- `GXM_FBF_DSB_SAFE=0` loads `.dsb0.spv`, which is exact round 12. Read at shader load.
- `GXM_FBF_DSB=0` is the round-11 input-attachment path, as before.
- Log at boot: `fb-fetch dual-source variants: NaN-safe (round 13)`.

**Tried and NOT enabled.** NaN-ignoring `min`/`max` inside the body (IEEE minNum, `NANSAFE_MINMAX` in dsb.py). On desktop it made rim shaders 259ca922, a2bd79f5 and 91008fb0 trip the non-affine probe (→ input-attachment fallback, i.e. veiling risk on Adreno). The clamp then returns 1 instead of NVIDIA's value at the rsq(0) pixels. The resulting large terms lose precision in Y = body(1) − body(0), so the probe misfires; the probe-range guard alone did not stop it. So it changes those shaders. It is left off; the end-of-shader sanitising covers the same NaN without changing finite results.

**Desktop evidence (RTX 3060, path B, 60 fps gen60s2 libs from build_bars, ruins save, veil script to the first Nevi fight, 195 s).**
- v4 (default safe): 0 non-affine flags, 0 NaN/Inf telemetry lines, input-attachment 0 in every 300-present window, 59.4 fps.
- v2 (`GXM_FBF_DSB_SAFE=0`): the same.
- Frame t110 differs by mean 0.53/255 (1.2 % of pixels > 16), the same as run-to-run noise. Later frames diverge by gameplay timing.
- gxm_test: ALL TESTS PASSED; `--smoke` 617 draws / 616 pipelines / 0 failed with the new .spv.

**Not verified.**
- The phone, and the tree/flower scenes themselves. The ruins save starts before the first Nevi fight; the "strange aura" tree and the flower-light ribbons are further in and not reachable by script.
- The fix only covers NaN/Inf produced by fb-fetch (effect) shaders. NaN from non-fetch draws or from the d0f07a14 clamp itself is not touched.

**Phone check.**
- Revisit the tree + flower beam at 120 fps. Grep the log for `NaN/Inf blend term` (expected: 51bad128 / 02120bd9 / 259ca922-class rim shaders) and `non-affinely` (expected: none).
- If the rings/blobs persist with 0 such lines, the NaN does not come from fetch shaders. A/B with `GXM_FBF_DSB_SAFE=0` and `GXM_FBF_DSB=0` then.
