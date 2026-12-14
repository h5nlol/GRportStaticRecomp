# FP Look Diagnosis (APK 0.19.0, Intro Subjective Segments)

## 1. FP Camera Path, Motion Field & Units
- Intro FP segments set `SetEnableSubjectiveDemoViewControl(1)` (`camMgr+0x3e=1`, `camMgr=0x81684220`) and switch `FUN_81059e00(camMgr, 4, ...)` to Mode 4 **`cam:pl_close`** (`FUN_8105a520`, update `FUN_8105e188` -> `FUN_8105ce4a` + `FUN_8105b494`, `decomp_001.c:24074-28565`).
- Motion field read: **`SceMotionState.deviceQuat`** (`+0x28`, dimensionless unit quat `{x,y,z,w}`, flat face-up `(0,0,0,+1)`), stored at `0x8168caa0` by `FUN_813df08c`. `FUN_811523dc` computes relative quat **`DAT_8168c2d0`** (`q_rel = conj(q_anchor) * deviceQuat`, `q_anchor = 0x8168c2b0`).
- In `FUN_8105ce4a` (`0x8105e044..0x8105e13a`, active when `*(u8*)(0x816846f8+0x29)!=0 && *(u8*)(0x81684220+0x3e)!=0`), **`FUN_8105c2d6(this, &out_q, this+0xa8, &DAT_8168c2d0)`** converts `q_rel` to Euler `(rx, ry, rz)` in **radians** via `FUN_8138980c(0)`, roll-derotates `(rx, ry)` by `rz`, clamps each to **`±0.43633232 rad` (`±25°`)**, builds a world-axis quat, and applies `this+0xa8 = norm(out_q) * q_lookat`.

## 2. Root Cause of Slow + Diagonal Gyro (`runtime/core/libc.c:439`)
- **Not** an axis-mapping, scale, or deadzone bug in `platform_android.cpp` or `runtime/input/input.c` (Android `TYPE_GAME_ROTATION_VECTOR`, `GR_MOTION_QUAT_MODE=1`, and `FUN_8105c2d6` are all verified correct).
- **Root cause — hard-float ABI mismatch in SceLibm `_Sin` wrapper (`runtime/core/libc.c:439`)**:
  - `FUN_8105c2d6` (`0x8105c2f2..0x8105c35e`) calls `_Sin(double rz, uint32_t qoff)` (`0x81480210`) four times to compute `cos(rz)` (`movs r0, #1`) and `sin(rz)` (`movs r0, #0`), passing `rz` in `d0` and `qoff` in **`r0`** (AAPCS-VFP hard-float):
    - Intended: `pitch = rx*cos(rz) + ry*sin(rz)`, `yaw = ry*cos(rz) - rx*sin(rz)`.
  - `runtime/core/libc.c:439` implements `m_Sin` as `dsin_q(D0, ARG(2))`, reading stale **`r2`** (soft-float assumption) instead of **`r0` (`ARG(0)`)**!
  - `FUN_8138980c` (`0x81389a66..a76`) leaves **`r2 = 0xbc846e02`** (`r2 & 3 == 2`), so ALL 4 `_Sin` calls return **`-sin(rz)`**:
    - Actual: `pitch = -(rx + ry)*sin(rz)`, `yaw = (rx - ry)*sin(rz)`.
  - At `rz = 0°` (level phone), output is **0**; at slight roll (e.g. `5°`, `sin = 0.087`), motion is **~11× slower** and strictly **45° diagonal** (`|pitch| ≈ |yaw|`) for pure pitch or pure yaw.
  - Unicorn verification on `0x8105c2d6` (`pitch=15°, roll=5°`): buggy `ARG(2)` -> `(-1.15°, +1.37°)`; fixed `ARG(0)` -> `(+14.78°, -2.53°)`.
- Sibling ABI bugs on `runtime/core/libc.c:440,442,443`: `m_FSin`, `m_Log`, `m_FLog` also read `ARG(1)`/`ARG(2)` instead of `ARG(0)` (all eboot callers pass the int flag/base in `r0`).

