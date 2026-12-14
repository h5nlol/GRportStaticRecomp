# ctl_fplook — first-person ("subjective") look at 60 fps: INTERIM, root cause NOT yet pinned

Status: analysis incomplete (about 10 min budget used). No patch entries are given below because I have not verified a culprit constant. I won't guess at VAs.

## What is established
- `subjective_demo` (decomp_006.c:48645/48687, inside `FUN_811a1d7e`) calls `FUN_8104f314(DAT_81527518,"subjective_demo",1/0)`.
  That reaches `FUN_8104e90e` (decomp_001.c:12124; the name compare is at 12482-12494). It sets the camera-manager byte `*(DAT_8152751c+0x577)` through `FUN_810b4c26`, and clears the `+0x188` object via `FUN_810dc8fc`.
  `+0x577==0 && +0x575!=0` gates the "view control" camera script calls (decomp_002.c:35560, 36318, 39089, 39286, 39554).
- `view_control_and_subjective` is a different thing. `FUN_81059ee4` (decomp_001.c:23634, compare at 23792-23804) just sets or clears bit 0x10 of the flag word at `+0x378/+0x37c` of `FUN_8105e2f4()` (= `&DAT_81684220`, camera state).
- `SetEnableSubjectiveDemoViewControl` (`FUN_810ce542`, decomp_002.c:63303) writes `FUN_8105e2f4()+0x3e`. The scripts use it to turn the player's view control on in the opening.
- `FUN_8106d9b6()` = `&DAT_816846f8`. Its `+0x29` is a "subjective camera active" byte.
- The camera that consumes this is `PlayerCamera`, with these functions:
  - `FUN_8105ce4a` (decomp_001.c:27013): stick and gyro aiming.
  - `FUN_8105b494` (25224): the blend toward the target.
  - `FUN_8105e22a` / `FUN_8105e250` (28573 / 28592): when `+0x29 && +0x3e`, set `PlayerCamera+0x148` / `+0x140`.
- In `FUN_8105ce4a`, when `+0x29 && +0x3e` is true, the normal stick block (27745, `goto LAB_8105de2e`) is skipped. The gyro block (28324-28500) then takes its `else` branch, which only copies the stored quat and returns.
  So the subjective view is NOT driven by the generic stick code. A separate consumer of `PlayerCamera+0x140 / +0x148 / +0x110` must exist. I haven't located it yet.

## fps-sensitive constants seen in the PlayerCamera path (not yet tied to the bug)
Stick path (`FUN_8105ce4a`, decomp_001.c:27853-27893):
- `x = clamp(raw + prev*0.5, ±lim)` per frame, stored at `PlayerCamera+0x120/+0x124`, with a 0.1 deadzone.
- Yaw step = `stick * sens * DAT_81528280 * pi/180`. This one is dt-correct.
- The 0.5 feedback is a per-frame IIR. It has the same steady state at any fps, but a different transient.

`FUN_8105b494` (decomp_001.c:25526-25532), per frame:
- `+0x130 += (0.5-+0x130)*0.03`
- `+0x10 += (cam+0x1f8 - +0x10)*0.35` (`0x3eb33333`)
- `+0x13c` is a tick countdown, decremented by `DAT_81528288` (dt-correct).

Gyro: absolute orientation `q_rel` slerped by factors 0.5 (`0x3f000000`) and 0.15 (`0x3e19999a`, the sensitivity term). These are per-frame, but they would make the view lag less at 60 fps, not more.

## Next steps (to refine)
1. Find readers of `PlayerCamera+0x140` and `+0x148`, and the `FUN_8106d9b6()+0x29` writers. That is the real subjective look code.
2. Check whether the subjective path uses a per-frame decay or spring on `FUN_8105ce4a`'s `+0x110/+0xa8` quat.
3. Then derive `_kpair` / `_lpair` patches (60 / 120).

## Follow-up (Task B second pass) - still no patch, scene not reached by script

New static findings:
- The subjective view is not a separate camera class. The camera manager mode 4 = `"cam:pl_close"` (`FUN_81058df8` name table:
  pl_main / pl_fall / pl_tgtInAir / pl_slide / pl_close); `FUN_811a1d7e` (player -> camera feed) switches to mode 4 and sends
  `subjective_demo` when `cam+0x3e` (SetEnableSubjectiveDemoViewControl) is set and the camera mode is 0.
