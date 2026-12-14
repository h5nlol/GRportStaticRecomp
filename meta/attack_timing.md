# Kat attack animation vs hit timing (S25+ report #2) - analysis

Report: "attack animation doesn't sync with when the attack connects; Kat flails around for about a second before enemies get hit" (gen60s2, fps 16-60).
Scope of this pass: static analysis only (decomp, eboot, psarc Lua/param data, S25 log). Nothing was run in combat, no code or patch changed.

## 1. Verdict (short)

1. **No clock mismatch between Kat's attack animation and her hit window exists in the patched binary.** Both are driven by the same 75 kHz tick counter,
   advanced by `DAT_81528288` (1250 in gen60s2). Both sides of the comparison are covered by the existing 219 patches. Hypotheses (1) and (3) are not supported by the code.
2. **No missed/wrongly scaled fixed-step site was found on the attack path.** The attack path has no 30 fps constant that the patch set skipped (details in section 4).
3. Hypothesis (2) (wall-clock vs fixed-step drift) applies to **audio/SFX/voice and movies only** (section 5): the simulation never reads wall time, but SoundTick/sndx and
   the FMV player do. At 15-30 fps the simulation + animation run in slow motion while sound keeps real time. That produces "sound/effects not in sync with the animation" but not a delayed hit.
4. Therefore no patch entry and no override is proposed. `meta/patches_60fps.json` and `gen60s2` are unchanged by this work (no regeneration needed because of this analysis).
   The remaining suspects are runtime-side (Havok job latency / stalls, section 6) and need an on-device trace; a ready-made probe list is in section 7.

## 2. How a Kat attack is timed (mechanism, with addresses)

| Piece | Where | Clock |
| :-- | :-- | :-- |
| Per-frame tick increment | `FUN_8114ec2c`: `DAT_8168a758 += DAT_81528288` | 75 kHz ticks, 1250/frame at 60 fps (patched data32) |
| Animation playback of a motion (`atk_combo_nrm_N`, `atk_jump_kick`, ...) | `FUN_81173aac(anim, &ticks)`: `step = (int)(rate[+0x80] * ticks)`, then `FUN_81173928` -> `FUN_81171b28`: `time[+4] += step`, wrapped against clip length | integer ticks; callers pass `DAT_81528288` (e.g. `f_810d7752` loads `0x81528288`) |
| Hit window (the "locator" attack sphere) | data: `Game/Param/Locator/pc_kit01.lua` (Lua 5.1 bytecode in Gravite.psarc). Loader `FUN_8119497a` stores `timing = {startFrame, endFrame} / 30.0f` (seconds) in locator +0xa8 / +0xac. Consumer `FUN_810d5af2` (per frame, per locator): active iff `motionId == locator.anim` and `startSec <= (float)motionTimeTicks / 75000.0 <= endSec` (the motion time = `FUN_8117388a(player+0x170)`, i.e. the same `time[+4]` the animation advances) | ticks / 75000 vs authored 30 fps frames / 30.0. Both sides exact at 1250 ticks/step (12500/75000 and 5.0f/30.0f round to the same float, so the window is inclusive) |
| Hit volume | `FUN_810d77c6` builds sphere/capsule hit objects (`FUN_810d4928` / `FUN_810d49b8`, vtables `0x8150b85c` / `0x8150b884`); active ones are enabled/moved each frame by `FUN_810d5af2` (vtable +0x8 / +0x10). Queries go through `FUN_8116b9b6` -> Havok `FUN_812f2dd0` | per logic frame; Havok world stepped with `dt = DAT_81528280` (1/60) |
| Enemy reaction timers (hit stop, groggy, damage interval) | e.g. `FUN_811f6a2c` (EnemyActionHitStop): `timer = max(timer - DAT_81528288, 0)` | ticks, covered |
| Lua scripting (`wait`, `invokeTaskDelay`) | patches `0x815a41ee`, `0x810cd47c` | covered, not involved in standard combat |

Hit windows authored in `pc_kit01.lua` (30 fps frames, sphere on the foot unless stated; extracted from the bytecode):

| motion | window (frames) | motion | window | motion | window |
| :-- | :-- | :-- | :-- | :-- | :-- |
| atk_combo_nrm_1 | 5-7 | atk_combo_nrm_8 | 7-8 (1 frame wide) | atk_dash_kick | 9-11 |
| atk_combo_nrm_2 / 4 / 6 | 7-9 | atk_combo_nrm_9 | 10-12 | atk_slide_kick | 11-15 |
| atk_combo_nrm_5 / 7 | 6-9 | atk_jump_kick_v | 5-9 | atk_dodge_kick | 5-8 |
| atk_combo_nrm_3 | 13-16 | atk_jump_kick | 3-15 | atk_somersault | 5-12 |
| atk_jump_short_kick | 7-12 (bn_r_leg) | atk_grav_kick_* | open ended (ready 10..9999, loop 0..9999, short_* 2..9999) | | |

At 60 fps each window contains twice as many samples as at 30 fps (e.g. nrm_8: ticks 17500/18750/20000 vs 17500/20000), so a window can only be missed less often than in the original.
The two `1/30f` sites `0x81194b44` / `0x81194b7c` (`/ 30.0` in the loader) are correctly in the "must keep" set: they convert authored frame numbers, not a time step.

Each attack also has a second clip (`kit01_kick_a_00` = swing, `kit01_kick_a_hit_00` = connected variant; all preloaded at stage start per the S25 log), played by the player state
machine when the hit is confirmed. Anim clip files carry their own rate (`kit01_kick_a_00.anim` header: duration 1.0667 s, rate 29.99999 fps), consistent with the 2500 ticks per authored frame assumption kept by the patch set.

## 3. Clock table (what each system reads)

| System | Time source | 60 fps coverage |
| :-- | :-- | :-- |
| Skeletal / facial / object animation | `DAT_81528288` ticks (258 readers) + 8 hard-coded step sites | patched (data32 + 4 `movw`/`adds` + 4 `movt` time-scaled) |
| Hit locator window | animation `time[+4]` / 75000 vs frames / 30.0 | no change needed (same tick clock) |
| Havok step | `DAT_81528280` (dt), `hkpWorldCinfo` expected dt (`0x812f3ce4`), kinematic body velocity helpers (`0x81169662`, `0x811696ba`) | patched |
| Player locomotion / aim / gravity | `DAT_81528280` (151+ readers) | patched |
| Enemy AI/state timers | ticks via `DAT_81528288`, floats via `DAT_81528280` | patched |
| Audio (sndx, SoundTick), FMV | wall clock (`sceKernelGetProcessTimeWide`, audio out) | by design |
| Async IO / unload slicer | wall clock budget (`DAT_81527940`) | patched to 1666 / 8333 us |

## 4. Audit of unpatched candidates on the attack path

* All 168 `vmov.f32 #30.0` instructions in seg0 were re-scanned (not just the ones the previous classification listed). Outside UI/HUD and the already patched fade/QTE sites, the ones in
  player/combat code are speed clamps, distances or angle thresholds: `FUN_81057154` @`0x81058424` (clamp velocity length to 30 m/s), `FUN_8143aa40` @`0x8143abec` and `FUN_8143b1bc` @`0x8143b2cc` (speed / 30 normalisation),
  `FUN_81427298` @`0x81427724`, `FUN_8142a308` @`0x8142a6c8` and `FUN_8142e940` @`0x8142ec2e` (30 m range arguments to camera / audio helpers),
  `FUN_8141dda0` @`0x8141e0fa` (`dir * speed * 30` is a u/s conversion, then multiplied by `dt`; speed per second is unchanged at 1/60).
  The `FUN_8108xxxx` / `FUN_8109e470` ones are boss/enemy angles and ranges. None is a frame-rate constant.
* `DAT_81683ecc` (global time scale, used in the 4 patched `*1/30f*3000*25` sites) is never written after init, so there is no hit-stop / slow-motion that uses the old rate.
* Raw word scan of seg0/seg1 for `0x3d088889`, `2500`, `30.0f`: only the known sites remain. The lone `0x3d088889` at `0x814fcad0` belongs to a Havok reflection default block
  (`{1, 0.1, 200, 250, 0.0333, 0.6, 4, 1, FLT_MAX}` = `hkpWorldCinfo` defaults, read only by serialization code at `FUN_812db1c6`), not by the running world.
