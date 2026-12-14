# Level Gravity-Slide Camera (`cam:pl_slide`, `FUN_810688ea`)

## Cause (`meta/decomp/decomp_001.c:40554-41522`, `decomp_006.c:48415-48629`)
`cam:pl_slide` (`FUN_810688ea`, `0x810688ea`) tilts/pitches on stairs & slopes at 4 sites:
1. **Up quat (`this+0x38`, `0x81068b00-0x81068b34`)**: `slerp(this+0x38, camMgr+0x258, 0.8f)`, where `camMgr+0x258 = *(player+0x128)` (surface-aligned quat). Rotated `(0,1,0)` (`[sp,#0x60]`) sets camera `up`.
2. **Target normal (`0x81068ad0`)**: `desired_target = camMgr+0x1f8 + 1.0*(camMgr+0x228) + *(camMgr+0x88)` uses raw ground normal `camMgr+0x228` (`player+0x22a0`).
3. **Eye pitch (`this+0x48`, `0x81068b70-0x81068e24`)**: `this+0x48 = rotAxis(right,-10°) * (camMgr+0x278)`, where `camMgr+0x278 = quat_from_to((0,0,1), -Kat_forward)` (`FUN_811a1d7e`). On a `-θ` downhill slope, `-Kat_forward` points `+θ` uphill, putting `desired_eye` at `+(θ+10°)` above `target` so the camera looks `-(θ+10°)` down.
4. **Downhill occlusion pitch (`0x8106983e-0x810698d4`)**: if `raycast_hit && *(this+0x8c) < -5.0` (`dot(vel, surface_normal)`), adds `-8°/frame` to `this+0xa8` (clamped `[-50°, -20°]`).

## Minimal `FUN_810688ea`-Only Binary Patch (`tools/patches60.py` format)
- Keeps `this+0x38` at slide-entry gravity up (`t=0.0f` at `0x81068b00`/`0x81068b0c`, superseding `s2x_slidecam_up_slerp`), switches target normal (`0x81068ad0`) to `[sp,#0x60]` (`u`), bypasses downhill occlusion (`0x8106984e`), and projects eye offset `q0` at `0x81068dfc` -> cave `0x81069850` (106B in freed 134B block `0x81069850..0x810698d5`) to `cos(10°)*normalize(q0-(q0·u)u) + sin(10°)*u` (`||h|| > 1e-4` guarded). Steering (`FUN_81435290`), slide physics (`FUN_81436e24`), and other cameras are untouched.
- Note: non-immediate rewrites (`0x81068AD0`, `0x81068DFC`, `0x8106984E`, `0x81069850`) also require matching `SANCTIONED_REWRITES` entries in `tools/patches60.py`.

```python
EXTRA_PATCHES += [
    ("slidecam_lvl_tgt_up_81068ad0", 0x81068AD0, 4, "18a900bf", "18a900bf",  # orig 16f50a71: adds.w r1,r6,#0x228 -> add r1,sp,#0x60; nop
     "FUN_810688ea: target offset uses gravity up [sp,#0x60] instead of ground normal camMgr+0x228"),
    ("slidecam_lvl_upslerp_lo_81068b00", 0x81068B00, 4, ("movt", 0x0000), ("movt", 0x0000),  # orig 4cf6cd47 -> 40f20007 (movw r7,#0)
     "FUN_810688ea: up-quat slerp t=0.8f -> 0.0f (low), keeps slide-entry gravity up"),
    ("slidecam_lvl_upslerp_hi_81068b0c", 0x81068B0C, 4, ("movt", 0x0000), ("movt", 0x0000),  # orig c3f64c77 -> c0f20007 (movt r7,#0)
     "FUN_810688ea: up-quat slerp t=0.8f -> 0.0f (high)"),
    ("slidecam_lvl_no_downhill_8106984e", 0x8106984E, 2, "62e0", "62e0",  # orig 00d4: bmi 0x81069852 -> b 0x81069916
     "FUN_810688ea: skip downhill occlusion pitch (-8 deg/frame); frees 0x81069850..0x810698d5"),
    ("slidecam_lvl_eye_br_81068dfc", 0x81068DFC, 4, "00f028bd", "00f028bd",  # orig e0ff4221: vmla.f32 q9,q0,d2[0] -> b.w 0x81069850
     "FUN_810688ea: branch desired_eye dir to level-pitch cave at 0x81069850"),
    ("slidecam_lvl_eye_cave_81069850", 0x81069850, 106,
     "dded184bdded1a5b00ff74ed0eff0eed3eee0feaa4ffce0500ff50ed0eff0eed3eee0feab1eeceea4bf21772c3f6d102"
     "0eee902ab4ee6eeaf1ee10fa11dd41f65c42c3f67c720eee902a8eee8eeaa0ff4e094df2d402c3f631620eee902aa4ffee01e0ff4221fff7a3ba",
     "dded184bdded1a5b00ff74ed0eff0eed3eee0feaa4ffce0500ff50ed0eff0eed3eee0feab1eeceea4bf21772c3f6d102"
     "0eee902ab4ee6eeaf1ee10fa11dd41f65c42c3f67c720eee902a8eee8eeaa0ff4e094df2d402c3f631620eee902aa4ffee01e0ff4221fff7a3ba",
     "FUN_810688ea cave: q0=cos(10)*norm(q0-(q0.u)u)+sin(10)*u (u=[sp,#0x60]); vmla q9,q0,d2[0]; b.w 0x81068e00"),
]
```

