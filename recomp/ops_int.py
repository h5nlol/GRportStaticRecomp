"""Integer instruction semantics (non-control-flow). emit(ins, em) -> list[str] | None.

`em` is translate.FnEmitter. Flag outputs: only flags in em.need (bitmask N=8 Z=4 C=2 V=1) are computed.
Instructions that write PC are handled by translate.py, not here."""
from capstone import arm as A
from cfg import REGMAP

N, Z, C, V = 8, 4, 2, 1
OP_REG, OP_IMM, OP_MEM = A.ARM_OP_REG, A.ARM_OP_IMM, A.ARM_OP_MEM
SFT_ASR, SFT_LSL, SFT_LSR, SFT_ROR, SFT_RRX = A.ARM_SFT_ASR, A.ARM_SFT_LSL, A.ARM_SFT_LSR, A.ARM_SFT_ROR, A.ARM_SFT_RRX
SFT_ASR_REG, SFT_LSL_REG, SFT_LSR_REG, SFT_ROR_REG = A.ARM_SFT_ASR_REG, A.ARM_SFT_LSL_REG, A.ARM_SFT_LSR_REG, \
    A.ARM_SFT_ROR_REG


def hx(v):
    return '0x%xu' % (v & 0xffffffff)


def imm_carry(ins, value):
    """carry-out of a modified immediate: None = unchanged, else '0'/'1'."""
    b = ins.bytes
    if ins.thumb:
        if ins.size != 4:
            return None
        hw1 = b[0] | (b[1] << 8)
        hw2 = b[2] | (b[3] << 8)
        if (hw1 & 0xFA00) == 0xF000 and (hw2 & 0x8000) == 0:
            i = (hw1 >> 10) & 1
            imm3 = (hw2 >> 12) & 7
            if i == 0 and (imm3 >> 2) == 0:
                return None
            return '1' if (value >> 31) & 1 else '0'
        return None
    w = b[0] | (b[1] << 8) | (b[2] << 16) | (b[3] << 24)
    if (w >> 25) & 7 == 1:   # data-processing immediate
        rot = (w >> 8) & 0xF
        if rot == 0:
            return None
        return '1' if (value >> 31) & 1 else '0'
    return None


def shift_imm(x, st, amt, need_c):
    """returns (value_expr, carry_expr|None)"""
    if st == SFT_RRX:
        return '((fc << 31) | (%s >> 1))' % x, ('(%s & 1)' % x if need_c else None)
    if st == SFT_LSL:
        if amt == 0:
            return x, None
        return '(%s << %d)' % (x, amt), ('((%s >> %d) & 1)' % (x, 32 - amt) if need_c else None)
    if st == SFT_LSR:
        if amt == 0 or amt == 32:
            return '0u', ('(%s >> 31)' % x if need_c else None)
        return '(%s >> %d)' % (x, amt), ('((%s >> %d) & 1)' % (x, amt - 1) if need_c else None)
    if st == SFT_ASR:
        if amt == 0 or amt == 32:
            return '((uint32_t)((int32_t)%s >> 31))' % x, ('(%s >> 31)' % x if need_c else None)
        return '((uint32_t)((int32_t)%s >> %d))' % (x, amt), ('((%s >> %d) & 1)' % (x, amt - 1) if need_c else None)
    if st == SFT_ROR:
        amt &= 31
        if amt == 0:
            return x, None
        v = '((%s >> %d) | (%s << %d))' % (x, amt, x, 32 - amt)
        return v, ('((%s >> %d) & 1)' % (x, amt - 1) if need_c else None)
    raise NotImplementedError('shift %d' % st)


def shift_reg(x, st, s, need_c):
    f = {SFT_LSL_REG: 'SHL', SFT_LSR_REG: 'SHR', SFT_ASR_REG: 'SAR', SFT_ROR_REG: 'ROR',
         SFT_LSL: 'SHL', SFT_LSR: 'SHR', SFT_ASR: 'SAR', SFT_ROR: 'ROR'}[st]
    return '%s_R(%s, %s)' % (f, x, s), ('%s_RC(%s, %s, fc)' % (f, x, s) if need_c else None)


NAME2SFT = {'lsl': SFT_LSL, 'lsr': SFT_LSR, 'asr': SFT_ASR, 'ror': SFT_ROR}
REGSFT = {SFT_ASR_REG, SFT_LSL_REG, SFT_LSR_REG, SFT_ROR_REG, A.ARM_SFT_RRX_REG}
REG2IMMSFT = {SFT_ASR_REG: SFT_ASR, SFT_LSL_REG: SFT_LSL, SFT_LSR_REG: SFT_LSR, SFT_ROR_REG: SFT_ROR}


class RotImm:
    """ARM immediate printed by capstone as '#imm, #rot' (non-canonical rotation)"""
    type = OP_IMM

    def __init__(self, imm, rot):
        rot &= 31
        v = imm & 0xffffffff
        self.imm = ((v >> rot) | (v << (32 - rot))) & 0xffffffff if rot else v
        self.rot = rot


