#!/usr/bin/env python3
"""Build and verify the machine-readable 60fps patch set from meta/timing.md.

Reads:
  - <repo>/meta/timing.md
  - <dump>/eboot.bin.elf
  - <repo>/meta/functions.json (for per-function triplet reader cross-check)

Writes:
  - <repo>/meta/patches_60fps.json

Never modifies eboot.bin.elf or any other file.
"""

import bisect
import collections
import json
import os
import re
import struct
import sys

import capstone
from capstone import arm as A

PORT_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
TIMING_MD = os.path.join(PORT_DIR, "meta", "timing.md")
FUNCTIONS_JSON = os.path.join(PORT_DIR, "meta", "functions.json")
OUT_JSON = os.path.join(PORT_DIR, "meta", "patches_60fps.json")
OUT_JSON_120 = os.path.join(PORT_DIR, "meta", "patches_120fps.json")
EBOOT_ELF = os.path.normpath(os.path.join(PORT_DIR, "..", "reverse", "PCSA00011", "eboot.bin.elf"))

# Segment mapping specified for PCSA00011 eboot.bin.elf (ET_SCE_EXEC)
EXPECTED_SEG0 = (0x1000, 0x81000000, 0x5253C8)   # (file_off, vaddr, filesz) RX
EXPECTED_SEG1 = (0x527000, 0x81526000, 0x816F4)  # (file_off, vaddr, filesz) RW

STAGE1_ADDRS = {
    0x81006992,  # Display cap flag (movs r1, #1 -> #0)
    0x81528280,  # Master dt (1/30f -> 1/60f)
    0x81528284,  # Master FPS (30.0f -> 60.0f)
    0x81528288,  # Master 75 kHz ticks/frame (2500 -> 1250)
    0x815A41EE,  # Embedded Lua wait() consts[1] (1.0f -> 0.5f)
}

CORE_IDS = {
    0x81006992: "s1_display_cap_flag",
    0x81528280: "s1_master_dt_sec",
    0x81528284: "s1_master_fps_hz",
    0x81528288: "s1_master_ticks_75khz",
    0x815A41EE: "s1_lua_wait_const",
    0x81527D90: "s2_challenge_timer_fps_div",
    0x810CD47C: "s2_lua_task_delay_ticks",
    0x810E123A: "s2_anim_tick_810e123a",
    0x810E1824: "s2_anim_vfx_tick_810e1824",
    0x810E210E: "s2_anim_tick_810e210e",
    0x810A4AEA: "s2_obj_anim_tick_810a4aea",
    0x81044CEC: "s2_screenfade_rgba_scale",
    0x81044D4E: "s2_screenfade_alpha_scale",
    0x8107937A: "s2_hudfatal_qte_scale_8107937a",
    0x81084BBA: "s2_hudfatal_qte_scale_81084bba",
    0x8120302C: "s2_hudfatal_window_8120302c",
    0x81204794: "s2_hudfatal_window_81204794",
    0x8121C4C6: "s2_hudfatal_window_8121c4c6",
    0x81220A32: "s2_hudfatal_window_81220a32",
    0x8111874A: "s2_timer_setmin_mul60",
    0x81118876: "s2_timer_setmax_mul60",
    0x810CFAEC: "s2_async_gc_budget_active",
    0x810CFAF2: "s2_async_gc_budget_blanked",
    0x81042DB2: "s2_soundtick_sleep_us_opt",
}

TIMING_MD_TRIPLET_COUNTS = {
    0x81528280: 151,
    0x81528284: 34,
    0x81528288: 258,
}


class ElfImage:
    def __init__(self, path):
        with open(path, "rb") as fh:
            self.raw = fh.read()
        if self.raw[:4] != b"\x7fELF":
            raise ValueError(f"{path} is not a valid ELF file")
        phoff = struct.unpack_from("<I", self.raw, 28)[0]
        phnum = struct.unpack_from("<H", self.raw, 44)[0]
        self.segs = []
        for i in range(phnum):
            p_type, off, vaddr, paddr, filesz, memsz, flags, align = struct.unpack_from(
                "<8I", self.raw, phoff + 32 * i
            )
            if p_type == 1:
                self.segs.append(
                    {
                        "index": len(self.segs),
                        "off": off,
                        "vaddr": vaddr,
                        "filesz": filesz,
                        "memsz": memsz,
                        "flags": flags,
                        "data": self.raw[off : off + filesz],
                    }
                )
        if len(self.segs) < 2:
            raise ValueError("Expected at least 2 PT_LOAD segments in eboot.bin.elf")
        s0, s1 = self.segs[0], self.segs[1]
        assert (s0["off"], s0["vaddr"]) == EXPECTED_SEG0[:2], f"seg0 mismatch: {s0['off']:#x} -> {s0['vaddr']:#x}"
        assert (s1["off"], s1["vaddr"]) == EXPECTED_SEG1[:2], f"seg1 mismatch: {s1['off']:#x} -> {s1['vaddr']:#x}"
        self.seg0 = s0
        self.seg1 = s1

    def seg_of(self, va):
        for s in self.segs:
            if s["vaddr"] <= va < s["vaddr"] + s["filesz"]:
                return s
        return None

    def read_va(self, va, size):
        s = self.seg_of(va)
        if s is None or va + size > s["vaddr"] + s["filesz"]:
            return None
        o = va - s["vaddr"]
        return s["data"][o : o + size]

    def is_ro(self, va):
        """Matches recomp/elfload.py:Image.is_ro(): True for seg0 RX (0x81000000..0x815253c8)."""
        return self.seg0["vaddr"] <= va < self.seg0["vaddr"] + self.seg0["filesz"]


def clean_md_text(s):
    s = s.strip()
    s = s.replace("`", "").replace("\u2192", "->").replace("\u00b5", "u").replace("\u2212", "-")
    s = re.sub(r"\s+", " ", s)
    return s


def parse_timing_md(path):
    """Parse Section 7.1 (core patches), Section 7.2 (MOVT 1/30f patches), and Section 5.2 exclusions."""
    with open(path, "r", encoding="utf-8") as fh:
        txt = fh.read()

    # Section 5.2 excluded 0x3D088889 addresses (must NOT appear in Stage 2)
    m52 = re.search(r"### 5\.2.*?\n(.*?)\n2\. \*\*27", txt, re.S)
    excluded_3d08 = set()
    if m52:
        excluded_3d08 = {int(x, 16) for x in re.findall(r"0x81[0-9a-fA-F]{6}", m52.group(1))}

    entries = []

    # Section 7.1
    m71 = re.search(r"### 7\.1.*?\n(.*?)\n### 7\.2", txt, re.S)
    if not m71:
        raise ValueError("Could not locate Section 7.1 in timing.md")
    for line in m71.group(1).splitlines():
        if not line.startswith("|"):
            continue
        cols = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cols) < 8 or not cols[0].isdigit():
            continue
        va = int(cols[1].strip("`"), 16)
        size = int(cols[2])
        orig_hex = cols[3].strip("`").lower()
        new_hex = cols[5].strip("`").lower()
        what = clean_md_text(cols[7])
        stage = 1 if va in STAGE1_ADDRS else 2
        kind = "data32" if va >= EXPECTED_SEG1[1] else "thumb_insn"
        pid = CORE_IDS.get(va, f"s{stage}_core_{va:08x}")
        entries.append(
            {
                "id": pid,
                "addr": va,
                "expected_size": size,
                "kind": kind,
                "orig": orig_hex,
                "new": new_hex,
                "stage": stage,
                "what": what,
                "source": "timing.md §7.1",
            }
        )

    # Section 7.2
    m72 = re.search(r"### 7\.2.*?\n(.*)", txt, re.S)
    if not m72:
        raise ValueError("Could not locate Section 7.2 in timing.md")
    for line in m72.group(1).splitlines():
        if not line.startswith("|"):
            continue
        cols = [c.strip() for c in line.strip().strip("|").split("|")]
        if len(cols) < 7 or not cols[0].startswith("`0x"):
            continue
        va = int(cols[0].strip("`"), 16)
        fn = cols[1].strip("`")
        orig_hex = cols[2].strip("`").lower()
        new_hex = cols[4].strip("`").lower()
        subsys = clean_md_text(cols[6])
        entries.append(
            {
                "id": f"s2_movt_dt_{va:08x}",
                "addr": va,
                "expected_size": len(orig_hex) // 2,
                "kind": "thumb_insn",
                "orig": orig_hex,
                "new": new_hex,
                "stage": 2,
                "what": f"{fn}: {subsys} (1/30f -> 1/60f movt)",
                "source": "timing.md §7.2",
            }
        )

    return entries, excluded_3d08


# ---------------------------------------------------------------------------------------------------------
# Sanctioned (hand-reviewed) form-changing rewrites.  The generic verifier only accepts "same instruction,
# immediate-only change".  These six sites cannot be expressed that way (60.0f / 120.0f are not VFP imm8
# values; x*30 -> x*60 needs a different shift/sub shape), so they are accepted ONLY if original bytes match
# the ELF AND the original / new disassembly equals the exact strings below (same total byte length, no
# branch/PC-relative instructions, flags dead afterwards -- see meta/fps60_status.md section "Rejected sites").
#   addr -> (orig_disasm, new_disasm_60, new_disasm_120)
SANCTIONED_REWRITES = {
    0x81044CEC: ("vcvt.u32.f32 s0, s0", "vcvt.u32.f32 s0, s0, #1", "vcvt.u32.f32 s0, s0, #2"),
    0x81044D4E: ("vcvt.u32.f32 s0, s0", "vcvt.u32.f32 s0, s0, #1", "vcvt.u32.f32 s0, s0, #2"),
    0x8107937A: ("vcvt.s32.f32 s0, s0", "vcvt.s32.f32 s0, s0, #1", "vcvt.s32.f32 s0, s0, #2"),
    0x81084BBA: ("vcvt.s32.f32 s0, s0", "vcvt.s32.f32 s0, s0, #1", "vcvt.s32.f32 s0, s0, #2"),
    0x8111874A: (
        "lsls.w lr, r2, #5; subs.w lr, lr, r2; subs.w r2, lr, r2",
        "lsls.w lr, r2, #6; sub.w r2, lr, r2, lsl #2; nop.w",
        "lsls.w lr, r2, #7; sub.w r2, lr, r2, lsl #3; nop.w",
    ),
    0x81118876: (
        "lsls.w lr, r2, #5; subs.w lr, lr, r2; subs.w r2, lr, r2",
        "lsls.w lr, r2, #6; sub.w r2, lr, r2, lsl #2; nop.w",
        "lsls.w lr, r2, #7; sub.w r2, lr, r2, lsl #3; nop.w",
    ),
}


