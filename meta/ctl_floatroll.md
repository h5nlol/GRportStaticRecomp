# Float camera rolls hard on each R press after a gravity fall (fb s25_19 F1) - FIXED (2026-12-07)

Tester (APK 0.19.0, 120 fps, `meta/tester/fb_1207/float_cam.mp4`): in float, every R press (shift / stop mid-air) rolls the camera
hard, 90 deg or more. Only after using gravity fall (hold Cross) and flying around. User approved changing float camera code for this
bug only ("Yes, fix the roll").

## Cause (static, ELF disassembly)
Float and gravity fall share one camera: `cam:pl_fall` = object at camBlock+0x298 (`FUN_8105e8f8`, vtable 0x81508a04), update
`FUN_81061c1e` -> `FUN_81060aaa` (stick/gyro aim) -> `FUN_8105f4d6` (follow, leveling, shake) -> `FUN_8105f1f4`; the camera orientation
is `this+0xa0` (copied to camMgr+0x110).

Camera request flags: `camInput = 0x81684220`; requesters OR bits into `+0x380`, `FUN_81059b0e` turns them into edge events `+0x384`.
Bit 4 is raised by the player actions on each gravity shift / float start (0x814307ac and 0x814309b0 in PlayerActionJump, 0x814298b2,
0x81439e44, 0x81401e2c, 0x8105394e).