def operand2(em, ins, op, need_c):
    """flexible second operand -> (expr, carry_expr|None). Values are uint32 C expressions."""
    if isinstance(op, RotImm):
        v = op.imm
        return hx(v), (('1' if v >> 31 else '0') if op.rot else None) if need_c else None
    if op.type == OP_IMM:
        v = op.imm & 0xffffffff
        return hx(v), (imm_carry(ins, v) if need_c else None)
    assert op.type == OP_REG
    x = em.rv(ins, op.reg)
    st = op.shift.type
    if st == 0:
        return x, None
    if st in REGSFT:
        s = em.rv(ins, op.shift.value)
        return shift_reg(x, REG2IMMSFT.get(st, st), s, need_c)
    return shift_imm(x, st, op.shift.value, need_c)


def cflags_nz(em, d):
    out = []
    if em.need & N:
        out.append('fn = %s >> 31;' % d)
    if em.need & Z:
        out.append('fz = (%s == 0);' % d)
    return out


def dp_operands(ins):
    """normalize data-processing operands -> (dst_op|None, srcA_op|None, op2)"""
    ops = list(ins.ops)
    n = ins.name
    if len(ops) >= 3 and ops[-1].type == OP_IMM and ops[-2].type == OP_IMM:
        ops = ops[:-2] + [RotImm(ops[-2].imm, ops[-1].imm)]
    if n in ('cmp', 'cmn', 'tst', 'teq'):
        return None, ops[0], ops[1]
    if n in ('mov', 'mvn'):
        return ops[0], None, ops[1]
    if len(ops) == 2:
        return ops[0], ops[0], ops[1]
    return ops[0], ops[1], ops[2]


def emit_arith(em, ins, kind):
    """add/adc/sub/sbc/rsb/rsc/cmp/cmn"""
    dst, sa, o2 = dp_operands(ins)
    a = em.rv(ins, sa.reg, adr=(o2.type == OP_IMM))
    b, _ = operand2(em, ins, o2, False)
    if kind in ('rsb', 'rsc'):
        a, b = b, a
    need = em.need if ins.setflags else 0
    L = ['uint32_t a = %s, b = %s;' % (a, b)]
    if kind in ('add', 'cmn'):
        L.append('uint32_t d = a + b;')
        if need & C:
            L.append('fc = d < a;')
        if need & V:
            L.append('fv = ((a ^ d) & (b ^ d)) >> 31;')
    elif kind in ('sub', 'cmp', 'rsb'):
        L.append('uint32_t d = a - b;')
        if need & C:
            L.append('fc = a >= b;')
        if need & V:
            L.append('fv = ((a ^ b) & (a ^ d)) >> 31;')
    elif kind == 'adc':
        if need & (C | V):
            L.append('uint64_t s = (uint64_t)a + b + fc; uint32_t d = (uint32_t)s;')
            if need & C:
                L.append('fc = (uint32_t)(s >> 32);')
            if need & V:
                L.append('fv = ((a ^ d) & (b ^ d)) >> 31;')
        else:
            L.append('uint32_t d = a + b + fc;')
    elif kind in ('sbc', 'rsc'):
        if need & (C | V):
            L.append('uint64_t s = (uint64_t)a + (uint32_t)~b + fc; uint32_t d = (uint32_t)s;')
            if need & C:
                L.append('fc = (uint32_t)(s >> 32);')
            if need & V:
                L.append('fv = ((a ^ b) & (a ^ d)) >> 31;')
        else:
            L.append('uint32_t d = a - b - (fc ^ 1);')
    em.symsave(ins, L, 'a', 'b', 'd')
    if need:
        L += cflags_nz(em, 'd')
    if dst is not None:
        L.append('%s = d;' % em.wreg(dst.reg))
    return ['{ ' + ' '.join(L) + ' }']


LOGIC = {'and': '%s & %s', 'orr': '%s | %s', 'eor': '%s ^ %s', 'bic': '%s & ~%s', 'orn': '%s | ~%s',
         'tst': '%s & %s', 'teq': '%s ^ %s'}


def emit_logic(em, ins):
    n = ins.name
    dst, sa, o2 = dp_operands(ins)
    need = em.need if ins.setflags else 0
    b, cy = operand2(em, ins, o2, bool(need & C))
    L = []
    if n in ('mov', 'mvn'):
        expr = b if n == 'mov' else '~%s' % b
    else:
        a = em.rv(ins, sa.reg)
        expr = LOGIC[n] % (a, '(%s)' % b)
    if not need and dst is not None and not em.sym_wanted(ins):
        return ['%s = %s;' % (em.wreg(dst.reg), expr)]
    if cy is not None:
        L.append('uint32_t cy = %s;' % cy)
    L.append('uint32_t d = %s;' % expr)
    em.symsave(ins, L, None, None, 'd')
    L += cflags_nz(em, 'd')
    if cy is not None and need & C:
        L.append('fc = cy;')
    if dst is not None:
        L.append('%s = d;' % em.wreg(dst.reg))
    return ['{ ' + ' '.join(L) + ' }']


