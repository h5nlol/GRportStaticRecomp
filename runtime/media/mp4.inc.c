/* mp4.inc.c — SceMp4: an MP4 demuxer exposing the interface used by the game's embedded libSceAvPlayer.
 *
 * Reverse-engineered from the call sites (meta/decomp/decomp_009.c, FUN_8124ab4c class "Mp4 source", vtable 0x8151b0ac):
 *   handle = sceMp4OpenFile(path, allocator*, io*, buffer, bufsize, a5, mode)       (0 = failure; allocator/io/buffer ignored)
 *   sceMp4StartFileStreaming(handle, int *numStreams, u64 *durationMs)               >=0 ok
 *   sceMp4GetStreamInfo(handle, idx, info*)  info = 0x158 bytes, see mp4_fill_info
 *   sceMp4EnableStream(handle, idx, on)
 *   sceMp4GetNextUnit(handle, unit*)  -> 0 = unit ready, 1 = end of stream, <0 error;   unit = 0x38 bytes:
 *        +0x08 u32 size of the access unit        +0x10 u64 PTS (90 kHz)     +0x18 u64 DTS (90 kHz)
 *        +0x28 s32 sync-sample flag               +0x2c u32 stream index
 *   sceMp4GetNextUnitData(handle, dst)  copies the unit selected by the last GetNextUnit into dst (>=0 ok)
 *   sceMp4ReleaseBuffer / CloseFile / Reset / JumpPTS(handle, u64 pts) / PTSToTime(u64)->ms / TimeToPTS(u64 ms)->pts
 * Video access units are delivered as Annex-B H.264 (start codes, SPS+PPS prepended to every sync sample); audio units
 * are raw AAC frames (no ADTS). Five exports have no known name (vtable slots 15..19 of the player, never called by the
 * game's player code); they are logged and return 0.
 */
#define MP4_MAX_TRK 8
#define MP4_MAX_H   8

typedef struct {
    int kind;                 /* 0 video, 1 audio */
    int codec;                /* video 1 = AVC, audio 2 = AAC */
    uint32_t timescale; uint64_t dur_ts; int64_t media_time;
    uint32_t width, height, profile, level, nref;
    uint32_t ch, rate;
    int nal_len;
    uint8_t *ps; uint32_t ps_len;            /* Annex-B SPS+PPS */
    uint32_t n;                              /* samples */
    uint64_t *off; uint32_t *size; int64_t *dts; int32_t *cts; uint8_t *sync;
    uint32_t next; int enabled;
    uint32_t fps_num, fps_den;
} Mp4Trk;

typedef struct {
    int used, opening;
    MFile *f;
    Mp4Trk trk[MP4_MAX_TRK]; int ntrk;
    uint64_t dur_ms;
    uint8_t *cur; uint32_t cur_size, cur_cap;     /* last unit data (converted) */
    int ever_enabled;
    int pending;                                 /* unit selected by GetNextUnit, consumed by GetNextUnitData */
    int pend_trk;
    pthread_mutex_t lock;
} Mp4H;
static Mp4H g_mp4[MP4_MAX_H];
static pthread_mutex_t g_mp4_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_mp4_locks_init;

/* ---- tiny bit reader for the SPS ---- */
typedef struct { const uint8_t *p; size_t n, pos; } MBits;
static uint32_t mb_u(MBits *b, int bits) { uint32_t v = 0; while (bits--) { size_t by = b->pos >> 3; v = (v << 1) | (by < b->n ? (b->p[by] >> (7 - (b->pos & 7))) & 1 : 0); b->pos++; } return v; }
static uint32_t mb_ue(MBits *b) { int z = 0; while (!mb_u(b, 1) && z < 32) z++; return z ? ((1u << z) - 1 + mb_u(b, z)) : 0; }
static int32_t mb_se(MBits *b) { uint32_t k = mb_ue(b); return (k & 1) ? (int32_t)((k + 1) >> 1) : -(int32_t)(k >> 1); }

