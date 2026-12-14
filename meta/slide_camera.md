# Gravity Slide Camera Roll Analysis

Goal: remove camera roll during Gravity Slide (PS4-style `L2+R2` controls) while keeping left-stick slide steering bit-identical.

---

## 1. Where the Injected Slide Tilt Comes From & How It Reaches the Game

1. **Trigger & stick capture (`PlatInput`)**:
   - **Android** — `android/app/src/main/cpp/platform_android.cpp`:
     - `g_slide_steer` defaults to `0.0f` (`:276, 661`), so synthesized touches stay static and steering relies solely on tilt injection.
     - `synth_touches_locked()` (`:447–462`, called from `plat_get_input()` at `:1508`): when `g_ps4_controls` is enabled and both L2 and R2 are held, emits the two bottom-corner touches (`9001` at `0.22, 0.90`, `9002` at `0.78, 0.90`) and sets:
       ```cpp
       float sx = std::clamp((static_cast<int>(out->lx) - 128) / 127.0f, -1.0f, 1.0f);
       out->slide_active = 1; out->slide_stick = sx;
       ```
   - **Desktop** — `desktop/platform_sdl.c:225–231`: sets the same `slide_active` / `slide_stick` fields (`runtime/platform.h:62–63`) when `PLAT_BTN_L2 && PLAT_BTN_R2`.

2. **Roll synthesis & `SceMotion` injection (`runtime/input/input.c`)**:
   - `g_slide_tilt_deg` defaults to `35.0f` (`GR_SLIDE_TILT_DEG`, `:38, 51`).
   - `motion_update_locked()` (`:463–476`): while `in.slide_active`, sets `target = -sx * g_slide_tilt_deg * pi/180` (else `0.0`) and exponentially smooths `g_m.roll` (`tau = 0.06 s` active, `0.15 s` on release).
   - `sceMotionGetState_()` (`:624–684`):
     - Post-multiplies the injected Z-roll into `deviceQuat` (`SceMotionState + 0x28`):
       ```c
       double roll = g_m.roll;
       if (roll != 0.0) q = qnorm(qmul(q, qexp(0, 0, roll)));
       ```
     - Also rotates `accel_out` by `rz(-roll)` (`+0x04`) and adds `roll_rate` to `angularVelocity.z` (`+0x18`, unused by gameplay).
     - Anchor guard (`:629–640`): if the game updates `q_anchor` (`0x8168c2b0`) while `|roll_reported| > 0.005`, strips `rz(-roll_reported)` from `0x8168c2b0` so the injected roll stays relative to neutral.

3. **Game motion ingestion**:
   - Per frame (`FUN_8114ec2c` -> `FUN_81153c3c`), `FUN_813df08c` calls `sceMotionGetState()` (`0x8147e900`) and stores `deviceQuat` at `0x8168caa0` (`DAT_8168c9b8 + 0xe8`).
   - `FUN_811523dc()` computes **`DAT_8168c2d0`** (`q_rel = conj(q_anchor) * deviceQuat`). Both slide steering and the slide camera read `DAT_8168c2d0`.

---

## 2. Game Code: Slide Action vs. Slide Camera

### 2.1 Camera Table & Slide Action (`PlayerActionSlide`)
- `FUN_81058df8` (`decomp_001.c:22593–22608`) maps camera indices `0..4`: `0: cam:pl_main`, `1: cam:pl_fall`, `2: cam:pl_tgtInAir`, **`3: cam:pl_slide`**, `4: cam:pl_close`.
- `FUN_81058f22` (`decomp_001.c:22820–22835`) binds index `3` (`cam:pl_slide`) to `camBlock + 0x550`, constructed by `FUN_81068368` with vtable **`0x81508c64`** *(note: `meta/gyro.md §4` mislabeled this vtable as "Gravity Falling / Flight Camera" — it is `cam:pl_slide`, and mode `3` is only selected by Slide enter)*.
  - Vtable `0x81508c64`: `+0x08` enter `0x8106851a`, **`+0x10` update `0x8106a632`**.
  - `FUN_810dbc64` (`decomp_003.c:3665`, `gen_001.c` `f_810dbc64`) dispatches slot `+0x10` indirectly via **`rt_call(c, npc)`**.