- `FUN_8106d9b6()` = `&DAT_816846f8` is the per-frame "area camera request" filled by `FUN_8106d962` (priority, distance in d0,
  quat/target at +0x10, params +0x20/+0x24, +0x28, **+0x29 = subjective flag**). Its only caller is `FUN_810f6b90`, the camera-setting
  volume update (`camera_setting*_OnEnter` areas, volume fields +0x120 target, +0x180/+0x184 params, +0x188/+0x189 flags). The
  request is cleared every frame by `FUN_81059250` / `FUN_81067072`. So subjective = player inside a camera-setting volume with the
  subjective flag AND the script's SetEnableSubjectiveDemoViewControl(true).
- In subjective mode `FUN_8105ce4a` skips the normal look code (8105d3e6 -> 8105de2e). Without gyro it copies a quaternion built
  from `FUN_8105aa32` into PlayerCamera+0xa8 / +0x110 and returns (8105e13c..). `FUN_8105aa32` is pure geometry: look rotation
  from the camera position (+0x20) to the volume target (`DAT_816846f8+0x10`), plus the +0x18c tick countdown (dt-correct).
  With gyro (8105de62..8105e0d0) it is `limit(FUN_8105c2d6(+0xa8, gyro quat DAT_8168c2d0))`; `FUN_8105c2d6` is also pure
  math (atan/sin polynomials, no per-frame factor). +0x148 = gyro re-centre request (slerp 0.5 once), +0x140 set by `FUN_8105e250`.
- `cam+0x350/+0x358` (= right stick `DAT_8168c390`, written by `FUN_81059944` when view control is allowed) is the look input of
  the normal path; in subjective mode PlayerCamera does not read it.
So no fps-dependent constant was found on the subjective path inside PlayerCamera; the remaining suspects are downstream /
upstream: `FUN_8105b494` blends (`+0x10 += (cam+0x1f8 - +0x10) * 0.35` per frame, `+0x130 += (0.5 - +0x130) * 0.03`), the
camera manager blend into "cam:pl_close" (`FUN_810dc01c` / `FUN_810dbd9c`, times /75000 = ticks, dt-correct), and whatever moves the
volume target / player orientation with the stick in that state (`player+0x22c0` is added to `cam+0x3e0` every frame in
`FUN_811a1d7e` without dt - a per-frame accumulation would be 2x FASTER at 60, not slower).
Reaching the scene: ruins save with event `ep01_a` / `ep01_b` (offset 0x4643) loads into free control at the start of the event;
the subjective sections need walking into trigger areas. Human test request written: `meta/human_test_request.md`.

## Third pass (2026-12-05): resolved. No fps bug, no patch. Stick look does not exist in the original.

Evidence: the user's hand run on build_pc60 (60 fps, ep01_b save), with GR_PROBE_FN=8105e188 (PlayerCamera::update, cam:pl_close).
I added Unicorn emulation of the original ARM code (eboot) and a gcc harness for the recompiled gen60s2 code.

### Is there stick look in subjective mode on the Vita? No.
- `FUN_8105ce4a`: when `DAT_816846f8+0x29 && cam+0x3e` is true, the stick block is skipped (`8105d3e6 -> 8105de2e`). `+0x88` (the stick/base orientation) is not written. The probe shows `+0x88` constant in all three sections, with the user holding WASD/TFGH.
- The gyro block (`8105de2e..`) runs only if `DAT_8168c300 == 0` and the gyro sensitivity `FUN_8105a4d4()` (`DAT_81684070`) is != 0. The sensitivity is only a gate here; it does not scale the response.
  Otherwise (`8105e13c`), subjective sets `a8 = LOOK`, the fixed look-at to the volume target from `FUN_8105aa32`. No input of any kind.
