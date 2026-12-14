/* fiber.c — SceFiber on host fibers. One GuestCtx per host thread: a switch saves the register file
 * of the context being left and the resumed context restores its own (register locals of generated
 * code are flushed to/reloaded from c around every import call, so swapping c's contents is enough).
 * Each guest fiber runs on the guest stack the game supplies (addrContext/sizeContext) plus a host
 * stack for the generated C frames. */
#include "rt.h"
#include "hostfiber.h"
#include <stdlib.h>

typedef struct {
    uint32_t r[16]; uint32_t n, z, cf, v, q, ge; uint64_t d[32]; uint32_t fpscr;
} RegSave;

typedef struct Fiber {
    uint32_t gaddr;            /* guest SceFiber* */
    char name[32];
    uint32_t entry, arg_init, stack, stack_size;
    HostFiber *host;
    KThread *thread;
    RegSave regs;
    uint32_t incoming;         /* arg delivered by the context that switched to us */
    int started, finished;
    int own_stack;             /* stack came from mem_region_alloc (freed on re-init / finalize) */
    struct Fiber *next;
} Fiber;

/* per-thread "thread context" record */
typedef struct { RegSave regs; uint32_t incoming; uint32_t ret_ptr; } ThreadCtxRec;
static __thread ThreadCtxRec t_threadrec;
static __thread Fiber *t_cur;           /* running fiber, NULL = thread context */

static Fiber *g_fibers;
static pthread_mutex_t g_fiber_lock = PTHREAD_MUTEX_INITIALIZER;

static Fiber *fiber_find(uint32_t gaddr) {
    pthread_mutex_lock(&g_fiber_lock);
    Fiber *f = g_fibers;
    while (f && f->gaddr != gaddr) f = f->next;
    pthread_mutex_unlock(&g_fiber_lock);
    return f;
}

static void regs_save(GuestCtx *c, RegSave *s) {
    memcpy(s->r, c->r, sizeof s->r);
    s->n = c->n; s->z = c->z; s->cf = c->c; s->v = c->v; s->q = c->q; s->ge = c->ge;
    memcpy(s->d, c->vfp.d, sizeof s->d); s->fpscr = c->fpscr;
}
static void regs_load(GuestCtx *c, const RegSave *s) {
    memcpy(c->r, s->r, sizeof s->r);
    c->n = s->n; c->z = s->z; c->c = s->cf; c->v = s->v; c->q = s->q; c->ge = s->ge;
    memcpy(c->vfp.d, s->d, sizeof s->d); c->fpscr = s->fpscr;
}

static void fiber_main(void *arg);

/* leave the current context (save regs), enter `to` (NULL = thread). Returns when resumed;
 * the caller then restores its own registers. */
static void switch_to(GuestCtx *c, Fiber *to, uint32_t arg) {
    Fiber *from = t_cur;
    HostFiber *from_h = from ? from->host : hf_thread();
    regs_save(c, from ? &from->regs : &t_threadrec.regs);
    t_cur = to;
    if (to) {
        to->incoming = arg;
        if (!to->started) {
            to->started = 1;
            to->host = hf_create(16u << 20, fiber_main, to);
            if (!to->host) rt_fatal("fiber: cannot create host fiber");
        }
        hf_switch(from_h, to->host);
    } else {
        t_threadrec.incoming = arg;
        hf_switch(from_h, hf_thread());
    }
    /* resumed: restore our own registers */
    t_cur = from;
    regs_load(c, from ? &from->regs : &t_threadrec.regs);
}

static void fiber_main(void *arg) {
    Fiber *f = (Fiber *)arg;
    GuestCtx *c = rt_current_ctx();
    /* fresh register state on the fiber's guest stack */
    memset(c->r, 0, sizeof c->r);
    c->r[13] = (f->stack + f->stack_size) & ~7u;
    rt_call_guest(c, f->entry, 2, f->arg_init, f->incoming);
    /* entry returned: behave like sceFiberReturnToThread(0) and never come back */
    f->finished = 1;
    RT_LOGI("fiber '%s' entry returned", f->name);
    for (;;) switch_to(c, NULL, 0);
}

