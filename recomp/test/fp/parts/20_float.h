/* ---------------- scalar float core (IEEE binary32 / binary64 on bit patterns) ---------------- */
#define FP32_DNAN 0x7fc00000u
#define FP64_DNAN UINT64_C(0x7ff8000000000000)
G_INLINE float    fp_f(uint32_t x) { float f; memcpy(&f, &x, 4); return f; }
G_INLINE uint32_t fp_u(float f)    { uint32_t x; memcpy(&x, &f, 4); return x; }
G_INLINE double   fp_df(uint64_t x) { double f; memcpy(&f, &x, 8); return f; }
G_INLINE uint64_t fp_ud(double f)   { uint64_t x; memcpy(&x, &f, 8); return x; }
G_INLINE int fp32_isnan(uint32_t x) { return (x & 0x7fffffffu) > 0x7f800000u; }
G_INLINE int fp32_issnan(uint32_t x) { return fp32_isnan(x) && !(x & 0x400000u); }
G_INLINE int fp64_isnan(uint64_t x) { return (x & UINT64_C(0x7fffffffffffffff)) > UINT64_C(0x7ff0000000000000); }
G_INLINE int fp64_issnan(uint64_t x) { return fp64_isnan(x) && !(x & UINT64_C(0x0008000000000000)); }
G_INLINE uint32_t fp32_in(uint32_t x, int fz) { return (fz && !(x & 0x7f800000u)) ? (x & 0x80000000u) : x; }
G_INLINE uint64_t fp64_in(uint64_t x, int fz) { return (fz && !(x & UINT64_C(0x7ff0000000000000))) ? (x & UINT64_C(0x8000000000000000)) : x; }
/* FPProcessNaNs for 2 operands; caller guarantees at least one is NaN */
G_INLINE uint32_t fp32_nan2(uint32_t a, uint32_t b, int dn) {
    uint32_t r;
    if (fp32_issnan(a)) r = a | 0x400000u; else if (fp32_issnan(b)) r = b | 0x400000u;
    else if (fp32_isnan(a)) r = a; else r = b;
    return dn ? FP32_DNAN : r;
}
G_INLINE uint32_t fp32_nan1(uint32_t a, int dn) { return dn ? FP32_DNAN : (a | 0x400000u); }
G_INLINE uint32_t fp32_nan3(uint32_t a, uint32_t b, uint32_t c, int dn) {
    uint32_t r;
    if (fp32_issnan(a)) r = a | 0x400000u; else if (fp32_issnan(b)) r = b | 0x400000u; else if (fp32_issnan(c)) r = c | 0x400000u;
    else if (fp32_isnan(a)) r = a; else if (fp32_isnan(b)) r = b; else r = c;
    return dn ? FP32_DNAN : r;
}
G_INLINE uint64_t fp64_nan2(uint64_t a, uint64_t b, int dn) {
    uint64_t r, q = UINT64_C(0x0008000000000000);
    if (fp64_issnan(a)) r = a | q; else if (fp64_issnan(b)) r = b | q;
    else if (fp64_isnan(a)) r = a; else r = b;
    return dn ? FP64_DNAN : r;
}
G_INLINE uint64_t fp64_nan1(uint64_t a, int dn) { return dn ? FP64_DNAN : (a | UINT64_C(0x0008000000000000)); }
/* round an (almost always exact) double result to binary32; fz flushes results that are tiny BEFORE rounding */
G_INLINE uint32_t fp32_res(double r, int fz) {
    if (r != r) return FP32_DNAN;
    uint32_t u = fp_u((float)r);
    if (fz && r != 0.0 && fabs(r) < 1.1754943508222875e-38) return u & 0x80000000u;
    return u;
}
/* ---- fp32 native-float fast path ----
 * binary32 +,-,*,/ computed in double and rounded (the *_slow versions below) is bit-identical to the native
 * float operation for finite inputs, EXCEPT (a) NaN results (host gives -qNaN, ARM gives default NaN), (b) tiny
 * results (FZ flushes before rounding, so a product that rounds up to FLT_MIN must flush), (c) denormal inputs under
 * FZ.  The fast path therefore only handles normal/zero finite inputs and results that are zero or have biased
 * exponent >= 2; everything else (rare) goes through the exact slow path.  Rounding mode is always RN for
 * arithmetic (FPSCR.RMode only affects vcvtr).  Host MXCSR/FPCR must be default (no FTZ/DAZ): the runtime never sets them. */
