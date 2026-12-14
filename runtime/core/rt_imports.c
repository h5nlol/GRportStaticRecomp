/* rt_imports.c — NID dispatch (merged subsystem export tables), import ring buffer, rt_call,
 * rt_call_guest, native thunks, UID table. */
#include "rt.h"
#include <stdarg.h>
#include <stdlib.h>
#include <stdatomic.h>

/* ---- NID names (generated) ---- */
typedef struct { uint32_t nid; const char *lib, *name; int var; } NidName;
static const NidName g_nid_names[] = {
#include "nid_names.inc"
};
#define NNID ((int)(sizeof g_nid_names / sizeof g_nid_names[0]))

static const NidName *nid_info(uint32_t nid) {
    for (int i = 0; i < NNID; i++) if (g_nid_names[i].nid == nid) return &g_nid_names[i];
    return NULL;
}
const char *imports_name(uint32_t nid) { const NidName *n = nid_info(nid); return n ? n->name : "?"; }

/* ---- subsystem tables (present only if their subdirectory was built) ---- */
#ifdef RT_HAVE_GXM
extern const RtExport rt_exports_gxm[];
#endif
#ifdef RT_HAVE_MEDIA
extern const RtExport rt_exports_media[];
#endif
#ifdef RT_HAVE_INPUT
extern const RtExport rt_exports_input[];
#endif

/* ---- hash table nid -> export ---- */
#define HBITS 12
#define HSIZE (1u << HBITS)
typedef struct { uint32_t nid; RtImportFn fn; const char *name; const char *sub; atomic_int warned; } HEnt;
static HEnt g_hash[HSIZE];
static int g_hash_used;
static pthread_mutex_t g_tab_lock = PTHREAD_MUTEX_INITIALIZER;   /* hash inserts, thunks, uids */

static HEnt *hfind(uint32_t nid, int insert) {
    uint32_t h = (nid * 2654435761u) >> (32 - HBITS);
    for (uint32_t i = 0; i < HSIZE; i++) {
        HEnt *e = &g_hash[(h + i) & (HSIZE - 1)];
        if (e->nid == nid && (e->fn || e->name)) return e;
        if (!e->nid && !e->fn && !e->name) {
            if (!insert) return NULL;
            e->nid = nid; g_hash_used++;
            return e;
        }
    }
    return NULL;
}

/* functions replaced by the core-override table, so overrides can chain to the subsystem version */
static struct { uint32_t nid; RtImportFn fn; } g_prev[64]; static int g_nprev;
RtImportFn rt_import_prev(uint32_t nid) {
    for (int i = 0; i < g_nprev; i++) if (g_prev[i].nid == nid) return g_prev[i].fn;
    return NULL;
}
static void merge(const RtExport *t, const char *sub) {
    if (!t) return;
    int n = 0;
    for (; t->nid || t->fn; t++, n++) {
        HEnt *e = hfind(t->nid, 1);
        if (!e) { RT_LOGE("imports: hash full"); return; }
        if (!strcmp(sub, "core-override") && g_nprev < 64) { g_prev[g_nprev].nid = t->nid; g_prev[g_nprev].fn = e->fn; g_nprev++; }
        if (e->fn && strcmp(e->sub, sub) != 0)
            RT_LOGD("imports: %s overrides %s for %s", sub, e->sub, t->name);
        e->fn = t->fn; e->name = t->name; e->sub = sub;
    }
    RT_LOGI("imports: %d exports from %s", n, sub);
}

void imports_init(void) {
    merge(rt_exports_core_stubs, "core");
    merge(rt_exports_core_kernel, "core");
    merge(rt_exports_core_sync, "core");
    merge(rt_exports_core_libc, "core");
    merge(rt_exports_core_io, "core");
    merge(rt_exports_core_fios, "core");
    merge(rt_exports_core_fiber, "core");
#ifdef RT_HAVE_GXM
    merge(rt_exports_gxm, "gxm");
#endif
#ifdef RT_HAVE_MEDIA
    merge(rt_exports_media, "media");
#endif
#ifdef RT_HAVE_INPUT
    merge(rt_exports_input, "input");
#endif
    merge(rt_exports_core_overrides, "core-override");
    int impl = 0;
    for (int i = 0; i < NNID; i++) { HEnt *e = hfind(g_nid_names[i].nid, 0); if (e && e->fn) impl++; }
    RT_LOGI("imports: %d/%d game imports implemented", impl, NNID);
}

