# New-game softlock in the gravity intro (tester fb_1202b item 5) - FIXED (60/120 fps only)

Symptom (S25+, 60 fps, `fb_1202b/v1_opening_freeze.mp4`): after "Save Eugie!" Kat is thrown through the air by the gravity cubes,
lands on a curved ramp next to the cat and stands there. The Kaiwa "I'm... I'm standing on a wall...?!" (Kat surprised + Dusty,
`KaiwaDemo/ep01_99_01k`) never appears, control stays locked, nothing progresses.

## 1. What the script waits for (event `ep01_c`, Gravite.psarc `lua/Game/Event/ep01_c.lua`)
`objective_window`: Kaiwa ep01_04k -> polydemo ep01_05p -> captions -> `Fn_set_bridge_gravity(true)` (activates gravity cubes
`ep01c_bridge_01..04` / `bridgewall_01..03`). The cubes flip Kat's gravity -Y -> -Z -> -X -> +Z (+X) and throw her onto the bridge wall.
The sequence only continues when Kat ends up inside `cubesensor_gravitydone`: `gravitydone_OnEnter` -> `shift_2` ->
control_prohibit, `Fn_Common_Wait(90)`, `Fn_Common_Kaiwademo('ep01_99_01k')`, then the pipe section. There is no timeout / fallback.

Phone log: `ep01_99_01k.lua` is never opened (ep01_04k at 216 s is, so everything up to the throw ran); no import/file/audio errors.

## 2. Reproduction (desktop, no human needed)
Save hack: copy of `meta/tester/ruins_save/save` with the event name string in `data0000.bin` (offset 0x4643) changed
`ep08_a` -> `ep01_c` (same length, no checksum). Continue (GR_AUTOTOUCH) loads straight into ep01_c (ep01_04k Kaiwa at ~55 s);
CROSS every 4 s from 80-108 s pages it; the throw happens without any input. Result:
| build | landing | ep01_99_01k |
| :-- | :-- | :-- |
| 30 fps (build_core, gen) | on the bridge wall by the pipe | opened at 138.4 s -> works |
| 60 fps (build_pc60, gen60s2) | curved ramp next to the cat (same picture as the phone video) | never -> softlock |

## 3. Cause (measured)
Probe of the player struct on every `PlayerActionJump::update` (0x814307e8, = the gravity fall) in both builds:
gravity dir `player+0x2a90` and velocity `player+0x838`. After each gravity change the velocity part across the new gravity
decays by **exactly 0.95 per logic frame in both builds** (ratio per frame 0.9500 at 30 and at 60). The acceleration along gravity
matches (per second). So at 60 fps the sideways momentum dies 2x faster per second, the arc is different, the flight is 8.5 s
instead of 9.7 s and Kat lands outside `cubesensor_gravitydone`.

Code: `FUN_811a469c` (air movement, called by the Jump update), gravity mode, no steering input (branch at 0x811a4d2c):
`v = v_par + v_perp * player[0x1dc]` with player[0x1dc] = 0.95 (a parameter; neighbours 0x1d4 = 7.2 accel used with dt,
0x1d8 = 10 max speed), applied once per frame without dt. timing_audit.md had this function on the "open, controls frozen" list only
for its other constants (facing T, the 0.85 lunge decay which is already patched); this damping term was not listed.

Causality check: same 60 fps exe with player[0x1dc] forced to 0.95^(1/2) = 0.97468 before every Jump update (temporary probe exe):
Kat lands on the wall and ep01_99_01k opens at 138.2 s (30 fps: 138.4 s).