- **`PlayerActionSlide`** (vtable `0x81518390`):
  - Enter `FUN_81434d2c` (`+0x14`, `decomp_018.c:38920`): calls `FUN_81059e00(camMgr, 3, 75000)` -> activates `cam:pl_slide`.
  - Exit `FUN_81435114` (`+0x18`, `decomp_018.c:39079`): calls `FUN_81059e00(camMgr, 0, 0x927c)` -> returns to `cam:pl_main` (which never reads `DAT_8168c2d0`).
  - Update `FUN_814385a4` (`+0x1c`, `decomp_018.c:42744–42751`): copies `DAT_8168c2d0` (`q_rel`) to `*(player+4) + 0xa0`, then calls `FUN_814377c0`, `FUN_81436a6c`, `FUN_81435f48` (Slide helper).
  - Steering `FUN_81435290` (`decomp_018.c:39242–39318`, called by `FUN_814377c0` / `FUN_81435f48` / `FUN_81435c48`): rotates `(0, -1, 0)` by the copied `q_rel`, extracts `.x = +sin(roll)`, applies a `0.1` deadzone, and steers Kat.

### 2.2 Where `cam:pl_slide` Rolls the Camera (`FUN_8106a632` -> `FUN_810688ea`)
`FUN_8106a632` (`0x8106a632`) calls `FUN_81069c58(this)` then `FUN_810688ea(this, outCam)`.
- `FUN_81069c58` reads `DAT_8168c2d0` and writes `this+0x48` and `this+0x68`, but its result does not affect the view: `FUN_810688ea` never reads `this+0x68` and unconditionally overwrites `this+0x48` at `0x81068c4e` before reading it (`0x81068cc8`).
- **`FUN_810688ea`** (`0x810688ea`, `decomp_001.c:41096–41709`, `gen60s2/gen_000.c` `f_810688ea`) builds the camera `eye` (`local_1f8`), `target` (`local_1e8`), and `up` (`local_208` at `[sp+0x60]`), then writes the view matrix via `FUN_81156df2(outCam, &eye, &target, &up)` (`lookAt`, `decomp_001.c:41708`).
- At **`0x8106923a–0x8106939c`**, `FUN_810688ea` loads `DAT_8168c2d0` (`q_rel`) and computes `v = R(q_rel) * (0, 1, 0)`:
  - For Z-roll `roll`, `v = (-sin(roll), cos(roll), 0)`.
  - Pitch: `s16 = v.z * 0.75` (`0x81069356..0x81069376`) -> passed to `FUN_8138b068` (`rotX`, Unicorn-verified `[sin(θ/2), 0, 0, cos(θ/2)]`) at `0x8106941e` and `0x8106951a`. Zero for pure Z-roll.
  - **Roll**: `s21 = -v.x = +sin(roll)` (`0x8106935e: vneg.f32 s21, s2`), stored to `[sp+0x1c8]` (`0x81069372`), reloaded to `s12` (`0x81069526`), then applied directly to the camera UP vector (`[sp+0x60]`):

```asm
; FUN_810688ea (seg0 file offset 0x6a60a..0x6a61e)
8106960a: 20ef50e1  vorr     q7, q0, q0
8106960e: 28eff4ed  vmls.f32 q7, q12, q10
81069612: b0ee460a  vmov.f32 s0, s12          ; <-- s0 = roll angle (-v.x = +sin(roll))
81069616: 21f30bfc  bl       #0x8138ae30      ; q_roll = rotZ(s0) = [0, 0, sin(s0/2), cos(s0/2)]
8106961a: 9ded182b  vldr     d2, [sp, #0x60]  ; camera UP vector (local_208)
8106961e: 9ded1a3b  vldr     d3, [sp, #0x68]  ; ...rotated by q_roll -> stored back at 0x8106970a
```

Corresponding `gen60s2/gen_000.c` (`f_810688ea`):
```c
    c->vfp.s[0] = c->vfp.s[12];
    lr = 0x8106961bu;
    c->r[14] = lr;
    f_8138ae30(c);
```

At default `GR_SLIDE_TILT_DEG = 35°`, `s12 = sin(35°) = 0.5736 rad` -> **`FUN_8138ae30` rolls the camera UP vector by ±32.9°**.