def emit_shift_insn(em, ins):
    n = ins.name
    ops = ins.ops
    need = em.need if ins.setflags else 0
    nc = bool(need & C)
    d = em.wreg(ops[0].reg)
    if n == 'rrx':
        x = em.rv(ins, ops[1].reg)
        v, cy = shift_imm('x', SFT_RRX, 0, nc)
        L = ['uint32_t x = %s;' % x]
    elif len(ops) == 3:
        x = em.rv(ins, ops[1].reg)
        L = ['uint32_t x = %s;' % x]
        if ops[2].type == OP_IMM:
            v, cy = shift_imm('x', NAME2SFT[n], ops[2].imm, nc)
        else:
            L.append('uint32_t s = %s;' % em.rv(ins, ops[2].reg))
            v, cy = shift_reg('x', NAME2SFT[n], 's', nc)
    else:
        o1 = ops[1]
        if o1.shift.type != 0:      # ARM: mov rd, rm, <shift>
            x = em.rv(ins, o1.reg)
            L = ['uint32_t x = %s;' % x]
            st = o1.shift.type
            if st in REGSFT:
                L.append('uint32_t s = %s;' % em.rv(ins, o1.shift.value))
                v, cy = shift_reg('x', REG2IMMSFT[st], 's', nc)
            else:
                v, cy = shift_imm('x', st, o1.shift.value, nc)
        else:                       # Thumb 16-bit: rd = rd <shift> rm
            L = ['uint32_t x = %s, s = %s;' % (em.rv(ins, ops[0].reg), em.rv(ins, o1.reg))]
            v, cy = shift_reg('x', NAME2SFT[n], 's', nc)
    if cy is not None:
        L.append('uint32_t cy = %s;' % cy)
    L.append('uint32_t d = %s;' % v)
    em.symsave(ins, L, None, None, 'd')
    if need:
        L += cflags_nz(em, 'd')
        if cy is not None and need & C:
            L.append('fc = cy;')
    L.append('%s = d;' % d)
    return ['{ ' + ' '.join(L) + ' }']


def emit_mul(em, ins):
    n = ins.name
    ops = ins.ops
    R = lambda i: em.rv(ins, ops[i].reg)
    W = lambda i: em.wreg(ops[i].reg)
    need = em.need if ins.setflags else 0
    L = []
    if n == 'mul':
        if len(ops) == 2:
            L.append('uint32_t d = %s * %s;' % (R(0), R(1)))
        else:
            L.append('uint32_t d = %s * %s;' % (R(1), R(2)))
        L += cflags_nz(em, 'd') if need else []
        L.append('%s = d;' % W(0))
    elif n == 'mla':
        L.append('uint32_t d = %s * %s + %s;' % (R(1), R(2), R(3)))
        L += cflags_nz(em, 'd') if need else []
        L.append('%s = d;' % W(0))
    elif n == 'mls':
        L.append('%s = %s - %s * %s;' % (W(0), R(3), R(1), R(2)))
    elif n in ('umull', 'smull', 'umlal', 'smlal', 'umaal'):
        a, b = R(2), R(3)
        if n[0] == 'u':
            p = '(uint64_t)%s * %s' % (a, b)
        else:
            p = '(uint64_t)((int64_t)(int32_t)%s * (int32_t)%s)' % (a, b)
        if n in ('umlal', 'smlal'):
            p = '%s + (((uint64_t)%s << 32) | %s)' % (p, R(1), R(0))
        elif n == 'umaal':
            p = '%s + %s + %s' % (p, R(0), R(1))
        L.append('uint64_t p = %s;' % p)
        if need & N:
            L.append('fn = (uint32_t)(p >> 63);')
        if need & Z:
            L.append('fz = (p == 0);')
        L.append('%s = (uint32_t)p; %s = (uint32_t)(p >> 32);' % (W(0), W(1)))
    elif n in ('smulbb', 'smulbt', 'smultb', 'smultt'):
        x = 'S16LO(%s)' if n[4] == 'b' else 'S16HI(%s)'
        y = 'S16LO(%s)' if n[5] == 'b' else 'S16HI(%s)'
        L.append('%s = (uint32_t)(%s * %s);' % (W(0), x % R(1), y % R(2)))
    elif n in ('smlabb', 'smlabt', 'smlatb', 'smlatt'):
        x = 'S16LO(%s)' if n[4] == 'b' else 'S16HI(%s)'
        y = 'S16LO(%s)' if n[5] == 'b' else 'S16HI(%s)'
        L.append('int64_t s = (int64_t)(%s * %s) + (int32_t)%s;' % (x % R(1), y % R(2), R(3)))
        L.append('if (s != (int32_t)s) c->q = 1; %s = (uint32_t)s;' % W(0))
    elif n in ('smulwb', 'smulwt'):
        y = 'S16LO(%s)' if n[5] == 'b' else 'S16HI(%s)'
        L.append('%s = (uint32_t)(((int64_t)(int32_t)%s * %s) >> 16);' % (W(0), R(1), y % R(2)))
    elif n in ('smlawb', 'smlawt'):
        y = 'S16LO(%s)' if n[5] == 'b' else 'S16HI(%s)'
        L.append('int64_t s = (((int64_t)(int32_t)%s * %s) >> 16) + (int32_t)%s;' % (R(1), y % R(2), R(3)))
        L.append('if (s != (int32_t)s) c->q = 1; %s = (uint32_t)s;' % W(0))
    elif n in ('smlalbb', 'smlalbt', 'smlaltb', 'smlaltt'):
        x = 'S16LO(%s)' if n[5] == 'b' else 'S16HI(%s)'
        y = 'S16LO(%s)' if n[6] == 'b' else 'S16HI(%s)'
        L.append('uint64_t p = (uint64_t)(int64_t)(%s * %s) + (((uint64_t)%s << 32) | %s);' %
                 (x % R(2), y % R(3), R(1), R(0)))
        L.append('%s = (uint32_t)p; %s = (uint32_t)(p >> 32);' % (W(0), W(1)))
    elif n in ('smuad', 'smuadx', 'smusd', 'smusdx', 'smlad', 'smladx', 'smlsd', 'smlsdx'):
        xb = R(2) if n.endswith('x') is False else '((%s >> 16) | (%s << 16))' % (R(2), R(2))
        L.append('uint32_t y = %s;' % xb)
        L.append('int64_t p1 = (int64_t)S16LO(%s) * S16LO(y), p2 = (int64_t)S16HI(%s) * S16HI(y);' % (R(1), R(1)))
        op = '+' if n[3] == 'a' else '-'
        if n.startswith('smu'):
            L.append('int64_t s = p1 %s p2;' % op)
        else:
            L.append('int64_t s = p1 %s p2 + (int32_t)%s;' % (op, R(3)))
        if op == '+' or not n.startswith('smu'):
            L.append('if (s != (int32_t)s) c->q = 1;')
        L.append('%s = (uint32_t)s;' % W(0))
    elif n in ('smlald', 'smlaldx', 'smlsld', 'smlsldx'):
        xb = R(3) if not n.endswith('x') else '((%s >> 16) | (%s << 16))' % (R(3), R(3))
        L.append('uint32_t y = %s;' % xb)
        L.append('int64_t p1 = (int64_t)S16LO(%s) * S16LO(y), p2 = (int64_t)S16HI(%s) * S16HI(y);' % (R(2), R(2)))
        op = '+' if n[3] == 'a' else '-'
        L.append('uint64_t p = (uint64_t)(p1 %s p2) + (((uint64_t)%s << 32) | %s);' % (op, R(1), R(0)))
        L.append('%s = (uint32_t)p; %s = (uint32_t)(p >> 32);' % (W(0), W(1)))
    elif n in ('smmul', 'smmulr', 'smmla', 'smmlar', 'smmls', 'smmlsr'):
        p = '(int64_t)(int32_t)%s * (int32_t)%s' % (R(1), R(2))
        rnd = ' + 0x80000000ll' if n.endswith('r') else ''
        if n.startswith('smmul'):
            L.append('%s = (uint32_t)((uint64_t)(%s%s) >> 32);' % (W(0), p, rnd))
        elif n.startswith('smmla'):
            L.append('%s = (uint32_t)((uint64_t)(((int64_t)%s << 32) + %s%s) >> 32);' % (W(0), R(3), p, rnd))
        else:
            L.append('%s = (uint32_t)((uint64_t)(((int64_t)%s << 32) - %s%s) >> 32);' % (W(0), R(3), p, rnd))
    elif n == 'sdiv':
        a, b = (R(1), R(2)) if len(ops) == 3 else (R(0), R(1))
        L.append('%s = SDIV32(%s, %s);' % (W(0), a, b))
    elif n == 'udiv':
        a, b = (R(1), R(2)) if len(ops) == 3 else (R(0), R(1))
        L.append('%s = UDIV32(%s, %s);' % (W(0), a, b))
    else:
        return None
    return ['{ ' + ' '.join(L) + ' }']