G_INLINE int fp32_fin(uint32_t x) { return ((x << 1) - 0x01000000u) < 0xfe000000u || !(x << 1); }   /* normal or +-0 */
G_INLINE int fp32_nrm(uint32_t x) { return ((x << 1) - 0x01000000u) < 0xfe000000u; }                /* normal */
G_INLINE int fp32_tiny(uint32_t u) { return ((u & 0x7fffffffu) - 1u) < 0x00ffffffu; }              /* denormal or exp==1 */
G_INLINE uint32_t fp32_add_slow(uint32_t a, uint32_t b, int fz, int dn) {
    if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn);
    return fp32_res((double)fp_f(fp32_in(a, fz)) + (double)fp_f(fp32_in(b, fz)), fz);
}
G_INLINE uint32_t fp32_sub_slow(uint32_t a, uint32_t b, int fz, int dn) {
    if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn);
    return fp32_res((double)fp_f(fp32_in(a, fz)) - (double)fp_f(fp32_in(b, fz)), fz);
}
G_INLINE uint32_t fp32_mul_slow(uint32_t a, uint32_t b, int fz, int dn) {
    if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn);
    return fp32_res((double)fp_f(fp32_in(a, fz)) * (double)fp_f(fp32_in(b, fz)), fz);
}
G_INLINE uint32_t fp32_div_slow(uint32_t a, uint32_t b, int fz, int dn) {
    if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn);
    return fp32_res((double)fp_f(fp32_in(a, fz)) / (double)fp_f(fp32_in(b, fz)), fz);
}
G_INLINE uint32_t fp32_add(uint32_t a, uint32_t b, int fz, int dn) {
    if (G_LIKELY(fp32_fin(a) && fp32_fin(b))) { uint32_t u = fp_u(fp_f(a) + fp_f(b)); if (G_LIKELY(!fp32_tiny(u))) return u; }
    return fp32_add_slow(a, b, fz, dn);
}
G_INLINE uint32_t fp32_sub(uint32_t a, uint32_t b, int fz, int dn) {
    if (G_LIKELY(fp32_fin(a) && fp32_fin(b))) { uint32_t u = fp_u(fp_f(a) - fp_f(b)); if (G_LIKELY(!fp32_tiny(u))) return u; }
    return fp32_sub_slow(a, b, fz, dn);
}
G_INLINE uint32_t fp32_mul(uint32_t a, uint32_t b, int fz, int dn) {
    if (G_LIKELY(fp32_fin(a) && fp32_fin(b))) { uint32_t u = fp_u(fp_f(a) * fp_f(b)); if (G_LIKELY(!fp32_tiny(u))) return u; }
    return fp32_mul_slow(a, b, fz, dn);
}
G_INLINE uint32_t fp32_div(uint32_t a, uint32_t b, int fz, int dn) {
    if (G_LIKELY(fp32_fin(a) && fp32_nrm(b))) { uint32_t u = fp_u(fp_f(a) / fp_f(b)); if (G_LIKELY(!fp32_tiny(u))) return u; }
    return fp32_div_slow(a, b, fz, dn);
}
G_INLINE uint32_t fp32_sqrt(uint32_t a, int fz, int dn) {
    if (G_LIKELY(fp32_nrm(a) && !(a >> 31))) return fp_u(sqrtf(fp_f(a)));   /* positive normal: correctly rounded, never tiny */
    if (fp32_isnan(a)) return fp32_nan1(a, dn);
    a = fp32_in(a, fz);
    if (a == 0x80000000u) return a;
    return fp32_res(sqrt((double)fp_f(a)), fz);
}
G_INLINE uint32_t fp32_fma(uint32_t a, uint32_t b, uint32_t c, int fz, int dn) {   /* a*b + c fused */
    if (fp32_isnan(a) || fp32_isnan(b) || fp32_isnan(c)) return fp32_nan3(c, a, b, dn);
    float r = fmaf(fp_f(fp32_in(a, fz)), fp_f(fp32_in(b, fz)), fp_f(fp32_in(c, fz)));
    uint32_t u = fp_u(r);
    if (r != r) return FP32_DNAN;
    if (fz && !(u & 0x7f800000u)) u &= 0x80000000u;
    return u;
}
G_INLINE uint32_t fp32_neg(uint32_t a) { return a ^ 0x80000000u; }
G_INLINE uint32_t fp32_abs(uint32_t a) { return a & 0x7fffffffu; }