**Other roll sources checked and ruled out**:
- First `bl #0x8138ae30` in `FUN_810688ea` at `0x81069004`: random high-speed camera shake (`±0.8°`, RNG `FUN_8114b768(&DAT_81689d90)` scaled by camera speed, not gyro).
- `camMgr+0x258` (`*(player+0x128)` gravity orientation) and `camMgr+0x278` (Kat's gravity-plane facing basis): no steering roll.
- `PlayerActionSlide` writes to `camMgr+0x88..0xbc`: 3D look-ahead translation offset only, no roll.
- `cam:pl_main`: does not read `DAT_8168c2d0`.

---

## 3. Proposed Fixes (Steering Untouched)

### Option A — 1-Instruction Binary Patch in `FUN_810688ea` (`cam:pl_slide`)

Zero the roll argument `s0` right before `bl #0x8138ae30` (`rotZ`). `FUN_8138ae30` only reads `s0` (`8138ae30: vdup.32 d0, d0[0]`), clobbers `q0..q3`, and returns exact identity `(0, 0, 0, 1)` for `s0 = 0.0f`.

| Field | Value |
|---|---|
| Function | `FUN_810688ea` (`cam:pl_slide` update) |
| Virtual address | `0x81069612` (Thumb-2, 4 bytes; straight-line, not a branch target, not in IT) |
| ELF file offset (`seg0 0x1000 = 0x81000000`) | `0x6a612` |
| Original bytes / insn | `b0ee460a` — `vmov.f32 s0, s12` |
| Replacement bytes / insn (30 / 60 / 120 fps) | `80ef1000` — `vmov.i32 d0, #0` |
| Recompiler C emitted (`recomp/ops_fp.py`) | `c->vfp.d[0] = UINT64_C(0x0);` |

**Unicorn verification** (`0x81069612..0x81069712`, `UP = (0, 1, 0, 0)`, `s12 = sin(35°) = 0.573576`):
- Original (`b0ee460a`): `UP -> (-0.542640, 0.839966, 0.0, 0.0)` (~32.9° roll).
- Patched (`80ef1000`): `UP -> (0.0, 1.0, 0.0, 0.0)` (exact zero roll; `d0` had NaN/garbage preloaded to confirm full clear).

**Ready-to-add `tools/patches60.py` entries** (same replacement for 60 and 120 fps; needs `SANCTIONED_REWRITES` because the mnemonic changes from `vmov.f32` to `vmov.i32`):
```python
SANCTIONED_REWRITES.update({
    0x81069612: ("vmov.f32 s0, s12", "vmov.i32 d0, #0", "vmov.i32 d0, #0"),
})
EXTRA_PATCHES += [
    ("s2x_slidecam_noroll_81069612", 0x81069612, 4, "80ef1000", "80ef1000",
     "FUN_810688ea (cam:pl_slide): zero Z-roll angle passed to rotZ (FUN_8138ae30) so slide camera stays level"),
]
```
*Note on 30 fps (`gen/`)*: `gen/` is currently recompiled without `patches_60fps.json`, so Option A only covers `gen/` if a 30 fps / common patch JSON containing `0x81069612` is also passed when generating `gen/` (only `gen_000.c` changes in each `gen*` directory).

### Option B — Runtime-Only Fix in `runtime/core/rt_imports.c` (`rt_call`)

Because `cam:pl_slide::update` (`0x8106a632`) is dispatched indirectly via `rt_call` from `f_810dbc64` (`gen_001.c`), runs sequentially on `GraviteMain` (same thread as `PlayerActionSlide::update` `0x814385a4`), and never writes `DAT_8168c2d0`, `rt_call()` (`runtime/core/rt_imports.c:269`) can intercept `(target & ~1u) == 0x8106a632u`:
1. Save the 16 bytes at `0x8168c2d0..0x8168c2dc` (`q_rel`).
2. Write identity `{0.0f, 0.0f, 0.0f, 1.0f}` (`0, 0, 0, 0x3f800000`) to `0x8168c2d0..0x8168c2dc` (or, to keep physical gyro pitch while removing roll, strip Z-roll from `q_rel`).
3. Call `fn(c)`.
4. Restore the saved 16 bytes to `0x8168c2d0..0x8168c2dc`.

### Recommendation
- **Option B (`rt_call` wrapper for `0x8106a632`)** is the smallest end-to-end change: ~10 lines in `runtime/core/rt_imports.c`, immediately covers **30 fps (`gen/`), 60 fps (`gen60s2/`), and 120 fps (`gen120/`)** with zero `gen*/` regeneration and no new 30 fps patch set, keeps steering (`0x814385a4` -> `0x81435290`) 100% bit-identical, and can be toggled via an env var if needed.
- **Option A (`0x81069612`: `b0ee460a` -> `80ef1000`)** is the cleanest static patch (1 instruction, preserves physical gyro pitch `v.z * 0.75` while zeroing only Z-roll) if the team prefers keeping all game-behaviour changes in patch JSONs and adds a shared/30 fps patch file for `gen/`.
