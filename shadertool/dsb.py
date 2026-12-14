"""Round 12: dual-source-blend variants of the fb_fetch (programmable blending) fragment shaders.

The Vita game does all its HDR (F16) translucency with programmable blending: the fragment program reads the
destination colour (fb_in) and writes the blended result. Reading the colour attachment inside the render pass
(input attachment / rasterization-order access) is not reliably ordered on Adreno (veiling, stale tile-shaped
patches, garbage). Almost every such shader is affine in the destination per channel:

    out = X(src) + Y(src) * dst            (X, Y independent of dst)

which fixed-function hardware blending with dual-source blending reproduces exactly and in primitive order:
    colour0 = X, colour1 = Y, blend  ONE * colour0 + SRC1_COLOR * dst  (alpha: ONE / SRC1_ALPHA).

The variant evaluates the original body three times: X = body(0), Y = body(1) - X and a probe body(P) with
distinct per-channel values. If the probe disagrees with X + Y*P (non-affine or cross-channel use of dst) the
fragment sets fbf_bad[hash & 4095] in a small storage buffer (set 0 binding 1); the runtime then switches that
shader back to the input-attachment path.

Round 13 (NaN-safe variant, default): the body's min()/max() ignore a NaN operand (IEEE minNum/maxNum, what desktop GPUs and
the Vita do; GLSL leaves it undefined and Adreno propagates the NaN), and the final X / Y are sanitised per channel (NaN -> X 0 / Y 1 =
destination kept, +-Inf -> +-65504). Without this an fp16 rsq(0) in a rim/fresnel term (flower-light ribbons 51bad128, aura sprites)
leaks NaN into the HDR target on Adreno: flat magenta ribbons/blobs, and via the half-res copy + bloom flickering rainbow rings.
A sanitised fragment sets bit 1 (value 2) of its fbf_bad slot (telemetry only; bit 0 = non-affine keeps its meaning).
The exact round-12 variant is still written as <hash>.dsb0.spv (runtime GXM_FBF_DSB_SAFE=0).

usage: python dsb.py            -> out/<hash>.dsb.spv (+ .dsb0.spv) for every fb_fetch fragment shader (from out/glsl/<hash>.frag.glsl)
"""
import glob, json, os, re, subprocess, sys, concurrent.futures as cf

HERE = os.path.dirname(os.path.abspath(__file__))
GLSLANG = os.path.join(HERE, '..', 'third_party', 'glslang', 'bin', 'glslang.exe')
FLAG_SLOTS = 4096


SAFE_HELPERS = '''bool gxm_isnan(float v) { return (floatBitsToUint(v) & 0x7fffffffu) > 0x7f800000u; }
float gxm_min(float a, float b) { return gxm_isnan(a) ? b : (gxm_isnan(b) ? a : min(a, b)); }
float gxm_max(float a, float b) { return gxm_isnan(a) ? b : (gxm_isnan(b) ? a : max(a, b)); }
vec2 gxm_min(vec2 a, vec2 b) { return vec2(gxm_min(a.x, b.x), gxm_min(a.y, b.y)); }
vec3 gxm_min(vec3 a, vec3 b) { return vec3(gxm_min(a.x, b.x), gxm_min(a.y, b.y), gxm_min(a.z, b.z)); }
vec4 gxm_min(vec4 a, vec4 b) { return vec4(gxm_min(a.x, b.x), gxm_min(a.y, b.y), gxm_min(a.z, b.z), gxm_min(a.w, b.w)); }
vec2 gxm_max(vec2 a, vec2 b) { return vec2(gxm_max(a.x, b.x), gxm_max(a.y, b.y)); }
vec3 gxm_max(vec3 a, vec3 b) { return vec3(gxm_max(a.x, b.x), gxm_max(a.y, b.y), gxm_max(a.z, b.z)); }
vec4 gxm_max(vec4 a, vec4 b) { return vec4(gxm_max(a.x, b.x), gxm_max(a.y, b.y), gxm_max(a.z, b.z), gxm_max(a.w, b.w)); }
vec2 gxm_min(vec2 a, float b) { return gxm_min(a, vec2(b)); }
vec3 gxm_min(vec3 a, float b) { return gxm_min(a, vec3(b)); }
vec4 gxm_min(vec4 a, float b) { return gxm_min(a, vec4(b)); }
vec2 gxm_max(vec2 a, float b) { return gxm_max(a, vec2(b)); }
vec3 gxm_max(vec3 a, float b) { return gxm_max(a, vec3(b)); }
vec4 gxm_max(vec4 a, float b) { return gxm_max(a, vec4(b)); }
float gxm_fin(float v, float nanv, inout bool hit) {
    uint u = floatBitsToUint(v);
    if ((u & 0x7f800000u) != 0x7f800000u) return v;
    hit = true;
    return (u & 0x007fffffu) != 0u ? nanv : ((u & 0x80000000u) != 0u ? -65504.0 : 65504.0);
}
vec4 gxm_fin4(vec4 v, float nanv, inout bool hit) { return vec4(gxm_fin(v.x, nanv, hit), gxm_fin(v.y, nanv, hit), gxm_fin(v.z, nanv, hit), gxm_fin(v.w, nanv, hit)); }
bool gxm_probe_bad(vec4 Z, vec4 E) {   // non-affine only if a channel disagrees while both sides are in fp16 range (an fp16 overflow at the probe point is not non-affinity)
    for (int i = 0; i < 4; i++) {
        if ((floatBitsToUint(Z[i]) & 0x7f800000u) == 0x7f800000u || !(abs(E[i]) <= 65504.0) || !(abs(Z[i]) <= 65504.0)) continue;
        if (abs(Z[i] - E[i]) > 0.02 + 0.02 * abs(E[i])) return true;
    }
    return false;
}
'''
# NaN-ignoring min/max inside the body: tried in round 13 and NOT enabled - on desktop it made 3 rim/fresnel shaders (259ca922, a2bd79f5,
# 91008fb0) trip the non-affine probe (-> input-attachment fallback), i.e. it changes what those shaders compute vs the round-12 variant.
NANSAFE_MINMAX = False
MINMAX = re.compile(r'(?<![A-Za-z0-9_])(min|max)\(')