static void fb_Initialize(GuestCtx *c) {
    /* (SceFiber *fiber, name, entry, argOnInitialize, addrContext, sizeContext, optParam) */
    uint32_t g = ARG(0);
    Fiber *f = fiber_find(g);
    if (!f) {
        f = (Fiber *)calloc(1, sizeof *f);
        pthread_mutex_lock(&g_fiber_lock); f->next = g_fibers; g_fibers = f; pthread_mutex_unlock(&g_fiber_lock);
    } else if (f->host) { hf_destroy(f->host); f->host = NULL; }
    f->gaddr = g;
    snprintf(f->name, sizeof f->name, "%s", G2HS(ARG(1)) ? G2HS(ARG(1)) : "fiber");
    if (f->own_stack) { mem_region_free(f->stack); f->own_stack = 0; }   /* 0.21.1: re-init used to leak a 64 KB stack each time (region 0 full after ~28 min -> crash) */
    f->entry = ARG(2); f->arg_init = ARG(3); f->stack = ARG(4); f->stack_size = ARG(5);
    f->started = f->finished = 0;
    if (!f->stack || !f->stack_size) {   /* no context memory given: allocate a guest stack */
        f->stack_size = 64 * 1024;
        f->stack = mem_region_alloc(0, f->stack_size, 0x1000);
        f->own_stack = f->stack != 0;
        if (!f->stack) RT_LOGE("fiber '%s': no guest memory for its stack", f->name);
    }
    memset(G2H(g), 0, 128);
    snprintf((char *)G2H(g), 32, "%s", f->name);
    RT_LOGI("fiber init '%s' @%08x entry %08x stack %08x+%x", f->name, g, f->entry, f->stack, f->stack_size);
    RET(0);
}
static void fb_Finalize(GuestCtx *c) {
    Fiber *f = fiber_find(ARG(0));
    if (!f) { RET(0x80590002); return; }
    if (f->host && f != t_cur) { hf_destroy(f->host); f->host = NULL; }
    if (f->own_stack && f != t_cur) { mem_region_free(f->stack); f->own_stack = 0; f->stack = 0; }
    f->started = 0;
    RET(0);
}
static void fb_Run(GuestCtx *c) {
    /* (fiber, argOnRunTo, SceUInt32 *argOnReturn) : thread -> fiber */
    Fiber *f = fiber_find(ARG(0));
    if (!f || f->finished) { RET(0x80590002); return; }
    if (t_cur) { RET(0x80590004 /* SCE_FIBER_ERROR_PERMISSION */); return; }
    uint32_t retp = ARG(2);
    if (f->started && f->thread && f->thread != kthread_self()) RT_LOGW("fiber '%s' migrates between threads (run)", f->name);
    f->thread = kthread_self();
    switch_to(c, f, ARG(1));
    if (retp) W32(c, retp, t_threadrec.incoming);
    RET(0);
}
static void fb_Switch(GuestCtx *c) {
    /* (fiber, argOnRunTo, SceUInt32 *argOnRun) : fiber -> fiber */
    Fiber *f = fiber_find(ARG(0));
    if (!f || f->finished) { RET(0x80590002); return; }
    if (!t_cur) { RET(0x80590004); return; }
    uint32_t runp = ARG(2);
    Fiber *self = t_cur;
    if (f->started && f->thread && f->thread != kthread_self()) RT_LOGW("fiber '%s' migrates between threads (switch)", f->name);
    f->thread = kthread_self();
    switch_to(c, f, ARG(1));
    if (runp) W32(c, runp, self->incoming);
    RET(0);
}
static void fb_ReturnToThread(GuestCtx *c) {
    /* (argOnReturn, SceUInt32 *argOnRun) */
    Fiber *self = t_cur;
    if (!self) { RET(0x80590004); return; }
    uint32_t runp = ARG(1);
    switch_to(c, NULL, ARG(0));
    if (runp) W32(c, runp, self->incoming);
    RET(0);
}
static void fb_GetSelf(GuestCtx *c) { if (ARG(0)) W32(c, ARG(0), t_cur ? t_cur->gaddr : 0); RET(t_cur ? 0 : 0x80590004); }

const RtExport rt_exports_core_fiber[] = {
    E(_sceFiberInitializeImpl, fb_Initialize), E(sceFiberFinalize, fb_Finalize), E(sceFiberRun, fb_Run),
    E(sceFiberSwitch, fb_Switch), E(sceFiberReturnToThread, fb_ReturnToThread), E(sceFiberGetSelf, fb_GetSelf),
    { 0, 0, 0 }
};
