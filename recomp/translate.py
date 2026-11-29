"""Per-function C emission: control flow, conditions/IT, calls, flag liveness, symbolic compare folding."""
import collections
import re
from capstone import arm as A
from cfg import REGMAP, is_return_like, writes_pc, target_imm
import ops_int
from ops_int import N, Z, C, V, COND_USE, hx

try:
    import ops_fp
except Exception:          # plugin missing or broken -> every FP insn is unsupported
    ops_fp = None

REGNAMES = ['r0', 'r1', 'r2', 'r3', 'r4', 'r5', 'r6', 'r7', 'r8', 'r9', 'r10', 'r11', 'r12', 'sp', 'lr']
ALLF = N | Z | C | V

COND_EXPR = {0: 'fz', 1: '!fz', 2: 'fc', 3: '!fc', 4: 'fn', 5: '!fn', 6: 'fv', 7: '!fv',
             8: '(fc && !fz)', 9: '(!fc || fz)', 10: '(fn == fv)', 11: '(fn != fv)',
             12: '(!fz && fn == fv)', 13: '(fz || fn != fv)'}
SYM_SUB = {0: '(ca == cb)', 1: '(ca != cb)', 2: '(ca >= cb)', 3: '(ca < cb)', 4: '((int32_t)(ca - cb) < 0)',
           5: '((int32_t)(ca - cb) >= 0)', 8: '(ca > cb)', 9: '(ca <= cb)', 10: '((int32_t)ca >= (int32_t)cb)',
           11: '((int32_t)ca < (int32_t)cb)', 12: '((int32_t)ca > (int32_t)cb)', 13: '((int32_t)ca <= (int32_t)cb)'}
SYM_ADD = {0: '(ca + cb == 0)', 1: '(ca + cb != 0)', 2: '(ca + cb < ca)', 3: '(ca + cb >= ca)',
           4: '((int32_t)(ca + cb) < 0)', 5: '((int32_t)(ca + cb) >= 0)'}
SYM_RES = {0: '(ca == 0)', 1: '(ca != 0)', 4: '((int32_t)ca < 0)', 5: '((int32_t)ca >= 0)'}
SYM_TABLE = {'sub': SYM_SUB, 'add': SYM_ADD, 'res': SYM_RES}

FP_NAMES_EXTRA = ('vmrs', 'vmsr')


def is_fp(ins):
    return ins.cs.mnemonic.startswith('v')


class Unsupported(Exception):
    pass


NO_DST = {'cmp', 'cmn', 'tst', 'teq', 'push', 'b', 'bl', 'blx', 'bx', 'cbz', 'cbnz', 'tbb', 'tbh', 'msr', 'mcr',
          'vmsr', 'pld', 'pli', 'pldw', 'it'}


def reg_writes(ins):
    """bitmask of core registers (0..14) possibly written by ins (conservative)."""
    m = 0
    try:
        _, w = ins.cs.regs_access()
        for r in w:
            k = REGMAP.get(r)
            if k is not None:
                m |= 1 << k
    except Exception:
        return 0x7fff
    ops = ins.ops
    for i, o in enumerate(ops):
        if o.type == A.ARM_OP_MEM and i + 1 < len(ops):    # post-indexed form ([rn], off): capstone omits wb
            k = REGMAP.get(o.mem.base)
            if k is not None:
                m |= 1 << k
        if o.type == A.ARM_OP_REG and (o.access & 2):
            k = REGMAP.get(o.reg)
            if k is not None:
                m |= 1 << k
        if o.type == A.ARM_OP_MEM and (ins.cs.writeback or ins.cs.post_index):
            k = REGMAP.get(o.mem.base)
            if k is not None:
                m |= 1 << k
    n = ins.name
    # conservative: first register operand is a destination for nearly everything that is not a store/compare
    if ops and ops[0].type == A.ARM_OP_REG and not (n.startswith('st') or n in NO_DST):
        k = REGMAP.get(ops[0].reg)
        if k is not None:
            m |= 1 << k
    if n in ('mrc', 'mrs', 'vmrs', 'vmov', 'ldrd', 'ldrexd', 'umull', 'smull', 'umlal', 'smlal', 'umaal') or             n.startswith('smlal') or n.startswith('smlsl') or ins.cs.mnemonic.startswith('vmov'):
        for o in ops:
            if o.type == A.ARM_OP_REG:
                k = REGMAP.get(o.reg)
                if k is not None and not (n == 'vmov' and False):
                    m |= 1 << k
    if n in ('pop', 'push'):
        m |= 1 << 13
    if n == 'pop' or n.startswith('ldm'):
        for o in ins.ops:
            if o.type == A.ARM_OP_REG:
                m |= 1 << REGMAP[o.reg]
    if n in ('bl', 'blx'):
        m |= 1 << 14
    return m & 0x7fff