G_INLINE uint64_t fp64_res(double r, int fz) {
    if (r != r) return FP64_DNAN;
    uint64_t u = fp_ud(r);
    if (fz && r != 0.0 && fabs(r) < 2.2250738585072014e-308) return u & UINT64_C(0x8000000000000000);
    return u;
}
G_INLINE uint64_t fp64_add(uint64_t a, uint64_t b, int fz, int dn) {
    if (fp64_isnan(a) || fp64_isnan(b)) return fp64_nan2(a, b, dn);
    return fp64_res(fp_df(fp64_in(a, fz)) + fp_df(fp64_in(b, fz)), fz);
}
G_INLINE uint64_t fp64_sub(uint64_t a, uint64_t b, int fz, int dn) {
    if (fp64_isnan(a) || fp64_isnan(b)) return fp64_nan2(a, b, dn);
    return fp64_res(fp_df(fp64_in(a, fz)) - fp_df(fp64_in(b, fz)), fz);
}
G_INLINE uint64_t fp64_mul(uint64_t a, uint64_t b, int fz, int dn) {
    if (fp64_isnan(a) || fp64_isnan(b)) return fp64_nan2(a, b, dn);
    return fp64_res(fp_df(fp64_in(a, fz)) * fp_df(fp64_in(b, fz)), fz);
}
G_INLINE uint64_t fp64_div(uint64_t a, uint64_t b, int fz, int dn) {
    if (fp64_isnan(a) || fp64_isnan(b)) return fp64_nan2(a, b, dn);
    return fp64_res(fp_df(fp64_in(a, fz)) / fp_df(fp64_in(b, fz)), fz);
}
G_INLINE uint64_t fp64_sqrt(uint64_t a, int fz, int dn) {
    if (fp64_isnan(a)) return fp64_nan1(a, dn);
    a = fp64_in(a, fz);
    if (a == UINT64_C(0x8000000000000000)) return a;
    return fp64_res(sqrt(fp_df(a)), fz);
}
G_INLINE uint64_t fp64_neg(uint64_t a) { return a ^ UINT64_C(0x8000000000000000); }
G_INLINE uint64_t fp64_abs(uint64_t a) { return a & UINT64_C(0x7fffffffffffffff); }
G_INLINE uint64_t fp64_fma(uint64_t a, uint64_t b, uint64_t c, int fz, int dn) {
    if (fp64_isnan(a) || fp64_isnan(b) || fp64_isnan(c)) return fp64_nan2(fp64_isnan(c) ? c : a, fp64_isnan(a) ? a : b, dn);
    return fp64_res(fma(fp_df(fp64_in(a, fz)), fp_df(fp64_in(b, fz)), fp_df(fp64_in(c, fz))), fz);
}

/* VFP compare -> NZCV nibble (N=8 Z=4 C=2 V=1) */
G_INLINE uint32_t fp32_cmp(uint32_t a, uint32_t b, int fz) {
    if (fp32_isnan(a) || fp32_isnan(b)) return 3;
    float x = fp_f(fp32_in(a, fz)), y = fp_f(fp32_in(b, fz));
    return x == y ? 6 : x < y ? 8 : 2;
}
G_INLINE uint32_t fp64_cmp(uint64_t a, uint64_t b, int fz) {
    if (fp64_isnan(a) || fp64_isnan(b)) return 3;
    double x = fp_df(fp64_in(a, fz)), y = fp_df(fp64_in(b, fz));
    return x == y ? 6 : x < y ? 8 : 2;
}

