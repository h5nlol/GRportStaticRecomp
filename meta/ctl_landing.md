# Float Release Landing Pause (60 / 120 fps Analysis)

## Summary

Two frame-rate bugs on the float-release -> fall -> land path cause Kat to stay in the free-fall animation longer near the ground at 60/120 fps and then snap upright 2x/4x too abruptly when contact finally registers:

1. **Ground-probe raycast reach scales with frame `dt` (`FUN_8119d948` -> `FUN_8119d36a`)** — the "fall vs land" check reaches only **1/2 as far below Kat's feet at 60 fps (1/4 at 120 fps)**.
2. **Landing upright-recovery blend is hardcoded to 3 frames (`FUN_811a4376`)** — `0.100 s` at 30 fps shrinks to **`0.050 s` at 60 fps (`0.025 s` at 120 fps)**, turning the smooth landing transition into a sharp snap.

Neither fix touches float stick, general stick feel, or air-control velocity curves.

---

## Root Cause (with `file:line` / VA)

### Flow: Float release (`L`) -> Jump -> Land
- **`PlayerActionFloat::update`** (`FUN_8142abd0`, `meta/decomp/decomp_018.c:30213-30223`): pressing `L` calls `FUN_810537b4` (sets `player+0x940 = 4`) and transitions to `0x50001` (`PlayerActionJump`).
- **`PlayerActionJump::enter`** (`FUN_8142dd0c`, `meta/decomp/decomp_018.c:33095`, `0x8142dd48`): sets ground-probe lockout `S+0x4c = 15000` (`0.200 s`, tick-based — identical at 30/60/120 fps).
- **`FUN_8142f2c4`** (`meta/decomp/decomp_018.c:34521-34698`, `0x814306c8..0x81430712`): when releasing float after any gravity shift (`player+0x954 != 0`), sets free-fall anim delay `S+0x48 = DAT_81528288` (1 frame; vs `75000` = `1.0 s` when `player+0x954 == 0`, which is why the ground-hover test in `meta/attack_timing.md` §16.1 never showed the long-fall animation). On Frame 1 of `PlayerActionJump::update` (`FUN_814307e8`, `decomp_018.c:35081-35132`), `S+0x48` hits `0` and queues the long free-fall animation (`DAT_815182b8` / `DAT_815182d4`: `fall_dive`, `jump_long`, `fall_turnback`, `fall_headdown`, `jump_fall_loop`).
- **`FUN_8142e940`** (`meta/decomp/decomp_018.c:33804-33813`): once `S+0x4c == 0` and `dot(vel, up) < 0` (`decomp_018.c:35399`), calls `FUN_8119d948` every frame to decide **fall (`== 2`) vs land (`0`/`1` -> `0x60001` `PlayerActionJumpLanding`)**.

### Bug 1 — Halved/Quartered Ground-Probe Reach (`FUN_8119d948` -> `FUN_8119d36a`)
- **Location:** `meta/decomp/decomp_006.c:44010-44050` (`0x8119d95a..0x8119d98c`) and `meta/decomp/decomp_006.c:43699-43750` (`0x8119d410..0x8119d48e`).
- `FUN_8119d948` loads `&DAT_81528280` (frame `dt`: `1/30` @30, `1/60` @60, `1/120` @120) into `r2` at `0x8119d95a`/`0x8119d962` and computes:
  - `s4 = |player[0x878]| * dt` (`0x8119d966..0x8119d97c`, 1-frame vertical travel)
  - `q0 = player[0x838] * dt` (`0x8119d980..0x8119d98c`, 1-frame 3D displacement)
- `FUN_8119d36a` builds the downward ground raycast using `DAT_81697b88 = (0.025f, 0.6f)` (`decomp_006.c:46370`) and `0.7f` (`0x8119d410`/`0x8119d41c`):
  - `pos_query = char_pos + q0 + 0.1*up` (via `FUN_8119cbe2`, `decomp_006.c:43059`)
  - `ray_start = pos_query + 0.6*up = char_pos + vel*dt + 0.7*up` (`0x8119d448`)
  - `ray_len = min(|v_y|*dt + 0.7f, 1.2f)` (`0x8119d454..0x8119d468`)
  - `ray_end = ray_start - ray_len*up = char_pos + vel*dt - min(|v_y|*dt, 0.5f)*up` (`0x8119d482`)
