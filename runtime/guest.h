/* guest.h — ABI between recompiled guest code (port/gen) and the native runtime. See port/DESIGN.md.
 * Owned by the recompiler. Plain C99/C11 + GCC/Clang builtins (host: arm64 / x86_64, little-endian). */
#ifndef GUEST_H
#define GUEST_H
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GuestCtx {
    uint32_t r[16];            /* r13=sp, r14=lr; r15 unused by generated code */
    uint32_t n, z, c, v, q;    /* flags, each 0/1 */
    uint32_t ge;               /* GE[3:0] */
    union { uint32_t s[64]; uint64_t d[32]; float f[64]; double fd[32]; } vfp; /* s0..s31 alias d0..d15 */
    uint32_t fpscr;
    uint8_t *mem;              /* guest address space base: host = mem + (uint32_t)guest */
    void *thread;              /* runtime-owned */
    uint32_t tls;              /* TPIDRURO */
    uint32_t excl_addr; int excl_valid;  /* LDREX/STREX monitor */
} GuestCtx;

typedef void (*GuestFn)(GuestCtx *);
struct GuestFnEntry { uint32_t addr; GuestFn fn; };   /* addr includes the Thumb bit */
extern const struct GuestFnEntry g_func_table[];
extern const uint32_t g_func_count;

/* data patches (e.g. 60fps) the runtime applies to guest memory after loading (gen/data_patches.c) */
struct GuestDataPatch { uint32_t addr; uint32_t value; };
extern const struct GuestDataPatch g_data_patches[];
extern const uint32_t g_data_patch_count;

/* ---- runtime services used by generated code ---- */
void rt_call(GuestCtx *c, uint32_t target);        /* indirect call (target incl. Thumb bit) */
void rt_import(GuestCtx *c, uint32_t nid);         /* import stub */
void rt_trap(GuestCtx *c, uint32_t addr);          /* svc/udf/bkpt/unsupported */
void rt_bad_return(GuestCtx *c, uint32_t pc);      /* return to pc != caller's lr */
GuestFn rt_lookup(uint32_t target);                /* NULL if missing */

/* host setjmp primitive for guest setjmp / thread exit. GCC and clang-x86_64 have __builtin_setjmp (5 words);
 * clang-aarch64 (Android NDK) does not, so use bionic's _setjmp with a full jmp_buf (<= 40 words). */
#ifndef RT_SJ_WORDS
#if defined(__aarch64__) && defined(__clang__)
#include <setjmp.h>
#define RT_SJ_WORDS 40
#define RT_SJ_SET(buf)  _setjmp(*(jmp_buf *)(buf))
#define RT_SJ_LONG(buf) _longjmp(*(jmp_buf *)(buf), 1)
#else
#define RT_SJ_WORDS 5
#define RT_SJ_SET(buf)  __builtin_setjmp((void **)(buf))
#define RT_SJ_LONG(buf) __builtin_longjmp((void **)(buf), 1)
#endif
#endif

/* guest setjmp: the host setjmp must execute in the generated function's own frame (runtime/core/rt_setjmp.h) */
intptr_t *rt_setjmp_slot(struct GuestCtx *c);
#ifndef RT_GUEST_SETJMP
#define RT_GUEST_SETJMP(c) do { intptr_t *rt__hb = rt_setjmp_slot(c); if (RT_SJ_SET(rt__hb) == 0) (c)->r[0] = 0; } while (0)
#endif

#if defined(__GNUC__) || defined(__clang__)
#define G_INLINE static inline __attribute__((always_inline))
#define G_LIKELY(x) __builtin_expect(!!(x), 1)
#define G_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define G_INLINE static inline
#define G_LIKELY(x) (x)
#define G_UNLIKELY(x) (x)
#endif

/* ---- memory (unaligned OK) ---- */
G_INLINE uint8_t  LD8 (const uint8_t *m, uint32_t a) { return m[a]; }
G_INLINE uint16_t LD16(const uint8_t *m, uint32_t a) { uint16_t v; memcpy(&v, m + a, 2); return v; }
G_INLINE uint32_t LD32(const uint8_t *m, uint32_t a) { uint32_t v; memcpy(&v, m + a, 4); return v; }
G_INLINE uint64_t LD64(const uint8_t *m, uint32_t a) { uint64_t v; memcpy(&v, m + a, 8); return v; }
G_INLINE void ST8 (uint8_t *m, uint32_t a, uint32_t v) { m[a] = (uint8_t)v; }
G_INLINE void ST16(uint8_t *m, uint32_t a, uint32_t v) { uint16_t t = (uint16_t)v; memcpy(m + a, &t, 2); }
G_INLINE void ST32(uint8_t *m, uint32_t a, uint32_t v) { memcpy(m + a, &v, 4); }
G_INLINE void ST64(uint8_t *m, uint32_t a, uint64_t v) { memcpy(m + a, &v, 8); }
G_INLINE float  LDF32(const uint8_t *m, uint32_t a) { float v; memcpy(&v, m + a, 4); return v; }
G_INLINE double LDF64(const uint8_t *m, uint32_t a) { double v; memcpy(&v, m + a, 8); return v; }
G_INLINE void STF32(uint8_t *m, uint32_t a, float v) { memcpy(m + a, &v, 4); }
G_INLINE void STF64(uint8_t *m, uint32_t a, double v) { memcpy(m + a, &v, 8); }