static uint32_t sps_num_ref_frames(const uint8_t *sps, size_t len) {
    uint8_t rb[256]; size_t n = 0;
    for (size_t i = 1; i < len && n < sizeof rb; i++) {            /* strip NAL header, remove emulation prevention */
        if (i >= 3 && sps[i] == 3 && sps[i-1] == 0 && sps[i-2] == 0) continue;
        rb[n++] = sps[i];
    }
    MBits b = { rb, n, 0 };
    uint32_t prof = mb_u(&b, 8); mb_u(&b, 16); mb_ue(&b);
    if (prof == 100 || prof == 110 || prof == 122 || prof == 244 || prof == 44 || prof == 83 || prof == 86 || prof == 118 || prof == 128 || prof == 138 || prof == 139 || prof == 134 || prof == 135) {
        uint32_t cf = mb_ue(&b); if (cf == 3) mb_u(&b, 1);
        mb_ue(&b); mb_ue(&b); mb_u(&b, 1);
        if (mb_u(&b, 1)) for (int i = 0; i < (cf != 3 ? 8 : 12); i++) if (mb_u(&b, 1)) {
            int sz = i < 6 ? 16 : 64, last = 8, next = 8;
            for (int j = 0; j < sz; j++) { if (next) { next = (last + mb_se(&b) + 256) % 256; } last = next ? next : last; }
        }
    }
    mb_ue(&b);
    uint32_t poc = mb_ue(&b);
    if (poc == 0) mb_ue(&b);
    else if (poc == 1) { mb_u(&b, 1); mb_se(&b); mb_se(&b); uint32_t k = mb_ue(&b); for (uint32_t i = 0; i < k && i < 256; i++) mb_se(&b); }
    return mb_ue(&b);
}

/* ---- box parsing ---- */
typedef struct { const uint8_t *p; size_t n; } MBuf;
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static uint64_t be64(const uint8_t *p) { return ((uint64_t)be32(p) << 32) | be32(p + 4); }
static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

/* find child box of type in [p, p+n); returns payload pointer and size (after the 8/16 byte header) */
static int box_find(const uint8_t *p, size_t n, const char *type, const uint8_t **out, size_t *outn, size_t *from) {
    size_t pos = from ? *from : 0;
    while (pos + 8 <= n) {
        uint64_t sz = be32(p + pos); size_t hdr = 8;
        if (sz == 1) { if (pos + 16 > n) break; sz = be64(p + pos + 8); hdr = 16; } else if (sz == 0) sz = n - pos;
        if (sz < hdr || pos + sz > n) break;
        if (!memcmp(p + pos + 4, type, 4)) { *out = p + pos + hdr; *outn = (size_t)sz - hdr; if (from) *from = pos + (size_t)sz; return 1; }
        pos += (size_t)sz;
    }
    return 0;
}

static void mp4_free_trk(Mp4Trk *t) { free(t->ps); free(t->off); free(t->size); free(t->dts); free(t->cts); free(t->sync); memset(t, 0, sizeof *t); }