# Projectile-speed fixes (meta/projectile_timing.md).  Bullets move `pos += dir * speed` per logic frame (no dt) and the
# homing bullets blend `vel = lerp(vel, to_target, h)` per frame, so Lua `bullet_speed` / `bullet_homing_rate` (per-frame
# values authored at 30 fps) must be scaled by 30/fps when they are loaded (FUN_81072be0, the common shooter param
# struct used by cannon/sky enemies).  Each rewrite re-uses a dead `vmov.f32 s1,s0` slot for `vmul.f32 s0,s0,s2` and
# moves the constant of the following default into another slot (same total size, no flag/PC effects, VFP only).
SANCTIONED_REWRITES.update({
    0x81072D36: ("vmov.f32 s2, #2.500000e-01; vmov.f32 s1, s0",
                 "vmov.f32 s2, #5.000000e-01; vmul.f32 s0, s0, s2",
                 "vmov.f32 s2, #2.500000e-01; vmul.f32 s0, s0, s2"),
    0x81072D4A: ("vmov.f32 s0, s2", "vmov.f32 s0, #2.500000e-01", "vmov.f32 s0, #2.500000e-01"),
    0x81072D88: ("vmov.f32 s2, s17; vmov.f32 s1, s0",
                 "vmov.f32 s2, #5.000000e-01; vmul.f32 s0, s0, s2",
                 "vmov.f32 s2, #2.500000e-01; vmul.f32 s0, s0, s2"),
    0x81072D9C: ("vmov.f32 s0, s2", "vmov.f32 s0, s17", "vmov.f32 s0, s17"),
})

# Kat combo clock (meta/attack_timing.md section 9).  FUN_81421828 (PlayerActionAtkCombo enter) stores the combo
# clock step `[S+4] = 2500` (movw r0,#0x9c4 @0x81421c48, shared with `mul r2,r0,r2` = frames*2500) and the update
# FUN_81421e38 does `[S] += [S+4]` once per logic frame.  The step is a literal 2500 ticks (1/30 s), NOT DAT_81528288,
# so at 60 / 120 fps the combo input windows / cancel / end times (all authored in 30 fps frames) run 2x / 4x too fast.
# Fix without changing sizes: r0 becomes the step (1250 / 625 = DAT_81528288) and the frames->ticks product is
# restored by a shift in the dead `movs.w lr,#0` slot; `vmov s1,lr` (which only copied that 0) now copies r3 (== 0).
SANCTIONED_REWRITES.update({
    0x81421C56: ("movs.w lr, #0", "lsl.w r2, r2, #1", "lsl.w r2, r2, #2"),
    0x81421C5A: ("vmov s1, lr", "vmov s1, r3", "vmov s1, r3"),
})

# Float / gravity-shift camera right-stick rotation rate (meta/attack_timing.md section 10).  FUN_81060aaa and FUN_8105ec4c
# compute rate = 1 + 0.15*sens (x0.75 at rest) and FUN_81060aaa multiplies the stick by it with NO dt, once per logic frame.
# Section 12 (measured): the per-frame step quaternion is CUBIC in the rate (q.y = 0.03*v^3), so the rate must scale by
# (30/fps)^(1/3) (0.794 @60, 0.630 @120), not 30/fps.  The base 1.0 (vmov of a register holding 1.0) becomes an immediate
# 0.78125 (60) / 0.625 (120) and the sensitivity term `0.15` (movt 0x3e19) 0.1314 (0x3e06) / 0.0994 (0x3dcb), so the default
# rate (sens 1.0) is 0.9127 (60) / 0.7244 (120) = 1.15 * cbrt(30/fps) within 0.1%.  The 0.75 / ramp endpoints derive from it.
SANCTIONED_REWRITES.update({
    0x81060ADE: ("vmov.f32 s17, s16", "vmov.f32 s17, #7.812500e-01", "vmov.f32 s17, #6.250000e-01"),
    0x8105F156: ("vmov.f32 s16, s17", "vmov.f32 s16, #7.812500e-01", "vmov.f32 s16, #6.250000e-01"),
})

# Gravity-fall drift damping (meta/opening_softlock.md).  FUN_811a469c (air movement, called by the Jump update) in gravity
# mode with no steering input keeps the velocity part along gravity and multiplies the part across it by player+0x1dc
# (0.95, a parameter) once per logic frame (no dt): v = v_par + v_perp*k.  At 60/120 Kat's sideways momentum after a
# gravity change dies 2x/4x faster; in the new-game gravity intro (ep01_c) the scripted throw onto the bridge wall then
# lands outside cubesensor_gravitydone -> no Kaiwa, softlock.  k -> k^(30/fps) = sqrt(k) / sqrt(sqrt(k)), computed in place:
# `vorr d2,d0,d0 + vpadd d2,d2,d2` is folded into `vpadd d2,d0,d0`, which frees one slot for a vsqrt (two at 120, where
# the r0 = &k address is no longer formed; r0 is dead: the function returns right after and its callers reload r0).
SANCTIONED_REWRITES.update({
    0x811A4D48: ("vorr d2, d0, d0; vdup.32 d0, d1[0]; vpadd.f32 d2, d2, d2; adds.w r0, r4, #0x1dc; vld1.32 {d1[]}, [r0]",
                 "vpadd.f32 d2, d0, d0; vdup.32 d0, d1[0]; adds.w r0, r4, #0x1dc; vldr s2, [r0]; vsqrt.f32 s2, s2",
                 "vpadd.f32 d2, d0, d0; vdup.32 d0, d1[0]; vldr s2, [r4, #0x1dc]; vsqrt.f32 s2, s2; vsqrt.f32 s2, s2"),
})

# Float body lean target (attack_timing.md section 13): rate*5.0 with the rate now per (shorter) frame -> *10 / *20.
SANCTIONED_REWRITES.update({
    0x8119AA54: ("vmov.f32 s7, #5.000000e+00", "vmov.f32 s7, #1.000000e+01", "vmov.f32 s7, #2.000000e+01"),
})

