/* videodec.inc.c — SceVideodecUser: H.264 decoding for cutscenes (software, OpenH264).
 *
 * Game usage (meta/decomp/decomp_009.c FUN_8124b578 / FUN_8124b98c): type 0x1001; output SceAvcdecPicture with
 *   pixelType 0x20 (YUV420 packed raster: Y plane, then interleaved UV, one buffer at pPicture[0]),
 *   framePitch / frameWidth / frameHeight chosen by the game. One AU in per sceAvcdecDecode, at most one picture out
 *   (the hardware decoder has output delay for B-frames: the game then drains with sceAvcdecDecodeStop).
 * Display-order pictures come from OpenH264; presentation time stamps are re-attached by sorting the pending AU PTS
 * values (output order == ascending PTS).
 * Guest layouts: SceAvcdecAu {pts.upper@0 pts.lower@4 dts.upper@8 dts.lower@c es.pBuf@10 es.size@14};
 *   SceAvcdecArrayPicture {numOfOutput@0 numOfElm@4 pPicture**@8};
 *   SceAvcdecPicture {size@0 frame{pixelType@4 pitch@8 width@c height@10 horizSize@14 vertSize@18 ... pPicture[2]@3c} info{... pts.upper@5c pts.lower@60}}.
 */
#include "h264_shim.h"

#define VD_MAX 4
typedef struct {
    int used; void *h264;
    uint64_t pend[64]; int npend;            /* pending AU timestamps (unsorted) */
    int have_last; uint64_t last_pts; int last_w, last_h;
    int is_nv21;
} VDec;
static VDec g_vd[VD_MAX];
static pthread_mutex_t g_vd_lock = PTHREAD_MUTEX_INITIALIZER;

static VDec *vd_get(uint32_t handle) { int i = (int)handle - 0x5000; return (i >= 0 && i < VD_MAX && g_vd[i].used) ? &g_vd[i] : NULL; }

static void vd_QueryMemSize(GuestCtx *c) { if (ARG(2)) GW32(c, ARG(2), 0x40000); RET(0); }
static void vd_InitLibrary(GuestCtx *c) { RET(0); }
static void vd_TermLibrary(GuestCtx *c) { RET(0); }
static void vd_QueryDecoderMemSize(GuestCtx *c) { if (ARG(2)) GW32(c, ARG(2), 0x100000); RET(0); }

static void vd_Create(GuestCtx *c) {
    uint32_t ctrl = ARG(1);
    if (ARG(0) != 0x1001) { RET(0x80620002); return; }
    if (!ctrl) { RET(0x80620009); return; }
    pthread_mutex_lock(&g_vd_lock);
    int idx = -1; for (int i = 0; i < VD_MAX; i++) if (!g_vd[i].used) { idx = i; break; }
    if (idx < 0) { pthread_mutex_unlock(&g_vd_lock); RET(0x80620008); return; }
    VDec *d = &g_vd[idx]; memset(d, 0, sizeof *d);
    d->h264 = h264_create();
    if (!d->h264) { pthread_mutex_unlock(&g_vd_lock); RET(0x80620003); return; }
    d->used = 1; d->is_nv21 = getenv("GR_VDEC_NV21") != NULL;
    pthread_mutex_unlock(&g_vd_lock);
    GW32(c, ctrl, 0x5000 + idx);
    MLOGI("avcdec: decoder %d created (query %ux%u refs %u)", 0x5000 + idx, GR32(c, ARG(2)), GR32(c, ARG(2) + 4), GR32(c, ARG(2) + 8));
    RET(0);
}
static void vd_Delete(GuestCtx *c) {
    uint32_t ctrl = ARG(0); if (!ctrl) { RET(0x80620009); return; }
    pthread_mutex_lock(&g_vd_lock);
    VDec *d = vd_get(GR32(c, ctrl));
    if (d) { h264_destroy(d->h264); memset(d, 0, sizeof *d); }
    pthread_mutex_unlock(&g_vd_lock);
    RET(d ? 0 : 0x80620002);
}

static void vd_pend_add(VDec *d, uint64_t pts) {
    if (d->npend < 64) d->pend[d->npend++] = pts;
}
static uint64_t vd_pend_take_min(VDec *d) {
    if (d->npend == 0) return d->have_last ? d->last_pts : 0;
    int m = 0; for (int i = 1; i < d->npend; i++) if (d->pend[i] < d->pend[m]) m = i;
    uint64_t v = d->pend[m]; d->pend[m] = d->pend[--d->npend]; return v;
}