- While falling (`v_y = -|v_y|`), vertical reach below Kat's feet (`char_pos`) is **`2 * |v_y| * dt`** (capped at `|v_y|*dt + 0.5 m`):
  - **30 fps:** `2 * |v_y| / 30` (e.g. `0.16 m` at `v_y = -2.4 m/s`, `0.25 m` at `-3.75 m/s`; matches `meta/attack_timing.md` §16.1 line 506, which measured landing detection at **`0.13 m`** above ground at 30 fps vs **`0.02 m`** at 60 fps).
  - **60 fps:** `2 * |v_y| / 60` (**half as deep**; at low drop speeds near Havok's `0.05 m` contact offset `0x3d4ccccd` @`0x8119d512`, needs 2x the fall speed before the probe reaches the floor).
  - **120 fps:** `2 * |v_y| / 120` (**quarter as deep**).
- All 6 callers of `FUN_8119d948` (`FUN_81425618`, `FUN_81427298`, `FUN_81428978`, `FUN_8142e940`, `FUN_81435f48`, `FUN_81436a6c`) are airborne-to-ground landing probes.
- **Minimal fix:** repoint `r2` at `0x8119d95a`/`0x8119d962` from `&DAT_81528280` (`0x81528280`) to **`0x814fcad0`**, an existing read-only `.rodata` float constant `0x3d088889` (`1/30.0f` = `0.033333335f`). Both `vldr s4, [r2]` (`0x8119d966`) and `vld1.32 {d0[]}, [r2]` (`0x8119d980`) then use `1/30.0f` at 60 and 120 fps, restoring the exact 30-fps probe envelope.

### Bug 2 — 3-Frame Landing Upright Blend (`FUN_811a4376`)
- **Location:** `meta/decomp/decomp_006.c:51213-51271` (`0x811a4440..0x811a4472`), called by `PlayerActionJumpLanding::enter` (`FUN_81432270`, `decomp_018.c:36394`).
- Computes the recovery blend duration for Kat's upright quaternion (`player+0xb0`) and torso/lower-body offsets (`player+0x78`, `player+0x120`) as:
  `fVar6 = ((float)DAT_81528288 / 75000.0f) * 3.0f` (`0x811a444a..0x811a446e`).
  - **30 fps:** `(2500 / 75000) * 3 = 0.100 s`
  - **60 fps:** `(1250 / 75000) * 3 = 0.050 s` (**2x faster snap**)
  - **120 fps:** `(625 / 75000) * 3 = 0.025 s` (**4x faster snap**)
- **Minimal fix:** halve/quarter the single-use `75000.0f` (`0x47927c00`) divisor at `0x811a444e` (`movt r0, #0x4792` -> `#0x4712` = `37500.0f` @60, `#0x4692` = `18750.0f` @120; `s1` is dead right after `0x811a446a: vdiv.f32 s0, s0, s1`). Keeps the blend at `0.100 s` at both 60 and 120 fps with a single `movt` immediate patch.

### Checked & Ruled Out
- `Jump::enter` `S+0x4c = 15000` (`0x8142dd48`): tick-based (`0.200 s` at all rates).
- `FUN_8142e940` `S+0x30 = 8` (`0x8142e9b4`): only runs after `> 1.0 s` fall (`S+0x3c > 75000`) and fires more often at 60 fps.
- `FUN_8119d36a` `player+0x7f4 = 0x9c4` (`decomp_006.c:43921`): no threshold reader on the landing path.
- `FUN_811a469c` `0x80c` decay (`s2x_air_vel_decay_*`): only runs for `0.133 s` when releasing with stick held; already patched.

---

## Minimal Fix (`tools/patches60.py` `EXTRA_PATCHES` format)

All three entries are pure Thumb-2 `movw`/`movt` immediate patches (verified with `patches60.verify_entry` -> `ok=True` at both 60 and 120 fps; no `SANCTIONED_REWRITES` needed):

```python
    ("s2x_land_probe_dt_lo_8119d95a", 0x8119D95A, 4, ("movw", 0xCAD0), ("movw", 0xCAD0),
     "FUN_8119d948 (air ground probe): r2 = &DAT_81528280 (frame dt) -> 0x814fcad0 (.rodata 1/30f), low half"),
    ("s2x_land_probe_dt_hi_8119d962", 0x8119D962, 4, ("movt", 0x814F), ("movt", 0x814F),
     "FUN_8119d948 (air ground probe): r2 = &DAT_81528280 -> 0x814fcad0 (.rodata 1/30f), high half (keeps 30fps reach 2*|vy|/30)"),
    ("s2x_land_upright_blend_811a444e", 0x811A444E, 4, ("movt", 0x4712), ("movt", 0x4692),
     "FUN_811a4376 (land upright blend): divisor 75000.0f -> 37500.0f (60) / 18750.0f (120) so 3-frame blend stays 0.100 s"),
```

| ID | VA | Orig | 60 fps | 120 fps |
| :-- | :-- | :-- | :-- | :-- |
| `s2x_land_probe_dt_lo_8119d95a` | `0x8119D95A` | `48f28022` (`movw r2, #0x8280`) | `4cf6d022` (`movw r2, #0xcad0`) | `4cf6d022` (`movw r2, #0xcad0`) |
| `s2x_land_probe_dt_hi_8119d962` | `0x8119D962` | `c8f25212` (`movt r2, #0x8152`) | `c8f24f12` (`movt r2, #0x814f`) | `c8f24f12` (`movt r2, #0x814f`) |
| `s2x_land_upright_blend_811a444e` | `0x811A444E` | `c4f29270` (`movt r0, #0x4792`) | `c4f21270` (`movt r0, #0x4712`) | `c4f29260` (`movt r0, #0x4692`) |
