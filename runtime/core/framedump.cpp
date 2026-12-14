/* framedump.cpp — debug: dump displayed frames to PNG (GR_DUMP_FRAMES="8,12,20" seconds after boot,
 * GR_DUMP_DIR = output dir, default <port>/meta/shots). Hooks sceDisplaySetFrameBuf via the core
 * override table and reads the frame back through runtime/gxm's gxm_debug_readback. Also logs a
 * once-per-second frame/brightness summary when GR_FRAME_STATS=1. */
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
extern "C" {
#include "rt.h"
}
#ifdef RT_HAVE_GXM
bool gxm_debug_readback(uint32_t data_addr, std::vector<uint8_t> *rgba, uint32_t *w, uint32_t *h);
#endif

static uint32_t crc_tab[256];
static uint32_t crc32_upd(uint32_t c, const uint8_t *p, size_t n) {
    if (!crc_tab[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t k = i; for (int j = 0; j < 8; j++) k = (k & 1) ? 0xEDB88320u ^ (k >> 1) : k >> 1; crc_tab[i] = k; }
    c = ~c; while (n--) c = crc_tab[(c ^ *p++) & 0xff] ^ (c >> 8); return ~c;
}
static void put32be(std::vector<uint8_t> &v, uint32_t x) { v.push_back(x >> 24); v.push_back(x >> 16); v.push_back(x >> 8); v.push_back(x); }
static void chunk(FILE *f, const char *type, const std::vector<uint8_t> &d) {
    std::vector<uint8_t> b; put32be(b, (uint32_t)d.size()); b.insert(b.end(), type, type + 4); b.insert(b.end(), d.begin(), d.end());
    put32be(b, crc32_upd(0, b.data() + 4, b.size() - 4)); fwrite(b.data(), 1, b.size(), f);
}
/* PNG with stored (uncompressed) deflate blocks: simple and dependency-free */
static bool write_png(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    FILE *f = fopen(path, "wb"); if (!f) return false;
    fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
    std::vector<uint8_t> ih; put32be(ih, w); put32be(ih, h); ih.push_back(8); ih.push_back(2); ih.push_back(0); ih.push_back(0); ih.push_back(0);
    chunk(f, "IHDR", ih);
    std::vector<uint8_t> raw; raw.reserve((size_t)h * (w * 3 + 1));
    for (uint32_t y = 0; y < h; y++) { raw.push_back(0); for (uint32_t x = 0; x < w; x++) { const uint8_t *p = rgba + ((size_t)y * w + x) * 4; raw.push_back(p[0]); raw.push_back(p[1]); raw.push_back(p[2]); } }
    std::vector<uint8_t> z; z.push_back(0x78); z.push_back(0x01);
    uint32_t a = 1, b2 = 0;
    for (size_t i = 0; i < raw.size(); i++) { a = (a + raw[i]) % 65521; b2 = (b2 + a) % 65521; }
    for (size_t off = 0; off < raw.size();) {
        size_t n = raw.size() - off; if (n > 65535) n = 65535;
        z.push_back(off + n == raw.size() ? 1 : 0); z.push_back(n & 0xff); z.push_back(n >> 8); z.push_back(~n & 0xff); z.push_back((~n >> 8) & 0xff);
        z.insert(z.end(), raw.begin() + off, raw.begin() + off + n); off += n;
    }
    put32be(z, (b2 << 16) | a);
    chunk(f, "IDAT", z); chunk(f, "IEND", {});
    fclose(f); return true;
}

static std::vector<double> g_times; static size_t g_next; static int g_inited, g_stats;
static uint64_t g_frames, g_stat_t;
static void dump_frame(uint32_t base, const char *tag);
extern "C" void framedump_all_surfaces(void);
static void log_scene_stats(void);
static void init_once() {
    if (g_inited) return; g_inited = 1;
    if (const char *e = getenv("GR_DUMP_FRAMES")) { for (const char *p = e; *p;) { g_times.push_back(atof(p)); const char *q = strchr(p, ','); if (!q) break; p = q + 1; } }
    g_stats = getenv("GR_FRAME_STATS") ? 1 : 0;
}

static void dump_frame(uint32_t base, const char *tag) {
#ifdef RT_HAVE_GXM
    std::vector<uint8_t> px; uint32_t w = 0, h = 0;
    if (!gxm_debug_readback(base, &px, &w, &h)) { RT_LOGW("framedump: no readable surface at %08x", base); return; }
    uint64_t sum = 0; uint32_t mx = 0;
    for (size_t i = 0; i < px.size(); i += 4) { uint32_t v = px[i] > px[i + 1] ? px[i] : px[i + 1]; if (px[i + 2] > v) v = px[i + 2]; sum += v; if (v > mx) mx = v; }
    char path[1200];
    const char *dir = getenv("GR_DUMP_DIR");
    if (tag) {
        if (dir) snprintf(path, sizeof path, "%s/frame_%s.png", dir, tag); else snprintf(path, sizeof path, "%s/shots/frame_%s.png", rt_meta_dir(), tag);
        write_png(path, px.data(), w, h);
    }
    RT_LOGI("framedump: fb %08x %ux%u max %u mean %.2f%s%s", base, w, h, mx, (double)sum / (px.size() / 4 ? px.size() / 4 : 1), tag ? " -> " : "", tag ? path : "");
#else
    (void)base; (void)tag;
#endif
}

static void ov_SetFrameBuf(GuestCtx *c) {
    init_once();
    uint32_t fb = ARG(0), base = fb ? R32(c, fb + 4) : 0;
    g_frames++;
    double t = (rt_time_us() - 10000000ull) / 1e6;
    if (base && g_next < g_times.size() && t >= g_times[g_next]) {
        char tag[32]; snprintf(tag, sizeof tag, "t%05.1fs", t); g_next++;
        dump_frame(base, tag);
    } else if (base && g_stats && rt_time_us() - g_stat_t > 1000000) {
        g_stat_t = rt_time_us();
        RT_LOGI("frames: %llu", (unsigned long long)g_frames);
        log_scene_stats();
        dump_frame(base, nullptr);
        static int once; if (!once && g_frames > 150) { once = 1; framedump_all_surfaces(); }
    }
    if (RtImportFn prev = rt_import_prev(NID_sceDisplaySetFrameBuf)) prev(c); else RET(0);
}

/* remember every color surface the game creates (to read back render targets other than the fb) */
static uint32_t g_surf[64]; static uint32_t g_surf_w[64], g_surf_h[64]; static int g_nsurf;
static void ov_ColorSurfaceInit(GuestCtx *c) {
    /* (surface, colorFormat, surfaceType, scaleMode, outputRegisterSize, width, height, strideInPixels, data) */
    uint32_t w = ARG(5), h = ARG(6), data = ARG(8);
    RT_LOGI("ColorSurfaceInit fmt %08x type %x %ux%u stride %u data %08x", ARG(1), ARG(2), w, h, ARG(7), data);
    int k; for (k = 0; k < g_nsurf && g_surf[k] != data; k++) {}
    if (k == g_nsurf && g_nsurf < 64) { g_surf[g_nsurf] = data; g_surf_w[k] = w; g_surf_h[k] = h; g_nsurf++; }
    if (RtImportFn prev = rt_import_prev(NID_sceGxmColorSurfaceInit)) prev(c); else RET(0);
}
/* per-surface scene / draw counters (GR_FRAME_STATS) */
static uint32_t g_cur_surf; static struct { uint32_t data, scenes, draws; } g_sc[64]; static int g_nsc;
static void ov_BeginScene(GuestCtx *c) {
    /* (context, flags, renderTarget, validRegion, vertexSync, fragmentSync, colorSurface*, depthStencil*) */
    uint32_t cs = ARG(6);
    g_cur_surf = cs ? R32(c, cs) : 0;   /* gxm keeps data address in word 0 of its private surface layout */
    int k; for (k = 0; k < g_nsc && g_sc[k].data != g_cur_surf; k++) {}
    if (k == g_nsc && g_nsc < 64) { g_sc[k].data = g_cur_surf; g_nsc++; }
    if (k < 64) g_sc[k].scenes++;
    if (RtImportFn prev = rt_import_prev(NID_sceGxmBeginScene)) prev(c); else RET(0);
}
static void ov_Draw(GuestCtx *c) {
    for (int k = 0; k < g_nsc; k++) if (g_sc[k].data == g_cur_surf) { g_sc[k].draws++; break; }
    if (RtImportFn prev = rt_import_prev(NID_sceGxmDraw)) prev(c); else RET(0);
}
static void log_scene_stats(void) {
    char b[1024]; int n = 0;
    for (int k = 0; k < g_nsc && n < 900; k++) n += snprintf(b + n, sizeof b - n, " %08x:%u/%u", g_sc[k].data, g_sc[k].scenes, g_sc[k].draws);
    RT_LOGI("scenes/draws per color surface:%s", b);
}
extern "C" void framedump_all_surfaces(void) {
    for (int i = 0; i < g_nsurf; i++) { char tag[48]; snprintf(tag, sizeof tag, "surf_%08x", g_surf[i]); dump_frame(g_surf[i], getenv("GR_DUMP_SURFACES") ? tag : nullptr); }
}
extern "C" const RtExport rt_exports_core_framedump[] = {
    { NID_sceDisplaySetFrameBuf, "sceDisplaySetFrameBuf", ov_SetFrameBuf },
    { NID_sceGxmColorSurfaceInit, "sceGxmColorSurfaceInit", ov_ColorSurfaceInit },
    { NID_sceGxmBeginScene, "sceGxmBeginScene", ov_BeginScene },
    { NID_sceGxmDraw, "sceGxmDraw", ov_Draw },
    { 0, 0, 0 }
};

/* GR_PROBE=1: debug probe called from patched-in gen code at f_81060aaa entry (float camera update). */
extern "C" void gr_probe_cam(GuestCtx *c) {
    static int en = -1; static FILE *f;
    if (en < 0) { const char *e = getenv("GR_PROBE"); en = e && *e && *e != '0'; if (en) f = fopen("probe_cam.txt", "w"); }
    if (!en || !f) return;
    uint32_t th = c->r[0];
    fprintf(f, "%.4f %08x rate=%08x", (double)rt_time_us() / 1e6, th, R32(c, R32(c, th + 0x1b0)));
    for (uint32_t o = 0x80; o < 0xc0; o += 4) fprintf(f, " %08x", R32(c, th + o));
    fprintf(f, "\n"); fflush(f);
}

/* GR_PROBE_OBJ=1 (debug, attack_timing.md section 13): called from temporary lines at the top of player action updates.
 * Appends a binary record to probe_obj.bin: f64 time, u32 tag, u32 caller lr, u32 r1 (player), then player[0..0x2c00) and
 * (*(player+4))[0..0x100). Optional window GR_PROBE_T0 / GR_PROBE_T1 (seconds, log clock). */
static thread_local int t_probe_logic;   /* set on the thread that runs the player action updates */
extern "C" void gr_probe_obj(GuestCtx *c, uint32_t tag) {
    t_probe_logic = 1;
    static int en = -1; static FILE *f; static double t0 = 0, t1 = 1e9;
    if (en < 0) {
        const char *e = getenv("GR_PROBE_OBJ"); en = e && *e && *e != '0';
        if (const char *a = getenv("GR_PROBE_T0")) t0 = atof(a);
        if (const char *b = getenv("GR_PROBE_T1")) t1 = atof(b);
        if (en) f = fopen("probe_obj.bin", "wb");
    }
    if (!en || !f) return;
    double t = (double)rt_time_us() / 1e6;
    if (t < t0 || t > t1) return;
    uint32_t pl = c->r[1], sub = R32(c, pl + 4), hdr[3] = { tag, c->r[14], pl };   /* r14 = caller lr */
    fwrite(&t, 8, 1, f); fwrite(hdr, 4, 3, f);
    fwrite(c->mem + pl, 1, 0x2c00, f);
    fwrite(c->mem + sub, 1, 0x100, f);
    fflush(f);
}
/* GR_PROBE_OBJ debug (section 13): gr_probe_chg(c, lr) placed after the calls of an instrumented gen function logs (probe_chg.txt)
 * the first call site, on the logic thread, after which player+GR_PROBE_WATCH (hex, default c0) changed. site 0 = set player
 * (r1) + baseline (top of an action update), site 1 = re-baseline only. */
extern "C" { uint32_t g_probe_pl, g_probe_q[4]; }
extern "C" void gr_probe_chg(GuestCtx *c, uint32_t site) {
    static FILE *f; static int en = -1;
    if (en < 0) { const char *e = getenv("GR_PROBE_OBJ"); en = e && *e && *e != '0'; if (en) f = fopen("probe_chg.txt", "w"); }
    if (!en || !f) return;
    static uint32_t wo = 0;
    if (!wo) { const char *w = getenv("GR_PROBE_WATCH"); wo = w ? (uint32_t)strtoul(w, nullptr, 16) : 0xc0; }
    if (site == 0) { g_probe_pl = c->r[1]; memcpy(g_probe_q, c->mem + g_probe_pl + wo, 16); return; }
    if (!g_probe_pl || !t_probe_logic) return;
    if (site == 1) { memcpy(g_probe_q, c->mem + g_probe_pl + wo, 16); return; }
    if (memcmp(g_probe_q, c->mem + g_probe_pl + wo, 16)) {
        float a[4], b[4]; memcpy(a, g_probe_q, 16); memcpy(b, c->mem + g_probe_pl + wo, 16);
        fprintf(f, "%.4f site=%08x q %.4f %.4f -> %.4f %.4f\n", (double)rt_time_us() / 1e6, site, a[1], a[3], b[1], b[3]);
        memcpy(g_probe_q, c->mem + g_probe_pl + wo, 16); fflush(f);
    }
}
/* GR_PROBE_WORDS=1 (debug, attack_timing.md section 14 / meta/timing_audit.md): generic probe for temporary gen lines.
 * gr_probe_words(c, tag, base, off, n) appends "time tag base w[off..off+4n)" (hex words) to probe_words.txt (exe dir).
 * Optional window GR_PROBE_T0 / GR_PROBE_T1 (seconds, log clock). Safe for any thread (one mutex-free FILE, line-buffered). */
extern "C" void gr_probe_words(GuestCtx *c, uint32_t tag, uint32_t base, uint32_t off, uint32_t n) {
    static int en = -1; static FILE *f; static double t0 = 0, t1 = 1e9;
    if (en < 0) {
        const char *e = getenv("GR_PROBE_WORDS"); en = e && *e && *e != '0';
        if (const char *a = getenv("GR_PROBE_T0")) t0 = atof(a);
        if (const char *b = getenv("GR_PROBE_T1")) t1 = atof(b);
        if (en) f = fopen("probe_words.txt", "w");
    }
    if (!en || !f || !base) return;
    double t = (double)rt_time_us() / 1e6;
    if (t < t0 || t > t1) return;
    char b[2048]; int k = snprintf(b, sizeof b, "%.4f %x %08x", t, tag, base);
    for (uint32_t i = 0; i < n && k < (int)sizeof b - 12; i++) k += snprintf(b + k, sizeof b - k, " %08x", R32(c, base + off + 4 * i));
    b[k++] = '\n'; fwrite(b, 1, k, f); fflush(f);
}
