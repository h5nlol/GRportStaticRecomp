/* fios.c — native SceFios2 (replaces game-shipped libfios2.suprx).
 * All operations complete synchronously; async variants return an op handle whose result is kept
 * until sceFiosOpDelete. Archives mounted with sceFiosArchiveMountSync (PSARC dearchiver filter)
 * are served by psarc.c; everything else maps to host files through io_translate().
 *
 * ABI notes (AAPCS softfp): SceFiosSize/SceFiosOffset are int64 -> even register pair or 8-aligned
 * stack slot; SceFiosBuffer {void*,size_t} by value takes 2 words. */
#include "rt.h"
#include "psarc.h"
#include <ctype.h>
#include <stdlib.h>
#include <math.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>
#ifndef _WIN32
#include <unistd.h>   /* ftruncate (Android/bionic needs it explicitly) */
#endif

#define FIOS_OK                 0
/* Confirmed from game code: EOF = 0x80820010 (DHRead loop at 0x810039d8), BAD_OP = 0x8082000A (op-done
 * poll at 0x810034bc treats "op no longer exists" as finished). The numbering matches the PS3 FIOS list
 * shifted by one, which gives the others (BAD_PATH/BAD_FH/NOENT are inferred). */
#define FIOS_ERROR_TOO_MANY     0x80820002
#define FIOS_ERROR_BAD_PATH     0x80820005
#define FIOS_ERROR_BAD_OP       0x8082000A
#define FIOS_ERROR_BAD_FH       0x8082000B
#define FIOS_ERROR_EOF          0x80820010
#define FIOS_ERROR_NOENT        0x80820005   /* = BAD_PATH; the game asserts (spins at 0x81001aa8) on anything but 5, 0xB, 0xC */
#define FIOS_ERROR_ACCESS       0x8082000C

typedef struct { int used; FILE *f; Psarc *arc; int entry; uint64_t pos, size; char path[512]; int is_mount; uint8_t *mem; } FFh;
typedef struct { int used; DIR *d; Psarc *arc; char dir[512]; int idx; char host[1024]; PsarcChild *kids; int nkids; } FDh;
typedef struct { int used; int32_t id; int64_t result; uint32_t err; } FOp;
typedef struct { char point[256]; size_t len; Psarc *arc; int32_t fh; } FMount;

#define NFH 512
#define NDH 64
#define NOP 1024
static FFh g_fh[NFH]; static FDh g_dh[NDH]; static FOp g_op[NOP];
static FMount g_mounts[16]; static int g_nmounts;
static pthread_mutex_t g_flock = PTHREAD_MUTEX_INITIALIZER;
static int g_psarc_filter;

static int32_t g_op_next = 1;
/* op handles are unique (never reused while the game might still poll an old one): slot = id % NOP */
static int32_t op_new(int64_t result, uint32_t err) {
    pthread_mutex_lock(&g_flock);
    for (int n = 0; n < NOP; n++) {
        int32_t id = g_op_next++;
        if (g_op_next <= 0) g_op_next = 1;
        FOp *o = &g_op[id % NOP];
        if (o->used || id % NOP == 0) continue;
        o->used = 1; o->id = id; o->result = result; o->err = err;
        pthread_mutex_unlock(&g_flock); return id;
    }
    pthread_mutex_unlock(&g_flock);
    RT_LOGE("fios: op table full");
    return 0;
}
static FOp *op_get(int32_t op) { FOp *o = op > 0 ? &g_op[op % NOP] : NULL; return (o && o->used && o->id == op) ? o : NULL; }


/* ---------------- completion callbacks ----------------
 * SceFiosOpAttr: +0 s64 deadline, +8 pCallback, +0xC pCallbackContext, +0x10 prio|flags, ...
 * callback(int)(void *ctx, SceFiosOp op, SceFiosOpEvent event, int err); event 1 = COMPLETE.
 * Real FIOS calls it from its own thread after the op finishes; we queue and run them on a
 * runtime-created guest thread so the op handle is already returned to the caller. */
typedef struct CbItem { uint32_t cb, ctx; int32_t op; uint32_t err; struct CbItem *next; } CbItem;
static CbItem *g_cbq_head, *g_cbq_tail;
static pthread_mutex_t g_cbq_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cbq_cv = PTHREAD_COND_INITIALIZER;
static int g_cb_thread;

static void fios_cb_thread(GuestCtx *c) {
    for (;;) {
        pthread_mutex_lock(&g_cbq_lock);
        while (!g_cbq_head) pthread_cond_wait(&g_cbq_cv, &g_cbq_lock);
        CbItem *it = g_cbq_head; g_cbq_head = it->next; if (!g_cbq_head) g_cbq_tail = NULL;
        pthread_mutex_unlock(&g_cbq_lock);
        rt_call_guest(c, it->cb, 4, it->ctx, (uint32_t)it->op, 1u, it->err);
        free(it);
    }
}
static int32_t op_done(GuestCtx *c, uint32_t attr, int64_t result, uint32_t err) {
    int32_t op = op_new(result, err);
    uint32_t cb = attr ? R32(c, attr + 8) : 0;
    if (cb && op) {
        if (!g_cb_thread) {
            g_cb_thread = 1;
            int32_t t = kthread_create("FIOS2 callback (rt)", rt_make_thunk(fios_cb_thread, "fios_cb_thread"), 140, 0x10000, 0, 0);
            kthread_start(t, 0, 0);
        }
        CbItem *it = (CbItem *)calloc(1, sizeof *it);
        it->cb = cb; it->ctx = R32(c, attr + 0xC); it->op = op; it->err = err;
        pthread_mutex_lock(&g_cbq_lock);
        if (g_cbq_tail) g_cbq_tail->next = it; else g_cbq_head = it;
        g_cbq_tail = it;
        pthread_cond_signal(&g_cbq_cv);
        pthread_mutex_unlock(&g_cbq_lock);
    }
    return op;
}

static FFh *fh_get(int32_t fh) { return (fh > 0 && fh < NFH && g_fh[fh].used) ? &g_fh[fh] : NULL; }
static int32_t fh_new(void) {
    pthread_mutex_lock(&g_flock);
    for (int i = 1; i < NFH; i++) if (!g_fh[i].used) { memset(&g_fh[i], 0, sizeof g_fh[i]); g_fh[i].used = 1; pthread_mutex_unlock(&g_flock); return i; }
    pthread_mutex_unlock(&g_flock);
    return 0;
}

/* resolve a fios path: archive (arc, entry) or host path */
static int resolve(const char *path, Psarc **arc, const char **inner, char *host, size_t cap) {
    *arc = NULL;
    for (int i = 0; i < g_nmounts; i++) {
        FMount *m = &g_mounts[i];
        if (!strncmp(path, m->point, m->len) && (path[m->len] == '/' || path[m->len] == 0 || m->point[m->len - 1] == '/')) {
            *arc = m->arc; *inner = path + m->len;
            return 1;
        }
    }
    io_translate(path, host, cap);
    return 0;
}

static uint16_t rd16_le(const uint8_t *p) { uint16_t v; memcpy(&v, p, 2); return v; }
static uint32_t rd32_le(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr16_le(uint8_t *p, uint16_t v) { memcpy(p, &v, 2); }
static void wr32_le(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static int finish_tri_enabled(void) {
    static int en = -1;
    if (en < 0) { const char *e = getenv("GR_FINISH_TRIANGLE"); en = !(e && *e == '0'); }
    return en;
}
/* PS4-style controls (L2+R2 = gravity slide). Same env var and default (on) as the Android layer
 * (platform_android.cpp g_ps4_controls); the desktop SDL layer always maps L2+R2 to the slide. */
static int ps4_controls_enabled(void) {
    static int en = -1;
    if (en < 0) { const char *e = getenv("GR_PS4_CONTROLS"); en = !(e && *e && atoi(e) == 0); }
    return en;
}

static int ci_eq_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
    return 1;
}

/* ---- txb text patches (txbL format: meta/finisher_saveslot.md) ----
 * A patched record is appended (4-byte aligned) to an in-memory copy of the file and offs[idx] is
 * pointed at it; any check failing leaves that record (or the whole file) as shipped. */
enum { TXB_NONE = 0, TXB_INGAME_EP = 1, TXB_UI = 2, TXB_INGAME_CM = 3 };
/* Kind of ".../txb/<name>_<LANG>.txb" (case-insensitive, '/' or '\\'). */
static int txb_kind(const char *path) {
    static const struct { const char *prefix; int kind; } k[] = {
        { "ingame_ep_datafile1_", TXB_INGAME_EP }, { "ui_datafile1_", TXB_UI }, { "ingame_cm_datafile1_", TXB_INGAME_CM } };
    if (!path) return TXB_NONE;
    size_t len = strlen(path), sep = len;
    if (len < 4 || !ci_eq_n(path + len - 4, ".txb", 4)) return TXB_NONE;
    for (size_t i = len; i > 0; i--)
        if (path[i - 1] == '/' || path[i - 1] == '\\') { sep = i - 1; break; }
    if (sep == len || sep < 3 || !ci_eq_n(path + sep - 3, "txb", 3)) return TXB_NONE;
    if (sep > 3 && path[sep - 4] != '/' && path[sep - 4] != '\\' && path[sep - 4] != ':') return TXB_NONE;
    const char *base = path + sep + 1;
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        size_t pl = strlen(k[i].prefix);
        if (strlen(base) > pl + 4 && ci_eq_n(base, k[i].prefix, pl)) return k[i].kind;
    }
    return TXB_NONE;
}

#define TXB_G "\001"   /* in a replacement: the next char is a button glyph (font_bank 3; i = L, j = R) */
typedef struct { const char *old, *rep; } TxbSub;   /* old == NULL: everything before the first ':' / '：'; "" = insert at start */
/* Gravity slide input description (Vita: hold both lower screen corners) -> L2 + R2. The button font
 * (font/Gravity_Gaiji.ttf) has no L2/R2 icons, so gaiji_patch() adds them as chars 'z' = L2 and 'Z' = R2.
 * One list for all four records and all languages; the first sub whose exact text occurs is applied. */