## ELF Verification (`file_off = VA - 0x81000000 + 0x1000`)
Verified against `../reverse/PCSA00011/eboot.bin.elf` with Capstone Thumb-2:
- `0x81068AD0` (`16f50a71` -> `18a900bf`), `0x81068B00` (`4cf6cd47` -> `40f20007`), `0x81068B0C` (`c3f64c77` -> `c0f20007`), `0x81068DFC` (`e0ff4221` -> `00f028bd`), `0x8106984E` (`00d4` -> `62e0`), `0x81069850` (106/106B orig & new decoded; ELF head `61e04ff6352094ed2a0acbf60e6000ee`, tail `84ed291ac4ed2a0a`).

## Implemented
Not the draft above (it had bugs: 0x81068B00/0C were movw/movt but listed as movt/movt; t=0.0 slerp would freeze the camera up at slide entry and break wall slides; the cave was 106 B hand-assembled and clobbered live q-regs/needed a [sp,#0x60] offset that is wrong after a push). The existing s2x_slidecam_up_slerp pairs are KEPT unchanged (this+0x38 follows the gravity orientation player+0x128, so u = rotate((0,1,0), this+0x38) at [sp,#0x60] is already "up" relative to gravity/wall).
Final entries in tools/patches60.py (+ SANCTIONED_REWRITES, generator tools/slidecam_cave.py):
- s2x_slidecam_lvl_tgt_up_81068ad0: `adds.w r1,r6,#0x228` -> `add r1,sp,#0x60; nop` (target offset along u, not the raw ground normal).
- s2x_slidecam_lvl_no_downhill_8106984e: `bmi 0x81069852` -> `b 0x81069916` (skips the -8 deg/frame downhill pitch block).
- s2x_slidecam_lvl_eye_br_81068dfc: `vmla.f32 q9,q0,d2[0]` -> `b.w 0x81069850`.
- s2x_slidecam_lvl_eye_cave_81069850 (134 B slot, 124 B code + nops): vpush{d8-d10}; u=[sp+0x78]; d=q0.u; K=cos10/sqrt(1-d^2+1e-6); C=sin10-K*d; q0 = K*q0 + C*u (= cos10*norm(q0-(q0.u)u)+sin10*u); vpop; displaced vmla; b.w 0x81068e00. Only s0-s2, s5 (d2[1]), r1, flags change; d8-d10 saved; s3 (w) and d2[0]=4.0 untouched.
Checks: freed range 0x81069850..0x810698d5 has no branch from outside (capstone sweep of the whole function, 4874 B) and no pc-relative load; Unicorn test of the cave (2000 random unit q0/u: error <2e-4 vs reference, only s0-s2 change, sp/d8-d10/other regs preserved, q9 += 4*q0'); capstone disassembly checked instruction by instruction. `python tools/patches60.py`: 301 verified, 0 rejected (both JSONs regenerated). gen60s2 and gen120 regenerated (only gen_000.c changed; recompiler output has fp32_sqrt/fp32_div in f_810688ea; patch_sites notes the cave as a branch target). build_pc60 compiled under .genlock (ninja -j3, gen_000 recompiled); the link to grport.exe failed only because another agent's grport.exe was running, so it was linked by hand to build_pc60/grport_after.exe (same objects). Steering code (FUN_81435290 / FUN_81436e24 / input.c) not touched; the patches only affect FUN_810688ea camera placement.
Evidence: NOT visually verified in-game. Scripted desktop runs (before/after, ruins and fb_1129 saves) never got into a slide: fb_1129 is the first scene (no powers), the Ruins scripted walk dies to the Nevi; GR_INPUT_SCRIPT needs `swipe` touches at (0.22,0.90)/(0.78,0.90) + `slide:` to start one (press L2+R2 in the script does not synthesize them). Both exes ran the ruins scene without crash (shots in build_pc60/shots_sc_e_before/after). Open risks: assumes |q0|=1 and that this+0x38 is gravity-aligned (not surface-aligned) - if the horizon still tilts on stairs, u must come from player+0x2a90 instead; sign of the 10 deg elevation unconfirmed in-game. See meta/human_test_request.md.
