# Boss Finisher (Triangle + Prompt) & Title Continue Save-Slot Analysis

---

## A. Boss Finisher (`Touch: Finish This!` -> Triangle)

### 1. Code Waiting for Touch in the Finisher State

The boss finisher QTE is owned by a single static **`HUDFatal`** instance at **`0x816862e8`** (`DAT_816862e8`, ctor `decomp_004.c:7619-7665`, Lua API `fatalSetup/fatalStart/fatalView/fatalVisible/fatalSetPos/fatalSetRange` at `decomp_004.c:7518-7573`).

- **Touch ingestion pipeline**:
  - `sceTouchPeek` (`decomp_005.c:7871`, `FUN_81153ce8`) -> touch queue `FUN_8133bbda` / `FUN_8133b816`.
  - Front-touch dispatcher (`decomp_005.c:5486-5499`) normalizes panel coords `[0..1919] x [0..1087]` via `FUN_81153734` / `FUN_8115375c` (`decomp_005.c:5492-5494`, `(p/max)*2 - 1`) and calls vtable `+0x0c` (`FUN_8110d642`, `decomp_004.c:7452-7470`) on registered touch listeners (`DAT_81528320`, which includes `HUDFatal + 0x29c` = `0x81686584`, vtable `0x8150dafc`).
  - `FUN_8110d642` negates Y (`y_ndc = -ny`, so Y is `+1` top / `-1` bottom) and pushes a 16-byte event `{type=0 (down), x_ndc, y_ndc, finger_id}` onto the double-buffered vector at `0x81686598` (`param_5[0xac]`, swapped per frame by `FUN_8110d5f4` at `decomp_016.c:7489`).

- **Finisher wait & hit-test loop (`FUN_813b7e04`, `decomp_016.c:7821-7931`, `eboot.bin.elf` `0x813b8764..0x813b88ec`)**:
  Key `HUDFatal` fields relative to `base = 0x816862e8`:
  - `0x81686548` (`+0x260`, `u8`): `initialized` (`1` when loaded)
  - `0x8168654c` (`+0x264`, `u32`): `state` (`0` idle, `1` start, `2` fade-in, **`3` waiting for touch**, `4` ending, `5` done)
  - `0x816863b0` (`+0xc8`, `u32`): `special_btn` visibility mask (checked `== 0xffffffff` by `FUN_8111427e` at `decomp_004.c:13582` and `0x813b879a`)
  - `0x81686434` (`+0x14c`, `u8`): `in_range` (`1` when player is within `param_5[0xa6]` of boss core `0x81686570`; sets caption key at `0x81686544` (`+0x25c`) to `"common_finish"` (`0x8150deac`) when `1`, or `"common_finish_follow"` (`0x8150debc`) when `0`, `decomp_016.c:7924-7930`)
  - `0x816863b8` (`+0xd0`, `u8`): `on_screen` (`1` when boss core is in front of camera, `decomp_016.c:8157`)
  - `0x81686370` / `0x81686374` (`+0x88/+0x8c`, `float`): `FatalPnt` screen offset `((screen_x - 480) * 0.01f, (screen_y - 272) * 0.01f)` (`decomp_016.c:8144-8178`)
  - `0x81686561` (`+0x279`, `u8`): `success` flag (`1` when triggered)
  - `0x81683ec8` (`u8`): bit `3` (`& 8`) = HUD pause/mask bit (`decomp_016.c:7763`)

  At `0x813b879a..0x813b8860`, for each event `r4` in `[*(u32*)(0x81686598)+4 .. +8)`:
  1. Checks `*(u32*)0x816863b0 == 0xffffffff`, `*(u32*)0x8168654c == 3`, `*(u32*)r4 == 0` (touch-down), `*(u8*)0x81686434 != 0` (`in_range`).
  2. Hit-tests `touch_x` within `target_ndc.x ± 0.2291667` (`0x3eea2aab * 0.5`) and `touch_y` within `target_ndc.y ± 0.4044118` (`0x3f4f0f0f * 0.5`) (`±110px` around the projected boss core in `960x544`).
  3. On hit (`0x813b8862..0x813b88dc`): plays `"touchrun"` & `"whiteout"` anims, fades caption out (`FUN_811144a8`), sets `*(u8*)0x81686561 = 1` and `*(u32*)0x8168654c = 4`, plays `"sys_indicator_success"`, and calls `FUN_81104f78()` (increments `DAT_81685470`, paired with `FUN_81104f8a()` on exit at `decomp_016.c:7683` — do **not** bypass `0x813b8862` by writing `+0x264/+0x279` directly or `DAT_81685470` will underflow).

---

### 2. Button Glyphs in Message Data (`txbL`)

Prompts come from `Gravite.psarc` -> `txb/Ingame_EP_Datafile1_<LANG>.txb` (loaded via `decomp_001.c:4579-4582`, parsed by `FUN_810475f0` / `FUN_81047608` / `FUN_8104765a` at `decomp_001.c:4055-4120`, rendered by `HUDFatal` `FUN_813b8de8` -> `FUN_8117c772` / `FUN_8117c6da` -> `FUN_8117b900` at `decomp_006.c:5416-5486`).