/* ---- ring buffer of recent imports ---- */
typedef struct { uint32_t nid, r0, r1, r2, r3, lr; int32_t tid; uint64_t t; } Recent;
#define NRECENT 256
static Recent g_recent[NRECENT];
static atomic_uint g_recent_idx;

void imports_dump_recent(FILE *f) {
    unsigned end = atomic_load(&g_recent_idx);
    unsigned n = end < NRECENT ? end : NRECENT;
    fprintf(f, "---- last %u imports (oldest first) ----\n", n);
    for (unsigned i = end - n; i != end; i++) {
        Recent *r = &g_recent[i % NRECENT];
        const NidName *nn = nid_info(r->nid);
        fprintf(f, "  [%10.3f ms] thr %08x %s::%s(%08x, %08x, %08x, %08x) lr=%08x\n", r->t / 1000.0, (unsigned)r->tid,
                nn ? nn->lib : "?", nn ? nn->name : "?", r->r0, r->r1, r->r2, r->r3, r->lr);
    }
}

int g_trace_imports;   /* set by GR_TRACE_IMPORTS=1 */

void rt_import(GuestCtx *c, uint32_t nid) {
    unsigned i = atomic_fetch_add(&g_recent_idx, 1) % NRECENT;
    Recent *r = &g_recent[i];
    r->nid = nid; r->r0 = c->r[0]; r->r1 = c->r[1]; r->r2 = c->r[2]; r->r3 = c->r[3]; r->lr = c->r[14];
    r->tid = c->thread ? ((KThread *)c->thread)->uid : 0; r->t = rt_time_us();
    if (c->thread) { KThread *kt = (KThread *)c->thread; kt->last_nid = nid; kt->last_lr = c->r[14]; kt->last_t = r->t; }
    HEnt *e = hfind(nid, 0);
    if (g_trace_imports) {
        const NidName *nn = nid_info(nid);
        rt_log(RT_LOG_DEBUG, "call %s(%08x, %08x, %08x, %08x) lr=%08x", nn ? nn->name : "?", c->r[0], c->r[1], c->r[2], c->r[3], c->r[14]);
    }
    if (e && e->fn) {
        KThread *kt2 = (KThread *)c->thread; uint32_t prev_in = 0;
        if (kt2) { prev_in = kt2->in_nid; kt2->in_nid = nid; }
        e->fn(c);
        if (kt2) kt2->in_nid = prev_in;
        if (g_trace_imports >= 2) { const NidName *nn = nid_info(nid); rt_log(RT_LOG_DEBUG, "  ret %s -> %08x", nn ? nn->name : "?", c->r[0]); }
        return;
    }
    if (!e) {
        pthread_mutex_lock(&g_tab_lock);
        e = hfind(nid, 1);
        if (e && !e->name) { const NidName *nn = nid_info(nid); e->name = nn ? nn->name : "?"; e->sub = "unimpl"; }
        pthread_mutex_unlock(&g_tab_lock);
    }
    if (e && atomic_exchange(&e->warned, 1) == 0) {
        const NidName *nn = nid_info(nid);
        RT_LOGW("UNIMPL %s::%s (nid %08x) args %08x %08x %08x %08x lr=%08x", nn ? nn->lib : loader_nid_lib(nid),
                nn ? nn->name : "?", nid, c->r[0], c->r[1], c->r[2], c->r[3], c->r[14]);
    }
    c->r[0] = 0;
}

/* ---- function table lookup ---- */
static struct { uint32_t addr; GuestFn fn; } *g_lk_tab;   /* open-addressed hash of g_func_table (indirect calls are hot) */
static uint32_t g_lk_mask;
/* direct-mapped table over the code segment: index (addr - LK_BASE) >> 1 -> 1 + index into g_func_table (0 = none);
 * the hash above is the fallback for addresses outside the segment. */