def make_dsb(src: str, h: str, safe: bool = True) -> str:
    lines = src.split('\n')
    out = []
    in_main = False
    body_ret = False
    slot = int(h, 16) & (FLAG_SLOTS - 1)
    for ln in lines:
        s = ln.strip()
        if s.startswith('layout(input_attachment_index'):
            continue
        if s == 'layout(location = 0) out vec4 outColor;':
            out.append('layout(location = 0, index = 0) out vec4 outColor;')
            out.append('layout(location = 0, index = 1) out vec4 outFactor;')
            out.append('layout(std430, set = 0, binding = 1) buffer GxmFbfFlags { uint fbf_bad[]; };')
            continue
        if s == 'void main() {':
            if safe:
                out += SAFE_HELPERS.rstrip(chr(10)).split(chr(10))
            out.append('vec4 gxm_body(vec4 FBV) {')
            in_main = True
            continue
        if in_main:
            ln = ln.replace('subpassLoad(fb_in)', 'FBV')
            if safe and NANSAFE_MINMAX:
                ln = MINMAX.sub(lambda m: 'gxm_' + m.group(1) + '(', ln)
            m = re.match(r'^(\s*)outColor = (.*);\s*$', ln)
            if m:
                ln = f'{m.group(1)}return {m.group(2)};'
                body_ret = True
            if s == '}' and ln == '}':
                in_main = False
        out.append(ln)
    if not body_ret:
        raise ValueError('no outColor assignment')
    while out and out[-1] == '':
        out.pop()
    out += [
        'void main() {',
        '    vec4 X = gxm_body(vec4(0.0));',
        '    vec4 Y = gxm_body(vec4(1.0)) - X;',
        '    const vec4 P = vec4(3.0, 0.25, 6.0, 0.5);',
        '    vec4 E = X + Y * P;',
        '    vec4 Z = gxm_body(P);',
        ('    if (gxm_probe_bad(Z, E)) atomicOr(fbf_bad[%du], 1u);' if safe else
         '    if (any(greaterThan(abs(Z - E), vec4(0.02) + 0.02 * abs(E)))) atomicOr(fbf_bad[%du], 1u);') % slot,
    ]
    if safe:   # round 13: no NaN/Inf into the HDR target (NaN -> X 0 / Y 1 = keep the destination, Inf -> +-65504)
        out += [
            '    bool hit = false;',
            '    X = gxm_fin4(X, 0.0, hit);',
            '    Y = gxm_fin4(Y, 1.0, hit);',
            '    if (hit) atomicOr(fbf_bad[%du], 2u);' % slot,
        ]
    out += [
        '    outColor = X;',
        '    outFactor = Y;',
        '}',
        '',
    ]
    return '\n'.join(out)


def one(js):
    h = os.path.basename(js)[:-5]
    gl = f'{HERE}/out/glsl/{h}.frag.glsl'
    if not os.path.exists(gl):
        return h, 'no glsl'
    for safe, tag in ((True, 'dsb'), (False, 'dsb0')):
        try:
            src = make_dsb(open(gl).read(), h, safe)
        except Exception as e:
            return h, f'transform: {e}'
        dgl = f'{HERE}/out/glsl/{h}.{tag}.frag.glsl'
        open(dgl, 'w').write(src)
        spv = f'{HERE}/out/{h}.{tag}.spv'
        r = subprocess.run([GLSLANG, '-V', '--target-env', 'vulkan1.1', '--spirv-val', '-S', 'frag', '-O', '-o', spv, dgl], capture_output=True, text=True)
        if r.returncode != 0:
            return h, f'glslang ({tag}): ' + (r.stdout + r.stderr)[:300]
    return h, None


def main():
    jss = [j for j in sorted(glob.glob(f'{HERE}/out/*.json')) if not j.endswith('manifest.json')]
    fetch = []
    for j in jss:
        try:
            d = json.load(open(j))
        except Exception:
            continue
        if d.get('stage') == 'fragment' and d.get('fb_fetch'):
            fetch.append(j)
    bad = 0
    with cf.ThreadPoolExecutor(8) as ex:
        for h, err in ex.map(one, fetch):
            if err:
                bad += 1
                print('FAIL', h, err)
    print(f'{len(fetch) - bad}/{len(fetch)} dual-source variants built (.dsb.spv NaN-safe + .dsb0.spv round-12)')


if __name__ == '__main__':
    main()
