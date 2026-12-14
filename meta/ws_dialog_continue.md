# Widescreen Analysis: Dialogue "Continue" Prompt Stays Centred

Read-only analysis of `runtime/gxm/gxm_vk_draw.cpp` + Kaiwa trace `build_ws7/out_a2.txt` + tester frames (`meta/tester/fb_1201/challenge_prompt.webp`, `tutorial_card.webp`, `fr_v3_comic/sheet_01.png`, `build_ws7/shots_a2/frame_t070.0s.png`). Comic cutscene path (`GR_HUD_COMIC_STRICT`) is untouched.

---

## 1. Why "Continue" in Dialogue Is Not Edge-Anchored

In `draw_xmap()` (`runtime/gxm/gxm_vk_draw.cpp:1357`), all edge anchoring — including round 7's `GR_HUD_PROMPT_EDGE` (`anchor_class()`, `gxm_vk_draw.cpp:1323`) — is gated on `game && !narrow` (`gxm_vk_draw.cpp:1394, 1399, 1412`):

```cpp
const bool narrow = vkc_aspect_narrow(),
           game   = S.tm_seen && !S.cap_seen && !g_wide_noanchor && !wide_ui_screen();
```

During character dialogue exchanges (and info/tutorial/result overlays using the same `btn01.gxt` bottom-right pill at `locatorButtonRight`, `decomp_016.c:13365-13395, 27553-27570`), **`game` is `false`** for three overlapping reasons:

1. **No live 3D ToneMap (`S.tm_seen == false`)**: Verified in `build_ws7/out_a2.txt:7397-7419` (Kaiwa dialogue). Instead of running live 3D `VS_TONEMAP`, each frame blits the widened frozen `C4` capture (`0x712c0000`, `720x408`) onto `C1` in Scene 1 (`wide latch state: tm=0 cap=1 comic=0 latched=1`), then draws portraits and dialogue UI in follow-up `C1` scenes (`LOP_LOAD`). Info/tutorial/result overlays (`tutorial_card.webp`) also blit `C4` instead of live 3D.
2. **Capture latch (`S.cap_seen` / `g_cap_t`)**: `is_hud_draw()` (`gxm_vk_draw.cpp:1262`) sees the widened `C4` sample (`r != S.col && r->sx != r->sy`), setting `S.cap_seen = true; g_cap_t = wide_now();` -> `wide_ui_screen()` (`gxm_vk_draw.cpp:475`) stays `true` for `WIDE_UI_HOLD = 0.35 s`.
3. **Comic mask latch (`g_comic_t`)**: Kaiwa portrait panels render their masks into `C5` (`960x544` at `0x71400000`), triggering `vk_begin_scene_impl()` (`gxm_vk_draw.cpp:521`: `g_comic_t = wide_now(); g_comic_scene = true;`) -> `wide_ui_screen() == true` even in any dialogue scene that *does* have live 3D (`S.tm_seen == true`).

Because `game == false`, `k0` is forced to `0` (`gxm_vk_draw.cpp:1394`), so the `"Continue"` bubble + label + paw stay at `off = hud_off()` (centred 16:9).

---

## 2. How to Separate Dialogue / UI-over-3D from ComicDemo Pages

| Screen | Live 3D (`S.tm_seen`) | Widened `C4` capture (`0x712c0000`) | `C5` mask (`0x71400000`) | Wings |
|---|---|---|---|---|
| Live gameplay / Challenge prompt | **Yes** | No | No | Full-width 3D |
| Info / Tutorial / Dialogue over `C4` | No | **Yes** (Scene 1 every frame) | No | Full-width dimmed `C4` |
| Kaiwa dialogue (`out_a2.txt`) | No (or Yes) | **Yes** (Scene 1 every frame) | Yes (portraits) | Full-width dimmed `C4` |
| **ComicDemo cutscene** (`v3_comic.mp4`) | **No** | **No** (never blits `C4`) | Yes (panels) | **Pure black 16:9 pillarbox** |