PAR_KIND = {'s': 0, 'u': 1, 'q': 2, 'uq': 3, 'sh': 4, 'uh': 5}


def emit_misc(em, ins):
    n = ins.name
    ops = ins.ops
    R = lambda i: em.rv(ins, ops[i].reg)
    W = lambda i: em.wreg(ops[i].reg)
    if n == 'movw':
        return ['%s = %s;' % (W(0), hx(ops[1].imm & 0xffff))]
    if n == 'movt':
        return ['%s = (%s & 0xffffu) | %s;' % (W(0), R(0), hx((ops[1].imm & 0xffff) << 16))]
    if n == 'adr':
        return ['%s = %s;' % (W(0), hx(((ins.pc & ~3) + ops[1].imm) & 0xffffffff))]
    if n == 'clz':
        return ['%s = CLZ32(%s);' % (W(0), R(1))]
    if n == 'rbit':
        return ['%s = RBIT32(%s);' % (W(0), R(1))]
    if n == 'rev':
        return ['%s = REV32(%s);' % (W(0), R(1))]
    if n == 'rev16':
        return ['%s = REV16(%s);' % (W(0), R(1))]
    if n == 'revsh':
        return ['%s = REVSH(%s);' % (W(0), R(1))]
    if n in ('sxtb', 'sxth', 'uxtb', 'uxth', 'sxtb16', 'uxtb16', 'sxtab', 'sxtah', 'uxtab', 'uxtah',
             'sxtab16', 'uxtab16'):
        acc = n[3] == 'a'
        src = ops[2] if acc else ops[1]
        x = em.rv(ins, src.reg)
        rot = src.shift.value if src.shift.type == SFT_ROR else 0
        if len(ops) > (3 if acc else 2) and ops[-1].type == OP_IMM:
            rot = ops[-1].imm
        if rot:
            x = 'ROR32(%s, %d)' % (x, rot)
        base = n.replace('a', '', 1) if acc else n   # sxtab -> sxtb
        if base == 'sxtb':
            e = '(uint32_t)(int32_t)(int8_t)%s' % x
        elif base == 'sxth':
            e = '(uint32_t)(int32_t)(int16_t)%s' % x
        elif base == 'uxtb':
            e = '(%s & 0xffu)' % x
        elif base == 'uxth':
            e = '(%s & 0xffffu)' % x
        elif base == 'uxtb16':
            e = '(%s & 0x00ff00ffu)' % x
        elif base == 'sxtb16':
            e = '(((uint32_t)(int32_t)(int8_t)%s & 0xffffu) | ((uint32_t)(int8_t)(%s >> 16) << 16))' % (x, x)
        else:
            return None
        if acc:
            a = R(1)
            if base.endswith('16'):
                return ['{ uint32_t x = %s, a = %s; %s = ((a + x) & 0xffffu) | (((a >> 16) + (x >> 16)) << 16); }'
                        % (e, a, W(0))]
            return ['%s = %s + %s;' % (W(0), a, e)]
        return ['%s = %s;' % (W(0), e)]
    if n == 'ubfx' or n == 'sbfx':
        lsb, w = ops[2].imm, ops[3].imm
        if n == 'ubfx':
            mask = (1 << w) - 1
            return ['%s = (%s >> %d) & %s;' % (W(0), R(1), lsb, hx(mask))]
        return ['%s = (uint32_t)((int32_t)(%s << %d) >> %d);' % (W(0), R(1), 32 - lsb - w, 32 - w)]
    if n == 'bfc':
        lsb, w = ops[1].imm, ops[2].imm
        mask = ((1 << w) - 1) << lsb
        return ['%s &= %s;' % (W(0), hx(~mask))]
    if n == 'bfi':
        lsb, w = ops[2].imm, ops[3].imm
        mask = ((1 << w) - 1) << lsb
        return ['%s = (%s & %s) | ((%s << %d) & %s);' % (W(0), R(0), hx(~mask), R(1), lsb, hx(mask))]
    if n in ('pkhbt', 'pkhtb'):
        b = em.rv(ins, ops[2].reg)
        st, amt = ops[2].shift.type, ops[2].shift.value
        if len(ops) > 3 and ops[3].type == OP_IMM:
            amt = ops[3].imm
            st = SFT_LSL if n == 'pkhbt' else SFT_ASR
        if st:
            b, _ = shift_imm(b, st, amt, False)
        elif n == 'pkhtb' and amt == 0 and st == 0:
            pass
        if n == 'pkhbt':
            return ['%s = (%s & 0xffffu) | (%s & 0xffff0000u);' % (W(0), R(1), b)]
        return ['%s = (%s & 0xffff0000u) | (%s & 0xffffu);' % (W(0), R(1), b)]
    if n in ('ssat', 'usat'):
        bits = ops[1].imm
        x = em.rv(ins, ops[2].reg)
        st, amt = ops[2].shift.type, ops[2].shift.value
        if st:
            x, _ = shift_imm(x, st, amt, False)
        if n == 'ssat':
            return ['%s = SSAT_Q((int32_t)%s, %d, &c->q);' % (W(0), x, bits)]
        return ['%s = USAT_Q((int32_t)%s, %d, &c->q);' % (W(0), x, bits)]
    if n in ('ssat16', 'usat16'):
        bits = ops[1].imm
        f = 'SSAT16' if n == 'ssat16' else 'USAT16'
        return ['%s = %s(%s, %d, &c->q);' % (W(0), f, R(2), bits)]
    if n in ('qadd', 'qsub', 'qdadd', 'qdsub'):
        return ['%s = %s32(%s, %s, &c->q);' % (W(0), n.upper(), R(1), R(2))]
    if n == 'sel':
        return ['%s = SEL32(%s, %s, c->ge);' % (W(0), R(1), R(2))]
    if n in ('usad8', 'usada8'):
        if n == 'usad8':
            return ['%s = USAD8(%s, %s);' % (W(0), R(1), R(2))]
        return ['%s = USAD8(%s, %s) + %s;' % (W(0), R(1), R(2), R(3))]
    # parallel add/sub
    for pre in ('uq', 'uh', 'sh', 'q', 's', 'u'):
        if n.startswith(pre):
            rest = n[len(pre):]
            if rest in ('add8', 'sub8', 'add16', 'sub16', 'asx', 'sax'):
                kind = PAR_KIND[pre]
                if rest.endswith('8'):
                    op = 0 if rest.startswith('add') else 1
                    return ['%s = PAR8(%s, %s, %d, %d, &c->ge);' % (W(0), R(1), R(2), op, kind)]
                op = {'add16': 0, 'sub16': 1, 'asx': 2, 'sax': 3}[rest]
                return ['%s = PAR16(%s, %s, %d, %d, &c->ge);' % (W(0), R(1), R(2), op, kind)]
    return None


