/* rt_stub.c — minimal runtime for recompiler tests (NOT the real runtime).
 * - rt_call: binary search of g_func_table, missing -> abort current test case
 * - rt_import: deterministic fake (r0 = (nid ^ 0xA5A5A5A5) + r0, r1 ^= nid) mirrored by the unicorn harness
 * - rt_trap / rt_bad_return: abort current test case via longjmp */
#include <stdio.h>
#include <stdlib.h>
#include <setjmp.h>
#include "guest.h"

jmp_buf g_rt_abort;
int g_rt_abort_armed;
uint32_t g_rt_abort_kind, g_rt_abort_addr;   /* 1 trap, 2 missing, 3 bad return */
unsigned long long g_rt_calls;

static void rt_abort(uint32_t kind, uint32_t addr) {
    g_rt_abort_kind = kind; g_rt_abort_addr = addr;
    if (g_rt_abort_armed) longjmp(g_rt_abort, 1);
    fprintf(stderr, "rt abort kind=%u addr=0x%08x\n", kind, addr);
    exit(2);
}

GuestFn rt_lookup(uint32_t target) {
    uint32_t lo = 0, hi = g_func_count;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        uint32_t a = g_func_table[mid].addr;
        if (a == target) return g_func_table[mid].fn;
        if (a < target) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

void rt_call(GuestCtx *c, uint32_t target) {
    GuestFn f = rt_lookup(target);
    g_rt_calls++;
    if (!f) rt_abort(2, target);
    f(c);
}

void rt_import(GuestCtx *c, uint32_t nid) {
    c->r[0] = (nid ^ 0xA5A5A5A5u) + c->r[0];
    c->r[1] ^= nid;
}

void rt_trap(GuestCtx *c, uint32_t addr) { (void)c; rt_abort(1, addr); }
void rt_bad_return(GuestCtx *c, uint32_t pc) { (void)c; rt_abort(3, pc); }
void rt_spin_wait(uint32_t level) { (void)level; }

intptr_t *rt_setjmp_slot(GuestCtx *c) { static intptr_t slot[8]; (void)c; return slot; }