/* write one decoded frame into the guest picture; returns 1 */
static int vd_emit(GuestCtx *c, VDec *d, uint32_t arr, const H264Frame *f) {
    uint32_t pics = GR32(c, arr + 8);
    uint32_t pic = pics ? GR32(c, pics) : 0;
    if (!pic) return 0;
    uint32_t out = GR32(c, pic + 0x3c), pitch = GR32(c, pic + 8), W = GR32(c, pic + 0xc), H = GR32(c, pic + 0x10);
    uint32_t ptype = GR32(c, pic + 4);
    if (!out) return 0;
    if (pitch < W) pitch = W;
    uint8_t *dst = (uint8_t *)G2H(out);
    int w = f->width < (int)W ? f->width : (int)W, h = f->height < (int)H ? f->height : (int)H;
    for (int y = 0; y < h; y++) memcpy(dst + (size_t)y * pitch, f->y + (size_t)y * f->stride_y, (size_t)w);
    if (ptype & 0x10) {                        /* YUV420_RASTER: planar Y, U, V */
        uint8_t *u = dst + (size_t)pitch * H, *v = u + (size_t)(pitch / 2) * (H / 2);
        for (int y = 0; y < h / 2; y++) {
            memcpy(u + (size_t)y * (pitch / 2), f->u + (size_t)y * f->stride_c, (size_t)(w / 2));
            memcpy(v + (size_t)y * (pitch / 2), f->v + (size_t)y * f->stride_c, (size_t)(w / 2));
        }
    } else {                                   /* 0x20 packed: interleaved chroma after luma */
        uint8_t *uv = dst + (size_t)pitch * H;
        const uint8_t *p0 = d->is_nv21 ? f->v : f->u, *p1 = d->is_nv21 ? f->u : f->v;
        for (int y = 0; y < h / 2; y++) {
            uint8_t *r = uv + (size_t)y * pitch;
            const uint8_t *a = p0 + (size_t)y * f->stride_c, *b = p1 + (size_t)y * f->stride_c;
            for (int x = 0; x < w / 2; x++) { r[2*x] = a[x]; r[2*x+1] = b[x]; }
        }
    }
    uint64_t pts = vd_pend_take_min(d); d->last_pts = pts; d->have_last = 1; d->last_w = f->width; d->last_h = f->height;
    GW32(c, pic + 0x14, (uint32_t)f->width); GW32(c, pic + 0x18, (uint32_t)f->height);
    GW32(c, pic + 0x5c, (uint32_t)(pts >> 32)); GW32(c, pic + 0x60, (uint32_t)pts);
    GW32(c, arr, GR32(c, arr) + 1);
    return 1;
}

static void vd_Decode(GuestCtx *c) {
    uint32_t ctrl = ARG(0), au = ARG(1), arr = ARG(2);
    if (!ctrl || !au || !arr) { RET(0x80620009); return; }
    uint64_t pts = ((uint64_t)GR32(c, au) << 32) | GR32(c, au + 4);
    uint32_t es = GR32(c, au + 0x10), sz = GR32(c, au + 0x14);
    /* look the decoder up under the lock: DeleteDecoder (movie skipped with START) runs on another thread */
    pthread_mutex_lock(&g_vd_lock);
    VDec *d = vd_get(GR32(c, ctrl));
    if (!d) { pthread_mutex_unlock(&g_vd_lock); RET(0x80620002); return; }
    if (es && sz) {
        vd_pend_add(d, pts);
        int st = h264_decode(d->h264, (const uint8_t *)G2H(es), (int)sz);
        if (st != 0) MLOGW("avcdec: decode state 0x%x (AU %u bytes)", st, sz);
    }
    H264Frame f;
    if (h264_pop(d->h264, &f)) vd_emit(c, d, arr, &f);
    pthread_mutex_unlock(&g_vd_lock);
    RET(0);
}
static void vd_DecodeStop(GuestCtx *c) {
    uint32_t ctrl = ARG(0), arr = ARG(1);
    if (!ctrl || !arr) { RET(0x80620009); return; }
    pthread_mutex_lock(&g_vd_lock);
    VDec *d = vd_get(GR32(c, ctrl));
    if (!d) { pthread_mutex_unlock(&g_vd_lock); RET(0x80620002); return; }
    GW32(c, arr, 0);
    int had = h264_pending(d->h264);
    if (had == 0) had = h264_flush(d->h264);
    H264Frame f;
    if (h264_pop(d->h264, &f)) vd_emit(c, d, arr, &f);
    pthread_mutex_unlock(&g_vd_lock);
    RET(0);
}
static void vd_DecodeFlush(GuestCtx *c) {
    pthread_mutex_lock(&g_vd_lock);
    VDec *d = vd_get(GR32(c, ARG(0)));
    if (!d) { pthread_mutex_unlock(&g_vd_lock); RET(0x80620002); return; }
    h264_flush(d->h264); { H264Frame f; while (h264_pop(d->h264, &f)) {} }
    d->npend = 0; h264_reset(d->h264);
    pthread_mutex_unlock(&g_vd_lock);
    RET(0);
}
static void vd_AvailableSize(GuestCtx *c) { RET(0x100000); }

#define VIDEODEC_EXPORTS \
    E(sceVideodecQueryMemSize, vd_QueryMemSize), E(sceVideodecInitLibraryWithUnmapMem, vd_InitLibrary), \
    E(sceVideodecInitLibrary, vd_InitLibrary), E(sceVideodecTermLibrary, vd_TermLibrary), \
    E(sceAvcdecQueryDecoderMemSize, vd_QueryDecoderMemSize), E(sceAvcdecCreateDecoder, vd_Create), \
    E(sceAvcdecDeleteDecoder, vd_Delete), E(sceAvcdecDecode, vd_Decode), E(sceAvcdecDecodeStop, vd_DecodeStop), \
    E(sceAvcdecDecodeFlush, vd_DecodeFlush), E(sceAvcdecDecodeAvailableSize, vd_AvailableSize),
