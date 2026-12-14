# Gravity Slide Camera Twitch on Stairs / Non-Flat Surfaces

## Cause

`cam:pl_slide` (`FUN_810688ea`, `meta/decomp/decomp_001.c:40250-41710`) runs three **per-frame (no `dt`)** exponential smoothers driven directly by Kat's raw ground contact normal and surface-tilted basis (`FUN_811a1d7e`, `meta/decomp/decomp_006.c:48616-48629`):

1. **Up-orientation quat SLERP** (`decomp_001.c:40680-40698`, `0x81068b00`/`0x81068b0c`):
   `this+0x38 = normalize(slerp(this+0x38, camMgr+0x258, 0.8f))` — hardcoded `0.8f` (`0x3f4ccccd`). Rotated against `(0,1,0)` to produce camera `up`. `camMgr+0x258` is Kat's surface-aligned quat `*(player+0x128)`.
2. **Target position LERP** (`decomp_001.c:40669-40678`, `0x81068ae4-0x81068b24`):
   `desired_target = camMgr+0x1f8 + 1.0f * (camMgr+0x228) + *(camMgr+0x88)`; `target += (desired_target - target) * (*(camMgr+0x34))`.
   `camMgr+0x228` is Kat's **raw, unsmoothed Havok ground normal** (`player+0x22a0`, refreshed every grounded slide frame by `FUN_81436e24` -> `FUN_8119d86e`). On stairs/edges this vector flips sharply on every riser/tread, shifting `desired_target` by up to ~1 m; flat ground has constant normal so it stays calm.
3. **Eye position LERP** (`decomp_001.c:40848-40854`, `0x81068de8-0x81068e24`):
   `desired_eye = target + R(rotX(-10°) * camMgr+0x278) * (0,0,4.0f) + *(camMgr+0x88)`; `eye += (desired_eye - eye) * (*(camMgr+0x38))`.
   The 4 m lever arm amplifies both target jumps and surface-pitch changes in `camMgr+0x278` (derived directly from `*(player+0x128)`).

`PlayerActionSlide` writes `camMgr+0x34 = 0.8f` and `camMgr+0x38 = 0.8f` (grounded) or `0.97f` (airborne) at 7 sites. `camMgr+0x34` and `+0x38` are **only read by `cam:pl_slide` (`FUN_810688ea`)** and never touch steering (`FUN_81435290`) or slide physics (`FUN_81436e24`).

Because `x += (target - x) * t` has per-frame retention `k = 1 - t`:
- At 30 fps (`t = 0.8`, `k = 0.2`): 80% convergence per 1/30 s.
- At 60 fps (unpatched): `1 - 0.2^2 = 96%` per 1/30 s (2× stiffer — snaps to every 1-frame stair-edge normal spike).
- At 120 fps (unpatched): `1 - 0.2^4 = 99.84%` per 1/30 s (effectively unsmoothed).

Scaling formula matching `k' = k^(30/fps)`: **`t' = 1 - (1 - t)^(30/fps)`**.

| Orig `t` (30 fps) | `k = 1-t` | 60 fps `t'` (hex) | 120 fps `t'` (hex) | Role |
|---|---|---|---|---|
| `0.8f` (`0x3f4ccccd`) | `0.2` | `0.5527864` (`0x3f0d8369`) | `0.3312597` (`0x3ea99adf`) | Up-quat slerp + grounded target/eye lerp (`+0x34`, `+0x38`) |
| `0.97f` (`0x3f7851ec`) | `0.03` | `0.8267950` (`0x3f53a8d6`) | `0.5838210` (`0x3f15754a`) | Airborne eye lerp (`+0x38`) |

## Exact Patch Sites (8 `movw`/`movt` pairs, immediate-only)

All destination registers are verified dead immediately after their single consumer (no `SANCTIONED_REWRITES` needed).

| # | Function (`file:line`) | `movw` VA | `movt` VA | Orig | Target |
|---|---|---|---|---|---|
| 1 | `FUN_810688ea` (`decomp_001.c:40680-40683`) | `0x81068b00` (`r7`) | `0x81068b0c` (`r7`) | `0.8f` | Up-quat slerp (`this+0x38`) |
| 2 | `FUN_81434d2c` (`decomp_018.c:38952-38953`) | `0x81434f06` (`r3`) | `0x81434f0c` (`r3`) | `0.8f` | `camMgr+0x34, +0x38` (slide enter) |
| 3 | `FUN_81435f48` (`decomp_018.c:40572-40573`) | `0x81436080` (`r3`) | `0x81436084` (`r3`) | `0.8f` | `camMgr+0x34, +0x38` (grounded A) |
| 4 | `FUN_81435f48` (`decomp_018.c:40470-40471`) | `0x81436662` (`r3`) | `0x81436666` (`r3`) | `0.8f` | `camMgr+0x34, +0x38` (grounded B) |
| 5 | `FUN_81436a6c` (`decomp_018.c:40637`) | `0x81436a9c` (`r1`) | `0x81436aa0` (`r1`) | `0.97f` | `camMgr+0x38` (airborne) |
| 6 | `FUN_81436a6c` (`decomp_018.c:40790-40791`) | `0x81436dda` (`r3`) | `0x81436dde` (`r3`) | `0.8f` | `camMgr+0x34, +0x38` (landing) |
| 7 | `FUN_814377c0` (`decomp_018.c:42274`) | `0x81438530` (`r1`) | `0x81438534` (`r1`) | `0.8f` | `camMgr+0x34` (jump launch) |
| 8 | `FUN_814385a4` (`decomp_018.c:42734-42735`) | `0x81438c5a` (`ip`) | `0x81438c62` (`ip`) | `0.8f` | `camMgr+0x34, +0x38` (slide update) |