* Pure integer frame counters cannot be found by constant scanning. The ones seen so far: object unload age `>6` frames (`FUN_810cf966`, 0.2 s at 30 fps, 0.1 s now - cosmetic),
  Lua `for ... wait()` loops (already documented in `timing.md` section 6), controller edge flags (one logic frame, correct). No attack-related integer counter was found.

## 5. Wall-clock consumers that can drift from the simulation at low fps

The simulation is lock-step (GraviteMain waits on sem `0x446b`/`WaitDrawFront`; Havok `stepBegin` at end of frame N, `stepEnd` at start of N+1; GRAVITEANIM jobs are joined by `FUN_8116d3e2`
before the next animation step). So at 15 fps the game is simply slow motion with correct relative timing. What keeps real time:

* sndx / SoundTick (voice `pc_voice_kick*`, hit SFX `pc_attack_hit1..3`, music): started by logic, but their duration runs in real time. In slow motion a kick animation lasts 3x longer than its sound.
* FMV playback (cutscenes) - not relevant to combat.
* Boss dynamic LOD estimator (`FUN_810738cc`/`FUN_810752bc`): drops secondary parts below 30 fps, boss-only.

This produces perceived "hit sound/effect before or after the animation" at unstable frame rates but not a hit that lands a second after the animation window.

## 6. What is left (runtime side), ranked

1. **Havok step latency / starvation on device.** S25 log (`meta/tester/s25_log2.log`): Havok worker threads sit at ~64% CPU in guest code each and GraviteMain waits on hkSem 63% of the time while fps swings 12-61.
   The hit objects are moved every frame and resolved against the world that is only consistent after `stepEnd`. If worker threads stall (missing atomics / loads hoisted out of guest spin loops,
   already the top suspect for the desktop Havok hang), the world, enemies and Kat's pose can be applied a variable number of frames late relative to the logic frame that opened a 1-3 frame wide window.
   Windows as short as 1 anim frame (nrm_8) are exactly the case where a late or skipped contact shows up as "the kick whiffs, the hit variant comes later".
2. Presentation latency: logic can run ahead of the display queue by 1-2 frames; at 15-25 fps that is 80-130 ms between pose logic and what the player sees (and hears).
3. Per-frame budgets measured in wall microseconds (`1666`/`8333`) make resource creation (effects, enemy parts) take more logic frames on slow hardware.

## 7. Probes to confirm (no repo change needed beyond a debug env var in the runtime owner's area)

* Log, at every `f_810d5af2` call, for locators whose active flag (`locator+0xb4`) toggles: motion tick, locator index, start/end, logic frame number. Confirm window opens/closes at the expected ticks (12500..17500 for nrm_1) at 60 fps,
  and count logic frames between "window open" and the first enemy damage call (`FUN_81387500`-adjacent AttackData lookups, or `EnemyActionHitStop` entry `FUN_811f6b34`).
  If the gap is 1-3 frames the animation is fine and the "second" is the damage reaction; if it is 30-60 frames, look at Havok stepEnd completion (`FUN_8116b800`) latency in the same trace.
* Run the same scene with `GR_GEN_DIR=gen` (30 fps) on the phone, or desktop, with the same input script: hypothesis (3) is rejected by the analysis, but this A/B is the cheapest proof.
* Log `FUN_8116d3e2` (animation job join) and `FUN_8116b800` wall-clock wait times per frame on device.

## 8. Files / reproducibility

* Lua/param extraction (scratch, outside the repo): `<scratch>` (PSARC reader: zlib blocks, same layout as `runtime/core/psarc.c`).
* Relevant functions: `FUN_8119497a` (locator loader), `FUN_810d5af2` (window update), `FUN_810d77c6` (hit object creation), `FUN_81173aac`/`FUN_81173928`/`FUN_81171b28` (animation step), `FUN_8117388a` (motion time), `FUN_81054940` (AttackData lookup), `FUN_811f6a2c` (enemy hit stop).
* No patch changes: `tools/patches60.py`, `meta/patches_60fps.json` and `gen60s2` stay as they are. If another agent regenerates gen60s2 after recompiler changes, nothing from this note needs to be re-applied.

---

# 9. Follow-up (S25 report #10 item 4): combo clock is a literal per-frame step - FOUND and PATCHED (2026-11-29)

Report: "Kat's attacks feel wrong: combo doesn't stop, spamming Square keeps failing; her attack animation looks sped up and seems to override the attack timing" (60 fps, earlier also at 120).
Static analysis only (decomp + ELF + unicorn check of the patched bytes). Game not run. `gen*/` not regenerated, nothing built or committed.

## 9.1 Root cause

Sections 1-4 above were right that the *animation* and the *hit locator window* share the 75 kHz tick clock. What they did not look at is the **combo state machine**, `PlayerActionAtkCombo`
(class registered in `FUN_811f476c`, vtable `0x81517fd0`: slot5 enter = `FUN_81421d58` -> `FUN_81421828(player, state, comboIndex)`, slot7 update = `FUN_81421e38`).

Its per-action state `S = *(player+4)` has its own clock:

| field | meaning | set / used |
| :-- | :-- | :-- |
| `S[0]` (+0x00) | combo clock (ticks) | zeroed in `FUN_81421828` (`str r3,[r1]` @0x81421c66); advanced **once per logic frame** at the end of `FUN_81421e38`: `S[0] += S[1]` (@0x81422480..0x81422486) |
| `S[1]` (+0x04) | clock step | `FUN_81421828`: `movw r0,#0x9c4 ; ... ; str r0,[r1,#4]` (@0x81421c48 / 0x81421c6a) = **literal 2500** (= 1 frame at 30 fps). The dodge-boost branch of the update sets `S[1] = DAT_81528280*1.5*75000` (dt based, already correct) |
| `S[0xd]`,`S[0xe]`,`S[0xf]` (+0x34/+0x38/+0x3c) | chain-input window open / window close / action end | = `table[+4/+8/+0xc] * 2500` where `table = 0x815a6c9c + 0x1c*k` holds **authored 30 fps frame counts**; the `* 2500` is the frames->ticks conversion (keep) |
| `S[0x12]`, `S[8]` | cancel / lock timers | counted down with `DAT_81528288` (correct) |

The update compares `S[0]` against `S[0xd]/S[0xe]/S[0xf]` (and the 5000 / 12500 / 60000-tick effect and sound triggers `4999 < S[0] < DAT_81528288 + 5000` etc.) to decide: next hit accepted, combo reset to hit 1 (`S[0xb] = 0` when `S[0] >= S[0xe]`), action ended (`S[0] >= S[0xf]` -> back to idle). So every one of these thresholds
is in "30 fps ticks" while the clock compared against them runs 2500 ticks per **logic frame**, i.e. 2x faster in wall time at 60 fps and 4x faster at 120 fps. The animation (`FUN_81194014`, clip step `DAT_81528288 * rate[+0x1f0]`) and the hit sphere windows run at the correct rate.
Result: the chain-input window opens and closes at 1/2 (1/4) of the intended real time, the action ends early and returns to idle while the kick clip is still playing, the buffered/pressed Square then lands outside the (now very short) window and the chain resets to hit 1.
That matches "spamming Square keeps failing / combo does not continue / animation seems to run ahead of the attack".

The button buffer itself is fine: the per-button age `player+0x2a18 + 8*i` is `age += DAT_81528288` (`decomp_006.c` ~57150, init 375000), and the buffer test `age < 0x445c` (17500 ticks, 0.233 s) is wall-time correct.

## 9.2 What else was audited (no change needed)

* All 44 `movw #0x9c4` (2500) immediates in seg0 were classified (scan of `movw/mov/cmp/add/mul` with 2500, minus movw/movt address pairs). Besides the 5 already patched tick sites they are: frames->ticks conversions (`frames*2500`: effect/anim timelines `FUN_810ef310/810ef908/810f065a/810f0768`, enemy wait lengths `FUN_81234efa/81234f46/812350a2/8121df94`), one-shot countdown initialisations that are decremented with `DAT_81528288`
  (`FUN_811f6a20` hit stop, `FUN_810532b8` @0x8105342a, `FUN_8119d36a`/`FUN_8142c694` `player+0x7f4`, Run/JumpLanding `FUN_81433284/814334e0/81433904` footstep period), 64-bit `/2500` helpers (`FUN_8101b3b2`, `FUN_8101c5aa`) and unrelated data addresses (`movw r,#0x9c4; movt r,#0x8167`). None of them is a per-frame step.