# id -> (addr, size, new60_hex or ('movt', imm16), new120_hex or ('movt', imm16), what)
EXTRA_PATCHES = [
    ("s2x_proj_bullet_speed_scale_a", 0x81072D36, 8, "b6ee001a20ee010a", "b5ee001a20ee010a",
     "FUN_81072be0 (common shooter params): bullet_speed Lua value (per-frame at 30 fps) *= 30/fps: s2=0.5 (0.25 @120), s0*=s2 in the dead vmov s1,s0 slot"),
    ("s2x_proj_bullet_speed_scale_b", 0x81072D4A, 4, "b5ee000a", "b5ee000a",
     "FUN_81072be0: bullet_size default 0.25 is now loaded directly (s2 became the speed scale)"),
    ("s2x_proj_bullet_homing_scale_a", 0x81072D88, 8, "b6ee001a20ee010a", "b5ee001a20ee010a",
     "FUN_81072be0: bullet_homing_rate (per-frame lerp factor) *= 30/fps (approx. 1-(1-h)^(30/fps)): s2=0.5 (0.25 @120), s0*=s2"),
    ("s2x_proj_bullet_homing_scale_b", 0x81072D9C, 4, "b0ee680a", "b0ee680a",
     "FUN_81072be0: attack_chance_min default now read from s17 directly (s2 became the homing scale)"),
    ("s2x_proj_groundshoot_speed_811fe994", 0x811FE994, 4, ("movt", 0x3E19), ("movt", 0x3D99),
     "FUN_811fdda4 (EnemyActionGroundShoot) pellet mode: bullet speed constant 0.3/frame -> 0.15 (60) / 0.075 (120)"),
    ("s2x_proj_groundshoot_homing_811fe99e", 0x811FE99E, 4, ("movt", 0x3DCC), ("movt", 0x3D4C),
     "FUN_811fdda4 pellet mode: bullet homing blend constant 0.2/frame -> 0.1 (60) / 0.05 (120)"),
    ("s2x_combo_step_movw_81421c48", 0x81421C48, 4, ("movt", 0x4E2), ("movt", 0x271),
     "FUN_81421828 (PlayerActionAtkCombo enter): combo clock step [S+4] literal 2500 -> 1250 (60) / 625 (120) = DAT_81528288 (imm16 re-encode of movw r0)"),
    ("s2x_combo_step_dbl_81421c56", 0x81421C56, 4, "4fea4202", "4fea8202",
     "FUN_81421828: restore frames*2500 for the combo window times: r2 = frames*1250 (mul above) then lsl r2,#1 (60) / #2 (120); replaces dead movs.w lr,#0"),
    ("s2x_combo_step_s1zero_81421c5a", 0x81421C5A, 4, "00ee903a", "00ee903a",
     "FUN_81421828: vmov s1,lr -> vmov s1,r3 (r3==0 from movs r3,#0 @0x81421c54), s1 must stay 0.0 for the later vcmp"),
    ("s2x_floatcam_rate_base_81060ade", 0x81060ADE, 4, "f6ee098a", "f6ee048a",
     "FUN_81060aaa (float/gravity-shift camera update): stick rotation rate base 1.0 -> 0.78125 (60) / 0.625 (120); rate has no dt and the step is cubic in it (section 12)"),
    ("s2x_floatcam_rate_sens_81060ad6", 0x81060AD6, 4, ("movt", 0x3E33), ("movt", 0x3E13),
     "FUN_81060aaa: rate sensitivity term 0.15 -> 0.1748 (60) / 0.1436 (120): fb s25_15 user-approved +15% float turn speed (rate x1.048, cubic)"),
    ("s2x_floatcam_rate_base_8105f156", 0x8105F156, 4, "b6ee098a", "b6ee048a",
     "FUN_8105ec4c (float camera enter): initial rate base 1.0 -> 0.78125 / 0.625 (same scaling as FUN_81060aaa)"),
    ("s2x_floatcam_rate_sens_8105f14e", 0x8105F14E, 4, ("movt", 0x3E33), ("movt", 0x3E13),
     "FUN_8105ec4c: rate sensitivity term 0.15 -> 0.1748 / 0.1436 (fb s25_15 +15% float turn)"),
    ("s2x_air_vel_decay_lo_811a46f8", 0x811A46F8, 4, ("movw", 0x0535), ("movw", 0xCEA8),
     "FUN_811a469c air movement (hover timer player+0x80c active): vel *= 0.85 per frame -> 0.85^(30/fps) = 0.92195 / 0.96018 (low half; fb s25_15 landing pause, user-approved)"),
    ("s2x_air_vel_decay_hi_811a4700", 0x811A4700, 4, ("movt", 0x3F6C), ("movt", 0x3F75),
     "FUN_811a469c air movement: high half of the 0.85 decay constant (0x3f59999a -> 0x3f6c0535 / 0x3f75cea8)"),
    ("s2x_land_probe_dt_lo_8119d95a", 0x8119D95A, 4, ("movw", 0xCAD0), ("movw", 0xCAD0),
     "FUN_8119d948 (airborne ground probe, all 6 landing callers): r2 = &frame dt -> 0x814fcad0 (.rodata 1/30f), low half; probe reach 2*|vy|*dt was halved at 60 fps (fb s25_16 landing pause, user-approved)"),
    ("s2x_land_probe_dt_hi_8119d962", 0x8119D962, 4, ("movt", 0x814F), ("movt", 0x814F),
     "FUN_8119d948: high half of the 1/30f pointer (keeps the 30 fps probe envelope at 60/120)"),
    ("s2x_land_upright_blend_811a444e", 0x811A444E, 4, ("movt", 0x4712), ("movt", 0x4692),
     "FUN_811a4376 (landing upright blend): divisor 75000.0f -> 37500 (60) / 18750 (120) so the 3-frame blend stays 0.100 s"),
    ("s2x_floatact_bob_phase_a_8142b452", 0x8142B452, 4, ("movt", 0x3D4C), ("movt", 0x3CCC),
     "FUN_8142abd0 (PlayerActionFloat update): hover bob phase [S+0x34] += 0.1 per logic frame -> 0.05 (60) / 0.025 (120)"),
    ("s2x_floatact_bob_phase_b_8142b496", 0x8142B496, 4, ("movt", 0x3CCC), ("movt", 0x3C4C),
     "FUN_8142abd0: hover sway phase [S+0x38] += 0.05 per logic frame -> 0.025 (60) / 0.0125 (120)"),
    # attack_timing.md section 13 (measured): PlayerActionRun::update re-issues FUN_811a1900 (turn the facing toward the stick
    # direction with a cosine-eased blend of T = 7500/75000 s) EVERY logic frame, so only the first frame of the blend ever
    # runs: per-frame fraction (1-cos(pi*dt/T))/2 = 0.25 @30 but 0.067 @60 / 0.017 @120 (quadratic in dt -> on-foot turning
    # 2x / 4x too slow). T is chosen so (1-f)^(fps/30) = 0.75: 5240 ticks (60) / 3683 ticks (120).
    ("s2x_run_turn_blend_8143441c", 0x8143441C, 4, ("movt", 0x1478), ("movt", 0x0E63),
     "FUN_81433904 (PlayerActionRun update): per-frame facing blend duration movw r0,#7500 -> 5240 (60) / 3683 (120) ticks, keeps 25% per 1/30 s"),
    # attack_timing.md section 13 (measured): float/hover body control FUN_81199816 (called from the player update
    # FUN_811a2774 via FUN_8119ac66) integrates the left-stick yaw/pitch rate per logic frame with no dt:
    #   rate = clamp(rate*0.94 + (-0.15*max)*input, +-max), max = 0.05 rad/frame, body *= R(-rate*0.6|1.0) every frame
    # -> 2x / 4x the turn speed at 60 / 120. Scale max by 30/fps, decay to 0.94^(30/fps), the input gain by
    # (1-d')/(1-0.94) (same steady state and ramp per second), and the absolute lean target rate*5.0 by fps/30.
    ("s2x_floatbody_rate_max_8119a63e", 0x8119A63E, 4, ("movt", 0x3CCC), ("movt", 0x3C4C),
     "FUN_81199816 (float body control): max yaw/pitch rate 0.05 rad/frame -> 0.025 (60) / 0.0125 (120)"),
    ("s2x_floatbody_gain_lo_8119a678", 0x8119A678, 4, ("movt", 0xF9D0), ("movt", 0x2EA4),
     "FUN_81199816: input gain -0.15 (x max) -> -0.07616 (60) / -0.03837 (120), low half"),
    ("s2x_floatbody_gain_hi_8119a67c", 0x8119A67C, 4, ("movt", 0xBD9B), ("movt", 0xBD1D),
     "FUN_81199816: input gain -0.15 -> -0.07616 / -0.03837, high half"),
    ("s2x_floatbody_decay_a_lo_8119a684", 0x8119A684, 4, ("movt", 0x3382), ("movt", 0x1209),
     "FUN_81199816: pitch rate [0x69c] decay 0.94/frame -> 0.94^0.5 = 0.96954 (60) / 0.94^0.25 = 0.98465 (120), low half"),
    ("s2x_floatbody_decay_a_hi_8119a688", 0x8119A688, 4, ("movt", 0x3F78), ("movt", 0x3F7C),
     "FUN_81199816: pitch rate decay, high half"),
    ("s2x_floatbody_decay_b_lo_8119a6c4", 0x8119A6C4, 4, ("movt", 0x3382), ("movt", 0x1209),
     "FUN_81199816: yaw rate [0x6a0] decay 0.94/frame -> 0.96954 (60) / 0.98465 (120), low half"),
    ("s2x_floatbody_decay_b_hi_8119a6d0", 0x8119A6D0, 4, ("movt", 0x3F78), ("movt", 0x3F7C),
     "FUN_81199816: yaw rate decay, high half"),
    ("s2x_floatbody_lean_8119aa54", 0x8119AA54, 4, "f2ee043a", "f3ee043a",
     "FUN_81199816 ([0x940]==1 pose): lean target = rate*5.0 -> rate*10.0 (60) / *20.0 (120), keeps the lean since rate is per frame"),
]


# ---------------------------------------------------------------------------------------------------------------------------
# attack_timing.md section 14 / meta/timing_audit.md (2026-11-30): timing audit wave.
# (a) In-engine cutscenes ("polydemo", Lua Fn_Common_PlayPdemo, e.g. iga_planning_ep08_flower): the update FUN_810ef908
#     (vtable 0x8150c45c +0x24) advances the cut clock [this+0x1ec] by `step = playSpeed * 2500` per logic frame with a
#     LITERAL 2500 (movw r1,#0x9c4 @0x810efb12), not DAT_81528288, and pre-rolls the clock with -2500*playSpeed at OnBegin
#     (movw r0,#0x9c4; rsbs @0x810ef974). The step [this+0x1f4/0x1f8] also drives the demo characters' animation and the
#     demo effects (FUN_810f065a: FUN_810c78be(step/75000)), so the whole cutscene ran 2x / 4x fast at 60 / 120.
#     startDelayFrame / endDelayFrame ([this+0x1a8] / [0x1b0], 30 fps frame counts, CONST.DELAYFRAME = 4) are counted down
#     by 1 per logic frame: the loader FUN_810ef418 tail (clamp to >= 1) is rewritten to also scale them by fps/30.
SANCTIONED_REWRITES.update({
    0x810EF784: ("ldr.w r0, [r4, #0x1a8]; cmp r0, #0; ldr.w r0, [r4, #0x1b0]; strb r2, [r4, r1]; bgt #0x810ef798; movs r1, #1; "
                 "str.w r1, [r4, #0x1a8]; cmp r0, #0; bgt #0x810ef7a2; movs r0, #1; str.w r0, [r4, #0x1b0]",
                 "strb r2, [r4, r1]; addw r1, r4, #0x1a8; ldr r0, [r1]; cmp r0, #1; it lt; movlt r0, #1; lsls r0, r0, #1; str r0, [r1]; "
                 "ldr r0, [r1, #8]; cmp r0, #1; it lt; movlt r0, #1; lsls r0, r0, #1; str r0, [r1, #8]",
                 "strb r2, [r4, r1]; addw r1, r4, #0x1a8; ldr r0, [r1]; cmp r0, #1; it lt; movlt r0, #1; lsls r0, r0, #2; str r0, [r1]; "
                 "ldr r0, [r1, #8]; cmp r0, #1; it lt; movlt r0, #1; lsls r0, r0, #2; str r0, [r1, #8]"),
})
# (b) Attack facing blends re-issued EVERY logic frame (same quadratic-in-dt bug as the Run turn, section 13): FUN_811a1900
#     restarts a cosine-eased blend of duration T each frame, so only the first dt of the ease runs: fraction per frame
#     (1-cos(pi*dt/T))/2. T' is chosen so (1-f')^(fps/30) = 1-f(T, 1/30) (same turn per 1/30 s as at 30 fps):
#     T 0.1 -> 0.069863 / 0.049104, 0.15 -> 0.105516 / 0.074418, 0.22 -> 0.155193 / 0.109607 (60 / 120).
EXTRA_PATCHES += [
    ("s2x_polydemo_step_810efb12", 0x810EFB12, 4, ("movt", 0x04E2), ("movt", 0x0271),
     "FUN_810ef908 (polydemo update): cut clock step = playSpeed * 2500 (literal) -> playSpeed * 1250 (60) / 625 (120) per logic frame (imm16 of movw r1)"),
    ("s2x_polydemo_preroll_810ef974", 0x810EF974, 4, ("movt", 0x04E2), ("movt", 0x0271),
     "FUN_810ef908 (polydemo OnBegin): clock pre-roll -2500*playSpeed -> -1250 / -625 so the first frame samples t=0 (imm16 of movw r0)"),
    ("s2x_polydemo_delayframes_810ef784", 0x810EF784, 30,
     "625404f2a81108680128b8bf01204000086088680128b8bf012040008860",
     "625404f2a81108680128b8bf01208000086088680128b8bf012080008860",
     "FUN_810ef418 (polydemo param load) tail: startDelayFrame/endDelayFrame = max(N,1) * 2 (60) / * 4 (120); counted down 1 per logic frame"),
    ("s2x_atkcombo_faceT_lo_81422256", 0x81422256, 4, ("movt", 0x1426), ("movt", 0x216E),
     "FUN_81421e38 (PlayerActionAtkCombo update): per-frame facing blend toward the target T 0.1 s -> 0.069863 (60) / 0.049104 (120), low half"),
    ("s2x_atkcombo_faceT_hi_8142225a", 0x8142225A, 4, ("movt", 0x3D8F), ("movt", 0x3D49),
     "FUN_81421e38: facing blend T, high half (0x3dcc -> 0x3d8f / 0x3d49)"),
    ("s2x_atkcounter_faceT_lo_81422984", 0x81422984, 4, ("movt", 0x1426), ("movt", 0x216E),
     "FUN_814226a8 (PlayerActionAtkCounter update): per-frame facing blend T 0.1 s -> 0.069863 / 0.049104, low half"),
    ("s2x_atkcounter_faceT_hi_8142298c", 0x8142298C, 4, ("movt", 0x3D8F), ("movt", 0x3D49),
     "FUN_814226a8: facing blend T, high half"),
    ("s2x_gkick_faceT_lo_81424704", 0x81424704, 4, ("movt", 0xEAD8), ("movt", 0x79AE),
     "FUN_81424164 (PlayerActionAtkGravityKick update): per-frame facing blend toward the target T 0.22 s -> 0.155193 / 0.109607, low half"),
    ("s2x_gkick_faceT_hi_8142470c", 0x8142470C, 4, ("movt", 0x3E1E), ("movt", 0x3DE0),
     "FUN_81424164: facing blend T, high half (0x3e61 -> 0x3e1e / 0x3de0)"),
    ("s2x_typhoon_faceT_lo_8143a6b0", 0x8143A6B0, 4, ("movt", 0x18C6), ("movt", 0x684A),
     "FUN_8143a08c (PlayerActionSpGravityTyphoon update): per-frame facing blend T 0.15 s -> 0.105516 / 0.074418, low half"),
    ("s2x_typhoon_faceT_hi_8143a6b4", 0x8143A6B4, 4, ("movt", 0x3DD8), ("movt", 0x3D98),
     "FUN_8143a08c: facing blend T, high half (0x3e19 -> 0x3dd8 / 0x3d98)"),
]