static const TxbSub k_slide_subs[] = {
    /* Ingame_EP 0xadfc4fe6 (tutorial "Gravity Slide") */
    { "Hold the bottom-left and bottom-right corners of the screen\n  at the same time to slide, and tilt the PS Vita system\n  to turn left or right. If you release one hand while tilting,\n  you can drift. Shake the system to jump.",
      "Hold " TXB_G "z + " TXB_G "Z at the same time to slide,\n  and steer with the left stick or by tilting the system.\n  Release one trigger while steering to drift.\n  Flick the system upward to jump." },   /* EN GB */
    { "Hold the bottom-left and bottom-right corners of the screen\n  at the same time to slide",
      "Hold " TXB_G "z + " TXB_G "Z at the same time\n  to slide" },   /* EN GB, shorter variant */
    { "die untere linke und rechte Bildschirmecke", TXB_G "z + " TXB_G "Z" },             /* DE */
    { "pulsada la esquina inferior izquierda y la inferior derecha\n  de la pantalla para deslizarte",
      "pulsados " TXB_G "z + " TXB_G "Z\n  para deslizarte" },                              /* ES */
    { "pulsadas las esquinas inferiores der. e izq. de la pantalla\n",
      "pulsados " TXB_G "z + " TXB_G "Z\n" },                                               /* LA */
    { "os cantos inferiores esq. e dir. da tela", TXB_G "z + " TXB_G "Z" },               /* BR */
    { "sur les deux coins inférieurs de l'écran", "sur " TXB_G "z + " TXB_G "Z" },          /* FR */
    { "Tocca entrambi gli angoli inferiori dello\n schermo (touchscreen) per scivolare.",
      "Tieni premuti " TXB_G "z + " TXB_G "Z per scivolare." },                             /* IT */
    /* UI 0x7821ea03 / 0x7921eb96 / 0x7a21ed29 (Gravity Slide power-up description) */
    { "(Hold the bottom-left and bottom-right corners of the screen)", "(Hold " TXB_G "z + " TXB_G "Z to slide, steer with the left stick or by tilting)" },
    { "(Pressione os cantos inferiores esquerdo e direito da tela)", "(Pressione " TXB_G "z + " TXB_G "Z)" },
    { "(Untere linke und untere rechte Bildschirmecke gedrückt halten)", "(" TXB_G "z + " TXB_G "Z gedrückt halten)" },
    { "(Mantener pulsadas las esq. inferior izquierda y derecha de la pantalla)", "(Mantener pulsados " TXB_G "z + " TXB_G "Z)" },
    { "(Maintenir les coins gauche et droit de l'écran)", "(Maintenir " TXB_G "z + " TXB_G "Z)" },
    { "(Tocca entrambi gli angoli inferiori dello schermo (touchscreen))", "(Tieni premuti " TXB_G "z + " TXB_G "Z)" },
    { "(Mantén pulsadas las esquinas inferiores izq. y der. de la pantalla.)", "(Mantén pulsados " TXB_G "z + " TXB_G "Z)" },
    /* both files */
    { "タッチスクリーンの左右端を同時にタッチし続けると", TXB_G "z + " TXB_G "Zを同時に押し続けると" },  /* JP */
    { "터치스크린의 좌우 가장자리를 동시에 계속 터치하면", TXB_G "z + " TXB_G "Z를 동시에 계속 누르면" },  /* KR */
    { "同時觸碰觸碰螢幕的左右端不放", "同時按住" TXB_G "z + " TXB_G "Z不放" },                         /* CT */
    { NULL, NULL } };
/* "opening_tap_message" (new-game apple tree, "Tap the Apple"): R (and R2) also hit the apple (runtime/input/input.c,
 * GR_APPLE_R2). The prompt shows the game's own R glyph (font_bank 3, 'j'; fb19: not the R2 glyph 'Z'). EN/GB get the
 * requested wording, every other language gets "[R]/" in front of its own text. */
static int apple_r2_enabled(void) {
    static int en = -1;
    if (en < 0) { const char *e = getenv("GR_APPLE_R2"); en = ps4_controls_enabled() && !(e && *e == '0'); }
    return en;
}
static const TxbSub k_apple_subs[] = {
    { "Tap the Apple", TXB_G "j" "/tap to hit the apple" },   /* EN GB */
    { "", TXB_G "j" "/" },
    { NULL, NULL } };
/* Evade prompts (fb19): the game's evade is a swipe; here R2 + left stick does it too (runtime/input). 'Z' = R2, 'k' = left stick. */
static const TxbSub k_evade_subs[] = {
    { "Swipe Screen: Evade", TXB_G "Z" " + " TXB_G "k" " or swipe screen to evade" },                 /* Ingame_EP 0xcafa2233 */
    { "Swipe Screen (in the air): Evade", TXB_G "Z" " + " TXB_G "k" " or swipe screen to evade in the air" },   /* 0x9e000ebc */
    { NULL, NULL } };
static const TxbSub k_evade_tut_subs[] = {   /* Ingame_EP 0x0ea412ae tutorial "Evade" popup */
    { "Swipe the screen to evade", "Press " TXB_G "Z" " + " TXB_G "k" " or swipe the screen to evade" },
    { NULL, NULL } };
static const TxbSub k_evade_ui_subs[] = {   /* UI power-up descriptions "(Swipe Screen: Evade)" */
    { "(Swipe Screen: Evade)", "(" TXB_G "Z" " + " TXB_G "k" " or swipe screen to evade)" },
    { NULL, NULL } };
/* Device wording (fb19): "tilt the PS Vita system" -> "tilt the system" in every EN / GB record (generic pass in txb_patch_archive). */
static int vita_word_enabled(void) { return 1; }
static const TxbSub k_vita_subs[] = {
    { "PS Vita system", "system" }, { "PlayStation®" "Vita system", "system" }, { "PlayStation Vita system", "system" },
    { "PlayStation®" "Vita", "system" }, { "PlayStation Vita", "system" }, { "PS Vita", "system" },
    { NULL, NULL } };
/* "common_finish": "Touch: Finish This!" -> Triangle glyph + localized text from the ':' on */
static const TxbSub k_finish_subs[] = { { NULL, TXB_G "f" }, { NULL, NULL } };

/* pill button icon (GR_PILL_BUTTONS): the bottom choice bubbles show the game's own button glyph at the end opposite the paw */
enum { PILL_NONE = 0, PILL_CROSS_L = 1, PILL_CIRCLE_R = 2, PILL_TRIANGLE_R = 3 };
static int pill_buttons_enabled(void) {
    static int en = -1;
    if (en < 0) { const char *e = getenv("GR_PILL_BUTTONS"); en = !(e && *e && atoi(e) == 0); }
    return en;
}
typedef struct { int kind; uint32_t hash; int (*enabled)(void); const char *name; const TxbSub *subs; int nsubs; int pill; } TxbPatch;
static const TxbPatch k_txb_patches[] = {
    { TXB_INGAME_EP, 0x4eecbfbeu, finish_tri_enabled,   "common_finish",      k_finish_subs, 1 },
    { TXB_INGAME_EP, 0x90517705u, apple_r2_enabled,     "apple tap prompt",   k_apple_subs, 2 },
    { TXB_INGAME_EP, 0xcafa2233u, ps4_controls_enabled, "evade prompt",       k_evade_subs, 1 },
    { TXB_INGAME_EP, 0x9e000ebcu, ps4_controls_enabled, "evade prompt (air)", k_evade_subs + 1, 1 },
    { TXB_INGAME_EP, 0x0ea412aeu, ps4_controls_enabled, "evade tutorial",     k_evade_tut_subs, 1 },
    { TXB_UI,        0x3f3f415bu, ps4_controls_enabled, "evade power-up",     k_evade_ui_subs, 1 },
    { TXB_UI,        0x403f42eeu, ps4_controls_enabled, "evade power-up cap", k_evade_ui_subs, 1 },
    { TXB_UI,        0x413f4481u, ps4_controls_enabled, "evade power-up max", k_evade_ui_subs, 1 },
    { TXB_INGAME_EP, 0xadfc4fe6u, ps4_controls_enabled, "slide tutorial",     k_slide_subs, (int)(sizeof k_slide_subs / sizeof k_slide_subs[0]) - 1 },
    { TXB_UI,        0x7821ea03u, ps4_controls_enabled, "slide power-up",     k_slide_subs, (int)(sizeof k_slide_subs / sizeof k_slide_subs[0]) - 1 },
    { TXB_UI,        0x7921eb96u, ps4_controls_enabled, "slide power-up cap", k_slide_subs, (int)(sizeof k_slide_subs / sizeof k_slide_subs[0]) - 1 },
    { TXB_UI,        0x7a21ed29u, ps4_controls_enabled, "slide power-up max", k_slide_subs, (int)(sizeof k_slide_subs / sizeof k_slide_subs[0]) - 1 },
    /* pill labels (key = the "Label" instance name the game passes to the button layout) */
    { TXB_UI,        0x5924a95bu, pill_buttons_enabled, "pill yesno_yes",            NULL, 0, PILL_CROSS_L },
    { TXB_UI,        0xd6d6b46fu, pill_buttons_enabled, "pill yesno_no",             NULL, 0, PILL_CIRCLE_R },
    { TXB_UI,        0x3d2b5419u, pill_buttons_enabled, "pill info_button_close",    NULL, 0, PILL_CROSS_L },
    { TXB_UI,        0x7e06845au, pill_buttons_enabled, "pill info_button_next",     NULL, 0, PILL_CROSS_L },
    { TXB_UI,        0x7fad9d47u, pill_buttons_enabled, "pill info_button_resultnext", NULL, 0, PILL_CROSS_L },
    { TXB_UI,        0xa322880eu, pill_buttons_enabled, "pill info_button_prev",     NULL, 0, PILL_CIRCLE_R },
    { TXB_UI,        0x903e1b7bu, pill_buttons_enabled, "pill info_button_retry",    NULL, 0, PILL_CIRCLE_R },
    { TXB_UI,        0x3071c448u, pill_buttons_enabled, "pill info_button_netranking", NULL, 0, PILL_TRIANGLE_R },
    { TXB_UI,        0xfc629a91u, pill_buttons_enabled, "pill info_button_startexit", NULL, 0, PILL_CIRCLE_R },
    { TXB_UI,        0x8ffa1449u, pill_buttons_enabled, "pill custom_ab_button_01",  NULL, 0, PILL_CIRCLE_R },
    { TXB_INGAME_CM, 0xb433df13u, pill_buttons_enabled, "pill cm_start_button",      NULL, 0, PILL_CROSS_L },
};

/* EN / GB text file ("..._EN.txb" / "..._GB.txb") */
static int txb_lang_en(const char *path) {
    size_t n = path ? strlen(path) : 0;
    return n > 7 && (ci_eq_n(path + n - 7, "_EN.txb", 7) || ci_eq_n(path + n - 7, "_GB.txb", 7));
}
static int txb_any_patch(int kind) {
    if (kind == TXB_NONE) return 0;
    if (vita_word_enabled()) return 1;
    for (size_t i = 0; i < sizeof k_txb_patches / sizeof k_txb_patches[0]; i++)
        if (k_txb_patches[i].kind == kind && k_txb_patches[i].enabled()) return 1;
    return 0;
}

