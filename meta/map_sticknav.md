# Map Screen Stick Navigation Design (Read-Only)

## Recommendation: **(a) Host Synthetic Front Touch in `runtime/input/input.c`**
Approach **(a)** is strongly preferred. There is **no** existing Vita D-pad/stick cursor or page-switch path in `MapMenu` or `SelectMenu` to hook via a tiny patch **(b)**: writing **(b)** would require authoring a new Thumb-2 cursor/list/carousel state machine in a code cave, whereas **(a)** reuses `input.c`'s guest-memory polling (`rt_r32`/`rt_u2f`) + post-`build_touches` panel injection (`g_fatal_touch_*` pattern).

## Vita Decomp Findings (`meta/decomp/`)
- **No marker/page pad path exists**: `MapMenu::update` (`FUN_8114203a`, `decomp_004.c:54193-54992`) only polls touch (`FUN_8113d594` at `54477`), `FUN_8110b1ea` corner pills (`54478`), and `FUN_8113ee90` (`54511`); it never reads `FUN_81003d32` or sticks. `SelectMenu` (`FUN_813bb814`, `decomp_016.c:10802-11258`) likewise switches sub-menus/pages only via touch carousel `param_1+0xd8` (`FUN_813bc584`/`FUN_813bc5ec` `11324-11359` -> `FUN_81105298` `11201`).
- **Corner pills only (`FUN_8110b204`)**: `MapMenu+0x264` (`icon_onoff`, `cng_lw`, `l_navi`, `l_home`; `decomp_004.c:53963-54023`) checks `btn+0xa0` hardware button bits (`5526-5562`); map markers are separate nodes (`0xe0` B-list at `+0x22c`) with touch-only hit-testing.
- **Lua `'map'` bindings**: Expose only `isDownOK`/`isDownCancel` (`FUN_81147bc8`, `58141-58151`), `selectSetup`/`View`/`Cancel` (`17491`), and `mnavi*`/`navi*` (`12585`, `12803`)—no cursor API.
- **Touch selection path (`FUN_8113ee90`, `decomp_004.c:51985-53275`)**:
  1. `FUN_8113d594` (`50247-50371`) maps front touch `(0..1919, 0..1087)` via `FUN_81153734`/`FUN_8115375c` (`decomp_005.c:7416-7441`) into `(+ndc_x, -ndc_y)` at `MapMenu+0x390`.
  2. `FUN_8113ee90` scales `+0x390` by `(960, 544)` (`52201, 52225`) and walks `*(MapMenu+0x22c)` skipping types `8, 9, 10` (`52784`). Hit occurs when `|(marker+0x50)*scale + off + (0,-16) - touch_px|^2 < 3600` (`60 px` radius, `52787-52794`).
  3. Hold sets `marker+0x38 |= 0x10` (highlight + reticle `FUN_811050f4`); release triggers `MapMenu+0x104 = 9` (`52903, 53119`) -> after 9 frames calls `FUN_8110cab8(marker[+0x34], warp)` + `"sys_map_click"` (`52358-52379`). Multi-hits enter ring-menu (`+0xf8 = 1->2`, `+0x230` list, `52412-52535`).

## Runtime Touch Injection (`runtime/input/input.c`, `edge_remap.h`)
- `build_touches` (`input.c:481-486`) un-scales widescreen/narrow aspect (`gxm_hud_fraction`/`_y`) and runs `edge_touch_remap()` (`edge_remap.h:9-24`) before scaling to `1920x1088` (`PANEL_W_C`/`PANEL_H_C`, `239-240`).
- `sceTouchPeek_` (`input.c:506-513`) injects `g_fatal_touch_x/y` (`vid = 0x7f`) **after** `build_touches`. Injecting here bypasses aspect/pill remapping and targets exact guest `0..1919 x 0..1087` coords.