#define LK_BASE 0x81000000u
static uint32_t *g_lk_dm; static uint32_t g_lk_dm_n;
static pthread_once_t g_lk_once = PTHREAD_ONCE_INIT;
static void lk_build(void) {
    uint32_t sz = 1; while (sz < (uint32_t)g_func_count * 2u + 16u) sz <<= 1;
    __typeof__(g_lk_tab) tab = calloc(sz, sizeof *tab); g_lk_mask = sz - 1;
    for (size_t i = 0; i < (size_t)g_func_count; i++) {
        uint32_t a = g_func_table[i].addr & ~1u, h = (a * 2654435761u) >> 7;
        while (tab[h & g_lk_mask].addr) h++;
        tab[h & g_lk_mask].addr = a; tab[h & g_lk_mask].fn = g_func_table[i].fn;
    }
    uint32_t hi = 0;
    for (size_t i = 0; i < (size_t)g_func_count; i++) { uint32_t a = g_func_table[i].addr & ~1u; if (a >= LK_BASE && a - LK_BASE < 0x04000000u && a > hi) hi = a; }
    if (hi) {
        uint32_t n = ((hi - LK_BASE) >> 1) + 1; uint32_t *dm = calloc(n, sizeof *dm);
        if (dm) {
            for (size_t i = 0; i < (size_t)g_func_count; i++) { uint32_t a = g_func_table[i].addr & ~1u; if (a >= LK_BASE && a - LK_BASE < 0x04000000u) if (!dm[(a - LK_BASE) >> 1]) dm[(a - LK_BASE) >> 1] = (uint32_t)i + 1; }
            g_lk_dm = dm; g_lk_dm_n = n;
        }
    }
    __atomic_store_n(&g_lk_tab, tab, __ATOMIC_RELEASE);
}
GuestFn rt_lookup(uint32_t addr) {
    addr &= ~1u;
    if (G_UNLIKELY(!__atomic_load_n(&g_lk_tab, __ATOMIC_ACQUIRE))) pthread_once(&g_lk_once, lk_build);
    uint32_t off = (addr - LK_BASE) >> 1;
    if (G_LIKELY(addr >= LK_BASE && off < g_lk_dm_n)) { uint32_t i = g_lk_dm[off]; return i ? g_func_table[i - 1].fn : NULL; }
    uint32_t h = (addr * 2654435761u) >> 7;
    for (;;) {
        uint32_t a = g_lk_tab[h & g_lk_mask].addr;
        if (a == addr) return g_lk_tab[h & g_lk_mask].fn;
        if (!a) return NULL;
        h++;
    }
}

/* ---- native thunks ---- */
typedef struct { RtImportFn fn; const char *name; } Thunk;
static Thunk g_thunks[GMAP_THUNK_SIZE / 4];
static int g_nthunks;
uint32_t rt_make_thunk(RtImportFn fn, const char *name) {
    pthread_mutex_lock(&g_tab_lock);
    int i = g_nthunks++;
    g_thunks[i].fn = fn; g_thunks[i].name = name;
    pthread_mutex_unlock(&g_tab_lock);
    return GMAP_THUNK_BASE + 4u * (uint32_t)i;
}

static pthread_mutex_t g_missing_lock = PTHREAD_MUTEX_INITIALIZER;
void rt_note_missing(uint32_t target) {
    pthread_mutex_lock(&g_missing_lock);
    char path[1024];
    snprintf(path, sizeof path, "%s/missing_functions.txt", rt_meta_dir());
    int dup = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        char line[64]; unsigned v;
        while (fgets(line, sizeof line, f)) if (sscanf(line, "%x", &v) == 1 && v == (target & ~1u)) { dup = 1; break; }
        fclose(f);
    }
    if (!dup && (f = fopen(path, "a"))) { fprintf(f, "0x%08x%s\n", target & ~1u, (target & 1) ? " thumb" : " arm"); fclose(f); }
    pthread_mutex_unlock(&g_missing_lock);
}

/* Float-state signal for the input layer: PlayerActionFloat::update (0x8142abd0) is dispatched through the vtable, i.e. via rt_call. */
volatile uint64_t g_rt_float_tick_us;
/* debug: GR_PROBE_FN=hex,hex,.. (guest fns) dumps 128 words of r0 (this) after each indirect call to probe_fn_<addr>.txt */
static uint32_t g_probe_addr[8]; static FILE *g_probe_file[8]; static int g_probe_n; static uint32_t g_probe_fn;
__attribute__((constructor)) static void probe_fn_init(void) {
    const char *e = getenv("GR_PROBE_FN"); if (!e || !*e) return;
    char *dup = strdup(e), *sv = NULL;
    for (char *t = strtok_r(dup, ",", &sv); t && g_probe_n < 8; t = strtok_r(NULL, ",", &sv)) {
        uint32_t a = (uint32_t)strtoul(t, NULL, 16) & ~1u; char nm[64]; snprintf(nm, sizeof nm, "probe_fn_%08x.txt", a);
        g_probe_file[g_probe_n] = fopen(nm, "w"); g_probe_addr[g_probe_n++] = a; g_probe_fn = 1;
    }
    free(dup);
}
static void probe_fn_call(GuestCtx *c, GuestFn fn, uint32_t target) {
    uint32_t th = c->r[0]; int k = -1;
    for (int i = 0; i < g_probe_n; i++) if (g_probe_addr[i] == (target & ~1u)) k = i;
    fn(c);
    if (k < 0 || !g_probe_file[k]) return;
    FILE *f = g_probe_file[k];
    fprintf(f, "%.4f %08x", (double)rt_time_us() / 1e6, th);
    for (uint32_t o = 0; o < 0x200; o += 4) fprintf(f, " %08x", rt_r32(c, th + o));
    fputc(10, f); fflush(f);
}
/* debug (meta/timing_audit.md): GR_PROBE_CALLHIST=1 counts indirect calls per target between GR_PROBE_T0 and GR_PROBE_T1
 * (seconds, log clock) and writes callhist.txt ("target count calls_per_second") once T1 has passed. Finds per-frame
 * virtual update methods of a scene; disabled = one predictable branch. */
