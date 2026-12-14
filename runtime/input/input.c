/* input.c — SceCtrl / SceTouch / SceMotion on top of plat_get_input().  Owner: media/input agent.
 *
 * SceCtrl   : buttons + sticks snapshot, Peek/Read (non-blocking, always 1 sample), Positive/Negative.
 * SceTouch  : front 1920x1088 (aa 0..1919 x 0..1087), back 1920x890 (aa y 108..889). Rear touch can be emulated from
 *             screen regions (inp_set_rear_regions / GR_REAR_REGIONS). Touch ids are persistent per finger.
 * SceMotion : orientation filter (gyro integration + accelerometer tilt correction, Mahony style) run on a ~250 Hz
 *             sampling thread. PlatInput contract (see PLATFORM_NEEDS.md): gyro = rad/s in screen axes (x right,
 *             y up, z towards viewer), accel = specific force in g in the same axes (flat face-up = 0,0,+1).
 *             Output follows the Vita convention (accel = -specific force, flat face-up = 0,0,-1).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#ifdef _WIN32
#  include <windows.h>
#else
#  include <unistd.h>
#endif
#include "../core/rt_export.h"
#include "../core/nid_ids.h"
#include "../platform.h"
#include "input.h"
/* runtime/gxm: fraction of the screen width covered by the centred 16:9 UI when widescreen rendering is on (weak: absent in builds without gxm) */
extern float gxm_hud_fraction(void) __attribute__((weak));
extern int gxm_hud_edge_pills(float *out) __attribute__((weak));   /* shifted HUD pill clusters this frame (see edge_remap.h); returns count (<= 4) */
#include "edge_remap.h"
extern float gxm_hud_fraction_y(void) __attribute__((weak));   /* narrow aspects (4:3): the UI is a vertically centred band of the image */

#define E(name, fn) { NID_##name, #name, fn }

/* ------------------------------------------------------------------ config */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int   g_cfg_init;
static float g_rear[4][4]; static int g_rear_n;
static float g_gyro_sens = 1.0f, g_accel_sign = 1.0f, g_gyro_unit = 1.0f;
static int   g_gyro_invert, g_quat_mode;
static float g_slide_tilt_deg = 35.0f;   /* GR_SLIDE_TILT_DEG: roll injected at full left-stick during a Gravity Slide */
static InpSourceFn g_test_src;

static float envf(const char *n, float d) { const char *s = getenv(n); return s && *s ? (float)atof(s) : d; }

static void cfg_init(void) {
    if (g_cfg_init) return;
    g_cfg_init = 1;
    g_gyro_sens = envf("GR_GYRO_SENS", 1.0f);
    g_accel_sign = envf("GR_ACCEL_SIGN", 1.0f);
    g_gyro_unit = envf("GR_GYRO_UNIT", 1.0f);
    g_gyro_invert = (int)envf("GR_GYRO_INVERT", 0);
    g_quat_mode = (int)envf("GR_MOTION_QUAT_MODE", 1);
    g_slide_tilt_deg = envf("GR_SLIDE_TILT_DEG", 35.0f);
    if (g_slide_tilt_deg < 0.0f) g_slide_tilt_deg = 0.0f; else if (g_slide_tilt_deg > 80.0f) g_slide_tilt_deg = 80.0f;
    const char *r = getenv("GR_REAR_REGIONS");
    while (r && *r && g_rear_n < 4) {
        float a, b, c, d; int n = 0;
        if (sscanf(r, "%f,%f,%f,%f%n", &a, &b, &c, &d, &n) != 4) break;
        g_rear[g_rear_n][0] = a; g_rear[g_rear_n][1] = b; g_rear[g_rear_n][2] = c; g_rear[g_rear_n][3] = d; g_rear_n++;
        r += n; if (*r == ';') r++;
    }
}
void inp_set_rear_regions(const float (*rects)[4], int count) {
    cfg_init(); if (count > 4) count = 4; if (count < 0) count = 0;
    pthread_mutex_lock(&g_lock);
    for (int i = 0; i < count; i++) memcpy(g_rear[i], rects[i], sizeof g_rear[i]);
    g_rear_n = count; pthread_mutex_unlock(&g_lock);
}
void inp_set_gyro_sensitivity(float s) { cfg_init(); g_gyro_sens = s; }
void inp_set_gyro_invert(int m) { cfg_init(); g_gyro_invert = m; }
void inp_set_accel_sign(float s) { cfg_init(); g_accel_sign = s; }
void inp_set_quat_mode(int m) { cfg_init(); g_quat_mode = m; }
void inp_set_gyro_unit(float s) { cfg_init(); g_gyro_unit = s; }
void inp_set_test_source(InpSourceFn fn) { g_test_src = fn; }

static void script_apply(PlatInput *p);
static void get_input(PlatInput *p) {
    memset(p, 0, sizeof *p); p->lx = p->ly = p->rx = p->ry = 128;
    if (g_test_src) g_test_src(p); else plat_get_input(p);
    script_apply(p);
}

void inp_android_to_screen(const float a[3], const float g[3], int rot, float oa[3], float og[3]) {
    float ax = a[0] / 9.80665f, ay = a[1] / 9.80665f, az = a[2] / 9.80665f, gx = g[0], gy = g[1], gz = g[2];
    switch (rot & 3) {
    case 1: oa[0] = -ay; oa[1] = ax;  og[0] = -gy; og[1] = gx;  break;   /* ROTATION_90: landscape, top to the left  */
    case 2: oa[0] = -ax; oa[1] = -ay; og[0] = -gx; og[1] = -gy; break;
    case 3: oa[0] = ay;  oa[1] = -ax; og[0] = gy;  og[1] = -gx; break;   /* ROTATION_270 */
    default: oa[0] = ax; oa[1] = ay;  og[0] = gx;  og[1] = gy;  break;
    }
    oa[2] = az; og[2] = gz;
}

void inp_android_quat_to_screen(const float q[4], int rot, float out[4]) {
    const double s = 0.70710678118654752440;
    double x = q[0], y = q[1], z = q[2], w = q[3];
    if (fabs(w) < 1e-7) {
        double s2 = x*x + y*y + z*z;
        w = (s2 < 1.0) ? sqrt(1.0 - s2) : 0.0;
    }
    double n = sqrt(x*x + y*y + z*z + w*w);
    if (n < 1e-9) { out[0] = out[1] = out[2] = 0.f; out[3] = 1.f; return; }
    x /= n; y /= n; z /= n; w /= n;
    double ox, oy, oz, ow;
    switch (rot & 3) {
    case 1: ox = (x - y) * s; oy = (x + y) * s; oz = (z - w) * s; ow = (w + z) * s; break; /* ROTATION_90 */
    case 2: ox = -y;          oy =  x;          oz = -w;          ow =  z;          break; /* ROTATION_180 */
    case 3: ox = (x + y) * s; oy = (y - x) * s; oz = (z + w) * s; ow = (w - z) * s; break; /* ROTATION_270 */
    default: ox = x;          oy =  y;          oz =  z;          ow =  w;          break; /* ROTATION_0 */
    }
    double on = sqrt(ox*ox + oy*oy + oz*oz + ow*ow);
    if (on < 1e-9) { out[0] = out[1] = out[2] = 0.f; out[3] = 1.f; return; }
    out[0] = (float)(ox / on); out[1] = (float)(oy / on); out[2] = (float)(oz / on); out[3] = (float)(ow / on);
}

static uint64_t now_us(void) { return rt_time_us(); }
#define MLOGI_INPUT(...) rt_log(RT_LOG_INFO, __VA_ARGS__)

/* ------------------------------------------------------------------ input scripting (tests / automation)
 * Env GR_INPUT_SCRIPT, items separated by ';', times in seconds since process start (same clock as the log):
 *   press:T0-T1:CROSS+START        buttons (SELECT L3 R3 START UP RIGHT DOWN LEFT L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE PS)
 *   tap:T0:x,y                     front touch for 150 ms, x,y normalised 0..1
 *   swipe:T0:x0,y0>x1,y1:dur       front touch moving linearly (dur seconds)
 *   stick:T0-T1:lx,ly[,rx,ry]      sticks 0..255 (128 = centre)
 *   slide:T0-T1:stick              Gravity Slide tilt steering active with left-stick x = stick (-1 left .. +1 right)
 *   gyro:T0-T1:gx,gy,gz            gyro rad/s injected (has_motion=1), optional accel via ",ax,ay,az"
 * Loops are not supported; use many items. */
typedef struct { int kind; double t0, t1; uint32_t btn; float a[6]; } ScriptItem;
static ScriptItem g_scr[256]; static int g_scr_n, g_scr_init;
static const struct { const char *n; uint32_t b; } g_btn_names[] = {
    {"SELECT",PLAT_BTN_SELECT},{"L3",PLAT_BTN_L3},{"R3",PLAT_BTN_R3},{"START",PLAT_BTN_START},{"UP",PLAT_BTN_UP},{"RIGHT",PLAT_BTN_RIGHT},
    {"DOWN",PLAT_BTN_DOWN},{"LEFT",PLAT_BTN_LEFT},{"L2",PLAT_BTN_L2},{"R2",PLAT_BTN_R2},{"L1",PLAT_BTN_L1},{"R1",PLAT_BTN_R1},
    {"TRIANGLE",PLAT_BTN_TRIANGLE},{"CIRCLE",PLAT_BTN_CIRCLE},{"CROSS",PLAT_BTN_CROSS},{"SQUARE",PLAT_BTN_SQUARE},{"PS",PLAT_BTN_PS} };
static void script_parse(void) {
    g_scr_init = 1;
    const char *e = getenv("GR_INPUT_SCRIPT"); if (!e) return;
    char *buf = strdup(e), *save = NULL;
    for (char *it = strtok_r(buf, ";", &save); it && g_scr_n < 256; it = strtok_r(NULL, ";", &save)) {
        ScriptItem s; memset(&s, 0, sizeof s); char kind[16] = {0}; char rest[200] = {0};
        char *c1 = strchr(it, ':'); if (!c1) continue; *c1 = 0; snprintf(kind, sizeof kind, "%s", it); char *tm = c1 + 1;
        char *c2 = strchr(tm, ':'); if (c2) { *c2 = 0; snprintf(rest, sizeof rest, "%s", c2 + 1); }
        if (strchr(tm, '-')) sscanf(tm, "%lf-%lf", &s.t0, &s.t1); else { s.t0 = atof(tm); s.t1 = s.t0 + 0.15; }
        if (!strcmp(kind, "press")) {
            s.kind = 1;
            for (char *p = strtok(rest, "+"); p; p = strtok(NULL, "+"))
                for (size_t k = 0; k < sizeof g_btn_names / sizeof *g_btn_names; k++) if (!strcmp(p, g_btn_names[k].n)) s.btn |= g_btn_names[k].b;
        } else if (!strcmp(kind, "tap")) { s.kind = 2; sscanf(rest, "%f,%f", &s.a[0], &s.a[1]); s.a[2] = s.a[0]; s.a[3] = s.a[1]; }
        else if (!strcmp(kind, "swipe")) { s.kind = 2; float d = 0.3f; if (sscanf(rest, "%f,%f>%f,%f:%f", &s.a[0], &s.a[1], &s.a[2], &s.a[3], &d) < 4) continue; s.t1 = s.t0 + d; }
        else if (!strcmp(kind, "stick")) { s.kind = 3; s.a[2] = s.a[3] = 128; sscanf(rest, "%f,%f,%f,%f", &s.a[0], &s.a[1], &s.a[2], &s.a[3]); }
        else if (!strcmp(kind, "slide")) { s.kind = 5; sscanf(rest, "%f", &s.a[0]); }
        else if (!strcmp(kind, "gyro")) { s.kind = 4; s.a[5] = 1; sscanf(rest, "%f,%f,%f,%f,%f,%f", &s.a[0], &s.a[1], &s.a[2], &s.a[3], &s.a[4], &s.a[5]); }
        else continue;
        g_scr[g_scr_n++] = s;
    }
    free(buf);
    MLOGI_INPUT("input script: %d items", g_scr_n);
}
int input_player_floating(void);
static void script_apply(PlatInput *p) {
    if (getenv("GR_PROBE")) { static int last = -1; int f = input_player_floating(); if (f != last) { last = f; MLOGI_INPUT("probe: player floating=%d", f); } }
    if (!g_scr_init) script_parse();
    if (!g_scr_n) return;
    double t = (double)now_us() * 1e-6;
    for (int i = 0; i < g_scr_n; i++) {
        const ScriptItem *s = &g_scr[i];
        if (t < s->t0 || t > s->t1) continue;
        switch (s->kind) {
        case 1: p->buttons |= s->btn; break;
        case 2: if (p->front_count < 8) {
                double u = s->t1 > s->t0 ? (t - s->t0) / (s->t1 - s->t0) : 0;
                p->front[p->front_count].id = 100 + i; p->front[p->front_count].x = (float)(s->a[0] + (s->a[2] - s->a[0]) * u);
                p->front[p->front_count].y = (float)(s->a[1] + (s->a[3] - s->a[1]) * u); p->front_count++; } break;
        case 3: p->lx = (uint8_t)s->a[0]; p->ly = (uint8_t)s->a[1]; p->rx = (uint8_t)s->a[2]; p->ry = (uint8_t)s->a[3]; break;
        case 5: p->slide_active = 1; p->slide_stick = s->a[0]; break;
        case 4: p->has_motion = 1; p->gyro[0] = s->a[0]; p->gyro[1] = s->a[1]; p->gyro[2] = s->a[2];
                if (s->a[3] != 0 || s->a[4] != 0 || s->a[5] != 1) { p->accel[0] = s->a[3]; p->accel[1] = s->a[4]; p->accel[2] = s->a[5]; } else { p->accel[0] = p->accel[1] = 0; p->accel[2] = 1; } break;
        }
    }
}