# ---------------- memory ----------------
LDST = {'ldr': (4, False), 'ldrb': (1, False), 'ldrh': (2, False), 'ldrsb': (1, True), 'ldrsh': (2, True),
        'ldrt': (4, False), 'ldrbt': (1, False), 'ldrht': (2, False), 'ldrsbt': (1, True), 'ldrsht': (2, True),
        'str': (4, False), 'strb': (1, False), 'strh': (2, False), 'strt': (4, False), 'strbt': (1, False),
        'strht': (2, False)}


def mem_index(em, ins, mo):
    """index part of a memory operand ('' if none) -> expression added/subtracted"""
    mem = mo.mem
    if mem.index == 0:
        return None
    x = em.rv(ins, mem.index)
    st, amt = mo.shift.type, mo.shift.value
    if st == 0 and mem.lshift:
        st, amt = SFT_LSL, mem.lshift
    if st:
        x, _ = shift_imm(x, st, amt, False)
    return x


def addr_of(em, ins, mo):
    """address expression for MEM operand (no writeback)."""
    mem = mo.mem
    base = REGMAP[mem.base]
    if base == 15:
        if mem.index == 0:
            return hx((ins.pc & ~3) + mem.disp)
        b = hx(ins.pc & ~3 if ins.thumb else ins.pc)
    else:
        b = em.reg(base)
    idx = mem_index(em, ins, mo)
    if idx is not None:
        neg = mo.subtracted or mem.scale == -1
        return '(%s %s %s)' % (b, '-' if neg else '+', idx)
    if mem.disp:
        return '(%s %s 0x%xu)' % (b, '-' if mem.disp < 0 else '+', abs(mem.disp))
    return b