static int mp4_parse_trak(const uint8_t *trak, size_t tn, Mp4Trk *t) {
    const uint8_t *b; size_t bn;
    const uint8_t *mdia, *minf, *stbl; size_t mdian, minfn, stbln;
    if (!box_find(trak, tn, "mdia", &mdia, &mdian, NULL)) return -1;
    if (box_find(mdia, mdian, "mdhd", &b, &bn, NULL)) {
        if (b[0] == 1) { t->timescale = be32(b + 20); t->dur_ts = be64(b + 24); } else { t->timescale = be32(b + 12); t->dur_ts = be32(b + 16); }
    }
    char hdlr[5] = {0};
    if (box_find(mdia, mdian, "hdlr", &b, &bn, NULL) && bn >= 12) memcpy(hdlr, b + 8, 4);
    if (!strcmp(hdlr, "vide")) t->kind = 0; else if (!strcmp(hdlr, "soun")) t->kind = 1; else return -1;
    { const uint8_t *edts, *elst; size_t en, eln;
      if (box_find(trak, tn, "edts", &edts, &en, NULL) && box_find(edts, en, "elst", &elst, &eln, NULL) && eln >= 8) {
          uint32_t cnt = be32(elst + 4); int ver = elst[0];
          for (uint32_t i = 0; i < cnt; i++) {
              const uint8_t *e = elst + 8 + i * (ver ? 20u : 12u);
              if ((size_t)(e - elst) + (ver ? 20 : 12) > eln) break;
              int64_t mt = ver ? (int64_t)be64(e + 8) : (int32_t)be32(e + 4);
              if (mt >= 0) { t->media_time = mt; break; }      /* first non-empty edit */
          }
      } }
    if (!box_find(mdia, mdian, "minf", &minf, &minfn, NULL) || !box_find(minf, minfn, "stbl", &stbl, &stbln, NULL)) return -1;
    /* sample description */
    if (box_find(stbl, stbln, "stsd", &b, &bn, NULL) && bn > 16) {
        const uint8_t *e = b + 8; size_t en = bn - 8;           /* first entry: size,type,... */
        uint32_t esz = be32(e); if (esz > en) esz = (uint32_t)en;
        if (t->kind == 0 && esz > 86) {
            t->width = be16(e + 8 + 24); t->height = be16(e + 8 + 26);
            const uint8_t *avcc; size_t an;
            if (box_find(e + 8 + 78, esz - 8 - 78, "avcC", &avcc, &an, NULL) && an >= 7) {
                t->codec = 1; t->profile = avcc[1]; t->level = avcc[3]; t->nal_len = (avcc[4] & 3) + 1;
                size_t pos = 6; uint32_t nsps = avcc[5] & 31; uint8_t *ps = (uint8_t *)malloc(an + 64); size_t pl = 0;
                for (uint32_t i = 0; i < nsps && pos + 2 <= an; i++) {
                    uint32_t l = be16(avcc + pos); pos += 2; if (pos + l > an) break;
                    ps[pl++] = 0; ps[pl++] = 0; ps[pl++] = 0; ps[pl++] = 1; memcpy(ps + pl, avcc + pos, l); pl += l;
                    if (i == 0) t->nref = sps_num_ref_frames(avcc + pos, l);
                    pos += l;
                }
                uint32_t npps = pos < an ? avcc[pos++] : 0;
                for (uint32_t i = 0; i < npps && pos + 2 <= an; i++) {
                    uint32_t l = be16(avcc + pos); pos += 2; if (pos + l > an) break;
                    ps[pl++] = 0; ps[pl++] = 0; ps[pl++] = 0; ps[pl++] = 1; memcpy(ps + pl, avcc + pos, l); pl += l; pos += l;
                }
                t->ps = ps; t->ps_len = (uint32_t)pl;
            }
        } else if (t->kind == 1 && esz > 36) {
            t->ch = be16(e + 8 + 16); t->rate = be32(e + 8 + 24) >> 16; t->codec = 2;
            const uint8_t *es; size_t esn;
            if (box_find(e + 8 + 28, esz - 8 - 28, "esds", &es, &esn, NULL)) {          /* find DecoderSpecificInfo (tag 5) */
                for (size_t i = 4; i + 6 < esn; i++) if (es[i] == 5) {
                    size_t j = i + 1; uint32_t len = 0; while (j < esn && (es[j] & 0x80)) len = (len << 7) | (es[j++] & 0x7f); if (j < esn) len = (len << 7) | es[j++];
                    if (len >= 2 && j + 2 <= esn) {
                        uint32_t sfi = ((es[j] & 7) << 1) | (es[j+1] >> 7), chc = (es[j+1] >> 3) & 15;
                        static const uint32_t rt[13] = {96000,88200,64000,48000,44100,32000,24000,22050,16000,12000,11025,8000,7350};
                        if (sfi < 13) t->rate = rt[sfi];
                        if (chc) t->ch = chc;
                    }
                    break;
                }
            }
        }
    }
    if (!t->codec) return -1;
    /* sample tables */
    const uint8_t *stts, *stsz, *stsc, *stco, *co64, *stss, *ctts; size_t nstts = 0, nstsz = 0, nstsc = 0, nstco = 0, nco64 = 0, nstss = 0, nctts = 0;
    int h_stts = box_find(stbl, stbln, "stts", &stts, &nstts, NULL), h_stsz = box_find(stbl, stbln, "stsz", &stsz, &nstsz, NULL);
    int h_stsc = box_find(stbl, stbln, "stsc", &stsc, &nstsc, NULL), h_stco = box_find(stbl, stbln, "stco", &stco, &nstco, NULL);
    int h_co64 = box_find(stbl, stbln, "co64", &co64, &nco64, NULL), h_stss = box_find(stbl, stbln, "stss", &stss, &nstss, NULL);
    int h_ctts = box_find(stbl, stbln, "ctts", &ctts, &nctts, NULL);
    if (!h_stts || !h_stsz || !h_stsc || !(h_stco || h_co64)) return -1;
    uint32_t fixed = be32(stsz + 4), n = be32(stsz + 8);
    t->n = n;
    t->off = (uint64_t *)calloc(n ? n : 1, 8); t->size = (uint32_t *)calloc(n ? n : 1, 4); t->dts = (int64_t *)calloc(n ? n : 1, 8);
    t->cts = (int32_t *)calloc(n ? n : 1, 4); t->sync = (uint8_t *)calloc(n ? n : 1, 1);
    for (uint32_t i = 0; i < n; i++) t->size[i] = fixed ? fixed : (12 + 4 * (size_t)i + 4 <= nstsz ? be32(stsz + 12 + 4 * i) : 0);
    { uint32_t cnt = be32(stts + 4), s = 0; int64_t d = 0;
      for (uint32_t i = 0; i < cnt && s < n; i++) { uint32_t c = be32(stts + 8 + 8*i), dl = be32(stts + 12 + 8*i);
          if (i == 0 && c) { t->fps_num = t->timescale; t->fps_den = dl; }
          for (uint32_t k = 0; k < c && s < n; k++) { t->dts[s++] = d; d += dl; } } }
    if (h_ctts) { uint32_t cnt = be32(ctts + 4), s = 0;
      for (uint32_t i = 0; i < cnt && s < n; i++) { uint32_t c = be32(ctts + 8 + 8*i); int32_t o = (int32_t)be32(ctts + 12 + 8*i);
          for (uint32_t k = 0; k < c && s < n; k++) t->cts[s++] = o; } }
    if (h_stss) { uint32_t cnt = be32(stss + 4); for (uint32_t i = 0; i < cnt; i++) { uint32_t s = be32(stss + 8 + 4*i); if (s >= 1 && s <= n) t->sync[s - 1] = 1; } }
    else memset(t->sync, 1, n);
    { uint32_t nch = h_stco ? be32(stco + 4) : be32(co64 + 4), cnt = be32(stsc + 4), s = 0;
      for (uint32_t ci = 1; ci <= nch && s < n; ci++) {
          uint32_t spc = 0; for (uint32_t i = 0; i < cnt; i++) if (be32(stsc + 8 + 12*i) <= ci) spc = be32(stsc + 12 + 12*i);
          uint64_t o = h_stco ? be32(stco + 8 + 4*(ci-1)) : be64(co64 + 8 + 8*(ci-1));
          for (uint32_t k = 0; k < spc && s < n; k++) { t->off[s] = o; o += t->size[s]; s++; } } }
    return 0;
}