**Exact separator (zero timer bleed into ComicDemo)**:
- Track whether the **current display backbuffer frame** has a full-width background (`VS_TONEMAP` or widened `C4` capture):
  - `static uint32_t g_last_disp = 0; static bool g_frame_wide_bg = false;`
  - In `vk_begin_scene_impl()` (`gxm_vk_draw.cpp:522`), when a display backbuffer starts on a **new** surface (`cd.data != g_last_disp`, i.e. triple-buffer flip to a new frame): reset `g_last_disp = cd.data; g_frame_wide_bg = false;`. Follow-up `C1` scenes within the same Kaiwa frame reuse the **same** `cd.data`, so `g_frame_wide_bg` stays `true` across Scenes 1..N.
  - In `is_hud_draw()` (`gxm_vk_draw.cpp:1255` and `1262`), set `g_frame_wide_bg = true;` when `VS_TONEMAP` runs or when a widened capture RT (`C4`) is sampled.
- Result: **`g_frame_wide_bg` is strictly `false` on every scene of every ComicDemo cutscene** (including frame 1 after entering a comic from gameplay/dialogue), and **`true` on every Kaiwa/dialogue/info frame**.

### Important Guard: Do NOT Rip Kaiwa's In-Box Paw
In `build_ws7/shots_a2/frame_t070.0s.png` (`build_ws7/out_a2.txt:7409-7419`), a standard Kaiwa speech box is one wide centred box (`x = [-0.878, +0.872], y = [-0.938, -0.147]`, `w = 1.75`) with a small `36x36` paw **inside** its lower-right corner at `x = [0.690, 0.784], y = [-0.844, -0.678]` (`w = 0.094`).
- Blindly running `GR_HUD_PROMPT_EDGE` (`cx >= 0.25 && ymax <= -0.55`) on Kaiwa would shift that `36x36` paw `+164 px` right, **outside** the centred speech box.
- By contrast, a standalone bottom-right `"Continue"` / `"Next"` / `"Close"` / `"Yes"` pill button (`btn01.gxt` at `locatorButtonRight`, measured in `ws_comic_challenge.md:51,63-65`) draws **back-to-front** (painter's algorithm):
  1. Pill bubble (`x ≈ [0.33, 0.94], y ≈ [-0.90, -0.67]`, `w ≈ 0.61`, `x1 >= 0.85`), then
  2. Tail, `"Continue"` text (`x ≈ [0.55, 0.74]`), and paw (`x ≈ [0.88, 0.93]`) — all inside `x ∈ [0.25, 1.03], y1 <= -0.55`.
- Latching `S.dlg_btn_r = true` only when the **pill bubble itself** (`w ∈ [0.30, 0.85], x0 >= 0.20, x1 ∈ [0.82, 1.03], y1 <= -0.55`) is drawn moves the entire `"Continue"` cluster (bubble + tail + text + paw) to the right edge together while leaving Kaiwa's centred speech box and its embedded `[0.690, 0.784]` paw completely intact.

---

## 3. Smallest Change (`runtime/gxm/gxm_vk_draw.cpp` only)

1. **`Scene` struct (`gxm_vk_draw.cpp:56`)**: add per-scene pill latch:
   ```cpp
   bool dlg_btn_r = false;   /* widescreen: bottom-right dialogue "Continue" pill seen in this scene */
   ```
2. **File-scope state (`gxm_vk_draw.cpp:473`)**: add frame background tracker + opt-out flag:
   ```cpp
   static uint32_t g_last_disp = 0; static bool g_frame_wide_bg = false;
   ```
   And alongside `g_hud_prompt_edge` (`gxm_vk_draw.cpp:1228`) + `gxm_env_reload()` (`gxm_vk_draw.cpp:1241`):
   ```cpp
   static bool g_hud_dialog_edge = true;   /* GR_HUD_DIALOG_EDGE=0 disables */
   // in gxm_env_reload():
   g_hud_dialog_edge = env_flag("GR_HUD_DIALOG_EDGE", true);
   ```
3. **`vk_begin_scene_impl()` (`gxm_vk_draw.cpp:522`, right after the display-target check)**: reset on new backbuffer frame:
   ```cpp
   if (cd.data == 0x70000000u || cd.data == 0x70140000u || cd.data == 0x70280000u) {
       if (cd.data != g_last_disp) { g_last_disp = cd.data; g_frame_wide_bg = false; }
   }
   ```
4. **`is_hud_draw()` (`gxm_vk_draw.cpp:1255` and `1262`)**: mark full-width background on live 3D or widened `C4` capture:
   ```cpp
   // line 1255:
   if (vprog->hash == VS_TONEMAP) { S.tm_seen = true; g_frame_wide_bg = true; return false; }
   // line 1262:
   if (r && r != S.col && r->sx != r->sy) { S.cap_seen = true; g_cap_t = wide_now(); g_frame_wide_bg = true; return false; }
   ```
5. **`draw_xmap()` (`gxm_vk_draw.cpp:1394`, inside `if (have_ext)`, right before `const int k0 = ...`)**: when `!game && !narrow && g_hud_dialog_edge && g_hud_prompt_edge && !g_wide_noanchor && g_frame_wide_bg && plain`:
   ```cpp
   if (!game && !narrow && g_hud_dialog_edge && g_hud_prompt_edge && !g_wide_noanchor && g_frame_wide_bg && plain) {
       const float w = x1 - x0;
       if (!S.dlg_btn_r && y1 <= -0.55f && x0 >= 0.20f && x1 >= 0.82f && x1 <= 1.03f && w >= 0.30f && w <= 0.85f)
           S.dlg_btn_r = true;
       if (S.dlg_btn_r && y1 <= -0.55f && x0 >= 0.25f && x1 <= 1.03f && w <= 0.85f)
           off += off;   /* shift right by wing width; scissor opens automatically at line 1591 and pc.zv[2] follows at line 1614 */
   }
   ```

### Safety & Side-Effect Check
- **ComicDemo cutscenes**: `g_frame_wide_bg == false` -> branch never executes; `GR_HUD_COMIC_STRICT`, `g_comic_t`, and `wide_ui_screen()` are 100% unchanged.
- **Gameplay HUD / markers / challenge prompts**: `game == true` -> branch does not run; existing `anchor_class()` + wing path unchanged.
- **Kaiwa portrait panels & wide speech box (`frame_t070.0s.png`)**: speech box (`w = 1.75`) fails `w <= 0.85`; embedded Kaiwa paw (`x = [0.690, 0.784], w = 0.094`) fails both `x1 >= 0.82` and `w >= 0.30` so `S.dlg_btn_r` stays `false` and the paw stays inside the speech box.
- **Scissor & `fragpos`**: shifting `off` makes `xm.off != hud_off()`, so `gxm_vk_draw.cpp:1591` automatically skips 16:9 box scissoring and `gxm_vk_draw.cpp:1614` writes the shifted `xm.off` into `pc.zv[2]`.
- **Touch note**: on `wide_ui_screen()` (`g_wide_ui_full == 0`, `gxm_vk_draw.cpp:629`), front-touch X still maps the centred 16:9 box (`gxm_hud_fraction() ~ 0.814`), clamping taps in the right wing to `x_ndc = +1.0` (which still hits the right-edge button's `[+0.33, +0.94]` touch rect, though the visual left half of the shifted button maps slightly rightward).
- **Verification**: if a dialogue `"Continue"` prompt still stays centred on device, capture one `GXM_WIDE_DUMP=<s>` line during that dialogue to check whether its pill bubble is drawn before its paw/text and confirm its `ext=[x0 x1] y[y0 y1]` bounds.