/* ---- conversions ---- */
G_INLINE double fp_round_rm(double x, int rm) {   /* rm: 0 nearest-even, 1 +inf, 2 -inf, 3 zero */
    return rm == 3 ? trunc(x) : rm == 1 ? ceil(x) : rm == 2 ? floor(x) : nearbyint(x);
}
G_INLINE uint32_t fp32_to_s32(uint32_t a, int fz, int rm) {
    if (fp32_isnan(a)) return 0;
    double x = fp_round_rm((double)fp_f(fp32_in(a, fz)), rm);
    return x >= 2147483648.0 ? 0x7fffffffu : x <= -2147483648.0 ? 0x80000000u : (uint32_t)(int32_t)x;
}
G_INLINE uint32_t fp32_to_u32(uint32_t a, int fz, int rm) {
    if (fp32_isnan(a)) return 0;
    double x = fp_round_rm((double)fp_f(fp32_in(a, fz)), rm);
    return x >= 4294967296.0 ? 0xffffffffu : x <= 0.0 ? 0u : (uint32_t)x;
}
G_INLINE uint32_t fp64_to_s32(uint64_t a, int fz, int rm) {
    if (fp64_isnan(a)) return 0;
    double x = fp_round_rm(fp_df(fp64_in(a, fz)), rm);
    return x >= 2147483648.0 ? 0x7fffffffu : x <= -2147483648.0 ? 0x80000000u : (uint32_t)(int32_t)x;
}
G_INLINE uint32_t fp64_to_u32(uint64_t a, int fz, int rm) {
    if (fp64_isnan(a)) return 0;
    double x = fp_round_rm(fp_df(fp64_in(a, fz)), rm);
    return x >= 4294967296.0 ? 0xffffffffu : x <= 0.0 ? 0u : (uint32_t)x;
}
G_INLINE uint32_t fp32_from_s32(uint32_t v) { return fp_u((float)(int32_t)v); }
G_INLINE uint32_t fp32_from_u32(uint32_t v) { return fp_u((float)v); }
G_INLINE uint64_t fp64_from_s32(uint32_t v) { return fp_ud((double)(int32_t)v); }
G_INLINE uint64_t fp64_from_u32(uint32_t v) { return fp_ud((double)v); }
G_INLINE uint64_t fp_f32_to_f64(uint32_t a, int fz, int dn) {
    if (fp32_isnan(a)) {
        if (dn) return FP64_DNAN;
        return ((uint64_t)(a & 0x80000000u) << 32) | UINT64_C(0x7ff8000000000000) | ((uint64_t)(a & 0x3fffffu) << 29);
    }
    return fp_ud((double)fp_f(fp32_in(a, fz)));
}
G_INLINE uint32_t fp_f64_to_f32(uint64_t a, int fz, int dn) {
    if (fp64_isnan(a)) {
        if (dn) return FP32_DNAN;
        return (uint32_t)((a >> 32) & 0x80000000u) | 0x7fc00000u | (uint32_t)((a >> 29) & 0x3fffffu);
    }
    return fp32_res(fp_df(fp64_in(a, fz)), fz);
}
G_INLINE uint32_t fp_f16_to_f32(uint32_t h, int dn) {
    uint32_t s = (h & 0x8000u) << 16, e = (h >> 10) & 0x1f, f = h & 0x3ff;
    if (e == 0x1f) { if (f) return dn ? FP32_DNAN : (s | 0x7fc00000u | (f << 13)); return s | 0x7f800000u; }
    if (e == 0) {
        if (!f) return s;
        int k = 0; while (!(f & 0x400)) { f <<= 1; k++; }
        return s | ((uint32_t)(113 - k) << 23) | ((f & 0x3ff) << 13);
    }
    return s | ((e + 112) << 23) | (f << 13);
}
G_INLINE uint32_t fp_f32_to_f16(uint32_t a, int dn) {   /* round to nearest even, IEEE half */
    uint32_t s = (a >> 16) & 0x8000u, e = (a >> 23) & 0xff, f = a & 0x7fffffu;
    if (e == 0xff) { if (f) return dn ? 0x7e00u : (s | 0x7e00u | (f >> 13)); return s | 0x7c00u; }
    int ex = (int)e - 127 + 15;
    if (ex >= 0x1f) return s | 0x7c00u;
    if (ex <= 0) {
        if (ex < -10) return s;
        uint32_t m = f | 0x800000u; int sh = 14 - ex;   /* 13 + (1-ex) */
        uint32_t h = m >> sh, rem = m & ((1u << sh) - 1), half = 1u << (sh - 1);
        if (rem > half || (rem == half && (h & 1))) h++;
        return s | h;
    }
    uint32_t h = ((uint32_t)ex << 10) | (f >> 13), rem = f & 0x1fffu;
    if (rem > 0x1000u || (rem == 0x1000u && (h & 1))) h++;
    return s | h;
}