- **Container (`txbL`)**:
  - Header (16 B): `"txbL"`, `u32 version (2)`, `u32 total_sz`, `u32 count`. (`FUN_810475f0` overwrites words `0..2` in-place with pointers to `hashes`, `offs`, `data_base = buf + 16 + count*8`; `total_sz` is never checked after load.)
  - `u32 hashes[count]` (sorted ascending **FNV-1a 32-bit**, `FUN_8114ba7c` at `decomp_004.c:61985`), then `u32 offs[count]` (byte offsets relative to `data_base`).
  - Record at `data_base + offs[i]`:
    ```c
    struct TxbRecord {
        uint16_t char_count;   // +0: UTF-8 char count (1-based for runs)
        uint16_t byte_len;     // +2: UTF-8 byte length (excl. NUL)
        uint16_t n_runs;       // +4: number of style runs
        uint8_t  align_flag;   // +6: 0x01 for centered HUD prompts
        uint8_t  extra_flag;   // +7: 0x80
        char     utf8[byte_len + 1]; // +8: NUL-terminated UTF-8
        // 0..3 pad bytes to 4-byte align: FUN_8104765a = rec + byte_len + 9 + ((4 - ((byte_len + 9) & 3)) & 3)
        struct { uint16_t start_1based, end_1based; uint8_t style_id, font_bank; uint16_t pad; } runs[n_runs];
    };
    ```
- **Button glyph encoding**:
  - `font_bank = 0x03` (byte `+5` of a run) switches to the PlayStation button-icon font; `style_id = 0x1c` is the bottom-HUD prompt style (`0x0000031c` = icon in HUD style, `0x0000001c` = normal HUD text).
  - Verified glyph characters in `txb/Ingame_EP_Datafile1_EN.txb` and `txb/UI_Datafile1_EN.txb`:
    - **`'f'` = Triangle** (`(f: Spiraling Claw)`, `Hold the k left stick up + f: Gravity Typhoon`, `...press f to use it.` with run `font_bank = 0x03`)
    - `'e'` = Circle (`e: Generate Stasis Field`, `runs=[(1,1,0x31c),(2,24,0x1c)]`)
    - `'g'` = Square (`g: Kick`, `runs=[(1,1,0x31c),(2,7,0x1c)]`)
    - `'h'` = Cross (`h: Jump`, `runs=[(1,1,0x31c),(2,7,0x1c)]`)
    - `'i'` = L, `'j'` = R (`j: Float`, `runs=[(1,1,0x31c),(2,8,0x1c)]`), `'k'` = L-stick, `'l'` = R-stick, `'m'` = SELECT.
- **Target entry (`"common_finish"`, `fnv1a = 0x4eecbfbe`)**:
  - In `txb/Ingame_EP_Datafile1_EN.txb` (`idx = 387`, file offset `0x8f5c`, 36 bytes):
    `13 00 13 00 01 00 01 80 "Touch: Finish This!\0" [01 00 13 00 1c 00 00 00]`
  - Present under the same hash `0x4eecbfbe` in all 11 language variants (`BR/CT/DE/EN/ES/FR/GB/IT/JP/KR/LA`). (Optional tutorial text `"Tap the Screen to Perform a Finisher!..."` is `0x4f681c47`.)

---

### 3. Smallest Implementation

#### Triggering with Triangle (`runtime/input/input.c`)
- **Active predicate** (same pattern as `yn_cross_filter` at `runtime/input/input.c:198-218`):
  ```c
  static int fatal_ready(const GuestCtx *c) {
      return rt_r8(c, 0x81686548u) != 0              /* initialized */
          && rt_r32(c, 0x8168654cu) == 3u            /* waiting for touch */
          && rt_r32(c, 0x816863b0u) == 0xffffffffu   /* special_btn visible */
          && rt_r8(c, 0x81686434u) != 0              /* in_range ("common_finish") */
          && (rt_r8(c, 0x81683ec8u) & 8u) == 0;      /* not paused/masked */
  }
  ```