/* ------------------------------------------------------------------ player-state signal */
extern volatile uint64_t g_rt_float_tick_us;
int input_player_floating(void) {
    uint64_t t = g_rt_float_tick_us;
    return t && rt_time_us() - t < 200000ull;   /* PlayerActionFloat updated within the last 200 ms */
}

/* ------------------------------------------------------------------ SceCtrl */
static int g_ctrl_mode = 1;
static uint64_t g_ctrl_ts;

/* Cross = "Yes" on the game's Yes/No popups (quest start, retire, quit to title ...). On the Vita the answer is a tap on the Yes button.
 * Detection: the game has two static instances of its YesNo window class (vtable 0x8150f944, ctor in decomp_004 FUN_81118b40 area):
 *   0x81687b78  Lua yesnoView() / yesnoWithPreGemCnt()  -> mission start, event scripts
 *   0x81687d68  Lua yesnoView_Sys() / FUN_81118bf0      -> pause menu / system confirmations
 * Fields (byte offsets): +0x0c scene built, +0x0d popup shown, +0x0f locked, +0x1ec result (0 pending, 1 yes, -1 no),
 * +0xe8 "yes chosen" flag consumed by the window's update (FUN_813cdb40: +0xe8 -> result 1; +0xe9 -> result -1, which the game's own
 * cancel button sets). Writing +0xe8 = 1 is exactly what the Yes tap produces. Cross is masked while a popup is open so it does not
 * also act in the world. Env GR_CROSS_YES=0 disables. */
/* GR_PILL_BUTTONS (default 1): the bottom choice pills show button icons (txb patch in runtime/core/fios.c) and the buttons select them */
static int pill_buttons_on(void) {
    static int en = -1;
    if (en < 0) { const char *e = getenv("GR_PILL_BUTTONS"); en = !(e && *e && atoi(e) == 0); }
    return en;
}
static int yn_open(const GuestCtx *c, uint32_t base) {
    return rt_r8(c, base + 0xc) && rt_r8(c, base + 0xd) && !rt_r8(c, base + 0xf) && rt_r32(c, base + 0x1ec) == 0;
}
static uint32_t yn_cross_filter(GuestCtx *c, uint32_t b) {
    static const uint32_t inst[2] = { 0x81687b78u, 0x81687d68u };
    static int en = -1, armed[2], armed_no[2], pending[2];
    if (en < 0) { const char *e = getenv("GR_CROSS_YES"); en = !(e && *e == '0'); }
    if (!en) return b;
    for (int i = 0; i < 2; i++) {
        if (yn_open(c, inst[i])) {
            if (b & PLAT_BTN_CROSS) {
                if (armed[i]) { rt_w8(c, inst[i] + 0xe8, 1); pending[i] = 1; armed[i] = 0; MLOGI_INPUT("Cross -> Yes on popup instance %d", i); }
                b &= ~PLAT_BTN_CROSS;
            } else armed[i] = 1;   /* a fresh press is needed (Cross held while the popup opened does not answer it) */
            /* GR_PILL_BUTTONS: Circle = "No" (the pill carries the Circle icon): +0xe9 is the flag the game's own No / cancel button sets */
            if (pill_buttons_on() && (b & PLAT_BTN_CIRCLE)) {
                if (armed_no[i]) { rt_w8(c, inst[i] + 0xe9, 1); armed_no[i] = 0; MLOGI_INPUT("Circle -> No on popup instance %d", i); }
                b &= ~PLAT_BTN_CIRCLE;
            } else armed_no[i] = 1;
        } else {
            armed[i] = 0; armed_no[i] = 0;
            if (pending[i]) { rt_w8(c, inst[i] + 0xe8, 0); pending[i] = 0; }
        }
    }
    return b;
}

/* Boss finisher: Triangle -> synthetic front touch on FatalPnt while in_range ("common_finish").
 * Masks Triangle while active so it does not also trigger a Special Attack; touch keeps working.
 * Env GR_FINISH_TRIANGLE=0 disables. */
static int g_fatal_touch_frames;
static int g_fatal_touch_x, g_fatal_touch_y;