#define TXB_MAXB 2048u   /* working text limit (longest shipped record of these files is < 1 KB) */
typedef struct { uint8_t t[TXB_MAXB]; uint32_t blen, chars; uint8_t a[TXB_MAXB][4]; } TxbWork;   /* a: per-char run attrs */

static uint32_t utf8_chars(const uint8_t *s, uint32_t n) { uint32_t c = 0; for (uint32_t i = 0; i < n; i++) c += (s[i] & 0xC0u) != 0x80u; return c; }

/* Apply one substitution to w; 1 = applied. */
static int txb_apply_sub(TxbWork *w, const TxbSub *sb) {
    uint32_t rs = 0, olen = 0;
    if (!sb->old) {
        for (rs = 0; rs < w->blen; rs++) {
            if (w->t[rs] == ':') break;
            if (rs + 2u < w->blen && w->t[rs] == 0xEF && w->t[rs + 1] == 0xBC && w->t[rs + 2] == 0x9A) break;
        }
        if (rs == w->blen) return 0;
        olen = rs; rs = 0;
    } else {
        olen = (uint32_t)strlen(sb->old);
        uint32_t i;
        for (i = 0; olen && i + olen <= w->blen; i++) if (!memcmp(w->t + i, sb->old, olen)) break;
        if (olen && i + olen > w->blen) return 0;
        rs = olen ? i : 0;
    }
    /* replacement bytes without glyph markers */
    uint8_t rep[640], gly[640]; uint32_t rlen = 0, rchars = 0;
    for (const char *p = sb->rep; *p; p++) {
        int g = 0;
        if (*p == '\001') { g = 1; p++; if (!*p) return 0; }
        if (rlen >= sizeof rep) return 0;
        rep[rlen] = (uint8_t)*p;
        if ((rep[rlen] & 0xC0u) != 0x80u) gly[rchars++] = (uint8_t)g;
        rlen++;
    }
    uint32_t c0 = utf8_chars(w->t, rs), oc = utf8_chars(w->t + rs, olen);
    if (w->blen - olen + rlen >= TXB_MAXB || w->chars - oc + rchars >= TXB_MAXB || c0 + oc > w->chars) return 0;
    uint8_t base[4];
    memcpy(base, w->a[oc ? c0 : (c0 ? c0 - 1 : 0)], 4);
    memmove(w->t + rs + rlen, w->t + rs + olen, w->blen - rs - olen);
    memcpy(w->t + rs, rep, rlen);
    memmove(w->a[c0 + rchars], w->a[c0 + oc], (size_t)(w->chars - c0 - oc) * 4u);
    for (uint32_t k = 0; k < rchars; k++) {
        memcpy(w->a[c0 + k], base, 4);
        w->a[c0 + k][1] = gly[k] ? 0x03 : (base[1] == 0x03 ? 0x00 : base[1]);
    }
    w->blen = w->blen - olen + rlen;
    w->chars = w->chars - oc + rchars;
    return 1;
}


/* Advance width (em, DIN Round Offc Pro, which the pill labels use) of one UTF-8 label; CJK = 1 em, other non-ASCII ~0.55. */
static float pill_text_em(const uint8_t *t, uint32_t n) {
    static const uint8_t k_w[95] = { 25,32,40,66,59,83,72,22,30,30,48,52,24,43,27,35,52,52,52,52,52,52,52,52,52,52,30,30,52,52,52,50,71,61,67,64,68,60,58,65,70,28,50,65,57,82,73,65,63,65,66,59,55,68,54,86,55,50,55,31,36,31,52,54,53,53,55,49,55,53,32,55,56,26,26,51,30,88,56,53,55,55,42,50,34,56,44,72,44,44,45,35,33,35,54 };
    float em = 0.0f;
    for (uint32_t i = 0; i < n; i++) {
        if (t[i] >= 32 && t[i] < 127) em += k_w[t[i] - 32] * 0.01f;
        else if (t[i] >= 0xE3 && t[i] <= 0xED) { em += 1.0f; i += 2; }   /* 3-byte CJK / Hangul / full-width */
        else if (t[i] >= 0xC2 && t[i] < 0xE0) { em += 0.55f; i += 1; }
    }
    return em;
}
/* Wrap the label: [icon or 2 spacer spaces] pad label pad [spacer or icon]. The label stays centred (the text is centred in the pill)
 * and the icon lands at the pill end opposite the paw; the spacer (2 spaces of the glyph font = 1024 units = a face button advance)
 * keeps both sides equal. PILL_TOTAL_EM = text run width that puts the icon at the pill end (pill = 12.1 em, paw 0.9 em from its end). */
#define PILL_TOTAL_EM 10.5f
static int txb_pill(TxbWork *w, int mode) {
    static const char k_glyph[4] = { 0, 'h', 'e', 'f' };
    if (!mode || w->blen == 0 || w->blen > 200) return 0;
    float em = pill_text_em(w->t, w->blen);
    int n = (int)((PILL_TOTAL_EM - 2.0f - em) * 0.5f / 0.25f + 0.5f);
    if (n < 1) n = 1; else if (n > 30) n = 30;
    uint8_t t[640], a[640][4]; uint32_t bl = 0, ch = 0;
    uint8_t base[4]; memcpy(base, w->a[0], 4); base[1] = 0;
    uint8_t gl[4]; memcpy(gl, base, 4); gl[1] = 0x03;
    #define PUT(c, at) do { t[bl++] = (uint8_t)(c); memcpy(a[ch++], (at), 4); } while (0)
    const uint8_t *sp = gl, *ic = gl; char icc = k_glyph[mode];
    if (mode == PILL_CROSS_L) PUT(icc, ic); else { PUT(' ', sp); PUT(' ', sp); }
    for (int i = 0; i < n; i++) PUT(' ', base);
    uint32_t lc = 0, lb = bl;
    for (uint32_t i = 0; i < w->blen; i++) { t[bl++] = w->t[i]; if ((w->t[i] & 0xC0u) != 0x80u) { memcpy(a[ch++], base, 4); lc++; } }
    (void)lb; (void)lc;
    for (int i = 0; i < n; i++) PUT(' ', base);
    if (mode == PILL_CROSS_L) { PUT(' ', sp); PUT(' ', sp); } else PUT(icc, ic);
    #undef PUT
    if (bl >= TXB_MAXB) return 0;
    memcpy(w->t, t, bl); w->blen = bl; w->chars = ch;
    for (uint32_t i = 0; i < ch; i++) memcpy(w->a[i], a[i], 4);
    return 1;
}

static uint8_t *txb_build_work(TxbWork *wp, const uint8_t *rec, uint16_t cc, uint16_t blen, uint16_t nruns, uint64_t runs_rel, const TxbPatch *pt, const char *path, uint32_t *out_len);
/* Build the patched copy of record `rec` (orig[rec_off..]); returns malloc'd record or NULL (keep original). */
static uint8_t *txb_build_record(const uint8_t *orig, uint64_t size, uint64_t rec_off, const TxbPatch *pt, const char *path, uint32_t *out_len) {
    if (rec_off + 8u > size) return NULL;
    const uint8_t *rec = orig + rec_off;
    uint16_t cc = rd16_le(rec), blen = rd16_le(rec + 2), nruns = rd16_le(rec + 4);
    uint64_t runs_rel = 8u + (uint64_t)blen + 1u;
    runs_rel += (4u - (runs_rel & 3u)) & 3u;
    if (blen == 0 || blen >= TXB_MAXB || cc == 0 || cc >= TXB_MAXB || rec_off + runs_rel + (uint64_t)nruns * 8u > size
        || rec[8u + blen] != '\0' || utf8_chars(rec + 8, blen) != cc) {
        RT_LOGW("fios txb: %s %s (0x%08x) record layout unexpected, kept original", path, pt->name, pt->hash);
        return NULL;
    }
    TxbWork *wp = (TxbWork *)malloc(sizeof *wp);
    if (!wp) return NULL;
    uint8_t *d = txb_build_work(wp, rec, cc, blen, nruns, runs_rel, pt, path, out_len);
    free(wp);
    return d;
}
static uint8_t *txb_build_work(TxbWork *wp, const uint8_t *rec, uint16_t cc, uint16_t blen, uint16_t nruns, uint64_t runs_rel, const TxbPatch *pt, const char *path, uint32_t *out_len) {
    memcpy(wp->t, rec + 8, blen); wp->blen = blen; wp->chars = cc;
    uint32_t covered = 0;
    for (uint32_t r = 0; r < nruns; r++) {
        const uint8_t *ru = rec + runs_rel + r * 8u;
        uint16_t st = rd16_le(ru), en = rd16_le(ru + 2);
        if (st != covered + 1u || en < st || en > cc) { covered = 0xffffffffu; break; }
        for (uint32_t k = st; k <= en; k++) memcpy(wp->a[k - 1], ru + 4, 4);
        covered = en;
    }
    if (covered != cc) {
        RT_LOGW("fios txb: %s %s (0x%08x) style runs unexpected, kept original", path, pt->name, pt->hash);
        return NULL;
    }
    int applied = 0;
    if (pt->pill) applied = txb_pill(wp, pt->pill);
    else for (int i = 0; i < pt->nsubs && !applied; i++) applied = txb_apply_sub(wp, &pt->subs[i]);   /* first match wins */
    if (!applied) {
        RT_LOGW("fios txb: %s %s (0x%08x) text not recognized, kept original", path, pt->name, pt->hash);
        return NULL;
    }
    uint32_t nr = 0;
    for (uint32_t k = 0; k < wp->chars; k++) if (k == 0 || memcmp(wp->a[k], wp->a[k - 1], 4)) nr++;
    uint32_t tlen = 8u + wp->blen + 1u, pad = (4u - (tlen & 3u)) & 3u, len = tlen + pad + nr * 8u;
    uint8_t *d = (uint8_t *)calloc(1, len);
    if (!d) return NULL;
    wr16_le(d, (uint16_t)wp->chars); wr16_le(d + 2, (uint16_t)wp->blen); wr16_le(d + 4, (uint16_t)nr);
    d[6] = rec[6]; d[7] = rec[7];
    memcpy(d + 8, wp->t, wp->blen);
    uint8_t *ru = d + tlen + pad;
    for (uint32_t k = 0; k < wp->chars; k++) {
        if (k && !memcmp(wp->a[k], wp->a[k - 1], 4)) { wr16_le(ru - 6, (uint16_t)(k + 1)); continue; }
        wr16_le(ru, (uint16_t)(k + 1)); wr16_le(ru + 2, (uint16_t)(k + 1)); memcpy(ru + 4, wp->a[k], 4);
        ru += 8;
    }
    *out_len = len;
    return d;
}

/* Apply every enabled k_txb_patches entry of this file kind. Returns 1 with a malloc'd patched copy
 * (or only the new size when out_buf is NULL), 0 to serve the file as shipped. */