- **In `put_ctrl` (`runtime/input/input.c:220`)**: when `fatal_ready(c)` is true, edge-detect a fresh `PLAT_BTN_TRIANGLE` press (arm when released, fire on press) and **mask `PLAT_BTN_TRIANGLE` out of `b`** while `fatal_ready(c)` holds so pressing Triangle does not also trigger a Special Attack (Spiraling Claw / Gravity Typhoon / Micro Black Hole).
- **Two trigger mechanisms** (touch continues to work in both):
  1. **Zero-ELF-patch (pure runtime in `runtime/input/input.c:329`, `touch_data`)**:
     On fresh Triangle press (when `rt_r8(c, 0x816863b8u) != 0`), latch a 2-frame synthetic front touch (e.g. `vita_id = 0x7f`) injected directly into `touch_data()`'s `SceTouchData` output (in raw panel coords, bypassing `gxm_hud_fraction`), at:
     ```c
     float tx = rt_u2f(rt_r32(c, 0x81686370u)); /* (screen_x - 480) * 0.01 */
     float ty = rt_u2f(rt_r32(c, 0x81686374u)); /* (screen_y - 272) * 0.01 */
     int px = clamp_i((int)((0.5f + tx * (100.0f / 960.0f)) * 1919.0f), 0, 1919);
     int py = clamp_i((int)((0.5f - ty * (100.0f / 544.0f)) * 1087.0f), 0, 1087);
     ```
     Because the tap is stationary it cannot trigger Evade (`decomp_005.c:5421` requires `>= 3.3 mm` drag), and it hits the `±110px` box around `FatalPnt`, running the full native `0x813b8862` success sequence.
  2. **Optional off-screen variant (tiny `EXTRA_PATCHES` entry in `tools/patches60.py`)**:
     If Triangle should also fire when the boss core is off-screen, inject the 2-frame front touch with marker `vita_id = 0x7f` (any coords) and add a 3-instruction Thumb check at `0x813b87c2` (`ldrb r0, [r4, #12]; cmp r0, #0x7f; beq 0x813b8862` via a small cave, or skip the NDC bounds checks when `id == 0x7f`) to jump straight to `0x813b8862`.

#### Changing the Prompt Text (`runtime/core/fios.c`)
- **Zero-PSARC-edit runtime patch in `runtime/core/fios.c:125` (`open_common` / `fh_pread`)**:
  - When `open_common()` opens `txb/Ingame_EP_Datafile1_*.txb` from `Gravite.psarc` (~90 KB), read the archive entry once into a malloc'd buffer on `FFh` (`f->mem`, freed on close, served by `fh_pread`).
  - Binary-search the hash table at `+0x10` (`count = *(u32*)(buf + 12)`) for `0x4eecbfbe` (`fnv1a("common_finish")`).
  - Note the new 2-run record for `"f: Finish This!"` is **40 bytes** vs the original 36 bytes:
    ```
    0f 00 0f 00 02 00 01 80   // char_count=15, byte_len=15, n_runs=2, align=0x01, flag=0x80
    "f: Finish This!\0"       // 16 bytes (already 4-byte aligned at +24)
    01 00 01 00 1c 03 00 00   // run 0: chars 1..1 ('f') -> style 0x1c, font_bank 0x03 (Triangle glyph)
    02 00 0f 00 1c 00 00 00   // run 1: chars 2..15 (": Finish This!") -> style 0x1c, font_bank 0x00
    ```
  - Because `FUN_810475f0`/`FUN_81047608` index `data_base + offs[idx]` with no bounds check on `total_sz`, **append** the new 40-byte record (4-byte aligned) at the end of `f->mem`, update `offs[idx] = old_size - (16 + count * 8)`, bump `*(u32*)(f->mem + 8)` (`total_sz`) and `f->size` by `+40`.
  - For non-EN languages (where `0x4eecbfbe` also exists, e.g. `JP`: `"タッチ：フェイタルムーブ！"`, `ES`: `"Tocar: ¡Rematar!"`), either replace everything before the first `:` / `：` with `'f'` (keeping the rest of the localized string, computing UTF-8 char count and building the same 2 runs `[1,1,0x31c]` + `[2,chars,0x1c]`), or patch EN/GB directly and handle `:`/`：` generically.

---

## B. Title -> Continue Auto-Loading Before Slot Selection

### Root Cause

1. Selecting **Title -> Continue** calls `FUN_8114f98a()` -> `FUN_8114f7fa(5, -1)` (`decomp_005.c:2527-2627`), which calls `sceSaveDataDialogInit` with `mode = 2 (LIST)`, `dispType = 2 (LOAD)`, 20 slots `0..19`.
2. `sd_Init` -> `sd_capture` (`runtime/core/stubs.c:253-281`) calls `plat_savedata_pick(2, ...)` (`android/app/src/main/cpp/platform_android.cpp:949-977`), which opens `MainActivity.showSavePicker` and returns `PLAT_PICK_PENDING`. `sd_capture` sets `g_sd_picking = 1`, `g_sd_picked = -9`, and `g_dlg_status[1] = 1` (`SCE_COMMON_DIALOG_STATUS_RUNNING`).
3. On the very next frame, the game's save-dialog state machine **`FUN_8114fcda`** (`decomp_005.c:3131-3143`) polls:
   ```c
   iVar1 = sceSaveDataDialogGetStatus();       // returns 1 (RUNNING)
   if (iVar1 < 2) {
       if (iVar1 < 1) return iVar1;
       iVar1 = sceSaveDataDialogGetSubStatus(); // BUG: returns 2 (FINISHED)!!
       if (iVar1 != 2) return iVar1;
   }
   iVar1 = sceSaveDataDialogGetResult(&local_92c);
   ```
4. **`runtime/core/stubs.c:365` hardcodes `sd_SubStatus` to `RET(2)` (`SCE_COMMON_DIALOG_STATUS_FINISHED`)**:
   ```c
   static void sd_SubStatus(GuestCtx *c) { RET(2); }
   ```
   On real Vita (`vita3k/vita3k/modules/SceCommonDialog/SceCommonDialog.cpp:1321-1327, 1342`), `substatus` stays `RUNNING (1)` while the list sub-screen is open and only flips to `FINISHED (2)` once the player chooses or cancels.