#define PANEL_W_C 1920   /* front panel size (= PANEL_W / PANEL_H below) */
#define PANEL_H_C 1088
static int clamp_i(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

static int fatal_ready(const GuestCtx *c) {
    return rt_r8(c, 0x81686548u) != 0              /* initialized */
        && rt_r32(c, 0x8168654cu) == 3u            /* waiting for touch */
        && rt_r32(c, 0x816863b0u) == 0xffffffffu   /* special_btn visible */
        && rt_r8(c, 0x81686434u) != 0              /* in_range ("common_finish") */
        && (rt_r8(c, 0x81683ec8u) & 8u) == 0;      /* not paused/masked */
}

static uint32_t fatal_triangle_filter(GuestCtx *c, uint32_t b) {
    static int en = -1, armed;
    if (en < 0) { const char *e = getenv("GR_FINISH_TRIANGLE"); en = !(e && *e == '0'); }
    if (!en) return b;
    if (fatal_ready(c)) {
        if (b & PLAT_BTN_TRIANGLE) {
            if (armed && rt_r8(c, 0x816863b8u) != 0) {
                float tx = rt_u2f(rt_r32(c, 0x81686370u)); /* (screen_x - 480) * 0.01 */
                float ty = rt_u2f(rt_r32(c, 0x81686374u)); /* (screen_y - 272) * 0.01 */
                int px = clamp_i((int)((0.5f + tx * (100.0f / 960.0f)) * 1919.0f), 0, 1919);
                int py = clamp_i((int)((0.5f - ty * (100.0f / 544.0f)) * 1087.0f), 0, 1087);
                pthread_mutex_lock(&g_lock);
                g_fatal_touch_x = px;
                g_fatal_touch_y = py;
                g_fatal_touch_frames = 2;
                pthread_mutex_unlock(&g_lock);
                armed = 0;
                MLOGI_INPUT("finisher: Triangle -> touch at (%d,%d)", px, py);
            }
            b &= ~PLAT_BTN_TRIANGLE;
        } else {
            armed = 1;
        }
    } else {
        armed = 0;
    }
    return b;
}

/* GR_PILL_BUTTONS: Cross / Circle / Triangle select the bottom choice pills, which carry those icons (txb patch, runtime/core/fios.c):
 * Cross = right pill (Continue / Start / Yes / Close), Circle = left pill (Retry / Exit / Back / No), Triangle = middle pill (Rankings).
 * Yes / No popups are answered through the popup object (yn_cross_filter above). Every other pill dialog (challenge result, race
 * Exit / Start, Kaiwa Continue / Back, info cards) is a tap on the pill: a 2-frame stationary front touch (the finisher injection) at the
 * pill's ORIGINAL 16:9 position, which the renderer reports in gxm_hud_edge_pills() (slot 0/3 left pills, 1/2 right pills; a cluster
 * narrower than 0.28 box widths is a HUD notice such as "Auto-saving", not a pill). The buttons keep their gameplay meaning whenever
 * no such pill was drawn in the last 0.25 s (the pills only exist in modal dialogs). */
static int g_pill_active;
static uint32_t pill_buttons_filter(GuestCtx *c, uint32_t b) {
    static int armed[3];
    static const uint32_t bit[3] = { PLAT_BTN_CROSS, PLAT_BTN_CIRCLE, PLAT_BTN_TRIANGLE };
    g_pill_active = 0;
    if (!pill_buttons_on() || !gxm_hud_edge_pills) return b;
    if (yn_open(c, 0x81687b78u) || yn_open(c, 0x81687d68u)) return b;
    float pills[24]; int n = gxm_hud_edge_pills(pills);
    int have_l = 0, have_r = 0; float lx = 0, ly = 0, rx = 0, ry = 0;
    for (int i = 0; i < n; i++) {
        const float *p = pills + 6 * i; int slot = (int)p[0];
        if (p[2] - p[1] < 0.28f) continue;
        float cx = (p[1] + p[2]) * 0.5f, cy = (p[3] + p[4]) * 0.5f;
        if (slot == 0 || slot == 3) { have_l = 1; lx = cx; ly = cy; } else if (slot == 1 || slot == 2) { have_r = 1; rx = cx; ry = cy; }
    }
    /* fb19: Circle / Triangle never fired in most popups (tester log: one "pill: Circle" in 15 min, Cross every time): the left (Back / Retry)
     * pill is only reported by the renderer under narrow conditions, the right one nearly always. The pills are mirror images (log: Cross at
     * x 1571, Circle at x 347 of 1919, same y), so a missing side is taken from the other one; the middle pill (Triangle) sits at x = 0. */
    if (have_r && !have_l) { lx = -rx; ly = ry; have_l = 1; }
    else if (have_l && !have_r) { rx = -lx; ry = ly; have_r = 1; }
    int have[3] = { have_r, have_l, have_l && have_r };   /* Cross, Circle, Triangle */
    if (!have_l && !have_r) { armed[0] = armed[1] = armed[2] = 0; return b; }
    for (int k = 0; k < 3; k++) {
        if (!have[k]) { if (!(b & bit[k])) armed[k] = 1; continue; }
        g_pill_active = 1;
        if (b & bit[k]) {
            if (armed[k]) {
                float cx = k == 0 ? rx : (k == 1 ? lx : 0.0f), cy = k == 0 ? ry : (k == 1 ? ly : (ly + ry) * 0.5f);
                int px = clamp_i((int)((cx + 1.0f) * 0.5f * 1919.0f), 0, 1919), py = clamp_i((int)((1.0f - cy) * 0.5f * 1087.0f), 0, 1087);
                pthread_mutex_lock(&g_lock);
                g_fatal_touch_x = px; g_fatal_touch_y = py; g_fatal_touch_frames = 2;
                pthread_mutex_unlock(&g_lock);
                armed[k] = 0;
                MLOGI_INPUT("pill: %s -> touch at (%d,%d)", k == 0 ? "Cross" : (k == 1 ? "Circle" : "Triangle"), px, py);
            }
            b &= ~bit[k];
        } else armed[k] = 1;
    }
    return b;
}

/* New-game apple tree (Lua Game/Event/opening.lua, prompt "opening_tap_message"): the AppleHandler entity registers a
 * touch listener (vtable 0x8151662c, AppleHandler+0x184) in the front-touch listener list (*0x81528320: begin +4,
 * end +8). Listener slots +0x08 / +0x0c (FUN_8140e0a8 / FUN_8140def0) call the Lua OnTouchAll / OnTouch handlers
 * (flag bits +0x20 & 2 / & 1); the opening script defines OnTouchAll and does not look at the position.
 * While that listener is registered, a fresh R2 press injects the finisher's 2-frame stationary tap (screen centre,
 * where the apple hangs) and R2 is masked; the Android PS4-trigger dodge swipe (platform touch id 9003) is dropped
 * so one press = one tap. Env GR_APPLE_R2=0 or GR_PS4_CONTROLS=0 disables. */
static int g_apple_active;
static int apple_ready(const GuestCtx *c) {
    uint32_t lst = rt_r32(c, 0x81528320u);
    if (lst < 0x81000000u) return 0;
    uint32_t b = rt_r32(c, lst + 4), e = rt_r32(c, lst + 8);
    if (b < 0x81000000u || e < b || e - b > 64u * 4u) return 0;
    for (uint32_t p = b; p < e; p += 4) {
        uint32_t l = rt_r32(c, p);
        if (l >= 0x81000000u && rt_r32(c, l) == 0x8151662cu && (rt_r32(c, l + 0x20) & 3u)) return 1;
    }
    return 0;
}
static uint32_t apple_r2_filter(GuestCtx *c, uint32_t b) {
    static int en = -1, armed;
    if (en < 0) {
        const char *e = getenv("GR_APPLE_R2"), *p = getenv("GR_PS4_CONTROLS");
        en = !(e && *e == '0') && !(p && *p && atoi(p) == 0);
    }
    g_apple_active = en && apple_ready(c);
    if (!g_apple_active) { armed = 0; return b; }
    if (b & PLAT_BTN_R2) {
        if (armed && !(b & PLAT_BTN_L2)) {
            pthread_mutex_lock(&g_lock);
            g_fatal_touch_x = PANEL_W_C / 2; g_fatal_touch_y = PANEL_H_C / 2; g_fatal_touch_frames = 2;
            pthread_mutex_unlock(&g_lock);
            MLOGI_INPUT("apple: R2 -> touch at (%d,%d)", PANEL_W_C / 2, PANEL_H_C / 2);
        }
        armed = 0;
        b &= ~PLAT_BTN_R2;
    } else {
        armed = 1;
    }
    return b;
}

/* GR_MAP_STICKNAV (default 1): map screen without a touchscreen. While the MapMenu is interactive (DAT_81528074 -> +0xf4 == 1, +0x100 == 0)
 * the RIGHT stick walks the map markers: an edge flick (> 0.6, repeat 0.35 s) picks the nearest visible marker in that direction and a synthetic
 * front touch is HELD on it (the game's own press path sets marker+0x38 |= 0x10 = highlight + reticle). Cross lifts the touch = the game's normal
 * release -> select / warp path; Circle first moves the held touch to an empty spot so the lift selects nothing. While the SELECT hub ComicDemo
 * ("select", hash 0x11c2662d) is active, the LEFT stick left/right cycles hub sub-menus (map / log / custom) via a short synthetic tap on the
 * header tab buttons; while the house SelectMenu (0x81686798) is shown it injects a horizontal swipe.
 * Menu context only: the gameplay stick path is untouched (sticks are only read here). Env GR_MAP_DEBUG=1 logs the detection state each second. */
static int g_mn_hold, g_mn_x, g_mn_y, g_mn_gap, g_mn_rel;      /* held marker touch (applied in touch_data, under g_lock) */
static int g_mn_cn, g_mn_cx, g_mn_cy;                           /* cancel-slide phase: frames left / out-of-viewport x, y */
static int g_mn_sw, g_mn_sw_n, g_mn_sw_x0, g_mn_sw_x1;          /* page swipe: frames left / total / start x / end x */
static int g_mn_tap, g_mn_tap_gap, g_mn_tx, g_mn_ty;            /* short tap on select hub tab button */
static int mn_env(const char *n, int d) { const char *e = getenv(n); return e && *e ? atoi(e) : d; }
static int comic_slot_playing(const GuestCtx *c, uint32_t s) {   /* FUN_81121198(slot + 4) */
    uint32_t p = rt_r32(c, s + 4);
    return p >= 0x81000000u && p != 0x81688254u
        && rt_r32(c, p + 0xd4) == rt_r32(c, p + 0x40)
        && rt_r8(c, p + 0xd2) != 0 && rt_r32(c, p + 0x90) != 0xffffffffu;
}
static uint32_t mapnav_hub_scene(const GuestCtx *c, int *can_touch, int *active_tab) {   /* SELECT ComicDemo ("select", fnv1a 0x11c2662d) */
    *can_touch = 0; *active_tab = -1;
    for (int i = 0; i < 6; i++) {
        uint32_t s = 0x81687f60u + 0x70u * (uint32_t)i;
        if (!rt_r32(c, s + 0x0c) || rt_r32(c, s + 0x28) != 0) continue;
        if (rt_r32(c, s + 0x10) == 0x11c2662du && comic_slot_playing(c, s)) {
            uint32_t sc = rt_r32(c, s + 4);
            *can_touch = rt_r8(c, sc + 0x19f) != 0;
            uint32_t arr = rt_r32(c, sc + 0x84), cnt = rt_r32(c, sc + 0x58);
            if (arr >= 0x81000000u && cnt <= 64u) {
                for (uint32_t k = 0; k < cnt; k++) {
                    uint32_t ch = rt_r32(c, arr + 4u * k);
                    if (ch < 0x81000000u || rt_r32(c, ch + 0x28) != 3u) continue;
                    uint32_t h = rt_r32(c, ch + 0x2c);
                    if (h == 0x1e5b7b0bu) *active_tab = 0;        /* map_run */
                    else if (h == 0x8c2836ebu) *active_tab = 1;   /* log_run (Missions) */
                    else if (h == 0x7da35444u) *active_tab = 2;   /* custom_run (Power-Up) */
                }
            }
            return sc;
        }
    }
    return 0;
}
static int mapnav_map_open(const GuestCtx *c) {
    uint32_t m = rt_r32(c, 0x81528074u);
    return m >= 0x81000000u && rt_r32(c, m + 0xf4) == 1u && rt_r8(c, m + 0x100) == 0 && rt_r32(c, m + 0xf8) != 2u;
}
static void mapnav_out_pt(const GuestCtx *c, uint32_t m, int *ox, int *oy) {
    *ox = 4; *oy = 4;
    if (m < 0x81000000u) return;
    float vx0 = rt_u2f(rt_r32(c, m + 0x168)), vy0 = rt_u2f(rt_r32(c, m + 0x16c));
    float vx1 = rt_u2f(rt_r32(c, m + 0x170)), vy1 = rt_u2f(rt_r32(c, m + 0x174));
    if (vy1 < 0.95f) { *ox = 960; *oy = 40; }            /* top status bar: outside map viewport and clear of all side buttons */
    else if (vy0 > -0.95f) { *ox = 960; *oy = 1060; }
    else if (vx0 > -0.95f) { *ox = 4; *oy = 4; }
    else if (vx1 < 0.95f) { *ox = 1915; *oy = 4; }
}
static void mapnav_stop_drag(GuestCtx *c, uint32_t m) {
    if (m < 0x81000000u) return;
    rt_w8(c, m + 0x10b, 0); rt_w32(c, m + 0x220, 0); rt_w32(c, m + 0x224, 0);
}
typedef struct { uint32_t node; float x, y; } MnMarker;
static int mapnav_collect(const GuestCtx *c, MnMarker *out, int cap) {
    uint32_t m = rt_r32(c, 0x81528074u), s = rt_r32(c, m + 0x22cu), n = 0;
    if (m < 0x81000000u || s < 0x81000000u) return 0;
    /* FUN_8113e5f6 + FUN_8113ee90: node+0x50/0x54 are world coords; NDC = (world - map+0x120) * zoom / DAT_81689950,
     * ScreenPx(960x544) = (480 + 480*ndc_x, 272 - 272*ndc_y), hit centre = ScreenPx + (0, -16), clipped to map+0x168..0x174. */
    float cx = rt_u2f(rt_r32(c, m + 0x120)), cy = rt_u2f(rt_r32(c, m + 0x124));
    float zoom = rt_u2f(rt_r32(c, m + 0x12c));
    float sx = rt_u2f(rt_r32(c, 0x81689950u)), sy = rt_u2f(rt_r32(c, 0x81689954u));
    float vx0 = rt_u2f(rt_r32(c, m + 0x168)), vy0 = rt_u2f(rt_r32(c, m + 0x16c));
    float vx1 = rt_u2f(rt_r32(c, m + 0x170)), vy1 = rt_u2f(rt_r32(c, m + 0x174));
    int has_vp = (vx1 > vx0 + 0.05f && vy1 > vy0 + 0.05f && vx0 >= -1.5f && vx1 <= 1.5f && vy0 >= -1.5f && vy1 <= 1.5f);
    if (!(zoom > 1e-4f) || fabsf(sx) < 1.0f || fabsf(sy) < 1.0f) return 0;
    uint32_t p = rt_r32(c, s + 8);
    for (int guard = 0; p != s && p >= 0x81000000u && guard < 256 && n < (uint32_t)cap; guard++, p = rt_r32(c, p + 8)) {
        uint32_t fl = rt_r32(c, p + 0x38), ty = rt_r32(c, p + 0x3c);
        if (!(fl & 0x20) || ty == 8 || ty == 9 || ty == 10) continue;
        float wx = rt_u2f(rt_r32(c, p + 0x50)), wy = rt_u2f(rt_r32(c, p + 0x54));
        float ndc_x = (wx - cx) * zoom / sx, ndc_y = (wy - cy) * zoom / sy;
        float px = 480.0f + 480.0f * ndc_x, py = 272.0f - 272.0f * ndc_y - 16.0f;
        if (!(px >= 8.0f && px <= 952.0f && py >= 8.0f && py <= 536.0f)) continue;
        if (has_vp) {
            float hnx = px / 480.0f - 1.0f, hny = 1.0f - py / 272.0f;
            if (hnx < vx0 || hnx > vx1 || hny < vy0 || hny > vy1) continue;
        }
        out[n].node = p; out[n].x = px * (1919.0f / 960.0f); out[n].y = py * (1087.0f / 544.0f); n++;
    }
    return (int)n;
}
static int mapnav_selectmenu_open(const GuestCtx *c) {
    return rt_r8(c, 0x81686798u + 9) != 0 && rt_r32(c, 0x81686798u + 0x114) == 0;
}
static void mapnav_set_hold(int on, int x, int y, int cn, int cx, int cy, int gap, int rel) {
    pthread_mutex_lock(&g_lock);
    g_mn_hold = on; g_mn_x = x; g_mn_y = y; g_mn_cn = cn; g_mn_cx = cx; g_mn_cy = cy; g_mn_gap = gap; g_mn_rel = rel;
    pthread_mutex_unlock(&g_lock);
}
static void mapnav_queue_tap(GuestCtx *c, uint32_t m, int x, int y) {
    int ox = 4, oy = 4;
    if (g_mn_hold) { mapnav_stop_drag(c, m); mapnav_out_pt(c, m, &ox, &oy); }
    pthread_mutex_lock(&g_lock);
    if (g_mn_hold) { g_mn_cx = ox; g_mn_cy = oy; g_mn_cn = 2; g_mn_gap = 0; g_mn_rel = 1; g_mn_tap_gap = 3; }
    else g_mn_tap_gap = 0;
    g_mn_tx = x; g_mn_ty = y; g_mn_tap = 5;
    pthread_mutex_unlock(&g_lock);
}
static void mapnav_filter(GuestCtx *c, uint32_t *b, uint8_t *lx, uint8_t *ly, uint8_t *rx, uint8_t *ry) {
    static int en = -1, dbg, was_r, was_l, armed_x = 1, armed_o = 1, hub_tab = 0, was_hub = 0;
    static uint32_t cur; static uint64_t next_r, next_l, dbg_t;
    (void)ly;
    if (en < 0) { en = mn_env("GR_MAP_STICKNAV", 1) != 0; dbg = mn_env("GR_MAP_DEBUG", 0); }
    if (!en) return;
    uint32_t m = rt_r32(c, 0x81528074u);
    int open = mapnav_map_open(c);
    int hub_touch = 0, active_tab = -1;
    uint32_t hub_sc = mapnav_hub_scene(c, &hub_touch, &active_tab);
    int hub = hub_sc != 0;
    int sel = !open && !hub && mapnav_selectmenu_open(c);
    if (!hub) { was_hub = 0; hub_tab = 0; }
    else {
        if (active_tab >= 0) hub_tab = active_tab;
        else if (!was_hub) hub_tab = 0;
        if (open) hub_tab = 0;   /* the interactive map is the map tab */
        was_hub = 1;
    }
    uint64_t t = now_us();
    if (dbg && t > dbg_t + 1000000ull) {
        dbg_t = t; uint32_t ok = m >= 0x81000000u;
        MLOGI_INPUT("mapnav dbg: map=%08x f4=%u f8=%u f100=%u zlvl=%u area=%d open=%d hub=%d(sc=%08x,tch=%d,act=%d,tab=%d) selmenu(+9=%u,+114=%u)=%d hold=%d cur=%08x(fl=%08x)",
            m, ok ? rt_r32(c, m + 0xf4) : 0, ok ? rt_r32(c, m + 0xf8) : 0, ok ? rt_r8(c, m + 0x100) : 0,
            ok ? rt_r32(c, m + 0x17c) : 0, ok ? (int)rt_r32(c, m + 0x178) : -1, open, hub, hub_sc, hub_touch, active_tab, hub_tab,
            rt_r8(c, 0x81686798u + 9), rt_r32(c, 0x81686798u + 0x114), sel, g_mn_hold, cur, cur >= 0x81000000u ? rt_r32(c, cur + 0x38) : 0);
        if (open) {
            MLOGI_INPUT("  cam center(%.1f,%.1f) zoom=%.4f scale(%.1f,%.1f) vp(%.3f,%.3f..%.3f,%.3f) p32c=%u p104=%u",
                (double)rt_u2f(rt_r32(c, m + 0x120)), (double)rt_u2f(rt_r32(c, m + 0x124)),
                (double)rt_u2f(rt_r32(c, m + 0x12c)), (double)rt_u2f(rt_r32(c, 0x81689950u)), (double)rt_u2f(rt_r32(c, 0x81689954u)),
                (double)rt_u2f(rt_r32(c, m + 0x168)), (double)rt_u2f(rt_r32(c, m + 0x16c)),
                (double)rt_u2f(rt_r32(c, m + 0x170)), (double)rt_u2f(rt_r32(c, m + 0x174)),
                rt_r8(c, m + 0x32c), rt_r32(c, m + 0x104));
            MnMarker mk[96]; int n = mapnav_collect(c, mk, 96);
            MLOGI_INPUT("mapnav dbg: %d visible markers", n);
            for (int i = 0; i < n && i < 16; i++)
                MLOGI_INPUT("  marker %08x panel(%.0f,%.0f) flags=%08x type=%u", mk[i].node, mk[i].x, mk[i].y, rt_r32(c, mk[i].node + 0x38), rt_r32(c, mk[i].node + 0x3c));
        }
    }
    float fx = ((int)*rx - 128) / 128.0f, fy = ((int)*ry - 128) / 128.0f;   /* ry < 128 = up */
    float flx = ((int)*lx - 128) / 128.0f;
    if (!open) {
        if (g_mn_hold && !g_mn_tap) mapnav_set_hold(0, 0, 0, 0, 0, 0, 0, 0);
        cur = 0; was_r = 0; armed_x = armed_o = 1;
    } else {
        *rx = *ry = 128;   /* the map has no use for the right stick; keep it out of the game */
        if (g_mn_hold) {
            if (*b & PLAT_BTN_CROSS) {
                if (armed_x) { MLOGI_INPUT("mapnav: Cross -> release (select marker %08x, flags %08x)", cur, cur ? rt_r32(c, cur + 0x38) : 0); mapnav_set_hold(0, 0, 0, 0, 0, 0, 0, 0); armed_x = 0; }
                *b &= ~PLAT_BTN_CROSS;
            } else armed_x = 1;
            if (*b & PLAT_BTN_CIRCLE) {
                if (armed_o) {   /* cancel: stop drag, slide outside map viewport so FUN_8113ee90 unhighlights without selecting, then lift */
                    int ox, oy; mapnav_stop_drag(c, m); mapnav_out_pt(c, m, &ox, &oy);
                    MLOGI_INPUT("mapnav: Circle -> cancel (slide out %d,%d)", ox, oy);
                    mapnav_set_hold(1, 0, 0, 2, ox, oy, 0, 1); armed_o = 0; cur = 0;
                }
                *b &= ~PLAT_BTN_CIRCLE;
            } else armed_o = 1;
        } else {
            armed_x = !(*b & PLAT_BTN_CROSS); armed_o = !(*b & PLAT_BTN_CIRCLE);
        }
        float mag = fabsf(fx) > fabsf(fy) ? fabsf(fx) : fabsf(fy);
        if (mag > 0.6f) {
            if (!was_r || t >= next_r) {
                MnMarker mk[96]; int n = mapnav_collect(c, mk, 96), ci = -1, bi = -1;
                for (int i = 0; i < n; i++) if (mk[i].node == cur) ci = i;
                float l = sqrtf(fx * fx + fy * fy), ux = fx / l, uy = fy / l;
                if (ci < 0) {   /* no current marker: the one nearest the screen centre */
                    float bd = 1e18f;
                    for (int i = 0; i < n; i++) { float dx = mk[i].x - 960, dy = mk[i].y - 544, d = dx * dx + dy * dy; if (d < bd) { bd = d; bi = i; } }
                } else {
                    float bs = 1e18f;
                    for (int pass = 0; pass < 2 && bi < 0; pass++)   /* pass 0: +-50 degree cone, pass 1: any marker in the half plane */
                        for (int i = 0; i < n; i++) {
                            if (i == ci) continue;
                            float dx = mk[i].x - mk[ci].x, dy = mk[i].y - mk[ci].y, dot = dx * ux + dy * uy, perp = fabsf(dx * -uy + dy * ux);
                            if (dot <= 1.0f || (pass == 0 && perp > dot * 1.2f)) continue;
                            float sc = dot + 2.0f * perp;
                            if (sc < bs) { bs = sc; bi = i; }
                        }
                }
                if (bi >= 0) {
                    cur = mk[bi].node;
                    if (g_mn_hold) {
                        int ox, oy; mapnav_stop_drag(c, m); mapnav_out_pt(c, m, &ox, &oy);
                        mapnav_set_hold(1, (int)mk[bi].x, (int)mk[bi].y, 2, ox, oy, 2, 0);
                    } else {
                        mapnav_set_hold(1, (int)mk[bi].x, (int)mk[bi].y, 0, 0, 0, 0, 0);
                    }
                    armed_x = !(*b & PLAT_BTN_CROSS);
                    MLOGI_INPUT("mapnav: stick (%.2f,%.2f) -> marker %08x (%d of %d) panel(%d,%d)", fx, fy, cur, bi, n, (int)mk[bi].x, (int)mk[bi].y);
                }
                next_r = t + (was_r ? 350000ull : 450000ull); was_r = 1;
            }
        } else was_r = 0;
    }
    /* left stick: cycle SELECT hub sub-menus (map / log / custom) via sidebar/header tabs, or swipe house SelectMenu */
    if ((hub || sel) && fabsf(flx) > 0.6f) {
        if (!was_l || t >= next_l) {
            int dir = flx > 0 ? 1 : -1;
            if (hub) {
                if (hub_touch && (active_tab >= 0 || open)) {   /* not while the tab is mid-transition (tab id unknown) */
                    /* select.gcd left-sidebar tab buttons (1920x1088 panel coords, measured from desktop screenshot): btnmap, btnlog, btncustom */
                    static const int tab_xy[3][2] = { {80, 380}, {80, 592}, {80, 792} };
                    hub_tab = (hub_tab + dir + 3) % 3;
                    cur = 0;
                    mapnav_queue_tap(c, m, tab_xy[hub_tab][0], tab_xy[hub_tab][1]);
                    MLOGI_INPUT("mapnav: left stick %s -> hub tab %d panel(%d,%d)", dir > 0 ? "right" : "left", hub_tab, tab_xy[hub_tab][0], tab_xy[hub_tab][1]);
                }
            } else {
                pthread_mutex_lock(&g_lock);
                g_mn_sw_x0 = dir > 0 ? 1500 : 420; g_mn_sw_x1 = dir > 0 ? 420 : 1500; g_mn_sw_n = g_mn_sw = 10;
                pthread_mutex_unlock(&g_lock);
                MLOGI_INPUT("mapnav: left stick %s -> page swipe", dir > 0 ? "right" : "left");
            }
            next_l = t + (was_l ? 700000ull : 800000ull); was_l = 1;
        }
    } else if (fabsf(flx) <= 0.6f) was_l = 0;
    if ((hub || sel) && fabsf(flx) > 0.6f) *lx = 128;
}

/* fb19/fb20: START skips the boot sequence (legal cards -> logo -> subtitle movie) straight to the title menu with ONE press. The boot ComicDemos
 * end on START via the fios.c lua fixup (OnCancel 2.0 -> 1.0) and Title/Setup.lua's 90-frame subtitlemovie skip lock is removed so Movie:view
 * skips on START from frame 0. A fresh START while a boot card / the movie is active pulses START (10 Hz) until title plays (or grace/14 s). */
static int boot_skip_slot(GuestCtx *c, int *title, int *title_playing) {
    int n = 0; *title = 0; *title_playing = 0;
    for (int i = 0; i < 6; i++) {
        uint32_t s = 0x81687f60u + 0x70u * (uint32_t)i;
        if (!rt_r32(c, s + 0x0c) || rt_r32(c, s + 0x28) != 0) continue;
        switch (rt_r32(c, s + 0x10)) {
            case 0x17d922e3u: case 0x1cd92ac2u: case 0x23d3b572u: case 0x09d90cd9u: case 0xbcd32e5fu: case 0xad721597u: n++; break;
            case 0x9865b509u: *title = 1; if (comic_slot_playing(c, s)) *title_playing = 1; break;
        }
    }
    return n;
}
extern volatile int rt_mp4_live;
static uint32_t boot_skip_filter(GuestCtx *c, uint32_t b) {
    static int en = -1, prev_start, latched, seen_movie; static uint64_t t_latch, t_card;
    if (en < 0) { const char *e = getenv("GR_BOOT_SKIP"); en = !(e && *e == '0'); }
    if (!en) return b;
    int title, title_playing, cards = boot_skip_slot(c, &title, &title_playing);
    int movie = rt_mp4_live > 0 && title && !title_playing;   /* subtitle movie on save-game boot path; never skip new-game opening */
    int start = (b & PLAT_BTN_START) != 0, fresh = start && !prev_start; prev_start = start;
    uint64_t t = now_us();
    if (!latched) {
        if (fresh && (cards || movie)) { latched = 1; seen_movie = movie; t_latch = t; t_card = t; MLOGI_INPUT("boot skip: START latched (cards %d movie %d)", cards, movie); }
        return b;
    }
    if (cards || movie) t_card = t;
    if (movie) seen_movie = 1;
    /* release as soon as the title menu starts playing, or after subtitlemovie closes, or shortly after the last card on new game */
    int done = title_playing || (seen_movie && !movie && t - t_card > 250000ull) || (!title && !cards && !movie && t - t_card > 1200000ull && t - t_latch > 2000000ull);
    if (done || t - t_latch > 14000000ull) { latched = 0; seen_movie = 0; MLOGI_INPUT("boot skip: released (%s)", title_playing ? "title playing" : (done ? "boot sequence over" : "timeout")); return b; }
    return ((t - t_latch) / 50000ull) & 1ull ? (b & ~(uint32_t)PLAT_BTN_START) : (b | PLAT_BTN_START);   /* pulse 10 Hz: game reacts to fresh press */
}

static void put_ctrl(GuestCtx *c, uint32_t addr, const PlatInput *in, int negative) {
    uint64_t ts = now_us(); if (ts <= g_ctrl_ts) ts = g_ctrl_ts + 1; g_ctrl_ts = ts;
    uint32_t b = yn_cross_filter(c, in->buttons);
    b = fatal_triangle_filter(c, b);
    b = pill_buttons_filter(c, b);
    b = apple_r2_filter(c, b);
    b = boot_skip_filter(c, b);
    uint8_t lx = in->lx, ly = in->ly, rx = in->rx, ry = in->ry;
    mapnav_filter(c, &b, &lx, &ly, &rx, &ry);
    /* camera reset: the Vita game resets the camera on D-pad down; the PS4 version uses R3 (L3+R3 stays the gyro recenter chord) */
    if ((b & PLAT_BTN_R3) && !(b & PLAT_BTN_L3)) b |= PLAT_BTN_DOWN;
    uint8_t lt = (b & PLAT_BTN_L2) ? 255 : 0, rt = (b & PLAT_BTN_R2) ? 255 : 0;
    if (g_ctrl_mode == 0) { lx = ly = rx = ry = 128; }   /* digital only */
    if (negative) b = ~b;
    memset(G2H(addr), 0, 32);
    rt_w64(c, addr, ts); rt_w32(c, addr + 8, b);
    rt_w8(c, addr + 12, lx); rt_w8(c, addr + 13, ly); rt_w8(c, addr + 14, rx); rt_w8(c, addr + 15, ry);
    rt_w8(c, addr + 20, lt); rt_w8(c, addr + 21, rt);
}
static void ctrl_buf(GuestCtx *c, int neg) {
    uint32_t addr = ARG(1); int count = (int)ARG(2);
    if (!addr || count < 1) { RET(0x80340001); return; }
    PlatInput in; get_input(&in);
    put_ctrl(c, addr, &in, neg);
    RET(1);   /* one fresh sample */
}
static void sceCtrlReadBufferPositive_(GuestCtx *c) { ctrl_buf(c, 0); }
static void sceCtrlReadBufferNegative_(GuestCtx *c) { ctrl_buf(c, 1); }
static void sceCtrlSetSamplingMode_(GuestCtx *c) {
    int m = (int)ARG(0);
    if (m < 0 || m > 2) { RET(0x80340001); return; }
    g_ctrl_mode = m; RET(0);
}
static void sceCtrlGetSamplingMode_(GuestCtx *c) { uint32_t p = ARG(0); if (p) rt_w32(c, p, (uint32_t)g_ctrl_mode); RET(0); }

/* ------------------------------------------------------------------ SceTouch */
#define PANEL_W 1920
#define PANEL_H 1088
typedef struct { int plat_id; int vita_id; int alive; } TrackedTouch;
static struct {
    int sampling;
    uint8_t next_id;
    TrackedTouch t[8];           /* currently tracked fingers of this port */
} g_tp[2];
/* fingers that started in a rear region: plat id -> region */
static struct { int plat_id; int region; int used; } g_rear_owner[8];

static int rear_region_of(float x, float y) {
    for (int i = 0; i < g_rear_n; i++)
        if (x >= g_rear[i][0] && x <= g_rear[i][2] && y >= g_rear[i][1] && y <= g_rear[i][3]) return i;
    return -1;
}

/* GR_TOUCH_EDGE_REMAP (default 1): a touch on a HUD pill cluster the renderer moved to the screen edge is mapped back to where the game hit-tests it */
static void edge_touch_remap(float *cx, float *cy) {
    static int en = -1; static int logged[4];
    if (en < 0) { const char *e = getenv("GR_TOUCH_EDGE_REMAP"); en = e ? atoi(e) != 0 : 1; }
    if (!en || !gxm_hud_edge_pills) return;
    float pills[24]; int n = gxm_hud_edge_pills(pills);
    if (n <= 0) return;
    float ox = *cx, oy = *cy; int slot = gr_edge_remap(pills, n, cx, cy);
    if (slot >= 0 && slot < 4 && !logged[slot]) {
        static const char *nm[4] = { "prompt-left", "prompt-right", "dialog-continue", "dialog-back" };
        logged[slot] = 1;
        MLOGI_INPUT("edge-pill touch remap (%s): (%.3f,%.3f) -> (%.3f,%.3f)", nm[slot], ox, oy, *cx, *cy);
    }
}

/* Real finger position (screen fraction 0..1, before any HUD mapping): read by the renderer to draw the touch-feedback sparkle under the finger (GR_WIDE_SPARKLE) */
static volatile float g_real_tx, g_real_ty; static volatile int g_real_tn;
int gr_touch_real(float *fx, float *fy) { if (!g_real_tn) return 0; *fx = g_real_tx; *fy = g_real_ty; return 1; }

/* Build the list of touches for a port. Returns count; xs/ys are panel coords. Caller holds g_lock. */
static int build_touches(int port, const PlatInput *in, int *ids, int *xs, int *ys) {
    cfg_init();
    struct { int id; float x, y; } cur[12]; int n = 0;
    TrackedTouch *tt = g_tp[port].t;
    if (port == 0) {
        for (int i = 0; i < in->front_count && i < 8; i++) {
            int pid = in->front[i].id, owned = -1;
            for (int k = 0; k < 8; k++) if (g_rear_owner[k].used && g_rear_owner[k].plat_id == pid) owned = k;
            if (owned < 0 && g_rear_n) {
                int known = 0;
                for (int k = 0; k < 8; k++) if (tt[k].alive && tt[k].plat_id == pid) known = 1;
                if (!known) {
                    int rg = rear_region_of(in->front[i].x, in->front[i].y);
                    if (rg >= 0) for (int k = 0; k < 8; k++) if (!g_rear_owner[k].used) {
                        g_rear_owner[k].used = 1; g_rear_owner[k].plat_id = pid; g_rear_owner[k].region = rg; owned = k; break; }
                }
            }
            if (owned >= 0) continue;
            cur[n].id = pid; cur[n].x = in->front[i].x; cur[n].y = in->front[i].y; n++;
        }
        for (int k = 0; k < 8; k++) if (g_rear_owner[k].used) {
            int still = 0;
            for (int i = 0; i < in->front_count && i < 8; i++) if (in->front[i].id == g_rear_owner[k].plat_id) still = 1;
            if (!still) g_rear_owner[k].used = 0;
        }
    } else {
        for (int i = 0; i < in->back_count && i < 4; i++) { cur[n].id = in->back[i].id + 1000; cur[n].x = in->back[i].x; cur[n].y = in->back[i].y; n++; }
        for (int k = 0; k < 8; k++) if (g_rear_owner[k].used) {
            for (int i = 0; i < in->front_count && i < 8; i++) if (in->front[i].id == g_rear_owner[k].plat_id && n < 12) {
                const float *r = g_rear[g_rear_owner[k].region];
                float w = r[2] - r[0], h = r[3] - r[1];
                cur[n].id = in->front[i].id + 2000;
                cur[n].x = w > 0 ? (in->front[i].x - r[0]) / w : 0.5f;
                cur[n].y = h > 0 ? (in->front[i].y - r[1]) / h : 0.5f;
                n++;
            }
        }
    }
    if (port == 0) { g_real_tn = n > 0; if (n > 0) { g_real_tx = cur[0].x; g_real_ty = cur[0].y; } }
    /* maintain persistent Vita ids: alive bit0 = this frame, bit1 = previous frame */
    int out = 0;
    for (int k = 0; k < 8; k++) tt[k].alive = tt[k].alive ? 2 : 0;
    for (int i = 0; i < n && out < (port ? 4 : 6); i++) {
        int slot = -1;
        for (int k = 0; k < 8; k++) if ((tt[k].alive & 2) && tt[k].plat_id == cur[i].id) { slot = k; break; }
        if (slot < 0) for (int k = 0; k < 8; k++) if (!tt[k].alive) {
            slot = k; tt[k].plat_id = cur[i].id; tt[k].vita_id = g_tp[port].next_id; g_tp[port].next_id = (g_tp[port].next_id + 1) & 0x7f; break; }
        if (slot < 0) continue;
        tt[slot].alive |= 1;
        float cx = cur[i].x;
        if (port == 0) { float hf = gxm_hud_fraction ? gxm_hud_fraction() : 1.0f; if (hf < 0.999f) cx = (cx - (1.0f - hf) * 0.5f) / hf; }   /* widescreen: the 16:9 UI is centred on the screen */
        float cy = cur[i].y; if (port == 0) { float hy = gxm_hud_fraction_y ? gxm_hud_fraction_y() : 1.0f; if (hy < 0.999f) cy = (cy - (1.0f - hy) * 0.5f) / hy; }
        if (port == 0) edge_touch_remap(&cx, &cy);   /* GR_TOUCH_EDGE_REMAP: pills drawn at the screen edge hit the original position the game tests */
        float fx = cx < 0 ? 0 : cx > 1 ? 1 : cx, fy = cy < 0 ? 0 : cy > 1 ? 1 : cy;
        ids[out] = tt[slot].vita_id; xs[out] = (int)(fx * (PANEL_W - 1));
        ys[out] = port == 0 ? (int)(fy * (PANEL_H - 1)) : 108 + (int)(fy * (889 - 108));
        out++;
    }
    for (int k = 0; k < 8; k++) tt[k].alive &= 1;
    return out;
}

static void touch_data(GuestCtx *c) {
    uint32_t port = ARG(0), addr = ARG(1), nbufs = ARG(2);
    if (port > 1 || !addr || nbufs == 0) { RET(0x80350001); return; }
    PlatInput in; get_input(&in);
    if (port == 0 && g_apple_active) {   /* apple tap via R2: drop the PS4-trigger dodge swipe finger */
        int k = 0;
        for (int i = 0; i < in.front_count && i < 8; i++) if (in.front[i].id != 9003) in.front[k++] = in.front[i];
        in.front_count = k;
    }
    pthread_mutex_lock(&g_lock);
    int ids[8], xs[8], ys[8], n = 0;
    if (g_tp[port].sampling) n = build_touches((int)port, &in, ids, xs, ys);
    else { PlatInput empty; memset(&empty, 0, sizeof empty); build_touches((int)port, &empty, ids, xs, ys); }
    if (port == 0 && g_tp[0].sampling && g_fatal_touch_frames > 0) {
        if (n < 6) {
            int vid = 0x7f;
            for (int i = 0; i < n; i++) if (ids[i] == vid) { vid--; i = -1; }
            ids[n] = vid; xs[n] = g_fatal_touch_x; ys[n] = g_fatal_touch_y; n++;
        }
        g_fatal_touch_frames--;
    }
    if (port == 0 && g_tp[0].sampling) {   /* GR_MAP_STICKNAV: held marker touch / hub tab tap / page swipe */
        int mx = -1, my = -1;
        if (g_mn_hold) {
            if (g_mn_cn > 0) { mx = g_mn_cx; my = g_mn_cy; if (--g_mn_cn == 0 && g_mn_rel) { g_mn_hold = 0; g_mn_rel = 0; } }
            else if (g_mn_gap > 0) g_mn_gap--;                 /* lift for a few frames so the game sees a fresh press, not a drag */
            else { mx = g_mn_x; my = g_mn_y; }
        } else if (g_mn_tap > 0) {
            if (g_mn_tap_gap > 0) g_mn_tap_gap--;
            else { mx = g_mn_tx; my = g_mn_ty; g_mn_tap--; }
        } else if (g_mn_sw > 0) {
            int u = g_mn_sw_n - g_mn_sw--;
            mx = g_mn_sw_x0 + (g_mn_sw_x1 - g_mn_sw_x0) * u / (g_mn_sw_n - 1); my = PANEL_H_C / 2;
        }
        if (mx >= 0 && n < 6) {
            int vid = 0x7e;
            for (int i = 0; i < n; i++) if (ids[i] == vid) { vid--; i = -1; }
            ids[n] = vid; xs[n] = mx; ys[n] = my; n++;
        }
    }
    pthread_mutex_unlock(&g_lock);
    memset(G2H(addr), 0, 144);
    rt_w64(c, addr, now_us()); rt_w32(c, addr + 8, 0); rt_w32(c, addr + 12, (uint32_t)n);
    for (int i = 0; i < n; i++) {
        uint32_t r = addr + 16 + 16u * (uint32_t)i;
        rt_w8(c, r, (uint8_t)ids[i]); rt_w8(c, r + 1, 128);
        rt_w16(c, r + 2, (uint16_t)xs[i]); rt_w16(c, r + 4, (uint16_t)ys[i]);
    }
    RET(1);
}
static void sceTouchPeek_(GuestCtx *c) { touch_data(c); }
static void sceTouchGetPanelInfo_(GuestCtx *c) {
    uint32_t port = ARG(0), a = ARG(1);
    if (port > 1 || !a) { RET(0x80350001); return; }
    memset(G2H(a), 0, 40);
    int16_t v_front[8] = { 0, 0, 1919, 1087, 0, 0, 1919, 1087 };
    int16_t v_back[8]  = { 0, 108, 1919, 889, 0, 0, 1919, 889 };
    const int16_t *v = port ? v_back : v_front;
    for (int i = 0; i < 8; i++) rt_w16(c, a + 2u * (uint32_t)i, (uint16_t)v[i]);
    rt_w8(c, a + 16, 1); rt_w8(c, a + 17, 128);
    RET(0);
}
static void sceTouchSetSamplingState_(GuestCtx *c) {
    uint32_t port = ARG(0); if (port > 1) { RET(0x80350001); return; }
    pthread_mutex_lock(&g_lock); g_tp[port].sampling = (int)ARG(1); pthread_mutex_unlock(&g_lock); RET(0);
}
static void sceTouchGetSamplingState_(GuestCtx *c) {
    uint32_t port = ARG(0), p = ARG(1); if (port > 1 || !p) { RET(0x80350001); return; }
    rt_w32(c, p, (uint32_t)g_tp[port].sampling); RET(0);
}
static void ret0(GuestCtx *c) { RET(0); }

/* ------------------------------------------------------------------ SceMotion */
typedef struct { double w, x, y, z; } Quat;
static Quat qmul(Quat a, Quat b) {
    Quat r = { a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z, a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y,
               a.w*b.y - a.x*b.z + a.y*b.w + a.z*b.x, a.w*b.z + a.x*b.y - a.y*b.x + a.z*b.w };
    return r;
}
static Quat qnorm(Quat q) {
    double n = sqrt(q.w*q.w + q.x*q.x + q.y*q.y + q.z*q.z);
    if (n < 1e-9) { Quat i = {1, 0, 0, 0}; return i; }
    q.w /= n; q.x /= n; q.y /= n; q.z /= n; return q;
}
static Quat qexp(double x, double y, double z) {      /* rotation vector -> quat */
    double a = sqrt(x*x + y*y + z*z);
    if (a < 1e-9) { Quat r = {1, x*0.5, y*0.5, z*0.5}; return r; }
    double s = sin(a * 0.5) / a; Quat r = {cos(a * 0.5), x*s, y*s, z*s}; return r;
}
/* rotate vector v by q^-1 (world->device) */
static void qrot_inv(Quat q, const double v[3], double o[3]) {
    Quat c = { q.w, -q.x, -q.y, -q.z }, p = { 0, v[0], v[1], v[2] };
    Quat r = qmul(qmul(c, p), q); o[0] = r.x; o[1] = r.y; o[2] = r.z;
}

static Quat qconj(Quat q) { Quat r = { q.w, -q.x, -q.y, -q.z }; return r; }
/* Gimbal-lock-free world-Z yaw-zeroing left-multiplier q_z(-psi) via horizontal +X projection. */
static Quat compute_yaw_zero_offset(Quat q) {
    double xw_x = 1.0 - 2.0 * (q.y*q.y + q.z*q.z);
    double xw_y = 2.0 * (q.x*q.y + q.w*q.z);
    double psi;
    if (xw_x*xw_x + xw_y*xw_y > 1e-4) {
        psi = atan2(xw_y, xw_x);
    } else {
        double yw_x = 2.0 * (q.x*q.y - q.w*q.z);
        double yw_y = 1.0 - 2.0 * (q.x*q.x + q.z*q.z);
        psi = atan2(-yw_x, yw_y);
    }
    Quat off = { cos(-psi * 0.5), 0.0, 0.0, sin(-psi * 0.5) };
    return off;
}
static double clampd(double v, double lo, double hi) { return v < lo ? lo : (v > hi ? hi : v); }

static struct {
    int sampling, tilt, deadband, bias_on, started_thread;
    float angle_threshold;
    Quat q;                       /* device -> reference frame, identity at reset & flat */
    Quat q_offset;                /* yaw/reference offset for hardware-fused quaternion path */
    double bias[3]; double still_t;
    uint64_t last_us, ts_us, last_sensor_ts_us; uint32_t counter;
    double gyro_raw[3], gyro[3], accel_spec[3];   /* latest, screen axes */
    int have_motion, was_have_motion, last_epoch, need_reset;
    double roll, roll_prev, roll_rate;    /* injected Gravity Slide roll (rad, CCW about screen normal), previous value, d/dt */
    double roll_reported;                 /* roll that was baked into the deviceQuat of the last sceMotionGetState */
    double accel_out[3];
    uint32_t anchor_seen[4]; int anchor_seen_ok;
    int slide_prev;
} g_m = { 0, 1, 1, 1, 0, 8.0f, {1,0,0,0}, {1,0,0,0}, {0,0,0}, 0, 0, 0, 0, 0, {0,0,0}, {0,0,0}, {0,0,1}, 0, 0, 0, 1, 0, 0, 0, 0, {0,0,0}, {0,0,0,0}, 0, 0 };

static int g_did_recenter;   /* fb19: set when the motion reference was re-zeroed (anchor 0x8168c2b0 must follow in FP mode) */
static void motion_reset_locked(void) {
    double a[3] = { g_m.accel_spec[0], g_m.accel_spec[1], g_m.accel_spec[2] };
    double n = sqrt(a[0]*a[0] + a[1]*a[1] + a[2]*a[2]);
    if (n < 0.3) { Quat i = {1, 0, 0, 0}; g_m.q = i; return; }
    a[0] /= n; a[1] /= n; a[2] /= n;
    /* shortest arc taking device-frame 'a' to world up (0,0,1): q maps device->world; axis = a x up */
    double cx = a[1], cy = -a[0], d = a[2];
    Quat q = { 1 + d, cx, cy, 0 };
    if (d < -0.9999) { Quat f = {0, 1, 0, 0}; q = f; }
    g_m.q = qnorm(q);
}

static void motion_update_locked(void) {
    cfg_init();
    uint64_t t = now_us();
    PlatInput in; get_input(&in);
    double wall_dt = g_m.last_us ? (double)(t - g_m.last_us) * 1e-6 : 0.0;
    g_m.last_us = t;
    if (wall_dt > 0.1) wall_dt = 0.1;

    if (!g_m.was_have_motion && in.has_motion) {
        g_m.need_reset = 1;
        g_m.last_sensor_ts_us = 0;
    }
    if (in.motion_epoch != 0 && in.motion_epoch != g_m.last_epoch) {
        g_m.last_epoch = in.motion_epoch;
        g_m.need_reset = 1;
    }
    g_m.was_have_motion = in.has_motion;
    g_m.have_motion = in.has_motion;

    if (in.has_motion) {
        for (int i = 0; i < 3; i++) { g_m.gyro_raw[i] = in.gyro[i]; g_m.accel_spec[i] = in.accel[i] * g_accel_sign; }
    } else {
        memset(g_m.gyro_raw, 0, sizeof g_m.gyro_raw);
        g_m.accel_spec[0] = g_m.accel_spec[1] = 0; g_m.accel_spec[2] = 1;
    }
    {   /* Gravity Slide tilt injection: smooth ramp toward -stick * deg (stick right = clockwise roll = steer right), back to 0 when the slide ends */
        double target = 0.0;
        if (in.slide_active) {
            double sx = in.slide_stick; if (sx < -1) sx = -1; else if (sx > 1) sx = 1;
            target = -sx * (double)g_slide_tilt_deg * (3.14159265358979323846 / 180.0);
        }
        if (in.slide_active != g_m.slide_prev) { g_m.slide_prev = in.slide_active; MLOGI_INPUT("slide tilt injection %s (full stick = %.0f deg)", in.slide_active ? "ON" : "OFF", (double)g_slide_tilt_deg); }
        double tau = in.slide_active ? 0.06 : 0.15;
        double d = wall_dt > 0 ? wall_dt : 0.0;
        g_m.roll_prev = g_m.roll;
        g_m.roll += (target - g_m.roll) * (1.0 - exp(-d / tau));
        if (!in.slide_active && fabs(g_m.roll) < 1e-4) g_m.roll = 0.0;
        g_m.roll_rate = d > 0 ? (g_m.roll - g_m.roll_prev) / d : 0.0;
    }
    double an = sqrt(g_m.accel_spec[0]*g_m.accel_spec[0] + g_m.accel_spec[1]*g_m.accel_spec[1] + g_m.accel_spec[2]*g_m.accel_spec[2]);

    /* slow automatic gyro bias tracking while the device is still */
    double gb = sqrt(pow(g_m.gyro_raw[0]-g_m.bias[0], 2) + pow(g_m.gyro_raw[1]-g_m.bias[1], 2) + pow(g_m.gyro_raw[2]-g_m.bias[2], 2));
    if (g_m.bias_on && in.has_motion && gb < 0.06 && fabs(an - 1.0) < 0.06) {
        g_m.still_t += wall_dt;
        if (g_m.still_t > 0.4) for (int i = 0; i < 3; i++) g_m.bias[i] += (g_m.gyro_raw[i] - g_m.bias[i]) * fmin(1.0, 2.0 * wall_dt);
    } else g_m.still_t = 0;

    double w[3];
    for (int i = 0; i < 3; i++) {
        w[i] = (g_m.gyro_raw[i] - g_m.bias[i]) * g_gyro_sens;
        if (g_gyro_invert & (1 << i)) w[i] = -w[i];
    }
    if (g_m.deadband && sqrt(w[0]*w[0] + w[1]*w[1] + w[2]*w[2]) < 0.004) w[0] = w[1] = w[2] = 0;
    for (int i = 0; i < 3; i++) g_m.gyro[i] = w[i];

    /* Hardware-fused orientation fast-path (Android TYPE_GAME_ROTATION_VECTOR) */
    if (in.has_motion && in.has_quat && fabsf(g_gyro_sens - 1.0f) < 1e-4f && g_gyro_invert == 0) {
        Quat q_in = { in.quat[3], in.quat[0], in.quat[1], in.quat[2] };
        q_in = qnorm(q_in);
        if (g_m.need_reset) {
            g_m.q_offset = g_m.tilt ? compute_yaw_zero_offset(q_in) : qconj(q_in);
            g_m.need_reset = 0; g_did_recenter = 1;
        }
        Quat q_new = qnorm(qmul(g_m.q_offset, q_in));
        /* keep S^3 sign continuity: GAME_ROTATION_VECTOR forces w >= 0 and flips q -> -q across w = 0; the comic camera (FUN_813cfc90)
         * drops q_rel.w and rebuilds it as +sqrt(..), so a flip snaps the panels to the opposite tilt (fb s25_16 comic gyro). No-op for gameplay. */
        if (q_new.w * g_m.q.w + q_new.x * g_m.q.x + q_new.y * g_m.q.y + q_new.z * g_m.q.z < 0.0) { q_new.w = -q_new.w; q_new.x = -q_new.x; q_new.y = -q_new.y; q_new.z = -q_new.z; }
        g_m.q = q_new;
        if (in.motion_ts_us > 0) g_m.last_sensor_ts_us = in.motion_ts_us;
        g_m.ts_us = in.motion_ts_us ? in.motion_ts_us : t;
        g_m.counter++;
        return;
    }

    /* Fallback gyro+accel integrator */
    if (g_m.need_reset) {
        if (in.has_motion) {
            motion_reset_locked();
            g_m.need_reset = 0;
        } else {
            Quat id = {1, 0, 0, 0};
            g_m.q = id;
        }
    }
    double dt = wall_dt;
    if (in.motion_ts_us > 0) {
        if (g_m.last_sensor_ts_us == 0) {
            dt = 0.0;
        } else if (in.motion_ts_us <= g_m.last_sensor_ts_us) {
            dt = 0.0; /* skip duplicate sample */
        } else {
            dt = (double)(in.motion_ts_us - g_m.last_sensor_ts_us) * 1e-6;
            if (dt > 0.05) dt = 0.05;
        }
        g_m.last_sensor_ts_us = in.motion_ts_us;
    }
    if (dt > 0) {
        g_m.q = qnorm(qmul(g_m.q, qexp(w[0]*dt, w[1]*dt, w[2]*dt)));
        if (g_m.tilt && in.has_motion && an > 0.85 && an < 1.15) {
            double up[3] = { 0, 0, 1 }, est[3], a[3] = { g_m.accel_spec[0]/an, g_m.accel_spec[1]/an, g_m.accel_spec[2]/an };
            qrot_inv(g_m.q, up, est);
            double e[3] = { a[1]*est[2] - a[2]*est[1], a[2]*est[0] - a[0]*est[2], a[0]*est[1] - a[1]*est[0] };
            double kp = 0.5;
            g_m.q = qnorm(qmul(g_m.q, qexp(e[0]*kp*dt, e[1]*kp*dt, e[2]*kp*dt)));
        }
    }
    g_m.ts_us = in.motion_ts_us ? in.motion_ts_us : t;
    g_m.counter++;
}

#ifdef _WIN32
static void msleep(int ms) { Sleep((DWORD)ms); }
#else
static void msleep(int ms) { usleep((useconds_t)ms * 1000); }
#endif
static void *motion_thread(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_lock);
        if (g_m.sampling) motion_update_locked();
        pthread_mutex_unlock(&g_lock);
        msleep(4);
    }
    return NULL;
}