def post_offset(em, ins, op):
    """post-index offset operand -> signed expression string ('+ x' / '- x')"""
    if op.type == OP_IMM:
        v = op.imm
        neg = op.subtracted
        if v < 0:
            v, neg = -v, not neg
        return ('- ' if neg else '+ ') + '0x%xu' % v
    x = em.rv(ins, op.reg)
    if op.shift.type:
        x, _ = shift_imm(x, op.shift.type, op.shift.value, False)
    return ('- ' if op.subtracted else '+ ') + x


def addr_wb(em, ins, mo, extra):
    """-> (pre_lines, addr_var, wb_lines). Computes address into 'ea' and base writeback."""
    mem = mo.mem
    base = REGMAP[mem.base]
    if ins.cs.post_index or extra is not None:
        L = ['uint32_t ea = %s;' % em.reg(base)]
        if extra is not None:
            return L, 'ea', ['%s = ea %s;' % (em.wreg_n(base), post_offset(em, ins, extra))]
        return L, 'ea', []
    L = ['uint32_t ea = %s;' % addr_of(em, ins, mo)]
    wb = ['%s = ea;' % em.wreg_n(base)] if ins.cs.writeback and base != 15 else []
    return L, 'ea', wb


def emit_ldst(em, ins):
    n = ins.name
    ops = ins.ops
    size, sgn = LDST[n]
    rt = ops[0].reg
    mo = ops[1]
    extra = ops[2] if len(ops) > 2 else None
    # literal constant folding
    if n[0] == 'l' and mo.mem.base == A.ARM_REG_PC and mo.mem.index == 0 and extra is None:
        a = ((ins.pc & ~3) + mo.mem.disp) & 0xffffffff
        if em.im.is_ro(a):
            raw = em.im.read(a, size)
            if raw is not None:
                v = int.from_bytes(raw, 'little')
                if sgn:
                    if v & (1 << (8 * size - 1)):
                        v -= 1 << (8 * size)
                return ['%s = %s;' % (em.wreg(rt), hx(v))]
    pre, ea, wb = addr_wb(em, ins, mo, extra)
    if n[0] == 'l':
        ld = {1: 'LD8', 2: 'LD16', 4: 'LD32'}[size]
        e = '%s(m, ea)' % ld
        if sgn:
            e = '(uint32_t)(int32_t)(int%d_t)%s' % (8 * size, e)
        return ['{ ' + ' '.join(pre + ['uint32_t v = %s;' % e] + wb + ['%s = v;' % em.wreg(rt)]) + ' }']
    st = {1: 'ST8', 2: 'ST16', 4: 'ST32'}[size]
    return ['{ ' + ' '.join(pre + ['%s(m, ea, %s);' % (st, em.rv(ins, rt))] + wb) + ' }']


def emit_ldstd(em, ins):
    n = ins.name
    ops = ins.ops
    r1, r2 = ops[0].reg, ops[1].reg
    mo = ops[2]
    extra = ops[3] if len(ops) > 3 else None
    pre, ea, wb = addr_wb(em, ins, mo, extra)
    if n == 'ldrd':
        return ['{ ' + ' '.join(pre + ['uint32_t v1 = LD32(m, ea), v2 = LD32(m, ea + 4);'] + wb +
                                ['%s = v1; %s = v2;' % (em.wreg(r1), em.wreg(r2))]) + ' }']
    return ['{ ' + ' '.join(pre + ['ST32(m, ea, %s); ST32(m, ea + 4, %s);' % (em.rv(ins, r1), em.rv(ins, r2))] +
                            wb) + ' }']