5. Because `sd_SubStatus` immediately returns `2`, `FUN_8114fcda` falls straight through to `sceSaveDataDialogGetResult()` (`decomp_005.c:3169`) while `g_sd_picking == 1` and `g_sd_picked == -9`.
6. In `sd_Result` (`runtime/core/stubs.c:300-325`):
   - `if (g_sd_mode == 2 && g_sd_list && g_sd_picked != -9)` is **false** (`g_sd_picked == -9`).
   - Execution falls into `else if (g_sd_mode == 2 && g_sd_list)` -> **auto-picks the newest existing slot by mtime (the latest autosave)** and returns `result = 0 (OK)`.
7. `FUN_8114fcda` `case 1` (`decomp_005.c:3210-3254`) saves `DAT_8168ae90 = slotId` and calls `sceSaveDataDialogContinue` (`mode = 4`, confirm "Load?"). `sd_Continue` -> `sd_capture` (`stubs.c:257-258`) overwrites `g_sd_picking = 0; g_dlg_status[1] = 2;` **without calling `plat_savedata_abort()`**, leaving the Android picker UI open on top of the game.
8. One frame later, `case 2` (`decomp_005.c:3511-3544`) auto-confirms `mode = 4`, calls `sceSaveDataDialogContinue` (`mode = 4, msgId = 5`), and spawns **`FUN_81150a6e(DAT_8168ae90)` -> `FUN_81150e5e`** (`decomp_005.c:4037, 4407`), loading the autosave in the background while the player is still looking at the picker. (Additionally, because `g_sd_picking` was cleared, later tapping a slot leaves `g_pick_state == 2` stale in `platform_android.cpp:998`.)

### Proposed Fix (`runtime/core/stubs.c`)

1. **Make `sd_SubStatus` (`runtime/core/stubs.c:365`) reflect the dialog state** (polling `plat_savedata_pick` just like `sd_Status`):
   ```c
   static void sd_poll_picker(void) {
       if (g_sd_picking && g_dlg_status[1] == 1) {
           int r = plat_savedata_pick(g_sd_pickmode, g_sd_slots, g_sd_nslots, g_sd_pickfocus);
           if (r != PLAT_PICK_PENDING) {
               g_sd_picking = 0;
               g_sd_picked = (r == PLAT_PICK_AUTO) ? -1 : r;
               g_dlg_status[1] = 2;
               RT_LOGI("savedata: platform picker answered %d", g_sd_picked);
           }
       }
   }
   static void sd_Status(GuestCtx *c)    { sd_poll_picker(); RET(g_dlg_status[1]); }
   static void sd_SubStatus(GuestCtx *c) { sd_poll_picker(); RET(g_dlg_status[1]); }
   ```
   - While the Android picker is open: `g_dlg_status[1] == 1`, so both `GetStatus` and `GetSubStatus` return `1`. `FUN_8114fcda` returns `1` (`decomp_005.c:3138`) to `FUN_81150704` (`decomp_005.c:3786`, which treats any `>= 0` as "in progress") and **waits** without calling `GetResult` or starting any load.
   - Once the player selects a slot or cancels: `g_dlg_status[1]` flips to `2`, `FUN_8114fcda` calls `GetResult`, gets the chosen `g_sd_picked` (or cancel), and only then loads that slot (or returns to Title on cancel).
   - Desktop / `GR_SAVE_PICKER=0`: `plat_savedata_pick` returns `PLAT_PICK_AUTO`, so `g_sd_picking == 0` and `g_dlg_status[1] == 2` — behavior unchanged.
2. **Defensive guards in `runtime/core/stubs.c`**:
   - In `sd_capture` (`stubs.c:257`): if `g_sd_picking` was still `1` before starting a new phase, call `plat_savedata_abort()` so the Java picker is never orphaned.
   - In `sd_Result` (`stubs.c:297`): if `g_sd_picking` is still `1`, return `0x80020403` (`SCE_COMMON_DIALOG_ERROR_NOT_FINISHED`) instead of falling through to the auto-pick newest-slot path.

---

## Implementation