#define CH_N 65536u
static uint32_t g_ch_key[CH_N], g_ch_cnt[CH_N]; static int g_ch_on = -1, g_ch_done; static double g_ch_t0, g_ch_t1;
static void callhist_init(void) {
    const char *e = getenv("GR_PROBE_CALLHIST"); g_ch_on = (e && *e && *e != '0') ? 1 : 0;
    const char *a = getenv("GR_PROBE_T0"), *b = getenv("GR_PROBE_T1");
    g_ch_t0 = a ? atof(a) : 0; g_ch_t1 = b ? atof(b) : 1e9;
}
static void callhist_dump(void) {
    FILE *f = fopen("callhist.txt", "w"); if (!f) return;
    double w = g_ch_t1 - g_ch_t0; if (w <= 0) w = 1;
    for (uint32_t i = 0; i < CH_N; i++) if (g_ch_key[i]) fprintf(f, "%08x %u %.2f\n", g_ch_key[i], g_ch_cnt[i], g_ch_cnt[i] / w);
    fclose(f); RT_LOGI("callhist: written (window %.1f-%.1f s)", g_ch_t0, g_ch_t1);
}
static void callhist_add(uint32_t t) {
    double now = (double)rt_time_us() / 1e6;
    if (now < g_ch_t0) return;
    if (now > g_ch_t1) { if (!__atomic_exchange_n(&g_ch_done, 1, __ATOMIC_ACQ_REL)) callhist_dump(); return; }
    t &= ~1u; uint32_t h = (t * 2654435761u) >> 16;
    for (uint32_t k = 0; k < CH_N; k++, h = (h + 1) & (CH_N - 1)) {
        uint32_t cur = __atomic_load_n(&g_ch_key[h], __ATOMIC_ACQUIRE);
        if (cur == t) { __atomic_fetch_add(&g_ch_cnt[h], 1, __ATOMIC_RELAXED); return; }
        if (!cur) { uint32_t z = 0; if (__atomic_compare_exchange_n(&g_ch_key[h], &z, t, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) || z == t) { __atomic_fetch_add(&g_ch_cnt[h], 1, __ATOMIC_RELAXED); return; } }
    }
}
void rt_call(GuestCtx *c, uint32_t target) {
    if (G_UNLIKELY((target & ~1u) == 0x8142abd0u)) g_rt_float_tick_us = rt_time_us();
    if (G_UNLIKELY(g_ch_on != 0)) { if (g_ch_on < 0) callhist_init(); if (g_ch_on > 0 && !g_ch_done) callhist_add(target); }
    GuestFn fn = rt_lookup(target);
    /* cam:pl_slide::update (0x8106a632) rolls the camera by the gyro quaternion q_rel (0x8168c2d0), which our slide
       steering drives with an injected tilt. Hide q_rel from the camera only (identity), steering still reads it.
       GR_SLIDE_CAM_ROLL=1 restores the Vita roll. ponytail: also drops real-gyro pitch in the slide camera; strip only
       the Z-roll from q_rel if gyro users miss it (meta/slide_camera.md option A keeps pitch). */
    if (G_UNLIKELY((target & ~1u) == 0x8106a632u) && fn) {
        static int level = -1;
        if (level < 0) { const char *e = getenv("GR_SLIDE_CAM_ROLL"); level = !(e && atoi(e) != 0); }
        if (level) {
            uint32_t *q = (uint32_t *)rt_g2h(0x8168c2d0u), save[4];
            memcpy(save, q, sizeof save);
            q[0] = q[1] = q[2] = 0; q[3] = 0x3f800000u;
            fn(c);
            memcpy(q, save, sizeof save);
            return;
        }
    }
    if (G_UNLIKELY(g_probe_fn != 0) && fn) { uint32_t a_ = target & ~1u; for (int i_ = 0; i_ < g_probe_n; i_++) if (g_probe_addr[i_] == a_) { probe_fn_call(c, fn, target); return; } }
    if (fn) { fn(c); return; }
    uint32_t a = target & ~1u;
    if (a >= GMAP_THUNK_BASE && a < GMAP_THUNK_BASE + GMAP_THUNK_SIZE) {
        Thunk *t = &g_thunks[(a - GMAP_THUNK_BASE) / 4];
        if (t->fn) { t->fn(c); return; }
    }
    uint32_t nid = loader_stub_to_nid(a);
    if (nid) { rt_import(c, nid); return; }
    rt_note_missing(target);
    rt_fatal("missing function 0x%08x (called from lr=%08x)", target, c->r[14]);
}