# (c) Per-frame velocity decays (meta/timing_audit.md, attack_timing.md section 14). char+0x1b0 is the per-frame VELOCITY request
#     (m/s; reset every frame, integrated with dt by the character controller: Run sets it to root-motion delta * DAT_81528284).
#     Several actions add an impulse velocity that is multiplied by a constant k once per logic frame (no dt), so at 60/120 the
#     impulse dies 2x/4x faster in wall time and the distance travelled shrinks to 1/2 / 1/4. k -> k^(30/fps).
#     The enemy Knockback also accumulates gravity into its fall velocity per frame (v += -0.9*g per frame) -> -0.9*30/fps.
def _kpair(pid, lo_va, hi_va, k, what):
    import struct as _st
    k32 = _st.unpack("<f", _st.pack("<f", k))[0]
    h60 = _st.unpack("<I", _st.pack("<f", k32 ** 0.5))[0]
    h120 = _st.unpack("<I", _st.pack("<f", k32 ** 0.25))[0]
    return [(pid + "_lo_%08x" % lo_va, lo_va, 4, ("movt", h60 & 0xFFFF), ("movt", h120 & 0xFFFF), what + " (k^(30/fps), low half)"),
            (pid + "_hi_%08x" % hi_va, hi_va, 4, ("movt", h60 >> 16), ("movt", h120 >> 16), what + " (high half)")]
def _lpair(pid, lo_va, hi_va, t, what):   # lerp factor t: x += (y - x) * t  ->  t' = 1 - (1 - t)^(30/fps)
    import struct as _st
    k = 1.0 - _st.unpack("<f", _st.pack("<f", t))[0]
    h60 = _st.unpack("<I", _st.pack("<f", 1.0 - k ** 0.5))[0]
    h120 = _st.unpack("<I", _st.pack("<f", 1.0 - k ** 0.25))[0]
    return [(pid + "_lo_%08x" % lo_va, lo_va, 4, ("movt", h60 & 0xFFFF), ("movt", h120 & 0xFFFF), what + " (1-(1-t)^(30/fps), low half)"),
            (pid + "_hi_%08x" % hi_va, hi_va, 4, ("movt", h60 >> 16), ("movt", h120 >> 16), what + " (high half)")]
EXTRA_PATCHES += (   # fb s25_16: gravity slide camera twitch on stairs (user-approved); steering untouched
    _lpair("s2x_slidecam_up_slerp", 0x81068B00, 0x81068B0C, 0.8, "FUN_810688ea (cam:pl_slide): up-quat slerp 0.8")
    + _lpair("s2x_slidecam_enter_lerp", 0x81434F06, 0x81434F0C, 0.8, "FUN_81434d2c (slide enter): camMgr+0x34/+0x38 lerp 0.8")
    + _lpair("s2x_slidecam_gndA_lerp", 0x81436080, 0x81436084, 0.8, "FUN_81435f48 (slide grounded A): camMgr lerp 0.8")
    + _lpair("s2x_slidecam_gndB_lerp", 0x81436662, 0x81436666, 0.8, "FUN_81435f48 (slide grounded B): camMgr lerp 0.8")
    + _lpair("s2x_slidecam_air_eye_lerp", 0x81436A9C, 0x81436AA0, 0.97, "FUN_81436a6c (slide airborne): camMgr+0x38 eye lerp 0.97")
    + _lpair("s2x_slidecam_land_lerp", 0x81436DDA, 0x81436DDE, 0.8, "FUN_81436a6c (slide landing): camMgr lerp 0.8")
    + _lpair("s2x_slidecam_jump_tgt_lerp", 0x81438530, 0x81438534, 0.8, "FUN_814377c0 (slide jump launch): camMgr+0x34 lerp 0.8")
    + _lpair("s2x_slidecam_upd_lerp", 0x81438C5A, 0x81438C62, 0.8, "FUN_814385a4 (slide update): camMgr+0x34/+0x38 lerp 0.8")
)
EXTRA_PATCHES += (
    _kpair("s2x_atkcombo_lunge_decay", 0x814222A0, 0x814222A8, 0.85,
           "FUN_81421e38 (AtkCombo update): lunge velocity S[0x50] (added to vel 0x1b0) *= 0.85 per frame -> 0.92195 / 0.96019")
    + _kpair("s2x_atkcounter_lunge_decay", 0x814229C0, 0x814229C8, 0.85,
             "FUN_814226a8 (AtkCounter update): lunge velocity S[0x20] *= 0.85 per frame -> 0.92195 / 0.96019")
    + _kpair("s2x_jumpkick_lunge_decay", 0x81425A82, 0x81425A86, 0.85,
             "FUN_81425618 (AtkJumpKick update): kick velocity S[0x28] *= 0.85 per frame -> 0.92195 / 0.96019")
    + _kpair("s2x_typhoon_vel_decay_a", 0x8143A93C, 0x8143A940, 0.92,
             "FUN_8143a08c (SpGravityTyphoon update): velocity term [r6] *= 0.92 per frame -> 0.95917 / 0.97937")
    + _kpair("s2x_typhoon_vel_decay_b", 0x8143A94C, 0x8143A954, 0.9,
             "FUN_8143a08c: velocity term S[0] *= 0.9 per frame -> 0.94868 / 0.97400")
    + _kpair("s2x_dmgknockback_vel_decay", 0x814291CC, 0x814291D4, 0.8,
             "FUN_81429064 (PlayerActionDmgKnockback update): knockback velocity S[0] (vel = S[0] - 3g) *= 0.8 per frame -> 0.89443 / 0.94574")
    + _kpair("s2x_catwarp_vel_decay", 0x814261F2, 0x814261F6, 0.95,
             "FUN_814260ac (PlayerActionCatWarp): velocity S[8] (vel = S[8]) *= 0.95 per frame -> 0.97468 / 0.98726")
    + _kpair("s2x_enemy_knockback_vel_decay", 0x811F7FB4, 0x811F7FC0, 0.8,
             "FUN_811f7ef8 (EnemyActionKnockback update): knockback velocity S[0x30] (added to vel 0x1b0) *= 0.8 per frame -> 0.89443 / 0.94574")
    + _kpair("s2x_player_push_vel_decay", 0x810526EA, 0x810526EE, 0.99,
             "FUN_810526a0 (player per-frame vtable slot): external push velocity player[0x848] (added to vel 0x1b0) *= 0.99 per frame -> 0.99499 / 0.99749")
    + _kpair("s2x_playerfx_vel_damp", 0x811A6DD6, 0x811A6DDA, 0.975,
             "FUN_811a6d68 (player sub-object via FUN_811a7b8c): pos += vel*dt, vel *= 0.975 per frame -> 0.98742 / 0.99369")
    + [("s2x_gravfall_drift_damp_811a4d48", 0x811A4D48, 20,
        "00ff002db4ff010c14f5ee7090ed001ab1eec11a", "00ff002db4ff010c94ed771ab1eec11ab1eec11a",
        "FUN_811a469c (air movement, gravity mode, no steering): v = v_par + v_perp * player[0x1dc] (0.95) per frame -> "
        "k^(30/fps) via vsqrt (0.97468 / 0.98726); fixes the ep01_c gravity-intro softlock (meta/opening_softlock.md)")]
    + [("s2x_enemy_knockback_gravity_811f7fcc", 0x811F7FCC, 4, ("movt", 0xBEE6), ("movt", 0xBE66),
        "FUN_811f7ef8 (EnemyActionKnockback): fall velocity S[0x40] += -0.9*g per frame (no dt) -> -0.45 (60) / -0.225 (120) (movt only, low half 0x6666 kept)")]
)

