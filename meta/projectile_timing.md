# Enemy projectile speed at 60 / 120 fps (S25 feedback #9, item 2) - static analysis + patches

Status: static only (game not run). `tools/patches60.py` extended, `meta/patches_60fps.json` / `meta/patches_120fps.json` regenerated
(225/225 verified each: 219 old + 6 new, 0 rejected, none of the 219 old entries changed). `gen*/` NOT regenerated, nothing built, nothing committed.

## 1. Verdict

Enemy bullets are NOT time based. A bullet object moves a fixed distance per logic frame and homing bullets blend their direction by a fixed
factor per logic frame. The speed/blend values come from sources authored at 30 fps that are not multiplied by `dt` (`DAT_81528280`) or
divided by the sim rate (`DAT_81528284`), so the earlier 1/30 audit (which only looks for `0x3d088889`, `2500`, `30.0f`) cannot see them:
2x too fast at 60 fps and 4x at 120 fps (homing blend 2x/4x stronger as well -> "unavoidable").

### 1.1 Mechanism (addresses)

* Bullet class A (straight), vtable `0x8150aab0`, update = `FUN_810b99fa` (vtable slot 4): new position = old position +
  `normalize(end - start) * speed` where `speed = [bullet+0xf4]`. No dt anywhere (the only dt use is `FUN_810c78be(DAT_81528280, ...)` for the trail effect).
* Bullet class B (homing), vtable `0x8150aaf8`, update = `FUN_810ba270`: `vel' = lerp(vel, dir_to_target * speed0, h)` with `h = [bullet+0xf8]`
  (times `[bullet+0x1c0]` = initial speed), position += vel, `[bullet+0xf4] = |vel'|`. Per frame, no dt.
* Common constructor `FUN_810b9084(bullet, desc)`: `+0xf4 = desc+0x2c` (speed), `+0xf8 = desc+0x30` (homing h), `+0xfc = desc+0x34`,
  `+0x110 = desc+0x28 * 3000 * 25` (lifetime: seconds -> 75 kHz ticks, wall-time correct).
* `desc` is built from the shooter struct `S` (= `enemy[1] + 8`): A bullets via `FUN_810bbeb8` (desc = S+0x20.., speed = `S+0x4c`, homing = `S+0x50`,
  lifetime = `S+0x48`), B bullets via `FUN_810bc1da` -> `FUN_810b9594` (desc = `S+0x20`, same fields).
* Fire sites: `FUN_811f8b9c` (EnemyActionCannonShoot), `FUN_811fa502` (EnemyActionSkyProwl), `FUN_811fad04` (EnemyActionSkyShoot, uses S as filled before),
  `FUN_811fdda4` (EnemyActionGroundShoot), bosses `FUN_8120609e`, `FUN_8121e232`, `FUN_81228396`, `FUN_8122753a`, spider boss `FUN_81074b78`.
  Vtable evidence: Cannon vtable `0x8151858c`, SkyProwl `0x81518604`, SkyShoot `0x8151862c`, GroundShoot `0x815186cc`.

### 1.2 Source of speed/homing per fire site

| Site | speed (S+0x4c) | homing (S+0x50) | 60/120 status before this work |
| :-- | :-- | :-- | :-- |
| Cannon `FUN_811f8b9c` @0x811f97ca/0x811f97d2 | enemy+0x200 = Lua `bullet_speed` (raw, per frame) | enemy+0x20c = Lua `bullet_homing_rate` (raw, default 0.1) | **wrong (2x / 4x)** -> FIXED at param load |
| SkyProwl `FUN_811fa502` @0x811fa948/0x811fa950 | same | same | **wrong** -> FIXED at param load |
| SkyShoot `FUN_811fad04` | S as set by SkyProwl/enter | same | follows the row above |
| GroundShoot `FUN_811fdda4` mode 1/3 @0x811fe3bc/0x811feeb6 | `DAT_81528280 * 10.0` / `* 20.0` | 0 | correct (dt scaled, auto patched) |
| GroundShoot pellet mode @0x811fe994 / 0x811fe99e | constant 0.3 per frame (`movt #0x3e99`) | constant 0.2 (`movt #0x3e4c`) | **wrong** -> FIXED |
| Bosses `FUN_8120691e` / `FUN_8121df94` (enter) | `[enemy+0x200] / DAT_81528284` | n/a | correct (divides by sim rate) |
| Spider boss `FUN_81074b78` | `[p+0x4a0] / DAT_81528284` | n/a | correct |
| Boss `FUN_8122753a`/`FUN_81228396` | enemy+0x45c raw, or constant 1.0 in 3 branches (@0x812277b0, 0x812277fe, 0x81227812) | enemy+0x460 raw | **probably wrong, NOT patched** (needs data per boss; see 3) |
| `FUN_8120d374` | stores 0.5 to `[r5+0x4c]`,`[r5+0x50]` (@0x8120d3d8/0x8120d3e6) | | unknown consumer, NOT patched (low) |