static void sceMotionStartSampling_(GuestCtx *c) {
    pthread_mutex_lock(&g_lock);
    g_m.sampling = 1; g_m.last_us = 0;
    if (!g_m.started_thread) { g_m.started_thread = 1; pthread_t th; if (pthread_create(&th, NULL, motion_thread, NULL) == 0) pthread_detach(th); }
    pthread_mutex_unlock(&g_lock); RET(0);
}
static void sceMotionStopSampling_(GuestCtx *c) { pthread_mutex_lock(&g_lock); g_m.sampling = 0; pthread_mutex_unlock(&g_lock); RET(0); }
static void sceMotionReset_(GuestCtx *c) {
    pthread_mutex_lock(&g_lock); g_m.need_reset = 1; if (!g_m.sampling) { g_m.sampling = 0; motion_update_locked(); }
    pthread_mutex_unlock(&g_lock); RET(0);
}
static void sceMotionSetTiltCorrection_(GuestCtx *c) { g_m.tilt = ARG(0) ? 1 : 0; RET(0); }
static void sceMotionGetTiltCorrection_(GuestCtx *c) { RET(g_m.tilt); }
static void sceMotionSetDeadband_(GuestCtx *c) { g_m.deadband = ARG(0) ? 1 : 0; RET(0); }
static void sceMotionGetDeadband_(GuestCtx *c) { RET(g_m.deadband); }
static void sceMotionSetGyroBiasCorrection_(GuestCtx *c) { g_m.bias_on = ARG(0) ? 1 : 0; RET(0); }
static void sceMotionGetGyroBiasCorrection_(GuestCtx *c) { RET(g_m.bias_on); }
static void sceMotionSetAngleThreshold_(GuestCtx *c) {
    float a = c->vfp.f[0];
    if (!(a >= 0 && a <= 45.0f)) { RET(0x8036020A); return; }
    g_m.angle_threshold = a; RET(0);
}
static void sceMotionGetAngleThreshold_(GuestCtx *c) { c->vfp.f[0] = g_m.angle_threshold; }   /* hard-float: returned in s0 */
static void sceMotionRotateYaw_(GuestCtx *c) {
    float rad = c->vfp.f[0];
    pthread_mutex_lock(&g_lock);
    Quat dy = qexp(0, 0, -(double)rad);              /* yaw about the reference z axis (Vita convention) */
    g_m.q_offset = qnorm(qmul(dy, g_m.q_offset));
    g_m.q = qnorm(qmul(dy, g_m.q));
    pthread_mutex_unlock(&g_lock); RET(0);
}