### Secondary per-frame constants in `FUN_810688ea` (optional, minor)
- `0x81069138` / `0x81069160` (`r0`, `0.1f` = `0x3dcccccd`): high-speed camera shake quat slerp (`this+0x78`) -> `0.0513167` (`0x3d523176`) @60 / `0.0259963` (`0x3cd4f619`) @120.
- `0x810691b2` / `0x810691b6` (`r0`, `0.2f` = `0x3e4ccccd`): speed-lag scalar lerp (`this+0x98`) -> `0.1055728` (`0x3dd8368f`) @60 / `0.0542584` (`0x3d5e3e0c`) @120.
- `0x8106985a` (`r0`, `movt` only; `0x81069852` `movw #0xfa35` unchanged): `-8°` (`-0.1396263` rad, `0xbe0efa35`) downhill camera-occlusion pitch step (`decomp_001.c:41502-41521`) -> `-4°` (`0xbd8efa35`) @60 / `-2°` (`0xbd0efa35`) @120.

## Minimal Fix (`tools/patches60.py`)

Add an `_lpair` helper next to `_kpair` (`tools/patches60.py:421`) and append to `EXTRA_PATCHES`:

```python
def _lpair(pid, lo_va, hi_va, t, what):
    import struct as _st
    t32 = _st.unpack("<f", _st.pack("<f", t))[0]
    k = 1.0 - t32
    h60 = _st.unpack("<I", _st.pack("<f", 1.0 - k ** 0.5))[0]
    h120 = _st.unpack("<I", _st.pack("<f", 1.0 - k ** 0.25))[0]
    return [
        (pid + "_lo_%08x" % lo_va, lo_va, 4, ("movt", h60 & 0xFFFF), ("movt", h120 & 0xFFFF), what + " (1-(1-t)^(30/fps), low half)"),
        (pid + "_hi_%08x" % hi_va, hi_va, 4, ("movt", h60 >> 16), ("movt", h120 >> 16), what + " (high half)"),
    ]

EXTRA_PATCHES += (
    _lpair("s2x_slidecam_up_slerp", 0x81068B00, 0x81068B0C, 0.8,
           "FUN_810688ea (cam:pl_slide): up-quat slerp 0.8 -> 0.55279 / 0.33126")
    + _lpair("s2x_slidecam_enter_lerp", 0x81434F06, 0x81434F0C, 0.8,
             "FUN_81434d2c (Slide enter): camMgr+0x34/+0x38 target/eye lerp 0.8 -> 0.55279 / 0.33126")
    + _lpair("s2x_slidecam_gndA_lerp", 0x81436080, 0x81436084, 0.8,
             "FUN_81435f48 (Slide grounded A): camMgr+0x34/+0x38 lerp 0.8 -> 0.55279 / 0.33126")
    + _lpair("s2x_slidecam_gndB_lerp", 0x81436662, 0x81436666, 0.8,
             "FUN_81435f48 (Slide grounded B): camMgr+0x34/+0x38 lerp 0.8 -> 0.55279 / 0.33126")
    + _lpair("s2x_slidecam_air_eye_lerp", 0x81436A9C, 0x81436AA0, 0.97,
             "FUN_81436a6c (Slide airborne): camMgr+0x38 eye lerp 0.97 -> 0.82680 / 0.58382")
    + _lpair("s2x_slidecam_land_lerp", 0x81436DDA, 0x81436DDE, 0.8,
             "FUN_81436a6c (Slide landing): camMgr+0x34/+0x38 lerp 0.8 -> 0.55279 / 0.33126")
    + _lpair("s2x_slidecam_jump_tgt_lerp", 0x81438530, 0x81438534, 0.8,
             "FUN_814377c0 (Slide jump launch): camMgr+0x34 target lerp 0.8 -> 0.55279 / 0.33126")
    + _lpair("s2x_slidecam_upd_lerp", 0x81438C5A, 0x81438C62, 0.8,
             "FUN_814385a4 (Slide update): camMgr+0x34/+0x38 lerp 0.8 -> 0.55279 / 0.33126")
    # Optional secondary cam:pl_slide per-frame constants:
    + _lpair("s2x_slidecam_shake_slerp", 0x81069138, 0x81069160, 0.1,
             "FUN_810688ea (cam:pl_slide): high-speed shake quat slerp 0.1 -> 0.05132 / 0.02600")
    + _lpair("s2x_slidecam_lag_lerp", 0x810691B2, 0x810691B6, 0.2,
             "FUN_810688ea (cam:pl_slide): speed-lag scalar lerp 0.2 -> 0.10557 / 0.05426")
    + [("s2x_slidecam_downhill_pitch_8106985a", 0x8106985A, 4, ("movt", 0xBD8E), ("movt", 0xBD0E),
        "FUN_810688ea (cam:pl_slide): downhill occlusion pitch step -8 deg -> -4 / -2 deg per frame")]
)
```

**Steering impact**: Zero — `FUN_81435290` (slide steering), `FUN_81436e24` (surface-following physics), and all stick/gyro inputs are completely untouched.