The Lua-side values live in the binary param blob `lua/Game/Param/globals.evs` (container `FBKK`, keys are FNV-1a 32-bit hashes of the names:
`bullet_speed` = 0x276e05c5 x24 entries, `bullet_homing_rate` = 0xf9796ae1 x20), per enemy `CharacterParameter` tables. They are read by
`FUN_810dd8ea(default, table, "key")` in `FUN_81072be0` (common shooter params, default speed 1.0 = 30 u/s at 30 fps) and `FUN_810884de`
(second param class, see 3). No `.lua` script contains a projectile constant.

## 2. Patches added (tools/patches60.py, `EXTRA_PATCHES`; all bytes ELF-verified, seg0 file off 0x1000 -> 0x81000000)

Fix A, `FUN_81072be0` (loads the common shooter params): scale `bullet_speed` by 30/fps (x0.5 @60, x0.25 @120) and `bullet_homing_rate`
likewise (first-order approximation of `1-(1-h)^(30/fps)`; exact for small h). Done without changing sizes by re-using the dead `vmov.f32 s1,s0`
slot (s1 is never read; callee `FUN_810dd8ea` only saves s16/s17) for `vmul.f32 s0,s0,s2` and loading the following default into another slot.
Verified by running the patched `FUN_81072be0` in unicorn (stubbed `FUN_810dd8ea` returning defaults): only `bullet_speed` (1.0 -> 0.5 / 0.25) and
`bullet_homing_rate` (0.1 -> 0.05 / 0.025) change, every other field (bullet_size 0.25, attack_chance_min 3.0, ...) is bit-identical to stock.

| id | addr | orig (bytes: asm) | 60 fps | 120 fps |
| :-- | :-- | :-- | :-- | :-- |
| `s2x_proj_bullet_speed_scale_a` | 0x81072d36 (8) | `b5ee001a f0ee400a` vmov s2,#0.25; vmov s1,s0 | `b6ee001a 20ee010a` vmov s2,#0.5; vmul s0,s0,s2 | `b5ee001a 20ee010a` (#0.25) |
| `s2x_proj_bullet_speed_scale_b` | 0x81072d4a (4) | `b0ee410a` vmov s0,s2 | `b5ee000a` vmov s0,#0.25 | same |
| `s2x_proj_bullet_homing_scale_a` | 0x81072d88 (8) | `b0ee681a f0ee400a` vmov s2,s17; vmov s1,s0 | `b6ee001a 20ee010a` | `b5ee001a 20ee010a` |
| `s2x_proj_bullet_homing_scale_b` | 0x81072d9c (4) | `b0ee410a` vmov s0,s2 | `b0ee680a` vmov s0,s17 | same |
| `s2x_proj_groundshoot_speed_811fe994` | 0x811fe994 (4) | `c3f69960` movt r0,#0x3e99 (0.3) | `c3f61960` #0x3e19 (0.15) | `c3f69950` #0x3d99 (0.075) |
| `s2x_proj_groundshoot_homing_811fe99e` | 0x811fe99e (4) | `c3f64c60` movt r0,#0x3e4c (0.2) | `c3f6cc50` #0x3dcc (0.1) | `c3f64c50` #0x3d4c (0.05) |

The four VFP rewrites are in `SANCTIONED_REWRITES` with exact orig/new disassembly strings (same mechanism as the fade/QTE rewrites); the two `movt`
patches pass the generic immediate-only verifier. `derive_120()` handles `s2x_proj_*` via the same table.

## 3. Not fixed / open (ranked)

1. Boss shooters `FUN_8122753a` + `FUN_81228396` (raw enemy+0x45c/+0x460 and three constant 1.0 speeds), `FUN_8120d374` (0.5/0.5):
   same bug class, but I could not tie them to an enemy or find the param loader (values do not come from `FUN_81072be0`). Fix would be to
   multiply by `DAT_81528280 * 30` at the store (needs extra instruction slots; patches: `movs.w r0,#0x3f800000` at 0x812277ac/0x812277fa/0x8122780e ->
   `#0x3f000000` (0.5, imm-only, easy) for the three 1.0 constants; the param-driven ones need a code-cave trampoline). Confidence the bug exists: medium.
2. Second param class `FUN_810884de` (shoot_magazine/pellet/narrow/choke/reload, `bullet_speed`/`bullet_homing_rate` at enemy+0x470/0x474,
   `shoot_*` shotgun-style Nevi, init `FUN_81088912`): consumer of +0x470/+0x474 not found by scan (read through a sub-struct pointer). If an enemy using it
   is in the ruins its bullets are still 2x/4x. Confidence: medium. Easiest fix is the same param-load trick in `FUN_810884de` (look for the
   `vmov.f32 sX,sY` dead-slot pattern around the `bullet_speed` / `bullet_homing_rate` stores `param_1[10]`/`param_1[0xb]`).