/* ---- reciprocal / rsqrt estimates and Newton steps (bit exact to the ARM pseudocode, NEON: FZ+DN) ---- */
G_INLINE uint32_t fp32_recpe(uint32_t a) {
    uint32_t sign = a & 0x80000000u, exp = (a >> 23) & 0xff;
    if (fp32_isnan(a)) return fp32_nan1(a, 1);
    if (exp == 0) return sign | 0x7f800000u;                 /* zero / flushed denormal */
    if (exp == 0xff) return sign;                            /* inf -> 0 */
    if (exp >= 253) return sign;                             /* |x| >= 2^126 -> 0 */
    uint32_t aa = ((256u | ((a >> 15) & 0xffu)) * 2u) + 1u;
    uint32_t b = (1u << 19) / aa, r = (b + 1u) / 2u;
    return sign | ((253u - exp) << 23) | ((r & 0xffu) << 15);
}
G_INLINE uint32_t fp32_rsqrte(uint32_t a) {
    uint32_t sign = a & 0x80000000u, exp = (a >> 23) & 0xff;
    if (fp32_isnan(a)) return fp32_nan1(a, 1);
    if (exp == 0) return sign | 0x7f800000u;
    if (sign) return FP32_DNAN;
    if (exp == 0xff) return 0;
    uint32_t scaled = (exp & 1) ? (0x80u | ((a >> 16) & 0x7fu)) : (0x100u | ((a >> 15) & 0xffu));
    uint32_t x = scaled, aa;
    if (x < 256) aa = x * 2 + 1; else { x = (x >> 1) << 1; aa = (x + 1) * 2; }
    uint32_t b = 512;
    while ((uint64_t)aa * (b + 1) * (b + 1) < (UINT64_C(1) << 28)) b++;
    uint32_t r = (b + 1) / 2, rexp = (380u - exp) / 2u;
    return (rexp << 23) | ((r & 0xffu) << 15);
}
G_INLINE uint32_t fp32_recps(uint32_t a, uint32_t b) {   /* 2 - a*b */
    int az = !(a & 0x7f800000u), bz = !(b & 0x7f800000u), ai = (a & 0x7fffffffu) == 0x7f800000u, bi = (b & 0x7fffffffu) == 0x7f800000u;
    if (!fp32_isnan(a) && !fp32_isnan(b) && ((ai && bz) || (az && bi))) return 0x40000000u;
    uint32_t p = fp32_mul(fp32_neg(a), b, 1, 1);
    return fp32_add(0x40000000u, p, 1, 1);
}
G_INLINE uint32_t fp32_rsqrts(uint32_t a, uint32_t b) {   /* (3 - a*b)/2 */
    int az = !(a & 0x7f800000u), bz = !(b & 0x7f800000u), ai = (a & 0x7fffffffu) == 0x7f800000u, bi = (b & 0x7fffffffu) == 0x7f800000u;
    if (!fp32_isnan(a) && !fp32_isnan(b) && ((ai && bz) || (az && bi))) return 0x3fc00000u;
    uint32_t p = fp32_mul(fp32_neg(a), b, 1, 1);
    uint32_t s = fp32_add(0x40400000u, p, 1, 1);
    return fp32_mul(s, 0x3f000000u, 1, 1);
}
/* NEON float min/max (FPMax/FPMin with standard FPSCR) */
G_INLINE uint32_t fp32_max(uint32_t a, uint32_t b, int fz, int dn) {
    if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn);
    a = fp32_in(a, fz); b = fp32_in(b, fz);
    float x = fp_f(a), y = fp_f(b);
    if (x == y) return (a & b & 0x80000000u) ? a : (a & 0x80000000u) ? b : a;   /* +0 beats -0 */
    return x > y ? a : b;
}
G_INLINE uint32_t fp32_min(uint32_t a, uint32_t b, int fz, int dn) {
    if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn);
    a = fp32_in(a, fz); b = fp32_in(b, fz);
    float x = fp_f(a), y = fp_f(b);
    if (x == y) return (a & 0x80000000u) ? a : b;                                 /* -0 beats +0 */
    return x < y ? a : b;
}