# Level gravity-slide camera (meta/ctl_slidecam_level.md).  cam:pl_slide (FUN_810688ea) pitched down on stairs/slopes because the eye
# offset direction q0 (= rotX(-10deg) * quat_from_to(+Z, -Kat_forward), from camMgr+0x278) follows the slope, the target offset used
# the raw ground normal camMgr+0x228, and a downhill-occlusion block added up to -8 deg/frame of extra pitch.  Fix (steering code
# FUN_81435290 / slide physics untouched; only camera placement):
#   * 0x81068AD0: target offset uses the camera up vector u = [sp,#0x60] (rotated (0,1,0) of this+0x38, the smoothed gravity
#     orientation, so "level" is relative to gravity for floors, walls and ceilings) instead of the raw ground normal;
#   * 0x8106984E: bmi -> b: the downhill occlusion pitch block (0x81069852..0x810698d5) is skipped (it was only reachable from that bmi);
#   * 0x81068DFC: `vmla q9,q0,d2[0]` (desired_eye = target + dir*4) branches to a cave in the freed block 0x81069850..0x810698d5 which first
#     replaces dir by cos(10deg)*normalize(dir-(dir.u)u) + sin(10deg)*u (10 deg above the plane perpendicular to u), runs the displaced vmla
#     and branches back to 0x81068E00.  Cave: tools/slidecam_cave.py (Unicorn-tested; spills d8-d10 with vpush/vpop, uses r1, s0-s2, s5 scratch;
#     s3 (w lane), d2[0] (4.0) and everything else are untouched).
SANCTIONED_REWRITES.update({
    0x81068AD0: ("adds.w r1, r6, #0x228", "add r1, sp, #0x60; nop", "add r1, sp, #0x60; nop"),
    0x8106984E: ("bmi #0x81069852", "b #0x81069916", "b #0x81069916"),
    0x81068DFC: ("vmla.f32 q9, q0, d2[0]", "b.w #0x81069850", "b.w #0x81069850"),
    0x81069850: (
        "b #0x81069916; movw r0, #0xfa35; vldr s0, [r4, #0xa8]; movt r0, #0xbe0e; vmov s1, r0; movw r0, #0x66f3; movt r0, #0xbf5f; vmov s3, r0; ldr.w r0, [r4, #0xa0]; vadd.f32 s0, s0, s1; vldr s2, [r0]; vcmp.f32 s0, s3; vmrs apsr_nzcv, fpscr; bmi #0x81069886; b #0x81069892; movw r0, #0x66f3; movt r0, #0xbf5f; vmov s0, r0; movw r0, #0xb8c3; movt r0, #0xbeb2; vmov s1, r0; vcmp.f32 s0, s1; vmrs apsr_nzcv, fpscr; bmi #0x810698aa; b #0x810698ae; vmov.f32 s1, s0; movw r0, #0xcccd; vstr s2, [r4, #0xa4]; vstr s1, [r4, #0xa8]; movt r0, #0x3e4c; str.w r0, [r4, #0xb4]; movs r0, #0; str.w r0, [r4, #0xb0]; movw r1, #0x57e4; strb.w r0, [r4, #0xb8]; str.w r1, [r4, #0xdc]; b #0x81069916",
        "vpush {d8, d9, d10}; vldr s16, [sp, #0x78]; vldr s17, [sp, #0x7c]; vldr s18, [sp, #0x80]; vmul.f32 s19, s0, s16; vmla.f32 s19, s1, s17; vmla.f32 s19, s2, s18; vmov.f32 s20, #1.000000e+00; vmls.f32 s20, s19, s19; movw r1, #0x37bd; movt r1, #0x3586; vmov s21, r1; vadd.f32 s20, s20, s21; vsqrt.f32 s20, s20; movw r1, #0x1c5c; movt r1, #0x3f7c; vmov s21, r1; vdiv.f32 s20, s21, s20; movw r1, #0xd0d4; movt r1, #0x3e31; vmov s21, r1; vmls.f32 s21, s20, s19; vmul.f32 s0, s0, s20; vmla.f32 s0, s21, s16; vmul.f32 s1, s1, s20; vmla.f32 s1, s21, s17; vmul.f32 s2, s2, s20; vmla.f32 s2, s21, s18; vpop {d8, d9, d10}; vmla.f32 q9, q0, d2[0]; b.w #0x81068e00; nop; nop; nop; nop; nop",
        "vpush {d8, d9, d10}; vldr s16, [sp, #0x78]; vldr s17, [sp, #0x7c]; vldr s18, [sp, #0x80]; vmul.f32 s19, s0, s16; vmla.f32 s19, s1, s17; vmla.f32 s19, s2, s18; vmov.f32 s20, #1.000000e+00; vmls.f32 s20, s19, s19; movw r1, #0x37bd; movt r1, #0x3586; vmov s21, r1; vadd.f32 s20, s20, s21; vsqrt.f32 s20, s20; movw r1, #0x1c5c; movt r1, #0x3f7c; vmov s21, r1; vdiv.f32 s20, s21, s20; movw r1, #0xd0d4; movt r1, #0x3e31; vmov s21, r1; vmls.f32 s21, s20, s19; vmul.f32 s0, s0, s20; vmla.f32 s0, s21, s16; vmul.f32 s1, s1, s20; vmla.f32 s1, s21, s17; vmul.f32 s2, s2, s20; vmla.f32 s2, s21, s18; vpop {d8, d9, d10}; vmla.f32 q9, q0, d2[0]; b.w #0x81068e00; nop; nop; nop; nop; nop"),
})
EXTRA_PATCHES += [
    ("s2x_slidecam_lvl_tgt_up_81068ad0", 0x81068AD0, 4, "18a900bf", "18a900bf",
     "FUN_810688ea (cam:pl_slide): target offset uses camera up [sp,#0x60] instead of the raw ground normal camMgr+0x228 (add r1,sp,#0x60; nop)"),
    ("s2x_slidecam_lvl_no_downhill_8106984e", 0x8106984E, 2, "62e0", "62e0",
     "FUN_810688ea: skip the downhill occlusion pitch block (bmi -> b 0x81069916); frees 0x81069850..0x810698d5"),
    ("s2x_slidecam_lvl_eye_br_81068dfc", 0x81068DFC, 4, "00f028bd", "00f028bd",
     "FUN_810688ea: desired_eye vmla -> b.w to the level-pitch cave at 0x81069850"),
    ("s2x_slidecam_lvl_eye_cave_81069850", 0x81069850, 134, "2ded068b9ded1e8added1f8a9ded209a60ee089a40eea89a41ee099ab7ee00aa09eee9aa43f2bd71c3f286510aee901a3aee2aaab1eecaaa41f65c41c3f67c710aee901a8aee8aaa4df2d401c3f631610aee901a4aee69aa20ee0a0a0aee880a60ee8a0a4aeea80a21ee0a1a0aee891abdec068be0ff4221fff79aba00bf00bf00bf00bf00bf", "2ded068b9ded1e8added1f8a9ded209a60ee089a40eea89a41ee099ab7ee00aa09eee9aa43f2bd71c3f286510aee901a3aee2aaab1eecaaa41f65c41c3f67c710aee901a8aee8aaa4df2d401c3f631610aee901a4aee69aa20ee0a0a0aee880a60ee8a0a4aeea80a21ee0a1a0aee891abdec068be0ff4221fff79aba00bf00bf00bf00bf00bf",
     "FUN_810688ea cave: dir = cos10*norm(dir-(dir.u)u)+sin10*u (u=[sp,#0x60]), displaced vmla q9,q0,d2[0], b.w 0x81068e00"),
]

# Float / gravity-shift camera roll leveling (meta/ctl_floatroll.md, fb s25_19 F1, user-approved "fix the roll").
# FUN_8105f4d6 (cam:pl_fall update): on camera request bit 4 (camInput+0x384, raised by the Jump / Float / shift actions on each R press)
# it starts a 1.2 s quaternion interpolator (this+0xc0, start = identity, end = Rz(-0.07 * x of world-up in camera space), t += dt) and
# EVERY logic frame while t < 1.2 composes cam(this+0xa0) *= current interpolated quat (0x8105f852).  The applied roll is the SUM over
# frames, i.e. proportional to the frame count: 1.26*ux rad at 30 fps (levels the horizon), 2.5x / 5.0x at 60 / 120 -> over-rolls
# 90+ deg once the camera carries some roll (after a gravity fall / flying around).  Scale the angle by 30/fps (movt only, exact halves).
EXTRA_PATCHES += [
    ("s2x_floatcam_level_roll_8105f7b8", 0x8105F7B8, 4, ("movt", 0xBD0F), ("movt", 0xBC8F),
     "FUN_8105f4d6 (cam:pl_fall, request bit 4): per-frame-accumulated roll leveling angle -0.07*ux -> -0.035 (60) / -0.0175 (120); same total roll per 1.2 s as 30 fps"),
]


def extra_entries(elf):
    """Projectile-timing fixes appended to the timing.md-derived list (orig bytes are read from the ELF)."""
    out = []
    for pid, va, size, n60, n120, what in EXTRA_PATCHES:
        orig = elf.read_va(va, size)
        if orig is None:
            raise ValueError(f"{pid}: {va:#x} not mapped")
        new = bytes.fromhex(n60) if isinstance(n60, str) else enc_imm16(orig, n60[1])
        out.append({"id": pid, "addr": va, "expected_size": size, "kind": "thumb_insn", "orig": orig.hex(),
                    "new": new.hex(), "stage": 2, "what": what, "source": "meta/projectile_timing.md"})
    return out


def _thumb_modimm(val):
    """Thumb-2 modified-immediate encoding of val -> (i, imm3, imm8) or None (no replicated patterns needed)."""
    if val < 256:
        imm12 = val
    else:
        imm12 = None
        for rot in range(8, 32):
            un = ((val << rot) | (val >> (32 - rot))) & 0xFFFFFFFF
            if 0x80 <= un <= 0xFF:
                if ((un >> rot) | (un << (32 - rot))) & 0xFFFFFFFF == val:
                    imm12 = (rot << 7) | (un & 0x7F)
                    break
        if imm12 is None:
            return None
    return (imm12 >> 11) & 1, (imm12 >> 8) & 7, imm12 & 0xFF


def enc_imm16(orig4, val):
    """Re-encode the imm16 of a Thumb-2 movw/movt (T3) keeping Rd and opcode."""
    h1, h2 = struct.unpack("<HH", orig4)
    h1 = (h1 & 0xFBF0) | ((val >> 12) & 0xF) | (((val >> 11) & 1) << 10)
    h2 = (h2 & 0x8F00) | (((val >> 8) & 7) << 12) | (val & 0xFF)
    return struct.pack("<HH", h1, h2)


