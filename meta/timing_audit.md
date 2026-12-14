# Timing audit for 60 / 120 fps (2026-11-30 / 12-01)

Why this exists: S25 tester report #13 asked for an end to finding mistimings one at a time. This is the inventory of game-logic
code that runs once per logic frame without using dt. For each item it says what it is, its status, and the patch id
(`tools/patches60.py`, `meta/patches_{60,120}fps.json`). Details and measurements: `attack_timing.md` section 14.

Status values:
* **OK**: already correct (uses dt / the timestep triplet `0x81528280` dt, `0x81528284` fps, `0x81528288` ticks, or authored-frame to tick conversions).
* **triplet**: fixed by the stage-1/2 triplet patches (s1_*/s2_*).
* **PATCHED (this wave)**: new entry in this audit.
* **earlier**: patched by an earlier wave (s2x_*).
* **open**: real or likely per-frame dependency that is NOT patched. The reason is given (controls frozen, semantics not proven, needs Lua, low impact).

Scaling rules used: a frame count N becomes N*fps/30. A per-frame decay k becomes k^(30/fps). A lerp factor k becomes 1-(1-k)^(30/fps).
A per-frame acceleration a becomes a*30/fps. A blend of duration T that is restarted every frame (FUN_811a1900) becomes T' so that
(1-f(T'))^(fps/30) = 1-f(T), where f(T) = (1-cos(pi*dt/T))/2 (section 13). The 120 fps values come from the same formulas.

## 1. How the search was done

| # | Method | Scope | Hits | Result |
| :- | :-- | :-- | :-- | :-- |
| M1 | Literal `2500` (`movw #0x9c4`, split `#0x1c4`+`#0x800`) in seg0, each classified by the instructions that follow | whole seg0 | 40 movw + 4 split | 1 new bug: polydemo cut clock (cutscenes). The rest are frames-to-ticks conversions, one-shot timer inits counted down with DAT_81528288, trigger windows or already patched (table 2) |
| M2 | Callers of `FUN_811a1900` (timed cosine facing blend), checked for "restarted every frame" | 27 call sites | 27 | 4 attack updates patched, Run done in s13, 3 movement ones reported (controls frozen), the rest are one-shot enters or T=0 (table 3) |
| M3 | Data-flow scan: `field = field * K` with K in [0.5, 0.9995] loaded by movw/movt, where the result is stored back to the field it was loaded from | whole seg0 (21314 fns) | 49 sites in 41 fns | 12 velocity decays patched; the rest classified (table 4) |
| M4 | Structural scan: memory counter `ldr; adds #1; str` followed by `cmp #N` (N >= 2) | whole seg0 | 71 | No per-frame game timer found: loop indices, ring buffers, Havok/Lua internals, event counters (table 5) |
| M5 | Run-time list of per-frame virtual updates: `GR_PROBE_CALLHIST=1` (rt_call histogram), Lost City Ruins, 30 fps, 105-130 s window (free roam, Nevi spawned) | 578 targets, 371 at 20..2000 calls/s | - | Cross-checked against M3/M4 and the constant table. Per-frame HUD widgets and UI clips use the patched 1/30 steps (table 6) |
| M6 | Cutscene system read in full: polydemo (in-engine cutscenes), its effects, delays, fades and Lua driver | `FUN_810ef308..810f0d16`, `EventScript_Common.lua`, `Demo/*.lua` | - | Table 2, rows C1-C9 |
| M7 | Earlier families (already in timing.md / patches60.py): `1/30` (0x3d088889) 227 sites, `vmov #30.0` 198 sites, UI `seekAndStep`, Lua `wait()`, bullet speeds | - | - | unchanged, listed for completeness (table 7) |

Not covered (limits of a static audit): integer counters compared against a value in a register or in another function, per-frame
math hidden in Havok/physics callbacks, and enemy/boss AI code that only runs in fights we cannot reach by script (bosses). Those are listed
as "not audited" at the end.

## 2. Cutscenes (task A) and literal 2500 sites (M1, M6)

| id | address | what | status | patch id |
| :-- | :-- | :-- | :-- | :-- |
| C1 | `0x810efb12` (`FUN_810ef908`, polydemo update, vtable 0x8150c45c +0x24) | cut clock `[this+0x1ec] += playSpeed * 2500` per logic frame, literal 2500 | **PATCHED** -> 1250 / 625 | `s2x_polydemo_step_810efb12` |
| C2 | `0x810ef974` (same, OnBegin) | clock pre-roll `-2500 * playSpeed` so the first update samples t=0 | **PATCHED** -> -1250 / -625 | `s2x_polydemo_preroll_810ef974` |
| C3 | `0x810ef784` (`FUN_810ef418`, polydemo param load) | `startDelayFrame` / `endDelayFrame` (30 fps frames, CONST.DELAYFRAME = 4, default 1) counted down by 1 per frame | **PATCHED** (clamp to >=1, then x2 / x4; sanctioned 30-byte rewrite, no branches) | `s2x_polydemo_delayframes_810ef784` |
| C4 | `FUN_810f065a` | demo effects step `FUN_810c78be([this+0x1f8] / 75000)` | fixed by C1 (the step is now 1/60 / 1/120 s) | - |
| C5 | `FUN_810f0d16`, `FUN_810f128c` (polydemo subclass 0x8150c4a4) | demo characters / props advanced by `[this+0x1f8]` ticks | fixed by C1 | - |
| C6 | `FUN_810ef908` fades `[0x1e4]/[0x1e8]` | fade-in / fade-out (seconds * 75000) counted down by the step | fixed by C1 | - |
| C7 | `FUN_810ef310`, `0x810efaf4`, `FUN_810f065a/0768` | cut length `(last-first+1)*2500`, effect start/end frames `*2500` | OK (authored 30 fps frames -> ticks) | - |
| C8 | screen fades `FUN_81044cd0/d06`, Lua `wait()`, `invokeTaskDelay`, ComicDemo | used by every cutscene script | triplet / earlier | `s2_screenfade_*`, `s1_lua_wait_const`, `s2_lua_task_delay_ticks`, `s2_movt_dt_*` |
| C9 | Lua `for i = 0, sec*30 do wait() end` (`Font:missionBegin/captionBegin` in EventScript_Common, 30 loops in 13 event scripts, timing.md 6.1) | the Lua coroutine resumes after sec/2 (sec/4) while the caption itself stays sec long | **open** (Lua bytecode, not reachable by eboot patches; would need a psarc overlay) | - |
| T1 | 40 other `movw #0x9c4` + 4 split-immediate sites | `FUN_8101b3b2/8101c5aa` (/2500 helpers), `FUN_810532b8`, `FUN_8119d36a`, `FUN_8142c694`, `FUN_811f6a20`, `FUN_81422b3c`, `FUN_81433284/814334e0/81433904` (x3), `FUN_81434d2c` (one-shot timer inits, counted down with DAT_81528288), `FUN_810ef310`, `FUN_810f065a` (x3), `FUN_810f0768` (x2), `FUN_81234efa/81234f46/812350a2` (x2), `FUN_81421828` (x3), `FUN_81428644`, `FUN_8143aee0` (frames*2500), `FUN_81402a88`, `FUN_8143a08c`, `FUN_81429e4c` (one-shot trigger windows at t=2500), `FUN_811e2cf0` (clamp to 2500), `FUN_8121a324/8122a55e` (struct offset 0x9c4) | OK | - |
| T2 | `0x810a4aea`, `0x810e1824`, `0x810e210e`, `0x810e123a`, `0x810cd47c` | animation / task tick steps | triplet | `s2_anim_*`, `s2_obj_anim_*`, `s2_lua_task_delay_ticks` |
| T3 | `0x81421c48` | combo clock step | earlier (s9) | `s2x_combo_step_*` |

## 3. `FUN_811a1900` callers (timed facing blend; restarted every frame = quadratic slow-down, s13) (M2)

| address (call) | owner | T | per frame? | status | patch id |
| :-- | :-- | :-- | :-- | :-- | :-- |
| `0x81434448` | PlayerActionRun update | 7500 ticks | yes | earlier (s13) | `s2x_run_turn_blend_8143441c` |
| `0x8142227a` | PlayerActionAtkCombo update (face the locked target while window S[0x20] > 0) | 0.1 s (0 for hit >= 6) | yes | **PATCHED** 0.069863 / 0.049104 | `s2x_atkcombo_faceT_lo/hi` |
| `0x8142299a` | PlayerActionAtkCounter update (window S[8]) | 0.1 s | yes | **PATCHED** 0.069863 / 0.049104 | `s2x_atkcounter_faceT_lo/hi` |
| `0x81424716` | PlayerActionAtkGravityKick update (while a target exists) | 0.22 s | yes | **PATCHED** 0.155193 / 0.109607 | `s2x_gkick_faceT_lo/hi` |
| `0x8143a6c6` | PlayerActionSpGravityTyphoon update (default path) | 0.15 s | yes | **PATCHED** 0.105516 / 0.074418 | `s2x_typhoon_faceT_lo/hi` |
| `0x81436262` | Slide helper `FUN_81435f48` (gravity slide steering, called from Slide update) | 0.1 s | yes | **open, controls frozen** (would be 0.069863 / 0.049104) | - |
| `0x811a4bce` | `FUN_811a469c` (air/gravity movement, called by Jump, DmgBlown, Tornado, GravityKick helper) | 0.2 s or 1.0 s | yes | **open, controls frozen** (same file also has `vel *= 0.85` per frame @0x811a46f8) | - |
| `0x811a21b6`, `0x811a2226` (+2 with T=0) | `FUN_811a1d7e` (align to gravity, from the player update and `FUN_81050902`) | 0.3 s | when gravity changes; not proven per frame | **open, controls frozen** (0.211861 / 0.149713 if needed) | - |
| `0x814280be` | `FUN_81427d64` (DmgDown helper) | 0 (snap) | - | OK | - |
| `0x81421b74`, `0x81425106`, `0x814251b4`, `0x81426dde`, `0x81429930`, `0x8142a52a`, `0x8142c48c`, `0x814326b4`, `0x814326d4`, `0x814332f0`, `0x814333be`, `0x81434dc0`, `0x8143ac86`, `0x814341ac`, `0x81434362` | action enter functions (AtkCombo, JumpKick, DmgBlown, Dodge, Float, Hang, JumpLanding, Run, Slide, ScratchTornado) and the two one-shot Run blends | 0.4 .. 35000 ticks | no (one blend per enter) | OK | - |

## 4. Per-frame multiplicative updates (M3; `x = x*K` stored back)

`char+0x1b0` is the character's velocity request for the current frame (m/s; it is 0 at the start of every action update, the Run update
writes root-motion delta * DAT_81528284 into it, and the controller integrates it with dt). An impulse that is added to it and decayed with
a constant per frame therefore dies 2x / 4x faster at 60 / 120 and the distance shrinks to 1/2 / 1/4.

| site (K) | function | what | status | patch id |
| :-- | :-- | :-- | :-- | :-- |
| `0x814222a0/a8` (0.85) | AtkCombo update | lunge velocity S[0x50] added to vel | **PATCHED** 0.92195 / 0.96019 | `s2x_atkcombo_lunge_decay_lo/hi` |
| `0x814229c0/c8` (0.85) | AtkCounter update | lunge velocity S[0x20] | **PATCHED** | `s2x_atkcounter_lunge_decay_lo/hi` |
| `0x81425a82/86` (0.85) | AtkJumpKick update | kick velocity S[0x28] | **PATCHED** | `s2x_jumpkick_lunge_decay_lo/hi` |
| `0x8143a93c/40` (0.92), `0x8143a94c/54` (0.9) | SpGravityTyphoon update | two velocity terms added to vel | **PATCHED** 0.95917 / 0.97937 and 0.94868 / 0.97400 | `s2x_typhoon_vel_decay_a/b_*` |
| `0x814291cc/d4` (0.8) | PlayerActionDmgKnockback update | Kat hit knockback: vel = S[0] - 3g, S[0] *= 0.8 | **PATCHED** 0.89443 / 0.94574 | `s2x_dmgknockback_vel_decay_*` |
| `0x814261f2/f6` (0.95) | PlayerActionCatWarp | vel = S[8], S[8] *= 0.95 | **PATCHED** 0.97468 / 0.98726 | `s2x_catwarp_vel_decay_*` |
| `0x811f7fb4/c0` (0.8), `0x811f7fcc` (-0.9) | EnemyActionKnockback update (vtable 0x815184ec) | enemy knocked back by Kat: vel += S[0x30] + S[0x40]; S[0x30] *= 0.8; S[0x40] += -0.9*g per frame (gravity per frame) | **PATCHED** decay 0.89443 / 0.94574, gravity -0.45 / -0.225 | `s2x_enemy_knockback_vel_decay_*`, `s2x_enemy_knockback_gravity_811f7fcc` |
| `0x810526ea/ee` (0.99) | `FUN_810526a0` (player wrapper vtable 0x81507bbc, per frame) | external push velocity player[0x848] added to vel | **PATCHED** 0.99499 / 0.99749 | `s2x_player_push_vel_decay_*` |
| `0x811a6dd6/da` (0.975) | `FUN_811a6d68` (player sub-object, from `FUN_811a7b8c` in the player update) | pos += vel*dt; vel *= 0.975 per frame | **PATCHED** 0.98742 / 0.99369 | `s2x_playerfx_vel_damp_*` |
| `0x811a6e1a` (0.95) | same | `[0x368] *= 0.95` near the end of the sub-object's life (value also kept in s16) | open (quantity not identified) | - |
| `0x81199ec2` (0.9), `0x8119a684/c4` (0.94) | float body control | - | earlier (s13) | `s2x_floatbody_*` |
| `0x8142b72a` (0.93) | Float update spin rate | - | **open, controls frozen** (s11) | - |
| `0x811a46f8` (0.85) | `FUN_811a469c` air movement vel | - | **open, controls frozen** | - |
| `0x814345b0..d4` (0.8) | Run update | - | **open, controls frozen** | - |
| `0x8142a0d4` (0.98), `0x8142c2b4/d8` (0.95/0.9), `0x814320a8` (0.98) | Dodge, GravityGrab, Jump updates | - | **open, controls frozen** | - |
| `0x81435290..0x81439aa6` (0.8..0.95, 7 sites) | Slide / slide helpers / Slide update | - | **open, controls frozen** | - |
| `0x8143befc`, `0x8143c31a` (0.95), `0x8143b75c` (0.6) | ScratchTornado update / helper: player[0x838] (left-stick move velocity) | - | **open, controls frozen** | - |
| `0x81423b48` (0.6) | GravityKick helper `FUN_81423428`: player[0x868] | - | open (field not identified, part of gravity-kick flight) | - |
| `0x81427740` (0.95) | DmgBlown update | | second vector next to the clamped blow velocity | open (not identified) | - 
| `0x8143a73a/44` (0.92) | Typhoon update: scalar player[0x790] | - | open (not identified; first decay in the same function is patched) | - |
| `0x811a296e` (0.92) | player update: player[0x2070] while timer [0x20b4] > 0 | - | open (not identified) | - |
| `0x811f721a` (0.95) | EnemyActionInhaled update (vtable 0x815184c4): body[0x138] | - | open (inhaled-by-boss state, not reachable) | - |
| `0x811fd270` (0.8) | EnemyActionGroundAttack update: body[0x1f8] | - | open (scalar on the body object, not identified) | - |
| `0x812054b0`, `0x8120d1fe`, `0x81223c72`, `0x812291cc`, `0x8123955a`, `0x8123bcba` (0.65..0.9) | boss actors | - | open (bosses not reachable from the test saves) | - |
| `0x8112b7f2`, `0x8113c9f0`, `0x8113cd1a`, `0x811430c0`, `0x81143338`, `0x811ee18e`, `0x813b40a0` | UI / HUD / menu inertia: `pos += vel; vel *= k` with an end threshold, no dt | - | open, low impact (moves the same distance in half the time) | - |
| `0x8119dc4e` (0.866 = cos 30) | constant, not a decay | - | OK | - |
| `0x81422f20`, `0x81421828` area (0.6, 0.8) | enter functions (run once) | - | OK | - |

## 5. Frame counters (M4)

71 hits. 64 are loop indices over arrays (`cmp #13/#15/#16/#25/#32/#47`), ring buffers (`FUN_811df188` 5-slot global ring, `FUN_8114aede` 32-entry,
`FUN_81193884/811938cc` 10-entry), Havok/Lua internals (0x812..-0x8135.. range) and allocator/IO code (0x8100..-0x8104..).
Checked individually:

| site | what | status |
| :-- | :-- | :-- |
| `0x81421fbe` (+0x2c, cmp 9) | AtkCombo chain table index (9 = end marker), not time | OK |
| `0x8143bbde` (+0x68, cmp 5) | ScratchTornado helper: event count before the finisher, not incremented every frame | OK (event counter) |
| `0x81234f6e` (+0x7c, cmp 7) | enemy wait table index (dt-based function) | OK |
| `0x8108acb4` (+0x598, cmp 100) | boss counter (vtable 0x8150946c), decremented per call | open (boss, not reachable) |
| `0x810cf966` (age > 6 frames) | object unload delay | open, cosmetic (timing.md 6) |
| `0x81122038` (+0xd8, cmp 4) | ComicDemo page preload throttle | open, harmless (timing.md 6.3) |
| `0x813b8484` (+0x26c, cmp 2) | HUDFatal widget toggle | OK (timing.md 6.3) |

## 6. Per-frame virtual updates seen at run time (M5)

`GR_PROBE_CALLHIST=1 GR_PROBE_T0=105 GR_PROBE_T1=130` (Lost City Ruins, 30 fps, free roam with the Nevi): 578 indirect call targets,
371 called 20..2000 times per second. The 29.8/s group (one call per frame) is mostly HUD/UI widgets (`0x813a..0x813d`), whose clip
steps are the patched 1/30 sites (s2_movt_dt_*, timing.md 7.2). Per-frame functions with a decay constant and no dt use are the ones in table 4
(`FUN_810526a0` patched, `FUN_810067d8` is the frame-time average of the display callback, not game logic, `FUN_813b393c`/`FUN_813bb814`/`FUN_813c4da8` are
UI inertia). The enemy action updates (GroundProwl 77/s = several enemies) use DAT_81528288 for their timers.

## 7. Families patched before this audit (for completeness)

| family | count | status |
| :-- | :-- | :-- |
| timestep triplet (dt, fps, ticks) + Lua wait + display cap | 5 | triplet |
| hard-coded `1/30` (0x3d088889) steps | 195 (+32 excluded seeks) | triplet (`s2_movt_dt_*`) |
| fades, QTE windows, challenge timer, async budgets, SoundTick | 19 | `s2_*` |
| enemy bullets (speed / homing per frame) | 6 | earlier (`s2x_proj_*`) |
| combo clock, float camera, float bob, Run turn blend, float body | 20 | earlier (`s2x_combo_*`, `s2x_floatcam_*`, `s2x_floatact_*`, `s2x_run_turn_blend_*`, `s2x_floatbody_*`) |

## 8. Not audited / remaining risk

* Boss fights (decomp 0x8107..0x810a and 0x8120..0x8124): several boss bullet params (projectile_timing.md 3) and the boss decays in table 4.
* Integer frame counters that compare against a register or a value set elsewhere, and per-frame code in Havok callbacks.
* Lua scripts: `for ... wait()` loops (C9) and any frame-count constants authored in Lua that are not passed through `wait(n)`.
* Movement-control items listed as "controls frozen" are deliberately left alone (tester request).

## 9. Totals and verification

* Sites examined: 44 literal-2500 sites, 27 `FUN_811a1900` calls, 49 per-frame multiplicative updates, 71 frame-counter candidates,
  371 run-time per-frame virtual updates (cross-check), plus the polydemo system (9 rows in table 2).
* Patched in this wave: 32 entries = 3 cutscene (polydemo step, pre-roll, delay frames) + 8 attack facing blends (4 sites x lo/hi) + 21 velocity
  decays / per-frame gravity. Patch set 243 -> 275, 275/275 verified for 60 and 120.
* Measured on desktop 30 vs 60 (attack_timing.md 14.3): opening polydemos (same wall time: 16.13 s / 16.37 s and 11.93 s / 12.05 s), combo lunge decay,
  Kat hit knockback, enemy knockback decay, combo facing blend. Not triggered by the scripts (formula-only): counter, gravity kick, Typhoon, jump kick,
  CatWarp, push, player sub-object, delay frames > 1 (only 4 demos use DELAYFRAME = 4). 120 fps: formula-only for everything.