* A structural scan for `ldr [S]; ldr [S,#4]; add; str [S]` (clock += step) over all of seg0 finds only the combo update, `FUN_81433904` (Run footstep period, driven by `DAT_81528288`) and irrelevant ones (`FUN_810b85bc` is a 0..3 index cycle). GravityKick (`FUN_81424164`: `S[1] += DAT_81528288`, `S[8] -= DAT_81528288`),
  JumpKick (`FUN_81425618`: `S[0] += DAT_81528288`) and Counter (`FUN_814226a8`: `S[0] += DAT_81528288`) already use the tick clock.
* `FUN_81072be0` (the projectile patches) is the **enemy** common shooter param loader (`bullet_speed` / `bullet_homing_rate` / `attack_chance_*` for the enemy `CharacterParameter`), not a player struct. The 6 projectile patches touch only `0x81072d36..0x81072d9c` and `0x811fe994/0x811fe99e` (EnemyActionGroundShoot). Kat's attacks are not affected by them (no byte of the player combo/attack code or of `pc_kit01` loading is in that set).
* Facing blend `0.1` passed to `FUN_811a1900` (called by the combo update towards the locked target): stored as `[player+0xe8]` with progress `[+0xe4] = 0`, i.e. a blend *duration*, not a per-frame lerp factor.
* Edge flags (`player+0x40` "Square pressed this logic frame") are one-logic-frame flags, correct at any rate. Hit locator windows: unchanged, same tick clock.

## 9.3 The patch (3 entries, `tools/patches60.py` `EXTRA_PATCHES` + `SANCTIONED_REWRITES`, all ELF-verified, size neutral)

Design: `r0` at 0x81421c48 is used for exactly two things: `mul r2,r0,r2` (frames*2500, must stay 2500) and `str r0,[r1,#4]` (the step). It becomes the step (1250 / 625 = `DAT_81528288`) and the product is scaled back by a shift placed in the dead `movs.w lr,#0` slot.
`vmov s1,lr` only copied that 0 (s1 is compared with s0 at @0x81421c84), so it now copies `r3` (== 0 from `movs r3,#0` @0x81421c54). `lr` is reloaded at 0x81421c5e, flags are rewritten there as well.

| id | addr | orig -> 60 fps | 120 fps |
| :-- | :-- | :-- | :-- |
| `s2x_combo_step_movw_81421c48` | 0x81421c48 (4) | `40f6c410` movw r0,#0x9c4 -> `40f2e240` movw r0,#0x4e2 (1250) | `40f27120` movw r0,#0x271 (625) |
| `s2x_combo_step_dbl_81421c56` | 0x81421c56 (4) | `5ff0000e` movs.w lr,#0 -> `4fea4202` lsl.w r2,r2,#1 | `4fea8202` lsl.w r2,r2,#2 |
| `s2x_combo_step_s1zero_81421c5a` | 0x81421c5a (4) | `00ee90ea` vmov s1,lr -> `00ee903a` vmov s1,r3 | same |

Verification: `python tools/patches60.py` -> 228/228 verified for 60 and for 120, 0 rejected, the 225 older entries byte-identical (diffed against the previous json). `derive_120` now handles every `s2x_*` id from the same table.
Unicorn run of the patched `0x81421c48..0x81421c84` (frames field 7): original -> step 2500, `S[0x3c]` 17500, s1 0.0; 60 fps -> step 1250, `S[0x3c]` 17500, s1 0.0; 120 fps -> step 625, `S[0x3c]` 17500, s1 0.0. Window times are identical, only the clock rate changes (the dodge-boost 1.5x path is dt based and therefore consistent).
The `4999 < S[0] < DAT_81528288 + 5000` style trigger windows are again exactly one step wide, as in the original game.

## 9.4 Open / second suspect (NOT patched, needs the human test)

`FUN_81421e38` @0x814222a0/0x814222a8 multiplies `S[0x50]` (lunge velocity, seeded in enter as `player[0x7d8]*0.5`) by **0.85 per logic frame** (`movw r2,#0x999a; movt r2,#0x3f59`) and adds it, plus `-2 * player[0x2a90]`, to `player[0x1b0]` every frame; the Counter update `FUN_814226a8` uses the same 0.85, and the enter code uses 0.8 (`0x3f4ccccd`).
Per-frame decay means the lunge lasts half (a quarter) as long in wall time at 60 (120) fps; the total distance is roughly preserved because `S[0x50]` derives from a dt-scaled velocity. If the human test says the forward step of the kick is too short/abrupt, the candidate fix is the decay exponent: 0.85^(1/2) = 0.92195 = `movt r2,#0x3f6c` at 60 fps and 0.85^(1/4) = 0.96018 = `movt r2,#0x3f75` at 120 fps
(low halfword `0x999a` -> `0x0535` / `0xcea8` as well: `movw r2,...` at 0x814222a0). I did not patch it because the meaning of `player[0x2a90]` / `player+0x1b0` is not proven statically (`+0x1b0` is read as the player position by the camera follow code, `+0x2a90` is a basis vector).
Same unproven status for other per-frame multipliers in player actions (Float/Hang `0x1b0 += -3 * 0x2a90` per frame).

## 9.5 Regeneration commands for the coordinator (not run)

```
cd <repo>
python tools/patches60.py            # idempotent, already run: 228/228 for both json files
python recomp/main.py --patches meta/patches_120fps.json --patches meta/patches_widescreen_markers.json --stage 2 --out gen120
python recomp/main.py --patches meta/patches_60fps.json  --patches meta/patches_widescreen_markers.json --stage 2 --out gen60s2
```
Expected log: `patches: applied 228 entries (stage <= 2)` + the widescreen marker file. Only the TU containing `f_81421828` (0x81421828) should change (`write_if_changed`), so the C rebuild is that file plus relink (`cmake --build <dir> -j3` / `android/build_native.sh arm64-rel120 gen120` and `arm64-rel60 gen60s2`, then `package_apk.sh`).
Human check: `meta/human_test_request.md`.

---

# 10. S25 report #11 item 2: float-state right-stick camera too fast - per-frame rate, PATCHED (2026-11-29)

Static analysis only; game not run, `gen*/` not regenerated, nothing built or committed.

## 10.1 Input side ruled out
`GR_STICK_MULT` (`platform_android.cpp` 990-993, 1393-1394) is applied to lx/ly only; rx/ry go through `norm_axis_to_u8(rx)` unscaled. The slide-tilt injection (`input.c` ~454) is active only while `slide_active`, and gyro injection is only the Gravity Slide roll. So the cause is in the game code.

## 10.2 Root cause
The float / gravity-shift camera ("Gravity Hover / Shift Aiming Camera", vtable 0x81508a04, see gyro.md) update `FUN_81060aaa` (decomp_001.c ~31115) reads the stick vector `camInput+0x350` (x,y) and builds the rotation as `vmul s12,s2,s3 ; vmul s13,s0,s3` @0x81060e22/0x81060e26 with `s3 = *[cam+0x1b0]` (the "rate"), then turns it into a quaternion step (|v|^2*0.03 curve, half angle) applied once per logic frame. There is no dt anywhere in that chain, so the step is per logic frame = 2x at 60 fps, 4x at 120 fps.
The rate itself is `1.0 + 0.15*sens` (`sens` = `FUN_8105a4c6`, movw/movt 0x3e19999a = 0.15), x0.75 at rest, with a dt-driven ramp between the two (`[+0x1b4]`..`[+0x1b8]`, correct). The same rate is initialised in `FUN_8105ec4c` (enter) @0x8105f146..0x8105f15c.

## 10.3 Patch (4 entries, `tools/patches60.py` `EXTRA_PATCHES` + `SANCTIONED_REWRITES`, ELF-verified, size neutral)
Scale the whole rate by 30/fps at its source (rate base and sensitivity term; 0.75 and the ramp endpoints derive from it):

