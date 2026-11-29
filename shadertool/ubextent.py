"""Used-extent analysis of the uniform ring accesses in a translated SPIR-V module (SHADER_ABI.md section 2).

Every read of uniform data is `ring[pc.ub_base[k] + C][comp]`.  This pass finds, per ub_base slot k (stage-relative slot = k - 8 for fragment),
the maximum word offset that is read through a constant index, so the runtime does not have to compare/copy the whole declared container (often 12-16 KB for
skinning/light tables whose shaders only read a few vec4).  A slot whose ring index is not a compile-time constant offset from ub_base[k]
(memory-read palettes via ubload(), dynamic indexing) is reported as dynamic (None = keep the full size).

    python ubextent.py            # patch out/*.json in place: uniform_buffers[].used_words (absent = dynamic/unknown)
    ubextent.analyze(spv_bytes, memory_read_slots, frag) -> {slot: used_words or None}
"""
import glob, json, os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
OP_CONST, OP_VAR, OP_LOAD, OP_STORE, OP_CHAIN, OP_IADD, OP_PHI, OP_CALL, OP_PARAM = 43, 59, 61, 62, 65, 128, 245, 57, 55
OP_INCHAIN, OP_PTRCHAIN, OP_COPYOBJ, OP_ISUB = 66, 67, 83, 130
SC_PUSH, SC_SSBO, SC_UNIFORM = 9, 12, 2
EMPTY = frozenset()
NOT_VALUE_OPS = {  # ops whose operands are not value ids that can carry a slot taint
    OP_CONST, 44, 45, 46, 47, 48, 49, 50, 51, 52, 53, 54, 56, 59, 71, 72, 14, 15, 16, 17, 11, 5, 6, 7, 3, 2,
}