static int mp4_load(Mp4H *h) {
    uint64_t fsz = mfile_size(h->f), pos = 0; uint8_t hdr[16];
    uint8_t *moov = NULL; size_t moovn = 0;
    while (pos + 8 <= fsz) {
        if (mfile_read(h->f, pos, hdr, 16) < 8) break;
        uint64_t sz = be32(hdr); size_t hl = 8;
        if (sz == 1) { sz = be64(hdr + 8); hl = 16; } else if (sz == 0) sz = fsz - pos;
        if (sz < hl) break;
        if (!memcmp(hdr + 4, "moov", 4)) {
            moovn = (size_t)(sz - hl); moov = (uint8_t *)malloc(moovn);
            if (mfile_read(h->f, pos + hl, moov, moovn) != (int64_t)moovn) { free(moov); return -1; }
            break;
        }
        pos += sz;
    }
    if (!moov) return -1;
    const uint8_t *b; size_t bn, from = 0;
    if (box_find(moov, moovn, "mvhd", &b, &bn, NULL) && bn >= 20) {
        uint32_t ts = b[0] == 1 ? be32(b + 20) : be32(b + 12); uint64_t d = b[0] == 1 ? be64(b + 24) : be32(b + 16);
        if (ts) h->dur_ms = d * 1000 / ts;
    }
    while (box_find(moov, moovn, "trak", &b, &bn, &from) && h->ntrk < MP4_MAX_TRK) {
        Mp4Trk *t = &h->trk[h->ntrk];
        if (mp4_parse_trak(b, bn, t) == 0) h->ntrk++; else mp4_free_trk(t);
    }
    free(moov);
    return h->ntrk > 0 ? 0 : -1;
}

/* Slot mutexes are created once and never destroyed or overwritten: the game closes a movie (skip with START)
 * from a different thread than the demux thread that may still be inside GetNextUnit/GetNextUnitData. Every entry
 * point therefore takes the slot lock and re-validates `used` under it (Close frees the tables under the same lock). */
