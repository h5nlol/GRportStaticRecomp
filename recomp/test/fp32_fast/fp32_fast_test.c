/* fp32 fast path vs reference (the original double round-trip implementation) bit-exact difftest.
 * build/run: python recomp/test/fp32_fast/run.py */
#define GUEST_HAVE_FP 1
#include "guest.h"
#include <stdio.h>
#include <stdlib.h>
static uint32_t r_add(uint32_t a, uint32_t b, int fz, int dn) { if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn); return fp32_res((double)fp_f(fp32_in(a, fz)) + (double)fp_f(fp32_in(b, fz)), fz); }
static uint32_t r_sub(uint32_t a, uint32_t b, int fz, int dn) { if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn); return fp32_res((double)fp_f(fp32_in(a, fz)) - (double)fp_f(fp32_in(b, fz)), fz); }
static uint32_t r_mul(uint32_t a, uint32_t b, int fz, int dn) { if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn); return fp32_res((double)fp_f(fp32_in(a, fz)) * (double)fp_f(fp32_in(b, fz)), fz); }
static uint32_t r_div(uint32_t a, uint32_t b, int fz, int dn) { if (fp32_isnan(a) || fp32_isnan(b)) return fp32_nan2(a, b, dn); return fp32_res((double)fp_f(fp32_in(a, fz)) / (double)fp_f(fp32_in(b, fz)), fz); }
static uint32_t r_sqrt(uint32_t a, int fz, int dn) { if (fp32_isnan(a)) return fp32_nan1(a, dn); a = fp32_in(a, fz); if (a == 0x80000000u) return a; return fp32_res(sqrt((double)fp_f(a)), fz); }
static uint64_t s = 88172645463325252ull;
static uint32_t rnd(void) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return (uint32_t)(s >> 16); }
static const uint32_t edge[] = { 0, 0x80000000, 1, 0x80000001, 0x007fffff, 0x807fffff, 0x00800000, 0x80800000, 0x00800001, 0x01000000, 0x01000001, 0x00ffffff,
    0x3f800000, 0xbf800000, 0x3f800001, 0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000, 0x7f800001, 0x7fc00000, 0xffc00000, 0x7fffffff, 0xffffffff,
    0x40000000, 0x3f000000, 0x33800000, 0x7e800000, 0x1f800000, 0x20000000, 0x3effffff, 0x00400000, 0x40490fdb };
#define NE (sizeof edge / sizeof *edge)
static uint32_t gen(void) {
    switch (rnd() % 8) {
    case 0: return edge[rnd() % NE];
    case 1: return edge[rnd() % NE] + (rnd() % 5) - 2;
    case 2: return rnd();
    case 3: return (rnd() & 0x807fffffu) | ((uint32_t)(rnd() % 40) << 23);              /* tiny exponents */
    case 4: return (rnd() & 0x807fffffu) | ((uint32_t)(60 + rnd() % 130) << 23);        /* moderate */
    case 5: return (rnd() & 0x807fffffu) | ((uint32_t)(rnd() % 256) << 23);
    case 6: return (rnd() & 0x80000000u) | ((uint32_t)(rnd() % 3) << 23) | (rnd() & 3);  /* near FLT_MIN */
    default: return (rnd() & 0x807fffffu) | ((uint32_t)(254 - rnd() % 20) << 23);       /* huge */
    }
}
static long bad;
#define CHK(nm, got, exp, a, b, fz, dn) do { if ((got) != (exp)) { if (bad++ < 30) printf("MISMATCH %s a=%08x b=%08x fz=%d dn=%d got=%08x exp=%08x\n", nm, a, b, fz, dn, got, exp); } } while (0)
int main(int argc, char **argv) {
    long n = argc > 1 ? atol(argv[1]) : 200000000L;
    for (unsigned i = 0; i < NE; i++) for (unsigned j = 0; j < NE; j++) for (int fz = 0; fz < 2; fz++) for (int dn = 0; dn < 2; dn++) {
        uint32_t a = edge[i], b = edge[j];
        CHK("add", fp32_add(a, b, fz, dn), r_add(a, b, fz, dn), a, b, fz, dn);
        CHK("sub", fp32_sub(a, b, fz, dn), r_sub(a, b, fz, dn), a, b, fz, dn);
        CHK("mul", fp32_mul(a, b, fz, dn), r_mul(a, b, fz, dn), a, b, fz, dn);
        CHK("div", fp32_div(a, b, fz, dn), r_div(a, b, fz, dn), a, b, fz, dn);
        CHK("sqrt", fp32_sqrt(a, fz, dn), r_sqrt(a, fz, dn), a, 0, fz, dn);
    }
    for (long k = 0; k < n; k++) {
        uint32_t a = gen(), b = gen(); int fz = rnd() & 1, dn = rnd() & 1;
        CHK("add", fp32_add(a, b, fz, dn), r_add(a, b, fz, dn), a, b, fz, dn);
        CHK("sub", fp32_sub(a, b, fz, dn), r_sub(a, b, fz, dn), a, b, fz, dn);
        CHK("mul", fp32_mul(a, b, fz, dn), r_mul(a, b, fz, dn), a, b, fz, dn);
        CHK("div", fp32_div(a, b, fz, dn), r_div(a, b, fz, dn), a, b, fz, dn);
        CHK("sqrt", fp32_sqrt(a, fz, dn), r_sqrt(a, fz, dn), a, 0, fz, dn);
    }
    printf("fp32 fast-path difftest: %ld random + %zu^2 edge pairs, mismatches=%ld\n", n, (size_t)NE, bad);
    return bad != 0;
}
