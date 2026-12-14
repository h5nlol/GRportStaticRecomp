# fb19 Analysis: Launch Logo Skip (Task A) & Popup Slide Jump (Task B)

## Task A: Launch Logo/Legal Cards Skip with START
- **Boot sequence** (`lua/Game/World/Title/Setup.lua` `initialize` + `new_game.lua`, `meta/tester/fb_1207/game.log:732-942,2482-2541`):
  1. `warning()` (`Title/Setup.lua`, Region `'A'`): `ComicDemo` `warning_a`/`f`/`bp`/`s` (`warning_bp/f/s.lua` `dofile` `warning_a.lua`; `gcd/warning_*.gcd`; `Cut[1]` `6.0`s, `OnEnd` `-1.0`, `OnCancel` `2.0`; ~7.6s in `game.log:750-907`).
  2. `check_savedata()`: if no save, `new_game()` (`new_game.lua`) runs `sce_logo()` then `'opening'`. Else `createMenu('title')` then:
  3. `sce_logo()` (`new_game.lua`): `ComicDemo` `title_sce2` (Region `'A'`/`'LA'`) or `title_sce` (`Cut[1]` `6.0`s, `OnEnd` `-1.0`, `OnCancel` `2.0`; ~3.6s in `game.log:915-2482`).
  4. `subtitle()` (`Title/Setup.lua`): `Movie:open('subtitlemovie')` (`mp4/subtitlemovie.mp4`), loops `Movie:view(i < 90)` (90f @ 30Hz = 3.0s; ~3.26s in `game.log:2486-2541`).
  5. `ComicDemo:play('title')` -> main menu (`lua/Game/Menu/title.lua`, `gcd/title.gcd`).
- **Existing skip behaviour**:
  - **Cross/touch**: **NO** on all 3 (`warning_*.lua` & `title_sce*.lua` call `ComicDemo:setUserInteract(...,false,false,false,false)` in `OnPlay`; `Movie:view` `FUN_8117f856` has no Cross/touch check).
  - **START (`SCE_CTRL_START` = `0x8`)**:
    - `Movie:view` (`FUN_8117f856`, `decomp_006.c:8335`, VA `0x8117f8f8`): **already skips** (`*(uint*)(iVar3+4) & 8` -> `-1`).
    - `ComicDemo` loop (`FUN_8111fd98`, `decomp_004.c:25412`, VA `0x8111ff9c`): checks `START` (`& 8`), calls Lua `OnCancel` (`FUN_813ce8e4(...,6,...)` @ `0x8111ffb8`). `warning_a`/`title_sce*` return `2.0`, hitting `0x8111ffce: cmp r3,#2; ble 0x81120048` (`02 2b 3a dd`, ignore), vs `1` (`0x8111ffca`) -> `FUN_81105298` + `FUN_811519a8` + `puVar22[10] = 2` (`case 2 -> 5 -> FUN_811211d2 -> 8`, end).
- **Minimal hook**:
  - *Guest patch (`tools/patches60.py` format)*: `0x8111ffce` (`file_off 0x120fce`, orig `022b3add` = `cmp r3,#2; ble 0x81120048`, patch `022b00bf` = `cmp r3,#2; nop`). **Not recommended**: `Menu/title.lua` (`title`) `OnCancel` also returns `2.0` (START would close title menu), affects in-game unskippable ComicDemos, needs `gen*/` recompile + 3 presses.
  - *Recommended runtime fix (no recompile)*:
    - In `runtime/input/input.c` `put_ctrl()` (`:370-386`): scan the 6 ComicDemo slots at `0x81687f60 + i*0x70` (`slot+0x0c != 0`, `slot+0x28 == 0`, FNV-1a `slot+0x10` in `{0x17d922e3 warning_a, 0x1cd92ac2 warning_f, 0x23d3b572 warning_bp, 0x09d90cd9 warning_s, 0xbcd32e5f title_sce, 0xad721597 title_sce2}`) and movie state (`rt_r8(c,0x8168f384) && rt_r32(c,0x8168f388)==1` before `title` `0x9865b509`).
    - On fresh `PLAT_BTN_START` while any boot card/movie is active, latch `boot_skip = 1` (clear when `title` `0x9865b509` or `opening` starts, or timeout ~6s). While latched: set `rt_w32(c, slot+0x28, 2)` on active boot ComicDemo slots (or pulse `START` with `fios.c` `lua_fixup` changing `OnCancel` `2.0 -> 1.0` in `warning_a`/`title_sce`/`title_sce2` so `FUN_811519a8` also unregisters) and keep `PLAT_BTN_START` set for `Movie:view` (`0x8168f388==1`). One START press jumps straight to main menu.