## Data Needed: Guest Memory vs GXM Draws
- **Use guest memory (`DAT_81528074`), not GXM draws**: GXM `MapIcon*` quads lack marker IDs, visibility flags, cluster state, and type filtering (`kitten`/`navi`/`bg` draw identically). Guest RAM gives exact hit-test state:
  - `0x81528074` (`DAT_81528074`): `MapMenu*` (`NULL` if closed). Active interactive map: `+0xf4 == 1 && +0x100 == 0` (`uint32`/`uint8`).
  - `map+0x120` (`float[2]` center), `map+0x12c` (`float` zoom), `map+0xf8` (`uint32` ring-menu: `0/3` normal, `2` open), `map+0x178` (`uint32` area `0..6`), `map+0x17c` (`uint32` zoom-level `0/3` global, `1/2` local).
  - `*(map+0x22c)` sentinel (`node+0x08` next): visible/clickable markers when `(node+0x38 & 0x20)` and `node+0x3c` not in `{8,9,10}` (`decomp_004.c:55873`, `52784`). Screen target is `node+0x50` (`float[2]`), mapped to panel `(px, py)` via `FUN_8113e5f6`/`DAT_81689630..DAT_81689970` (`51372-51387`, `56970-57183`) + `(0,-16)` hit-center offset (`52788`).
  - For `SelectMenu` hub page swipes: `FUN_813bb814` (`0x8150e0dc` obj, touch carousel `+0xd8` active when `+0x114 == 0`, `decomp_016.c:11327`).

## Minimal Implementation Plan (`runtime/input/input.c` only)
1. **Map/SelectMenu state helper** (like `yn_cross_filter`/`apple_r2_filter`, `input.c:209-340`): in `sceCtrlReadBufferPositive_`, read `map = rt_r32(c, 0x81528074u)`. Active when `map >= 0x81000000u && rt_r32(c, map+0xf4)==1 && rt_r8(c, map+0x100)==0`.
2. **Collect & sort active markers**: walk `*(map+0x22c)` (capped e.g. 64 nodes; use `*(map+0x230)` when `+0xf8 == 2`), filter `(flags & 0x20) && (type < 8 || type > 10)`, project `node+0x50` -> `(px, py)` clamped to `[40..1880, 40..1048]` (or skip off-screen / nudge `map+0x120` center if needed), sort deterministically (left-to-right / top-to-bottom or `node+0x48` order).
3. **Right stick -> marker cursor + tap**: deadzone `|rx-128|>48` or `|ry-128|>48` with edge/repeat timer steps `idx = (idx ± 1) % count`. On step, arm `map_touch_hold` at `(px, py)` (holding `vid=0x7f` down highlights `marker+0x38 |= 0x10` without opening popup immediately; pulsing release->down on Cross or short tap triggers `map_click`). Guard with `g_fatal_touch_frames == 0`.
4. **Left stick -> pages/sub-menus**: edge/repeat on `lx/ly`:
   - Inside `MapMenu`: L/R cycles Global<->Local (`cng_lw` pill or `map+0x178` district sub-views), U/D cycles `SelectMenu` pages / closes popup; or inject horizontal swipe frames at mid-screen on `SelectMenu` hub (`param_1+0xd8`) to turn pages cleanly.
5. **Suppress pass-through & test**: zero `rx, ry` (and `lx, ly` when consumed) in `put_ctrl` while `map` nav is active; verify `g_tp[0].sampling` guard (`input.c:506`) and real touch priority (`n < 6`).