static int txb_patch_archive(Psarc *arc, int entry, const char *path, int kind, uint64_t orig_size, uint8_t **out_buf, uint64_t *out_size) {
    if (orig_size < 16 || orig_size > 16u * 1024u * 1024u) {
        RT_LOGW("fios txb: %s unexpected size %llu, serving original", path, (unsigned long long)orig_size);
        return 0;
    }
    uint8_t *buf = (uint8_t *)malloc((size_t)orig_size);
    if (!buf) return 0;
    if (psarc_read(arc, entry, 0, buf, orig_size) != (int64_t)orig_size) {
        RT_LOGW("fios txb: %s read failed, serving original", path);
        free(buf);
        return 0;
    }
    uint32_t ver = rd32_le(buf + 4), total_sz = rd32_le(buf + 8), count = rd32_le(buf + 12);
    uint32_t data_off = 16u + count * 8u;
    if (memcmp(buf, "txbL", 4) != 0 || ver != 2 || count == 0 || (uint64_t)count > (orig_size - 16u) / 8u
        || total_sz < data_off || (uint64_t)total_sz > orig_size) {
        RT_LOGW("fios txb: %s invalid header, serving original", path);
        free(buf);
        return 0;
    }
    uint64_t size = orig_size;
    int patched = 0;
    for (size_t p = 0; p < sizeof k_txb_patches / sizeof k_txb_patches[0]; p++) {
        const TxbPatch *pt = &k_txb_patches[p];
        if (pt->kind != kind || !pt->enabled()) continue;
        uint32_t lo = 0, hi = count; int32_t idx = -1;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2u, h = rd32_le(buf + 16u + mid * 4u);
            if (h == pt->hash) { idx = (int32_t)mid; break; }
            if (h < pt->hash) lo = mid + 1u; else hi = mid;
        }
        if (idx < 0) { RT_LOGW("fios txb: %s %s (0x%08x) not found", path, pt->name, pt->hash); continue; }
        uint32_t rlen = 0;
        uint8_t *rec = txb_build_record(buf, size, (uint64_t)data_off + rd32_le(buf + 16u + count * 4u + (uint32_t)idx * 4u), pt, path, &rlen);
        if (!rec) continue;
        uint64_t at = (size + 3u) & ~(uint64_t)3u;
        uint8_t *nb = (uint8_t *)realloc(buf, (size_t)(at + rlen));
        if (!nb) { free(rec); continue; }
        buf = nb;
        memset(buf + size, 0, (size_t)(at - size));
        memcpy(buf + at, rec, rlen);
        free(rec);
        wr32_le(buf + 16u + count * 4u + (uint32_t)idx * 4u, (uint32_t)(at - data_off));
        size = at + rlen;
        patched++;
        RT_LOGI("fios txb: %s patched %s (0x%08x): \"%.*s\"", path, pt->name, pt->hash, (int)rd16_le(buf + at + 2), (const char *)buf + at + 8);
    }
    /* generic pass: every EN / GB record that still names the device ("PS Vita system") */
    int vita_n = 0;
    if (vita_word_enabled() && txb_lang_en(path)) {
        const uint32_t nsub = (uint32_t)(sizeof k_vita_subs / sizeof k_vita_subs[0]) - 1u;
        for (uint32_t i = 0; i < count; i++) {
            uint64_t ro = (uint64_t)data_off + rd32_le(buf + 16u + count * 4u + i * 4u);
            if (ro + 8u > size) continue;
            uint32_t bl = rd16_le(buf + ro + 2);
            if (ro + 8u + bl > size) continue;
            int has = 0;
            for (uint32_t k = 0; k + 4u <= bl; k++) if (!memcmp(buf + ro + 8u + k, "Vita", 4) && (k + 4u >= bl || buf[ro + 8u + k + 4u] != 'l')) { has = 1; break; }   /* not "Vitality" */
            if (!has) continue;
            TxbPatch gp = { kind, rd32_le(buf + 16u + i * 4u), vita_word_enabled, "vita wording", k_vita_subs, (int)nsub, 0 };
            uint32_t rlen = 0;
            uint8_t *rec = txb_build_record(buf, size, ro, &gp, path, &rlen);
            if (!rec) continue;
            uint64_t at = (size + 3u) & ~(uint64_t)3u;
            uint8_t *nb = (uint8_t *)realloc(buf, (size_t)(at + rlen));
            if (!nb) { free(rec); continue; }
            buf = nb;
            memset(buf + size, 0, (size_t)(at - size));
            memcpy(buf + at, rec, rlen);
            free(rec);
            wr32_le(buf + 16u + count * 4u + i * 4u, (uint32_t)(at - data_off));
            size = at + rlen;
            vita_n++; patched++;
        }
        if (vita_n) RT_LOGI("fios txb: %s device wording: %d record(s) rewritten (PS Vita -> system)", path, vita_n);
    }
    if (!patched) { free(buf); return 0; }
    wr32_le(buf + 8, (uint32_t)size);
    *out_size = size;
    if (out_buf) *out_buf = buf; else free(buf);
    return 1;
}

/* ---- font/Gravity_Gaiji.ttf patch: "L2" / "R2" key glyphs (GR_PS4_CONTROLS) ----
 * The button font (font_bank 3) is a TrueType outline font. The L / R key glyphs (gid 75 / 76, chars 'i' / 'j') are copied
 * into the empty glyphs 'z' (gid 92 = L2) and 'Z' (gid 60 = R2): the letter contours are scaled down and moved left and a hand-made
 * "2" outline (below, our own drawing) is added next to them as another cut-out, so the result keeps the key outline and the
 * hand-drawn look of the shipped glyphs. The shipped font is not stored anywhere: glyph data is derived at load time.
 * The new glyf / loca tables are appended to the file and the table directory is re-pointed (checksums are not verified). */
#define GAIJI_SIZE 19988u
#define GAIJI_GID_L 75
#define GAIJI_GID_R 76
#define GAIJI_GID_L2 92
#define GAIJI_GID_R2 60
typedef struct { int16_t x, y; uint8_t on; } GPt;
typedef struct { GPt p[400]; int np, nc, end[24]; } GGlyph;
static const int16_t k_two[][2] = {   /* digit "2": 43 on-curve points, CCW, x 5..300, y 3..553 */
    {7,421},{11,408},{32,391},{46,390},{69,403},{87,444},{110,471},{131,482},{161,484},{190,471},{208,452},{221,427},{227,397},
    {224,367},{202,296},{167,245},{62,126},{22,74},{5,43},{6,28},{13,15},{25,6},{40,3},{278,6},{297,25},{300,38},{297,51},{278,70},
    {109,73},{233,216},{273,281},{293,352},{297,385},{292,435},{273,480},{243,518},{206,543},{172,553},{128,553},{94,543},{57,518},
    {33,491},{12,447} };