- **`runtime/input/input.c`**: Added `fatal_ready()`, `fatal_triangle_filter()` (called from `put_ctrl`), and 2-frame synthetic front-panel touch injection in `touch_data()`. While `fatal_ready(c)` holds, `PLAT_BTN_TRIANGLE` is masked out of the reported buttons and a fresh press (when `on_screen` at `0x816863b8` is non-zero) latches a stationary 2-frame front touch (`vita_id = 0x7f`, avoiding collisions with active IDs) at `FatalPnt` projected to `[0..1919] x [0..1087]`, logging `finisher: Triangle -> touch at (x,y)`. Touch input continues to work normally, and `GR_FINISH_TRIANGLE=0` disables the feature.
- **`runtime/core/fios.c`**: Added `is_ingame_ep_txb()` and `txb_patch_archive()` for `txb/Ingame_EP_Datafile1_<LANG>.txb` archive files. When enabled (`GR_FINISH_TRIANGLE != 0`), loads an in-memory buffer on `FFh->mem` (freed on close), binary-searches for `0x4eecbfbe` (`"common_finish"`), replaces text before the first `:` or UTF-8 full-width `：` with `'f'`, appends the 4-byte-aligned 2-run `TxbRecord` (`[1, 1, style=0x1c, font_bank=0x03]` + `[2, char_count, style=0x1c, font_bank=0x00]`), and updates `offs[idx]`, `total_sz`, and reported file size (`file_size()` and `FFh->size`). Falls back to the original data with a warning log on any missing hash or layout check failure.
- **Build verification**: Compiled `CMakeFiles/rt_core.dir/runtime/core/fios.c.obj`, `runtime/input/CMakeFiles/rt_input.dir/input.c.obj`, `librt_core.a`, and `runtime/input/librt_input.a` in `build_pc60` with `ninja -C build_pc60 -j4` (no errors, no warnings in changed lines).

---

## Gravity slide prompt (L2+R2)

PS4-style controls (`GR_PS4_CONTROLS`, default on; Android `platform_android.cpp`, the desktop SDL layer always maps L2+R2
to the slide): the game texts that explain the gravity slide still said "hold the bottom-left and bottom-right corners of the
screen". They now show the trigger icons.

**Glyphs.** The button font `font/Gravity_Gaiji.ttf` (font_bank 3) has outlines only for `$`, `a`..`y`, `~`
(`a`=(R) `b`=(C) `c`=TM `d`=help `e`..`h` face buttons, `i` L, `j` R, `k`/`l` sticks, `m`/`n` SELECT/START, `o`..`r` D-pad arrows,
`s`..`y` HUD/touch icons, `~` paw). There is **no L2/R2 icon**, so the texts use the L / R icons followed by a plain "2"
(`i2 + j2` = "[L]2 + [R]2").

**Records** (all 11 languages carry the same hashes; one list of exact substitutions covers EN/GB/DE/FR/IT/ES/LA/BR/JP/KR/CT):

| file | hash | what | EN result |
| :-- | :-- | :-- | :-- |
| `Ingame_EP_Datafile1_*` | `0xadfc4fe6` | tutorial "Gravity Slide" | `Hold [L]2 + [R]2 at the same time\n  to slide, and tilt the PS Vita system ...` (rest unchanged) |
| `UI_Datafile1_*` | `0x7821ea03` / `0x7921eb96` / `0x7a21ed29` | Gravity Slide power-up text (normal / level cap / max) | last line `(Hold [L]2 + [R]2)` |