def enc_modimm(orig4, val):
    """Re-encode the modified immediate of a Thumb-2 data-processing insn (movs.w/adds.w/subs.w #imm)."""
    e = _thumb_modimm(val)
    if e is None:
        raise ValueError(f"{val:#x} not encodable as Thumb modified immediate")
    i, imm3, imm8 = e
    h1, h2 = struct.unpack("<HH", orig4)
    h1 = (h1 & 0xFBFF) | (i << 10)
    h2 = (h2 & 0x8F00) | (imm3 << 12) | imm8
    return struct.pack("<HH", h1, h2)


def operand_key_non_imm(op):
    """Canonical tuple for comparing non-immediate ARM operands."""
    shift = (op.shift.type, op.shift.value)
    base = (op.type, shift, bool(op.subtracted))
    if op.type == A.ARM_OP_REG:
        return base + (op.reg,)
    if op.type == A.ARM_OP_MEM:
        return base + (op.mem.base, op.mem.index, op.mem.scale, op.mem.disp, op.mem.lshift)
    if op.type == A.ARM_OP_FP:
        return base + (op.fp,)
    if op.type == A.ARM_OP_CIMM:
        return base + (op.imm,)
    if op.type == A.ARM_OP_PIMM:
        return base + (op.imm,)
    if op.type == A.ARM_OP_SETEND:
        return base + (op.setend,)
    if op.type == A.ARM_OP_SYSREG:
        return base + (op.reg,)
    return base


def verify_entry(entry, elf, md_thumb, md_arm, excluded_3d08, fps=60):
    """Verify bytes against eboot.bin.elf and (for insn patches) verify via Capstone.

    Returns (ok: bool, reason: str | None, detail: dict).
    Never silently fixes any mismatch.
    """
    va = entry["addr"]
    kind = entry["kind"]
    orig_hex = entry["orig"]
    new_hex = entry["new"]

    if va in excluded_3d08:
        return False, "Address is in timing.md §5.2 asset-keyframe exclusion list", {}

    try:
        orig_bytes = bytes.fromhex(orig_hex)
        new_bytes = bytes.fromhex(new_hex)
    except ValueError as exc:
        return False, f"Invalid hex string: {exc}", {}

    if len(orig_bytes) != len(new_bytes):
        return False, f"Patch byte length mismatch: orig={len(orig_bytes)}B != new={len(new_bytes)}B", {}

    if len(orig_bytes) != entry["expected_size"]:
        return (
            False,
            f"Declared size ({entry['expected_size']}B) != orig byte length ({len(orig_bytes)}B)",
            {},
        )

    if orig_bytes == new_bytes:
        return False, "No-op patch: orig bytes identical to new bytes", {}

    actual_bytes = elf.read_va(va, len(orig_bytes))
    if actual_bytes is None:
        return False, f"Address {va:#010x} (+{len(orig_bytes)}B) is out of mapped file segments", {}

    if actual_bytes != orig_bytes:
        return (
            False,
            f"eboot.bin.elf orig byte mismatch at {va:#010x}: expected {orig_hex}, found {actual_bytes.hex()}",
            {},
        )

    if kind == "data32":
        if len(orig_bytes) != 4:
            return False, f"data32 patch must be 4 bytes, got {len(orig_bytes)}B", {}
        return True, None, {}

    if kind not in ("thumb_insn", "arm_insn"):
        return False, f"Unknown patch kind: {kind}", {}

    md = md_thumb if kind == "thumb_insn" else md_arm
    orig_insns = list(md.disasm(orig_bytes, va))
    new_insns = list(md.disasm(new_bytes, va))

    orig_dis_str = "; ".join(f"{i.mnemonic} {i.op_str}".strip() for i in orig_insns)
    new_dis_str = "; ".join(f"{i.mnemonic} {i.op_str}".strip() for i in new_insns)
    detail = {"orig_disasm": orig_dis_str, "new_disasm": new_dis_str}

    if sum(i.size for i in orig_insns) != len(orig_bytes):
        return (
            False,
            f"Capstone failed to fully disassemble orig bytes ({sum(i.size for i in orig_insns)}/{len(orig_bytes)}B): {orig_dis_str}",
            detail,
        )
    if sum(i.size for i in new_insns) != len(new_bytes):
        return (
            False,
            f"Capstone failed to fully disassemble new bytes ({sum(i.size for i in new_insns)}/{len(new_bytes)}B): {new_dis_str}",
            detail,
        )
    if len(orig_insns) != len(new_insns):
        san = SANCTIONED_REWRITES.get(va)
        if san is not None and kind == "thumb_insn":
            # hand-reviewed rewrite that changes the instruction count (same byte length): exact strings only
            want_new = san[1] if fps == 60 else san[2]
            if orig_dis_str == san[0] and new_dis_str == want_new:
                detail["sanctioned_rewrite"] = True
                detail["generic_verifier_note"] = f"instruction count {len(orig_insns)} -> {len(new_insns)}"
                return True, None, detail
            return False, f"sanctioned site but disassembly mismatch: '{orig_dis_str}' -> '{new_dis_str}'", detail
        return (
            False,
            f"Instruction count changed ({len(orig_insns)} -> {len(new_insns)}): '{orig_dis_str}' -> '{new_dis_str}'",
            detail,
        )

    reasons = []
    for idx, (oi, ni) in enumerate(zip(orig_insns, new_insns)):
        prefix = f"insn[{idx}] at {oi.address:#010x}" if len(orig_insns) > 1 else f"insn at {oi.address:#010x}"
        if oi.size != ni.size:
            reasons.append(
                f"{prefix}: instruction length changed ({oi.size}B -> {ni.size}B): '{oi.mnemonic} {oi.op_str}' -> '{ni.mnemonic} {ni.op_str}'"
            )
            continue
        if oi.id != ni.id or oi.mnemonic != ni.mnemonic or oi.cc != ni.cc or oi.update_flags != ni.update_flags:
            reasons.append(
                f"{prefix}: opcode/flags changed (not immediate-only): '{oi.mnemonic} {oi.op_str}' -> '{ni.mnemonic} {ni.op_str}'"
            )
            continue
        if len(oi.operands) != len(ni.operands):
            reasons.append(
                f"{prefix}: operand count changed ({len(oi.operands)} -> {len(ni.operands)}, opcode form changed): '{oi.mnemonic} {oi.op_str}' -> '{ni.mnemonic} {ni.op_str}'"
            )
            continue
        imm_diffs = 0
        op_err = None
        for op_i, (oo, no) in enumerate(zip(oi.operands, ni.operands)):
            if oo.type != no.type:
                op_err = f"{prefix}: operand[{op_i}] type changed ({oo.type} -> {no.type}): '{oi.mnemonic} {oi.op_str}' -> '{ni.mnemonic} {ni.op_str}'"
                break
            if oo.type == A.ARM_OP_IMM:
                if (oo.shift.type, oo.shift.value) != (no.shift.type, no.shift.value) or bool(oo.subtracted) != bool(no.subtracted):
                    op_err = f"{prefix}: operand[{op_i}] immediate modifier changed: '{oi.mnemonic} {oi.op_str}' -> '{ni.mnemonic} {ni.op_str}'"
                    break
                if oo.imm != no.imm:
                    imm_diffs += 1
            else:
                if operand_key_non_imm(oo) != operand_key_non_imm(no):
                    op_err = f"{prefix}: non-immediate operand[{op_i}] changed: '{oi.mnemonic} {oi.op_str}' -> '{ni.mnemonic} {ni.op_str}'"
                    break
        if op_err:
            reasons.append(op_err)
        elif imm_diffs == 0:
            reasons.append(
                f"{prefix}: no immediate operand changed: '{oi.mnemonic} {oi.op_str}' -> '{ni.mnemonic} {ni.op_str}'"
            )

    if reasons:
        san = SANCTIONED_REWRITES.get(va)
        if san is not None and kind == "thumb_insn":
            want_new = san[1] if fps == 60 else san[2]
            if orig_dis_str == san[0] and new_dis_str == want_new:
                detail["sanctioned_rewrite"] = True
                detail["generic_verifier_note"] = "; ".join(reasons)
                return True, None, detail
            return False, "sanctioned site but disassembly mismatch: " + "; ".join(reasons), detail
        return False, "; ".join(reasons), detail

    return True, None, detail


def _decode_thumb_movwt(h1, h2):
    if (h2 & 0x8000) != 0:
        return None
    op = h1 & 0xFBF0
    if op not in (0xF240, 0xF2C0):
        return None
    imm16 = ((h1 & 0xF) << 12) | (((h1 >> 10) & 1) << 11) | (((h2 >> 12) & 7) << 8) | (h2 & 0xFF)
    rd = (h2 >> 8) & 0xF
    return ("movw" if op == 0xF240 else "movt", rd, imm16)


def _decode_thumb16_reg_copy(h):
    if (h & 0xFFC0) == 0x1C00:  # adds Rd, Rn, #0
        return (h & 7), ((h >> 3) & 7)
    if (h & 0xFF00) == 0x4600:  # mov Rd, Rm
        rd = (h & 7) | ((h >> 4) & 8)
        rm = (h >> 3) & 0xF
        return rd, rm
    return None