def analyze(spv: bytes, mem_slots=(), frag=False):
    w = struct.unpack('<%dI' % (len(spv) // 4), spv)
    ins = []
    i = 5
    while i < len(w):
        n = w[i] >> 16
        if n == 0: break
        ins.append((w[i] & 0xFFFF, w[i + 1:i + n])); i += n
    OFF = 8 if frag else 0
    ptr_sc, ptr_ty = {}, {}
    ring = pc = None
    for op, a in ins:
        if op == 32: ptr_sc[a[0]] = a[1]
        if op == OP_VAR:
            sc = a[2]
            if sc == SC_PUSH: pc = a[1]
            elif sc in (SC_SSBO, SC_UNIFORM): ring = a[1] if ring is None else ring
    if ring is None:
        return {}
    const = {}
    for op, a in ins:
        if op == OP_CONST and len(a) >= 3: const[a[1]] = a[2]
    val = {}                               # id -> ('c', v) | ('s', k, off) | ('u', frozenset of slots)
    for k, v in const.items(): val[k] = ('c', v)
    pcchain = {}                           # id -> k (pointer to pc.ub_base[k])
    ringptr = {}                           # id -> (abstract index, comp or None)
    state = dict(dyn_all=False, store_taint=False)
    acc = {}                               # k -> max words used
    dyn = set()
    param_taint = {}                       # param id -> frozenset
    funcs_params = []                      # (function param ids order) filled lazily

    def taint(v):
        if v is None: return EMPTY
        if v[0] == 's': return frozenset([v[1]])
        if v[0] == 'u': return v[1]
        return EMPTY

    def mark(k_or_set, extent=None):
        if extent is None: dyn.update(k_or_set)
        else: acc[k_or_set] = max(acc.get(k_or_set, 0), extent)

    def mark_unknown(U):
        if U: dyn.update(U)
        else: state['dyn_all_mem'] = True

    # parameters: identify via call sites (conservative: callee params get union of all call args)
    fn_params, cur = {}, None
    order = []
    for op, a in ins:
        if op == 54: cur = a[1]; fn_params[cur] = []
        elif op == OP_PARAM and cur is not None: fn_params[cur].append(a[1])
    for _ in range(6):                     # fixpoint (phis / calls)
        before = (dict(val), dict(acc), set(dyn))
        acc.clear(); dyn.clear(); state.update(dyn_all=False, store_taint=False, dyn_all_mem=False)
        ringptr.clear(); pcchain.clear()
        for op, a in ins:
            if op == OP_VAR: continue
            if op == OP_CHAIN or op == OP_INCHAIN:
                rid, base, idx = a[1], a[2], a[3:]
                if base == pc:
                    if len(idx) == 2 and idx[0] in const and const[idx[0]] == 0 and idx[1] in const:
                        pcchain[rid] = const[idx[1]]
                    elif idx and idx[0] in const and const[idx[0]] == 0 and len(idx) >= 2:
                        # dynamic index into ub_base[]: any slot
                        pcchain[rid] = -1
                elif base == ring:
                    if len(idx) < 2 or idx[0] not in const:
                        state['dyn_all'] = True; continue
                    v = val.get(idx[1])
                    comp = const.get(idx[2]) if len(idx) > 2 else None
                    ringptr[rid] = (v, comp)
                    if v is not None and v[0] == 's':
                        ext = v[2] * 4 + ((comp + 1) if comp is not None else 4)
                        mark(v[1], ext)
                    elif v is not None and v[0] == 'c':
                        pass                      # constant absolute index: ignores ub_base (not generated); keep all slots dynamic to be safe
                        state['dyn_all'] = True
                    else:
                        mark_unknown(taint(v))
                elif base in ringptr:
                    pass                          # comp refinement of an already counted vec4
                continue
            if op == OP_LOAD:
                rid, p = a[1], a[2]
                if p in pcchain:
                    k = pcchain[p]
                    val[rid] = ('s', k, 0) if k >= 0 else ('u', frozenset(range(16)))
                else:
                    val[rid] = ('u', EMPTY)
                continue
            if op == OP_STORE:
                p, v = a[0], a[1]
                if taint(val.get(v)): state['store_taint'] = True
                continue
            if op == OP_CALL:
                rid, fn, args = a[1], a[2], a[3:]
                U = EMPTY
                for x in args: U = U | taint(val.get(x))
                for pi, x in zip(fn_params.get(fn, []), args):
                    val[pi] = ('u', taint(val.get(pi)) | taint(val.get(x)))
                val[rid] = ('u', U)
                continue
            if op in (OP_IADD, OP_ISUB) and len(a) >= 4:
                rid, x, y = a[1], val.get(a[2]), val.get(a[3])
                if x is not None and y is not None:
                    if x[0] == 'c' and y[0] == 'c': val[rid] = ('c', (x[1] + y[1] if op == OP_IADD else x[1] - y[1]) & 0xFFFFFFFF); continue
                    if op == OP_IADD and x[0] == 's' and y[0] == 'c': val[rid] = ('s', x[1], x[2] + y[1]); continue
                    if op == OP_IADD and y[0] == 's' and x[0] == 'c': val[rid] = ('s', y[1], y[2] + x[1]); continue
                val[rid] = ('u', taint(x) | taint(y)); continue
            if op == OP_COPYOBJ:
                val[a[1]] = val.get(a[2], ('u', EMPTY)); continue
            if op == OP_PHI:
                U = EMPTY
                for j in range(2, len(a), 2): U = U | taint(val.get(a[j]))
                val[a[1]] = ('u', U); continue
            # generic value op with result type + id: union of operand taints (literals that collide with ids only add taint)
            if op in (248, 249, 250, 251, 252, 253, 254, 255, 247, 246, 54, 55, 56, 57, 17, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 16, 15, 14, 12, 11, 10, 8, 7, 6, 5, 4, 3, 2, 1, 0, 71, 72, 332, 330): continue
            if len(a) >= 2 and a[1] not in const and 4 <= op < 4000 and op not in NOT_VALUE_OPS:
                U = EMPTY
                for x in a[2:]:
                    v = val.get(x)
                    if v is not None and v[0] != 'c': U = U | taint(v)
                if op >= 100 or U:           # arithmetic-ish; keep result abstract
                    val[a[1]] = ('u', U)
        if (val, acc, dyn) == before and _ > 0: break
    res = {}
    allk = set(range(16))
    # ring pointers used other than through access chains (passed to calls etc.) are not tracked: be conservative
    for op, a in ins:
        if op in (OP_CALL,) and any(x == ring for x in a[3:]): return {s: None for s in range(8)}
    dynset = set(dyn)
    if state['dyn_all'] or state['store_taint']: dynset = allk
    mems = {OFF + s for s in mem_slots}
    if state.get('dyn_all_mem'): dynset |= mems
    for s in range(8):
        k = OFF + s
        if k in dynset: res[s] = None
        elif k in acc: res[s] = (acc[k] + 0)
        else: res[s] = 0
    return res


def patch_json(jpath, spv_path):
    j = json.load(open(jpath))
    frag = j.get('stage') == 'fragment'
    ubs = j.get('uniform_buffers', [])
    mem = [u['slot'] for u in ubs if u.get('memory_read')]
    ext = analyze(open(spv_path, 'rb').read(), mem, frag)
    for u in ubs:
        v = ext.get(u['slot'], None)
        u.pop('used_words', None)
        if v is not None and not u.get('memory_read'): u['used_words'] = int(min(u['words'], max(v, 4)))
    json.dump(j, open(jpath, 'w'), indent=1, sort_keys=True)
    return ubs


def main():
    tot = full = used = 0
    for jp in sorted(glob.glob(f'{HERE}/out/*.json')):
        if os.path.basename(jp) == 'manifest.json': continue
        sp = jp[:-5] + '.spv'
        if not os.path.exists(sp): continue
        ubs = patch_json(jp, sp)
        for u in ubs:
            tot += 1; full += u['words']; used += u.get('used_words', u['words'])
    print(f'{tot} uniform buffers: declared {full} words total, used extent {used} words total ({100.0 * used / max(1, full):.1f}%)')


if __name__ == '__main__':
    main()