def emit_excl(em, ins):
    n = ins.name
    ops = ins.ops
    if n == 'clrex':
        return ['c->excl_valid = 0;']
    sz = {'': 4, 'b': 1, 'h': 2, 'd': 8}[n[5:]]
    if n.startswith('ldrex'):
        mo = ops[-1]
        a = addr_of(em, ins, mo)
        if sz == 8:
            return ['{ uint32_t ea = %s; uint64_t v = LD64(m, ea); c->excl_addr = ea; c->excl_valid = 1; exv = v; '
                    '%s = (uint32_t)v; %s = (uint32_t)(v >> 32); }' % (a, em.wreg(ops[0].reg), em.wreg(ops[1].reg))]
        ld = {1: 'LD8', 2: 'LD16', 4: 'LD32'}[sz]
        return ['{ uint32_t ea = %s; uint32_t v = %s(m, ea); c->excl_addr = ea; c->excl_valid = 1; exv = v; %s = v; }'
                % (a, ld, em.wreg(ops[0].reg))]
    # strex rd, rt, [rn]  /  strexd rd, rt, rt2, [rn]
    mo = ops[-1]
    a = addr_of(em, ins, mo)
    if sz == 8:
        v = '(((uint64_t)%s << 32) | %s)' % (em.rv(ins, ops[2].reg), em.rv(ins, ops[1].reg))
        return ['{ uint32_t ea = %s; %s = STREX64(c, m, ea, exv, %s); }' % (a, em.wreg(ops[0].reg), v)]
    f = {1: 'STREX8', 2: 'STREX16', 4: 'STREX32'}[sz]
    return ['{ uint32_t ea = %s; %s = %s(c, m, ea, (uint32_t)exv, %s); }' % (a, em.wreg(ops[0].reg), f,
                                                                           em.rv(ins, ops[1].reg))]


def ldm_regs(ins):
    n = ins.name
    ops = ins.ops
    if n in ('push', 'pop'):
        return 13, [REGMAP[o.reg] for o in ops], True
    return REGMAP[ops[0].reg], [REGMAP[o.reg] for o in ops[1:]], bool(ins.cs.writeback)


def emit_ldm_stm(em, ins, skip_pc=True):
    """ldm/stm/push/pop. PC in a load list is loaded into the C local 'npc' (caller handles the jump)."""
    n = ins.name
    base, regs, wb = ldm_regs(ins)
    cnt = len(regs)
    if n == 'push':
        mode, load = 'db', False
    elif n == 'pop':
        mode, load = 'ia', True
    else:
        load = n.startswith('ldm')
        mode = n[3:] or 'ia'
    start = {'ia': '%s', 'ib': '%s + 4', 'db': '%s - ' + str(4 * cnt), 'da': '%s - ' + str(4 * cnt - 4)}[mode]
    newb = {'ia': '%s + ' + str(4 * cnt), 'ib': '%s + ' + str(4 * cnt), 'db': '%s - ' + str(4 * cnt),
            'da': '%s - ' + str(4 * cnt)}[mode]
    b = em.reg(base)
    L = ['uint32_t ea = %s;' % (start % b)]
    if load:
        for i, r in enumerate(regs):
            if r == 15:
                L.append('npc = LD32(m, ea + %d);' % (4 * i))
            else:
                L.append('%s = LD32(m, ea + %d);' % (em.wreg_n(r), 4 * i))
        if wb and base not in regs:
            L.append('%s = %s;' % (em.wreg_n(base), _newbase(mode, cnt)))
    else:
        for i, r in enumerate(regs):
            L.append('ST32(m, ea + %d, %s);' % (4 * i, em.rv_n(ins, r)))
        if wb:
            L.append('%s = %s;' % (em.wreg_n(base), _newbase(mode, cnt)))
    return ['{ ' + ' '.join(L) + ' }']


def _newbase(mode, cnt):
    # expressed relative to ea (start address)
    return {'ia': 'ea + %d' % (4 * cnt), 'ib': 'ea + %d' % (4 * cnt - 4), 'db': 'ea', 'da': 'ea - 4'}[mode]


def emit_sys(em, ins):
    n = ins.name
    s = ins.cs.op_str.replace(' ', '')
    ops = ins.ops
    if n == 'mrc':
        if s.startswith('p15,#0,') and s.endswith(',c13,c0,#3'):
            r = [o for o in ops if o.type == OP_REG][0]
            return ['%s = c->tls;' % em.wreg(r.reg)]
        return None
    if n == 'mrs':
        if 'apsr' in s or 'cpsr' in s:
            return ['%s = (fn << 31) | (fz << 30) | (fc << 29) | (fv << 28) | (c->q << 27) | (c->ge << 16) | 0x10u;'
                    % em.wreg(ops[0].reg)]
        return None
    if n == 'msr':
        r = em.rv(ins, ops[-1].reg) if ops[-1].type == OP_REG else hx(ops[-1].imm)
        L = ['uint32_t x = %s;' % r]
        lo = s.lower()
        if 'nzcvq' in lo or lo.startswith('apsr,') or lo.startswith('cpsr_f') or lo.startswith('cpsr_fc') \
                or 'cpsr_fs' in lo or lo.startswith('apsr_nzcv'):
            L.append('fn = x >> 31; fz = (x >> 30) & 1; fc = (x >> 29) & 1; fv = (x >> 28) & 1;')
            if 'nzcvq' in lo or lo.startswith('apsr,') or 'cpsr_f' in lo:
                L.append('c->q = (x >> 27) & 1;')
        if lo.endswith('g') or 'nzcvqg' in lo or 'cpsr_fs' in lo or '_g,' in lo or 'apsr_g' in lo or \
                lo.startswith('apsr,'):
            L.append('c->ge = (x >> 16) & 15;')
        if len(L) == 1:
            return None
        return ['{ ' + ' '.join(L) + ' }']
    return None