| id | addr | orig -> 60 | 120 |
| :-- | :-- | :-- | :-- |
| `s2x_floatcam_rate_base_81060ade` | 0x81060ade | `vmov.f32 s17,s16` (1.0) -> `vmov.f32 s17,#0.5` (`f6ee008a`) | `#0.25` (`f5ee008a`) |
| `s2x_floatcam_rate_sens_81060ad6` | 0x81060ad6 | `movt r0,#0x3e19` (0.15) -> `#0x3d99` (0.075) | `#0x3d19` (0.0375) |
| `s2x_floatcam_rate_base_8105f156` | 0x8105f156 | `vmov.f32 s16,s17` -> `vmov.f32 s16,#0.5` (`b6ee008a`) | `#0.25` (`b5ee008a`) |
| `s2x_floatcam_rate_sens_8105f14e` | 0x8105f14e | `movt r0,#0x3e19` -> `#0x3d99` | `#0x3d19` |

s17 (resp. s16 in the enter function) is only used as that rate; the `1.0` kept in s16/s17 respectively for the clamp compare is untouched. `python tools/patches60.py` -> 232/232 verified (60 and 120), 0 rejected, older 228 entries unchanged.
Caveat: the normal on-foot camera was not touched (reported fine). If the float camera still feels off, the quaternion step is not exactly linear in the rate (|v|^2*0.03 term), so fine-tune the 0.5 / 0.25 base constants.

## 10.4 Regeneration commands for the coordinator (not run)
```
python tools/patches60.py            # already run: 232/232 for both json files
python recomp/main.py --patches meta/patches_120fps.json --patches meta/patches_widescreen_markers.json --stage 2 --out gen120
python recomp/main.py --patches meta/patches_60fps.json  --patches meta/patches_widescreen_markers.json --stage 2 --out gen60s2
```
Expected log `patches: applied 232 entries (stage <= 2)`; only the TUs containing `f_81060aaa` and `f_8105ec4c` change. Then rebuild arm64-rel60 / arm64-rel120 and package.

---

# 11. S25 report: left stick in float state makes Kat turn/spin far too fast (2026-11-29)

Static analysis only; game not run, `gen*/` not regenerated, nothing built or committed.

## 11.1 Which stick is which
Pad struct (stride 0x1f8): left stick vec `DAT_8168c318` + magnitude `+0x50` (`c368`), right stick vec `DAT_8168c390` + magnitude `c3e0` (vtable accessors `0x814cf114` / `0x814cf11c`, Run-class getters `FUN_8141eb0c`/`FUN_8141eb48`). `camInput+0x350` (float camera, section 10) = `c390` = RIGHT stick (with the invert-X/Y options). The left stick goes through `FUN_811a9d44` -> `FUN_811a9bf2` (projection onto the camera plane, no dt, no angle) and ends up as a velocity vector `player+0x838`.

## 11.2 PlayerActionFloat (vtable 0x815181d4, update = `FUN_8142abd0`)
No code path in the Float update turns the body by the left stick per logic frame. Findings:
* The only yaw is `player+0x88c` (spin rate, set at enter from `player+0x798*0.2` or -5.0), applied as `0.5*w*dt` quaternion step (dt correct); decays `*0.93` per logic frame (@0x8142b72a movw/@0x8142b732 movt). At 60/120 fps that gives the same rad/s but a longer-lasting spin with HALF/QUARTER total angle - not "too fast". NOT patched (it would enlarge the motion); if wanted: movw/movt -> 0x3f76e0a1 (60) / 0x3f7b65b9 (120).
* Hover bob/sway phases `[S+0x34] += 0.1`, `[S+0x38] += 0.05` per logic frame (no dt) -> bob 2x/4x faster at 60/120. PATCHED (cosmetic, 2 entries, ELF-verified, size neutral):

| id | addr | orig -> 60 / 120 |
| :-- | :-- | :-- |
| `s2x_floatact_bob_phase_a_8142b452` | 0x8142b452 movt (0.1 = 0x3dcccccd) | `#0x3d4c` (0.05) / `#0x3ccc` (0.025) |
| `s2x_floatact_bob_phase_b_8142b496` | 0x8142b496 movt (0.05 = 0x3d4ccccd) | `#0x3ccc` (0.025) / `#0x3c4c` (0.0125) |

