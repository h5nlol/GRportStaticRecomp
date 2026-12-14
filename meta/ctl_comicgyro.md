# ComicDemo Gyro Snap-Back Analysis (`SceMotion` / `input.c`)

**Scope:** Analysis only (no edits to runtime code, no builds). Sources inspected:
- `runtime/input/input.c:423-793`
- `meta/decomp/` (`decomp_000.c`, `decomp_004.c`, `decomp_005.c`, `decomp_014.c`, `decomp_016.c`, `decomp_017.c`, `decomp_018.c`, `decomp_020.c`)

---

## 1. Complete `SceMotion` Surface Used by Gravity Rush

From `meta/decomp/decomp_020.c:42917-42987`, Gravity Rush (`PCSA00011`) imports **only 4** functions from `SceMotion` (NID `0xDC571B3F`):

| Function | NID | Call sites in binary |
|---|---|---|
| `sceMotionSetTiltCorrection` | `0xAF09FCDB` | Called **once** at startup with arg `1` (`meta/decomp/decomp_017.c:38`, `FUN_813df054`) |
| `sceMotionStartSampling` | `0x28034AC9` | Called **once** at startup (`meta/decomp/decomp_017.c:40`, `FUN_813df054`) |
| `sceMotionReset` | `0x0FD2CDA2` | Called **once** at startup (`meta/decomp/decomp_017.c:41`, `FUN_813df054`) |
| `sceMotionGetState` | `0xBDB32767` | Called **once per frame** (`meta/decomp/decomp_017.c:153`, `FUN_813df08c`) |

**Not imported anywhere in the binary:** `sceMotionGetSensorState`, `sceMotionGetBasicOrientation`, `sceMotionRotateYaw`, `sceMotionSetAngleThreshold`, `sceMotionSetDeadband`, `sceMotionSetGyroBiasCorrection`, `sceMotionStopSampling`.

### Fields of `SceMotionState` read by `FUN_813df08c` (`meta/decomp/decomp_017.c:153-345`)

`FUN_813df08c` calls `sceMotionGetState(auStack_258)` (`:153`), ignores its return value, and extracts **only three fields**:
1. **`deviceQuat`** (`+0x28..+0x34` = `local_230, local_22c, local_228, local_224`) -> stored as `(x, y, z, w)` at `input+0xe8..0xf4` (`:281-290`), with Euler angles derived from it at `input+0xf8..0x104` (`:154-334`, unread).
2. **`acceleration`** (`+0x04..+0x0c` = `local_254, local_250, local_24c`) -> stored at `input+0x108..0x114` (`:335-339`).
3. **`angularVelocity`** (`+0x10..+0x18` = `local_248, local_244, local_240`) -> stored at `input+0x118..0x124` (`:340-345`).

**Never read by the game:** `timestamp` (`+0x00`), `rotationMatrix` (`+0x38`), `nedMatrix` (`+0x78`), `basicOrientation` (`+0xbc`), `hostTimestamp` (`+0xc8`).

Global accessors (`meta/decomp/decomp_017.c:431-435` `FUN_813df714`, `meta/decomp/decomp_000.c:5172-5177` `FUN_81003da2`, `meta/decomp/decomp_005.c:5676-5713`):
- `FUN_81152274()` -> `deviceQuat` (`*(input + 0xe8)`)
- `FUN_81152282()` -> `acceleration` (`*(input + 0x108)`) — used only by debug overlay (`decomp_005.c:5751`) and gameplay shake detection (`decomp_018.c:42014`)
- `FUN_81152290()` -> `angularVelocity` (`*(input + 0x118)`) — used only by debug overlay (`decomp_005.c:5770`)

---

## 2. How ComicDemo Reads and Applies Motion

ComicDemo (`DAT_81687f60`, 6 slots of `0x70` bytes) reads **only `deviceQuat`** via `FUN_81152274()` and **never** calls `sceMotionReset` or `sceMotionRotateYaw` per page or on any threshold.