/* ---------------- NEON float lanes (2 x f32 in a D value); always FZ=1, DN=1 ---------------- */
#define NF_LO(x) ((uint32_t)(x))
#define NF_HI(x) ((uint32_t)((x) >> 32))
#define NF_PK(lo, hi) ((uint64_t)(uint32_t)(lo) | ((uint64_t)(uint32_t)(hi) << 32))
#define NF_BIN(name, expr) G_INLINE uint64_t name(uint64_t n, uint64_t m) { \
    uint32_t r0, r1; \
    { uint32_t a = NF_LO(n), b = NF_LO(m); r0 = (expr); } \
    { uint32_t a = NF_HI(n), b = NF_HI(m); r1 = (expr); } \
    return NF_PK(r0, r1); }
NF_BIN(nf_vadd, fp32_add(a, b, 1, 1))
NF_BIN(nf_vsub, fp32_sub(a, b, 1, 1))
NF_BIN(nf_vmul, fp32_mul(a, b, 1, 1))
NF_BIN(nf_vabd, fp32_abs(fp32_sub(a, b, 1, 1)))
NF_BIN(nf_vmax, fp32_max(a, b, 1, 1))
NF_BIN(nf_vmin, fp32_min(a, b, 1, 1))
NF_BIN(nf_vrecps, fp32_recps(a, b))
NF_BIN(nf_vrsqrts, fp32_rsqrts(a, b))
#define NF_CMP(name, expr) G_INLINE uint64_t name(uint64_t n, uint64_t m) { \
    uint32_t r0, r1; \
    { uint32_t a = fp32_in(NF_LO(n), 1), b = fp32_in(NF_LO(m), 1); r0 = (!fp32_isnan(a) && !fp32_isnan(b) && (expr)) ? ~0u : 0u; } \
    { uint32_t a = fp32_in(NF_HI(n), 1), b = fp32_in(NF_HI(m), 1); r1 = (!fp32_isnan(a) && !fp32_isnan(b) && (expr)) ? ~0u : 0u; } \
    return NF_PK(r0, r1); }
NF_CMP(nf_vceq, fp_f(a) == fp_f(b))
NF_CMP(nf_vcge, fp_f(a) >= fp_f(b))
NF_CMP(nf_vcgt, fp_f(a) > fp_f(b))
NF_CMP(nf_vacge, fabsf(fp_f(a)) >= fabsf(fp_f(b)))
NF_CMP(nf_vacgt, fabsf(fp_f(a)) > fabsf(fp_f(b)))
G_INLINE uint64_t nf_vcge0(uint64_t n) { return nf_vcge(n, 0); }
G_INLINE uint64_t nf_vcgt0(uint64_t n) { return nf_vcgt(n, 0); }
G_INLINE uint64_t nf_vceq0(uint64_t n) { return nf_vceq(n, 0); }
G_INLINE uint64_t nf_vcle0(uint64_t n) { return nf_vcge(0, n); }
G_INLINE uint64_t nf_vclt0(uint64_t n) { return nf_vcgt(0, n); }
G_INLINE uint64_t nf_vmla(uint64_t d, uint64_t n, uint64_t m) { return nf_vadd(d, nf_vmul(n, m)); }
G_INLINE uint64_t nf_vmls(uint64_t d, uint64_t n, uint64_t m) { return nf_vsub(d, nf_vmul(n, m)); }
G_INLINE uint64_t nf_vfma(uint64_t d, uint64_t n, uint64_t m) {
    return NF_PK(fp32_fma(NF_LO(n), NF_LO(m), NF_LO(d), 1, 1), fp32_fma(NF_HI(n), NF_HI(m), NF_HI(d), 1, 1)); }