* Velocity/position (`FUN_811a3e24`, `0x828 += v*dt`) is dt based.
Conclusion: the dominant per-frame, no-dt "turn" in float is the float/aim CAMERA (`FUN_81060aaa`, section 10, already patched; Kat's facing in float follows the camera/aim). A left-stick report most likely is that camera path (stick vector) or input scaling below. If it persists after the section 10 build, the remaining unproven suspect is the follow/facing logic reached from `FUN_811a1900` (blend duration, not per-frame) - needs a runtime probe.

## 11.3 Input layer (b)
* Desktop (`platform_sdl.c` `axis8`): 128 + v/256, centre 128, no multiplier, no deadzone: correct.
* Android (`norm_axis_to_u8`): centre 127.5 mapping, 0.08 deadzone, and left stick `GR_STICK_MULT` 1.4 applied linearly, so a 0.5 push became 0.7 -> 1.4x turn/walk rate for partial deflections in states proportional to magnitude (float, aim). CHANGED (`platform_android.cpp`): the multiplier now only acts above a knee at 0.5: |v| <= 0.5 unchanged, [0.5, 1/mult] stretched to [0.5, 1] (full speed still at 0.71). Right stick unchanged. The platform cannot know the player state, so a state-based switch is not possible; tradeoff: slightly steeper response in the top range. `GR_STICK_MULT=1` disables.

## 11.4 Regeneration commands for the coordinator (not run)
```
python tools/patches60.py            # already run: 234/234 for both json files
python recomp/main.py --patches meta/patches_120fps.json --patches meta/patches_widescreen_markers.json --stage 2 --out gen120
python recomp/main.py --patches meta/patches_60fps.json  --patches meta/patches_widescreen_markers.json --stage 2 --out gen60s2
```
Expected `patches: applied 234 entries (stage <= 2)`; TUs with `f_8142abd0` (plus the section 10 ones) change. Then rebuild arm64-rel60 / arm64-rel120 (picks up platform_android.cpp too) and package.

---

# 12. Float camera retune (measured) + left-stick "floating" signal (2026-11-29)

## 12.1 Measurement setup
Desktop, Lost City Ruins save (copy of meta/tester/ruins_save/save), `GR_AUTOTOUCH="38-42/1.0:0.19,0.72"` (Continue), taps at 0.9,0.9 every 1.5 s from t=30 (dialogue), `press:115-115.3:R2` (Vita R = port PLAT_BTN_R2 in the script syntax; `R1` is Vita L1 = 0x800 and does nothing), `stick:120-123:128,128,255,128` (right stick full right 3 s), `stick:128-131:255,128,128,128` (left stick full right). Script: `script_probe.txt` in the port root. Script clock = log clock; frame dumps (`GR_DUMP_FRAMES`) are on log clock minus 10 s.
Probe: `gr_probe_cam()` (runtime/core/framedump.cpp, `GR_PROBE=1`, file `probe_cam.txt` in the exe dir) was called from a temporary line at the top of `f_81060aaa` (removed again; gen*/ are canonical). It logs `this` (= 0x82be4358) and `*[this+0x1b0]` (the rate) and 16 words from `this+0x80`. `this+0x90` holds the per-frame STEP quaternion, `this+0xa0` the camera quaternion (yaw = 2*atan2(y,w)). Analysis: `tools/probe_cam_analyze.py <probe_cam.txt>`. `GR_PROBE_FN=hex,..` (rt_imports.c) is a generic "dump 512 B of r0 after each INDIRECT call of fn" debug hook; the PlayerCamera vtable slots are not dispatched via rt_call (empty logs), so they were not probed.

## 12.2 Result: the step is CUBIC in the rate
| build | rate (sens 1.0) | step quat y / frame | steady yaw rate | 3 s total |
| :-- | :-- | :-- | :-- | :-- |
| 30 fps (gen) | 1.150 | 0.0455 | -156.7 deg/s | -447.0 deg |
| 60 fps, old patch (rate x0.5) | 0.575 | 0.0057 | -38.6 deg/s (0.25x) | -109.7 deg |
| 60 fps, new patch | 0.913 | 0.0228 | -154.2 deg/s (-1.6%) | -438.5 deg (-1.9%) |
`q.y = 0.03 * v^3` with `v = stick * rate` (0.03*1.15^3 = 0.0456, 0.03*0.575^3 = 0.0057): halving the rate cut the per-frame step 8x, i.e. 4x per second, so the old 60 patch made float turning 4x too slow (user report) and the old 120 patch (rate 0.2875, step 1/64 per frame, 1/16 per second = ~10 deg/s) made the right stick effectively dead (phone report wave 12). Kat's facing in float follows this camera/aim quaternion (no separate yaw source found, section 11), so it is not separately affected.
Correct scaling: step per second constant means rate_fps = rate_30 * (30/fps)^(1/3) = x0.7937 (60) / x0.6300 (120).

## 12.3 New constants (`tools/patches60.py`, ELF-verified 234/234 for both json files)
VFP `vmov` imm can only encode 0.78125 / 0.625 near the targets, so the base takes those and the sens term (movt of 0.15 = 0x3e19999a, low half 0x999a kept) is chosen so that the DEFAULT rate (sens 1.0) hits 1.15*cbrt(30/fps) within 0.1%:
| addr | orig | 60 | 120 |
| :-- | :-- | :-- | :-- |
| 0x81060ade `vmov.f32 s17,s16` (base 1.0) | | `#0.78125` (`f6ee098a`) | `#0.625` (`f6ee048a`) |
| 0x81060ad6 `movt r0,#0x3e19` (0.15) | | `#0x3e06` (0.1314) | `#0x3dcb` (0.0994) |
| 0x8105f156 `vmov.f32 s16,s17` | | `#0.78125` (`b6ee098a`) | `#0.625` (`b6ee048a`) |
| 0x8105f14e movt | | `#0x3e06` | `#0x3dcb` |
Resulting default rate 0.9127 (60) / 0.7244 (120); at other sensitivities the error is a few % (cubic). 120 fps not run on desktop (full gen120 compile); it follows from the same model with the same code path, rate 0.7244 gives step 0.03*0.7244^3 = 0.0114 -> x4 frames = 0.0456 per 30 fps frame. Expected 120 yaw rate within ~2% of 30.
Regenerated gen60s2 + gen120 (`patches: applied 234 entries`; only `gen_000.c` changed in each), rebuilt build_pc60 (gen_000 + relink) and re-measured: table above, row "new patch".

## 12.4 On-foot camera 30 vs 60
Right stick full for 0.6 s on foot, frames 1.5 s later: the 30 fps and 60 fps builds end on the same view (about 90 deg turn, identical framing; left stick back restores the original view in both). The on-foot camera is dt based (timing.md 4.4), nothing to change.

## 12.5 Left stick while floating: `input_player_floating()`
Signal: `PlayerActionFloat::update` (0x8142abd0) is dispatched through the vtable, i.e. via `rt_call`; `rt_call` (runtime/core/rt_imports.c) stamps `g_rt_float_tick_us` when the target is 0x8142abd0. `int input_player_floating(void)` (runtime/input/input.c, declared in input.h) returns 1 when the stamp is younger than 200 ms (thread safe, no guest memory access). Verified on desktop: with `GR_PROBE=1` the input layer logs `probe: player floating=0` at start and `=1` at 115.0 s, the exact time of the R2 press that floats Kat (the log line is only emitted by the debug env). Not verified: floating -> 0 on exit (it is a timeout on the update, so it follows the state by construction).
Android (`platform_android.cpp`): the unscaled left stick is now stored (`g_raw_l`) and `plat_get_input` builds lx/ly at read time with `GR_STICK_MULT` only when `!input_player_floating()` (knee behaviour unchanged for walking/running; 1:1 while floating/aiming). The virtual stick path uses the same `lmult`. Not compiled for Android here (the file is only built by the NDK); the change is small: global `g_raw_l/g_raw_l_on`, one assignment in the gamepad handler, 3 lines in `plat_get_input`.

## 12.6 Regeneration / rebuild
```
python tools/patches60.py     # done: 234/234
python recomp/main.py --patches meta/patches_60fps.json  --patches meta/patches_widescreen_markers.json --stage 2 --out gen60s2   # done
python recomp/main.py --patches meta/patches_120fps.json --patches meta/patches_widescreen_markers.json --stage 2 --out gen120    # done
```
Then rebuild arm64-rel60 / arm64-rel120 and package (picks up gen_000, rt_imports.c, input.c, platform_android.cpp). `gen/gen_000.c` and `gen60s2/gen_000.c` carried a temporary probe line, now removed (build_core objects still contain it until the next build; harmless).

---

# 13. S25 report #12 (120 fps): on-foot left stick floaty + float left stick spins Kat too fast - MEASURED and PATCHED (2026-11-30)

## 13.1 Tooling
* `gr_probe_obj(c, tag)` (runtime/core/framedump.cpp, `GR_PROBE_OBJ=1`, window `GR_PROBE_T0/T1`): called from temporary lines at the top of
  `PlayerActionIdle/Float/Run::update` (0x8142d2cc / 0x8142abd0 / 0x81433904; r1 = player). Writes `probe_obj.bin` (exe dir): f64 time, tag,
  caller lr, player ptr, player[0..0x2c00), (*(player+4))[0..0x100). Analysis: `tools/probe_obj_analyze.py turn|spin|dump <bin> t0 t1 [off]` (facing ratio per frame / body angular speed / raw float4).
* `gr_probe_chg(c, site)` (same file, `GR_PROBE_WATCH=<hex offset>`, default c0): placed after every call of an instrumented gen function it logs
  (`probe_chg.txt`) the first call site on the LOGIC thread after which player+offset changed (thread-local guard; the render thread
  runs concurrently, so un-guarded watches blame draw calls). Used to walk down Run update -> FUN_811a1900 and player update
  FUN_811a2774 -> FUN_8119ac66 -> FUN_81199816. All temporary gen lines are removed again (gen*/ canonical).
* Script `script_probe13.txt` (port root; Lost City Ruins save, Continue via GR_AUTOTOUCH, dialogue taps to 105 s):
  110-111.5 s left stick full left, 114-115.5 right, 118-119.5 up (on foot), 124 s R2 (float), 128-130 s left stick left, 133-135 up.
  Guest heap is deterministic per build (player 0x82c58468 @30, 0x82c591d0 @60).

## 13.2 A: on-foot turn (cause: game code, NOT the Android stick path)
Facing quaternion = player+0xc0 (yaw only, yaw = 2*atan2(y,w)). Measured remaining-angle ratio per logic frame while turning (window 118 s, clean):
| build | ratio / frame | per 1/30 s | 90 % of the turn after |
| :-- | :-- | :-- | :-- |
| 30 fps (gen) | 0.7500 | 0.750 | 0.30 s |
| 60 fps (gen60s2, before) | 0.9329 | 0.870 | 0.57 s |
| 120 fps (model) | 0.9830 | 0.934 | ~1.1 s |
Mechanism: `PlayerActionRun::update` calls `FUN_811a1900(player, target quat, s4, T)` at 0x81434448 EVERY frame while `[*(player+4)+0xec]==0`
with `T = 7500/75000 s = 0.1 s` (`movw r0,#0x1d4c` @0x8143441c). FUN_811a1900 restarts a timed blend (start = current orientation, end = target,
elapsed 0, duration T); the blend is evaluated with the cosine ease `FUN_81389f30` = (1-cos(pi*t))/2. Since it is restarted every frame only the
first dt of the ease ever runs: fraction per frame = (1-cos(pi*dt/T))/2 = 0.2500 @30, 0.0670 @60, 0.0170 @120 (exact match with the measured
0.25 / 0.0671), i.e. QUADRATIC in dt -> 2x (60) / 4x (120) slower turning. Kat keeps running along her (slowly turning) facing, which is the
"moves a bit forward, then turns in a small arc". The Android stick code is not involved (same on desktop with scripted input;
`norm_axis_to_u8` only rescales magnitude above the 0.5 knee), so platform_android.cpp is unchanged.
Fix: T chosen so that (1-f)^(fps/30) = 0.75, f = (1-cos(pi*dt/T))/2: 5240 ticks (0.0699 s) @60, 3683 ticks (0.0491 s) @120.
The two other Run sites (0x814341b0 / 0x81434366, T = 35000 ticks, sub+0xec = 26250 lockout) and Run enter (0x814333c2) are one-shot blends
(not restarted per frame) and stay.
Open (not patched, not reported): other per-frame callers of FUN_811a1900 with a short T may have the same quadratic slow-down:
AtkCombo update 0x81421e38 (lr 0x8142227f), AtkCounter update 0x814226a8 (T 0.1, lr 0x8142299f), AtkGravityKick update 0x81424164,
Slide helper 0x81435f48 (T 0.1), Typhoon update 0x8143a08c, wrapper FUN_811a1d7e (4 sites). Check by the same probe if attack homing feels slow.

## 13.3 B: float left stick (cause: per-frame yaw/pitch rate integrator, no dt)
The float camera (section 12) is right-stick only. The left stick in float drives `FUN_81199816` (float/bubble body control, called every frame
from the player update `FUN_811a2774` -> `FUN_8119ac66`), which rotates the body quaternion *(player+0x80) (mirrored in player+0x88):
```
max  = 0.05                                   @0x8119a63a/3e movw/movt (0x3d4ccccd)  (alt mode when [FUN_8105e2f4()+0x394]: max = s24, not patched)
gain = max * -0.15                            @0x8119a678/7c (0xbe19999a)
rate69c = clamp(rate69c*0.94 + gain*in_y, +-max)   0.94 @0x8119a684/88   (pitch)
rate6a0 = clamp(rate6a0*0.94 + gain*in_x, +-max)   0.94 @0x8119a6c4/d0   (yaw; in_x = clamp(..*-25, +-5) -> saturates in 2 frames)
body = R(-rate*0.6 or 1.0) * R(0.15*rates) * body   (every logic frame, no dt)
```
Measured (128-130 s, left stick full): `player+0x6a0` = 0.0500 at both rates; body yaw 87 deg/s @30, 174 deg/s @60 (exactly 2x), coast-down after
release 0.83 / 0.70 per 0.1 s (= 0.94 per frame); 2 s push total 209 deg vs 384 deg. 120 (model): 348 deg/s.
Fix (8 entries): max *= 30/fps (0.025 / 0.0125), decay d' = 0.94^(30/fps) (0.96954 / 0.98465), gain *= (1-d')/(1-0.94) (-0.07616 / -0.03837,
so steady state AND the saturation ramp per second are unchanged), and the absolute lean target `rate*5.0` (@0x8119aa54, `[0x940]==1` pose)
-> *10 / *20 because the rate is now a per-(shorter)-frame value. The cumulative 0.15*rate roll term needs no change (it scales with the rate).

