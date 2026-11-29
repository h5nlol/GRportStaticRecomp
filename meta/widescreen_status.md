# Widescreen (S25+ 19.5:9) - status

Setting: `GR_WIDESCREEN=1` (env / `gr_env.txt` / launcher toggle "Widescreen gameplay", default ON in the launcher, OFF when unset) and optional `GR_ASPECT=2.1667`
(forces the aspect instead of the drawable size; implies on). Only active when the aspect is wider than 1.80, clamped to 2.40. Desktop test: `GR_WINDOW=1950x900`
(new knob in desktop/platform_sdl.c, any WxH). One build supports both modes; gen/ is untouched.

## Verified addresses (against reverse/PCSA00011/eboot.bin.elf)
widescreen_plan.md's addresses and bytes are correct: 0x8115734a/e (movw/movt 0x3fe38e39 = 16/9 camera aspect init in FUN_81157210), 0x81159020/26 (960/544 render_ctx
default), 0x8101a326/32 (-1.7647 refraction constant in FUN_8101a2c8). The 20 GXP VAs of the plan all exist (sizes match) - note the plan's "SHA-256 prefixes" are NOT the runtime
hashes; runtime/shadertool use FNV-1a-64 (file names), constants in gxm_vk_draw.cpp. The guest global 0x8168cce8 holds a pointer to the CameraView struct
(observed at run time: 0x8255eaa8, value 1.7778).

## What was implemented
1. **Projection aspect (runtime, no recompile):** `wide_sync_camera()` (gxm_vk_draw.cpp) overwrites the float behind the guest pointer at 0x8168cce8 at every BeginScene with
   W/H of the widened targets (checked to hold a plausible 1.5..3.0 aspect first). The game never writes it after boot, so projection (Hor+, vertical FOV kept), the CPU frustum
   planes (derived from the inverted ViewProj, FUN_8115b808/FUN_811efb48) and the occlusion test follow: no edge pop-in expected, none seen. Optional recompile-time set for what the
   runtime cannot reach (refraction constant, fixed-aspect builds): `tools/gen_widescreen_patches.py [--aspect X] [--all] -o file.json` (verified against the ELF + Capstone, not applied to gen/).
2. **runtime/gxm:** per-image `sx, sy` (RImg). Widened: 720x408 (display C1 x3, HDR C2, capture C4, depth D1) and 360x204 (half-res C3) -> `vkc_wide_full_w() x ceil(408*scale)` (1768x816 at 2x for 2.1667).
   Guest sizes/strides unchanged. Unchanged: bloom atlas 768x384, shadow 1024x1024, occlusion 256x384, comic mask 960x544. Viewport, region-clip scissor, sub-rect crops (`get_crop`), self-sampling
   hazard rects use per-axis scales; widened colour targets are cleared at scene start (wings never hold stale pixels); present blits with the host image aspect (full screen, no bars);
   writeback is skipped for widened targets.
3. **Draw classification on the display target (per draw, by shader hash):** everything is HUD (16:9 centred, native aspect, scissored to the box) EXCEPT the tone-map composite VS, the
   `i_f4PositionTexcoord` post-process VS, flat-colour (fs 3f03aeec18dc9d27) fades, blended full-screen [-1,1] quads (dim overlays) and any HUD-VS draw that samples a widened render target (pause capture, the dimmed copy of the 3D frame behind Kaiwa dialogue) - those are full width.
   Fragment shaders that use `fragpos` (14 of them: distortion/refraction/UI scissor+mask) get the x offset / anisotropic x correction through push constants `zv.z/zv.w`
   (shadertool/program.py fragpos line changed, those 14 SPIR-V regenerated in shadertool/out; zeros = old behaviour, so older runtimes still work).
4. **Edge anchoring (gameplay HUD only):** when a 3D composite was drawn in the scene (and no pause capture), each HUD draw is classified left/middle/right from its vertex x range
   (pass-through VS: NDC directly; UI VS: through its MVP) and translated rigidly by the wing width (left pieces to the left edge, right pieces to the right edge, centre pieces - reticle - stay).
   Menus, dialogue, comic screens, movies stay centred. `GR_HUD_CENTER=1` disables anchoring. `GXM_WIDE_TRACE=1` logs the classification.
