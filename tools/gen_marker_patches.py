#!/usr/bin/env python3
"""Widescreen world-to-screen marker patch: FUN_8115751c.

FUN_8115751c(cam) is the "ViewProj for 2D use" builder: `vldr s0,[cam]` (the camera aspect, which runtime/gxm rewrites to the widened aspect so the 3D view is
Hor+) then FUN_81157168. It has exactly 8 callers and none of them renders 3D: the world->screen projections whose result is a position in the 960x544 HUD box
(NaviPointMarker/lock-on/target arrows: FUN_81111a98, FUN_810593c2, FUN_811992aa, FUN_8118d702 (lock-on selection metric), FUN_81195ce6, FUN_81403a70/bf8, Havok debug).
With the widened aspect those positions land at ndc/(A/(16/9)) of the way to the box edge, i.e. they drift inward while the HUD itself stays a centred 16:9 box.
Fix: the builder always uses the stock 16/9 aspect (0x3fe38e39) instead of [cam]. A world point at widened ndc n then projects to n*A/(16/9) in the 16:9 box
space, which is exactly where the (centred, 16:9) HUD must draw it to sit on the target (and beyond [0,960] for targets in the wings). Identical to stock for 16:9
(the value is the game's own boot constant), no runtime-written value needed, one build for both modes. The 3D renderer / frustum culling use other builders
(FUN_8115752a etc.) and still follow the runtime aspect.

  0x8115751c (14 bytes)   push {r4,lr}; vldr s0,[r0]; ldr r0,[r0,#4]; bl FUN_81157168; pop {r4,pc}
                       -> ldr r0,[r0,#4]; vldr s0,[pc,#4]; b FUN_81157168 (tail call); .word 0x3fe38e39; pop {r4,pc} (dead)
Verified against the ELF bytes and decoded with Capstone. usage: python gen_marker_patches.py [-o meta/patches_widescreen_markers.json]"""
import argparse, json, struct
SEG0_VA, SEG0_OFF = 0x81000000, 0x1000
VA = 0x8115751c
TARGET = 0x81157168


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--elf', default=__import__('os').environ.get('GR_ELF', 'eboot.bin.elf'))
    ap.add_argument('-o', '--out')
    a = ap.parse_args()
    elf = open(a.elf, 'rb').read()
    import capstone
    md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB)
    dis = lambda b, va: '; '.join('%s %s' % (i.mnemonic, i.op_str) for i in md.disasm(b, va))
    orig = bytes.fromhex('10b590ed000a4068fff720fe10bd')
    f = VA - SEG0_VA + SEG0_OFF
    assert elf[f:f + len(orig)] == orig, elf[f:f + len(orig)].hex()
    assert dis(orig, VA) == 'push {r4, lr}; vldr s0, [r0]; ldr r0, [r0, #4]; bl #0x81157168; pop {r4, pc}', dis(orig, VA)
    b_at = VA + 6
    bn = struct.pack('<H', 0xE000 | (((TARGET - (b_at + 4)) >> 1) & 0x7FF))
    new = bytes.fromhex('4068') + bytes.fromhex('9fed010a') + bn + struct.pack('<f', 16.0 / 9.0) + bytes.fromhex('10bd')
    assert len(new) == len(orig)
    assert struct.pack('<f', 16.0 / 9.0).hex() == '398ee33f'   # the game's own boot constant 0x3fe38e39
    d = dis(new[:8], VA)
    assert d == 'ldr r0, [r0, #4]; vldr s0, [pc, #4]; b #0x81157168', d
    assert (VA + 2 + 4) // 4 * 4 + 4 == VA + 8   # the literal sits at VA+8, 4-aligned
    p = dict(id='mk_proj_aspect_16_9', stage=1, kind='thumb_insn', addr=hex(VA), expected_size=len(orig), orig=orig.hex(), new=new.hex(),
             what='FUN_8115751c (2D world->screen ViewProj builder): use the stock 16/9 aspect instead of [camera] so HUD markers stay on their world targets in widescreen: ' + d)
    print(p['what'])
    doc = dict(target='PCSA00011', profile='widescreen_markers', patches=[p])
    if a.out:
        open(a.out, 'w').write(json.dumps(doc, indent=2) + '\n')


if __name__ == '__main__':
    main()