static void put_f(GuestCtx *c, uint32_t a, float f) { rt_w32(c, a, rt_f2u(f)); }

/* Vita basicOrientation: dominant axis of screen-up (+specific force), flat face-up = (0, 0, +1). */
static void basic_orientation(const double acc_spec[3], float out[3]) {
    double n = sqrt(acc_spec[0]*acc_spec[0] + acc_spec[1]*acc_spec[1] + acc_spec[2]*acc_spec[2]);
    out[0] = out[1] = out[2] = 0;
    if (n < 0.3) return;
    double u[3] = { acc_spec[0]/n, acc_spec[1]/n, acc_spec[2]/n };
    double th = (double)g_m.angle_threshold * 3.14159265 / 180.0, ct = cos(th);
    if (fabs(u[2]) > ct) { out[2] = u[2] > 0 ? 1.f : -1.f; return; }
    if (fabs(u[0]) >= fabs(u[1])) out[0] = u[0] > 0 ? 1.f : -1.f; else out[1] = u[1] > 0 ? 1.f : -1.f;
}

/* fb19: right-stick first-person look. In the intro "subjective" camera (cam:pl_close, camMgr+0x3e) the game reads only the motion quat
 * (q_rel = conj(anchor) * deviceQuat, clamped +-25 deg) and ignores the right stick, so the stick is integrated here into a pitch/yaw offset
 * that is post-multiplied into the reported quat. The game's anchor (0x8168c2b0) is corrected when it re-anchors while an offset is reported. */