static void mp4_init_locks(void) {
    pthread_mutex_lock(&g_mp4_lock);
    if (!g_mp4_locks_init) { for (int i = 0; i < MP4_MAX_H; i++) pthread_mutex_init(&g_mp4[i].lock, NULL); g_mp4_locks_init = 1; }
    pthread_mutex_unlock(&g_mp4_lock);
}
/* returns the slot LOCKED, or NULL if the handle is not open */
static Mp4H *mp4_lock(uint32_t handle) {
    int i = (int)handle - 1;
    if (i < 0 || i >= MP4_MAX_H) return NULL;
    if (!g_mp4_locks_init) mp4_init_locks();
    Mp4H *h = &g_mp4[i];
    pthread_mutex_lock(&h->lock);
    if (!h->used) { pthread_mutex_unlock(&h->lock); return NULL; }
    return h;
}

volatile int rt_mp4_live;   /* fb19: number of open MP4 handles (runtime/input boot-skip waits for the subtitle movie to end) */
static void mp4_OpenFile(GuestCtx *c) {
    const char *path = G2HS(ARG(0));
    MLOGI("sceMp4OpenFile(%s) alloc=%08x io=%08x buf=%08x size=%x a5=%x mode=%d", path ? path : "(null)", ARG(1), ARG(2), ARG(3), ARG(4), ARG(5), (int)ARG(6));
    MFile *f = mfile_open(path);
    if (!f) { MLOGE("sceMp4OpenFile: cannot open '%s'", path ? path : ""); RET(0); return; }
    if (!g_mp4_locks_init) mp4_init_locks();
    pthread_mutex_lock(&g_mp4_lock);
    int idx = -1;
    for (int i = 0; i < MP4_MAX_H; i++) {
        if (g_mp4[i].used || g_mp4[i].opening) continue;
        idx = i; g_mp4[i].opening = 1; break;                  /* reserved; `used` is set only once the slot is ready */
    }
    pthread_mutex_unlock(&g_mp4_lock);
    if (idx < 0) { mfile_close(f); RET(0); return; }
    Mp4H *h = &g_mp4[idx];
    pthread_mutex_lock(&h->lock);
    h->f = f; h->ntrk = 0; h->dur_ms = 0; h->cur = NULL; h->cur_size = h->cur_cap = 0; h->ever_enabled = 0; h->pending = 0; h->pend_trk = 0;
    memset(h->trk, 0, sizeof h->trk);
    if (mp4_load(h) != 0) {
        MLOGE("sceMp4OpenFile: '%s' is not a supported MP4", path);
        for (int i = 0; i < h->ntrk; i++) mp4_free_trk(&h->trk[i]);
        mfile_close(f); h->f = NULL; h->opening = 0; pthread_mutex_unlock(&h->lock); RET(0); return;
    }
    h->used = 1; h->opening = 0; rt_mp4_live++;
    pthread_mutex_unlock(&h->lock);
    for (int i = 0; i < h->ntrk; i++) { Mp4Trk *t = &h->trk[i];
        MLOGI("  stream %d: %s codec %d %ux%u ch %u rate %u samples %u ts %u edit %lld", i, t->kind ? "audio" : "video", t->codec, t->width, t->height, t->ch, t->rate, t->n, t->timescale, (long long)t->media_time); }
    RET(idx + 1);
}

static void mp4_StartFileStreaming(GuestCtx *c) {
    Mp4H *h = mp4_lock(ARG(0)); if (!h) { RET(0x80460001); return; }
    if (ARG(1)) GW32(c, ARG(1), h->ntrk);
    if (ARG(2)) GW64(c, ARG(2), h->dur_ms);
    pthread_mutex_unlock(&h->lock);
    RET(0);
}