5. **Touch:** `gxm_present_rect()` tells platform_android.cpp where the image sits in the window (replaces the hard-coded 960x544 letterbox, which mapped a full-screen image wrongly: the reported
   misalignment); `gxm_hud_fraction()` makes runtime/input remap front-touch X into the centred 16:9 UI on UI screens (1.0 = whole image on 3D screens, decided from the last displayed frame).
6. Android: launcher toggle writes `GR_WIDESCREEN=0/1` to gr_settings.txt.

## Known limitations
- World-to-screen markers: fixed, see section 7 (guest patch of FUN_8115751c + wing rendering). Not yet seen on screen: the Continue save starts in the scripted prologue (alley chase, Kat blocked at the pipes), a waypoint/lock-on marker was never visible there; verified numerically (unicorn) and by the wing-path pixel-equality test instead. Markers that lie inside the 16:9 box are not distinguishable from other HUD pieces by the runtime, so a marker whose centre is beyond +-0.35 of the box is still moved by the edge anchoring (only markers leaving the box are exempt).
- Refraction material constant still 16:9-based (optional patch set above).
- Edge-anchored HUD pieces classified from vertex data; skinned UI draws stay centred.
- Desktop mouse/touch (platform_sdl) not remapped.
- Gameplay (>320 s) could not be reached on this gen snapshot: the intermittent Havok hang (GraviteMain waits hkSem) hit at ~250 s in the verification run (other agent's fix).

## Verification (desktop, GR_WINDOW=1950x900, 1768x816 target)
Frames in build_wide/shots* : intro apple scene full width, cutscene movie 16:9 centred with black wings, Kaiwa dialogue (comic panels + speech box) centred native aspect over the wide 3D scene.
Build: `build_wide/` (gen snapshot gen_wide/ = copy of gen/); after runtime edits: `ninja runtime/gxm/librt_gxm.a runtime/input/librt_input.a` then `sh build_wide/relink.sh`. NEVER wrap ninja in `timeout`
(a killed ninja corrupts its log and the 30+ min gen build restarts). Run: `sh build_wide/run.sh <secs>` with GR_WIDESCREEN=1 GR_WINDOW=1950x900 GR_INPUT_SCRIPT="$(cat build_wide/script2.txt)".

Final desktop checks (shots8): Kaiwa dialogue dim covers the full width, panels/text native aspect centred; free-roam alley full width (shots6), hint bar full width. Touch/anchoring changes are not verified on a device (Android code not compiled here).

## 7. World-to-screen markers (waypoint / lock-on / target arrows)
Cause: all of them project with `FUN_8115751c(cam)` (the only users: FUN_81111a98 NaviPointMarker/target navi (screen size from globals 0x814c4df0/4), FUN_810593c2, FUN_811992aa, FUN_8118d702 (called only from the lock-on
selection FUN_8105637c via FUN_8118d844, `ndc*0.5+0.5)*960` - it draws nothing, it is the lock-on distance metric), FUN_81195ce6, FUN_81403a70/bf8 (hit tests), FUN_811b8688 (Havok debug)). The builder reads the camera aspect
`[*0x8168cce8]` that the runtime widens, so the 960x544 HUD positions came out as ndc/(A/(16/9)) of the way to the box edge while the HUD is a centred 16:9 box. 3D drawing / culling use other builders (FUN_8115752a ...).
- **Guest patch (recompile, one build for both modes, no runtime value):** `tools/gen_marker_patches.py -o meta/patches_widescreen_markers.json`: FUN_8115751c (14 bytes at 0x8115751c, ELF-verified + Capstone) becomes
  `ldr r0,[r0,#4]; vldr s0,[pc,#4]; b FUN_81157168; .word 0x3fe38e39` i.e. it always builds the ViewProj with the game's own boot aspect 16/9 instead of `[cam]`. Result: a world point at widened ndc n lands at n*A/(16/9) in box
  coordinates (exactly where the centred HUD must draw it), beyond [0,960] for targets in the wings; bit-identical to stock in 16:9. recomp/main.py `--patches` is now repeatable. Regenerated: `gen/` =
  `python recomp/main.py --patches meta/patches_widescreen_markers.json --stage 1`, `gen60s2/` = `python recomp/main.py --patches meta/patches_60fps.json --patches meta/patches_widescreen_markers.json --stage 2 --out gen60s2`
  (only gen_002.c changed in both, plus recomp_stats.json / gen/patch_sites.txt; gen_000/001/003..010, func_table, funcs.h, data_patches identical; the GSPIN changes and the 60 fps patches are untouched).
  (The first attempt, scaling FUN_8118d702's x by A/(16/9) with a runtime-read aspect, was dropped: it only covers the lock-on metric.)
- **Numerical verification (unicorn, `FUN_81157210` camera init + original vs patched `FUN_8118d702` on 36 world points, A = 16/9, 2.1667, 2.4):** patched output == original at A=16/9 bit-exactly for every A; so with A=2.1667 the
  marker x equals 480+(x_orig(A)-480)*A*9/16 (error 4e-5 px).
- **Wing rendering (runtime/gxm, draw_xmap + vk_draw_impl):** in gameplay (3D composite seen, no pause capture) a measurable HUD piece (VS_UI or VS_PASS2D, width <= 1.2 ndc) that leaves the box (xmin < -1.03 or xmax > 1.03) is a
  world marker: never edge-anchored, and drawn with a full-width viewport / unclipped scissor with its clip x pre-scaled by (box width / target width) (VS_PASS2D: i_f3Position.x in the ring copy of the vertex stream; VS_UI: row 0 of the
  MVP in a private (never cached) UB copy), so box-ndc +-1 still lands on the box edges but nothing is cut at the box edge. `GR_HUD_NOWING=1` disables it, `GXM_WIDE_TRACE` logs "wide marker (wings)".
  Test hook `GR_HUD_WINGTEST=1` routes every measurable piece through that path: the gameplay subtitle (VS_UI) is pixel-identical (0 mismatching text pixels, 3 frames) to the plain centred path (`GR_HUD_CENTER=1`). The VS_PASS2D branch has no such frame yet.

## 8. Aspect selection, stable HUD anchoring, camera-projected HUD (wave 7)
Build/test dir: `build_hud/` (`sh build_hud/link.sh` relinks from build_hud/gxm + copied objects; `sh build_hud/run.sh <secs> <label>` continues from build/data/save; env GR_WIDESCREEN=1 GR_ASPECT=... GR_WINDOW=WxH GR_AUTOTOUCH="38-42/1.0:0.19,0.72").
- **Aspect setting** (`GR_ASPECT`, launcher "Aspect ratio": Native / 16:9 / 21:9 / 4:3 / Custom, stored in gr_settings.txt as GR_WIDESCREEN=1 + GR_ASPECT=<w/h or w:h>, none for Native; legacy "widescreen" toggle false migrates to 16:9).
  Native = drawable aspect, never narrower than 16:9. 1.74..1.80 = stock 16:9 (pillarbox/letterbox by the present blit). 1.80..3.0 = existing wide path (cap raised 2.4 -> 3.0). 1.0..1.74 and explicitly forced (4:3) = **narrow mode**:
  3D targets are narrowed to W = H*A (1088x816 at 2x for 4:3), camera aspect synced to it (vertical FOV kept, Hor-), the 16:9 HUD/menus/movies are scaled uniformly by W/(720*scale) and centred vertically (bars of plain 3D above/below the HUD band;
  `draw_xmap` returns ysc/yoff, viewport/scissor/region-clip use them). Desktop-verified 1.3333, 1.7778, 2.1667, 2.4 (menu, intro movie, alley gameplay frames in build_hud/shots_*).
- **fragpos y**: PC grew to 112 bytes (`yv`: y offset, y scale correction); the 14 fragpos shaders declare/use it (shadertool/program.py, regenerated, other 603 SPIR-V byte-identical). shadertool/out must ship with this runtime (old runtimes with the new shaders read garbage yv; MAX_PUSH 112).
- **Touch**: gxm_present_rect already follows the image rect; `gxm_hud_fraction()` is 1 in narrow mode and new `gxm_hud_fraction_y()` (UI band height fraction) is applied to front-touch y in runtime/input/input.c on UI screens.
- **Stable anchoring (HP bar jump, feedback 6 item 5)**: unmeasurable HUD draws no longer inherit the class of the previous draw only. Every HUD draw has a key (VS, FS, first texture addr/size, index count); measured draws store their class (hysteresis: stay on the remembered side until |centre| < 0.2),
  unmeasured draws use the remembered class of their key and fall back to the neighbour rule only on first sight (then remembered). So a quest prompt / answer bubbles drawn around the gauge can no longer flip it to the centre. NOT reproducible on this save (the Continue save never leaves the prologue: no gameplay HUD draws at all),
  so verified only to build/run without change for existing screens; `GXM_WIDE_TRACE=<s>` logs "unmeasured -> remembered/inherit".
- **Float reticle (item 4)**: the reticle draw could not be found on screen (prologue has no float/HUD). Hypothesis implemented: HUD-pass 3D-projected pieces (VS_UI / VS_UI_SKIN with a perspective MVP whose x/y row-length ratio equals 1/camera-aspect, i.e. built with the widened camera, not the 16/9 marker projection)
  are compressed horizontally by the 16:9 box mapping (tall ellipse); `camera_projected_ui()` now sends them through the full-width 3D mapping (round again). Logged as "wide perspective ui: ... row ratio" with `GXM_WIDE_TRACE`.
  If the reticle is something else, capture it on a real gameplay save: `GXM_WIDE_DUMP=<log seconds>` lists every draw on widened/display targets for 0.2 s (vs/fs/index count/extent/tex/class).
- Known limits in narrow mode: world markers (waypoint/lock-on) are pulled toward the screen centre by A/(16/9) (no wing logic: the guest patch projects them with 16/9), edge anchoring off (HUD fills the width), no vertical anchoring (HUD band is centred).

## 9. HUD cluster anchoring v2 (wave 8, feedback 7: HP bar vs gravity gauge misaligned)
Test dir `build_hud2/` (`sh build_hud2/link.sh grport.exe`, `sh build_hud2/run.sh <secs> <label>`; src snapshot of the gxm sources used: build_hud2/src_snapshot).
- **Reproduction status**: the "real gameplay save" in meta/tester/port_save(.zip) is EMPTY (data0000.bin / data0020.bin are 0 bytes, also in the zip); the Vita3K-format folder holds the same 17842-byte prologue save as build/data/save. Continue therefore still only reaches the apple / the prologue alley (no HUD, no HP bar, no gauge, no float), so the
  top-left cluster could not be captured on desktop. Analysis is from the tester's recordings (meta/tester/popin2.mp4, ui_questcircle.mp4 frames): in the widescreen build the gauge ring (and the No/Yes bubbles) are on the left/right screen edge, but the green HP bar sits where the centred 16:9 layout puts it
  (offset by exactly the left margin from where it belongs, next to the ring) = the bar draws got class 0 while the ring got -1. The bar is not a measurable draw (not VS_UI / VS_PASS2D), so it took the class of the preceding draw (or 0 when it came first / after a centred widget) and, because 0 was never remembered, the result depended on draw order each frame.
- **Changes (runtime/gxm/gxm_vk_draw.cpp, draw_xmap / quad_extent / anchor_class)**:
  1. `quad_extent` now also measures `VS_UI_SKIN` (b7be69ad6e4de3c0, skinned gauge/HP-bar fills; MVP only, bones ignored = widget-level position) and `VS_PRIM` (79b3e2da7bfaadb3, `u_mvp` + `i_position`). Skin/prim estimates are only trusted when they say left/right (a centred estimate falls through to the neighbour rule); they never take the wing/marker path or the full-screen-quad rule.
  2. Region rule in 16:9 NDC: left if the draw's x-range lies entirely in the left third (x1 <= -0.333) or its centre < -0.35, mirrored for the right, wider than 1.2 or straddling = centre. (Old rule: centre only.)
  3. Unmeasured draws: the class of a key (VS, FS, first texture, index count) is now always remembered (also class 0); first sight uses the previous measured draw if <6 draws back; a first-sight draw with no earlier neighbour (start of the frame) is queued and takes the class of the first measured edge draw after it; a remembered centre is replaced by an edge class only after 3 consecutive frames of neighbour evidence; measured keys keep the hysteresis.
  Not verified on a real HUD (see above): next tester log with `GXM_WIDE_TRACE=<s>` ("wide anchor: ... unmeasured -> remembered / first sight", "wide anchor: x=[..] -> k") and a frame of the cluster would settle it; if the bar is still off, send the `wide anchor` lines.
- **Update (Vita3K sample save)**: with the newer librt_core (build_render2, reads sce_sys/sdslot.dat) the Vita3K-format sample save (meta/tester/vita3k_fmt/...) loads via Continue: cutscene (cat + Kat comic dialogue) then free roam in the Hekseville streets from ~120 s with a scripted CROSS/tap skip (build_hud2/script_e.txt, script_g.txt: forward stick + periodic R1/CROSS), frames in build_hud2/shots_f / shots_g. This episode start has NO HP bar / gravity gauge yet (no ring ever drawn), only the subtitle bar and the
  navi marker (arrow + ring + distance text, drawn with VS_UI_SKIN = skinned HUD). So the ring/HP-bar cluster itself is still unreproduced; confirmed instead that skinned HUD draws exist in gameplay and now get a measured class (marker in the wings anchors right when it sits in the right third; trace shows "unmeasured -> remembered -1/0/1" for the skin key while a marker drifts; world markers inside the box between 0.33 and 0.9 are still shifted by the anchor like before - known limitation of section 8).
  Float (R1) / quest circle not reached in these runs. 16:9 mode untouched (all new code is behind the wide-target path; reticle path `camera_projected_ui` unchanged).

## 10. Comic / Kaiwa screens as one 16:9 block (feedback s25_9 item 4, s25_8 item 2) - build_comic/
Code only (runtime/gxm/gxm_vk_draw.cpp, wide_* area); built to `build_comic/grport.exe` (`sh build_comic/link.sh [out]`), NOT run (the human owned the only instance). The tester clip fb_1129/...020202 shows only the pop-in/free-flight (no comic frames), so the diagnosis is from the code paths, not from a reproduced frame.
- **Cause (analysis)**: `draw_xmap` classifies every HUD draw individually. Comic panels / Kaiwa dialogue are drawn in a display scene that ALSO contains the live 3D composite (tone map seen) and, unless the dimmed 3D copy was already blitted (`cap_seen`, set mid-frame), `game` was true. So panel pieces went through the gameplay-only logic: (a) edge anchoring by measured x extent (panel/bubble pieces in the outer thirds were translated to the screen edges, their outline pieces - unmeasured or centred - stayed in the box: pieces end up outside their outlines/stretched apart), (b) the "wing marker" rule (comic pieces deliberately run past +-1.03 -> drawn unclipped full-width), (c) `camera_projected_ui`. The classes depend on vertex extents and draw order within the frame and on `cap_seen` flipping mid-frame -> frame-to-frame flips = the shaking. 16:9 never hits this because the anchoring offset is 0 there.
- **Change**: new frame-spanning "UI screen" latch: `wide_ui_screen()` is true for 0.35 s (log clock) after (1) a scene rendered into the ComicDemo mask target (C5, 960x544 at 0x71400000, created in begin_scene) or (2) a captured widened frame was blitted (pause/Kaiwa dim copy, `g_cap_t`). While latched, `game` (edge anchoring, wing markers, camera-projected UI) is off for the whole display scene, so every HUD piece is mapped identically (centred 16:9 box at hud_scale, no per-draw class), the tone-map / flat fades / full-screen blended dim quads / widened-capture blits stay full width. `g_wide_ui_full` (touch mapping) follows the same rule. Applies to every aspect (wide, narrow already had no anchoring) and every GR_SCALE (nothing depends on scale).
- **Not covered / to check on the next human run**: a comic panel that samples a widened render target in a small (non full-screen) quad would still be mapped full width (stretched) - not seen in code, would need UV cropping. If comics still misbehave, restart with `GXM_WIDE_TRACE=<s>` (logs per-draw classes) and `GXM_WIDE_DUMP=<s>` (draw list incl. vs/fs/extent/hud/wing, 0.2 s) at the time a comic is on screen, and send the frame: look for `wide marker (wings)`, `wide anchor` or `wide big quad` lines during the comic.