## 13.4 C: float camera at 120
Optional small bump as reported: 120 fps sensitivity term 0.0994 -> 0.1092 (`movt 0x3ddf`, both 0x81060ad6 and 0x8105f14e): default rate
0.7244 -> 0.7342 = +1.3 % rate = +4 % turn speed (cubic). 60 fps unchanged.

## 13.5 Patches (`tools/patches60.py`, EXTRA_PATCHES + one SANCTIONED_REWRITES vmov), 243/243 verified for 60 and 120, 0 rejected
| id | addr | orig | 60 | 120 |
| :-- | :-- | :-- | :-- | :-- |
| `s2x_run_turn_blend_8143441c` | 0x8143441c | movw r0,#0x1d4c | #0x1478 | #0x0e63 |
| `s2x_floatbody_rate_max_8119a63e` | 0x8119a63e | movt r0,#0x3d4c | #0x3ccc | #0x3c4c |
| `s2x_floatbody_gain_lo/hi` | 0x8119a678 / 7c | movw #0x999a / movt #0xbe19 | 0xf9d0 / 0xbd9b | 0x2ea4 / 0xbd1d |
| `s2x_floatbody_decay_a_lo/hi` | 0x8119a684 / 88 | movw #0xa3d7 / movt #0x3f70 | 0x3382 / 0x3f78 | 0x1209 / 0x3f7c |
| `s2x_floatbody_decay_b_lo/hi` | 0x8119a6c4 / d0 | same | same | same |
| `s2x_floatbody_lean_8119aa54` | 0x8119aa54 | vmov.f32 s7,#5.0 | #10.0 | #20.0 |
| `s2x_floatcam_rate_sens_*` (changed, 120 only) | 0x81060ad6 / 0x8105f14e | movt #0x3e19 | #0x3e06 (unchanged) | #0x3dcb -> #0x3ddf |
patch_sites.txt notes 0x8119a678 / 0x8119a6c4 as branch targets: harmless (both paths execute the patched constant load).

## 13.6 Verification (desktop, build_pc60 rebuilt from the regenerated gen60s2, same script)
| | 30 fps | 60 before | 60 after |
| :-- | :-- | :-- | :-- |
| on-foot turn, ratio per frame (118 s window) | 0.750 | 0.933 | 0.866 (= 0.750 per 1/30 s) |
| on-foot 90 % turn time (118 s window) | 0.300 s | 0.567 s | 0.300 s |
| on-foot 90° turn from rest (110 s) | 0.40 s | 0.77 s | 0.43 s |
| float body yaw, steady | 87 deg/s | 174 deg/s | 87 deg/s |
| float 2 s push total | 209.0 deg | 383.7 deg | 208.4 deg |
| float coast-down per 0.1 s | 82 68 57 47 | 151 102 72 49 | 80 67 55 46 |
The 180° reversal window (114 s, target moves with the camera) is 3 % per step slower than 30 fps after the fix (0.81 vs 0.78 per 1/30 s).
120 fps not run (gen120 on a 60 Hz desktop is slow motion); same code path and the same closed-form model (cosine ease, geometric decay),
so expected within ~1 %. gen60s2 / gen120 regenerated (`patches: applied 243 entries`; gen60s2 changed gen_003 + gen_009, gen120 gen_000 + gen_003
+ gen_009). APK not built: rebuild arm64-rel60 / arm64-rel120 and package. No platform_android.cpp change.
Human check: on foot at 120, push the stick sideways from standing: Kat should face the new direction within ~0.3 s; in float, a full left
stick should turn her about 87 deg/s (a quarter turn in ~1 s) and coast to a stop in ~0.5 s.

---

# 14. S25 report #13: cutscenes too fast at 60/120 + systematic timing audit (2026-11-30 / 12-01)

Full inventory: `meta/timing_audit.md` (method, every site with status and patch id). This section has the cutscene cause, the patches and the measurements.

## 14.1 Cause of the fast cutscenes
In-engine cutscenes are "polydemos" (`lua/Game/Demo/*.evb` + `*.lua`, started by `Fn_Common_PlayPdemo`, e.g. `iga_planning_ep08_flower` from
`Event/ep08_a.lua` when the Nevi of the ruins area are gone). The demo object (vtable `0x8150c45c`, update `FUN_810ef908` at slot +0x24) owns the
cut clock `[this+0x1ec]` (75 kHz ticks). Every logic frame it does `step = (int)(playSpeed * 2500.0f)` with a LITERAL 2500 (`movw r1,#0x9c4`
@`0x810efb12`) and adds it to the clock; the cut ends when the clock reaches `(lastFrame-firstFrame+1)*2500`. The same step is stored in
`[this+0x1f4]/[0x1f8]` and used by the demo characters (`FUN_810f0d16`), the demo effects (`FUN_810f065a`: `FUN_810c78be(step/75000)`) and the demo
fade timers, so at 60 / 120 fps the whole cutscene (camera path, character animation, effects, fades) ran 2x / 4x faster. The 2500 here is a
per-frame step, not a frames-to-ticks conversion; timing.md 5.2 had put `FUN_810ef908` in the "keep" list because the same function also contains the
genuine `*2500` length conversion (`0x810efaf4`). OnBegin pre-rolls the clock with `-2500*playSpeed` (`0x810ef974`), and
`startDelayFrame`/`endDelayFrame` (30 fps frames, `CONST.DELAYFRAME = 4`, minimum 1) are counted down by 1 per frame.

## 14.2 Patches (`tools/patches60.py`; 275/275 verified for 60 and 120, 0 rejected)
* `s2x_polydemo_step_810efb12`: `movw r1,#0x9c4` -> `#0x4e2` (1250) / `#0x271` (625).
* `s2x_polydemo_preroll_810ef974`: `movw r0,#0x9c4` (negated) -> 1250 / 625.
* `s2x_polydemo_delayframes_810ef784`: sanctioned 30-byte rewrite of the loader tail of `FUN_810ef418` (clamp to >= 1, then `lsls #1` / `#2`; no branches,
  `IT lt` blocks; checked in unicorn for N = 0, 1, 4, -1). `verify_entry` now also accepts a sanctioned rewrite whose instruction count differs
  (exact original/new disassembly strings, same byte length).