def scan_data_references(elf, target_addrs, funcs_path):
    """Scan seg0 for Thumb-2 movw/movt pairs (with register-copy propagation) and literal-pool loads
    referencing target_addrs. Also reports literal-pool folding against all patch addresses.
    """
    seg0 = elf.seg0["data"]
    seg0_va = elf.seg0["vaddr"]
    seg0_len = len(seg0)

    funcs = []
    if os.path.exists(funcs_path):
        with open(funcs_path, "r", encoding="utf-8") as fh:
            raw_funcs = json.load(fh)
        funcs = sorted((f["addr"], f["addr"] + f["size"], f["name"]) for f in raw_funcs)
    f_starts = [f[0] for f in funcs]

    def fn_owner(va):
        i = bisect.bisect_right(f_starts, va) - 1
        if i < 0:
            return None, None, False
        fa, fe, nm = funcs[i]
        return fa, nm, (fa <= va < fe)

    target_set = set(target_addrs)
    target_lo = collections.defaultdict(list)
    for t in target_set:
        target_lo[t & 0xFFFF].append(t)

    movwt_sites = collections.defaultdict(list)
    for off in range(0, seg0_len - 4, 2):
        h1, h2 = struct.unpack_from("<HH", seg0, off)
        d = _decode_thumb_movwt(h1, h2)
        if d and d[0] == "movw" and d[2] in target_lo:
            _, rd, lo = d
            want_hi = {(t >> 16) & 0xFFFF: t for t in target_lo[lo]}
            tracked = {rd}
            cur = off + 4
            limit = min(seg0_len - 2, off + 128)
            while cur < limit:
                hb = struct.unpack_from("<H", seg0, cur)[0]
                is32 = (hb & 0xE000) == 0xE000 and (hb & 0x1800) != 0
                if is32 and cur + 4 <= seg0_len:
                    hb2 = struct.unpack_from("<H", seg0, cur + 2)[0]
                    d2 = _decode_thumb_movwt(hb, hb2)
                    if d2 and d2[0] == "movt" and d2[1] in tracked and d2[2] in want_hi:
                        tva = want_hi[d2[2]]
                        fa, nm, inr = fn_owner(seg0_va + off)
                        movwt_sites[tva].append(
                            {
                                "movw_va": f"{seg0_va + off:#010x}",
                                "movt_va": f"{seg0_va + cur:#010x}",
                                "fn_addr": f"{fa:#010x}" if fa is not None else None,
                                "fn_name": nm,
                                "in_func_range": inr,
                            }
                        )
                        break
                    if d2 and d2[0] == "movw" and d2[1] in tracked:
                        tracked.discard(d2[1])
                        if not tracked:
                            break
                    cur += 4
                else:
                    cp = _decode_thumb16_reg_copy(hb)
                    if cp:
                        dst, src = cp
                        if src in tracked:
                            tracked.add(dst)
                        elif dst in tracked:
                            tracked.discard(dst)
                    cur += 2

    # Literal-pool loads (Thumb-16 LDR literal and Thumb-2 LDR.W literal) referencing words equal to target_set
    lit_sites = collections.defaultdict(list)
    for tva in target_set:
        pat = struct.pack("<I", tva)
        pos = 0
        while True:
            idx = seg0.find(pat, pos)
            if idx == -1:
                break
            lit_va = seg0_va + idx
            if lit_va % 4 == 0:
                for scan_off in range(max(0, idx - 4096), min(seg0_len - 2, idx + 4096), 2):
                    h1 = struct.unpack_from("<H", seg0, scan_off)[0]
                    iva = seg0_va + scan_off
                    pc = (iva + 4) & ~3
                    matched = False
                    if (h1 & 0xF800) == 0x4800:  # Thumb-16 ldr Rt, [pc, #imm8*4]
                        if pc + (h1 & 0xFF) * 4 == lit_va:
                            matched = True
                    elif (h1 & 0xFF7F) == 0xF85F and scan_off + 4 <= seg0_len:  # Thumb-2 ldr.w Rt, [pc, #+-imm12]
                        h2 = struct.unpack_from("<H", seg0, scan_off + 2)[0]
                        u = (h1 >> 7) & 1
                        imm12 = h2 & 0xFFF
                        if (pc + imm12 if u else pc - imm12) == lit_va:
                            matched = True
                    if matched:
                        fa, nm, inr = fn_owner(iva)
                        lit_sites[tva].append(
                            {
                                "ldr_va": f"{iva:#010x}",
                                "pool_va": f"{lit_va:#010x}",
                                "fn_addr": f"{fa:#010x}" if fa is not None else None,
                                "fn_name": nm,
                                "in_func_range": inr,
                            }
                        )
            pos = idx + 1

    report = {}
    for tva in sorted(target_set):
        mw = movwt_sites[tva]
        lt = lit_sites[tva]
        in_range_fns = {x["fn_addr"] for x in mw if x["in_func_range"] and x["fn_addr"]} | {
            x["fn_addr"] for x in lt if x["in_func_range"] and x["fn_addr"]
        }
        all_owner_fns = {x["fn_addr"] for x in mw if x["fn_addr"]} | {
            x["fn_addr"] for x in lt if x["fn_addr"]
        }
        tail_sites = [x for x in mw if not x["in_func_range"]]
        entry = {
            "addr": f"{tva:#010x}",
            "movw_movt_sites": len(mw),
            "literal_pool_sites": len(lt),
            "total_sites": len(mw) + len(lt),
            "unique_funcs_in_range": len(in_range_fns),
            "unique_funcs_incl_tail_blocks": len(all_owner_fns),
            "tail_block_sites": len(tail_sites),
            "new_funcs_from_tail_blocks": sorted(all_owner_fns - in_range_fns),
            "literal_pool_slots": sorted({x["pool_va"] for x in lt}),
        }
        if tva in TIMING_MD_TRIPLET_COUNTS:
            t_cnt = TIMING_MD_TRIPLET_COUNTS[tva]
            entry["timing_md_funcs"] = t_cnt
            entry["diff_in_range"] = len(in_range_fns) - t_cnt
            entry["diff_incl_tail_blocks"] = len(all_owner_fns) - t_cnt
        report[f"{tva:#010x}"] = entry
    return report


def _is_thumb_insn_start(seg0, seg0_va, funcs, f_starts, iva):
    """Confirm iva is an actual instruction boundary by walking Thumb halfword lengths from its function start."""
    i = bisect.bisect_right(f_starts, iva) - 1
    if i < 0:
        return False
    fa, fe, _ = funcs[i]
    if not (fa <= iva < fe):
        # Fallback for tail blocks: walk from fe
        cur = fe - seg0_va
    else:
        cur = fa - seg0_va
    target_off = iva - seg0_va
    while cur < target_off:
        h = struct.unpack_from("<H", seg0, cur)[0]
        is32 = (h & 0xE000) == 0xE000 and (h & 0x1800) != 0
        cur += 4 if is32 else 2
    return cur == target_off


def scan_literal_pool_targets_at_patch_addrs(elf, patch_addrs, funcs_path):
    """Check whether any real Thumb-16/Thumb-2 PC-relative LDR in seg0 loads directly from any patch address."""
    seg0 = elf.seg0["data"]
    seg0_va = elf.seg0["vaddr"]
    seg0_len = len(seg0)
    patch_set = set(patch_addrs)
    folded = collections.defaultdict(list)

    funcs = []
    if os.path.exists(funcs_path):
        with open(funcs_path, "r", encoding="utf-8") as fh:
            raw_funcs = json.load(fh)
        funcs = sorted((f["addr"], f["addr"] + f["size"], f["name"]) for f in raw_funcs)
    f_starts = [f[0] for f in funcs]

    for off in range(0, seg0_len - 2, 2):
        h1 = struct.unpack_from("<H", seg0, off)[0]
        iva = seg0_va + off
        pc = (iva + 4) & ~3
        target = None
        if (h1 & 0xF800) == 0x4800:  # Thumb-16 ldr Rt, [pc, #imm8*4]
            target = pc + (h1 & 0xFF) * 4
        elif (h1 & 0xFF7F) == 0xF85F and off + 4 <= seg0_len:  # Thumb-2 ldr.w Rt, [pc, #+-imm12]
            h2 = struct.unpack_from("<H", seg0, off + 2)[0]
            u = (h1 >> 7) & 1
            imm12 = h2 & 0xFFF
            target = (pc + imm12) if u else (pc - imm12)
        if target in patch_set and _is_thumb_insn_start(seg0, seg0_va, funcs, f_starts, iva):
            folded[target].append(iva)
    return {f"{k:#010x}": [f"{x:#010x}" for x in v] for k, v in sorted(folded.items())}


def scan_all_movt_3d08(elf):
    """Return set of all seg0 VAs with Thumb-2 movt rX, #0x3d08."""
    seg0 = elf.seg0["data"]
    seg0_va = elf.seg0["vaddr"]
    out = set()
    for off in range(0, len(seg0) - 4, 2):
        h1, h2 = struct.unpack_from("<HH", seg0, off)
        d = _decode_thumb_movwt(h1, h2)
        if d and d[0] == "movt" and d[2] == 0x3D08:
            out.add(seg0_va + off)
    return out


# ---------------------------------------------------------------------------------------------------------
# 120 fps (EXPERIMENTAL) variant: derived from the verified 60 fps set, every value scaled to 1/120 s per frame.
def _b(h):
    return bytes.fromhex(h)


def derive_120(p):
    """Return (new_hex, what) for the 120 fps version of verified 60 fps patch p (orig bytes unchanged)."""
    pid = p["id"]
    o = _b(p["orig"])
    n = p["new"]
    if pid == "s1_display_cap_flag":
        return n, p["what"]
    if pid.startswith("s2x_"):
        for xid, _va, _sz, _n60, n120, what in EXTRA_PATCHES:
            if xid == pid:
                return (bytes.fromhex(n120) if isinstance(n120, str) else enc_imm16(o, n120[1])).hex(), what
        raise KeyError(pid)
    if pid == "s1_master_dt_sec":
        return "8988083c", "DAT_81528280: Master dt (1/30 -> 1/120 s/frame)"
    if pid == "s1_master_fps_hz":
        return "0000f042", "DAT_81528284: Master simulation rate (30 -> 120 Hz)"
    if pid == "s1_master_ticks_75khz":
        return "71020000", "DAT_81528288: Master 75 kHz ticks/frame (75000/120 = 625)"
    if pid == "s1_lua_wait_const":
        return "0000803e", "Embedded Lua wait() consts[1] (1.0 -> 0.25)"
    if pid == "s2_challenge_timer_fps_div":
        return "78000000", "DAT_81527d90: Challenge stopwatch/countdown FPS divisor (30 -> 120)"
    if pid in ("s2_lua_task_delay_ticks", "s2_anim_tick_810e123a"):
        return (enc_modimm(o[:4], 0x71) + enc_modimm(o[4:], 0x200)).hex(), p["what"].replace("1250", "625")
    if pid in ("s2_anim_vfx_tick_810e1824", "s2_anim_tick_810e210e", "s2_obj_anim_tick_810a4aea"):
        return enc_imm16(o, 625).hex(), p["what"].replace("1250", "625")
    if pid.startswith("s2_hudfatal_window_"):
        return enc_modimm(o, 1200).hex(), p["what"].replace("600", "1200")
    if pid == "s2_async_gc_budget_active":
        return enc_imm16(o, 833).hex(), p["what"].replace("1666", "833")
    if pid == "s2_async_gc_budget_blanked":
        return enc_imm16(o, 4166).hex(), p["what"].replace("8333", "4166")
    if pid == "s2_soundtick_sleep_us_opt":
        return enc_imm16(o, 8333).hex(), p["what"].replace("16666", "8333")
    if pid.startswith("s2_movt_dt_"):
        return enc_imm16(o, 0x3C08).hex(), p["what"].replace("1/60f", "1/120f")
    if pid.startswith("s2_screenfade_"):          # vcvt ..., #1 -> #2 (clear imm4:i bit 5 of 2nd halfword)
        h = bytearray(_b(n))
        h[2] &= 0xDF
        return h.hex(), p["what"].replace("sec * 30 * 2 = sec * 60", "sec * 30 * 4 = sec * 120")
    if pid.startswith("s2_hudfatal_qte_scale_"):
        h = bytearray(_b(n))
        h[2] &= 0xDF
        return h.hex(), p["what"].replace("sec * 30 * 2 = sec * 60", "sec * 30 * 4 = sec * 120")
    if pid in ("s2_timer_setmin_mul60", "s2_timer_setmax_mul60"):
        # lsls.w lr,r2,#7 ; sub.w r2,lr,r2,lsl #3 ; nop.w   (r2*128 - r2*8 = r2*120)
        return "5fea c21e aeeb c202 aff30080".replace(" ", ""), p["what"].replace("* 60", "* 120")
    raise KeyError(f"no 120 fps derivation for {pid}")