`FUN_8105f4d6` on bit 4 (0x8105f77e..0x8105f84e):
```
ux    = x of world up (0,1,0) in camera space             (8138ac14 with conj(cam))
angle = -0.07 * ux                                         (movw/movt r0 0xbd8f5c29 @0x8105f7b4/b8)
q     = roll quat(angle)                                   (8138ae30)
interp(this+0xc0): start = identity, end = q, t(+0xec) = 0, duration(+0xf0) = 1.2 s
```
and every logic frame (0x8105f852): `if (t < 1.2) cam(+0xa0) = cam * *interp.out` (also stored to +0x70).
The interpolator is advanced with real dt at the end of the function (0x81060a82: `FUN_8138b448(this+0xc0, DAT_81528280)`), so it
runs for 1.2 s wall time, but the rotation it outputs is an ABSOLUTE (identity -> q) value that is composed onto the camera EVERY frame.
The applied roll is the sum over frames. Measured (section "Evidence"): sum = 12 x end angle at 30 fps (36 frames, mean ease 1/3),
so the total is 12*0.07*ux = 0.84*ux rad (48 deg per unit ux) at 30 fps: a partial horizon-leveling nudge. Unpatched it is 2x at 60
(1.68*ux) and 4x at 120 (3.36*ux = 193 deg per unit ux). With a level camera ux = 0 and nothing happens, which is why it only shows
after a gravity fall / flying around has left the camera rolled. Example from the probe run: roll -78 deg, ux 0.81 -> 30 fps (and the
patched build) roll back 39 deg to -39; unpatched 120 fps would roll 156 deg, from -78 to about +78, and the next R press flips it back
(the tester's "every R press, 90 deg or more").

Checked and NOT the cause:
* `s2x_gravfall_drift_damp_811a4d48`: the rewrite is equivalent (d0[0] = dot via vpadd, vmla reads only d1[0] = s2 = k^(1/4); s3 unused);
  it only touches player velocity.
* `s2x_floatcam_rate_*` (s12/s13): s17 is only the stick rate (0x81060ce4/0x81060d10/0x81060d28 + [r8]); the 1.0 in s16 (0.5/s16) is untouched.
* `s2x_floatbody_*`, `s2x_run_turn_blend_*`, platform/input stick code: not involved.
* Other `FUN_8105f4d6` slerps (timers +0x148/+0x14c/+0x150/+0x154, t = 0.12/0.15/0.2/0.25 per frame toward a target) are per-frame
  factors too (converge faster at 120) but are bounded by their target; not changed (frozen area, not this bug).

## Fix
`tools/patches60.py`, new `EXTRA_PATCHES` entry (movt only, exact halves of the float):

| id | addr | orig | 60 | 120 |
| :-- | :-- | :-- | :-- | :-- |
| `s2x_floatcam_level_roll_8105f7b8` | 0x8105f7b8 | movt r0,#0xbd8f (-0.07) | #0xbd0f (-0.035) | #0xbc8f (-0.0175) |

All per-frame rotations are about the same camera-local axis, so they add: N frames * angle*30/fps keeps the 30 fps total (Riemann sum of
the same ease curve over 1.2 s). Steering, stick sensitivity, float body rotation and turn code are untouched.

`python tools/patches60.py` -> 302/302 verified for 60 and 120, 0 rejected. gen60s2 and gen120 regenerated (`applied 302 entries`);
only `gen_000.c` changed in each.

## Evidence (desktop, build_pc60 60 fps, patched)
Temporary probe exe (`build_pc60/grport_probe_floatroll.exe`, scratch): a `gr_probe_words` line at the top of `f_8105f4d6` in gen60s2
(removed again; gen60s2 is canonical, md5 of gen_000.c back to the regenerated one) logged this+0xa0..0x104, *[this+0xc0] (interpolator
output) and camInput+0x380..0x388 every frame. Lost City Ruins save, Continue (`GR_AUTOTOUCH`), CROSS every 1 s 50-170 s (dialogue; taps at
0.9,0.9 no longer advance it with GR_ASPECT 2.1667), then R2 float 175 s, right stick up-right, R2 shift, CROSS + left stick (fast fall),
R2 stop, ... (`build_pc60/script_floatroll.txt`, runner `build_pc60/run_floatroll.sh`). Roll = angle of world up in the camera plane.

| trigger (log s) | roll before | interp. end angle | frames | summed interp. output | roll change |
| :-- | :-- | :-- | :-- | :-- | :-- |
| 180.19 | 15.0 | 0.42 | 37* | 7.8 | -15.2 (stick input in the window) |
| 189.52 | -78.0 | -1.63 | 72 | 39.2 | +39.2 |
| 193.07 | -38.8 | -1.05 | 72 | 25.1 | +25.1 |
| 197.08 | -13.7 | -0.40 | 72 | 9.5 | +9.5 |
(degrees; sign of the summed column is my axis convention.) The roll change equals the sum of the per-frame interpolator outputs
exactly, the window is 72 frames = 1.2 s at 60 fps, and sum/end = 24.0 (12 at 30 fps with the 2x angle -> same total). Patched, each R
press now rolls the camera back toward level by about half its roll, no overshoot, i.e. the 30 fps behaviour.

## What is not verified
* No unpatched 60/120 measurement (only the closed form above: same code path, N frames x the same angle). 120 fps not run on the
  desktop (60 Hz, gen120 is slow motion there); gen120 gets exactly the 1/4 constant, the total is again 12 x 0.07 x ux.
* Not checked by eye against a Vita / 30 fps recording; the 30 fps reference here is the closed form (identical math with 36 frames).
* The bounded slerps in FUN_8105f4d6 (shake / shift re-aim, 0.12-0.25 per frame) still converge faster at 60/120; not touched.

## Builds
build_pc60 rebuilt from the regenerated gen60s2 under `.genlock` (ninja -j3, gen_000 only) and sanity-run (see below). APK not built:
arm64-rel60 / arm64-rel120 need `gen_000.c` (gen60s2 / gen120) recompiled + relink.
Human check (phone, 120): float, gravity-fall with Cross and fly around until the horizon is tilted, then press R a few times (stop /
shift): the camera should ease back toward level by part of the tilt over ~1 s, never roll past level.
Sanity run (clean build_pc60/grport.exe, same script, 205 s): no crash or errors; float/shift/stop sequence identical to the probe run
(floating toggles at 175.0/179.7/183.5/186.7/189.5/191.2/193.0/195.2/197.0 s); gameplay frames render normally (shots in
build_pc60/data_floatroll/shots). Scratch files left: build_pc60/grport_probe_floatroll.exe, script_floatroll.txt, run_floatroll.sh, data_floatroll/.