3. Which enemy is in the ruins: not determined. The only evidence is the preload list of the human run (`grn_s_02_shoot_*` -> GroundShoot, `grn_m_*`,
   cannon/sky families). Cheapest confirmation (no code change in gen): on the next run log the first N calls of bullet ctor `FUN_810b9084`
   (caller LR, `[bullet+0xf4]`, `[bullet+0xf8]`); expected after the fix at 60 fps: `+0xf4` halves for cannon/sky bullets, 0.15 or `0.1667/0.333` for ground.
4. Class B tuning constants: `[bullet+0x1c4] = 4.0` (homing stop distance, units) and `1e-4` epsilon are distances, fine.

## 4. Regeneration commands for the coordinator (gen rebuild must run alone; ~160-380 s each, then compile)

The json files are already regenerated by `python tools/patches60.py` (idempotent; exits 0 when 225/225 pass for both).

```
cd <repo>
# 120 fps (the tester build; keep the widescreen marker patch exactly as before)
python recomp/main.py --patches meta/patches_120fps.json --patches meta/patches_widescreen_markers.json --stage 2 --out gen120
# 60 fps (also used by the 60 fps APK lib / gen60s2)
python recomp/main.py --patches meta/patches_60fps.json  --patches meta/patches_widescreen_markers.json --stage 2 --out gen60s2
```
Expected log: `patches: applied 225 entries (stage <= 2)` + `applied 1 entries`; only `gen_000.c`/the TU containing f_81072be0 (0x81072be0) and the TU
containing f_811fdda4 should change (`write_if_changed`), so the C rebuild is just those files plus relinking
(`cmake --build <dir> -j3`, same `-DGR_GEN_DIR=gen120 "-DGR_GEN_OPT=-O1;-g0"` cache as `build120/` / `build_fb8/`; Android: `android/build_native.sh arm64-rel120 gen120`
and `arm64-rel60 gen60s2`, then `package_apk.sh`).

Verification to do after the rebuild (needs the user): fight the ruins enemies ~1 minute at 120 and 60 fps; bullets should be dodgeable and travel at
the same wall-clock speed as at 30 fps.

## 5. General audit: other per-frame constants the 1/30 audit could not see (with confidence)

Method: scans of seg0 for stores of float immediates into the shooter struct (`movw/movt/vmov` -> `str/vstr [S+0x4c..0x58]`), word scans for `0x3d088888/9/a`,
`0x41f00000`, 1/30 doubles, movw/movt decoding of every `0x3dcccccd`.

| Item | Where | Evidence | Confidence it is still wrong | Action |
| :-- | :-- | :-- | :-- | :-- |
| Lua `bullet_speed` / `bullet_homing_rate` | `FUN_81072be0` | this document | high (fixed) | patched |
| GroundShoot pellet constants 0.3 / 0.2 | `FUN_811fdda4` | this document | high (fixed) | patched |
| Boss bullet params (see 3.1) | `FUN_8122753a` etc. | raw per-frame stores | medium | open |
| `FUN_810884de` class params | enemy+0x470/0x474 | per-frame semantics assumed (same bullet ctor) | medium | open |
| Facing/turn blend `0.1` (`movw #0xcccd; movt #0x3dcc`) passed to `FUN_81070c50`, `FUN_81070b84`, `FUN_81194014` | 368 sites in 271 functions (35 in 0x811f.., 42 in 0x8120.., 43 in 0x8121.., 39 in 0x8122.., 34/32 in 0x8142/0x8143) | stored as `[enemy+0x158]` with progress `[+0x154]=0` (looks like a duration, i.e. seconds, not a per-frame lerp), `FUN_81194014` arg is a blend time | low-medium | check by reading consumer of `+0x154/+0x158` before touching; do NOT mass patch |
| Rotation `rotate_speed` Lua param | `[enemy+0x220]` -> `[char+0x1f0]` | animation rate multiplier, not per-frame | low | none |
| BGM ducking parabola, object unload age >6 frames, Lua `for ... wait()` loops | already in timing.md section 6 | static | known/cosmetic | none |
| Raw words `0x3d088888/a`, 1/30 doubles | seg0/seg1 | none found | - | none |
| Raw `30.0f` words in data (`0x81116020`, `0x814cf1fc`, `0x814d5b94/bf4/c44/cb4/cf4`, seg1 `0x815287c0/e0/800`) | | not referenced by movw/movt except `0x814cf1fc` (`FUN_81174bc4`); the seg1 ones and the others read via literal pools / bases I did not resolve | low | follow-up: resolve readers of seg1 0x815287c0/0x815287e0/0x81528800 (3 consecutive 30.0 in .data, looks like a table of rates) |
| Animation playback / particles / camera | `DAT_81528288` ticks, `FUN_810c78be(dt)`, camera `dt` | previously audited; nothing new found in this pass beyond the above | low | none |

Scratch (outside the repo): `<scratch>`
(decomp function lookup, capstone helpers, BL cache, displacement scanner, store-constant scanner, unicorn check of the patched `FUN_81072be0`, psarc lua/xml/gcd extract).
