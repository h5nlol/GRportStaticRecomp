# 0.20.0 Diagnosis: Flickering Aura/Rings (Bug A) & Kaiwa Text Flash (Bug B)

## Bug A: Flower Beam & Apple Tree Flickering Rings / Particles (120 fps, Adreno 830)
- **Likely draw/shader class**: Effect-pass `fb_fetch` (`fetch=2`, `dsb=true`) into HDR main target `0x70400000` (`720x408`, `R16G16B16A16_SFLOAT`), centered on screen-space refraction `fs=25ff3f3f439935ff` (`vs=14922e5c390ed286`, `cnt=360`, `t1=00010000` -> `u_bgTex=0x70c40000`; half-res sibling `0373011fffc213cc`) and co-pass DSB particle/glow shaders (`3f1e224ebe67eead`, `77c8b540c710b2ed`, `a6ff88ca100502c8`, `276fb420effebf06`, `2ac788322f753f5d`, `cbaf635a38187603`; plus Ruins `51bad12854e57e18`, `eac5133ba71a0bf4`, `ece2bec051ca2031`).
- **Evidence from log, drawlog & frames**:
  - `2_5244515111229501618.log`: `GR_FRAMERATE=120`, `Adreno (TM) 830`, `V.dsb=1`, `fbf path: A` (`V.fbf_barrier=0`), `dual-source 22836..23283, input-attachment 0` (0 `non-affinely` fallbacks).
  - `2_5244515111229501609.txt` (`f23774..f23957`, apple tree): every game frame runs `s570645 70400000` (`ea6aec8f` `fetch=0 t1=00010000`) -> `s570647 8373230b` (`fetch=2`, fog) -> `s570649 70400000` (23 `fetch=2` draws ending in `25ff3f3f439935ff`) -> `s570651 70c40000` (`360x204`, `d0f07a14c747d266` clamping `70400000` to `[0,100]`) -> `70d00000` -> display.
  - `t_01..t_30.jpg`: even with stationary camera (`bg_dp <= 1.25`), concentric rainbow ring halos (R/G/B phase-shifted around apples) flash on/off (`t_10` clean vs `t_11` rainbow rings; `t_21` strong vs `t_22` clean); `t_05..t_06` & `191843_1.jpg` show flickering magenta blobs.
- **120 fps parity & texture-from-RT path**:
  - **No ping-pong RT parity bug**: only display targets (`70000000/70140000/70280000`) cycle mod-3; `70400000`, `70c40000`, `70d00000` are single-buffered. `find_rt` (`runtime/gxm/gxm_vk_draw.cpp:316,330`) uses `V.frame >> 5` and `+600`; `tex_get` (`:847-852`) re-hashes `s_dyn_tex` every scene and is bypassed for RTs by `resolve_tex` (`:976-985`).
  - **Previous-frame RT feedback**: `resolve_tex` (`gxm_vk_draw.cpp:981`) binds `0x70c40000` directly via `r->view` when `25ff3f3f` runs (`s570649`) **before** `d0f07a14` overwrites `0x70c40000` (`s570651`), feeding frame `N-1`'s distortion output back into frame `N`. At `117.8-121.8 fps` sampled to `30 fps`, frame-parity beats toggle rings across 1-3 frames.
- **Code path (`file:line`)**:
  - `runtime/gxm/gxm_vk_draw.cpp:1826-1832` forces `dsb=true` (`S.fbf=false`) and `:1207-1211` binds `ONE * src0 + SRC1_COLOR * dst` on `VK_FORMAT_R16G16B16A16_SFLOAT` (`:242`).
  - `shadertool/dsb.py:60-68` only probes `abs(Z - E) > 0.02 + 0.02*abs(E)`; it neither rejects `outFactor` (`Y`) outside `[0,1]` (e.g. `51bad128:86-108` `Y>1`; scaled-alpha `3f1e224e`/`77c8b540`/`cbaf635a` `Y<0`) or `NaN`/`Inf` on Adreno 830 DSB, nor excludes `is_fragpos_fs` RT-sampling distortion passes.
- **Minimal fix & env toggle**:
  1. Immediate A/B test on device: existing `GXM_FBF_DSB=0` (`runtime/gxm/gxm_vk_core.cpp:439`).
  2. Minimal fix behind `GXM_FBF_DSB_SAFE` (`1` default, `0` disables): skip `dsb` at `gxm_vk_draw.cpp:1827` for `is_fragpos_fs(fprog->hash)` (or RT-sampling `fb_fetch` draws via `GXM_FBF_DSB_DIST=0`), and in `shadertool/dsb.py:66` flag `fbf_bad[slot]` if `any(lessThan(Y, vec4(0.0))) || any(greaterThan(Y, vec4(1.0))) || any(isnan(X)) || any(isnan(Y))`, falling back to input-attachment / `GXM_FBF_SPLIT`.

## Bug B: Dialogue (Kaiwa) "Text Flash" Over Speaker Portrait (`frames_bubble/b_01..b_69.jpg`)
- **Verdict**: **Game's own Kaiwa bubble-open scale animation** inside the centred 16:9 box — **not** widescreen HUD edge mis-mapping and **not** a stale/unrendered font texture.
- **Frame evidence**: Opening frames (`b_09` `211x50` at `x=[230..441], y=[264..314]` -> `b_10` `491x118` -> `b_11` `619x149`; `b_50`/`b_65` `373x89` -> `b_51`/`b_66` `570x138` -> `b_52`/`b_67` `642x171`) already render the black border and paw icon as the white box scales down/up near the portrait bottom before `FS_FONT` text appears (`b_67` tail+box blank -> `b_68`/`b_69` text).
- **Code path (`runtime/gxm/gxm_vk_draw.cpp`)**:
  - `:1427` (`is_hud_draw` capture RT blit sets `S.cap_seen = true`, `g_cap_t = wide_now()`, `g_dlg_capbg = true`) and `:588` (`0x71400000u` sets `g_comic_t = wide_now()`) keep `wide_ui_screen()` (`:510`) true, so `game` (`:1563`) is `false`.
  - With `game == false`, `anchor_class()` (`:1693`) never runs, and `g_hud_dialog_edge`/`g_hud_dialog_back` (`:1647-1660`) and `g_wide_popup_latch` (`:1664-1681`) only match bottom pills (`y1 <= -0.55f`, `w in [0.30, 0.85]`, `|x| >= 0.82f`). The bubble quad (`b_09` NDC `x=[-0.64..-0.10], y=[-0.42..-0.19]`) stays in the centred 16:9 HUD box (`hud_off()`/`hud_scale()`, `:1410-1411`, `:1574-1575`).