void rt_bad_return(GuestCtx *c, uint32_t pc) {
    /* A guest function returned to an address other than the one it was called from
     * (longjmp-like control flow or a tail return into a different frame). Continue by calling it. */
    static atomic_int n;
    if (pc == GMAP_RET_MAGIC) return;
    if (atomic_fetch_add(&n, 1) < 50) RT_LOGW("bad return to %08x (lr=%08x sp=%08x)", pc, c->r[14], c->r[13]);
    rt_call(c, pc);
}

void rt_trap(GuestCtx *c, uint32_t addr) {
    rt_fatal("trap at %08x (unsupported/undefined instruction; r0=%08x lr=%08x sp=%08x)", addr, c->r[0], c->r[14], c->r[13]);
}

/* ---- calling guest code ---- */
static uint64_t call_guest_v(GuestCtx *c, uint32_t addr, int nargs, va_list ap) {
    uint32_t saved[16];
    memcpy(saved, c->r, sizeof saved);
    uint32_t args[16];
    if (nargs > 16) nargs = 16;
    for (int i = 0; i < nargs; i++) args[i] = va_arg(ap, uint32_t);
    for (int i = 0; i < nargs && i < 4; i++) c->r[i] = args[i];
    uint32_t sp = c->r[13];
    if (nargs > 4) {
        sp -= 4u * (uint32_t)(nargs - 4);
        sp &= ~7u;
        for (int i = 4; i < nargs; i++) rt_w32(c, sp + 4u * (uint32_t)(i - 4), args[i]);
    } else sp &= ~7u;
    c->r[13] = sp;
    c->r[14] = GMAP_RET_MAGIC;
    rt_call(c, addr);
    uint64_t res = (uint64_t)c->r[0] | ((uint64_t)c->r[1] << 32);
    memcpy(c->r + 2, saved + 2, sizeof(uint32_t) * 14);
    return res;
}
uint32_t rt_call_guest(GuestCtx *c, uint32_t addr, int nargs, ...) {
    va_list ap; va_start(ap, nargs);
    uint64_t r = call_guest_v(c, addr, nargs, ap);
    va_end(ap);
    return (uint32_t)r;
}
uint64_t rt_call_guest64(GuestCtx *c, uint32_t addr, int nargs, ...) {
    va_list ap; va_start(ap, nargs);
    uint64_t r = call_guest_v(c, addr, nargs, ap);
    va_end(ap);
    return r;
}

/* ---- UID table ---- */
#define NUID 65536
static struct { void *obj; int type; } g_uids[NUID];
static int g_uid_next = 1;
#define UID_BASE 0x40010000
int32_t rt_uid_alloc(void *obj, int type) {
    pthread_mutex_lock(&g_tab_lock);
    for (int n = 0; n < NUID; n++) {
        int i = g_uid_next;
        g_uid_next = (g_uid_next + 1) % NUID; if (!g_uid_next) g_uid_next = 1;
        if (!g_uids[i].obj) {
            g_uids[i].obj = obj; g_uids[i].type = type;
            pthread_mutex_unlock(&g_tab_lock);
            return UID_BASE + i * 2 + 1;
        }
    }
    pthread_mutex_unlock(&g_tab_lock);
    return (int32_t)SCE_KERNEL_ERROR_NO_MEMORY;
}
static int uid_index(int32_t uid) {
    int32_t i = (uid - UID_BASE - 1);
    if (i < 0 || (i & 1)) return -1;
    i >>= 1;
    return i < NUID ? i : -1;
}
void *rt_uid_get(int32_t uid, int type) {
    int i = uid_index(uid);
    if (i < 0) return NULL;
    if (type && g_uids[i].type != type) return NULL;
    return g_uids[i].obj;
}
void rt_uid_free(int32_t uid) {
    int i = uid_index(uid);
    if (i >= 0) { g_uids[i].obj = NULL; g_uids[i].type = 0; }
}