1. **Reference quaternion capture (`q_ref_conj` at `slot + 0x58` / `puVar22 + 0x16` / `DAT_81687fb8`):**
   - Stores `conj(deviceQuat) = (-x, -y, -z, +w)` at:
     - Comic open: `FUN_81118ffe` (`meta/decomp/decomp_004.c:18187-18192`)
     - Scripted page jump (`puVar22[9] != -1`): `FUN_8111fd98` (`meta/decomp/decomp_004.c:25324-25334`)
     - Page turn (`iVar23 == 3`) or touch-zoom (`FUN_8115135c(puVar22, ..., 1) != 0`): `FUN_8111fd98` (`meta/decomp/decomp_004.c:25455-25488`), where it also passes `local_90 = 0, local_88 = 0` so `FUN_813d0154` (`meta/decomp/decomp_016.c:30596-30613`) SLERPs `param_1 + 0xb8` smoothly back to identity `(0, 0, 0, 1)` at `t = 0.2/frame` via `FUN_81389c18`.

2. **Per-frame relative quaternion (`q_rel`):**
   - `FUN_8111fd98` (`meta/decomp/decomp_004.c:25489-25553`) reads `q = FUN_81152274()` and computes:
     ```
     q_rel = q_ref_conj * deviceQuat = conj(q_ref) * deviceQuat
     ```
   - Passed into `FUN_81121884` (`meta/decomp/decomp_004.c:26837`) -> `FUN_813d0154` (`meta/decomp/decomp_016.c:30606-30615`), which writes `q_rel` directly to `param_1 + 0xb8` (whenever `*(char*)(param_1 + 0x19d) != 0` and `q_rel != (0,0,0,0)`).

3. **Camera tilt clamping & reconstruction (`FUN_813cfc90`, `meta/decomp/decomp_016.c:29864-30058`, called at `:31140`):**
   - Reads `q_rel` from `param_4` (`param_1 + 0xb8`):
     - `x' = clamp(q_rel.x, -DAT_816ac208, +DAT_816ac208)` (`:29924-29928`), where `DAT_816ac208 = sinf(0.19634955f) = sin(pi/16) ≈ 0.19509032f` (±22.5° max tilt; `FUN_812464a0` at `meta/decomp/decomp_009.c:17384-17420` is `sinf`, called at `decomp_016.c:29920`).
     - `y' = clamp(q_rel.y, -DAT_816ac208, +DAT_816ac208)` (`:29929-29933`).
     - `z  = q_rel.z` (unclamped, `:29936`).
     - **`q_rel.w` is DISCARDED** and reconstructed as:
       ```c
       w' = (float)sqrt((double)(1.0f - (x'*x' + y'*y' + z*z)));  // ALWAYS >= 0!
       ```
       (`meta/decomp/decomp_016.c:29959-29976`).
   - Conjugates by panel base camera quaternion `q_cam` (`param_3`): `q_out = q_cam * (x', y', z, w') * conj(q_cam)` (`:29977-30057`).
   - `FUN_813d0154` (`:31141-31293`) rotates the panel camera eye offset and up vector around the panel pivot by `q_out`.
   - *(Note: two 3D UI/menu parallax widgets at `meta/decomp/decomp_017.c:30040,30485,30540` `FUN_813fa338` and `:34278,34723,34778` `FUN_813fe08c` use the same `conj(q_ref) * deviceQuat` pattern and also benefit from S³ sign continuity.)*

---

## 3. Ruled-Out Hypotheses

Every one of these was verified to have **zero** effect on ComicDemo:
- **`basicOrientation` / `sceMotionGetBasicOrientation`:** Not imported; `SceMotionState.basicOrientation` (`+188`) never read.
- **`rotationMatrix` / `nedMatrix`:** Never read by `FUN_813df08c`.
- **`timestamp` / `hostTimestamp` / return code:** Never read or checked by `FUN_813df08c`.
- **`sceMotionReset` / `sceMotionRotateYaw` / `sceMotionSetAngleThreshold`:** Only `sceMotionReset` is imported and it is called once at startup (`decomp_017.c:41`).
- **`deadband` (`input.c:545`) / gyro bias (`input.c:534-538`) / `acceleration` / `angularVelocity`:** ComicDemo never reads `acceleration` or `angularVelocity`; deadband/bias do not run on the `in.has_quat` fast path (`input.c:549-561`).
- **Quaternion component order / frame convention (`device->world`):** `input.c:726` writes `(x, y, z, w)` at `+40..+52` and `g_m.q` maps `device -> world`, matching `conj(q_ref) * deviceQuat` in both gameplay (`decomp_005.c:5904-5981`) and ComicDemo (`decomp_004.c:25489-25553`).
- **`g_quat_mode == 0` 180° Z offset (`input.c:675`):** Constant left-multiplier cancels in `conj(off * q_ref) * (off * q) = conj(q_ref) * q`.
- **Gravity Slide anchor patch (`input.c:683-694`):** Only modifies gameplay's `0x8168c2b0`, and only when `fabs(g_m.roll_reported) > 0.005`.