static struct { int active, prev_r3, rep_nonid, seen_ok; double yaw, pitch; Quat rep; uint64_t last_us; uint32_t seen[4]; } g_fp;
static int fp_subj_active(GuestCtx *c) {
    return rt_r32(c, 0x81684220u + 0x368u) == 4u && rt_r8(c, 0x81684220u + 0x3eu) != 0 && rt_r8(c, 0x816846f8u + 0x29u) != 0
        && (rt_r32(c, 0x81684220u + 0x378u) & 0xfu) == 0 && (rt_r32(c, 0x81684220u + 0x37cu) & 0xfu) == 0;
}
static void fp_anchor_store(GuestCtx *c, Quat a, uint32_t cur[4]) {
    cur[0] = rt_f2u((float)a.x); cur[1] = rt_f2u((float)a.y); cur[2] = rt_f2u((float)a.z); cur[3] = rt_f2u((float)a.w);
    for (int i = 0; i < 4; i++) rt_w32(c, 0x8168c2b0u + 4u * i, cur[i]);
}
static void fp_stick_apply(GuestCtx *c, Quat *q) {
    static int en = -1;
    if (en < 0) { const char *e = getenv("GR_FP_STICK"); en = !(e && *e == '0'); }
    if (!en) return;
    const double kLim = 0.43633232, kRate = 1.2, kDead = 0.15;
    uint32_t cur[4];
    for (int i = 0; i < 4; i++) cur[i] = rt_r32(c, 0x8168c2b0u + 4u * i);
    if (g_fp.rep_nonid && g_fp.seen_ok && memcmp(cur, g_fp.seen, sizeof cur) != 0) {   /* the game re-anchored while our offset was baked in: remove it */
        Quat an_ = { rt_u2f(cur[3]), rt_u2f(cur[0]), rt_u2f(cur[1]), rt_u2f(cur[2]) };
        fp_anchor_store(c, qnorm(qmul(an_, qconj(g_fp.rep))), cur);
        MLOGI_INPUT("fp stick: game re-anchored with offset (yaw %.1f pitch %.1f deg) -> anchor corrected", g_fp.yaw * 57.29578, g_fp.pitch * 57.29578);
    }
    PlatInput in; get_input(&in);
    uint64_t t = now_us(); double dt = g_fp.last_us ? (double)(t - g_fp.last_us) * 1e-6 : 0.0; g_fp.last_us = t; if (dt > 0.1) dt = 0.1;
    int r3 = (in.buttons & PLAT_BTN_R3) != 0, r3_edge = r3 && !g_fp.prev_r3; g_fp.prev_r3 = r3;
    if (!fp_subj_active(c)) {
        if (g_fp.active) MLOGI_INPUT("fp stick: FP subjective mode OFF");
        g_fp.active = 0; g_fp.yaw = g_fp.pitch = 0; g_fp.rep_nonid = 0; g_did_recenter = 0;
        memcpy(g_fp.seen, cur, sizeof cur); g_fp.seen_ok = 1;
        return;
    }
    if (!g_fp.active) { g_fp.active = 1; g_fp.yaw = g_fp.pitch = 0; g_did_recenter = 0; MLOGI_INPUT("fp stick: FP subjective mode ON"); }
    if (g_did_recenter) {   /* gyro reference re-zeroed: re-anchor the game's q_rel to the (offset-free) quat so the view is centred */
        fp_anchor_store(c, *q, cur); g_fp.yaw = g_fp.pitch = 0; g_did_recenter = 0; g_fp.rep_nonid = 0;
    } else if (r3_edge) { g_fp.yaw = g_fp.pitch = 0; }
    double sx = ((double)in.rx - 128.0) / 127.0, sy = (128.0 - (double)in.ry) / 127.0;
    sx = clampd(sx, -1, 1); sy = clampd(sy, -1, 1);
    sx = fabs(sx) < kDead ? 0.0 : (sx > 0 ? sx - kDead : sx + kDead) / (1.0 - kDead);
    sy = fabs(sy) < kDead ? 0.0 : (sy > 0 ? sy - kDead : sy + kDead) / (1.0 - kDead);
    g_fp.yaw   = clampd(g_fp.yaw   - sx * kRate * dt, -kLim, kLim);
    g_fp.pitch = clampd(g_fp.pitch + sy * kRate * dt, -kLim, kLim);
    g_fp.rep_nonid = (g_fp.yaw != 0.0 || g_fp.pitch != 0.0);
    if (g_fp.rep_nonid) { g_fp.rep = qnorm(qmul(qexp(0, g_fp.yaw, 0), qexp(g_fp.pitch, 0, 0))); *q = qnorm(qmul(*q, g_fp.rep)); }
    memcpy(g_fp.seen, cur, sizeof cur); g_fp.seen_ok = 1;
}