* Audit wave (details in timing_audit.md tables 3 and 4): 8 entries for the attack facing blends that are restarted every frame
  (AtkCombo, AtkCounter, GravityKick, Typhoon; same quadratic bug as the Run turn of section 13) and 21 entries for per-frame velocity decays
  (combo / counter / jump-kick lunges, Typhoon, Kat's hit knockback, CatWarp, enemy knockback decay + per-frame gravity, external push, a player sub-object).
  `char+0x1b0` is the per-frame velocity request in m/s (0 at the start of each action update; Run fills it with root-motion delta * DAT_81528284),
  so an impulse multiplied by a constant every frame dies 2x / 4x faster and travels 1/2 / 1/4 of the distance at 60 / 120. Fix: k -> k^(30/fps).

## 14.3 Measurements (desktop, `gr_probe_words`, `GR_PROBE_WORDS=1`)
Tooling added: `gr_probe_words(c, tag, base, off, n)` (runtime/core/framedump.cpp, file `probe_words.txt`, window `GR_PROBE_T0/T1`) for temporary
gen lines, and `GR_PROBE_CALLHIST=1` in `rt_call` (runtime/core/rt_imports.c; `callhist.txt`: indirect call targets per second in the window).
Temporary probe lines were placed with a scratch script and removed again (gen*/ canonical).

Opening cutscenes of a new game (empty save, `GR_AUTOTOUCH="70-165/1.5:0.5,0.5;0.5,0.35;0.5,0.65"`), polydemo update probe:
| demo | build | logic frames | step | demo time | wall time | fps |
| :-- | :-- | :-- | :-- | :-- | :-- | :-- |
| ep00_00p_cuta | 30 (build_core, gen) | 481 | 2500 | 16.033 s | 16.133 s | 30.0 |
| ep00_00p_cuta | 60 (build_pc60, gen60s2 after the fix) | 962 | 1250 | 16.033 s | 16.370 s | 59.1 |
| ep00_00p_cutc | 30 | 351 | 2500 | 11.700 s | 11.933 s | 30.0 |
| ep00_00p_cutc | 60 | 702 | 1250 | 11.700 s | 12.047 s | 59.1 |
Before the fix the 60 build advanced 2500 per frame: the same 481 / 351 frames at ~59 fps = 8.2 s / 5.9 s (2x fast); at 120 fps 4x fast,
which matches the ~3 s flower cutscene in the tester video (`fb_1130b/run.mp4` 29.5-33.2 s). The 60 wall time is 1.5 % longer than 30 only
because the desktop ran at 59.1 fps; startDelay went 1 -> 2 frames as intended. 120 fps was not run (gen120 on a 60 Hz desktop runs in slow motion);
its step is 625 by the same code path.

Audit items, Lost City Ruins save, Continue, dialogue taps to 105 s, then Kat stands still while the Nevi come to her and Square is pressed
every 0.5 s from 125 to 165 s (scratch script `script_wait.txt`). Probes at the top of AtkCombo update (player 0..0x280, S 0..0xa0),
PlayerActionDmgKnockback update (S[0]) and EnemyActionKnockback update (enemy vel, S 0..0x60). The fights diverge between the two
builds (enemy AI), so per-frame ratios are compared, not single events:
| quantity | 30 fps (gen) | 60 fps (gen60s2, fixed) | expected 60 (= same per second) | 60 before the fix |
| :-- | :-- | :-- | :-- | :-- |
| combo lunge velocity S[0x50] ratio per frame | 0.850 (0.938 -> 0.797) | 0.922 (1.493 -> 1.377) | 0.922 | 0.850 (2x faster decay, 1/2 distance) |
| Kat hit knockback S[0] (v0 = 12.0 both) ratio / time to 10 % | 0.800 / 0.384 s | 0.894 / 0.350 s | 0.894 / 0.35-0.37 s | 0.800 / 0.18 s |
| enemy knockback impulse S[0x30] ratio per frame | 0.800 | 0.894 | 0.894 | 0.800 |
| combo facing toward the target, remaining-angle ratio per frame | 0.777 (25 % per frame) | 0.87 (yaw steps -21.4, -18.6, -16.1, -14.0, -12.2 deg) | 0.866 | 0.933 (half speed) |
The facing and the lunge only run with a locked target, which this scenario gives; the counter, gravity kick, Typhoon, jump kick, CatWarp,
push and player-sub-object decays use the same formula on the same kind of field but were not triggered by the script.

## 14.4 Not tested / open
* 120 fps: not run (desktop is 60 Hz); all 120 values come from the same formulas (step 625, k^(1/4), T' from the cosine model).
* The flower cutscene itself was not reached on desktop (needs the Nevi fight); the opening polydemos use the same update function.
* Lua `for ... wait()` loops (captions / mission banners resume early) cannot be fixed by eboot patches (timing_audit.md C9).
* Movement-control items found by the audit are reported, not changed (controls frozen): Slide helper facing blend `0x81436262` (T 0.1),
  air movement `FUN_811a469c` (facing T 0.2/1.0 + vel *= 0.85), gravity alignment `FUN_811a1d7e` (T 0.3), Run/Jump/Dodge/GravityGrab/Slide/Tornado
  per-frame decays (timing_audit.md table 4).
* Boss code and the unidentified decays in timing_audit.md table 4 ("open").

## 14.5 Regeneration (done)
```
python tools/patches60.py      # 275/275 verified (60 and 120), 0 rejected
python recomp/main.py --patches meta/patches_60fps.json  --patches meta/patches_widescreen_markers.json --stage 2 --out gen60s2
python recomp/main.py --patches meta/patches_120fps.json --patches meta/patches_widescreen_markers.json --stage 2 --out gen120
```
`patches: applied 275 entries (stage <= 2)` + 1 widescreen marker for both. Changed TUs vs the 243-patch set: gen_000, gen_001, gen_003, gen_004, gen_009
(gen60s2 and gen120). build_pc60 rebuilt and smoke-run; APK not built (arm64-rel60 / arm64-rel120 need those TUs + relink).
Human check (phone, 60 and 120): the flower cutscene in the ruins should take as long as at 30 fps (camera pull-back from the flower to Kat,
then the tutorial text); when Kat is hit she should slide back as far as at 30; kicked Nevi should fly as far as at 30; Kat should turn to face
a locked enemy as quickly as at 30 during a combo.

---

# 15. S25 report #14 item 1: "float exit near ground hangs, then snaps to standing" (2026-12-01) - MEASURED, NOT PATCHED

## 15.1 Float cancel path measured 30 vs 60 (desktop, identical)
Action vtables (alphabetical, slots +0x14 enter / +0x18 exit / +0x1c update): Float 0x815181d4 (`FUN_8142a308` / `FUN_8142aad4` / `FUN_8142abd0`),
Jump 0x81518298 (`FUN_8142dd0c` / `FUN_8142e410` / `FUN_814307e8`), JumpLanding 0x815182ec (`FUN_81432270` / `FUN_81432b80` / `FUN_81432bd4`),
Idle 0x81518260 (update `FUN_8142d2cc`), Run 0x81518368 (update `FUN_81433904`). Cancel = Vita L (script `L2`); a second R (`R2`) is a gravity shift,
not an exit. Float update exit: `[sub+0x44]==2 || [sub+0x48]==2` (button-event ages `player+0x2a18 + 8*i`, ticks, `< 0x445c`) -> `FUN_810536d4`
(gravity mode `player+0x940 = 2`), `sub+0x43 = 1`, return 0x50001 -> Jump.
Probe: temporary `gr_probe_words` lines at the top of the five updates (player 0x40..0x140, 0x680..0x700, 0x7d0..0x890, 0x900..0x960, 0x2a18..0x2a68,
*(player+4), *(player+0x80/0x48/0xf0)); Lost City Ruins save, R2 at 115 s (float), L2 at 117 s, R2 121 s, L2 122 s. Lines removed again (gen*/ canonical,
original mtimes restored).
| | 30 fps (gen) | 60 fps (gen60s2) |
| :-- | :-- | :-- |
| Jump (fall) duration, 1st / 2nd cancel | 0.400 / 0.400 s | 0.383 / 0.333 s (start height differs by the hover bob) |
| fall velocity `player+0x83c` per frame | -0.5 (= -15 m/s^2) | -0.25 (= -15 m/s^2) |
| fall distance `player+0x884` at landing | -1.12 m | -1.06 m |
| body tilt blend back to upright (*(player+0x48), elapsed `+0x74`, duration `+0x78` = 1.0 s) | dt based | dt based (same curve per second) |
| JumpLanding | 1 update, then Idle in the same frame | same |
| body quat at landing -> Idle (0.05 s blend to identity) | x 0.067 -> 0 | x 0.129 -> 0 |
So the cancel -> fall -> land path has no unscaled frame constant: gravity, fall time, landing detection (event age 0x2a20 < 17500 ticks),
landing state length and the body-upright blend all match per second. In both builds Kat is still tilted when she lands and Idle snaps her upright
(the "snap" exists on 30 too). The tilt held while floating differed (quat x 0.102 @30 vs 0.183 @60, no stick input), but the body rates
`player+0x69c/0x6a0` were 0 in both and the float pose parameters `player+0x694/0x6a8/0x6b0` are random draws (`FUN_8114b768` in `FUN_8119ac8c`:
0x6a8 = 1.605 @30 vs 1.012 @60 in these runs), so this is not proven to be a frame-rate effect.

## 15.2 What the tester video shows
`fb_1201/v2_floatexit.mp4` 2.25-3.15 s (30 fps crop): Kat does a GRAVITY KICK into a Nevi, rebounds with a backward somersault, stays upside down
at about the same height for ~0.2 s (2.68-2.88 s) and is standing on the ground in the next frame (2.92 s). That is the gravity-kick impact rebound,
not a float cancel. Candidates on that path (not patched):
* `FUN_811a469c` air movement (called every frame from the gravity-kick helper `FUN_81423428` and from Jump, DmgBlown, Tornado): `vel *= 0.85` per frame
  @0x811a46f8 and the restarted facing blend @0x811a4bce (T 0.2/1.0 s). At 60 the rebound velocity dies 2x faster per second (half the distance),
  which reads as "stops in the air". timing_audit.md lists it as **open, controls frozen** (shared by every airborne action, so a change affects jump
  air control that the tester froze). 60/120 values if approved: 0.92195 / 0.96019 (k^(30/fps)); facing T 0.1397/0.0982 (0.2) per the s13 formula.
* `FUN_81423428` @0x81423b48: `player[0x868] *= 0.6` per frame (gravity-kick flight term, timing_audit.md open). 60/120: 0.77460 / 0.88011.
* Rebound seed `player+0x868 = player+0x838 * 0.6` (`FUN_81423428`, path returning 0x30001) is one-shot (OK); the kick timers (`sub+4 > 30000`,
  `sub+0x28`) are tick based (OK).
Next step (needs a lock-on gravity kick, hard to script): probe `FUN_81423428` + `FUN_811a469c` velocity and position during the rebound at 30 vs 60,
or ask the tester whether the hang also happens after a plain L cancel (our measurement says it should not) or only after kicks.
No patch added; patches_60fps/120fps.json, gen60s2, gen120 unchanged (275 entries).

# 16. S25 report #15 item 2: float release near the ground (re-check) + float right-stick +15% (2026-12-02) - MEASURED, NOT PATCHED

## 16.1 Low releases, 30 vs 60 (desktop, real position)
Kat's world position is `*(player+0x1c4) + 0x68..0x70` (y at +0x6c, mirrored at +0xfc). Script (ruins save): R2 then L2 after 0.1 / 0.25 / 0.5 / 1.0 / 2.0 s
(110 / 114 / 118 / 122 / 126 s). An L2 press within the first 0.6 s of a float is held until the float has lasted 0.6 s (`sub+0x4c` vs `0.6*75000`
in the Float update, `sub+0x3d` set) at both rates, so the three early releases all exit at 0.6 s, about 0.4-0.6 m above the ground while Kat is still rising.
| release | 30 fps: Jump (fall) time / landing | 60 fps: Jump time / landing |
| :-- | :-- | :-- |
| 0.1 s (exit at 0.6 s) | 0.287 s, JumpLanding 1 frame -> Idle | 0.277 s, same |
| 0.25 s | 0.283 s | 0.292 s |
| 0.5 s | 0.284 s | 0.254 s |
| 1.0 s | 0.366 s | 0.349 s |
| 2.0 s | 0.333 s | 0.317 s |
Trajectory of the first release (y, m): 30 fps rises 4.699 -> 4.758 for 1 frame, then falls 4.742, 4.708, 4.658 ... 4.292 (landing, 0.25 s after the peak);
60 fps rises 4.513 -> 4.533 for 1 frame, then 4.529, 4.521 ... 4.096 (landing, 0.26 s after the peak). Fall speed per second is the same (velocity
`player+0x838` y: -0.5 per frame @30, -0.25 per frame @60). The landing frame is detected slightly earlier above the ground at 30 (0.13 m vs 0.02 m),
so the landing-to-Idle position snap is LARGER at 30 (4.292 -> 4.158) than at 60 (4.096 -> 4.076). No pause in the air was seen at 60.
`player+0x80c` (the post-revert hover timer, 10000 ticks, set by `FUN_810537b4` only when airborne and `[*(player+0xc)+0x8c] > 0`) stayed 0 in all
releases, so the `vel *= 0.85` branch of `FUN_811a469c` (@0x811a46f8, only runs while `0x80c != 0`, returns before gravity) was not exercised. That branch
is the one place on this path that can hold Kat in the air with no gravity for 0.133 s with a per-frame decay (0.85^4 = 0.52 at 30 vs 0.85^8 = 0.27 at 60);
if the tester's case enters it, the k^(30/fps) fix is movw/movt @0x811a46f8/0x811a4700 0x3f59999a -> 0.92195 (0x3f6c0535) / 0.96018 (0x3f75cea8).
`0x81423b48` (*0.6) belongs to the gravity-kick helper `FUN_81423428` and is not on the plain release path.

## 16.2 Not applied (permission)
The coordinator relayed tester permission for two control changes (16.1 if a cause is found, and float right-stick +15%: `s2x_floatcam_rate_sens_*`
@0x81060ad6 / 0x8105f14e movt 0x3e06 -> 0x3e33 (60, rate 0.9127 -> 0.9566 = turn x1.152) and 0x3ddf -> 0x3e13 (120, rate 0.7342 -> 0.7691 = turn x1.150)).
The edit to tools/patches60.py was blocked by the session's permission check (controls are frozen per the user's standing instruction; a relayed agent
message is not user consent). patches60.py, the patch JSONs, gen60s2 and gen120 are unchanged; no libs rebuilt. The values above are ready to apply once
the user confirms directly. Not checked: whether `FUN_81061c1e` (float camera update that calls FUN_81060aaa) also runs during the gravity slide.

## 16.3 Applied (Dec 2, user approval in the main session; patches60.py edited by the main session, 277 entries verified)
| id | addr | 60 | 120 |
| :-- | :-- | :-- | :-- |
| `s2x_floatcam_rate_sens_81060ad6` / `_8105f14e` | 0x81060ad6 / 0x8105f14e movt | 0x3e06 -> 0x3e33 (rate 0.9566, float right-stick turn x1.15) | 0x3ddf -> 0x3e13 (rate 0.7691, x1.15) |
| `s2x_air_vel_decay_lo/hi_811a46f8` | 0x811a46f8 movw / 0x811a4700 movt (0.85) | 0x0535 / 0x3f6c (0.92195) | 0xcea8 / 0x3f75 (0.96018) |
gen60s2 / gen120 regenerated (`applied 277 entries` + 1 widescreen marker; only gen_000.c and gen_003.c changed in each). The float camera update
`FUN_81061c1e` (which calls FUN_81060aaa) does not run on foot (callhist: 0 calls while running, 58.5/s while floating); gravity slide was NOT checked
(cannot be started by the desktop input script). Desktop 60 fps sanity (build_pc60 rebuilt, ruins save): float, right-stick turn in float, L cancel and
landing, run + jump + landing anim (JumpLanding 0.7 s) all ran, no crash, ~57-59 fps; turn speed not re-measured numerically.