def build_120(patches, rejected, elf, md_thumb, md_arm, excluded_3d08):
    out, bad = [], []
    for p in patches:
        q = dict(p)
        for k in ("readers", "orig_disasm", "new_disasm", "generic_verifier_note", "sanctioned_rewrite"):
            q.pop(k, None)
        q["new"], q["what"] = derive_120(p)
        q["expected_size"] = len(_b(q["orig"]))
        q["addr"] = int(p["addr"], 16)
        ok, reason, detail = verify_entry(q, elf, md_thumb, md_arm, excluded_3d08, fps=120)
        q["addr"] = p["addr"]
        q.pop("expected_size", None)
        if ok:
            if detail.get("sanctioned_rewrite"):
                q.update(detail)
            out.append(q)
        else:
            q["reason"] = reason
            bad.append(q)
    return out, bad


def main():
    elf = ElfImage(EBOOT_ELF)
    entries, excluded_3d08 = parse_timing_md(TIMING_MD)
    entries += extra_entries(elf)

    md_thumb = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB)
    md_thumb.detail = True
    md_arm = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_ARM)
    md_arm.detail = True

    # Cross-check triplet + challenge timer + lua wait readers
    data_ref_targets = [0x81528280, 0x81528284, 0x81528288, 0x81527D90, 0x815A41EE]
    ref_report = scan_data_references(elf, data_ref_targets, FUNCTIONS_JSON)

    # Check whether any patch address is a literal-pool constant folded by the recompiler
    all_patch_addrs = [e["addr"] for e in entries]
    lit_folded_at_patch = scan_literal_pool_targets_at_patch_addrs(elf, all_patch_addrs, FUNCTIONS_JSON)

    # Cross-check complete partition of movt #0x3d08 in seg0
    all_movt_3d08 = scan_all_movt_3d08(elf)
    sec72_addrs = {e["addr"] for e in entries if e["source"] == "timing.md §7.2"}

    patches = []
    rejected = []
    seen_addrs = set()

    for e in entries:
        va = e["addr"]
        va_hex = f"{va:#010x}"
        if va in seen_addrs:
            rejected.append(
                {
                    "id": e["id"],
                    "addr": va_hex,
                    "kind": e["kind"],
                    "orig": e["orig"],
                    "new": e["new"],
                    "stage": e["stage"],
                    "what": e["what"],
                    "reason": f"Duplicate patch address {va_hex}",
                }
            )
            continue
        seen_addrs.add(va)

        ok, reason, detail = verify_entry(e, elf, md_thumb, md_arm, excluded_3d08)
        item = {
            "id": e["id"],
            "addr": va_hex,
            "kind": e["kind"],
            "orig": e["orig"],
            "new": e["new"],
            "stage": e["stage"],
            "what": e["what"],
        }
        if va_hex in ref_report and va != 0x815A41EE:
            item["readers"] = ref_report[va_hex]["unique_funcs_incl_tail_blocks"]

        if ok:
            if detail.get("sanctioned_rewrite"):
                item.update(detail)
            patches.append(item)
        else:
            item["reason"] = reason
            if detail:
                item.update(detail)
            rejected.append(item)

    # Sort patches: stage 1 first, then stage 2; preserve timing.md logical order within stage
    # (already parsed in stage/table order; explicitly group stage 1 before stage 2)
    patches.sort(key=lambda x: (x["stage"], 0 if x["addr"] in {f"{a:#010x}" for a in CORE_IDS} else 1))

    s1_patches = [p for p in patches if p["stage"] == 1]
    s2_patches = [p for p in patches if p["stage"] == 2]
    s1_rej = [r for r in rejected if r["stage"] == 1]
    s2_rej = [r for r in rejected if r["stage"] == 2]

    doc = {
        "meta": {
            "title_id": "PCSA00011",
            "source_eboot": "reverse/PCSA00011/eboot.bin.elf",
            "source_audit": "meta/timing.md",
            "segments": {
                "seg0": {
                    "file_offset": f"{elf.seg0['off']:#x}",
                    "vaddr": f"{elf.seg0['vaddr']:#x}",
                    "filesz": f"{elf.seg0['filesz']:#x}",
                    "memsz": f"{elf.seg0['memsz']:#x}",
                    "recompiler_is_ro": True,
                },
                "seg1": {
                    "file_offset": f"{elf.seg1['off']:#x}",
                    "vaddr": f"{elf.seg1['vaddr']:#x}",
                    "filesz": f"{elf.seg1['filesz']:#x}",
                    "memsz": f"{elf.seg1['memsz']:#x}",
                    "recompiler_is_ro": False,
                },
            },
            "counts": {
                "total_parsed": len(entries),
                "verified_total": len(patches),
                "verified_stage1": len(s1_patches),
                "verified_stage2": len(s2_patches),
                "rejected_total": len(rejected),
                "rejected_stage1": len(s1_rej),
                "rejected_stage2": len(s2_rej),
                "excluded_asset_keyframe_3d08": len(excluded_3d08),
            },
            "movt_3d08_partition_check": {
                "total_in_seg0": len(all_movt_3d08),
                "patched_stage2": len(sec72_addrs),
                "excluded_asset_keyframe": len(excluded_3d08),
                "overlap": len(sec72_addrs & excluded_3d08),
                "unaccounted": len(all_movt_3d08 - (sec72_addrs | excluded_3d08)),
            },
            "recompiler_folding": {
                "data32_patches_in_ro_seg0": [
                    p["addr"] for p in patches + rejected if p["kind"] == "data32" and elf.is_ro(int(p["addr"], 16))
                ],
                "data32_patches_in_rw_seg1": [
                    p["addr"] for p in patches + rejected if p["kind"] == "data32" and not elf.is_ro(int(p["addr"], 16))
                ],
                "patch_addrs_targeted_by_pc_rel_ldr": lit_folded_at_patch,
                "insn_patches_in_seg0_baked_into_gen_c": sum(
                    1 for p in patches + rejected if p["kind"] != "data32" and elf.is_ro(int(p["addr"], 16))
                ),
            },
        },
        "triplet_crosscheck": ref_report,
        "patches": patches,
        "rejected": rejected,
    }

    with open(OUT_JSON, "w", encoding="utf-8", newline="\n") as fh:
        json.dump(doc, fh, indent=2)
        fh.write("\n")

    print(f"Wrote {OUT_JSON}")
    print(
        f"Parsed={len(entries)} | Verified={len(patches)} (stage1={len(s1_patches)}, stage2={len(s2_patches)})"
        f" | Rejected={len(rejected)} (stage1={len(s1_rej)}, stage2={len(s2_rej)})"
    )
    print(
        f"movt #0x3d08 partition: seg0={len(all_movt_3d08)}, patched={len(sec72_addrs)}, "
        f"excluded={len(excluded_3d08)}, overlap={len(sec72_addrs & excluded_3d08)}, "
        f"unaccounted={len(all_movt_3d08 - (sec72_addrs | excluded_3d08))}"
    )
    print("Triplet cross-check:")
    for addr in ("0x81528280", "0x81528284", "0x81528288"):
        r = ref_report[addr]
        print(
            f"  {addr}: timing.md={r['timing_md_funcs']} fns | scan={r['unique_funcs_in_range']} in-range / "
            f"{r['unique_funcs_incl_tail_blocks']} incl-tail fns | sites={r['total_sites']} "
            f"(movw/movt={r['movw_movt_sites']}, lit_pool={r['literal_pool_sites']})"
        )
    if rejected:
        print("Rejected entries:")
        for r in rejected:
            print(f"  [{r['id']}] {r['addr']}: {r['reason']}")

    # ---- 120 fps experimental variant -------------------------------------------------------------
    p120, r120 = build_120(patches, rejected, elf, md_thumb, md_arm, excluded_3d08)
    doc120 = {
        "meta": dict(doc["meta"], experimental=True, target_fps=120,
                     note="EXPERIMENTAL 120 fps set derived from patches_60fps.json by tools/patches60.py (derive_120). "
                          "dt=1/120 (0x3c088889), 120.0 Hz, 625 ticks/frame, Lua wait const 0.25, challenge divisor 120."),
        "patches": p120,
        "rejected": r120,
    }
    doc120["meta"]["counts"] = dict(doc["meta"]["counts"], verified_total=len(p120),
                                    verified_stage1=sum(1 for p in p120 if p["stage"] == 1),
                                    verified_stage2=sum(1 for p in p120 if p["stage"] == 2),
                                    rejected_total=len(r120))
    with open(OUT_JSON_120, "w", encoding="utf-8", newline="\n") as fh:
        json.dump(doc120, fh, indent=2)
        fh.write("\n")
    print(f"Wrote {OUT_JSON_120}: verified={len(p120)} rejected={len(r120)}")
    for r in r120:
        print(f"  120 REJECTED [{r['id']}] {r['addr']}: {r['reason']}")
    if r120 or rejected:
        sys.exit(1)


if __name__ == "__main__":
    main()