static void sceMotionGetState_(GuestCtx *c) {
    uint32_t a = ARG(0);
    if (!a) { RET(0x80360209); return; }
    pthread_mutex_lock(&g_lock);
    if (!g_m.sampling) {
        pthread_mutex_unlock(&g_lock);
        /* Gravity Rush ignores return code: provide safe identity defaults on early call */
        memset(G2H(a), 0, 248);
        put_f(c, a + 12, -1.0f);
        put_f(c, a + 52, 1.0f);
        RET(0x80360206);
        return;
    }
    motion_update_locked();
    Quat q = g_m.q;
    if (g_quat_mode == 0) { Quat off = {0, 0, 0, -1}; q = qmul(off, q); }   /* legacy 180-deg Z offset */
    q = qnorm(q);
    /* Injected Gravity Slide roll: rotate the device about its own z axis (post-multiply) and keep gravity / angular velocity consistent with it */
    double roll = g_m.roll, cr = cos(roll), sr = sin(roll);
    if (roll != 0.0) q = qnorm(qmul(q, qexp(0, 0, roll)));
    fp_stick_apply(c, &q);   /* fb19: right-stick FP look (GR_FP_STICK) */
    /* The game re-anchors (q_anchor = deviceQuat, 0x8168c2b0) on camera-mode changes / right stick. Such an anchor includes the injected roll
     * of the previous sample, which would make the current tilt "neutral" (steering fights the stick and the roll lingers after the slide).
     * Remove the roll from a freshly taken anchor: anchor' = anchor * rz(-roll_at_that_sample). */
    {
        uint32_t cur[4];
        for (int i = 0; i < 4; i++) cur[i] = rt_r32(c, 0x8168c2b0u + 4u * i);
        if (g_m.anchor_seen_ok && memcmp(cur, g_m.anchor_seen, sizeof cur) != 0 && fabs(g_m.roll_reported) > 0.005) {
            Quat an_ = { rt_u2f(cur[3]), rt_u2f(cur[0]), rt_u2f(cur[1]), rt_u2f(cur[2]) };
            Quat fixq = qnorm(qmul(an_, qexp(0, 0, -g_m.roll_reported)));
            cur[0] = rt_f2u((float)fixq.x); cur[1] = rt_f2u((float)fixq.y); cur[2] = rt_f2u((float)fixq.z); cur[3] = rt_f2u((float)fixq.w);
            for (int i = 0; i < 4; i++) rt_w32(c, 0x8168c2b0u + 4u * i, cur[i]);
            MLOGI_INPUT("slide tilt: game re-anchored with %.1f deg injected roll -> anchor corrected", g_m.roll_reported * 57.29578);
        }
        memcpy(g_m.anchor_seen, cur, sizeof cur); g_m.anchor_seen_ok = 1;
    }
    g_m.roll_reported = roll;
    if (roll != 0.0) {   /* diagnostics (max 2/s): the game's own relative orientation q_rel (0x8168c2d0, {x,y,z,w}); its steering value is sin(roll) on the rotated (0,-1,0) */
        static uint64_t last_dbg;
        uint64_t nt = now_us();
        if (nt - last_dbg > 500000) {
            last_dbg = nt;
            MLOGI_INPUT("slide tilt: injected roll %.1f deg, game q_rel (%.3f %.3f %.3f %.3f)", roll * 57.29578,
                        (double)rt_u2f(rt_r32(c, 0x8168c2d0u)), (double)rt_u2f(rt_r32(c, 0x8168c2d4u)), (double)rt_u2f(rt_r32(c, 0x8168c2d8u)), (double)rt_u2f(rt_r32(c, 0x8168c2dcu)));
        }
    }
    double rate = g_m.roll_rate;
    {   /* gravity vector in the rolled device frame: v' = rz(-roll) v */
        double ax = g_m.accel_spec[0], ay = g_m.accel_spec[1];
        g_m.accel_out[0] = ax * cr + ay * sr; g_m.accel_out[1] = -ax * sr + ay * cr; g_m.accel_out[2] = g_m.accel_spec[2];
    }
    const double kMaxGyro = 31.4159265358979323846; /* 10*pi rad/s */
    double ac[3] = {
        clampd(-g_m.accel_out[0], -7.0, 7.0),
        clampd(-g_m.accel_out[1], -7.0, 7.0),
        clampd(-g_m.accel_out[2], -7.0, 7.0)
    };
    double w[3] = {
        clampd(g_m.gyro[0] * g_gyro_unit, -kMaxGyro, kMaxGyro),
        clampd(g_m.gyro[1] * g_gyro_unit, -kMaxGyro, kMaxGyro),
        clampd((g_m.gyro[2] + rate) * g_gyro_unit, -kMaxGyro, kMaxGyro)
    };
    uint64_t ts = g_m.ts_us; float bo[3]; basic_orientation(g_m.accel_out, bo);
    pthread_mutex_unlock(&g_lock);
    memset(G2H(a), 0, 248);
    rt_w32(c, a, (uint32_t)ts);
    for (uint32_t i = 0; i < 3; i++) { put_f(c, a + 4 + 4*i, (float)ac[i]); put_f(c, a + 16 + 4*i, (float)w[i]); }
    put_f(c, a + 40, (float)q.x); put_f(c, a + 44, (float)q.y); put_f(c, a + 48, (float)q.z); put_f(c, a + 52, (float)q.w);
    /* SceUMatrix4 is column-major (col 0..3 linearly in memory) */
    float M[16] = {
        (float)(1 - 2*(q.y*q.y + q.z*q.z)), (float)(2*(q.x*q.y + q.w*q.z)),     (float)(2*(q.x*q.z - q.w*q.y)),     0.f,
        (float)(2*(q.x*q.y - q.w*q.z)),     (float)(1 - 2*(q.x*q.x + q.z*q.z)), (float)(2*(q.y*q.z + q.w*q.x)),     0.f,
        (float)(2*(q.x*q.z + q.w*q.y)),     (float)(2*(q.y*q.z - q.w*q.x)),     (float)(1 - 2*(q.x*q.x + q.y*q.y)), 0.f,
        0.f,                                0.f,                                0.f,                                1.f
    };
    for (uint32_t m = 0; m < 2; m++) for (uint32_t k = 0; k < 16; k++)
        put_f(c, a + 56 + 64*m + 4*k, M[k]);
    for (uint32_t i = 0; i < 3; i++) put_f(c, a + 188 + 4*i, bo[i]);
    rt_w64(c, a + 200, ts);
    RET(0);
}
static void sceMotionGetSensorState_(GuestCtx *c) {
    uint32_t a = ARG(0); int n = (int)ARG(1);
    if (!a) { RET(0x80360209); return; }
    if (n < 1) { RET(0x80360205); return; }
    pthread_mutex_lock(&g_lock);
    if (!g_m.sampling) { pthread_mutex_unlock(&g_lock); RET(0x80360206); return; }
    motion_update_locked();
    double ac[3] = { -g_m.accel_spec[0], -g_m.accel_spec[1], -g_m.accel_spec[2] }, w[3] = { g_m.gyro_raw[0], g_m.gyro_raw[1], g_m.gyro_raw[2] };
    uint64_t ts = g_m.ts_us; uint32_t cnt = g_m.counter; pthread_mutex_unlock(&g_lock);
    memset(G2H(a), 0, 64);
    for (uint32_t i = 0; i < 3; i++) { put_f(c, a + 4*i, (float)ac[i]); put_f(c, a + 12 + 4*i, (float)w[i]); }
    rt_w32(c, a + 36, (uint32_t)ts); rt_w32(c, a + 40, cnt); rt_w64(c, a + 48, ts);
    RET(1);
}
static void sceMotionGetBasicOrientation_(GuestCtx *c) {
    uint32_t a = ARG(0); if (!a) { RET(0x80360209); return; }
    pthread_mutex_lock(&g_lock);
    float bo[3]; basic_orientation(g_m.accel_spec, bo);
    pthread_mutex_unlock(&g_lock);
    for (uint32_t i = 0; i < 3; i++) put_f(c, a + 4*i, bo[i]);
    RET(0);
}
void inp_calibrate_gyro(void) {
    pthread_mutex_lock(&g_lock);
    g_m.bias[0] = g_m.gyro_raw[0]; g_m.bias[1] = g_m.gyro_raw[1]; g_m.bias[2] = g_m.gyro_raw[2]; g_m.still_t = 0;
    pthread_mutex_unlock(&g_lock);
}
void inp_recenter_motion(void) {
    pthread_mutex_lock(&g_lock);
    g_m.need_reset = 1;
    pthread_mutex_unlock(&g_lock);
}

