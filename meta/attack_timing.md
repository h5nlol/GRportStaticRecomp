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