static uint16_t be16u(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static int16_t be16s(const uint8_t *p) { return (int16_t)be16u(p); }
static uint32_t be32u(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void wbe16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wbe32(uint8_t *p, uint32_t v) { wbe16(p, v >> 16); wbe16(p + 2, v & 0xffff); }

static int ttf_decode_glyph(const uint8_t *g, uint32_t len, GGlyph *o) {
    if (len < 12 || be16s(g) <= 0 || be16s(g) > 24) return 0;
    o->nc = be16s(g);
    uint32_t q = 10;
    if (q + 2u * o->nc + 2 > len) return 0;
    for (int i = 0; i < o->nc; i++) o->end[i] = be16u(g + q + 2 * i);
    o->np = o->end[o->nc - 1] + 1;
    if (o->np > 400) return 0;
    q += 2u * o->nc;
    q += 2u + be16u(g + q);   /* skip instructions */
    uint8_t fl[400];
    for (int i = 0; i < o->np;) {
        if (q >= len) return 0;
        uint8_t f = g[q++]; fl[i++] = f;
        if (f & 8) { if (q >= len) return 0; for (int r = g[q++]; r > 0 && i < o->np; r--) fl[i++] = f; }
    }
    for (int pass = 0; pass < 2; pass++) {
        int v = 0, sh = pass ? 4 : 2, same = pass ? 0x20 : 0x10;
        for (int i = 0; i < o->np; i++) {
            int d = 0;
            if (fl[i] & sh) { if (q >= len) return 0; d = g[q++];
            if (!(fl[i] & same)) d = -d; }
            else if (!(fl[i] & same)) { if (q + 2 > len) return 0; d = be16s(g + q); q += 2; }
            v += d;
            if (pass) o->p[i].y = (int16_t)v; else { o->p[i].x = (int16_t)v; o->p[i].on = fl[i] & 1; }
        }
    }
    return 1;
}
static uint32_t ttf_encode_glyph(const GGlyph *g, uint8_t *out) {
    int x0 = 32767, y0 = 32767, x1 = -32768, y1 = -32768;
    for (int i = 0; i < g->np; i++) {
        if (g->p[i].x < x0) x0 = g->p[i].x;
        if (g->p[i].x > x1) x1 = g->p[i].x;
        if (g->p[i].y < y0) y0 = g->p[i].y;
        if (g->p[i].y > y1) y1 = g->p[i].y;
    }
    wbe16(out, (uint32_t)g->nc); wbe16(out + 2, (uint32_t)x0); wbe16(out + 4, (uint32_t)y0); wbe16(out + 6, (uint32_t)x1); wbe16(out + 8, (uint32_t)y1);
    uint32_t q = 10;
    for (int i = 0; i < g->nc; i++) { wbe16(out + q, (uint32_t)g->end[i]); q += 2; }
    wbe16(out + q, 0); q += 2;   /* no instructions */
    for (int i = 0; i < g->np; i++) out[q++] = g->p[i].on ? 1 : 0;   /* 16-bit deltas */
    int px = 0, py = 0;
    for (int i = 0; i < g->np; i++) { wbe16(out + q, (uint32_t)(g->p[i].x - px)); q += 2; px = g->p[i].x; }
    for (int i = 0; i < g->np; i++) { wbe16(out + q, (uint32_t)(g->p[i].y - py)); q += 2; py = g->p[i].y; }
    return q;
}
/* The shipped maxp says maxPoints 207 / maxContours 16 and the game may size glyph buffers from it; the key glyph + a "2" would have
 * 224 / 250 points, so every contour is flattened (curves sampled 3x) and re-fitted as an on-curve polygon with Douglas-Peucker
 * (tolerance 3 font units = 0.07 px at the HUD glyph size, invisible) before the "2" is added. */
typedef struct { float x, y; } Fpt;
static void dp_mark(const Fpt *p, int lo, int hi, float eps, uint8_t *keep) {
    if (hi <= lo + 1) return;
    float dx = p[hi].x - p[lo].x, dy = p[hi].y - p[lo].y, L = sqrtf(dx * dx + dy * dy), best = -1.0f; int bi = -1;
    for (int i = lo + 1; i < hi; i++) {
        float d = L > 1e-6f ? fabsf(dx * (p[i].y - p[lo].y) - dy * (p[i].x - p[lo].x)) / L
                            : sqrtf((p[i].x - p[lo].x) * (p[i].x - p[lo].x) + (p[i].y - p[lo].y) * (p[i].y - p[lo].y));
        if (d > best) { best = d; bi = i; }
    }
    if (best > eps) { keep[bi] = 1; dp_mark(p, lo, bi, eps, keep); dp_mark(p, bi, hi, eps, keep); }
}
static int ttf_flatten_decimate(const GGlyph *g, GGlyph *o, float eps) {
    memset(o, 0, sizeof *o);
    int c0 = 0;
    for (int c = 0; c < g->nc; c++) {
        int n = g->end[c] - c0 + 1;
        Fpt P[300]; uint8_t on[300]; int m = 0;
        for (int i = 0; i < n; i++) {   /* with the implied on-curve points between two off-curve points */
            const GPt *a = &g->p[c0 + i], *b = &g->p[c0 + (i + 1) % n];
            if (m + 2 > 300) return 0;
            P[m].x = a->x; P[m].y = a->y; on[m++] = a->on;
            if (!a->on && !b->on) { P[m].x = (a->x + b->x) * 0.5f; P[m].y = (a->y + b->y) * 0.5f; on[m++] = 1; }
        }
        int k0 = -1;
        for (int i = 0; i < m; i++) if (on[i]) { k0 = i; break; }
        if (k0 < 0) return 0;
        Fpt Q[1300]; int q = 0;
        for (int j = 0; j < m;) {
            int i = (k0 + j) % m;
            Q[q++] = P[i];
            if (j + 1 < m && !on[(i + 1) % m]) {
                Fpt c1 = P[(i + 1) % m], e = P[(i + 2) % m];
                for (int t = 1; t <= 3; t++) {
                    float u = t * 0.25f, v = 1.0f - u;
                    Q[q].x = v * v * P[i].x + 2 * v * u * c1.x + u * u * e.x; Q[q].y = v * v * P[i].y + 2 * v * u * c1.y + u * u * e.y; q++;
                }
                j += 2;
            } else j++;
        }
        /* closed-polygon DP: anchors = point 0 and the point farthest from it */
        int far = 0; float fd = -1.0f;
        for (int i = 1; i < q; i++) { float d = (Q[i].x - Q[0].x) * (Q[i].x - Q[0].x) + (Q[i].y - Q[0].y) * (Q[i].y - Q[0].y); if (d > fd) { fd = d; far = i; } }
        uint8_t keep[1300]; memset(keep, 0, sizeof keep); keep[0] = keep[far] = 1;
        dp_mark(Q, 0, far, eps, keep);
        Fpt R[1300]; int r = 0;
        for (int i = far; i < q; i++) R[r++] = Q[i];
        R[r++] = Q[0];
        uint8_t kr[1300]; memset(kr, 0, sizeof kr); kr[0] = kr[r - 1] = 1;
        dp_mark(R, 0, r - 1, eps, kr);
        for (int i = 0; i < far; i++) if (keep[i] && o->np < 399) { o->p[o->np].x = (int16_t)(Q[i].x + (Q[i].x < 0 ? -0.5f : 0.5f)); o->p[o->np].y = (int16_t)(Q[i].y + (Q[i].y < 0 ? -0.5f : 0.5f)); o->p[o->np++].on = 1; }
        for (int i = 0; i < r - 1; i++) if (kr[i] && o->np < 399) { o->p[o->np].x = (int16_t)(R[i].x + (R[i].x < 0 ? -0.5f : 0.5f)); o->p[o->np].y = (int16_t)(R[i].y + (R[i].y < 0 ? -0.5f : 0.5f)); o->p[o->np++].on = 1; }
        o->end[o->nc++] = o->np - 1;
        c0 = g->end[c] + 1;
    }
    return o->np > 0;
}
/* Key glyph `src` -> "<letter>2": the letter cut-outs (contours inside x 500..900, y 100..720) are scaled and moved left, the
 * "2" is added right of them, the group is centred on the key. */
static int gaiji_make_key2(const GGlyph *src, GGlyph *o) {
    const float s = 0.9f;
    int c0 = 0, nlet = 0, let[24], gx0 = 32767, gy0 = 32767, gx1 = -32768, gy1 = -32768, kx0 = 32767, kx1 = -32768;
    memset(o, 0, sizeof *o);
    for (int c = 0; c < src->nc; c++) {
        int a = c0, b = src->end[c], x0 = 32767, y0 = 32767, x1 = -32768, y1 = -32768;
        for (int i = a; i <= b; i++) {
            if (src->p[i].x < x0) x0 = src->p[i].x;
            if (src->p[i].x > x1) x1 = src->p[i].x;
            if (src->p[i].y < y0) y0 = src->p[i].y;
            if (src->p[i].y > y1) y1 = src->p[i].y;
        }
        if (x0 >= 500 && x1 <= 900 && y0 >= 100 && y1 <= 720) {
            let[c] = 1; nlet++;
            if (x0 < gx0) gx0 = x0;
            if (x1 > gx1) gx1 = x1;
            if (y0 < gy0) gy0 = y0;
            if (y1 > gy1) gy1 = y1;
        } else { let[c] = 0; if (y1 - y0 > 700) { kx0 = x0; kx1 = x1; } }   /* the key's outer contour */
        c0 = b + 1;
    }
    if (!nlet || kx1 < kx0) return 0;
    float lw = (gx1 - gx0) * s, dw = 300.0f * s, gap = 50.0f, tot = lw + gap + dw;
    float lx = (kx0 + kx1) * 0.5f - tot * 0.5f, cy = (gy0 + gy1) * 0.5f;
    float ly = cy - (gy1 - gy0) * s * 0.5f, dy = cy - 553.0f * s * 0.5f;
    c0 = 0;
    for (int c = 0; c < src->nc; c++) {
        for (int i = c0; i <= src->end[c]; i++) {
            GPt q = src->p[i];
            if (let[c]) { q.x = (int16_t)(lx + (q.x - gx0) * s + 0.5f); q.y = (int16_t)(ly + (q.y - gy0) * s + 0.5f); }
            o->p[o->np++] = q;
        }
        o->end[o->nc++] = o->np - 1;
        c0 = src->end[c] + 1;
    }
    unsigned n2 = sizeof k_two / sizeof k_two[0];
    if (o->np + (int)n2 > 400 || o->nc >= 24) return 0;
    for (unsigned i = 0; i < n2; i++) {
        o->p[o->np].x = (int16_t)(lx + lw + gap + k_two[i][0] * s + 0.5f);
        o->p[o->np].y = (int16_t)(dy + k_two[i][1] * s + 0.5f);
        o->p[o->np++].on = 1;
    }
    o->end[o->nc++] = o->np - 1;
    return 1;
}
/* Returns a malloc'd patched font (size in *out_size) or NULL = keep the shipped file. */
static uint8_t *gaiji_patch(const uint8_t *src, uint64_t n, uint64_t *out_size) {
    if (n != GAIJI_SIZE || memcmp(src, "\0\1\0\0", 4)) return NULL;
    unsigned nt = be16u(src + 4);
    uint32_t t_loca = 0, t_glyf = 0, t_hmtx = 0, t_head = 0, t_maxp = 0, d_loca = 0, d_glyf = 0, l_glyf = 0, l_loca = 0;
    for (unsigned i = 0; i < nt && 12 + 16 * (i + 1) <= n; i++) {
        const uint8_t *e = src + 12 + 16 * i; uint32_t off = be32u(e + 8), len = be32u(e + 12);
        if ((uint64_t)off + len > n) return NULL;
        if (!memcmp(e, "loca", 4)) { t_loca = off; l_loca = len; d_loca = 12 + 16 * i; }
        else if (!memcmp(e, "glyf", 4)) { t_glyf = off; l_glyf = len; d_glyf = 12 + 16 * i; }
        else if (!memcmp(e, "hmtx", 4)) t_hmtx = off;
        else if (!memcmp(e, "head", 4)) t_head = off;
        else if (!memcmp(e, "maxp", 4)) t_maxp = off;
    }
    if (!t_loca || !t_glyf || !t_hmtx || !t_head || !t_maxp || be16s(src + t_head + 50) != 1) return NULL;
    unsigned ng = be16u(src + t_maxp + 4);
    if (ng != 221 || l_loca != (ng + 1) * 4u) return NULL;
    const int gid_R2 = GAIJI_GID_R2;
    uint32_t lo[222];
    for (unsigned i = 0; i <= ng; i++) lo[i] = be32u(src + t_loca + 4 * i);
    GGlyph gi0, gj0, gi, gj, o1, o2;
    #define GLYPH_AT(g) (src + t_glyf + lo[g]), (lo[(g) + 1] - lo[g])
    if (lo[GAIJI_GID_L + 1] > l_glyf || lo[GAIJI_GID_R + 1] > l_glyf ||
        !ttf_decode_glyph(GLYPH_AT(GAIJI_GID_L), &gi0) || !ttf_decode_glyph(GLYPH_AT(GAIJI_GID_R), &gj0) ||
        !ttf_flatten_decimate(&gi0, &gi, 3.0f) || !ttf_flatten_decimate(&gj0, &gj, 3.0f) ||
        !gaiji_make_key2(&gi, &o1) || !gaiji_make_key2(&gj, &o2)) return NULL;
    if (o1.np > 200 || o2.np > 200 || o1.nc > 16 || o2.nc > 16) return NULL;   /* stay inside the shipped maxp limits (207 points, 16 contours) */
    RT_LOGI("fios font: L2 glyph %d points / %d contours, R2 glyph %d / %d (maxp limit 207 / 16)", o1.np, o1.nc, o2.np, o2.nc);
    if (lo[GAIJI_GID_L2 + 1] != lo[GAIJI_GID_L2] || lo[gid_R2 + 1] != lo[gid_R2]) return NULL;   /* targets must be empty */
    uint8_t *nb = (uint8_t *)malloc(n + l_glyf + 4u * ng + 4096u + (ng + 1) * 4u + 16u);
    if (!nb) return NULL;
    memcpy(nb, src, n);
    uint64_t at = (n + 3u) & ~3ull, gstart = at;
    memset(nb + n, 0, (size_t)(at - n));
    uint32_t nlo[222];
    for (unsigned g = 0; g < ng; g++) {
        nlo[g] = (uint32_t)(at - gstart);
        if (g == GAIJI_GID_L2 || (int)g == gid_R2) {
            at += ttf_encode_glyph(g == GAIJI_GID_L2 ? &o1 : &o2, nb + at);
        } else {
            uint32_t len = lo[g + 1] - lo[g];
            memcpy(nb + at, src + t_glyf + lo[g], len); at += len;
        }
        while (at & 3u) nb[at++] = 0;
    }
    nlo[ng] = (uint32_t)(at - gstart);
    uint64_t lstart = at;
    for (unsigned i = 0; i <= ng; i++) { wbe32(nb + at, nlo[i]); at += 4; }
    wbe32(nb + d_glyf + 8, (uint32_t)gstart); wbe32(nb + d_glyf + 12, (uint32_t)(lstart - gstart));
    wbe32(nb + d_loca + 8, (uint32_t)lstart); wbe32(nb + d_loca + 12, (uint32_t)(at - lstart));
    /* advance width of the new glyphs = the key glyphs' (1400); lsb = xMin */
    for (int k = 0; k < 2; k++) {
        unsigned g = k ? (unsigned)gid_R2 : GAIJI_GID_L2, srcg = k ? GAIJI_GID_R : GAIJI_GID_L;
        memcpy(nb + t_hmtx + 4 * g, src + t_hmtx + 4 * srcg, 2);
        memcpy(nb + t_hmtx + 4 * g + 2, nb + gstart + nlo[g] + 2, 2);   /* xMin from the glyph header */
    }
    *out_size = at;
    return nb;
}

static int is_gaiji_path(const char *path, uint64_t size) {
    size_t n = strlen(path);
    return ps4_controls_enabled() && size == GAIJI_SIZE && n > 17 && ci_eq_n(path + n - 17, "Gravity_Gaiji.ttf", 17);
}
/* Patched Gaiji font for an archive entry: malloc'd buffer + size, or NULL. */
static uint8_t *gaiji_patched_entry(Psarc *arc, int e, const char *path, uint64_t size, uint64_t *ns) {
    uint8_t *out = NULL, *src = (uint8_t *)malloc((size_t)size);
    if (src && psarc_read(arc, e, 0, src, size) == (int64_t)size) out = gaiji_patch(src, size, ns);
    free(src);
    if (out) RT_LOGI("fios font: %s patched (L2 'z' / R2 'Z' glyphs), %llu bytes", path, (unsigned long long)*ns);
    else RT_LOGW("fios font: %s patch failed, serving original", path);
    return out;
}

static uint32_t open_common(const char *path, uint32_t openflags, int32_t *out_fh) {
    Psarc *arc; const char *inner; char host[1024];
    int32_t fh = fh_new();
    if (!fh) return FIOS_ERROR_TOO_MANY;
    FFh *f = &g_fh[fh];
    snprintf(f->path, sizeof f->path, "%s", path);
    if (resolve(path, &arc, &inner, host, sizeof host)) {
        int e = psarc_find(arc, inner);
        if (e < 0) { f->used = 0; RT_LOGI("fios open %s -> not in archive", path); return FIOS_ERROR_NOENT; }
        f->arc = arc; f->entry = e; f->size = psarc_size(arc, e);
        if (is_gaiji_path(path, f->size)) {
            uint64_t ns = 0; uint8_t *m = gaiji_patched_entry(arc, e, path, f->size, &ns);
            if (m) { f->mem = m; f->size = ns; }
        }
        int tk = txb_kind(path);
        if (txb_any_patch(tk)) {
            if (txb_patch_archive(arc, e, path, tk, f->size, &f->mem, &f->size))
                RT_LOGI("fios txb patch: %s -> %llu bytes", path, (unsigned long long)f->size);
        }
    } else {
        int write = (openflags & 2) != 0;   /* SCE_FIOS_O_WRITE */
        const char *mode = write ? ((openflags & 0x10 /*TRUNC*/) ? "w+b" : "r+b") : "rb";
        FILE *hf = fopen(host, mode);
        if (!hf && write && (openflags & 0x08 /*CREAT*/)) hf = fopen(host, "w+b");
        if (!hf) { f->used = 0; RT_LOGI("fios open %s (%s) -> FAILED", path, host); return FIOS_ERROR_NOENT; }
        f->f = hf;
        struct stat st; f->size = stat(host, &st) == 0 ? (uint64_t)st.st_size : 0;
    }
    RT_LOGI("fios open %s -> fh %d (%s, %llu bytes)", path, fh, f->arc ? "archive" : "host", (unsigned long long)f->size);
    *out_fh = fh;
    return 0;
}

/* 60/120 fps: Lua frame-count loops. The gen60s2/gen120 data patch of the embedded wait() constant (0x815a41ee,
 * 1.0 -> 0.5 / 0.25) keeps wait(N) on 30 fps time, but `for i = 0, t*30 do wait() end` still counts frames and
 * ends 2x / 4x early. Fn_Common_ViewCaption_Block (EventScript_Common.lua) is such a loop; in ep01_c it gates the
 * gravity switch that throws Kat onto the bridge wall, and starting it 1.5 s early lands her outside the
 * cubesensor_gravitydone volume -> no "standing on a wall" Kaiwa, softlock (meta/opening_softlock.md).
 * Fix: scale the bytecode constant 30.0 of those loops by the fps factor when the chunk is read from the archive.
 * The original bytes are checked, so another data version is left alone. GR_LUA_FRAMEFIX=0 disables. */
typedef struct { const char *suffix; uint64_t size; uint32_t off; uint32_t orig; } LuaFix;
static const LuaFix k_lua_fix[] = {
    { "/Game/Param/EventScript_Common.lua", 58767, 0x82b3, 0x41f00000u },   /* Fn_Common_ViewCaption_Block (P62): K[5] = 30.0 */
    { "/Game/Param/EventScript_Common.lua", 58767, 0x8089, 0x41f00000u },   /* Fn_Common_ViewObject_Block (P59): K[4] = 30.0 */
    { "/Game/Event/ep01_c.lua", 48099, 0x72e9, 0x41f00000u },               /* ep01_c shift_2 (P20) hint delay loop: K[36] = 30.0 */
};
static float lua_frame_factor(void) {
    static float fac = -1.0f;
    if (fac < 0.0f) {
        const char *e = getenv("GR_LUA_FRAMEFIX");
        float w; memcpy(&w, g_mem + 0x815a41eeu, 4);   /* wait() step: 1.0 (30 fps), 0.5 (60), 0.25 (120) */
        fac = (e && *e == '0') || !(w > 0.0f && w < 1.0f) ? 0.0f : 1.0f / w;
    }
    return fac;
}
static void lua_fixup(FFh *f, uint32_t gbuf, int64_t n, uint64_t off) {
    float fac = lua_frame_factor();
    if (fac <= 0.0f || n <= 0) return;
    size_t pl = strlen(f->path);
    for (size_t i = 0; i < sizeof k_lua_fix / sizeof k_lua_fix[0]; i++) {
        const LuaFix *x = &k_lua_fix[i]; size_t sl = strlen(x->suffix);
        if (f->size != x->size || pl < sl || strcmp(f->path + pl - sl, x->suffix)) continue;
        if (x->off < off || x->off + 4 > off + (uint64_t)n) continue;
        uint8_t *p = g_mem + gbuf + (x->off - off); uint32_t v; memcpy(&v, p, 4);
        if (v != x->orig) { RT_LOGW("lua framefix: %s +%x = %08x, expected %08x, skipped", f->path, x->off, v, x->orig); continue; }
        float o; memcpy(&o, &v, 4); o *= fac; memcpy(p, &o, 4);
        RT_LOGI("lua framefix: %s +%x %.1f -> %.1f", f->path, x->off, 30.0, (double)o);
    }
}

/* fb19/fb20: START skips the boot legal cards and intro logo movie. OnCancel of the boot ComicDemos returns 2.0 (= "ignore" in FUN_8111fd98);
 * 1.0 makes the ComicDemo end properly (unregisters it). Title/Setup.lua's subtitle() blocks Movie:view skip for 90 frames (Japan Studio logo);
 * patching 90.0 -> -1.0 lets START skip subtitlemovie.mp4 from frame 0. Only boot scripts are touched. GR_BOOT_SKIP=0 disables. */
typedef struct { const char *suffix; uint64_t size; uint32_t off, orig, repl; } BootLuaFix;
static const BootLuaFix k_boot_fix[] = {
    { "/ComicDemo/warning_a.lua", 1594, 0x3b3, 0x40000000u, 0x3f800000u },
    { "/ComicDemo/title_sce.lua", 1594, 0x3b3, 0x40000000u, 0x3f800000u },
    { "/ComicDemo/title_sce2.lua", 1822, 0x3b4, 0x40000000u, 0x3f800000u },
    { "/World/Title/Setup.lua", 4677, 0xc22, 0x42b40000u, 0xbf800000u },   /* subtitlemovie skip lock: 90.0 -> -1.0 frames */
};
static void lua_bootskip_fix(FFh *f, uint32_t gbuf, int64_t n, uint64_t off) {
    static int en = -1;
    if (en < 0) { const char *e = getenv("GR_BOOT_SKIP"); en = !(e && *e == '0'); }
    if (!en || n <= 0) return;
    size_t pl = strlen(f->path);
    for (size_t i = 0; i < sizeof k_boot_fix / sizeof k_boot_fix[0]; i++) {
        const BootLuaFix *x = &k_boot_fix[i]; size_t sl = strlen(x->suffix);
        if (f->size != x->size || pl < sl || strcmp(f->path + pl - sl, x->suffix)) continue;
        if (x->off < off || x->off + 4 > off + (uint64_t)n) continue;
        uint8_t *p = g_mem + gbuf + (x->off - off); uint32_t v; memcpy(&v, p, 4);
        if (v != x->orig) { RT_LOGW("boot skip fix: %s +%x = %08x, expected %08x, skipped", f->path, x->off, v, x->orig); continue; }
        v = x->repl; memcpy(p, &v, 4);
        RT_LOGI("boot skip fix: %s +%x %08x -> %08x", f->path, x->off, x->orig, x->repl);
    }
}

static int64_t fh_pread(FFh *f, uint32_t gbuf, uint64_t len, uint64_t off) {
    if (f->mem) {
        if (off >= f->size) return 0;
        uint64_t n = f->size - off;
        if (n > len) n = len;
        if (n > 0) memcpy(g_mem + gbuf, f->mem + off, (size_t)n);
        return (int64_t)n;
    }
    if (f->arc) { int64_t n = psarc_read(f->arc, f->entry, off, g_mem + gbuf, len); lua_fixup(f, gbuf, n, off); lua_bootskip_fix(f, gbuf, n, off); return n; }
#ifdef _WIN32
    _fseeki64(f->f, (long long)off, SEEK_SET);
#else
    fseeko(f->f, (off_t)off, SEEK_SET);
#endif
    return (int64_t)fread(g_mem + gbuf, 1, (size_t)len, f->f);
}
static int64_t fh_pwrite(FFh *f, uint32_t gbuf, uint64_t len, uint64_t off) {
    if (f->arc) return -1;
#ifdef _WIN32
    _fseeki64(f->f, (long long)off, SEEK_SET);
#else
    fseeko(f->f, (off_t)off, SEEK_SET);
#endif
    int64_t n = (int64_t)fwrite(g_mem + gbuf, 1, (size_t)len, f->f);
    fflush(f->f);
    if (off + (uint64_t)n > f->size) f->size = off + (uint64_t)n;
    return n;
}

/* ---------------- init ---------------- */
static void f_Initialize(GuestCtx *c) { RT_LOGI("sceFiosInitialize(%08x)", ARG(0)); RET(0); }
static void f_Terminate(GuestCtx *c) { RET(0); }
static void f_IsInitialized(GuestCtx *c) { RET(1); }

/* ---------------- file handles ---------------- */
static void f_FHOpenSync(GuestCtx *c) {
    /* (attr, SceFiosFH *out, path, SceFiosOpenParams *params) ; params: u32 openFlags (low 16) ... */
    uint32_t flags = ARG(3) ? R32(c, ARG(3)) & 0xffff : 1;
    int32_t fh = 0;
    uint32_t r = open_common(G2HS(ARG(2)), flags, &fh);
    if (ARG(1)) W32(c, ARG(1), r ? 0 : (uint32_t)fh);
    RET(r);
}
static void f_FHOpen(GuestCtx *c) {
    uint32_t flags = ARG(3) ? R32(c, ARG(3)) & 0xffff : 1;
    int32_t fh = 0;
    uint32_t r = open_common(G2HS(ARG(2)), flags, &fh);
    if (ARG(1)) W32(c, ARG(1), r ? 0 : (uint32_t)fh);
    RET(op_done(c, ARG(0), r ? 0 : fh, r));
}
static void f_FHClose(GuestCtx *c) {
    FFh *f = fh_get((int32_t)ARG(1));
    if (f) { if (f->f) fclose(f->f); free(f->mem); f->mem = NULL; f->used = 0; }
    RET(op_done(c, ARG(0), 0, f ? 0 : FIOS_ERROR_BAD_FH));
}
static void f_FHCloseSync(GuestCtx *c) {
    FFh *f = fh_get((int32_t)ARG(1));
    if (f) { if (f->f) fclose(f->f); free(f->mem); f->mem = NULL; f->used = 0; }
    RET(f ? 0 : FIOS_ERROR_BAD_FH);
}
static void f_FHRead(GuestCtx *c) {
    /* (attr, fh, buf, [r3 pad], int64 len @stack0) */
    FFh *f = fh_get((int32_t)ARG(1));
    if (!f) { RET(op_done(c, ARG(0), 0, FIOS_ERROR_BAD_FH)); return; }
    int64_t n = fh_pread(f, ARG(2), ARG64(4), f->pos);
    if (n > 0) f->pos += (uint64_t)n;
    RET(op_done(c, ARG(0), n < 0 ? 0 : n, n < 0 ? FIOS_ERROR_ACCESS : 0));
}
static void f_FHReadSync(GuestCtx *c) {
    FFh *f = fh_get((int32_t)ARG(1));
    if (!f) { RET64((int64_t)(int32_t)FIOS_ERROR_BAD_FH); return; }
    int64_t n = fh_pread(f, ARG(2), ARG64(4), f->pos);
    if (n > 0) f->pos += (uint64_t)n;
    RET64(n);
}
static void f_FHPread(GuestCtx *c) {
    /* (attr, fh, buf, [pad], int64 len @s0, int64 off @s2) */
    FFh *f = fh_get((int32_t)ARG(1));
    if (!f) { RET(op_done(c, ARG(0), 0, FIOS_ERROR_BAD_FH)); return; }
    int64_t n = fh_pread(f, ARG(2), ARG64(4), ARG64(6));
    RET(op_done(c, ARG(0), n < 0 ? 0 : n, n < 0 ? FIOS_ERROR_ACCESS : 0));
}
static void f_FHPreadSync(GuestCtx *c) {
    FFh *f = fh_get((int32_t)ARG(1));
    if (!f) { RET64((int64_t)(int32_t)FIOS_ERROR_BAD_FH); return; }
    RET64(fh_pread(f, ARG(2), ARG64(4), ARG64(6)));
}
static void f_FHWrite(GuestCtx *c) {
    FFh *f = fh_get((int32_t)ARG(1));
    if (!f) { RET(op_done(c, ARG(0), 0, FIOS_ERROR_BAD_FH)); return; }
    int64_t n = fh_pwrite(f, ARG(2), ARG64(4), f->pos);
    if (n > 0) f->pos += (uint64_t)n;
    RET(op_done(c, ARG(0), n < 0 ? 0 : n, n < 0 ? FIOS_ERROR_ACCESS : 0));
}
static void f_FHPwrite(GuestCtx *c) {
    FFh *f = fh_get((int32_t)ARG(1));
    if (!f) { RET(op_done(c, ARG(0), 0, FIOS_ERROR_BAD_FH)); return; }
    int64_t n = fh_pwrite(f, ARG(2), ARG64(4), ARG64(6));
    RET(op_done(c, ARG(0), n < 0 ? 0 : n, n < 0 ? FIOS_ERROR_ACCESS : 0));
}
static void f_FHSeek(GuestCtx *c) {
    /* SceFiosOffset sceFiosFHSeek(SceFiosFH fh, SceFiosOffset off @r2:r3, SceFiosWhence whence @s0) */
    FFh *f = fh_get((int32_t)ARG(0));
    if (!f) { RET64((int64_t)(int32_t)FIOS_ERROR_BAD_FH); return; }
    int64_t off = (int64_t)ARG64(2);
    int wh = (int)ARG(4);
    int64_t np = wh == 0 ? off : wh == 1 ? (int64_t)f->pos + off : (int64_t)f->size + off;
    if (np < 0) np = 0;
    f->pos = (uint64_t)np;
    RET64(np);
}
static void f_FHTell(GuestCtx *c) { FFh *f = fh_get((int32_t)ARG(0)); RET64(f ? (int64_t)f->pos : 0); }
static void f_FHGetSize(GuestCtx *c) { FFh *f = fh_get((int32_t)ARG(0)); RET64(f ? (int64_t)f->size : 0); }

/* ---------------- whole-file helpers ---------------- */
static int64_t file_size(const char *path, uint32_t *err) {
    Psarc *arc; const char *inner; char host[1024];
    *err = 0;
    if (resolve(path, &arc, &inner, host, sizeof host)) {
        int e = psarc_find(arc, inner);
        if (e < 0) { *err = FIOS_ERROR_NOENT; return -1; }
        uint64_t sz = psarc_size(arc, e);
        if (is_gaiji_path(path, sz)) { uint64_t ns = 0; uint8_t *m = gaiji_patched_entry(arc, e, path, sz, &ns); if (m) { sz = ns; free(m); } }
        int tk = txb_kind(path);
        if (txb_any_patch(tk)) {
            uint64_t psz = sz;
            if (txb_patch_archive(arc, e, path, tk, sz, NULL, &psz)) sz = psz;
        }
        return (int64_t)sz;
    }
    struct stat st;
    if (stat(host, &st) != 0) { *err = FIOS_ERROR_NOENT; return -1; }
    return st.st_size;
}
static void f_FileGetSizeSync(GuestCtx *c) {
    uint32_t err; int64_t s = file_size(G2HS(ARG(1)), &err);
    RT_LOGI("fios getsize %s -> %lld", G2HS(ARG(1)), (long long)s);
    RET64(err ? (int64_t)(int32_t)err : s);
}
static void f_FileGetSize(GuestCtx *c) {
    uint32_t err; int64_t s = file_size(G2HS(ARG(1)), &err);
    RET(op_done(c, ARG(0), err ? 0 : s, err));
}
static int64_t file_read(const char *path, uint32_t buf, uint64_t len, uint64_t off, uint32_t *err) {
    int32_t fh = 0;
    *err = open_common(path, 1, &fh);
    if (*err) return -1;
    int64_t n = fh_pread(&g_fh[fh], buf, len, off);
    if (g_fh[fh].f) fclose(g_fh[fh].f);
    free(g_fh[fh].mem); g_fh[fh].mem = NULL;
    g_fh[fh].used = 0;
    return n;
}
static void f_FileReadSync(GuestCtx *c) {
    /* (attr, path, buf, [pad], int64 len @s0, int64 off @s2) */
    uint32_t err; int64_t n = file_read(G2HS(ARG(1)), ARG(2), ARG64(4), ARG64(6), &err);
    RET64(err ? (int64_t)(int32_t)err : n);
}
static void f_FileRead(GuestCtx *c) {
    uint32_t err; int64_t n = file_read(G2HS(ARG(1)), ARG(2), ARG64(4), ARG64(6), &err);
    RET(op_done(c, ARG(0), err ? 0 : n, err));
}
static int64_t file_write(GuestCtx *c, const char *path, uint32_t buf, uint64_t len, uint64_t off, uint32_t *err) {
    (void)c;
    Psarc *arc; const char *inner; char host[1024];
    *err = 0;
    if (resolve(path, &arc, &inner, host, sizeof host)) { *err = FIOS_ERROR_ACCESS; return -1; }
    FILE *f = fopen(host, "r+b");
    if (!f) f = fopen(host, "w+b");
    if (!f) { *err = FIOS_ERROR_ACCESS; return -1; }
#ifdef _WIN32
    _fseeki64(f, (long long)off, SEEK_SET);
#else
    fseeko(f, (off_t)off, SEEK_SET);
#endif
    int64_t n = (int64_t)fwrite(g_mem + buf, 1, (size_t)len, f);
    fclose(f);
    RT_LOGI("fios write %s %lld bytes @%lld", path, (long long)n, (long long)off);
    return n;
}
static void f_FileWriteSync(GuestCtx *c) {
    uint32_t err; int64_t n = file_write(c, G2HS(ARG(1)), ARG(2), ARG64(4), ARG64(6), &err);
    RET64(err ? (int64_t)(int32_t)err : n);
}
static void f_FileWrite(GuestCtx *c) {
    uint32_t err; int64_t n = file_write(c, G2HS(ARG(1)), ARG(2), ARG64(4), ARG64(6), &err);
    RET(op_done(c, ARG(0), err ? 0 : n, err));
}
static void f_FileTruncateSync(GuestCtx *c) {
    /* (attr, path, int64 len @r2:r3) */
    char host[1024]; Psarc *arc; const char *inner;
    if (resolve(G2HS(ARG(1)), &arc, &inner, host, sizeof host)) { RET(FIOS_ERROR_ACCESS); return; }
    FILE *f = fopen(host, "r+b"); if (!f) f = fopen(host, "w+b");
    if (!f) { RET(FIOS_ERROR_ACCESS); return; }
#ifdef _WIN32
    int r = _chsize_s(_fileno(f), (long long)ARG64(2));
#else
    int r = ftruncate(fileno(f), (off_t)ARG64(2));
#endif
    fclose(f);
    RET(r ? FIOS_ERROR_ACCESS : 0);
}
static void f_Exists(GuestCtx *c) {
    uint32_t err; file_size(G2HS(ARG(1)), &err);
    if (ARG(2)) W8(c, ARG(2), err ? 0 : 1);
    RET(0);
}

/* ---------------- directories ---------------- */
static void f_DHOpenSync(GuestCtx *c) {
    /* (attr, SceFiosDH *out, path, SceFiosBuffer buf (r3 + s0)) */
    const char *path = G2HS(ARG(2));
    Psarc *arc; const char *inner; char host[1024];
    pthread_mutex_lock(&g_flock);
    int i; for (i = 1; i < NDH && g_dh[i].used; i++) {}
    if (i == NDH) { pthread_mutex_unlock(&g_flock); RET(FIOS_ERROR_TOO_MANY); return; }
    FDh *d = &g_dh[i]; memset(d, 0, sizeof *d); d->used = 1;
    pthread_mutex_unlock(&g_flock);
    if (resolve(path, &arc, &inner, host, sizeof host)) {
        if (!psarc_is_dir(arc, inner)) { d->used = 0; RET(FIOS_ERROR_NOENT); return; }
        d->arc = arc; d->nkids = psarc_children(arc, inner, &d->kids); d->idx = 0;
    } else {
        d->d = opendir(host);
        if (!d->d) { d->used = 0; RT_LOGI("fios dhopen %s -> FAILED", path); RET(FIOS_ERROR_NOENT); return; }
        snprintf(d->host, sizeof d->host, "%s", host);
    }
    snprintf(d->dir, sizeof d->dir, "%s", path);
    if (ARG(1)) W32(c, ARG(1), (uint32_t)i);
    RT_LOGI("fios dhopen %s -> dh %d%s", path, i, d->arc ? " (archive)" : "");
    RET(0);
}
static void f_DHReadSync(GuestCtx *c) {
    /* (attr, dh, SceFiosDirEntry *out): {s64 fileSize; u32 statFlags; u16 nameLength; u16 fullPathLength;
     *  u16 offsetToName; u16 reserved[3]; char fullPath[1024]} */
    int32_t dh = (int32_t)ARG(1);
    if (dh <= 0 || dh >= NDH || !g_dh[dh].used) { RET(FIOS_ERROR_BAD_FH); return; }
    FDh *d = &g_dh[dh];
    char name[512]; uint64_t size = 0; int isdir = 0;
    if (d->arc) {
        if (d->idx >= d->nkids) { RET(FIOS_ERROR_EOF); return; }
        PsarcChild *k = &d->kids[d->idx++];
        snprintf(name, sizeof name, "%s", k->name); size = k->size; isdir = k->is_dir;
    } else {
        struct dirent *de;
        while ((de = readdir(d->d)) && (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))) {}
        if (!de) { RET(FIOS_ERROR_EOF); return; }
        snprintf(name, sizeof name, "%s", de->d_name);
        char full[1600]; snprintf(full, sizeof full, "%s/%s", d->host, name);
        struct stat st; if (stat(full, &st) == 0) { size = (uint64_t)st.st_size; isdir = S_ISDIR(st.st_mode); }
    }
    uint32_t p = ARG(2);
    char full[1024];
    size_t dl = strlen(d->dir);
    snprintf(full, sizeof full, "%s%s%s", d->dir, (dl && d->dir[dl - 1] == '/') ? "" : "/", name);
    memset(G2H(p), 0, 24);
    W64(c, p, isdir ? 0 : size);
    W32(c, p + 8, isdir ? 1 | 2 : 2 | 4);
    W16(c, p + 12, (uint16_t)strlen(name));
    W16(c, p + 14, (uint16_t)strlen(full));
    W16(c, p + 16, (uint16_t)(strlen(full) - strlen(name)));
    snprintf((char *)G2H(p + 24), 1024, "%s", full);
    RET(0);
}
static void f_DHCloseSync(GuestCtx *c) {
    int32_t dh = (int32_t)ARG(1);
    if (dh <= 0 || dh >= NDH || !g_dh[dh].used) { RET(FIOS_ERROR_BAD_FH); return; }
    if (g_dh[dh].d) closedir(g_dh[dh].d);
    free(g_dh[dh].kids); g_dh[dh].kids = NULL; g_dh[dh].nkids = 0;
    g_dh[dh].used = 0;
    RET(0);
}

/* ---------------- archives ---------------- */
static void f_ArchiveGetMountBufferSizeSync(GuestCtx *c) {
    RT_LOGI("sceFiosArchiveGetMountBufferSizeSync(%s)", G2HS(ARG(1)));
    RET(64 * 1024);
}
static void f_ArchiveMountSync(GuestCtx *c) {
    /* (attr, SceFiosFH *outFH, archivePath, mountPoint, SceFiosBuffer buf @s0,s1, openParams @s2) */
    const char *arcpath = G2HS(ARG(2)), *point = G2HS(ARG(3));
    char host[1024]; Psarc *inarc; const char *inner;
    if (resolve(arcpath, &inarc, &inner, host, sizeof host)) { RT_LOGE("fios: nested archive mount unsupported (%s)", arcpath); RET(FIOS_ERROR_BAD_PATH); return; }
    Psarc *a = psarc_open(host);
    RT_LOGI("sceFiosArchiveMountSync(%s -> %s) host %s : %s", arcpath, point, host, a ? "ok" : "FAILED");
    if (!a || g_nmounts >= 16) { RET(FIOS_ERROR_NOENT); return; }
    int32_t fh = fh_new();
    FMount *m = &g_mounts[g_nmounts++];
    snprintf(m->point, sizeof m->point, "%s", point);
    m->len = strlen(m->point);
    while (m->len > 1 && m->point[m->len - 1] == '/') m->point[--m->len] = 0;
    m->arc = a; m->fh = fh;
    g_fh[fh].is_mount = 1; snprintf(g_fh[fh].path, sizeof g_fh[fh].path, "%s", arcpath);
    if (ARG(1)) W32(c, ARG(1), (uint32_t)fh);
    RET(0);
}
static void f_ArchiveUnmountSync(GuestCtx *c) {
    int32_t fh = (int32_t)ARG(1);
    for (int i = 0; i < g_nmounts; i++) if (g_mounts[i].fh == fh) {
        psarc_close(g_mounts[i].arc);
        g_mounts[i] = g_mounts[--g_nmounts];
        g_fh[fh].used = 0;
        RET(0); return;
    }
    RET(FIOS_ERROR_BAD_FH);
}
static void f_IOFilterAdd(GuestCtx *c) {
    RT_LOGI("sceFiosIOFilterAdd(index %d, callback %08x, ctx %08x)", (int)ARG(0), ARG(1), ARG(2));
    g_psarc_filter = 1;
    RET(0);
}
static void f_IOFilterRemove(GuestCtx *c) { RET(0); }
static void f_IOFilterPsarcDearchiver(GuestCtx *c) { RT_LOGW("sceFiosIOFilterPsarcDearchiver called directly"); RET(0); }

/* ---------------- ops ---------------- */
static void f_OpWait(GuestCtx *c) { FOp *o = op_get((int32_t)ARG(0)); RET(o ? o->err : FIOS_ERROR_BAD_OP); }
static void f_OpGetError(GuestCtx *c) { FOp *o = op_get((int32_t)ARG(0)); RET(o ? o->err : FIOS_ERROR_BAD_OP); }
static void f_OpIsDone(GuestCtx *c) { RET(1); }
static void f_OpGetActualCount(GuestCtx *c) { FOp *o = op_get((int32_t)ARG(0)); RET64(o ? o->result : 0); }
static void f_OpDelete(GuestCtx *c) { FOp *o = op_get((int32_t)ARG(0)); if (o) o->used = 0; RET(0); }
static void f_OpCancel(GuestCtx *c) { RET(0); }

const RtExport rt_exports_core_fios[] = {
    E(sceFiosInitialize, f_Initialize), E(sceFiosTerminate, f_Terminate), E(sceFiosIsInitialized, f_IsInitialized),
    E(sceFiosFHOpen, f_FHOpen), E(sceFiosFHOpenSync, f_FHOpenSync), E(sceFiosFHClose, f_FHClose), E(sceFiosFHCloseSync, f_FHCloseSync),
    E(sceFiosFHRead, f_FHRead), E(sceFiosFHReadSync, f_FHReadSync), E(sceFiosFHPread, f_FHPread), E(sceFiosFHPreadSync, f_FHPreadSync),
    E(sceFiosFHWrite, f_FHWrite), E(sceFiosFHPwrite, f_FHPwrite), E(sceFiosFHSeek, f_FHSeek), E(sceFiosFHTell, f_FHTell),
    E(sceFiosFHGetSize, f_FHGetSize),
    E(sceFiosFileGetSize, f_FileGetSize), E(sceFiosFileGetSizeSync, f_FileGetSizeSync),
    E(sceFiosFileRead, f_FileRead), E(sceFiosFileReadSync, f_FileReadSync),
    E(sceFiosFileWrite, f_FileWrite), E(sceFiosFileWriteSync, f_FileWriteSync),
    E(sceFiosFileTruncateSync, f_FileTruncateSync), E(sceFiosExistsSync, f_Exists),
    E(sceFiosDHOpenSync, f_DHOpenSync), E(sceFiosDHReadSync, f_DHReadSync), E(sceFiosDHCloseSync, f_DHCloseSync),
    E(sceFiosArchiveGetMountBufferSizeSync, f_ArchiveGetMountBufferSizeSync),
    E(sceFiosArchiveMountSync, f_ArchiveMountSync), E(sceFiosArchiveUnmountSync, f_ArchiveUnmountSync),
    E(sceFiosIOFilterAdd, f_IOFilterAdd), E(sceFiosIOFilterRemove, f_IOFilterRemove),
    E(sceFiosIOFilterPsarcDearchiver, f_IOFilterPsarcDearchiver),
    E(sceFiosOpWait, f_OpWait), E(sceFiosOpGetError, f_OpGetError), E(sceFiosOpIsDone, f_OpIsDone),
    E(sceFiosOpGetActualCount, f_OpGetActualCount), E(sceFiosOpDelete, f_OpDelete), E(sceFiosOpCancel, f_OpCancel),
    { 0, 0, 0 }
};