static void mp4_GetStreamInfo(GuestCtx *c) {
    Mp4H *h = mp4_lock(ARG(0)); uint32_t idx = ARG(1), a = ARG(2);
    if (!h) { RET(0x80460001); return; }
    if (idx >= (uint32_t)h->ntrk || !a) { pthread_mutex_unlock(&h->lock); RET(0x80460001); return; }
    Mp4Trk *t = &h->trk[idx];
    memset(G2H(a), 0, 0x158);
    GW32(c, a, t->kind); GW32(c, a + 4, t->codec);
    if (t->kind == 0) {
        GW32(c, a + 8, t->width); GW32(c, a + 0xc, t->height);
        GW16(c, a + 0x10, t->profile); GW16(c, a + 0x14, t->level);
        GW8(c, a + 0x18, t->nref > 16 ? 16 : t->nref); GW8(c, a + 0x1c, t->nref > 16 ? 16 : t->nref);
        GW32(c, a + 0x30, t->fps_num); GW32(c, a + 0x34, t->fps_den);
    } else {
        GW32(c, a + 0x38, t->rate); GW16(c, a + 0x4c, t->ch);
        memcpy(G2H(a + 0x50), "und", 4);
    }
    pthread_mutex_unlock(&h->lock);
    RET(0);
}
static void mp4_EnableStream(GuestCtx *c) {
    Mp4H *h = mp4_lock(ARG(0)); uint32_t idx = ARG(1);
    if (!h) { RET(0x80460001); return; }
    if (idx >= (uint32_t)h->ntrk) { pthread_mutex_unlock(&h->lock); RET(0x80460001); return; }
    h->trk[idx].enabled = ARG(2) ? 1 : 0; if (ARG(2)) h->ever_enabled = 1;
    pthread_mutex_unlock(&h->lock);
    RET(0);
}
static void mp4_Reset(GuestCtx *c) {
    Mp4H *h = mp4_lock(ARG(0)); if (!h) { RET(0x80460001); return; }
    h->pending = 0; for (int i = 0; i < h->ntrk; i++) h->trk[i].next = 0; pthread_mutex_unlock(&h->lock);
    RET(0);
}
static int64_t mp4_pts(const Mp4Trk *t, uint32_t s, int with_cts) {
    int64_t v = t->dts[s] + (with_cts ? t->cts[s] : 0) - t->media_time;
    return t->timescale ? v * 90000 / (int64_t)t->timescale : 0;
}
static void mp4_JumpPTS(GuestCtx *c) {
    Mp4H *h = mp4_lock(ARG(0)); if (!h) { RET(0x80460001); return; }
    int64_t pts = (int64_t)ARG64(2);
    h->pending = 0;
    for (int i = 0; i < h->ntrk; i++) { Mp4Trk *t = &h->trk[i]; uint32_t s = 0, best = 0;
        for (s = 0; s < t->n; s++) { if (mp4_pts(t, s, 1) > pts) break; if (t->sync[s]) best = s; }
        t->next = t->kind == 0 ? best : (s ? s - 1 : 0); }
    pthread_mutex_unlock(&h->lock);
    RET(0);
}