## 3. Centering
- At FP entry (`FUN_8105afb8` @ `0x8105b320`, and `FUN_8105ce4a` frame 1 @ `0x8105e00a`), the game calls `FUN_81152632(this+0x110)`, capturing `q_anchor = deviceQuat` (`0x8168c2b0`) so `q_rel = (0,0,0,1)` (centred on target at player's held angle).
- Edge case (`runtime/input/input.c:675-678,801`): manual `inp_recenter_motion()` (`L3+R3` / button / resume) updates `g_m.q_offset` without updating `0x8168c2b0`, jumping `q_rel` off-centre. Set a `g_m.did_recenter` flag when `need_reset` runs and write `q` to `0x8168c2b0` in `sceMotionGetState_` (also zeroing FP stick offset below).

## 4. Exact Minimal Fix — `runtime/core/libc.c:439-443`
```diff
-static void m_Sin(GuestCtx *c) { RETD(dsin_q(D0, ARG(2))); }
-static void m_FSin(GuestCtx *c) { RETF((float)dsin_q(F0, ARG(1))); }
+static void m_Sin(GuestCtx *c) { RETD(dsin_q(D0, ARG(0))); }
+static void m_FSin(GuestCtx *c) { RETF((float)dsin_q(F0, ARG(0))); }
 static double dlog_b(double x, int32_t b) { return b == 0 ? log(x) : b > 0 ? log10(x) : log2(x); }
-static void m_Log(GuestCtx *c) { RETD(dlog_b(D0, (int32_t)ARG(2))); }
-static void m_FLog(GuestCtx *c) { RETF((float)dlog_b(F0, (int32_t)ARG(1))); }
+static void m_Log(GuestCtx *c) { RETD(dlog_b(D0, (int32_t)ARG(0))); }
+static void m_FLog(GuestCtx *c) { RETF((float)dlog_b(F0, (int32_t)ARG(0))); }
```

## 5. Feeding Right Stick into FP Look (FP-Only, Zero Float/Run/Turn Stick Changes)
- **Why currently gyro-only**: In `FUN_8105ce4a`, when `*(u8*)(0x816846f8+0x29)!=0 && *(u8*)(0x81684220+0x3e)!=0`, `0x8105d3e6..0x8105d404` jumps to `LAB_8105de2e` (skipping the right-stick block `0x8105d408..0x8105de2c`) and `0x8105de72..0x8105de88` jumps to `0x8105dff0` (`FUN_8105c2d6(q_rel) * FUN_8105aa32()`). Also `FUN_81059944` masks `camMgr+0x350` if `"view_control_and_subjective"` bit `0x10` is set in `camMgr+0x378/37c`.
- **Minimal fix (`runtime/input/input.c`, inside `sceMotionGetState_`, same `q_anchor`-aware injection pattern as Gravity Slide roll at `:804-822`, no eboot patch needed)**:
  1. Detect intro FP gyro-only mode strictly:
     ```c
     static int fp_subj_active(const GuestCtx *c) {
         return rt_r32(c, 0x81684220u + 0x368u) == 4u && rt_r8(c, 0x81684220u + 0x3eu) != 0
             && rt_r8(c, 0x816846f8u + 0x29u) != 0
             && (rt_r32(c, 0x81684220u + 0x378u) & 0xfu) == 0 && (rt_r32(c, 0x81684220u + 0x37cu) & 0xfu) == 0;
     }
     ```
  2. Cache `g_m.last_rx`/`last_ry`/`last_btns` in `motion_update_locked()` (already fetches `PlatInput in`).
  3. In `sceMotionGetState_`: when `fp_subj_active(c)` is active (and `0->1` / `1->0` / `R3` / `did_recenter` resets `fp_pitch = fp_yaw = 0`), normalize `(rx-128)/127`, `(128-ry)/127` with `0.15` deadzone (optionally honoring invert bytes `0x81684064`/`0x81684065`), integrate with `dt` at `1.2 rad/s`:
     - `fp_yaw   = clampd(fp_yaw   - sx * 1.2 * dt, -0.43633232, +0.43633232);` (`rx>128` right = `-Y`)
     - `fp_pitch = clampd(fp_pitch + sy * 1.2 * dt, -0.43633232, +0.43633232);` (`ry<128` up = `+X`)
  4. Compose `q_fp = qmul(qexp(0, fp_yaw, 0), qexp(fp_pitch, 0, 0))` (zero roll) and post-multiply `q = qnorm(qmul(q, q_fp))`. If `0x8168c2b0` (`q_anchor`) changes while `fp_q_reported` is non-identity, right-multiply `0x8168c2b0` by `qconj(fp_q_reported)` (mirrors `:813-819`).
  5. Result: physical gyro and right stick both work additively within `±25°`, centred on entry/R3/recenter, frame-rate independent (30/60/120 fps), without touching any float/run/turn stick code.

## Implemented
- **libc fix verified game-wide** (`runtime/core/libc.c:439-443`, `m_Sin/m_FSin/m_Log/m_FLog` read `ARG(0)`): capstone sweep of `eboot.bin.elf` (ARM+Thumb) found 111 call sites of the four SceLibm stubs (`_Sin` 0x81480210: 6, `_FSin` 0x814800d0: 101, `_Log` 0x81480160: 2, `_FLog` 0x814801f0: 2; stubs are ARM `mvn r0,#0; bx lr`, calls are Thumb `blx`). In every one the int flag is a `movs r0,#0/#1` (hard-float: double/float in d0/s0, flag in r0); 4 `_FSin` sites (0x81334c8e, 0x81334ec2, 0x8133626c, 0x81336b38) have `movs r0,#0` further back in the same block. No caller sets the flag in r1/r2 (r1 is only used for unrelated args at 0x8126c29a/2e0/520/542). So the fix is correct for all callers.
- **Right-stick FP look** in `runtime/input/input.c` (`fp_stick_apply`, called from `sceMotionGetState_` right after the Gravity-Slide roll): `fp_subj_active()` = camMgr mode 4 (+0x368), +0x3e, 0x816846f8+0x29, flags +0x378/+0x37c &0xf == 0; stick (0.15 deadzone, rescaled) integrated at 1.2 rad/s * dt (wall clock, dt capped 0.1 s), clamped to +-25 deg, `q = q * (qexp(0,yaw,0) * qexp(pitch,0,0))`. Reset to 0 on mode entry/exit, R3 edge and recenter. If the game re-anchors (0x8168c2b0) while an offset is baked in, anchor is right-multiplied by conj(offset). Env `GR_FP_STICK=0` disables. Gyro and stick add. No float/run/turn stick code touched.
- **Section 3 recenter fix**: `g_did_recenter` is set where `need_reset` re-zeroes `q_offset`; while FP is active `sceMotionGetState_` writes the offset-free quat to 0x8168c2b0 so q_rel returns to identity.
- Sign convention (right = -Y rotation, up = +X) taken from this doc; see the report for what was verified on desktop.
- Desktop FP verification: NOT done. A 4-min new-game scripted run (taps/R1/stick) got past the apple scene into free play without ever logging `fp stick: FP subjective mode ON`, so the FP detector predicate and the stick sign convention are unverified at runtime (build compiles/links; math checked algebraically: anchor' = anchor*conj(F) gives q_rel = F afterwards).
