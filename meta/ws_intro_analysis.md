# Widescreen Intro / Overlay / Dialogue Analysis (APK 0.17.1)

Read-only code analysis of `runtime/gxm/gxm_vk_draw.cpp` against `meta/feedback_s25_16.md` (items 1, 2, 4, 10), `meta/tester/fb_1202b/shot_31.webp`, `meta/tester/fb_1202b/game.log`, `meta/tester/fb_1201/tutorial_card.webp`, and `build_ws7/out_{a1,a2,c1,d1}.txt`. Comic cutscene layout (`GR_HUD_COMIC_STRICT`) is untouched.

---

## Shared State Needed (Items 1, 2, 10)

Currently `S.tm_seen` / `S.cap_seen` reset on every `vk_begin_scene_impl()` (`gxm_vk_draw.cpp:523`), and `dlg_frame_track()` (`gxm_vk_draw.cpp:1233-1234`) only persists `g_dlg_capbg` across multi-scene display frames (ignoring `VS_TONEMAP`). Extend it by one bool (`g_dlg_tmbg`) so all scenes writing to the same display backbuffer know whether the frame has a full-width background:

```cpp
// gxm_vk_draw.cpp:1233-1234
static uint32_t g_dlg_disp = 0; static bool g_dlg_capbg = false, g_dlg_tmbg = false, g_dlg_pill_now = false, g_dlg_pill_prev = false; static float g_dlg_pill[4] = { 0, 0, 0, 0 };
static void dlg_frame_track() { if (S.cd.data != g_dlg_disp) { g_dlg_disp = S.cd.data; g_dlg_capbg = false; g_dlg_tmbg = false; g_dlg_pill_prev = g_dlg_pill_now; g_dlg_pill_now = false; } }

// gxm_vk_draw.cpp:1269 (in is_hud_draw)
if (vprog->hash == VS_TONEMAP) { S.tm_seen = true; g_dlg_tmbg = true; return false; }
```

`const bool wide_bg = g_dlg_tmbg || g_dlg_capbg;` is **strictly `false`** on ComicDemo cutscenes (no `VS_TONEMAP`, no `C4` capture; pure black wings) and on static 960×544 menus (`out_c1.txt:3766-3768`), and **`true`** across every scene of a live-3D or `C4`-capture display frame.

---

## Item 1: Japan Studio Logo Screen (`shot_31.webp`) — Wings Show 3D Sky & Don't Fade

### Cause
1. **Asset & geometry**: `game.log:994, 1200` shows the Japan Studio logo is `/arc0/lua//Game/ComicDemo/title_sce2.lua` + `/arc0/gcd/title_sce2.gcd`, drawn over the live 3D opening sky (`S.tm_seen == true`). Measuring `shot_31.webp` (`2000×923`; 16:9 box is `x ∈ [186, 1814]`) gives the tilted black backdrop at:
   - `y=10`: `x = [83, 1902]` (`w = 1819 px`)
   - `y=461`: `x = [61, 1871]` (`w = 1810 px`, tilt `~2.7°`)
   - `y=913`: `x = [40, 1836]` (`w = 1796 px`)
2. **Why it crosses `[186, 1814]` yet stops short of `[0, 2000]`**:
   - Any centred HUD draw (`xm.hud && !wing && xm.off == hud_off()`) is hardware-scissored strictly to `[186, 1814]` (`gxm_vk_draw.cpp:1619`). Because black pixels reach `x = 40` and `x = 1902`, the quad was mapped full-width `{0.0f, S.sx, false}`, giving a clip-space width of `1810 / 2000 × 2.0 = 1.810` NDC (`< 1.95`).
   - That matches a 16:9-overscanned gyro backdrop (`±1.11` NDC in 16:9) projected by a perspective MVP using the widened `*0x8168cce8` camera aspect (`2.1667`, `wide_sync_camera()` at `gxm_vk_draw.cpp:393-402`): `±1.11 × (720/408) / 2.1667 = ±0.905` NDC (`1810 px`). Because `title_sce2` has no `C5` mask (`wide_ui_screen() == false`, `S.tm_seen == true` -> `game == true`), **`camera_projected_ui()` (`gxm_vk_draw.cpp:1355-1366, 1372`)** returns `{0.0f, S.sx, false}` *before* `quad_extent()` / `fullscr`, leaving the outer ~40–164 px of 3D sky exposed.