## Implemented
`runtime/input/input.c` (`mapnav_filter`, called from `put_ctrl`; hold/swipe injected in `touch_data` after `build_touches`, vid 0x7e). Toggle `GR_MAP_STICKNAV` (default 1), diagnostics `GR_MAP_DEBUG=1` (1 Hz log of detection state, visible markers and raw list nodes). Gameplay stick path untouched; the sticks are only read, and the right stick is zeroed only while the map is interactive.
- Active when `*0x81528074` = MapMenu with `+0xf4 == 1`, `+0x100 == 0`, `+0xf8 != 2` (ring menu open: no marker nav).
- Markers: list `*(map+0x22c)` (sentinel, nodes via `+8`), kept when `(+0x38 & 0x20)` and type `+0x3c` not 8/9/10 and on screen. Panel pos = `((x+1)/2*1919, (y+1)/2*1087)` with `(x,y) = node+0x50/0x54` and the hit-centre offset `-16/544` on y (ASSUMPTION: node+0x50 is in the same NDC space as MapMenu+0x390; not yet verified on screen).
- Right stick: edge flick > 0.6, repeat 0.35 s (first repeat 0.45 s). First flick selects the marker nearest screen centre; later flicks pick the nearest marker in a +-50 degree cone (fallback: any marker in that half plane). A synthetic touch is HELD on it (lifted 3 frames when moving, so the game sees a fresh press, not a map drag) -> game sets `marker+0x38 |= 0x10` (reticle). Cross lifts the touch = exactly the game's tap-release -> `+0x104 = 9` -> warp/select path (Cross masked while holding). Circle slides the touch to the empty spot farthest from all markers and lifts, so nothing is selected.
- Left stick left/right: only while the SelectMenu static object (0x81686798, `+9 != 0`, `+0x114 == 0`) is shown and the map is NOT interactive: 10-frame horizontal swipe across mid-screen (stick right = drag left = next page). Not done over the interactive map (a drag there pans it). Cng_lw/Global-Local pill is not driven.
- Verified on desktop (build_pc60, ruins save): START then SELECT opens the map; detection logged `f4=1 open=1`, `selmenu` stays 0 there. NOT verified: marker walking / highlight / select / page swipe, because the ruins map has zero markers (empty list, sentinel only) and the fb_1129 save stalls at its opening dialogue (taps do not advance it, no ctrl polling). The SelectMenu address/fields (0x81686798 +9/+0x114) are unverified guesses from the decomp; check with GR_MAP_DEBUG=1 on the hub screen. See meta/human_test_request.md.

## fb20 fix
Cause: (1) mapnav_collect treated node+0x50/0x54 as NDC; they are WORLD coords. Correct projection (FUN_8113e5f6/FUN_8113ee90): ndc = (world - map+0x120) * map+0x12c / (DAT_81689950,54); screen px(960x544) = (480+480*ndc_x, 272-272*ndc_y-16), clipped to the map viewport map+0x168..0x174 -> 0 markers before. (2) Hub tab taps went to guessed header coords (280/600/920,90): the hub tabs are the LEFT sidebar buttons. (3) Setup.lua 90-frame subtitlemovie skip lock (Japan Studio logo).
Fix (menu context only, sticks only read; gameplay stick/float/turn untouched):
- input.c mapnav_collect: world->screen projection above. mapnav_filter: hub tab taps at panel (80,380)/(80,592)/(80,792) (map / missions / power-up, measured on a 1440x816 dump); hub_tab forced 0 while the interactive map is open; no tab tap while the active tab id is unknown (mid-transition) to stop double-steps.
- fios.c: /World/Title/Setup.lua +0xc22 90.0 -> -1.0 (size 4677 guarded) so Movie:view skip works from frame 0; ComicDemo OnCancel 2.0 -> 1.0 patches kept. GR_BOOT_SKIP=0 disables.
Evidence (desktop build_mapnav/grport.exe, data_city = fb_1129 save, GR_MAP_DEBUG=1, logs build_mapnav/fb20{b,c,d}.err, frames meta/shots/frame_t0{68,75,76,78,82}.0s.png):
- SELECT -> hub, map open: "8 visible markers" (types 0/3/4/5, panel coords match the drawn icons).
- Right stick: flicks walk 7 -> 3 -> 1 -> 4 (left) and up to marker 0; marker flags 0x262 -> 0x272 (highlight 0x10), the top marker glows in t068. Cross -> "release (select marker)", map closed.
- Left stick: tab ids from the hub scene go 0 -> 1 -> 2 -> 0 ... (act= logged), t076 shows the page transition; repeat every 0.8 s while held.
- Boot: START at 11.4 s latched on the warning card, "boot skip: released (boot sequence over)" at 12.2 s; warning_a/title_sce2 and Setup.lua patched (log "boot skip fix"). Save-boot path plays no mp4 on this save; the Japan Studio mp4 path (new game / no save) relies on the Setup.lua patch and was NOT exercised on desktop.
- grport120 libs (rt_core, rt_input) from build120 compile; the exe was not relinked there.
Not verified: Cross on a marker actually warping (map closed, destination unknown), tab taps on the Missions/Power-up pages having the same sidebar position (assumed).