#define R8(c, a)  LD8((c)->mem, (uint32_t)(a))
#define R16(c, a) LD16((c)->mem, (uint32_t)(a))
#define R32(c, a) LD32((c)->mem, (uint32_t)(a))
#define R64(c, a) LD64((c)->mem, (uint32_t)(a))
#define W8(c, a, v)  ST8((c)->mem, (uint32_t)(a), (v))
#define W16(c, a, v) ST16((c)->mem, (uint32_t)(a), (v))
#define W32(c, a, v) ST32((c)->mem, (uint32_t)(a), (v))
#define W64(c, a, v) ST64((c)->mem, (uint32_t)(a), (v))

/* exclusive monitor: STREX succeeds iff the monitor is armed for this address and memory still holds
 * the value LDREX saw (compare-and-swap => correct across host threads). */
G_INLINE uint32_t STREX32(GuestCtx *c, uint8_t *m, uint32_t a, uint32_t old, uint32_t v) {
    int ok = c->excl_valid && c->excl_addr == a &&
             __atomic_compare_exchange_n((uint32_t *)(m + a), &old, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    c->excl_valid = 0; return ok ? 0u : 1u;
}
G_INLINE uint32_t STREX16(GuestCtx *c, uint8_t *m, uint32_t a, uint32_t old, uint32_t v) {
    uint16_t o = (uint16_t)old;
    int ok = c->excl_valid && c->excl_addr == a &&
             __atomic_compare_exchange_n((uint16_t *)(m + a), &o, (uint16_t)v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    c->excl_valid = 0; return ok ? 0u : 1u;
}
G_INLINE uint32_t STREX8(GuestCtx *c, uint8_t *m, uint32_t a, uint32_t old, uint32_t v) {
    uint8_t o = (uint8_t)old;
    int ok = c->excl_valid && c->excl_addr == a &&
             __atomic_compare_exchange_n((uint8_t *)(m + a), &o, (uint8_t)v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    c->excl_valid = 0; return ok ? 0u : 1u;
}
G_INLINE uint32_t STREX64(GuestCtx *c, uint8_t *m, uint32_t a, uint64_t old, uint64_t v) {
    int ok = c->excl_valid && c->excl_addr == a &&
             __atomic_compare_exchange_n((uint64_t *)(m + a), &old, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    c->excl_valid = 0; return ok ? 0u : 1u;
}
#define GFENCE() __atomic_thread_fence(__ATOMIC_SEQ_CST)

/* Spin-wait support. Guest code that waits for another thread to change memory (Havok `while (job->state != 2);`,
 * lock-free semaphore `ldrex; cmp; ble loop`) is a call-free loop of plain loads; the C compiler may hoist the
 * loads out and turn it into an infinite loop (=> full hang). The recompiler marks every backward branch of a
 * call-free loop: GBARRIER = compiler memory barrier (forces reloads); GSPIN additionally (store-free loops only)
 * counts iterations and calls rt_spin_wait(level) every 1024 iterations so long spins yield/back off on the host
 * instead of burning a core (level < 64 returns immediately: ~65k iterations are free). */
#define GBARRIER() __asm__ __volatile__("" ::: "memory")
void rt_spin_wait(uint32_t level);                 /* runtime/core/kernel.c */
#define GSPIN(s) do { GBARRIER(); if (G_UNLIKELY(((++(s)) & 1023u) == 0)) rt_spin_wait((s) >> 10); } while (0)
#define GYIELD() do { GBARRIER(); rt_spin_wait(64); } while (0)

/* ---- bit helpers ---- */
G_INLINE uint32_t ROR32(uint32_t x, uint32_t n) { n &= 31; return n ? (x >> n) | (x << (32 - n)) : x; }
G_INLINE uint32_t CLZ32(uint32_t x) { return x ? (uint32_t)__builtin_clz(x) : 32u; }
G_INLINE uint32_t RBIT32(uint32_t x) {
#if defined(__clang__)
    return __builtin_bitreverse32(x);
#else
    x = ((x >> 1) & 0x55555555u) | ((x & 0x55555555u) << 1);
    x = ((x >> 2) & 0x33333333u) | ((x & 0x33333333u) << 2);
    x = ((x >> 4) & 0x0F0F0F0Fu) | ((x & 0x0F0F0F0Fu) << 4);
    return __builtin_bswap32(x);
#endif
}
G_INLINE uint32_t REV32(uint32_t x) { return __builtin_bswap32(x); }
G_INLINE uint32_t REV16(uint32_t x) { return ((x >> 8) & 0x00FF00FFu) | ((x << 8) & 0xFF00FF00u); }
G_INLINE uint32_t REVSH(uint32_t x) { return (uint32_t)(int32_t)(int16_t)(((x >> 8) & 0xFF) | ((x & 0xFF) << 8)); }

/* register-specified shifts (amount = Rs[7:0]) */
G_INLINE uint32_t SHL_R(uint32_t x, uint32_t s) { s &= 0xff; return s >= 32 ? 0 : x << s; }
G_INLINE uint32_t SHR_R(uint32_t x, uint32_t s) { s &= 0xff; return s >= 32 ? 0 : x >> s; }
G_INLINE uint32_t SAR_R(uint32_t x, uint32_t s) { s &= 0xff; return (uint32_t)((int32_t)x >> (s >= 32 ? 31 : s)); }
G_INLINE uint32_t ROR_R(uint32_t x, uint32_t s) { return ROR32(x, s & 31); }
/* carry out of register-specified shifts */
G_INLINE uint32_t SHL_RC(uint32_t x, uint32_t s, uint32_t cin) { s &= 0xff; return s == 0 ? cin : s > 32 ? 0 : (x >> (32 - s)) & 1; }
G_INLINE uint32_t SHR_RC(uint32_t x, uint32_t s, uint32_t cin) { s &= 0xff; return s == 0 ? cin : s > 32 ? 0 : (x >> (s - 1)) & 1; }
G_INLINE uint32_t SAR_RC(uint32_t x, uint32_t s, uint32_t cin) { s &= 0xff; return s == 0 ? cin : s >= 32 ? x >> 31 : (x >> (s - 1)) & 1; }
G_INLINE uint32_t ROR_RC(uint32_t x, uint32_t s, uint32_t cin) { s &= 0xff; return s == 0 ? cin : (ROR32(x, s & 31) >> 31); }

/* ---- division (ARM: x/0 = 0, INT_MIN/-1 = INT_MIN) ---- */
G_INLINE uint32_t UDIV32(uint32_t a, uint32_t b) { return b ? a / b : 0; }
G_INLINE uint32_t SDIV32(uint32_t a, uint32_t b) {
    if (!b) return 0;
    if (a == 0x80000000u && b == 0xffffffffu) return a;
    return (uint32_t)((int32_t)a / (int32_t)b);
}

/* ---- saturation ---- */
G_INLINE uint32_t SSAT_Q(int64_t v, int bits, uint32_t *q) {
    int64_t hi = ((int64_t)1 << (bits - 1)) - 1, lo = -((int64_t)1 << (bits - 1));
    if (v > hi) { *q = 1; return (uint32_t)hi; }
    if (v < lo) { *q = 1; return (uint32_t)lo; }
    return (uint32_t)v;
}
G_INLINE uint32_t USAT_Q(int64_t v, int bits, uint32_t *q) {
    int64_t hi = ((int64_t)1 << bits) - 1;
    if (v > hi) { *q = 1; return (uint32_t)hi; }
    if (v < 0) { *q = 1; return 0; }
    return (uint32_t)v;
}
G_INLINE int64_t SATQ_NOFLAG(int64_t v, int bits) {  /* signed saturate, no Q */
    int64_t hi = ((int64_t)1 << (bits - 1)) - 1, lo = -((int64_t)1 << (bits - 1));
    return v > hi ? hi : v < lo ? lo : v;
}
G_INLINE int64_t USATQ_NOFLAG(int64_t v, int bits) {
    int64_t hi = ((int64_t)1 << bits) - 1;
    return v > hi ? hi : v < 0 ? 0 : v;
}
G_INLINE uint32_t QADD32(uint32_t a, uint32_t b, uint32_t *q) { return SSAT_Q((int64_t)(int32_t)a + (int32_t)b, 32, q); }
G_INLINE uint32_t QSUB32(uint32_t a, uint32_t b, uint32_t *q) { return SSAT_Q((int64_t)(int32_t)a - (int32_t)b, 32, q); }
G_INLINE uint32_t QDADD32(uint32_t a, uint32_t b, uint32_t *q) { uint32_t d = QADD32(b, b, q); return QADD32(a, d, q); }
G_INLINE uint32_t QDSUB32(uint32_t a, uint32_t b, uint32_t *q) { uint32_t d = QADD32(b, b, q); return QSUB32(a, d, q); }

/* ---- parallel add/sub (op: 0 add, 1 sub, 2 asx, 3 sax) ---- */
/* kind: 0 = signed modular (sets GE), 1 = unsigned modular (sets GE), 2 = signed saturating,
 *       3 = unsigned saturating, 4 = signed halving, 5 = unsigned halving */
G_INLINE uint32_t PAR16(uint32_t a, uint32_t b, int op, int kind, uint32_t *ge) {
    int64_t r[2]; int sgn = (kind == 0 || kind == 2 || kind == 4);
    int64_t a0 = sgn ? (int16_t)a : (uint16_t)a, a1 = sgn ? (int16_t)(a >> 16) : (uint16_t)(a >> 16);
    int64_t b0 = sgn ? (int16_t)b : (uint16_t)b, b1 = sgn ? (int16_t)(b >> 16) : (uint16_t)(b >> 16);
    switch (op) {
    case 0: r[0] = a0 + b0; r[1] = a1 + b1; break;
    case 1: r[0] = a0 - b0; r[1] = a1 - b1; break;
    case 2: r[0] = a0 - b1; r[1] = a1 + b0; break;
    default: r[0] = a0 + b1; r[1] = a1 - b0; break;
    }
    uint32_t g = 0, out = 0;
    for (int i = 0; i < 2; i++) {
        int64_t v = r[i];
        if (kind == 0) { if (v >= 0) g |= 3u << (2 * i); }
        else if (kind == 1) { if ((op == 0 || (op == 2 && i == 1) || (op == 3 && i == 0)) ? v >= 0x10000 : v >= 0) g |= 3u << (2 * i); }
        else if (kind == 2) v = SATQ_NOFLAG(v, 16);
        else if (kind == 3) v = USATQ_NOFLAG(v, 16);
        else v >>= 1;
        out |= ((uint32_t)v & 0xffffu) << (16 * i);
    }
    if (kind <= 1) *ge = g;
    return out;
}
G_INLINE uint32_t PAR8(uint32_t a, uint32_t b, int op, int kind, uint32_t *ge) {
    int sgn = (kind == 0 || kind == 2 || kind == 4);
    uint32_t g = 0, out = 0;
    for (int i = 0; i < 4; i++) {
        int64_t x = sgn ? (int8_t)(a >> (8 * i)) : (uint8_t)(a >> (8 * i));
        int64_t y = sgn ? (int8_t)(b >> (8 * i)) : (uint8_t)(b >> (8 * i));
        int64_t v = op == 0 ? x + y : x - y;
        if (kind == 0) { if (v >= 0) g |= 1u << i; }
        else if (kind == 1) { if (op == 0 ? v >= 0x100 : v >= 0) g |= 1u << i; }
        else if (kind == 2) v = SATQ_NOFLAG(v, 8);
        else if (kind == 3) v = USATQ_NOFLAG(v, 8);
        else v >>= 1;
        out |= ((uint32_t)v & 0xffu) << (8 * i);
    }
    if (kind <= 1) *ge = g;
    return out;
}
G_INLINE uint32_t SEL32(uint32_t a, uint32_t b, uint32_t ge) {
    uint32_t mask = (ge & 1 ? 0xffu : 0) | (ge & 2 ? 0xff00u : 0) | (ge & 4 ? 0xff0000u : 0) | (ge & 8 ? 0xff000000u : 0);
    return (a & mask) | (b & ~mask);
}
G_INLINE uint32_t USAD8(uint32_t a, uint32_t b) {
    uint32_t s = 0;
    for (int i = 0; i < 4; i++) { int x = (a >> (8 * i)) & 0xff, y = (b >> (8 * i)) & 0xff; s += (uint32_t)(x > y ? x - y : y - x); }
    return s;
}
G_INLINE uint32_t SSAT16(uint32_t x, int bits, uint32_t *q) {
    return (SSAT_Q((int16_t)x, bits, q) & 0xffff) | (SSAT_Q((int16_t)(x >> 16), bits, q) << 16);
}
G_INLINE uint32_t USAT16(uint32_t x, int bits, uint32_t *q) {
    return (USAT_Q((int16_t)x, bits, q) & 0xffff) | (USAT_Q((int16_t)(x >> 16), bits, q) << 16);
}

#define S16LO(x) ((int32_t)(int16_t)(x))
#define S16HI(x) ((int32_t)(int16_t)((x) >> 16))

#ifdef GUEST_HAVE_FP
#if defined(__has_include)
#if __has_include("guest_fp.h")
#include "guest_fp.h"
#endif
#else
#include "guest_fp.h"
#endif
#endif

#ifdef __cplusplus
}
#endif
#endif /* GUEST_H */