---

## 4. Root Causes in `runtime/input/input.c` (and Cross-Check Note)

Because ComicDemo reads **only** `deviceQuat` and computes `q_rel = conj(q_ref) * deviceQuat` with `q_ref` fixed for the lifetime of a page, any snap/pull-back driven by `SceMotion` emulation must come from `g_m.q` in `motion_update_locked()` (`runtime/input/input.c:492-597`). Three concrete bugs exist in `runtime/input/input.c`:

### Cause 1 (Primary — `runtime/input/input.c:549-560`): Missing quaternion hemisphere sign continuity on Android `TYPE_GAME_ROTATION_VECTOR` fast-path
- **File:line:** `runtime/input/input.c:549-556`
  ```c
  Quat q_in = { in.quat[3], in.quat[0], in.quat[1], in.quat[2] };
  q_in = qnorm(q_in);
  if (g_m.need_reset) {
      g_m.q_offset = g_m.tilt ? compute_yaw_zero_offset(q_in) : qconj(q_in);
      g_m.need_reset = 0;
  }
  g_m.q = qnorm(qmul(g_m.q_offset, q_in));
  ```
- **Why it breaks ComicDemo (and not gameplay):**
  - Android's `TYPE_GAME_ROTATION_VECTOR` canonicalizes `in.quat[3] >= 0` (`cos(theta/2) >= 0`). Whenever the device crosses `q_in.w == 0` (any 180° boundary relative to the arbitrary boot-time sensor frame), Android discontinuously negates all 4 components (`q_in -> -q_in`), which flips `g_m.q -> -g_m.q` and `q_rel -> -q_rel`.
  - Real PS Vita `deviceQuat` is integrated continuously on S³, so `dot(q_t, q_{t-1}) > 0` always.
  - **Gameplay** (`decomp_005.c:5904-5981`, `decomp_001.c`) applies `q_rel` via quadratic rotation `q_rel * v * conj(q_rel)`, which is 100% invariant to `q -> -q`.
  - **ComicDemo** (`FUN_813cfc90`, `meta/decomp/decomp_016.c:29924-29976`) **discards `q_rel.w`** and computes `w' = +sqrt(1 - x'^2 - y'^2 - z^2)`. A sign flip `q_rel -> -q_rel` turns `(x', y', z, +w')` into `(-x', -y', -z, +w') = conj(q_clamped)` — snapping the panels across center to the opposite tilt.

### Cause 2 (Primary when `g_gyro_sens != 1.0` or `g_gyro_invert != 0` or `!in.has_quat` — `runtime/input/input.c:549, 585-594`): Fallback integrator's `g_m.tilt` accelerometer correction pulls `g_m.q` back against scaled/inverted gyro
- **File:line:** `runtime/input/input.c:549` and `runtime/input/input.c:586-593`
  ```c
  if (in.has_motion && in.has_quat && fabsf(g_gyro_sens - 1.0f) < 1e-4f && g_gyro_invert == 0) { ... }
  /* Fallback gyro+accel integrator */
  ...
  if (dt > 0) {
      g_m.q = qnorm(qmul(g_m.q, qexp(w[0]*dt, w[1]*dt, w[2]*dt)));
      if (g_m.tilt && in.has_motion && an > 0.85 && an < 1.15) {
          ...
          double kp = 0.5;
          g_m.q = qnorm(qmul(g_m.q, qexp(e[0]*kp*dt, e[1]*kp*dt, e[2]*kp*dt)));
      }
  }
  ```