static int mp4_next(GuestCtx *c, Mp4H *h, uint32_t unit) {   /* h is locked on entry and on return */
    if (!h->ever_enabled) for (int i = 0; i < h->ntrk; i++) h->trk[i].enabled = 1;   /* nothing selected: deliver everything */
    if (h->pending) { media_sleep_ms(1); }          /* repeated peek (game could not allocate the buffer yet) */
    int pick = -1; uint64_t best = ~0ull;
    for (int i = 0; i < h->ntrk; i++) { Mp4Trk *t = &h->trk[i];
        if (!t->enabled || t->next >= t->n) continue;
        if (t->off[t->next] < best) { best = t->off[t->next]; pick = i; } }
    if (pick < 0) return 1;                                       /* end of stream */
    Mp4Trk *t = &h->trk[pick]; uint32_t s = t->next;     /* peek: advanced by GetNextUnitData */
    h->pending = 1; h->pend_trk = pick;
    uint32_t sz = t->size[s];
    uint8_t *raw = (uint8_t *)malloc(sz ? sz : 1);
    if (mfile_read(h->f, t->off[s], raw, sz) != (int64_t)sz) { free(raw); h->pending = 0; return -1; }
    uint32_t outsz;
    uint32_t need = sz + (t->kind == 0 ? t->ps_len + (uint32_t)(sz / (t->nal_len > 0 ? t->nal_len : 1) * 4) + 16 : 0);
    if (need > h->cur_cap) { h->cur = (uint8_t *)realloc(h->cur, need); h->cur_cap = need; }
    if (t->kind == 0) {
        uint32_t o = 0;
        if (t->sync[s] && t->ps) { memcpy(h->cur, t->ps, t->ps_len); o = t->ps_len; }
        uint32_t p = 0;
        while (p + (uint32_t)t->nal_len <= sz) {
            uint32_t l = 0; for (int k = 0; k < t->nal_len; k++) l = (l << 8) | raw[p + k];
            p += (uint32_t)t->nal_len; if (l > sz - p) l = sz - p;
            h->cur[o++] = 0; h->cur[o++] = 0; h->cur[o++] = 0; h->cur[o++] = 1; memcpy(h->cur + o, raw + p, l); o += l; p += l;
        }
        outsz = o;
    } else { memcpy(h->cur, raw, sz); outsz = sz; }
    free(raw);
    h->cur_size = outsz;
    memset(G2H(unit), 0, 0x38);
    GW32(c, unit + 8, outsz);
    GW64(c, unit + 0x10, (uint64_t)(mp4_pts(t, s, 1) < 0 ? 0 : mp4_pts(t, s, 1)));
    GW64(c, unit + 0x18, (uint64_t)(mp4_pts(t, s, 0) < 0 ? 0 : mp4_pts(t, s, 0)));
    GW32(c, unit + 0x28, t->sync[s] ? 1 : 0); GW32(c, unit + 0x2c, (uint32_t)pick);
    return 0;
}
static void mp4_GetNextUnit(GuestCtx *c) {
    Mp4H *h = mp4_lock(ARG(0)); if (!h || !ARG(1)) { if (h) pthread_mutex_unlock(&h->lock); RET(0x80460001); return; }
    int rc = mp4_next(c, h, ARG(1));
    pthread_mutex_unlock(&h->lock);
    RET(rc);
}
static void mp4_GetNextUnitData(GuestCtx *c) {
    Mp4H *h = mp4_lock(ARG(0)); if (!h || !ARG(1)) { if (h) pthread_mutex_unlock(&h->lock); RET(0x80460001); return; }
    if (h->cur_size && h->cur) memcpy(G2H(ARG(1)), h->cur, h->cur_size);
    au_hist_add(ARG(1), h->cur_size);
    if (h->pending) { h->trk[h->pend_trk].next++; h->pending = 0; }
    pthread_mutex_unlock(&h->lock);
    RET(0);
}
static void mp4_Close(GuestCtx *c) {
    Mp4H *h = mp4_lock(ARG(0)); if (!h) { RET(0x80460001); return; }
    for (int i = 0; i < h->ntrk; i++) mp4_free_trk(&h->trk[i]);
    mfile_close(h->f); h->f = NULL; free(h->cur); h->cur = NULL; h->cur_size = h->cur_cap = 0;
    h->ntrk = 0; h->pending = 0; h->used = 0; rt_mp4_live--;
    pthread_mutex_unlock(&h->lock);
    RET(0);
}
static void mp4_ret0(GuestCtx *c) { RET(0); }
static void mp4_PTSToTime(GuestCtx *c) { RET64(ARG64(0) / 90); }          /* u64 pts (90 kHz) -> ms */
static void mp4_TimeToPTS(GuestCtx *c) { RET64(ARG64(0) * 90); }
static void mp4_unk(GuestCtx *c) { MLOGW("SceMp4 unnamed export called (r0=%08x r1=%08x r2=%08x r3=%08x)", c->r[0], c->r[1], c->r[2], c->r[3]); RET(0); }

#define MP4_EXPORTS \
    E(sceMp4OpenFile, mp4_OpenFile), E(sceMp4StartFileStreaming, mp4_StartFileStreaming), E(sceMp4GetStreamInfo, mp4_GetStreamInfo), \
    E(sceMp4EnableStream, mp4_EnableStream), E(sceMp4Reset, mp4_Reset), E(sceMp4JumpPTS, mp4_JumpPTS), \
    E(sceMp4GetNextUnit, mp4_GetNextUnit), E(sceMp4GetNextUnit2Ref, mp4_GetNextUnit), E(sceMp4GetNextUnit3Ref, mp4_GetNextUnit), \
    E(sceMp4GetNextUnitData, mp4_GetNextUnitData), E(sceMp4ReleaseBuffer, mp4_ret0), E(sceMp4CloseFile, mp4_Close), \
    E(sceMp4PTSToTime, mp4_PTSToTime), E(sceMp4TimeToPTS, mp4_TimeToPTS), \
    EN(0x94E1305D, "sceMp4_unk_94E1305D", mp4_unk), EN(0xA870587F, "sceMp4_unk_A870587F", mp4_unk), \
    EN(0xCB91CEBC, "sceMp4_unk_CB91CEBC", mp4_unk), EN(0xD2871F1C, "sceMp4_unk_D2871F1C", mp4_unk), \
    EN(0xEFE299C9, "sceMp4_unk_EFE299C9", mp4_unk),
