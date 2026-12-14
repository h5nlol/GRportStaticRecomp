# Widescreen Analysis: Comic Cutscenes & Challenge/Tutorial Prompts (APK 0.15.0)

Read-only analysis of tester frames in `meta/tester/fb_1201/` (`v3_comic.mp4` / `fr_v3_comic/sheet_01.png`, `sheet_02.png`, `challenge_prompt.webp`, `tutorial_card.webp`) against `runtime/gxm/gxm_vk_draw.cpp`.

---

## Issue 1: Comic-Style Cutscenes Misaligned / Stretched / Spilling Past Page Edge

### Observed Behaviour (`sheet_01.png`, `sheet_02.png`, `v3_comic.mp4`)
On S25+ (`2.1667:1`, ratio `S.sx / S.scale = 2.1667 / (720/408) = 1.2278`), the 16:9 comic box sits at `x ∈ [59..581]` on the `640×295` contact-sheet frames (wings `[0..58]` and `[582..639]` are pure black):
1. **Panel black border frames are stretched horizontally (`1.2278×`) relative to the masked panel interiors**:
   - `sheet_01` row 3 col 3–4 & `sheet_02` col 1–2 ("You're not seeing the big picture here..."): at `y = 148`, the masked panel interior spans `x = 113..525` (`412 px`, center `319`), whereas its black border spans `x = 65..571` (`506 px`, center `318`). Exact `1.2278×` stretch around screen center `320`: `320 + (113 - 320)*1.2278 = 65.9`, `320 + (525 - 320)*1.2278 = 571.7`. The stretched left border slices through the peeking previous panel on the left, and the stretched right border leaves a `46 px` blank cream strip to the right of Kat's art (`525..571`).
   - Same stretch in `sheet_01` row 1 col 1–2 (cream gap between Raven's left border and face interior) and row 2 (right black border offset right of the masked panel edge into the gutter).
2. **Foreground pop-out art layers spill past the comic page into the black pillarbox wings and stretch horizontally**:
   - `sheet_01` row 1 col 4 through row 3 col 2: Kat's dark purple cloak extends past the cream page edge (`x = 581`) to `x = 629` (`48 px` into the right black bar); in row 1 col 4 Raven's left sleeve also spills past `x = 59` to `x = 52` (`7 px` into the left black bar).
3. **Blank cream page frame (`sheet_01` row 1 col 3)**:
   - **Not a bug.** Inspecting `v3_comic.mp4` at 8 fps around `t = 0.8–1.5 s` shows this is the normal diagonal camera pan across the blank cream page between panel 1 (scrolling off top-right) and panel 2 (entering bottom-left); the page itself stays cleanly pillarboxed in `[59..581]`.

### Root Cause
In `v3_comic.mp4`, the wings are pure black (`S.tm_seen == false`), `C5` (`960×544`, `0x71400000`) latches `wide_ui_screen() == true`, and the bottom-right paw icon (`x_ndc ≈ +0.88, y_ndc ≈ -0.93`) stays inside the 16:9 box — proving **`game == false`** (`runtime/gxm/gxm_vk_draw.cpp:1349`) throughout. Edge anchoring, wing markers, and `camera_projected_ui()` are therefore **not** firing.

When `game == false`, centred HUD draws (`xm = {hud_off(), S.scale, true}`) are strictly hardware-scissored to `[59..581]` (`gxm_vk_draw.cpp:1561`). Only **two unconditional escapes** to full-width `{0.0f, S.sx, false}` (which stretches X by `1.2278×` and disables the 16:9 scissor at line 1561) exist when `game == false`, and **both** misfire on ComicDemo:

1. **Unconditional `FS_SOLID` bypass (`runtime/gxm/gxm_vk_draw.cpp:1253`)**:
   ```cpp
   if (fp_on && fprog->hash == FS_SOLID) return false;
   ```
   `FS_SOLID` (`0x3f03aeec18dc9d27`, GXP `0x81597ec4`, `0xe8` bytes) is registered in ComicDemo's own shader table (`FUN_81129750`, `meta/decomp/decomp_004.c:35548-35549`) and loaded by `FUN_813d9d04` (`meta/decomp/decomp_016.c:41118`) as the base unmasked solid-color material shader. ComicDemo uses it for panel border outlines (and solid vector shapes). Returning `false` from `is_hud_draw()` sends every panel outline through `{0.0f, S.sx, false}` (`gxm_vk_draw.cpp:1405`), stretching it `1.2278×` wider than the masked interior (`C5`-sampling shaders stay in the 16:9 box).
2. **Unguarded "blended full-screen quad" rule (`runtime/gxm/gxm_vk_draw.cpp:1360`)**:
   ```cpp
   if (plain && x1 - x0 >= 1.95f && count <= 6 && fp_on && fpo && fpo->blend.valid) return { 0.0f, S.sx, false };
   ```
   - Runs **even when `!S.tm_seen && !S.cap_seen`** (pure-black wings, nothing to dim) and **even while `wide_ui_screen()` / `g_comic_t` is active**.
   - Checks only horizontal width (`x1 - x0 >= 1.95f`), not vertical height (`y1 - y0`), not whether blending is actually enabled (`blend.valid` is set for any fragment program passed a `BlendInfo` struct at `runtime/gxm/gxm_api.cpp:366`, unlike `blend_on` at `gxm_vk_draw.cpp:1058`), and not whether the shader is untextured / a dim overlay vs ComicDemo artwork.
   - Any single-quad (`count <= 6`, `VS_UI`/`VS_UI_SKIN`) ComicDemo layer spanning `>= 1.95` NDC horizontally (the foreground pop-out Raven/Kat layer in `sheet_01` row 1 col 4 – row 3 col 2, or a zoomed panel layer) hits line 1360 -> stretched `1.2278×` and unclipped into both black wings (`x = 52`, `x = 629`).

### Smallest Concrete Fix (Issue 1)
- **Env flag**: `GR_HUD_COMIC_STRICT` (default `1`, read via `env_flag("GR_HUD_COMIC_STRICT", true)` in `gxm_env_reload()` at `runtime/gxm/gxm_vk_draw.cpp:1228`).
- **Locations & logic** (`runtime/gxm/gxm_vk_draw.cpp`):
  1. **`quad_extent()` (lines 1266, 1283)**: Add `VS_SOLID2D` (`0x4c70da01ff8c06e5`, pass-through NDC `i_f3Position`, no UBs) alongside `VS_PASS2D` (`bool mvp = vprog->hash != VS_PASS2D && vprog->hash != VS_SOLID2D;`) so full-screen solid fades can be measured.
  2. **`is_hud_draw()` (line 1253)**: When `g_hud_comic_strict` is on, do **not** unconditionally return `false` for `FS_SOLID` — let it enter `draw_xmap()`.
  3. **`draw_xmap()` (line 1360)**: Replace the unguarded line 1360 rule with an explicit full-screen fade/dim check:
     - **Full-screen solid fade (`FS_SOLID`)**: return `{0.0f, S.sx, false}` **only** if `count <= 6 && x1 - x0 >= 1.95f && y1 - y0 >= 1.95f` (covers full-screen black/white wipes; ComicDemo panel borders have `count > 6` or sub-screen extents and stay in the 16:9 box).
     - **Blended full-screen dim/vignette overlay**: return `{0.0f, S.sx, false}` **only** if `(S.tm_seen || S.cap_seen)` (there is actually a full-width background behind it), `plain && count <= 6 && x1 - x0 >= 1.95f && y1 - y0 >= 1.95f`, actual blending enabled (`fpo->blend.color_func != 0 || fpo->blend.alpha_func != 0`), `!fprog->uses_fragpos` (never a ComicDemo mask/scissor shader), and if `wide_now() - g_comic_t < WIDE_UI_HOLD` then untextured or small dim texture (`fprog->tex_used == 0 || max(t0.width, t0.height) <= 64`).

---

## Issue 2: Challenge Prompt & Tutorial Card Layout (`challenge_prompt.webp`, `tutorial_card.webp`)

### Tutorial Card (`tutorial_card.webp` — "Gravity Slide")
- **Classification**: Background is a dimmed `C4` capture (`S.cap_seen == true`, `wide_ui_screen() == true`, `game == false`). The dark backdrop already spans the full `2000 px` width; the two screenshots, text, and `"Close"` bubble (with its paw icon cleanly inside at `px = 1716..1759`, `x_ndc = +0.879..+0.932`) render as one coherent centred 16:9 block.
- **Verdict**: **Centred 16:9 is correct — no fix needed.** Matches PS4 Remastered, keeps card elements unified and clear of phone cutouts, and nothing is detached.

### Challenge Prompt (`challenge_prompt.webp` — "Challenge: Auldnoir Sliding Race / Take the challenge?")
Unlike the tutorial card, the 3D world is **live** (`S.tm_seen == true`, `!S.cap_seen`, `!wide_ui_screen()` -> **`game == true`**, `g_wide_ui_full == 1`). On this `2000×923` frame (`16:9` box `x ∈ [185.6..1814.4]`, `hud_off = 185.6 px`), pixel measurement shows **three concrete defects**, not just "stays centred":

| Draw | Measured `px` | Original 16:9 NDC `(x, y)` | Current `anchor_class()` (`gxm_vk_draw.cpp:1315`) | Visual Result |
|---|---|---|---|---|
| Dark text band | `~186..1814`, `py 208..373` | `x ≈ [-1.00, +1.00]`, `y [+0.19, +0.55]` | `0` (`w > 1.2f`; misses line 1360: `count > 6` feathered strip or `w < 1.95`) | Stops `~186 px` short of both screen edges |
| `"No"` bubble | `235..724`, `py 769..877` | `x [-0.939, -0.339]`, `y [-0.900, -0.666]` | `0` (`xmax = -0.339 > -0.50`, `ymin < -0.55`) | Centred in 16:9 box |
| `"No"` text | `457..501`, `py 817..844` | `x [-0.667, -0.613]`, `y [-0.829, -0.770]` | `0` (`ymin < -0.55`, `xmax > -0.78`) | Centred inside `"No"` bubble |
| **Left paw icon** | **`67..100`**, `py 812..846` | `x [-0.918, -0.877]`, `y [-0.833, -0.759]` | **`-1`** (`xmax <= -0.78f`) | **Ripped `-186 px` outside `"No"` bubble into left wing** |
| `"Yes"` bubble | `1272..1766`, `py 771..877` | `x [+0.334, +0.941]`, `y [-0.900, -0.671]` | `0` (`xmin = +0.334 < +0.50`) | Centred in 16:9 box |
| **`"Yes"` text** | **`1674..1732`**, `py 816..844` | `x [+0.600, +0.671]`, `y [-0.829, -0.768]` | **`+1`** (`g_hud_br`: `xmin >= 0.50 && ymax <= -0.45`) | **Shifted `+186 px` right, jammed against right tip of `"Yes"` bubble** |
| **Right paw icon** | **`1901..1932`**, `py 813..845` | `x [+0.878, +0.917]`, `y [-0.831, -0.762]` | **`+1`** (`xmin >= 0.78f` & `g_hud_br`) | **Ripped `+186 px` outside `"Yes"` bubble into right wing** |

### Recommended Behaviour & Why
1. **Title text** ("Challenge: ... Take the challenge?"): stays centred (`k = 0`).
2. **Dark translucent text band**: span **full screen width** (`{0.0f, S.sx, false}`) so it runs cleanly edge-to-edge behind the centred title.
3. **`"No"` and `"Yes"` bubbles**: **anchor left/right to the screen edges as intact clusters** (bubble + label + paw icon moving together), rather than keeping them centred:
   - Keeping them centred cannot be left as-is because `xmax <= -0.78`, `xmin >= 0.78`, and round-6's `g_hud_br` (`gxm_vk_draw.cpp:1315`, added for `"Auto-saving..."` at `x ∈ [0.63..0.85], y ∈ [-0.70..-0.58]`) tear both paws out of the bubbles and shove `"Yes"` to the right rim. Trying to carve the prompt out of `g_hud_br` leaves a fragile `~0.04` NDC vertical gap next to `"Auto-saving..."`.
   - Furthermore, during live gameplay prompts `g_wide_ui_full == 1` (`gxm_vk_draw.cpp:629` -> `gxm_hud_fraction() == 1.0f` in `runtime/gxm/gxm_vk_core.cpp:9`, `runtime/input/input.c:318`), so front-touch maps full screen width `[0..1]`; anchoring `"No"` / `"Yes"` to the bottom-left and bottom-right edges aligns their visuals with their Vita touch hitboxes as well as with the top-left/top-right HUD.
   - *(If PS4-style centred bubbles are explicitly preferred instead, restrict `xmax <= -0.78f`, `xmin >= 0.78f`, and `g_hud_br` in `anchor_class()` to `ymin >= -0.74f` so paws/`"Yes"` at `y ∈ [-0.83..-0.76]` stay `k = 0` while `"Auto-saving..."` at `y ∈ [-0.70..-0.58]` stays `+1`, accepting slight inward touch offset.)*

### Smallest Concrete Fix (Issue 2)
- **Env flags**: `GR_HUD_PROMPT_EDGE` (default `1`, bottom-corner `"No"`/`"Yes"` bubble anchoring) and `GR_HUD_WIDE_BAND` (default `1`, full-width gameplay horizontal text bands), read in `gxm_env_reload()` (`runtime/gxm/gxm_vk_draw.cpp:1228`).
- **Locations & logic** (`runtime/gxm/gxm_vk_draw.cpp`):
  1. **`anchor_class()` (line 1315)**: Add symmetric bottom-corner bubble/label clauses gated by `g_hud_prompt_edge`:
     - Left (`-1`): `(g_hud_prompt_edge && ymax <= -0.55f && (xmax <= -0.50f || (xmin <= -0.85f && xmax <= -0.25f)))` -> moves `"No"` bubble (`[-0.939..-0.339]`), `"No"` text (`[-0.667..-0.613]`), and left paw (`[-0.918..-0.877]`) left together.
     - Right (`+1`): `(g_hud_prompt_edge && ymax <= -0.55f && xmax >= 0.85f && xmin >= 0.25f)` -> moves `"Yes"` bubble (`[+0.334..+0.941]`) right together with `"Yes"` text and right paw (both already `+1` via `g_hud_br` / `xmin >= 0.78f`).
     - Safety: narrow world markers around `x = ±0.4` fail `xmin <= -0.85` / `xmax >= 0.85`; centred subtitles straddle `0` and fail `xmax <= -0.25` / `xmin >= 0.25`; `"Auto-saving..."` (`g_hud_br`) is untouched.
  2. **`draw_xmap()` (around line 1360, inside `if (have_ext)`)**: When `g_hud_wide_band && plain && game && !narrow`, widen full-width horizontal gameplay banners:
     ```cpp
     if (g_hud_wide_band && plain && game && !narrow &&
         x0 <= -0.92f && x1 >= 0.92f && (y1 - y0) <= 0.70f && count <= 54 &&
         fp_on && fpo && fpo->blend.valid && (fpo->blend.color_func != 0 || fpo->blend.alpha_func != 0) &&
         !fprog->uses_fragpos && (fprog->tex_used == 0 || (t0.width <= 64 && t0.height <= 64)))
         return { 0.0f, S.sx, false };
     ```
     - Covers 1-quad (`count <= 6`), 3-slice (`18`), or 9-slice (`54`) untextured/gradient/small-tex translucent banners (`FS_SOLID`, 3-stop gradient `650a64ee6e6a976e`, or `2c1fc696b1f929c5` `cnt=24`) strictly during live gameplay (`game == true`), so ComicDemo panels and main-menu borders (`game == false`) and font-atlas text runs (`t0 > 64`) can never trigger it.
     - *(Verification note: because no log was captured for `challenge_prompt.webp`, confirm the band's `tex` size with one `GXM_WIDE_DUMP` on the challenge prompt if it stays boxed — raise the `<= 64` cap only if its gradient texture is e.g. `128 px` wide.)*