- **Why it makes panels tilt then pull/snap back:**
  - If the user has **any** non-default gyro sensitivity (`g_gyro_sens != 1.0f`) or axis inversion (`g_gyro_invert != 0`), line `549` drops off the hardware-fused `in.quat` fast-path into the raw gyro+accel fallback integrator.
  - Because `FUN_813df054` (`decomp_017.c:38`) sets `g_m.tilt = 1` permanently, lines `587-593` continuously pull `g_m.q` back toward raw `g_m.accel_spec`:
    - With `g_gyro_sens > 1.0`, panels tilt further during motion and then drift back toward `1.0x` tilt.
    - With `g_gyro_invert != 0`, gyro tilts one direction and accel pulls `g_m.q` **all the way back across 0°** to the opposite side.
    - If `in.accel` is unpopulated/default `(0,0,1)` (`an == 1.0`) or axis-mismatched with `in.gyro`, accel pulls `g_m.q` **all the way back to flat/initial position** whenever the phone moves.

### Cause 3 (`runtime/input/input.c:500-503`): Re-triggering `g_m.need_reset` if `in.has_motion` ever drops to `0` and returns to `1`
- **File:line:** `runtime/input/input.c:500-503`
  ```c
  if (!g_m.was_have_motion && in.has_motion) {
      g_m.need_reset = 1;
      g_m.last_sensor_ts_us = 0;
  }
  ```
- If `get_input(&in)` ever returns `in.has_motion == 0` transiently (e.g. sensor hiccup or per-event clearing) and then `1` when the phone moves, line `501` sets `g_m.need_reset = 1`, which recomputes `g_m.q_offset = compute_yaw_zero_offset(q_in)` (`:553`) or `motion_reset_locked()` (`:566`) — **instantly snapping `g_m.q` yaw back to 0° (initial horizontal position)** while ComicDemo's `q_ref` stays pinned to the old yaw=0!
- Latching first-motion initialization (only setting `need_reset = 1` the *first* time `in.has_motion` becomes `1`, never on subsequent `0 -> 1` flickers) prevents spurious yaw snaps.

### Out-of-scope verification note (outside `input.c:423-800`)
Because our read scope is restricted to `input.c:423-800` and `meta/decomp/`, if the snap-back persists after applying the minimal `input.c` fixes below, check two external inputs that feed directly into the proven ComicDemo pipeline:
1. **Touch-zoom re-anchor (`meta/decomp/decomp_004.c:25455-25488`):** Any spurious `sceTouchPeek(1)` (rear touchpad) hit sets `bVar14 = true`, which re-anchors `puVar22 + 0x16` AND sends `q_rel = (0,0,0,0)` -> `FUN_813d0154` (`decomp_016.c:30596-30613`) smoothly SLERPs the panels back to their initial position at `0.2/frame`.
2. **`get_input()` (`PlatInput` producer):** Verify `in.has_motion` stays `1` continuously once started, `in.motion_epoch` is not bumped on orientation/surface callbacks, and `in.accel` uses the same screen axes as `in.gyro` when on the fallback integrator.

---

## 5. Exact Minimal Code Change in `runtime/input/input.c`

Three surgical, low-risk changes in `motion_update_locked()` (`runtime/input/input.c`), preserving gameplay gyro aiming behavior:

1. **Hemisphere sign continuity on `has_quat` fast-path (`input.c:556`):** Ensure `dot(q_new, g_m.q) >= 0` so `deviceQuat` never jumps from `+q` to `-q` when Android `TYPE_GAME_ROTATION_VECTOR` crosses `w == 0` (fixes `FUN_813cfc90` tilt inversion/snap; 100% no-op for gameplay's quadratic vector rotations).
2. **Do not let `g_m.tilt` accel pull-back fight non-unity `g_gyro_sens` or `g_gyro_invert` (`input.c:587`):** Only apply the `kp = 0.5` accel tilt correction when `fabsf(g_gyro_sens - 1.0f) < 1e-4f && g_gyro_invert == 0`.
3. **Latch first-motion reset (`input.c:472, 500-503`):** Only auto-reset on the *very first* `in.has_motion` arrival (never re-zero yaw if `in.has_motion` transiently flickers `0 -> 1`).

```diff
--- a/runtime/input/input.c
+++ b/runtime/input/input.c
@@ -470,7 +470,7 @@
     uint64_t last_us, ts_us, last_sensor_ts_us; uint32_t counter;
     double gyro_raw[3], gyro[3], accel_spec[3];   /* latest, screen axes */
-    int have_motion, was_have_motion, last_epoch, need_reset;
+    int have_motion, ever_had_motion, last_epoch, need_reset;
     double roll, roll_prev, roll_rate;    /* injected Gravity Slide roll (rad, CCW about screen normal), previous value, d/dt */
     double roll_reported;                 /* roll that was baked into the deviceQuat of the last sceMotionGetState */
@@ -497,15 +497,15 @@
     g_m.last_us = t;
     if (wall_dt > 0.1) wall_dt = 0.1;
 
-    if (!g_m.was_have_motion && in.has_motion) {
+    if (!g_m.ever_had_motion && in.has_motion) {
+        g_m.ever_had_motion = 1;
         g_m.need_reset = 1;
         g_m.last_sensor_ts_us = 0;
     }
     if (in.motion_epoch != 0 && in.motion_epoch != g_m.last_epoch) {
         g_m.last_epoch = in.motion_epoch;
         g_m.need_reset = 1;
     }
-    g_m.was_have_motion = in.has_motion;
     g_m.have_motion = in.has_motion;
 
@@ -553,7 +553,12 @@
             g_m.q_offset = g_m.tilt ? compute_yaw_zero_offset(q_in) : qconj(q_in);
             g_m.need_reset = 0;
         }
-        g_m.q = qnorm(qmul(g_m.q_offset, q_in));
+        Quat q_new = qnorm(qmul(g_m.q_offset, q_in));
+        /* Preserve S^3 sign continuity: Android GAME_ROTATION_VECTOR enforces w>=0 and
+         * flips q->-q across w=0, which inverts ComicDemo FUN_813cfc90 (discards q_rel.w). */
+        if (q_new.w*g_m.q.w + q_new.x*g_m.q.x + q_new.y*g_m.q.y + q_new.z*g_m.q.z < 0.0) {
+            q_new.w = -q_new.w; q_new.x = -q_new.x; q_new.y = -q_new.y; q_new.z = -q_new.z;
+        }
+        g_m.q = q_new;
         if (in.motion_ts_us > 0) g_m.last_sensor_ts_us = in.motion_ts_us;
         g_m.ts_us = in.motion_ts_us ? in.motion_ts_us : t;
         g_m.counter++;
@@ -584,7 +589,7 @@
     }
     if (dt > 0) {
         g_m.q = qnorm(qmul(g_m.q, qexp(w[0]*dt, w[1]*dt, w[2]*dt)));
-        if (g_m.tilt && in.has_motion && an > 0.85 && an < 1.15) {
+        if (g_m.tilt && in.has_motion && fabsf(g_gyro_sens - 1.0f) < 1e-4f && g_gyro_invert == 0 && an > 0.85 && an < 1.15) {
             double up[3] = { 0, 0, 1 }, est[3], a[3] = { g_m.accel_spec[0]/an, g_m.accel_spec[1]/an, g_m.accel_spec[2]/an };
             qrot_inv(g_m.q, up, est);
             double e[3] = { a[1]*est[2] - a[2]*est[1], a[2]*est[0] - a[0]*est[2], a[0]*est[1] - a[1]*est[0] };
```

### Impact on Gameplay Gyro Aiming
- **Fast-path (`g_gyro_sens == 1.0, g_gyro_invert == 0`):** Zero change to gameplay aiming (gameplay rotates vectors via `q_rel * v * conj(q_rel)`, which is identical for `+q` and `-q`).
- **Fallback path (`g_gyro_sens != 1.0` or `g_gyro_invert != 0`):** Eliminates accel tilt correction fighting the user's sensitivity/inversion setting in both comics and gameplay; pure gyro integration tracks sensitivity/inversion cleanly without pulling back.
- **First-motion latch:** Identical at startup; prevents yaw snaps if `in.has_motion` ever transiently drops to `0`.