Other languages: the "hold both lower corners" phrase is replaced in the same place (DE `Halte zum Gleiten [L]2 + [R]2 gedrückt`,
FR `Appuie simultanément sur [L]2 + [R]2`, IT `Tieni premuti [L]2 + [R]2 per scivolare.`, ES/LA `Mantén pulsados [L]2 + [R]2`,
BR `Segure [L]2 + [R]2`, JP `[L]2 + [R]2を同時に押し続けると`, KR `[L]2 + [R]2를 동시에 계속 누르면`, CT `同時按住[L]2 + [R]2不放`; UI
records likewise in their parenthesis / first line). Records that do not contain one of the expected phrases are left as shipped
(log `text not recognized, kept original`). Not changed: the challenge descriptions (`Ingame_CM` / `MissionLog`, "If you release
one hand while tilting, you can drift") and the tilt-to-steer sentences (tilt still steers; the stick steers too in PS4 mode).

**Apple prompt** (same table, `GR_APPLE_R2`): `Ingame_EP_Datafile1_*` `0x90517705` = `fnv1a("opening_tap_message")`, the new-game
apple tree prompt "Tap the Apple" (`lua/Game/Event/opening.lua`). EN/GB -> `[R]2/tap to hit apple`; other languages get `[R]2/` in
front of their own text. Input side in `runtime/input/input.c` (`apple_r2_filter`): the AppleHandler entity (`FUN_8140d72c`) registers
a touch listener (vtable `0x8151662c`, AppleHandler+0x184) in the front-touch listener list (`*0x81528320`, begin +4 / end +8);
slot +0x08 `FUN_8140e0a8` calls the Lua `OnTouchAll` (flag +0x20 bit 2; slot +0x0c `FUN_8140def0` = `OnTouch`, bit 1), and the script
ignores the position. While such a listener is registered, a fresh R2 press (without L2) injects the finisher's 2-frame stationary
front tap at the panel centre, R2 is masked, and the Android dodge-swipe finger (platform id 9003) is dropped so one press = one tap.
Before this R2 did nothing on desktop; on Android the R2 dodge swipe probably counted as a touch by accident.

**Implementation** (`runtime/core/fios.c`): `txb_patch_archive` is now table driven (`k_txb_patches`: file kind, hash, enable
predicate, substitution list). Files: `txb/Ingame_EP_Datafile1_<LANG>.txb` and `txb/UI_Datafile1_<LANG>.txb`. Per record the
style runs are expanded to per-character attributes, the first matching substitution is applied (glyph chars marked with `\001`
get font_bank 3 and the style of the replaced text), and the runs are re-encoded. The new record is appended and `offs[idx]` /
`total_sz` updated. The finisher is the entry `{0x4eecbfbe, GR_FINISH_TRIANGLE}` with the substitution "text before ':' -> [Triangle]"
and gives byte-identical output to before (FR "Touche pour en finir !" has no colon and stays as shipped, as before).
Gates: finisher `GR_FINISH_TRIANGLE`, slide texts `GR_PS4_CONTROLS` (env unset = on, `0` = off), apple `GR_PS4_CONTROLS` and `GR_APPLE_R2`.
Offline check: an extracted copy of all 22 txb files run through the same code: 65 records patched (11 finisher minus FR, 11 tutorial,
33 UI, 11 apple), every other record byte-identical, `total_sz` equal to the new size.

**Verified on desktop (build_pc60, 60 fps):** log lines `fios txb: .../UI_Datafile1_EN.txb patched slide power-up ...` (x3) at boot and
`.../Ingame_EP_Datafile1_EN.txb patched common_finish ... "f: Finish This!"`, `... patched slide tutorial ...`, `... patched apple tap
prompt ... "j2/tap to hit apple"` at game load. Fresh New Game: the apple scene shows "[R]2/tap to hit apple" with the R icon
rendered, and R2 presses log `apple: R2 -> touch at (960,544)`; the apple falls and the intro continues. The slide tutorial and the
power-up screen themselves were not reached in a test run (they need story progress / the customize menu); they use the same
record format as the verified apple prompt.


## Pill buttons + L2/R2 glyphs (fb18)

Tester feedback 18, requests 1 and 2 (`meta/feedback_s25_18.md`). All code is in `runtime/core/fios.c` (font + txb patches) and
`runtime/input/input.c` (button actions). Nothing in `runtime/gxm` was touched.

### L2 / R2 key glyphs (`GR_PS4_CONTROLS`, default on)

`font/Gravity_Gaiji.ttf` is a plain TrueType outline font (19988 bytes, 221 glyphs, long `loca`, no composite glyphs), so there is no glyph
texture to patch: the game rasterises the outlines. `gaiji_patch()` builds a patched copy in memory when the psarc entry is opened
(and for `sceFiosFileGetSize`, which MUST report the patched size, otherwise the game reads only the first 19988 bytes and the new tables
are cut off: this was the cause of the first crashes):

* glyph `z` (gid 92, empty in the shipped font) = **L2**, glyph `Z` (gid 60, empty) = **R2**, advance 1400 like the L / R key glyphs;
* source = the shipped `i` (L key) / `j` (R key) glyph: all contours are flattened (quadratic curves sampled 3x) and re-fitted as an on-curve
  polygon with Douglas-Peucker (tolerance 3 units of 1024/em) so the result stays under the shipped `maxp` limits (207 points / 16
  contours; the new glyphs have 118 / 4 and 136 / 5 points), then the letter cut-out (contours inside x 500..900, y 100..720) is scaled to
  0.9 and moved left, and a hand-drawn "2" (43 points, our own outline in `k_two`, same weight as the letter) is cut out to its right,
  the group centred on the key. Key outline and inset frame are the shipped contours, so the style and colour match (the glyphs are
  white outlines with the letter as a hole, drawn by the game in the same colour as every other icon);
* the shipped font is not stored in the repo, the new glyphs are derived at load time; the table directory is re-pointed at appended
  `glyf` / `loca` copies and the `hmtx` entries of `z` / `Z` are set. Guarded by the exact file size 19988 and the glyph / table checks
  (any failure logs `fios font: ... patch failed` and serves the original). Log: `fios font: ... patched (L2 'z' / R2 'Z' glyphs)`.
* Offline check (PIL render of the dumped patched font): L2 and R2 render like the shipped L / R keys with "L2" / "R2" inside; every
  other glyph is byte-identical in outline (fontTools compare: 0 differences).

In txb text the new icons are written like the other button glyphs (`font_bank 3`): `z` = L2, `Z` = R2 (`TXB_G "z"` / `TXB_G "Z"` in `k_slide_subs`).

### New texts (EN / GB; `[L2]` / `[R2]` = the glyphs)

Jump while sliding in this port: the game's own gesture, an upward flick / shake of the device (the accelerometer peak-hold in
`platform_android.cpp`, "FUN_814377c0: acc_vita.z > +0.15 g"); there is no button for it. Slide = L2 + R2, steering = left stick
(`runtime/input` injects the tilt roll) or tilting the device, release one trigger while steering = drift (the game's own rule).

| record | new text |
| :-- | :-- |
| Ingame_EP `0xadfc4fe6` (slide tutorial) | `Gravity Slide` / `  Hold [L2] + [R2] at the same time to slide,` / `  and steer with the left stick or by tilting the system.` / `  Release one trigger while steering to drift.` / `  Flick the system upward to jump.` (4 body lines like the original; longest line 56 chars vs 61) |
| UI `0x7821ea03` / `0x7921eb96` / `0x7a21ed29` (power-ups) | last line `(Hold [L2] + [R2] to slide, steer with the left stick or by tilting)` (was `(Hold the bottom-left and bottom-right corners of the screen)`) |
| Ingame_EP `0x90517705` (apple) | `[R2]/tap to hit the apple` |

Other languages keep the shipped wording except that the corner-touch phrase is replaced by `[L2] + [R2]` (see the section above); the
"PS Vita" wording of the other-language tutorials was not rewritten (no translations were made).

### Pill button icons (`GR_PILL_BUTTONS`, default on)

The bottom choice bubbles are layout buttons (`btn01.gxt` = right pill, paw right; `btn02.gxt` = left pill, paw left; the middle
"Rankings" pill has its paw on the left) whose label is a txb record named by the `Label` instance key the game passes
(`FUN_81049a4e(.., "Label", "<key>")`: e.g. `yesno_yes`, `info_button_close`). The label is centred in the pill (record `align_flag` 1), so the
icon is added by padding the record: `[icon] pad label pad [2 spaces of the glyph font]` (icon at the left end, for the right pills whose
paw is on the right) or `[2 spaces] pad label pad [icon]` (icon at the right end, for the left / middle pills whose paw is on the left).
The two glyph-font spaces are exactly the advance of a face-button icon (1024 units) so the label stays centred; pad = (10.5 em - 2 em -
label width) / 2 in 0.25 em spaces, label width estimated from the DIN Round advances (`pill_text_em`, CJK 1 em). Table `k_txb_patches`
(`.pill` field), enabled by `GR_PILL_BUTTONS`, applied to all 11 languages (the original localised label is kept inside):

| key (hash) | label (EN) | icon / side |
| :-- | :-- | :-- |
| `yesno_yes` `0x5924a95b` | Yes | Cross, left end |
| `yesno_no` `0xd6d6b46f` | No | Circle, right end |
| `info_button_close` `0x3d2b5419` | Close | Cross, left |
| `info_button_next` `0x7e06845a`, `info_button_resultnext` `0x7fad9d47` | Continue | Cross, left |
| `info_button_prev` `0xa322880e`, `custom_ab_button_01` `0x8ffa1449` | Back | Circle, right |
| `info_button_retry` `0x903e1b7b` | Retry | Circle, right |
| `info_button_netranking` `0x3071c448` | Rankings | Triangle, right |
| `info_button_startexit` `0xfc629a91` | Exit | Circle, right |
| Ingame_CM `cm_start_button` `0xb433df13` | Start | Cross, left |

Not covered (different keys / not bottom choice pills): the pause menu pills (Return to Game, Return to Title, Cancel Mission, Options),
`dialog_button_*` (map list buttons), `rank_return` (Back in the rankings list), `custom_ab_next`.

### Button actions (`runtime/input/input.c`)

* Yes / No popups (the two `YesNo` window instances `0x81687b78` / `0x81687d68`, detected through the popup object as before):
  Cross = Yes (existing, writes `+0xe8`), **Circle = No** (new: writes `+0xe9`, the flag the game's own No / cancel button sets); the pressed
  button is masked while the popup is open and needs a fresh press.
* Every other pill dialog (challenge result Retry / Rankings / Continue, race Exit / Start, info cards Close / Continue / Back): the
  game has no pad handling for them (touch only; there is no existing Cross -> Continue mapping, only Cross -> Yes above), so Cross /
  Circle / Triangle inject the finisher-style 2-frame stationary front touch (`vita_id 0x7f`) at the pill: Cross = right pill, Circle = left
  pill, Triangle = middle pill (only when both side pills exist and no Yes / No popup is open). Position and "pill is open" come from the
  renderer's `gxm_hud_edge_pills()` (original 16:9 rect of each edge-anchored pill cluster, slots 0/3 left, 1/2 right, fresh within 0.25 s;
  clusters narrower than 0.28 box widths are HUD notices such as "Auto-saving" and are ignored), so the tap lands on the pill the game
  hit-tests. Because the renderer only reports pills in the widescreen edge-anchored layout, this part is inactive on a plain 16:9 screen
  (Yes / No keeps working). Outside such a dialog the buttons keep their gameplay meaning (the filter masks a button only while it fires a pill).
* `GR_PILL_BUTTONS=0` disables both the labels and the actions.

### Verification status (desktop, build_pc60)

* Verified: font patch loads (`fios font: ... patched`, no crash through a 330 s new-game run and the ruins save), the apple prompt shows the
  new R2 key icon in game (`meta/fb18_apple_r2.png`, crop `meta/fb18_apple_r2_crop.png`: "[R2]/tap to hit the apple"); glyph shapes of L2 / R2 next
  to the shipped L / R / Circle: `meta/fb18_gaiji_l2r2.png` (PIL render of the patched font); all txb patches apply (`fios txb: ... patched pill ...` x10
  per language file).
* NOT verified in game (could not be reached by script in reasonable time; see `meta/human_test_request_fb18.md`): the pill label layout
  (icon position / centred label, `PILL_TOTAL_EM`), the Yes / No Circle action, the touch-injected Cross / Circle / Triangle on the other
  pills, and the slide tutorial card text (needs the Help list or the first slide of a game).
* Lessons: the game reads fonts through `sceFiosFileGetSize` + read: any patched file must change the size reported there too (txb patches
  already did); the pause menu cannot be opened during the apple scene.

## fb19 text/pill fixes

Tester feedback 19 (`meta/feedback_s25_19.md`), items 1, 3, 5, 9, 10. Stick / float / turn code untouched. Glyphs (font_bank 3): `j` = R, `Z` = R2, `k` = left stick, `l` = right stick.

### Texts (EN / GB; `[x]` = the glyph)
| record | new text |
| :-- | :-- |
| Ingame_EP `0x90517705` (apple, item 1) | `[R]/tap to hit the apple` (was `[R2]/...`; other languages: `[R]/` in front of their own text). Only this prompt had been switched to R2 wrongly; the R2 glyph stays in the slide texts (L2 + R2 triggers). R = Vita R shoulder (the existing apple tap filter in input.c) |
| Ingame_EP `0xcafa2233` "Swipe Screen: Evade" (item 3) | `[R2] + [L-stick] or swipe screen to evade` |
| Ingame_EP `0x9e000ebc` "Swipe Screen (in the air): Evade" | `[R2] + [L-stick] or swipe screen to evade in the air` |
| Ingame_EP `0x0ea412ae` evade tutorial | `... Press [R2] + [L-stick] or swipe the screen to evade enemy attacks.` (rest unchanged, the `g` run after it is kept) |
| UI `0x3f3f415b` / `0x403f42ee` / `0x413f4481` | last line `([R2] + [L-stick] or swipe screen to evade)` |
| device wording (item 5), generic | every EN / GB record: `PS Vita system` / `PlayStation(R)Vita system` / `PlayStation Vita` / `PS Vita` -> `system` (`k_vita_subs`, one pass over all records of a `_EN.txb` / `_GB.txb` that contain "Vita" not followed by "l"; same run-offset code as the other patches). EN files: 3 records rewritten in Ingame_EP (`0x40d9eac9` float-gyro popup, `0xc948673b`, `0xd1d84f29`; the slide tutorial `0xadfc4fe6` already said "system"). Log line per file: `fios txb: ... device wording: N record(s) rewritten`. Other languages unchanged. Switch: `vita_word_enabled()` (always on) |

Other languages keep "Swipe Screen: Evade" etc. as shipped (no translations).

### Item 9: paw over the label (runtime/gxm/gxm_vk_draw.cpp, widescreen anchoring)
Tester frame (pill_paw.webp): pill, label and Cross icon were moved to the right screen edge but the paw stayed at its 16:9 position (about 90 % across the original pill = over the middle of the moved label). The paw is an animated piece with no measurable extent, so it takes the "unmeasured" path (remembered class of its key, neighbour rule with a 3-frame hysteresis) and stayed class 0. The label padding (`PILL_TOTAL_EM`) was not the cause. Fix: remember whether the last measured draw was a bottom-band pill piece (`g_anc_pill_hit` -> `S.anc_last_pill`); an unmeasured draw within 12 draws after it takes that piece's edge class at once (log with `GXM_WIDE_TRACE`: `unmeasured after pill piece -> N`). Only draws that directly follow a pill piece are affected; multi-pill layouts (paw drawn after its own bubble) keep working because they already got the same class. NOT verified in game (no such popup reachable by script).

### Item 10: touch-overlay Circle / Triangle (platform_android.cpp, input.c)
The overlay path is identical to the gamepad path: `TouchControls` -> `nativeTouchButton` -> `g_vk_buttons` -> `synth_update_locked` -> `PlatInput.buttons` (same snapshot as key events); ids 1 / 3 map to `PLAT_BTN_CIRCLE` / `PLAT_BTN_TRIANGLE`. Nothing was missing there. The tester log shows why only Cross worked: one `pill: Circle -> touch at (347,983)` in 15 min against many `pill: Cross -> touch at (1571,983)` - the renderer reports the right pill nearly always but the left one only under narrow conditions, and Triangle needs both. Fixes: (1) input.c `pill_buttons_filter`: if only one side pill is reported, the other is its mirror image (x -> -x, same y; matches the log: 1571 / 347 of 1919), so Circle / Triangle fire on every pill popup; (2) platform_android.cpp: a virtual Circle / Triangle press is held at least 90 ms (`kVkMinHoldUs`) so a quick tap cannot fall between two game polls. NOT verified on device.

### Verification
Desktop build_pc60 builds (runtime libs only, -j4, no gen units, no .genlock). Short desktop run (60 s from the title, data_smoke0190): font patch ok, txb log shows apple `j/tap to hit the apple`, evade prompts / tutorial / UI patched, `device wording: 3 record(s) rewritten`. Not verified in game: how the new texts look on screen (width of the evade line), the paw fix, the pill-button fix, the APK.