/* ------------------------------------------------------------------ export table */
const RtExport rt_exports_input[] = {
    E(sceCtrlReadBufferPositive, sceCtrlReadBufferPositive_), E(sceCtrlPeekBufferPositive, sceCtrlReadBufferPositive_),
    E(sceCtrlReadBufferPositive2, sceCtrlReadBufferPositive_), E(sceCtrlPeekBufferPositive2, sceCtrlReadBufferPositive_),
    E(sceCtrlReadBufferNegative, sceCtrlReadBufferNegative_), E(sceCtrlPeekBufferNegative, sceCtrlReadBufferNegative_),
    E(sceCtrlSetSamplingMode, sceCtrlSetSamplingMode_), E(sceCtrlSetSamplingModeExt, sceCtrlSetSamplingMode_),
    E(sceCtrlGetSamplingMode, sceCtrlGetSamplingMode_),
    E(sceTouchGetPanelInfo, sceTouchGetPanelInfo_), E(sceTouchSetSamplingState, sceTouchSetSamplingState_),
    E(sceTouchGetSamplingState, sceTouchGetSamplingState_), E(sceTouchPeek, sceTouchPeek_), E(sceTouchRead, sceTouchPeek_),
    E(sceTouchEnableTouchForce, ret0), E(sceTouchDisableTouchForce, ret0),
    E(sceMotionStartSampling, sceMotionStartSampling_), E(sceMotionStopSampling, sceMotionStopSampling_),
    E(sceMotionReset, sceMotionReset_), E(sceMotionGetState, sceMotionGetState_),
    E(sceMotionGetSensorState, sceMotionGetSensorState_), E(sceMotionGetBasicOrientation, sceMotionGetBasicOrientation_),
    E(sceMotionSetTiltCorrection, sceMotionSetTiltCorrection_), E(sceMotionGetTiltCorrection, sceMotionGetTiltCorrection_),
    E(sceMotionSetDeadband, sceMotionSetDeadband_), E(sceMotionGetDeadband, sceMotionGetDeadband_),
    E(sceMotionSetGyroBiasCorrection, sceMotionSetGyroBiasCorrection_), E(sceMotionGetGyroBiasCorrection, sceMotionGetGyroBiasCorrection_),
    E(sceMotionSetAngleThreshold, sceMotionSetAngleThreshold_), E(sceMotionGetAngleThreshold, sceMotionGetAngleThreshold_),
    E(sceMotionRotateYaw, sceMotionRotateYaw_),
    E(sceMotionMagnetometerOn, ret0), E(sceMotionMagnetometerOff, ret0), E(sceMotionGetMagnetometerState, ret0),
    { 0, 0, 0 }
};