## Task B: Popup Open/Close Slide Animation Jumps (`runtime/gxm/gxm_vk_draw.cpp`)
- **How popup slide positions are computed**:
  - Guest (`info_window` `decomp_016.c:13312`, `yesno_scene` `decomp_016.c:27542`, `result_window` `decomp_004.c:16091`) runs GCD `"fadein"`/`"fadeout"` keyframe tweens smoothly in 16:9 NDC (`[-1,1]`); `meta/widescreen_status.md:176-179` also shows Kaiwa tweens sliding in clip space.
- **Why it jumps in `runtime/gxm/gxm_vk_draw.cpp`**:
  1. `GR_HUD_DIALOG_EDGE` / `BACK` (`:1620-1633`, `!game && wide_bg`): hard thresholds (`y1 <= -0.55`, `x1 in [0.82,1.03]`, `w in [0.30,0.85]`) snap `off` by `+-hud_off()` (`164px` @ 2x) when a sliding/scaling pill crosses `x=+-1.03`, `y=-0.55`, or `w<0.30`; pieces drawn before the pill body use stale `g_dlg_pill_prev +- 0.05` (`:1626,1632`), splitting label/paw from pill on fast slides.
  2. `anchor_class()` + `wing` (`:1455-1472,1640`, `game`): `:1467` requires `ymax <= -0.55` and `xmin >= -1.03 && xmax <= 1.03`. When `ymax > -0.55` during vertical slide, `!font` (`:1461-1462`) snaps pill body before `FS_FONT` text; crossing `+-1.03` drops `k0` to `0`, so `:1640` (`wide marker (wings)`) snaps it `hud_off()` inward. Unmeasured paws (`:1657-1680`) fall back to `g_anc_mem` (3-frame hysteresis @ `:1669`) and lag/desync (`pill_paw.webp`).
  3. `vk_end_scene()` (`:704-725`): `WIDE_LIVE_FRAMES = 2` toggles `game` `false -> true` mid-`fadeout`, switching rules; `vk_draw_impl()` (`:1874`) scissors whenever `xm.off == hud_off()`, clipping/unclipping on each snap.
- **Smooth fix (`runtime/gxm/gxm_vk_draw.cpp`)**:
  - Keep a sticky pill-edge latch (`g_dlg_pill` / `g_dlg_bpill` + game-mode bottom pill band, held across `WIDE_UI_HOLD` and across `game` `false<->true` latch transitions): once a pill anchors left/right, relax slide bounds (`x` up to `+-1.60`, `y` across `[-1.5, 0.0]` within the latched x-band `+-0.15`, and `w >= 0.15`) so `off` stays `0` or `2*hud_off()` for the entire slide-in/out without crossing `:1640` wing-marker or box-scissor flips.
  - Only call `edge_pill_note()` while on-screen (`x0 < 1 && x1 > -1 && y1 > -1`).
  - In `:1664`, when `ep != 0` (`S.anc_last_pill`), also update `g_anc_mem[key].cls = (int8_t)ep` immediately so animated paws never revert to `0` across frames.

## Implemented (Task A)
- `runtime/core/fios.c` `lua_bootskip_fix()` (called from `fh_pread` next to `lua_fixup`, all fps builds): patches the Lua-bytecode constant `OnCancel` 2.0 -> 1.0 (`0x40000000 -> 0x3f800000`) in `ComicDemo/warning_a.lua` (+0x3b3; warning_f/bp/s dofile it), `title_sce.lua` (+0x3b3), `title_sce2.lua` (+0x3b4), size/orig-checked. Title menu / in-game comics untouched. Log: `boot skip fix: ... OnCancel 2.0 -> 1.0`.
- `runtime/input/input.c` `boot_skip_filter()` (in `put_ctrl`): a FRESH START while a boot ComicDemo slot (hashes above, slots 0x81687f60+i*0x70, +0x0c!=0, +0x28==0) or the subtitle movie is active latches; then START is PULSED (100 ms on/off - the game only reacts to a new press, a held START did nothing) until the movie has ended (`rt_mp4_live`, new counter in `runtime/media/mp4.inc.c`; the movie only counts while the `title` slot exists, so a new game's opening is not skipped), or 1.2 s after the last card when no title object exists (new game), or 14 s. `GR_BOOT_SKIP=0` disables both parts. The documented movie flags 0x8168f384/88 never changed in testing, hence the mp4 handle counter; the `title` slot is created BEFORE the logos, so it cannot be used as the release signal.
- Desktop test (save present, START at t=14 s on the warning card): warning + logo + movie skipped, title menu on screen at ~16.1 s (log `boot skip: START latched` 14.00, `released (boot sequence over)` 16.37; frame shows CONTINUE / NEW GAME / CREDITS). Without save: cards skipped, the opening (apple tree) plays normally.
