#!/usr/bin/env python3
"""Opt-in recompile-time widescreen patch set (NOT part of the default gen/).

The default way to run wide is runtime-only (GR_WIDESCREEN=1 / GR_ASPECT=x): runtime/gxm overwrites the camera aspect float in guest memory
(see meta/widescreen_status.md). That cannot reach constants baked into the recompiled code, which is what this tool is for:

  stage 2 (optional polish) 0x8101a326/0x8101a332  FUN_8101a2c8: refraction material constant  param * -1.7647  (u_f4Param1.z of shader 0x8152b838)
  stage 1 (fixed-aspect builds only) 0x8115734a/e  boot init of the camera aspect (16/9)   -> replaced by the runtime write, so skipped by default
                                      0x81159020/6 render_ctx default aspect (960/544; overwritten every frame)  -> skipped by default

usage: python gen_widescreen_patches.py [--aspect 2.1666667] [--all] [--elf <eboot.bin.elf>] [-o out.json]
Every entry is verified against the ELF bytes (orig) and round-tripped through Capstone before it is written."""
import argparse, json, struct

SEG0_VA, SEG0_OFF, SEG1_VA, SEG1_OFF = 0x81000000, 0x1000, 0x81526000, 0x527000


def f2u(x): return struct.unpack('<I', struct.pack('<f', x))[0]


def off(va): return va - SEG0_VA + SEG0_OFF if va < SEG1_VA else va - SEG1_VA + SEG1_OFF


def enc(kind, rd, imm16):
    """Thumb-2 movw (T3) / movt (T1) with a 16 bit immediate -> 4 bytes"""
    imm4, i, imm3, imm8 = (imm16 >> 12) & 0xF, (imm16 >> 11) & 1, (imm16 >> 8) & 7, imm16 & 0xFF
    hw1 = 0xF240 | (0x0080 if kind == 'movt' else 0) | (i << 10) | imm4
    hw2 = (imm3 << 12) | (rd << 8) | imm8
    return struct.pack('<HH', hw1, hw2)


SITES = [  # (id, va, kind, rd, half, stage, what)
    ('refract_lo', 0x8101a326, 'movw', 0, 'lo', 2, 'FUN_8101a2c8: refraction -aspect low half'),
    ('refract_hi', 0x8101a332, 'movt', 0, 'hi', 2, 'FUN_8101a2c8: refraction -aspect high half'),
    ('master_lo', 0x8115734a, 'movw', 1, 'lo', 1, 'FUN_81157210: master camera aspect low half'),
    ('master_hi', 0x8115734e, 'movt', 1, 'hi', 1, 'FUN_81157210: master camera aspect high half'),
    ('renderctx_lo', 0x81159020, 'movw', 1, 'lo', 1, 'FUN_81158f5a: render_ctx+0x12c default aspect low half'),
    ('renderctx_hi', 0x81159026, 'movt', 1, 'hi', 1, 'FUN_81158f5a: render_ctx+0x12c default aspect high half'),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--aspect', type=float, default=2.1666667)
    ap.add_argument('--all', action='store_true', help='also patch the stage 1 sites (fixed-aspect build, no runtime write needed)')
    ap.add_argument('--elf', default=__import__('os').environ.get('GR_ELF', 'eboot.bin.elf'))
    ap.add_argument('-o', '--out')
    a = ap.parse_args()
    elf = open(a.elf, 'rb').read()
    try:
        import capstone
        md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB)
    except ImportError:
        md = None
    patches = []
    for pid, va, kind, rd, half, stage, what in SITES:
        if stage == 1 and not a.all:
            continue
        neg = pid.startswith('refract')
        bits = f2u(-a.aspect if neg else a.aspect)
        imm = (bits & 0xFFFF) if half == 'lo' else (bits >> 16)
        orig = elf[off(va):off(va) + 4]
        new = enc(kind, rd, imm)
        if md:   # the original must decode as the same mnemonic/register, the new one with our immediate
            o = list(md.disasm(orig, va))[0]; n = list(md.disasm(new, va))[0]
            assert o.mnemonic == n.mnemonic == kind and o.op_str.split(',')[0] == n.op_str.split(',')[0], (pid, o.op_str, n.op_str)
            assert int(n.op_str.split('#')[1], 16) == imm, (pid, n.op_str, hex(imm))
        patches.append(dict(id=f'ws_{pid}', stage=stage, kind='thumb_insn', addr=hex(va), expected_size=4, orig=orig.hex(), new=new.hex(),
                            what=f'{what} -> {bits:#010x} ({a.aspect})'))
    doc = dict(target='PCSA00011', profile=f'widescreen_{a.aspect}', aspect=a.aspect, patches=patches)
    txt = json.dumps(doc, indent=2)
    if a.out:
        open(a.out, 'w').write(txt + '\n')
    else:
        print(txt)


if __name__ == '__main__':
    main()