class FnEmitter:
    def __init__(self, tr, f):
        self.tr = tr
        self.im = tr.im
        self.f = f
        self.thumb = f.thumb
        self.mem = 'm'
        self._tmp = 0
        self.need = 0
        self.cur = None
        self.refs = set()
        self.uses_exv = False
        self.spill_mask = 0x7fff
        self.uses_sym = False
        self.unsupported = collections.Counter()
        self.ntrans = 0
        self.nunsup = 0

    # ---------------- helpers for ops / plugin ----------------
    def reg(self, n):
        if n == 15:
            raise Unsupported('pc as lvalue')
        return REGNAMES[n]

    def reg_id(self, csreg):
        return self.reg(REGMAP[csreg])

    def wreg(self, csreg):
        n = REGMAP[csreg]
        return 'npc' if n == 15 else REGNAMES[n]

    def wreg_n(self, n):
        return 'npc' if n == 15 else REGNAMES[n]

    def rv(self, ins, csreg, adr=False):
        n = REGMAP[csreg]
        if n == 15:
            if ins.thumb and adr:
                return hx((ins.addr + 4) & ~3)
            return hx(ins.pc)
        return REGNAMES[n]

    def rv_n(self, ins, n):
        if n == 15:
            return hx(ins.pc)
        return REGNAMES[n]

    def tmp(self):
        self._tmp += 1
        return 't%d' % self._tmp

    def pc_value(self, insn):
        return insn.address + (4 if self.thumb else 8)

    def addr_expr(self, op):
        return ops_int.addr_of(self, self.cur, op)

    def writeback(self, insn, op, nbytes):
        mem = op.mem
        base = REGMAP[mem.base]
        ops = insn.operands
        if not insn.writeback:
            return []
        if insn.post_index and len(ops) > 0 and ops[-1].type in (A.ARM_OP_IMM, A.ARM_OP_REG) and ops[-1] is not op:
            last = ops[-1]
            if last.type == A.ARM_OP_REG and last.reg != mem.base:
                return ['%s = %s %s;' % (self.wreg_n(base), self.wreg_n(base), ops_int.post_offset(self, self.cur, last))]
            if last.type == A.ARM_OP_IMM:
                return ['%s = %s %s;' % (self.wreg_n(base), self.wreg_n(base), ops_int.post_offset(self, self.cur, last))]
        if mem.disp:
            return ['%s = %s;' % (self.wreg_n(base), ops_int.addr_of(self, self.cur, op))]
        return ['%s += %du;' % (self.wreg_n(base), nbytes)]

    def flags_dst(self):
        return {'n': 'fn', 'z': 'fz', 'c': 'fc', 'v': 'fv'}

    # symbolic compare support
    def sym_wanted(self, ins):
        return ins.addr in self.sym_used

    def symsave(self, ins, L, a, b, d):
        if ins.addr not in self.sym_used:
            return
        kind = self.sym_kind[ins.addr]
        if kind == 'res':
            L.append('ca = %s;' % d)
        else:
            L.append('ca = %s; cb = %s;' % (a, b))
        self.uses_sym = True

    # ---------------- analysis ----------------
    def classify(self, ins):
        f = self.f
        n = ins.name
        if n == 'b':
            return 'b'
        if n in ('cbz', 'cbnz'):
            return 'cb'
        if n == 'bl':
            return 'call'
        if n == 'blx':
            return 'call' if ins.ops[0].type == A.ARM_OP_IMM or ins.addr in f.const_calls else 'callr'
        if n in ('tbb', 'tbh'):
            return 'tb'
        if n == 'bx':
            return 'ret' if is_return_like(ins) else 'bxr'
        if n in ('udf', 'bkpt'):
            return 'stop'
        if n == 'svc':
            return 'svc'
        if writes_pc(ins):
            return 'ret' if is_return_like(ins) else 'pcw'
        return 'plain'

    def analyze(self):
        f = self.f
        self.order = sorted(f.insns)
        order = self.order
        insns = f.insns
        exit_live = ALLF if self.tr.test_mode else 0
        self.kind = {}
        succ = {}
        use = {}
        dfn = {}
        labels = set(f.labels)
        for i, a in enumerate(order):
            ins = insns[a]
            k = self.classify(ins)
            self.kind[a] = k
            s = []
            ex = False
            cond = ins.cond != 14
            nxt = ins.next
            fall = True
            if k == 'b':
                t = target_imm(ins)
                if t in insns and t not in f.tailcalls_noaddr:
                    s.append(t)
                else:
                    ex = True
                fall = cond
            elif k == 'cb':
                t = ins.ops[1].imm & 0xffffffff
                if t in insns and t not in f.tailcalls_noaddr:
                    s.append(t)
                else:
                    ex = True
            elif k == 'tb':
                tg = f.switches.get(a, [])
                s += [t for t in tg if t in insns]
                ex = True
                fall = False
            elif k in ('ret', 'bxr', 'stop'):
                ex = True
                fall = cond
            elif k == 'pcw':
                tg = f.switches.get(a)
                if tg:
                    s += [t & ~1 for t in tg if (t & ~1) in insns]
                ex = True
                fall = cond
            if fall:
                if nxt in insns:
                    s.append(nxt)
                else:
                    ex = True
            succ[a] = s
            u, d = ops_int.flag_use_def(ins, ops_fp)
            if k in ('call', 'callr', 'svc'):
                d |= ALLF
            use[a] = (u, COND_USE[ins.cond] if cond else 0, ex)
            dfn[a] = d
        self.succ = succ
        # ---- symbolic compare pass (straight-line) ----
        self.sym_kind = {}
        self.sym_used = set()
        self.sym_src = {}   # consumer addr -> setter addr
        cur = None
        prev = None
        for a in order:
            ins = insns[a]
            if a in labels or prev is None or insns[prev].next != a or self.kind[prev] not in ('plain', 'call', 'callr', 'svc', 'b', 'cb') \
                    or (self.kind[prev] == 'b' and insns[prev].cond == 14):
                cur = None
            prev = a
            cond = ins.cond
            if cond != 14 and cur is not None and cond in SYM_TABLE[self.sym_kind[cur]]:
                self.sym_src[a] = cur
                self.sym_used.add(cur)
            if dfn[a]:
                cur = None
                if cond == 14 and ins.setflags and self.kind[a] == 'plain':
                    nm = ins.name
                    if nm in ('cmp', 'sub'):
                        self.sym_kind[a] = 'sub'
                        cur = a
                    elif nm in ('cmn', 'add'):
                        self.sym_kind[a] = 'add'
                        cur = a
                    elif nm in ('tst', 'teq', 'and', 'orr', 'eor', 'bic', 'orn', 'mov', 'mvn', 'lsl', 'lsr', 'asr',
                                'ror'):
                        self.sym_kind[a] = 'res'
                        cur = a
                    # rsb/adc/... -> no symbolic
                    if nm in ('sub', 'add', 'cmp', 'cmn') and len(ins.ops) >= 2 and \
                            any(o.type == A.ARM_OP_REG and o.reg == A.ARM_REG_PC for o in ins.ops):
                        cur = None
        # ---- flag liveness (backward, iterative) ----
        live_in = {a: 0 for a in order}
        live_out = {a: 0 for a in order}
        changed = True
        rev = order[::-1]
        while changed:
            changed = False
            for a in rev:
                u, cu, ex = use[a]
                lo = exit_live if ex else 0
                for s in succ[a]:
                    lo |= live_in[s]
                if a in self.sym_src:
                    cu = 0
                d = dfn[a]
                if insns[a].cond != 14:
                    li = u | cu | lo
                else:
                    li = u | cu | (lo & ~d)
                live_out[a] = lo
                if li != live_in[a]:
                    live_in[a] = li
                    changed = True
        self.live_out = live_out
        self.live_in = live_in
        self.dfn = dfn
        # ---- dirty registers (forward may-analysis): spill only locals that differ from c->r ----
        wr = {a: reg_writes(insns[a]) for a in order}
        preds = collections.defaultdict(list)
        for a in order:
            for s in succ[a]:
                preds[s].append(a)
        din = {a: 0 for a in order}
        dout = {a: 0 for a in order}
        changed = True
        while changed:
            changed = False
            for a in order:
                x = 0
                for p in preds[a]:
                    x |= dout[p]
                o = x | wr[a]
                if self.kind[a] in ('call', 'callr', 'svc') and insns[a].cond == 14:
                    o = 0
                if x != din[a] or o != dout[a]:
                    din[a] = x
                    dout[a] = o
                    changed = True
        self.din = din
        self.wr = wr

    # ---------------- emission ----------------
    def label(self, a):
        self.refs.add(a)
        return 'L_%08x' % a

    def spill(self, extra=0):
        mask = self.spill_mask | extra
        if self.tr.full_spill:
            mask = 0x7fff
        parts = ['c->r[%d] = %s;' % (i, REGNAMES[i]) for i in range(15) if mask >> i & 1]
        L = [' '.join(parts)] if parts else []
        return L + (['SPILL_FLAGS();'] if self.tr.test_mode else [])

    def reload(self, live):
        L = ['RELOAD_ALL();']
        if live:
            parts = []
            if live & N:
                parts.append('fn = c->n;')
            if live & Z:
                parts.append('fz = c->z;')
            if live & C:
                parts.append('fc = c->c;')
            if live & V:
                parts.append('fv = c->v;')
            L.append(' '.join(parts))
        return L

    def call_target(self, t, is_call=False):
        """C call statement for a direct call/tail call to t (with thumb bit)"""
        a = t & ~1
        imp = self.tr.imports.get(a)
        if imp is not None and is_call and imp['nid'] == 0x50b326ce:
            return 'RT_GUEST_SETJMP(c); /* setjmp (runs in this frame; see runtime/core/rt_setjmp.h) */'
        if imp is not None:
            nm = imp.get('name') or ''
            return 'rt_import(c, 0x%08xu); /* %s */' % (imp['nid'], nm)
        if a in self.tr.funcs:
            self.tr.callees.add(a)
            return 'f_%08x(c);' % a
        return 'rt_call(c, 0x%08xu);' % t

    def exit_ret(self, var):
        return self.spill() + ['if (G_UNLIKELY(%s != ret_lr)) rt_bad_return(c, %s);' % (var, var), 'return;']

    def exit_ind(self, var):
        return self.spill() + ['if (%s == ret_lr) return;' % var, 'rt_call(c, %s);' % var, 'return;']

    def tail(self, t):
        return self.spill() + [self.call_target(t), 'return;']

    def goto_or_tail(self, t):
        f = self.f
        if t in f.insns and t not in f.tailcalls_noaddr:
            return ['goto %s;' % self.label(t)]
        tt = t | (1 if f.thumb else 0)
        for x in f.tailcalls:
            if x & ~1 == t:
                tt = x
        return self.tail(tt)

    def cond_expr(self, ins):
        a = ins.addr
        if a in self.sym_src:
            setter = self.sym_src[a]
            return SYM_TABLE[self.sym_kind[setter]][ins.cond]
        return COND_EXPR[ins.cond]

    def trap(self, ins, why):
        self.nunsup += 1
        self.unsupported[why] += 1
        txt = ('%s %s' % (ins.cs.mnemonic, ins.cs.op_str)).replace('*/', '* /')
        return self.spill() + ['rt_trap(c, 0x%08xu); /* unsupported: %s */' % (ins.addr, txt)] + \
            self.reload(self.live_out[ins.addr])

    def emit_body(self, ins):
        """returns list of C lines for one instruction, including its condition wrapper."""
        k = self.kind[ins.addr]
        f = self.f
        a = ins.addr
        cond = ins.cond != 14
        ce = self.cond_expr(ins) if cond else None
        self.cur = ins
        self.need = self.dfn[a] & self.live_out[a]
        self.spill_mask = self.din[a] | self.wr[a]
        L = None
        if k == 'b':
            t = target_imm(ins)
            body = self.goto_or_tail(t)
            if cond:
                if len(body) == 1:
                    return ['if (%s) %s' % (ce, body[0])]
                return ['if (%s) {' % ce] + body + ['}']
            return body
        if k == 'cb':
            r = self.rv(ins, ins.ops[0].reg)
            t = ins.ops[1].imm & 0xffffffff
            body = self.goto_or_tail(t)
            e = '%s %s 0' % (r, '==' if ins.name == 'cbz' else '!=')
            if len(body) == 1:
                return ['if (%s) %s' % (e, body[0])]
            return ['if (%s) {' % e] + body + ['}']
        if k == 'call':
            if ins.name == 'blx' and ins.ops[0].type != A.ARM_OP_IMM:
                t = f.const_calls[a]
            elif ins.name == 'blx':
                t = target_imm(ins) | (0 if f.thumb else 1)
            else:
                t = target_imm(ins) | (1 if f.thumb else 0)
            ret = ins.next | (1 if f.thumb else 0)
            L = ['lr = %s;' % hx(ret)] + self.spill(1 << 14) + [self.call_target(t, True)] + self.reload(self.live_out[a])
        elif k == 'callr':
            r = self.rv(ins, ins.ops[0].reg)
            ret = ins.next | (1 if f.thumb else 0)
            L = ['npc = %s;' % r, 'lr = %s;' % hx(ret)] + self.spill(1 << 14) + ['rt_call(c, npc);'] + \
                self.reload(self.live_out[a])
        elif k == 'svc':
            L = self.spill() + ['rt_trap(c, 0x%08xu); /* %s %s */' % (a, ins.cs.mnemonic, ins.cs.op_str)] + \
                self.reload(self.live_out[a])
        elif k == 'stop':
            L = self.spill() + ['rt_trap(c, 0x%08xu); /* %s %s */' % (a, ins.cs.mnemonic, ins.cs.op_str), 'return;']
        elif k == 'ret':
            if ins.name == 'bx' or ins.name == 'mov':
                L = self.exit_ret('lr')
            else:
                L = self._ops(ins)
                if L is None:
                    return self.trap(ins, ins.name)
                L = L + self.exit_ret('npc')
        elif k == 'bxr':
            if a in f.const_calls:
                L = self.tail(f.const_calls[a])
            else:
                L = ['npc = %s;' % self.rv(ins, ins.ops[0].reg)] + self.exit_ind('npc')
        elif k == 'tb':
            L = self.emit_tb(ins)
        elif k == 'pcw':
            L = self._ops(ins)
            if L is None:
                return self.trap(ins, ins.name + '(pc)')
            tg = f.switches.get(a)
            if tg:
                L.append('switch (npc & ~1u) {')
                for t in sorted(set(x & ~1 for x in tg)):
                    if t in f.insns:
                        L.append('case %s: goto %s;' % (hx(t), self.label(t)))
                L.append('default: break;')
                L.append('}')
            L += self.exit_ind('npc')
        else:
            L = self._ops(ins)
            if L is None:
                return self.trap(ins, ins.name)
        self.ntrans += 1
        if cond:
            return ['if (%s) {' % ce] + L + ['}']
        return L

    def _ops(self, ins):
        try:
            if is_fp(ins):
                if ops_fp is None:
                    return None
                r = ops_fp.emit(ins.cs, self)
                return list(r) if r is not None else None
            r = ops_int.emit(ins, self)
            if r is not None and any('exv' in x for x in r):
                self.uses_exv = True
            return r
        except Unsupported:
            return None
        except (AssertionError, KeyError, IndexError, NotImplementedError, AttributeError, TypeError) as e:
            self.unsupported['error:%s:%s' % (ins.name, type(e).__name__)] += 0
            return None

    def emit_tb(self, ins):
        f = self.f
        mem = ins.ops[0].mem
        idx = self.rv(ins, mem.index)
        tg = f.switches.get(ins.addr)
        base = ins.addr + 4
        L = []
        unordered = ins.addr in f.switch_unordered
        if tg and not unordered:
            L.append('switch (%s) {' % idx)
            for i, t in enumerate(tg):
                L.append('case %d: goto %s;' % (i, self.label(t)))
            L.append('default: break;')
            L.append('}')
        if ins.name == 'tbb':
            L.append('npc = 0x%xu + 2u * LD8(m, 0x%xu + %s);' % (base | 1, base, idx))
        else:
            L.append('npc = 0x%xu + 2u * LD16(m, 0x%xu + 2u * %s);' % (base | 1, base, idx))
        if tg and unordered:
            L.append('switch (npc & ~1u) {')
            for t in sorted(set(tg)):
                if t in f.insns:
                    L.append('case %s: goto %s;' % (hx(t), self.label(t)))
            L.append('default: break;')
            L.append('}')
        return L + self.exit_ind('npc')

    def run(self):
        f = self.f
        self.analyze()
        body = []
        order = self.order
        for i, a in enumerate(order):
            ins = f.insns[a]
            lines = self.emit_body(ins)
            # fallthrough handling
            k = self.kind[a]
            can_fall = (ins.cond != 14) or k in ('plain', 'call', 'callr', 'svc', 'cb')
            if k == 'tb':
                can_fall = False
            if k == 'b' and ins.cond == 14:
                can_fall = False
            if k in ('ret', 'bxr', 'pcw', 'stop') and ins.cond == 14:
                can_fall = False
            tail = []
            if can_fall:
                nxt = ins.next
                nexta = order[i + 1] if i + 1 < len(order) else None
                if a in f.fallthrough:
                    tail = self.tail(f.fallthrough[a])
                elif nxt in f.insns:
                    if nexta != nxt:
                        tail = ['goto %s;' % self.label(nxt)]
                else:
                    tail = self.spill() + ['rt_trap(c, 0x%08xu); /* decode failure / fell off */' % nxt, 'return;']
            body.append((a, lines + tail))
        # Spin-wait protection: a backward branch whose loop body (linear region) contains no call/import/helper
        # call can be turned by the C compiler into an infinite loop with the loads hoisted out (guest code that
        # waits for another thread to change memory, e.g. Havok `while (job->state != 2);`). Mark such back-edges
        # with GSPIN(): a compiler memory barrier (forces reloads) + bounded spin then host yield/backoff.
        pos = {a: i for i, (a, _) in enumerate(body)}
        self.uses_spin = False
        for i, (a, lines) in enumerate(body):
            for j, ln in enumerate(lines):
                mm = re.search(r'goto L_([0-9a-f]{8});', ln)
                if not mm:
                    continue
                t = int(mm.group(1), 16)
                if t not in pos or pos[t] > i:
                    continue
                region = [x for _, ls in body[pos[t]:i + 1] for x in ls]
                if any(re.search(r'\bf_[0-9a-f]{8}\(|rt_[a-z_]+\(|RELOAD_ALL|RT_GUEST_SETJMP', x) for x in region):
                    continue
                if not any(re.search(r'\bLDF?(8|16|32|64)\(', x) for x in region):
                    continue    # no memory read in the loop: nothing the compiler could hoist
                if any(re.search(r'\bST(8|16|32|64)\(|\bSTF(32|64)\(|STREX|\bW(8|16|32|64)\(', x) for x in region):
                    lines[j] = ln.replace('goto L_%s;' % mm.group(1), '{ GBARRIER(); goto L_%s; }' % mm.group(1))
                else:
                    lines[j] = ln.replace('goto L_%s;' % mm.group(1), '{ GSPIN(spin); goto L_%s; }' % mm.group(1))
                    self.uses_spin = True
        out = []
        fname = 'f_%08x' % f.addr
        out.append('void %s(GuestCtx *c) {' % fname)
        out.append('    uint8_t *const m = c->mem;')
        out.append('    uint32_t r0 = c->r[0], r1 = c->r[1], r2 = c->r[2], r3 = c->r[3], r4 = c->r[4], r5 = c->r[5], '
                   'r6 = c->r[6], r7 = c->r[7];')
        out.append('    uint32_t r8 = c->r[8], r9 = c->r[9], r10 = c->r[10], r11 = c->r[11], r12 = c->r[12], '
                   'sp = c->r[13], lr = c->r[14];')
        li = self.live_in[f.addr] if f.addr in self.live_in else 0
        if self.tr.test_mode:
            li = ALLF
        out.append('    uint32_t fn = %s, fz = %s, fc = %s, fv = %s;' % (
            'c->n' if li & N else '0', 'c->z' if li & Z else '0', 'c->c' if li & C else '0',
            'c->v' if li & V else '0'))
        out.append('    uint32_t npc = 0; const uint32_t ret_lr = lr;')
        if self.uses_sym:
            out.append('    uint32_t ca = 0, cb = 0;')
        if self.uses_exv:
            out.append('    uint64_t exv = 0;')
        out.append('    (void)npc; (void)fn; (void)fz; (void)fc; (void)fv;')
        if self.uses_spin:
            out.append('    uint32_t spin = 0;')
        if order and order[0] != f.addr:
            out.append('    goto %s;' % self.label(f.addr))
        for a, lines in body:
            if a in self.refs:
                out.append('L_%08x:;' % a)
            for ln in lines:
                out.append('    ' + ln)
        if not order:
            out += ['    ' + x for x in self.spill()] + ['    rt_trap(c, 0x%08xu); return;' % f.addr]
        out.append('}')
        return out


class Translator:
    def __init__(self, im, funcs, imports, builder, test_mode=False):
        self.im = im
        self.funcs = funcs          # addr -> thumb
        self.imports = imports      # stub addr -> dict
        self.cb = builder
        self.test_mode = test_mode
        self.full_spill = False
        self.callees = set()
        self.unsupported = collections.Counter()
        self.ntrans = 0
        self.nunsup = 0

    def translate(self, addr, thumb, f=None):
        if f is None:
            f = self.cb.build(addr, thumb)
        f.tailcalls_noaddr = {t & ~1 for t in f.tailcalls}
        em = FnEmitter(self, f)
        lines = em.run()
        self.unsupported.update(em.unsupported)
        self.ntrans += em.ntrans
        self.nunsup += em.nunsup
        return lines, f, em