## 4. Fix
`tools/patches60.py`: new entry `s2x_gravfall_drift_damp_811a4d48` (+ SANCTIONED_REWRITES 0x811A4D48), 20 bytes, same instruction
count, VFP/NEON only, no branches into the range, r0 dead after it (function returns, callers reload r0):
```
orig : vorr d2,d0,d0; vdup.32 d0,d1[0]; vpadd.f32 d2,d2,d2; adds.w r0,r4,#0x1dc; vld1.32 {d1[]},[r0]
60   : vpadd.f32 d2,d0,d0; vdup.32 d0,d1[0]; adds.w r0,r4,#0x1dc; vldr s2,[r0]; vsqrt.f32 s2,s2          (k^(1/2) = 0.97468)
120  : vpadd.f32 d2,d0,d0; vdup.32 d0,d1[0]; vldr s2,[r4,#0x1dc]; vsqrt.f32 s2,s2; vsqrt.f32 s2,s2     (k^(1/4) = 0.98726)
```
(`vorr+vpadd d2,d2,d2` == `vpadd d2,d0,d0`, which frees the slot for the sqrt; the vmla reads only d1[0] = s2.)
`python tools/patches60.py` -> 278/278 verified for 60 and 120 (was 277), only this entry added. gen60s2 and gen120 regenerated
(`recomp/main.py ... --stage 2`, same command as attack_timing.md 14.5); only `gen_003.c` changed in each. 30 fps (`gen/`) untouched.

Note on "controls frozen": this is not stick / float / turn / camera code and no existing control patch changed. It does change
how long Kat keeps sideways momentum in an unsteered gravity fall at 60/120 fps (back to the Vita / 30 fps value). With stick
input the other branch (max-speed clamp) runs and is unchanged.

### Secondary fix (timing, not the softlock): Lua frame-count loops
`Fn_Common_ViewCaption_Block` / `Fn_Common_ViewObject_Block` (EventScript_Common.lua) wait `for i=0,t*30 do wait() end`, i.e.
frames, so captions / mission banners that block the script ended 2x/4x early at 60/120 (in ep01_c the gravity switch came 1.5 s
early; timing_audit.md C9). `runtime/core/fios.c` (`lua_fixup`): when one of these chunks is read from the psarc, the bytecode
constant 30.0 of exactly these loops is scaled by the fps factor (taken from the patched wait() constant at 0x815a41ee, so 30 fps
builds are untouched). Entries are checked by path suffix, file size and the original bytes. Sites: EventScript_Common +0x82b3 (P62)
and +0x8089 (P59), ep01_c +0x72e9 (shift_2 hint delay). A scan of all 1133 Lua files finds only 8 such loops (the rest are in
`e3_b.lua` / `World/test_mob`, unused). Log line `lua framefix: ... 30.0 -> 60.0`; `GR_LUA_FRAMEFIX=0` disables.
Measured: with it the 60 fps ep01_c caption/throw timeline matches 30 fps (Kat lifted at the same second); alone it does NOT fix the landing.

## 5. Verification
* Desktop, 60 fps exe = build_pc60 objects + patched fios.c (scratch relink): see table in section 3 (forced k) - progresses.
* Desktop, rebuilt build_pc60 from the regenerated gen60s2 (real patch): see section 6.
* 120 fps not run (desktop is 60 Hz); same code path, k^(1/4).
* APK not built (coordinator). Phone check: new game -> gravity intro: after "Save Eugie!" Kat should land on the wall near the pipe
  and the "I'm standing on a wall...?!" dialogue should appear ~3 s later.

## 6. Final build check
build_pc60 rebuilt under `.genlock` with `ninja -j3` (gen60s2/gen_003.c + relink; it also picked up other agents' pending
gxm changes). Same save hack + script: log shows the three `lua framefix` lines and `KaiwaDemo/ep01_99_01k.lua` opened at
138.6 s (30 fps reference 138.4 s) -> the sequence continues. Before the fix the same run never opened it (stuck through 170 s).

For the APK: arm64-rel60 / arm64-rel120 need `gen_003.c` recompiled (gen60s2 / gen120) and every lib needs the new
`runtime/core/fios.c` (inert at 30 fps). Desktop repro kit (scratch, not in the repo): patch `data0000.bin` of the ruins save at
0x4643 `ep08_a` -> `ep01_c`, Continue, `press:80..108/4s:CROSS`, check for `ep01_99_01k` in the log by ~140 s.