3. **Why full-screen 2D fades also miss the wings**:
   - In `draw_xmap()` (`gxm_vk_draw.cpp:1393`), non-`FS_SOLID` full-screen blended fades (`VS_PASS2D + fs=a9eb84b773366c98`, untextured `[-1,1]×[-1,1]`, `count=4`, `blend=1` — directly observed failing with `off=164, hud=1` in `build_ws7/out_c1.txt:3795`) require per-scene `(S.tm_seen || S.cap_seen)`. In any follow-up `C1` scene (`S = Scene()` at `gxm_vk_draw.cpp:523`), both flags are `false`, so the fade only darkens `[186, 1814]`.

### Smallest Fix (`gxm_vk_draw.cpp:1372, 1393, 1498-1508, 1580-1589`)
1. **Stretch full-height camera-projected untextured/solid backdrop quads** back by `S.sx / S.scale` via the existing `wing_mvp` row-0 MVP scale path (which already pre-scales clip X in a private uncached UB copy at line 1586):
   ```cpp
   // gxm_vk_draw.cpp:1372 (replace single return)
   if (game && camera_projected_ui(c, vprog)) {
       float bx0, bx1, by0, by1;
       const bool no_tex = !fp_on || !(fprog->tex_used) || fprog->hash == FS_SOLID;
       if (no_tex && count <= 6 && quad_extent(c, vp, vprog, idxfmt, index_data, count, &bx0, &bx1, &by0, &by1) &&
           by1 - by0 >= 1.95f && bx1 - bx0 >= 1.90f * (S.scale / S.sx))
           return { 0.0f, S.sx, false, true, S.sx / S.scale };   /* 16:9 backdrop shrunk by wide camera -> stretch clip X back to full width */
       return { 0.0f, S.sx, false };
   }
   ```
   And at `gxm_vk_draw.cpp:1498-1502`, let `wing` also activate when `!xm.hud && xm.wing` (no `hud_off` centering check needed, viewport is already full-width):
   ```cpp
   // gxm_vk_draw.cpp:1499
   if (xm.wing) {
       if (!xm.hud) wing = true;
       else { /* existing marker viewport check */ }
   }
   ```
   *(For `title_sce2`'s black card, `±0.905 × 1.2278 = ±1.111` -> fills 100% of `[0, 2000]` even while tilted by gyro, and fades cleanly with the centre.)*
2. **Use `wide_bg` at line 1393** (see Item 2) so follow-up-scene 2D fades (`VS_PASS2D + fs=a9eb84b773366c98`) also span full width.

- **Must NOT affect**:
  - ComicDemo cutscenes: `game == false` (`wide_bg == false`), never hits line 1372 or 1393.
  - Gameplay 3D-projected reticles / world rings (`camera_projected_ui`): textured and `by1 - by0 < 1.95f` -> still take unstretched `{0.0f, S.sx, false}`.
  - The JAPAN Studio logo itself: textured and sub-height -> stays unstretched square pixels.

---

## Item 2: Opening Apple Scene — Darkening Vignette Only Covers Centred 16:9 Box

### Cause (`gxm_vk_draw.cpp:523, 1391-1396`)
```cpp
// gxm_vk_draw.cpp:1391-1396
const bool fullscr = plain && count <= 6 && x1 - x0 >= 1.95f && y1 - y0 >= 1.95f;
...
if (!solid && fullscr && blendv && (S.tm_seen || S.cap_seen)) {
    const bool comic = wide_now() - g_comic_t < WIDE_UI_HOLD;
    if (!comic || !(fprog->tex_used) || std::max(t0.width, t0.height) <= 64) return { 0.0f, S.sx, false };
}
```
A full-screen darkening vignette over the live 3D opening apple scene fails this check in three ways:
1. **Per-scene `S.tm_seen` reset (`gxm_vk_draw.cpp:523, 1393`)**: if the 2D vignette runs in a follow-up `C1` scene on the same display buffer (`LOP_LOAD`), `S.tm_seen` and `S.cap_seen` are both `false`.
2. **`count <= 6` cap (`gxm_vk_draw.cpp:1391`)**: rejects multi-quad / 4-strip / 9-slice / grid vignette meshes (`count` typically `12..54`) covering `[-1, 1] × [-1, 1]`.
3. **Textured vignette during lingering `g_comic_t` (`gxm_vk_draw.cpp:1394-1395`)**: right after `title_sce2.gcd`, if `g_comic_t` is still within `0.35 s` and the vignette uses a `> 64 px` radial texture, line 1395 rejects it.

### Smallest Fix (`gxm_vk_draw.cpp:1391-1397`)
```cpp
// gxm_vk_draw.cpp:1391-1396
const bool wide_bg = g_dlg_tmbg || g_dlg_capbg;
const bool fullscr = plain && count <= 6 && x1 - x0 >= 1.95f && y1 - y0 >= 1.95f;
const bool fullscr_mesh = plain && count <= 54 && x1 - x0 >= 1.95f && y1 - y0 >= 1.95f && !fprog->uses_fragpos;
if (solid && (fullscr || (plain && count <= 6 && x1 - x0 >= 1.95f && S.tm_seen && !wide_ui_screen()) || (fullscr_mesh && g_dlg_tmbg && !wide_ui_screen())))
    return { 0.0f, S.sx, false };
if (!solid && blendv && wide_bg && (fullscr || (fullscr_mesh && g_dlg_tmbg))) {
    const bool comic = wide_now() - g_comic_t < WIDE_UI_HOLD;
    if (g_dlg_tmbg || !comic || !(fprog->tex_used) || std::max(t0.width, t0.height) <= 64) return { 0.0f, S.sx, false };
}
```
*(Optional tightening: check actual blending `(fpo->blend.color_func != 0 || fpo->blend.alpha_func != 0)` for the `count > 6` `fullscr_mesh` branch so opaque full-screen meshes cannot match.)*

- **Must NOT affect**:
  - ComicDemo cutscenes: `wide_bg == false` and `g_dlg_tmbg == false` -> zero change.
  - Main menu 30-index border (`out_c1.txt:3767`, `x=[-1.063, 1.063]`): `wide_bg == false` -> stays boxed.
  - Kaiwa / tutorial `C4` frames (`g_dlg_tmbg == false, g_dlg_capbg == true`): keep `count <= 6` and the `comic` `<= 64 px` guard; Kaiwa speech box (`w = 1.75`) and tutorial cards fail `w >= 1.95 && h >= 1.95`.
  - Gameplay HUD pieces: all have `w < 1.95` or `h < 1.95`.

---

## Item 4: Dialogue Text Pop-Ups — Text Floats in Centre 1–2 Frames Before Snapping Into Bubble

### Cause (`gxm_vk_draw.cpp:628-638, 1333, 1371, 1417`)
Two concrete bugs in `gxm_vk_draw.cpp` cause a 1–2 frame anchor split between a dialogue bubble and its text (`fs = e6c25c1ae138ba3c`, `VS_UI`):
1. **Premature `g_comic_t` release & 1-frame latch race (`gxm_vk_draw.cpp:472, 628-638, 1371`)**:
   - `vk_end_scene()` resets `g_comic_scene = false` at the end of *every* display scene (line 637) and releases `g_cap_t = g_comic_t = -1e9` after `WIDE_LIVE_FRAMES = 1` display scene with `S.tm_seen && !S.cap_seen && !g_comic_scene` (lines 630–633).
   - On a live-3D dialogue (Scene 1 = `VS_TONEMAP`, then `C5` mask, then Scene 2 = portraits + dialogue), Scene 1 ends with `tm=1, cap=0, comic=0` and **clears `g_comic_t` mid-frame**, and on Frame 1 of entering a dialogue from gameplay `g_comic_t` is not yet set until `C5` runs. Thus `game` (`gxm_vk_draw.cpp:1371`) is **`true`** for 1–2 frames (or oscillates).
2. **`anchor_class()` grabs mid-screen dialogue text/bubbles while `game == true` (`gxm_vk_draw.cpp:1333, 1337`)**:
   - `anchor_class()` applies `(xmax <= -0.50f && ymin >= -0.55f)` and `xmax <= -0.78f` / `xmin >= 0.78f` to **every** `VS_UI` draw, including font text (`FS_FONT = 0xe6c25c1ae138ba3cull`) and opening speech bubbles.
   - During the 1–2 frames before `g_comic_t` latches (or while a bubble scales/slides in over live 3D), the bubble and its text have different `x` extents — one crosses `±0.50` / `±0.78` / `±0.25` (snapping to the edge) while the other gets `k = 0` (stays in the centre), then snaps together 1–2 frames later once the latch fires or both extents settle.
   - Note from `build_ws7/out_a1.txt:4235-4297`: **no** gameplay top-left gauge/HP piece or top-right counter uses `FS_FONT` (`e6c25c1ae138ba3c`); gameplay counters use `fontnum01/02.gxt` with sprite shader `f0fc182236c280de`. Gameplay only ever needs `FS_FONT` anchored in the **bottom** band (`"Auto-saving..."` `ymax <= -0.45`, `"No"`/`"Yes"` `ymax <= -0.55`).

### Smallest Fix (`gxm_vk_draw.cpp:472, 628-638, 1328-1339, 1417`)
1. **Release the UI latch only after 2 full live display-buffer frames** (never mid-frame between Scene 1 and Scene 2 of the same buffer):
   ```cpp
   // gxm_vk_draw.cpp:472-473
   static const int WIDE_LIVE_FRAMES = 2;
   static uint32_t g_live_disp = 0; static bool g_frame_live_ok = false;

   // gxm_vk_draw.cpp:630-637 (in vk_end_scene)
   if (S.cd.data != g_live_disp) {
       if (g_live_disp) {
           if (!g_frame_live_ok) g_wide_live = 0;
           else if (++g_wide_live >= WIDE_LIVE_FRAMES && g_latch_release && wide_ui_screen()) {
               g_cap_t = g_comic_t = -1e9;
               if (wide_trace_on()) GXM_LOGI("wide latch: UI-screen hold released after %d live 3D frames", g_wide_live);
           }
       }
       g_live_disp = S.cd.data; g_frame_live_ok = true;
   }
   if (S.cap_seen || g_comic_scene || (!S.tm_seen && !g_dlg_tmbg)) g_frame_live_ok = false;
   g_comic_scene = false;
   ```
2. **Exempt `FS_FONT` (`0xe6c25c1ae138ba3cull`) from non-bottom-band rules in `anchor_class()`**:
   ```cpp
   // gxm_vk_draw.cpp:1328, 1333 (add bool font = fp_on && fprog->hash == 0xe6c25c1ae138ba3cull)
   int k = w > 1.2f ? 0
         : (!font && ((xmax <= -0.50f && ymin >= -0.55f) || xmax <= -0.78f)) ? -1
         : ((!font && ((xmin >= 0.50f && ymin >= 0.50f) || xmin >= 0.78f)) || (g_hud_br && xmin >= 0.50f && ymax <= -0.45f)) ? 1
         : 0;
   ```
   *(Line 1337 `g_hud_prompt_edge` keeps working unchanged for `"No"`/`"Yes"` font labels at `ymax <= -0.55`.)*

- **Must NOT affect**:
  - Top-left gravity gauge / arc / HP bar (`!font`), top-right counters (`!font`), `"Auto-saving..."` (`g_hud_br`, `ymax <= -0.45`), `"No"`/`"Yes"` prompt buttons (`g_hud_prompt_edge`, `ymax <= -0.55`), world markers, ComicDemo cutscenes.
  - Latch release delay when exiting Kaiwa/pause to gameplay is 2 frames (~33 ms at 60 fps) instead of 1 frame (~17 ms), still 10× faster than the old 350 ms hold.

---

## Item 10: Dialogue & Tutorial Pop-Ups — "Continue" Still Centred Despite Round 8 `GR_HUD_DIALOG_EDGE`

### Cause (`gxm_vk_draw.cpp:1269, 1276, 1406`)
```cpp
// gxm_vk_draw.cpp:1406
if (g_hud_dialog_edge && !game && !narrow && plain && !g_wide_noanchor && g_dlg_capbg && wide_now() - g_comic_t < WIDE_UI_HOLD) {
```
Two guards on line 1406 prevent `GR_HUD_DIALOG_EDGE` from **ever** firing on the phone:
1. **`wide_now() - g_comic_t < WIDE_UI_HOLD` is ALWAYS `false` on every `"Continue"` / `"Close"` / `"Next"` screen**:
   - In the decompiled binary (`meta/decomp/decomp_*.c`), all 4 screens that spawn the bottom-right `btn01.gxt` pill at `locatorButtonRight` are `info_window` (`decomp_016.c:13320-13395`, tutorial/info pop-ups), `yesno_scene` (`decomp_016.c:27553-27570`, dialogue confirmations), and `result_window` (`decomp_004.c:16359-16365`, `decomp_016.c:21088-21095`).
   - **None** of them render to the `C5` ComicDemo mask (`960×544` at `0x71400000`, `gxm_vk_draw.cpp:521`), so `g_comic_t` is never set.
   - Measuring `meta/tester/fb_1201/tutorial_card.webp` (`2000×923`) confirms the `"Close"` pill sits at 16:9 NDC **`x = [0.335, 0.941]` (`w = 0.605`), `y = [-0.913, -0.681]`** — matching line 1408 (`x0 >= 0.20, x1 ∈ [0.82..1.03], w ∈ [0.30..0.85], y1 <= -0.55`) cleanly. It was blocked solely by the `g_comic_t` check.
2. **`g_dlg_capbg` is `false` on live-3D dialogues**:
   - `is_hud_draw()` only sets `g_dlg_capbg = true` on widened `C4` capture blits (`gxm_vk_draw.cpp:1276`), not on `VS_TONEMAP` (`gxm_vk_draw.cpp:1269`), so any `!game` dialogue over live 3D skips line 1406.

### Smallest Fix (`gxm_vk_draw.cpp:1406`)
Replace `g_dlg_capbg && wide_now() - g_comic_t < WIDE_UI_HOLD` with `wide_bg` (`g_dlg_capbg || g_dlg_tmbg`):

```cpp
// gxm_vk_draw.cpp:1406
if (g_hud_dialog_edge && !game && !narrow && plain && !g_wide_noanchor && wide_bg) {
    const float w = x1 - x0;
    if (y1 <= -0.55f && x0 >= 0.20f && x1 >= 0.82f && x1 <= 1.03f && w >= 0.30f && w <= 0.85f) {
        if (!g_dlg_pill_now && wide_trace_on()) GXM_LOGI("wide dialog pill: x=[%.3f %.3f] y=[%.3f %.3f]", x0, x1, y0, y1);
        g_dlg_pill_now = true; g_dlg_pill[0] = x0; g_dlg_pill[1] = x1; g_dlg_pill[2] = y0; g_dlg_pill[3] = y1;
    }
    if ((g_dlg_pill_now || g_dlg_pill_prev) && x0 >= g_dlg_pill[0] - 0.05f && x1 <= g_dlg_pill[1] + 0.05f && y0 >= g_dlg_pill[2] - 0.05f && y1 <= g_dlg_pill[3] + 0.10f) off += off;
}
```

- **Must NOT affect**:
  - **ComicDemo cutscenes**: `wide_bg == false` (no `VS_TONEMAP`, no `C4`) -> branch never runs.
  - **Main menu / static 960×544 screens**: `wide_bg == false` -> branch never runs.
  - **Kaiwa speech box & in-box paw**: speech box (`w = 1.75`) fails `w <= 0.85`; in-box paw (`x = [0.690, 0.784]`, `w = 0.094`) fails both `x1 >= 0.82` and `w >= 0.30` -> `g_dlg_pill_now` stays `false`, speech box and paw stay centred.
  - **Gameplay HUD / markers / challenge prompts**: `game == true` -> `!game` branch never runs.