G_INLINE uint64_t nf_vfms(uint64_t d, uint64_t n, uint64_t m) { return nf_vfma(d, n ^ UINT64_C(0x8000000080000000), m); }
G_INLINE uint64_t nf_vpadd(uint64_t n, uint64_t m) { return NF_PK(fp32_add(NF_LO(n), NF_HI(n), 1, 1), fp32_add(NF_LO(m), NF_HI(m), 1, 1)); }
G_INLINE uint64_t nf_vpmax(uint64_t n, uint64_t m) { return NF_PK(fp32_max(NF_LO(n), NF_HI(n), 1, 1), fp32_max(NF_LO(m), NF_HI(m), 1, 1)); }
G_INLINE uint64_t nf_vpmin(uint64_t n, uint64_t m) { return NF_PK(fp32_min(NF_LO(n), NF_HI(n), 1, 1), fp32_min(NF_LO(m), NF_HI(m), 1, 1)); }
G_INLINE uint64_t nf_vabs(uint64_t n) { return n & UINT64_C(0x7fffffff7fffffff); }
G_INLINE uint64_t nf_vneg(uint64_t n) { return n ^ UINT64_C(0x8000000080000000); }
G_INLINE uint64_t nf_vrecpe(uint64_t n) { return NF_PK(fp32_recpe(NF_LO(n)), fp32_recpe(NF_HI(n))); }
G_INLINE uint64_t nf_vrsqrte(uint64_t n) { return NF_PK(fp32_rsqrte(NF_LO(n)), fp32_rsqrte(NF_HI(n))); }
G_INLINE uint64_t nf_vcvt_s32(uint64_t n) { return NF_PK(fp32_to_s32(NF_LO(n), 1, 3), fp32_to_s32(NF_HI(n), 1, 3)); }
G_INLINE uint64_t nf_vcvt_u32(uint64_t n) { return NF_PK(fp32_to_u32(NF_LO(n), 1, 3), fp32_to_u32(NF_HI(n), 1, 3)); }
G_INLINE uint64_t nf_vcvt_f_s32(uint64_t n) { return NF_PK(fp32_from_s32(NF_LO(n)), fp32_from_s32(NF_HI(n))); }
G_INLINE uint64_t nf_vcvt_f_u32(uint64_t n) { return NF_PK(fp32_from_u32(NF_LO(n)), fp32_from_u32(NF_HI(n))); }
/* fixed point: fbits 1..32 */
G_INLINE uint32_t fp32_scale(uint32_t a, int fbits) { return fp32_mul(a, ((uint32_t)(127 + fbits)) << 23, 1, 1); }
G_INLINE uint32_t fp32_unscale(uint32_t a, int fb) { return fp32_mul(a, ((uint32_t)(127 - fb)) << 23, 1, 1); }
G_INLINE uint64_t nf_vcvt_s32_fx(uint64_t n, int fb) { return NF_PK(fp32_to_s32(fp32_scale(NF_LO(n), fb), 1, 3), fp32_to_s32(fp32_scale(NF_HI(n), fb), 1, 3)); }
G_INLINE uint64_t nf_vcvt_u32_fx(uint64_t n, int fb) { return NF_PK(fp32_to_u32(fp32_scale(NF_LO(n), fb), 1, 3), fp32_to_u32(fp32_scale(NF_HI(n), fb), 1, 3)); }
G_INLINE uint64_t nf_vcvt_f_s32_fx(uint64_t n, int fb) { return NF_PK(fp32_unscale(fp32_from_s32(NF_LO(n)), fb), fp32_unscale(fp32_from_s32(NF_HI(n)), fb)); }
G_INLINE uint64_t nf_vcvt_f_u32_fx(uint64_t n, int fb) { return NF_PK(fp32_unscale(fp32_from_u32(NF_LO(n)), fb), fp32_unscale(fp32_from_u32(NF_HI(n)), fb)); }
/* f32 <-> f16: Q(lo,hi) -> D, and D -> Q halves */
G_INLINE uint64_t nf_vcvt_f16_f32(uint64_t lo, uint64_t hi) {
    return (uint64_t)fp_f32_to_f16(NF_LO(lo), 1) | ((uint64_t)fp_f32_to_f16(NF_HI(lo), 1) << 16)
         | ((uint64_t)fp_f32_to_f16(NF_LO(hi), 1) << 32) | ((uint64_t)fp_f32_to_f16(NF_HI(hi), 1) << 48); }
G_INLINE uint64_t nf_vcvt_f32_f16(uint64_t d, int half) {
    d >>= 32 * half;
    return NF_PK(fp_f16_to_f32((uint32_t)d & 0xffffu, 1), fp_f16_to_f32((uint32_t)(d >> 16) & 0xffffu, 1)); }