- `DAT_8168c300` (dummy motion, left stick synthesises q_rel) is the no-motion-sensor fallback. It is 0 on the Vita and in the port, and even when set it skips the subjective gyro block.
- Lua (ep01_b.lua, disassembled from the psarc): `stop_1_view` / `stop_2_view` / `stop_3_view` do `SetCameraLimit("view_control_and_subjective", false)`, then `SetEnableSubjectiveDemoViewControl(true)`, then wait (`ep01b_ojin_cover`, or `Fn_Common_Wait(150)`), then disable it again.
  The `viewcontrol_*` volume objects get `setEnableSubjectiveDemoViewControl(true)`. Nothing in the scripts reads the sticks.
- Timing is correct to the original: the probe sections are 71.36-79.95 s (event-driven) and 120.97-125.95 / 133.73-138.71 s. Those two are 4.98 s each = `Fn_Common_Wait(150)` at 30 fps time.

### Gyro response (`8105e044..8105e13c`): absolute, 1:1, clamped, no per-frame factor
`a8 = normalize(F(a8_prev, q_rel)) (x) LOOK`, where `F = FUN_8105c2d6`. F does the following:
1. Euler of `q_rel` (`FUN_8138980c(0)`).
2. Derotates pitch/yaw by the roll.
3. Clamps each axis to +-25 deg (0.43633).
4. Rebuilds the quat. `a8_prev` only sets the frame of the axes.

Unicorn on the original code, `LOOK = id`:

| device input | view result |
|---|---|
| yaw 10 | yaw 10, reached in the first frame and stable |
| yaw 40 | yaw 25 (clamp) |
| pitch 10 | pitch 10 |
| roll | ignored |

With `LOOK = 60 deg yaw / -30 deg pitch`, `conj(LOOK)*a8` is exactly the device rotation in camera-local axes.
The 0.5 slerp applies only to the one-frame `+0x148` re-centre path. The 0.35 blend in `FUN_8105b494` acts on `+0x10` (the eye point), not on the orientation. No 60/120 patch entry touches 0x8105aa32-0x8105e2f4.
So 30 fps and 60 fps give identical view rotation for the same device rotation. "Barely moves" is the original design: the view rotates exactly as much as the device (AR-style), at most 25 deg per axis, unaffected by the sensitivity slider. The anchor is re-taken on mode entry (`FUN_8105afb8 -> FUN_81152632(+0xa8)`).
- The recompiled `f_8105c2d6` matches the original: 300 random a8/q_rel cases, gen60s2 C (gcc harness) vs Unicorn, max diff 5e-7.
- Direction: `FUN_8105aa32` maps camera local -Z to the target (camera-to-world quat, forward = -Z), so `+Y` = turn left.
  - Device turned left (`+Y` gyro) gives the view turning left. Device top tilted back gives the view looking up. This is natural.
  - The same `q_rel` convention is used by gameplay gyro, which the tester confirms is correct on the phone. So the phone direction is correct.
- Desktop: the measured response was NOT a plain yaw. `conj(LOOK)*a8` always had the local axis (-0.71, 0.71, ~0.07), and the angle went up to 18 deg.
  Unicorn reproduces this exactly: a body yaw with a constant -45 deg roll between the device and the anchor, which F derotates into equal pitch and yaw.
  So the "wrong directions" on desktop are axis mixing from the mouse-gyro emulation, not a camera bug:
  - Every right-button press is a has_motion rising edge. It resets the integrator to a fixed pose from accel (0,-1,0) (specific force = screen top pointing down).
  - The game took its anchor at mode entry from whatever pose the integrator had then.
  - Mouse-gyro gain also depends on the pump rate (rate = pixels per pump * 0.02, held for one pump).
  - A temporary log of q_rel on build_pc60 with scripted gyro showed `q_rel = deviceQuat` (anchor id) and a reset to the start pose at each motion window. That code was reverted and build_pc60 rebuilt.
  - The phone has continuous motion and no resets, so it is unaffected. Gameplay gyro code is unchanged (controls frozen).

### Result
No patch (`tools/patches60.py` untouched, gen60s2/gen120 not regenerated). A "fix" would mean adding stick look, or scaling/unclamping the gyro, in a mode where the original has neither, so I did not add one.
Optional, not done: make the desktop mouse-gyro not reset the orientation on each right-button press (`desktop/platform_sdl.c` / `input.c` has_motion edge). That would remove the desktop axis mixing; it is desktop-only.