ARITH = {'add', 'adc', 'sub', 'sbc', 'rsb', 'rsc', 'cmp', 'cmn'}
LOGICS = {'and', 'orr', 'eor', 'bic', 'orn', 'tst', 'teq', 'mov', 'mvn'}
MULS = {'mul', 'mla', 'mls', 'umull', 'smull', 'umlal', 'smlal', 'umaal', 'sdiv', 'udiv',
        'smulbb', 'smulbt', 'smultb', 'smultt', 'smlabb', 'smlabt', 'smlatb', 'smlatt', 'smulwb', 'smulwt',
        'smlawb', 'smlawt', 'smlalbb', 'smlalbt', 'smlaltb', 'smlaltt', 'smuad', 'smuadx', 'smusd', 'smusdx',
        'smlad', 'smladx', 'smlsd', 'smlsdx', 'smlald', 'smlaldx', 'smlsld', 'smlsldx', 'smmul', 'smmulr',
        'smmla', 'smmlar', 'smmls', 'smmlsr'}
NOPS = {'nop', 'hint', 'it', 'pld', 'pldw', 'pli', 'wfi', 'sev', 'dbg'}


def emit(ins, em):
    n = ins.name
    if n in NOPS:
        return []
    if n in ('yield', 'wfe'):
        return ['GYIELD();']
    if n in ('dmb', 'dsb', 'isb'):
        return ['GFENCE();']
    if n in ARITH:
        return emit_arith(em, ins, n)
    if n in LOGICS:
        return emit_logic(em, ins)
    if n in ('lsl', 'lsr', 'asr', 'ror', 'rrx'):
        return emit_shift_insn(em, ins)
    if n in MULS:
        return emit_mul(em, ins)
    if n in LDST:
        return emit_ldst(em, ins)
    if n in ('ldrd', 'strd'):
        return emit_ldstd(em, ins)
    if n.startswith('ldrex') or n.startswith('strex') or n == 'clrex':
        return emit_excl(em, ins)
    if n in ('push', 'pop', 'ldm', 'ldmia', 'ldmib', 'ldmda', 'ldmdb', 'stm', 'stmia', 'stmib', 'stmda', 'stmdb'):
        return emit_ldm_stm(em, ins)
    if n in ('mrc', 'mrs', 'msr'):
        return emit_sys(em, ins)
    return emit_misc(em, ins)


# ---------------- flag use/def for liveness ----------------
COND_USE = {0: Z, 1: Z, 2: C, 3: C, 4: N, 5: N, 6: V, 7: V, 8: C | Z, 9: C | Z, 10: N | V, 11: N | V,
            12: Z | N | V, 13: Z | N | V, 14: 0}


def flag_use_def(ins, fp=None):
    """-> (use, def) bitmasks for NZCV, excluding the condition-code use (added by caller)."""
    n = ins.name
    use = 0
    d = 0
    ops = ins.ops
    if n in ('adc', 'sbc', 'rsc', 'rrx'):
        use |= C
    for o in ops:
        if o.type == OP_REG and o.shift.type in (SFT_RRX, A.ARM_SFT_RRX_REG):
            use |= C
    if n == 'mrs':
        use |= N | Z | C | V
    if ins.cs.mnemonic[0] == 'v':
        if fp is not None and hasattr(fp, 'writes_flags'):
            try:
                if fp.writes_flags(ins.cs):
                    d |= N | Z | C | V
            except Exception:
                pass
        elif ins.cs.mnemonic.startswith('vmrs') and 'apsr_nzcv' in ins.cs.op_str.lower():
            d |= N | Z | C | V
        return use, d
    if n == 'msr':
        return use, N | Z | C | V
    if not ins.setflags:
        return use, d
    if n in ARITH:
        return use, N | Z | C | V
    if n in LOGICS or n in ('lsl', 'lsr', 'asr', 'ror', 'rrx'):
        d = N | Z
        # carry: does it produce a carry out?
        if n in ('lsl', 'lsr', 'asr', 'ror', 'rrx'):
            d |= C
            if len(ops) == 2 and ops[1].type == OP_REG and ops[1].shift.type == 0 and n != 'rrx':
                use |= C    # register amount may be 0
            elif len(ops) == 3 and ops[2].type == OP_REG:
                use |= C
            elif len(ops) == 2 and ops[1].shift.type in REGSFT:
                use |= C
            elif n == 'lsl' and len(ops) == 3 and ops[2].type == OP_IMM and ops[2].imm == 0:
                d &= ~C
        else:
            o2 = ops[-1]
            if len(ops) >= 3 and o2.type == OP_IMM and ops[-2].type == OP_IMM:
                if o2.imm & 31:
                    d |= C
            elif o2.type == OP_IMM:
                if imm_carry(ins, o2.imm & 0xffffffff) is not None:
                    d |= C
            elif o2.type == OP_REG and o2.shift.type:
                if o2.shift.type in REGSFT:
                    d |= C
                    use |= C
                elif not (o2.shift.type == SFT_LSL and o2.shift.value == 0) and \
                        not (o2.shift.type == SFT_ROR and o2.shift.value & 31 == 0):
                    d |= C
        return use, d
    if n in ('mul', 'mla', 'umull', 'smull', 'umlal', 'smlal'):
        return use, N | Z
    return use, d
