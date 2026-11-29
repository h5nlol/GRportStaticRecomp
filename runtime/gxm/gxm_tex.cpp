/* gxm_tex.cpp - SceGxmTexture control-word parsing and CPU-side decoding (untile/unswizzle/convert) to Vulkan formats. */
#include <unordered_map>
#include "gxm_internal.h"

/* ------------------------------------------------------------------------------------------------ */
static inline uint32_t bits(uint32_t v, int lo, int n) { return (v >> lo) & ((1u << n) - 1u); }
static inline uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
static inline uint32_t pow2_up(uint32_t v) { uint32_t p = 1; while (p < v) p <<= 1; return p; }
static inline uint32_t ilog2(uint32_t v) { uint32_t n = 0; while (v > 1) { v >>= 1; n++; } return n; }

bool tex_parse(const uint32_t cw[4], TexInfo &t) {
    memcpy(t.cw, cw, 16);
    t.type = bits(cw[1], 29, 3) << 29;
    uint32_t f0 = bits(cw[0], 31, 1);
    t.base = bits(cw[1], 24, 5) | (f0 << 5);
    t.swz = bits(cw[3], 28, 3);
    t.mips = (bits(cw[0], 17, 4) + 1) & 15; if (t.mips == 0) t.mips = 1;
    t.data = cw[2] & ~3u;
    t.palette = bits(cw[3], 0, 26) << 6;
    t.minf = bits(cw[0], 10, 2); t.magf = bits(cw[0], 12, 2); t.mipf = bits(cw[0], 9, 1);
    t.u = bits(cw[0], 6, 3); t.v = bits(cw[0], 3, 3);
    t.gamma = bits(cw[0], 27, 2);
    t.lod_bias = ((float)(int)bits(cw[0], 21, 6) - 31.0f) / 8.0f;
    t.lod_min = (float)((bits(cw[2], 0, 2) << 2) | bits(cw[3], 26, 2));
    t.cube = (t.type == GXM_TT_CUBE || t.type == GXM_TT_CUBE_ARB);
    t.stride = 0;
    if (t.type == GXM_TT_SWIZZLED || t.type == GXM_TT_CUBE) {
        t.height = 1u << bits(cw[1], 0, 4);
        t.width = 1u << bits(cw[1], 16, 4);
    } else {
        t.height = bits(cw[1], 0, 12) + 1;
        t.width = bits(cw[1], 12, 12) + 1;
    }
    if (t.type == GXM_TT_LINEAR_STRIDED) {
        uint32_t s = bits(cw[0], 9, 1) | (bits(cw[0], 10, 2) << 1) | (bits(cw[0], 17, 4) << 3) | (bits(cw[0], 21, 6) << 7) | (bits(cw[0], 1, 2) << 13);
        t.stride = (s + 1) * 4;
        t.mips = 1; t.minf = t.magf; t.mipf = 0; t.lod_bias = 0; t.lod_min = 0;
    }
    return true;
}

/* ------------------------------------------------------------------------------------------------ */
/* format info                                                                                       */
struct FmtInfo { uint32_t bpp; uint32_t bw, bh; bool compressed; bool supported; bool pvr = false; };
static FmtInfo fmt_info(uint32_t b) {
    switch (b) {
    case TBF_U8: case TBF_S8: return { 8, 1, 1, false, true };
    case TBF_U4U4U4U4: case TBF_U8U3U3U2: case TBF_U1U5U5U5: case TBF_U5U6U5: case TBF_S5S5U6: case TBF_U8U8: case TBF_S8S8:
    case TBF_U16: case TBF_S16: case TBF_F16: return { 16, 1, 1, false, true };
    case TBF_U8U8U8U8: case TBF_S8S8S8S8: case TBF_U2U10U10U10: case TBF_U16U16: case TBF_S16S16: case TBF_F16F16: case TBF_F32:
    case TBF_F32M: case TBF_X8S8S8U8: case TBF_X8U24: case TBF_U32: case TBF_S32: case TBF_SE5M9M9M9: case TBF_F11F11F10:
    case TBF_U2F10F10F10: return { 32, 1, 1, false, true };
    case TBF_F16F16F16F16: case TBF_U16U16U16U16: case TBF_S16S16S16S16: case TBF_F32F32: case TBF_U32U32: return { 64, 1, 1, false, true };
    case TBF_U8U8U8: case TBF_S8S8S8: return { 24, 1, 1, false, true };
    case TBF_PVRT2BPP: case TBF_PVRTII2BPP: return { 2, 8, 4, true, true, true };
    case TBF_PVRT4BPP: case TBF_PVRTII4BPP: return { 4, 4, 4, true, true, true };
    case TBF_UBC1: case TBF_UBC4: case TBF_SBC4: return { 4, 4, 4, true, true };
    case TBF_UBC2: case TBF_UBC3: case TBF_UBC5: case TBF_SBC5: return { 8, 4, 4, true, true };
    case TBF_P4: return { 4, 4, 4, false, true };      /* handled as nibble stream */
    case TBF_P8: return { 8, 1, 1, false, true };
    case TBF_YUV420P2: case TBF_YUV420P3: return { 12, 2, 2, false, true };
    case TBF_YUV422: return { 16, 2, 1, false, true };
    default: return { 32, 1, 1, false, false };
    }
}

/* ------------------------------------------------------------------------------------------------ */
/* layout                                                                                            */
struct Layout {
    uint32_t levels = 1, faces = 1; uint64_t face_stride = 0; std::vector<uint64_t> off;
    std::vector<uint32_t> lyw, lyh;   /* layout (padded) dims per level */
};

static uint64_t level_bytes(const FmtInfo &fi, uint32_t lw, uint32_t lh) {
    uint32_t aw = align_up(lw, fi.bw), ah = align_up(lh, fi.bh);
    if (fi.pvr) { aw = std::max(aw, 2 * fi.bw); ah = std::max(ah, 2 * fi.bh); }   /* PVRTC levels always cover at least 2x2 blocks (8x8 / 16x8 texels) */
    uint64_t blocks = ((uint64_t)aw * ah) / (fi.bw * fi.bh);
    uint64_t bb = ((uint64_t)fi.bw * fi.bh * fi.bpp) / 8;
    return blocks * bb;
}

static Layout make_layout(const TexInfo &t, const FmtInfo &fi) {
    Layout L;
    const bool swz = (t.type == GXM_TT_SWIZZLED || t.type == GXM_TT_CUBE || t.type == GXM_TT_SWIZZLED_ARB || t.type == GXM_TT_CUBE_ARB);
    uint32_t w0 = swz ? pow2_up(t.width) : t.width, h0 = swz ? pow2_up(t.height) : t.height;
    L.faces = t.cube ? 6 : 1;
    uint32_t maxlev = ilog2(std::max(t.width, t.height)) + 1;
    L.levels = swz ? std::min(t.mips, maxlev) : 1;
    uint64_t o = 0;
    for (uint32_t n = 0; n < L.levels; n++) {
        uint32_t lw = std::max(1u, w0 >> n), lh = std::max(1u, h0 >> n);
        L.lyw.push_back(lw); L.lyh.push_back(lh); L.off.push_back(o);
        o += level_bytes(fi, lw, lh);
    }
    uint64_t face = o;
    if (t.cube) {
        /* cube faces: all possible mips are laid out */
        uint64_t all = 0; uint32_t lw = w0, lh = h0;
        while (lw > 0 && lh > 0) { all += level_bytes(fi, lw, lh); lw >>= 1; lh >>= 1; }
        if (t.mips != 15) face = all;
        uint32_t fa = 4;
        if (t.mips != 15) {
            bool c1 = t.width >= 32 && t.height >= 32 && (fi.bpp <= 8 || fi.compressed);
            bool c2 = t.width >= 16 && t.height >= 16 && (fi.bpp == 16 || fi.bpp == 32);
            bool c3 = t.width >= 8 && t.height >= 8 && fi.bpp == 64;
            if (c1 || c2 || c3) fa = 2048;
        }
        face = align_up((uint32_t)face, fa);
    }
    L.face_stride = face;
    return L;
}

uint32_t tex_bytes_estimate(const TexInfo &t) {
    FmtInfo fi = fmt_info(t.base);
    if (t.type == GXM_TT_LINEAR_STRIDED) return t.stride * t.height;
    Layout L = make_layout(t, fi);
    uint64_t total = L.face_stride * L.faces;
    if (!t.cube) { total = L.off.back() + level_bytes(fi, L.lyw.back(), L.lyh.back()); }
    if (t.type == GXM_TT_LINEAR) total = level_bytes(fi, align_up(t.width, 8), t.height);
    if (t.type == GXM_TT_TILED) total = level_bytes(fi, align_up(t.width, 32), align_up(t.height, 32));
    if (total > 0x10000000ull) total = 0x10000000ull;
    return (uint32_t)total;
}

uint64_t tex_hash_guest(const TexInfo &t) {
    uint32_t n = tex_bytes_estimate(t);
    const uint8_t *p = H(t.data);
    uint64_t h = 0x9E3779B97F4A7C15ull ^ n;
    auto mix = [&](uint64_t v) { h ^= v; h *= 0xff51afd7ed558ccdull; h ^= h >> 32; };
    const uint64_t M = 0x9FB21C651E98DF25ull;
    uint64_t l[8] = { 0x243F6A8885A308D3ull, 0x13198A2E03707344ull, 0xA4093822299F31D0ull, 0x082EFA98EC4E6C89ull, 0x452821E638D01377ull, 0xBE5466CF34E90C6Cull, 0xC0AC29B7C97C50DDull, 0x3F84D5B5B5470917ull };
    auto fold = [&]() { uint64_t r = 0; for (int i = 0; i < 8; i++) r ^= l[i] * (uint64_t)(2 * i + 1); mix(r); };
    if (n <= 32768) {   /* every byte; 8 independent multiply chains */
        uint32_t i = 0;
        for (; i + 64 <= n; i += 64) { uint64_t v[8]; memcpy(v, p + i, 64); for (int k = 0; k < 8; k++) l[k] = (l[k] ^ v[k]) * M; }
        fold();
        for (; i + 8 <= n; i += 8) { uint64_t v; memcpy(&v, p + i, 8); mix(v); } for (; i < n; i++) mix(p[i]);
    } else {
        /* sample 4096 chunks of 16 bytes spread over the texture (cheap, may miss tiny partial updates) */
        const uint32_t chunks = 4096; uint64_t step = n / chunks;
        for (uint32_t c = 0; c < chunks; c += 4) {
            uint64_t v[8]; for (int k = 0; k < 4; k++) memcpy(v + 2 * k, p + (uint64_t)(c + k) * step, 16);
            for (int k = 0; k < 8; k++) l[k] = (l[k] ^ v[k]) * M;
        }
        fold();
        uint64_t v; memcpy(&v, p + n - 8, 8); mix(v);
    }
    if (t.palette && (t.base == TBF_P8 || t.base == TBF_P4)) {
        uint32_t cnt = t.base == TBF_P8 ? 256 : 16; const uint8_t *pp = H(t.palette);
        for (uint32_t i = 0; i < cnt; i++) { uint32_t v; memcpy(&v, pp + i * 4, 4); mix(v); }
    }
    return h;
}

/* ------------------------------------------------------------------------------------------------ */
/* de-swizzling                                                                                      */
static inline uint32_t compact1(uint32_t x) {
    x &= 0x55555555; x = (x ^ (x >> 1)) & 0x33333333; x = (x ^ (x >> 2)) & 0x0f0f0f0f; x = (x ^ (x >> 4)) & 0x00ff00ff; x = (x ^ (x >> 8)) & 0x0000ffff; return x;
}
/* Morton (Z-order) -> raster. W,H powers of two. unit = bytes per element. y takes the even bits, x the odd bits. */
static void unswizzle(uint8_t *dst, const uint8_t *src, uint32_t W, uint32_t H, uint32_t unit) {
    uint32_t mn = std::min(W, H), k = ilog2(mn);
    uint64_t total = (uint64_t)W * H;
    for (uint64_t i = 0; i < total; i++) {
        uint32_t x = compact1((uint32_t)(i >> 1)) & (mn - 1), y = compact1((uint32_t)i) & (mn - 1);
        uint32_t up = (uint32_t)(i >> (2 * k)) << k;
        if (W >= H) x |= up; else y |= up;
        memcpy(dst + ((uint64_t)y * W + x) * unit, src + i * unit, unit);
    }
}
static void untile32(uint8_t *dst, const uint8_t *src, uint32_t W, uint32_t H, uint32_t unit) {   /* W,H multiples of 32 */
    uint32_t tw = W >> 5;
    for (uint32_t y = 0; y < H; y++)
        for (uint32_t x = 0; x < W; x++) {
            uint32_t in_tile = (x & 31) | ((y & 31) << 5), tile = (x >> 5) + tw * (y >> 5);
            memcpy(dst + ((uint64_t)y * W + x) * unit, src + (((uint64_t)tile << 10) | in_tile) * unit, unit);
        }
}

/* ------------------------------------------------------------------------------------------------ */
/* component mappings                                                                                */
#define CS(x) VK_COMPONENT_SWIZZLE_##x
static VkComponentMapping CM(VkComponentSwizzle r, VkComponentSwizzle g, VkComponentSwizzle b, VkComponentSwizzle a) { return { r, g, b, a }; }

/* fields[i] = what vk channel i (r,g,b,a) of the stored texel holds: 'R','G','B','A' or 'x' (nothing) */
static VkComponentMapping map_from_fields(const char f[4]) {
    VkComponentSwizzle sw[4] = { CS(R), CS(G), CS(B), CS(A) };
    VkComponentSwizzle out[4];
    const char names[4] = { 'R', 'G', 'B', 'A' };
    for (int l = 0; l < 4; l++) {
        out[l] = (l == 3) ? CS(ONE) : CS(ZERO);
        for (int i = 0; i < 4; i++) if (f[i] == names[l]) out[l] = sw[i];
    }
    return CM(out[0], out[1], out[2], out[3]);
}
static VkComponentMapping map4(uint32_t swz) {   /* swizzle4 modes, name is MSB-first */
    static const char *names[8] = { "ABGR", "ARGB", "RGBA", "BGRA", "1BGR", "1RGB", "RGB1", "BGR1" };
    const char *n = names[swz & 7]; char f[4] = { n[3], n[2], n[1], n[0] };
    for (int i = 0; i < 4; i++) if (f[i] == '1' || f[i] == '0') f[i] = 'x';
    return map_from_fields(f);
}
static VkComponentMapping map3(uint32_t swz) {   /* BGR / RGB, MSB-first */
    const char *n = (swz & 1) ? "RGB" : "BGR"; char f[4] = { n[2], n[1], n[0], 'x' };
    return map_from_fields(f);
}
static VkComponentMapping map2(uint32_t swz) {
    switch (swz) {
    case 0: return CM(CS(R), CS(G), CS(ZERO), CS(ONE));
    case 1: return CM(CS(R), CS(G), CS(ZERO), CS(ZERO));
    case 2: return CM(CS(R), CS(R), CS(R), CS(G));
    case 3: return CM(CS(G), CS(G), CS(G), CS(R));
    case 4: return CM(CS(R), CS(G), CS(R), CS(G));
    default: return CM(CS(G), CS(R), CS(ZERO), CS(ZERO));
    }
}
VkComponentMapping tex_map1(uint32_t swz);
static VkComponentMapping map1(uint32_t swz) {
    switch (swz) {
    case 0: return CM(CS(R), CS(ZERO), CS(ZERO), CS(ONE));
    case 1: return CM(CS(R), CS(ZERO), CS(ZERO), CS(ZERO));
    case 2: return CM(CS(R), CS(ONE), CS(ONE), CS(ONE));
    case 3: return CM(CS(R), CS(R), CS(R), CS(R));
    case 4: return CM(CS(R), CS(R), CS(R), CS(ZERO));
    case 5: return CM(CS(R), CS(R), CS(R), CS(ONE));
    case 6: return CM(CS(ZERO), CS(ZERO), CS(ZERO), CS(R));
    default: return CM(CS(ONE), CS(ONE), CS(ONE), CS(R));
    }
}

/* channel names MSB-first for packed 16-bit/8-bit formats -> logical RGBA8 */
static const char *swz4_name(uint32_t s) { static const char *n[8] = { "ABGR", "ARGB", "RGBA", "BGRA", "1BGR", "1RGB", "RGB1", "BGR1" }; return n[s & 7]; }

/* ------------------------------------------------------------------------------------------------ */
/* BCn decoders                                                                                      */
static void rgb565(uint16_t c, uint8_t *o) {
    o[0] = (uint8_t)(((c >> 11) & 31) * 255 / 31); o[1] = (uint8_t)(((c >> 5) & 63) * 255 / 63); o[2] = (uint8_t)((c & 31) * 255 / 31);
}
static void bc1_block(const uint8_t *s, uint8_t px[16][4], bool allow_alpha) {
    uint16_t c0, c1; memcpy(&c0, s, 2); memcpy(&c1, s + 2, 2);
    uint8_t pal[4][4]; rgb565(c0, pal[0]); rgb565(c1, pal[1]); pal[0][3] = pal[1][3] = 255; pal[2][3] = 255; pal[3][3] = 255;
    if (c0 > c1 || !allow_alpha) {
        for (int k = 0; k < 3; k++) { pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k]) / 3); pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k]) / 3); }
    } else {
        for (int k = 0; k < 3; k++) { pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2); pal[3][k] = 0; }
        pal[3][3] = 0;
    }
    uint32_t idx; memcpy(&idx, s + 4, 4);
    for (int i = 0; i < 16; i++) memcpy(px[i], pal[(idx >> (2 * i)) & 3], 4);
}
static void bc_alpha8(const uint8_t *s, uint8_t out[16]) {   /* BC3 alpha / BC4 */
    uint8_t a0 = s[0], a1 = s[1], pal[8]; pal[0] = a0; pal[1] = a1;
    if (a0 > a1) for (int i = 1; i < 7; i++) pal[1 + i] = (uint8_t)(((7 - i) * a0 + i * a1) / 7);
    else { for (int i = 1; i < 5; i++) pal[1 + i] = (uint8_t)(((5 - i) * a0 + i * a1) / 5); pal[6] = 0; pal[7] = 255; }
    uint64_t bitsv = 0; for (int i = 0; i < 6; i++) bitsv |= (uint64_t)s[2 + i] << (8 * i);
    for (int i = 0; i < 16; i++) out[i] = pal[(bitsv >> (3 * i)) & 7];
}
/* src: blocks in raster order (bw x bh blocks), dst: RGBA8 / R8 / RG8 (pitch = bw*4 texels) */
static void bcn_decode(uint32_t fmt, const uint8_t *src, uint32_t bw, uint32_t bh, uint8_t *dst, uint32_t pitch_px, uint32_t chans) {
    for (uint32_t by = 0; by < bh; by++)
        for (uint32_t bx = 0; bx < bw; bx++) {
            uint8_t px[16][4]; uint8_t a[16], a2[16];
            const uint8_t *s = src + ((uint64_t)by * bw + bx) * ((fmt == TBF_UBC1 || fmt == TBF_UBC4 || fmt == TBF_SBC4) ? 8 : 16);
            if (fmt == TBF_UBC1) bc1_block(s, px, true);
            else if (fmt == TBF_UBC2) {
                bc1_block(s + 8, px, false);
                for (int i = 0; i < 16; i++) { uint8_t n = (s[i / 2] >> ((i & 1) * 4)) & 15; px[i][3] = (uint8_t)(n * 17); }
            } else if (fmt == TBF_UBC3) { bc1_block(s + 8, px, false); bc_alpha8(s, a); for (int i = 0; i < 16; i++) px[i][3] = a[i]; }
            else if (fmt == TBF_UBC4 || fmt == TBF_SBC4) { bc_alpha8(s, a); }
            else { bc_alpha8(s, a); bc_alpha8(s + 8, a2); }
            for (int i = 0; i < 16; i++) {
                uint32_t x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                uint8_t *o = dst + ((uint64_t)y * pitch_px + x) * chans;
                if (chans == 4) memcpy(o, px[i], 4);
                else if (chans == 1) o[0] = a[i];
                else { o[0] = a[i]; o[1] = a2[i]; }
            }
        }
}

/* ------------------------------------------------------------------------------------------------ */
static uint16_t f10_to_f16(uint16_t f) { return (uint16_t)((((f >> 5) & 31) << 10) | ((f & 31) << 5)); }

bool tex_decode(const TexInfo &t, TexImage &out, bool srgb_ok) {
    FmtInfo fi = fmt_info(t.base);
    if (!fi.supported) { GXM_LOGW("texture base format 0x%x unsupported", t.base); return false; }
    if (t.width == 0 || t.height == 0 || t.width > 8192 || t.height > 8192) return false;
    { static std::unordered_map<uint32_t, int> seen; int &n = seen[t.base]; if (n++ < 3 || (n & (n - 1)) == 0 /* 4,8,16.. */) GXM_LOGI("texture decode: base fmt 0x%x type 0x%x %ux%u swz %u gamma %u mips %u (count %d)", t.base, t.type, t.width, t.height, t.swz, t.gamma, t.mips, n); }
    const uint8_t *mem = H(t.data);
    Layout L = make_layout(t, fi);
    const bool swz = (t.type == GXM_TT_SWIZZLED || t.type == GXM_TT_CUBE || t.type == GXM_TT_SWIZZLED_ARB || t.type == GXM_TT_CUBE_ARB);
    const uint32_t b = t.base;

    /* ---- decide output format ---- */
    VkFormat vf = VK_FORMAT_UNDEFINED; VkComponentMapping map = CM(CS(R), CS(G), CS(B), CS(A)); uint32_t obpp = 0;   /* output bytes per texel */
    enum Conv { C_COPY, C_RGBA8_FROM_16, C_RGB24, C_PAL, C_BC, C_PVR, C_X8U24, C_F32M, C_YUV420, C_YUV422, C_U2F10 } conv = C_COPY;
    bool lin_ok = true;
    switch (b) {
    case TBF_U8: vf = VK_FORMAT_R8_UNORM; map = map1(t.swz); obpp = 1; break;
    case TBF_S8: vf = VK_FORMAT_R8_SNORM; map = map1(t.swz); obpp = 1; break;
    case TBF_U8U8: vf = VK_FORMAT_R8G8_UNORM; map = map2(t.swz); obpp = 2; break;
    case TBF_S8S8: vf = VK_FORMAT_R8G8_SNORM; map = map2(t.swz); obpp = 2; break;
    case TBF_U16: vf = VK_FORMAT_R16_UNORM; map = map1(t.swz); obpp = 2; break;
    case TBF_S16: vf = VK_FORMAT_R16_SNORM; map = map1(t.swz); obpp = 2; break;
    case TBF_F16: vf = VK_FORMAT_R16_SFLOAT; map = map1(t.swz); obpp = 2; break;
    case TBF_U16U16: vf = VK_FORMAT_R16G16_UNORM; map = map2(t.swz); obpp = 4; break;
    case TBF_S16S16: vf = VK_FORMAT_R16G16_SNORM; map = map2(t.swz); obpp = 4; break;
    case TBF_F16F16: vf = VK_FORMAT_R16G16_SFLOAT; map = map2(t.swz); obpp = 4; break;
    case TBF_F32: vf = VK_FORMAT_R32_SFLOAT; map = map1(t.swz); obpp = 4; lin_ok = false; break;
    case TBF_F32F32: vf = VK_FORMAT_R32G32_SFLOAT; map = map2(t.swz); obpp = 8; lin_ok = false; break;
    case TBF_U8U8U8U8: vf = VK_FORMAT_R8G8B8A8_UNORM; map = map4(t.swz); obpp = 4; break;
    case TBF_S8S8S8S8: vf = VK_FORMAT_R8G8B8A8_SNORM; map = map4(t.swz); obpp = 4; break;
    case TBF_U16U16U16U16: vf = VK_FORMAT_R16G16B16A16_UNORM; map = map4(t.swz); obpp = 8; break;
    case TBF_S16S16S16S16: vf = VK_FORMAT_R16G16B16A16_SNORM; map = map4(t.swz); obpp = 8; break;
    case TBF_F16F16F16F16: vf = VK_FORMAT_R16G16B16A16_SFLOAT; map = map4(t.swz); obpp = 8; break;
    case TBF_U2U10U10U10: vf = VK_FORMAT_A2B10G10R10_UNORM_PACK32; map = map4(t.swz); obpp = 4; break;
    case TBF_F11F11F10: vf = VK_FORMAT_B10G11R11_UFLOAT_PACK32; map = map3(t.swz); obpp = 4; break;
    case TBF_SE5M9M9M9: vf = VK_FORMAT_E5B9G9R9_UFLOAT_PACK32; map = map3(t.swz); obpp = 4; break;
    case TBF_U4U4U4U4: case TBF_U1U5U5U5: case TBF_U5U6U5: case TBF_U8U3U3U2: case TBF_S5S5U6:
        vf = VK_FORMAT_R8G8B8A8_UNORM; obpp = 4; conv = C_RGBA8_FROM_16; break;
    case TBF_U8U8U8: case TBF_S8S8S8: vf = VK_FORMAT_R8G8B8A8_UNORM; obpp = 4; conv = C_RGB24; break;
    case TBF_P8: case TBF_P4: vf = VK_FORMAT_R8G8B8A8_UNORM; map = map4(t.swz); obpp = 4; conv = C_PAL; break;
    case TBF_UBC1: case TBF_UBC2: case TBF_UBC3: vf = VK_FORMAT_R8G8B8A8_UNORM; map = map4(t.swz); obpp = 4; conv = C_BC; break;
    case TBF_UBC4: case TBF_SBC4: vf = VK_FORMAT_R8_UNORM; map = map1(t.swz); obpp = 1; conv = C_BC; break;
    case TBF_UBC5: case TBF_SBC5: vf = VK_FORMAT_R8G8_UNORM; map = map2(t.swz); obpp = 2; conv = C_BC; break;
    case TBF_PVRT2BPP: case TBF_PVRT4BPP: case TBF_PVRTII2BPP: case TBF_PVRTII4BPP:
        vf = VK_FORMAT_R8G8B8A8_UNORM; map = map4(t.swz); obpp = 4; conv = C_PVR; break;
    case TBF_X8U24: vf = VK_FORMAT_R32_SFLOAT; obpp = 4; conv = C_X8U24; lin_ok = false; break;
    case TBF_F32M: vf = VK_FORMAT_R32_SFLOAT; map = map1(t.swz); obpp = 4; conv = C_F32M; lin_ok = false; break;
    case TBF_YUV420P2: case TBF_YUV420P3: vf = VK_FORMAT_R8G8B8A8_UNORM; obpp = 4; conv = C_YUV420; break;
    case TBF_YUV422: vf = VK_FORMAT_R8G8B8A8_UNORM; obpp = 4; conv = C_YUV422; break;
    case TBF_U2F10F10F10: vf = VK_FORMAT_R16G16B16A16_SFLOAT; obpp = 8; conv = C_U2F10; break;
    default: GXM_LOGW("texture format 0x%x not handled", b); return false;
    }
    if (conv == C_RGBA8_FROM_16 || conv == C_RGB24) map = CM(CS(R), CS(G), CS(B), CS(A));
    out.srgb = false;
    if (t.gamma && vf == VK_FORMAT_R8G8B8A8_UNORM && srgb_ok) { vf = VK_FORMAT_R8G8B8A8_SRGB; out.srgb = true; }
    out.fmt = vf; out.map = map; out.w = t.width; out.h = t.height; out.levels = L.levels; out.layers = L.faces; out.linear_ok = lin_ok;
    out.offs.assign((size_t)L.levels * L.faces, 0); out.lw.clear(); out.lh.clear();
    uint64_t total = 0;
    for (uint32_t n = 0; n < L.levels; n++) {
        uint32_t lw = std::max(1u, t.width >> n), lh = std::max(1u, t.height >> n);
        out.lw.push_back(lw); out.lh.push_back(lh);
    }
    for (uint32_t f = 0; f < L.faces; f++)
        for (uint32_t n = 0; n < L.levels; n++) { out.offs[f * L.levels + n] = total; total += (uint64_t)out.lw[n] * out.lh[n] * obpp; total = (total + 15) & ~15ull; }
    out.bytes.assign((size_t)total, 0);

    std::vector<uint8_t> rawbuf, tmp;
    for (uint32_t f = 0; f < L.faces; f++)
        for (uint32_t n = 0; n < L.levels; n++) {
            const uint32_t lw = out.lw[n], lh = out.lh[n];
            uint8_t *dst = out.bytes.data() + out.offs[f * L.levels + n];
            uint32_t pw, ph;                     /* padded layout dims for this level (texels) */
            const uint8_t *src;
            uint64_t src_off = (uint64_t)f * L.face_stride + L.off[n];
            src = mem + src_off;
            uint32_t pitch_texels;               /* row pitch of 'lin' in texels (or blocks for compressed) */
            const uint8_t *lin;                  /* linear raster data after unswizzle */
            uint32_t ub = fi.bpp >= 8 ? fi.bpp / 8 : 1;   /* bytes per unit (texel or block) */
            if (fi.compressed) ub = (uint32_t)(((uint64_t)fi.bw * fi.bh * fi.bpp) / 8);
            if (b == TBF_YUV420P2 || b == TBF_YUV420P3 || b == TBF_YUV422) ub = 1;
            uint32_t uw, uh;                     /* units across / down in the layout */
            if (conv == C_PVR) {                 /* PVRTC blocks are stored in the format's own twiddled order: the decoder wants the raw stream */
                lin = src; pitch_texels = 0; pw = lw; ph = lh;
            } else if (swz) {
                pw = L.lyw[n]; ph = L.lyh[n];
                if (fi.compressed) { uw = std::max(1u, align_up(pw, fi.bw) / fi.bw); uh = std::max(1u, align_up(ph, fi.bh) / fi.bh); }
                else { uw = pw; uh = ph; }
                if (b == TBF_P4) {   /* expand nibbles to bytes first */
                    tmp.resize((size_t)uw * uh); for (size_t i = 0; i < (size_t)uw * uh; i++) tmp[i] = (src[i >> 1] >> ((i & 1) * 4)) & 15;
                    src = tmp.data(); ub = 1;
                }
                rawbuf.resize((size_t)uw * uh * ub);
                if ((uw & (uw - 1)) || (uh & (uh - 1))) { memset(rawbuf.data(), 0, rawbuf.size()); }
                else unswizzle(rawbuf.data(), src, uw, uh, ub);
                lin = rawbuf.data(); pitch_texels = uw;
            } else if (t.type == GXM_TT_TILED) {
                uw = align_up(t.width, 32); uh = align_up(t.height, 32); ph = uh; pw = uw;
                if (b == TBF_P4) { tmp.resize((size_t)uw * uh); for (size_t i = 0; i < (size_t)uw * uh; i++) tmp[i] = (src[i >> 1] >> ((i & 1) * 4)) & 15; src = tmp.data(); ub = 1; }
                if (fi.compressed) { /* not valid for tiled; best effort: treat as linear */ lin = src; pitch_texels = align_up(t.width, fi.bw) / fi.bw; }
                else { rawbuf.resize((size_t)uw * uh * ub); untile32(rawbuf.data(), src, uw, uh, ub); lin = rawbuf.data(); pitch_texels = uw; }
            } else {   /* linear / strided */
                uint32_t pitch_b;
                if (t.type == GXM_TT_LINEAR_STRIDED) pitch_b = t.stride; else pitch_b = align_up(t.width, 8) * (fi.bpp >= 8 ? fi.bpp / 8 : 1);
                if (fi.compressed) { pitch_texels = align_up(t.width, fi.bw) / fi.bw; lin = src; }
                else if (b == TBF_P4) { pitch_texels = align_up(t.width, 8); tmp.resize((size_t)pitch_texels * t.height); for (size_t i = 0; i < tmp.size(); i++) tmp[i] = (src[i >> 1] >> ((i & 1) * 4)) & 15; lin = tmp.data(); ub = 1; }
                else if (b == TBF_YUV420P2 || b == TBF_YUV420P3 || b == TBF_YUV422) { lin = src; pitch_texels = (t.type == GXM_TT_LINEAR_STRIDED) ? t.stride : align_up(t.width, 8); }
                else { pitch_texels = pitch_b / ub; lin = src; }
                pw = t.width; ph = t.height;
            }
            /* ---- convert lin -> dst (lw x lh texels) ---- */
            switch (conv) {
            case C_COPY:
                for (uint32_t y = 0; y < lh; y++) memcpy(dst + (uint64_t)y * lw * obpp, lin + (uint64_t)y * pitch_texels * ub, (size_t)lw * obpp);
                break;
            case C_RGBA8_FROM_16: {
                const char *nm = swz4_name(t.swz);
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < lw; x++) {
                        uint32_t v = 0; const uint8_t *s = lin + ((uint64_t)y * pitch_texels + x) * ub;
                        uint8_t o[4] = { 0, 0, 0, 255 }; auto setc = [&](char ch, uint32_t val8) { if (ch == 'R') o[0] = (uint8_t)val8; else if (ch == 'G') o[1] = (uint8_t)val8; else if (ch == 'B') o[2] = (uint8_t)val8; else if (ch == 'A') o[3] = (uint8_t)val8; };
                        if (b == TBF_U5U6U5) { uint16_t w; memcpy(&w, s, 2); const char *n3 = (t.swz & 1) ? "RGB" : "BGR"; setc(n3[0], (uint32_t)(((w >> 11) & 31) * 255 / 31)); setc(n3[1], (uint32_t)(((w >> 5) & 63) * 255 / 63)); setc(n3[2], (uint32_t)((w & 31) * 255 / 31)); }
                        else if (b == TBF_U4U4U4U4) { uint16_t w; memcpy(&w, s, 2); for (int i = 0; i < 4; i++) setc(nm[i], (uint32_t)(((w >> (12 - 4 * i)) & 15) * 17)); }
                        else if (b == TBF_U1U5U5U5) {
                            uint16_t w; memcpy(&w, s, 2);
                            /* field order from the name, MSB first; the 1-bit field is whichever of A/1 appears */
                            int shift = 16;
                            for (int i = 0; i < 4; i++) {
                                char ch = nm[i]; bool one = (ch == 'A' || ch == '1');
                                int wbits = one ? 1 : 5; shift -= wbits; uint32_t fv = (w >> shift) & ((1u << wbits) - 1);
                                if (ch == '1') continue;
                                setc(ch, one ? (fv ? 255u : 0u) : (uint32_t)(fv * 255 / 31));
                            }
                        } else if (b == TBF_U8U3U3U2) { uint16_t w; memcpy(&w, s, 2); uint32_t a = (w >> 8) & 255, r = (w >> 5) & 7, g = (w >> 2) & 7, bl = w & 3; o[0] = (uint8_t)(r * 255 / 7); o[1] = (uint8_t)(g * 255 / 7); o[2] = (uint8_t)(bl * 85); o[3] = (uint8_t)a; }
                        else { uint16_t w; memcpy(&w, s, 2); v = w; o[0] = (uint8_t)((v >> 11) * 255 / 31); o[1] = (uint8_t)(((v >> 5) & 63) * 255 / 63); o[2] = (uint8_t)((v & 31) * 255 / 31); }
                        memcpy(dst + ((uint64_t)y * lw + x) * 4, o, 4);
                    }
                break; }
            case C_RGB24: {
                bool swap = (t.swz & 1) != 0;
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < lw; x++) {
                        const uint8_t *s = lin + ((uint64_t)y * pitch_texels + x) * 3; uint8_t *o = dst + ((uint64_t)y * lw + x) * 4;
                        if (swap) { o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; } else { o[0] = s[0]; o[1] = s[1]; o[2] = s[2]; }
                        o[3] = 255;
                    }
                break; }
            case C_PAL: {
                const uint8_t *pal = H(t.palette);
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < lw; x++) {
                        uint32_t idx = lin[(uint64_t)y * pitch_texels + x]; memcpy(dst + ((uint64_t)y * lw + x) * 4, pal + idx * 4, 4);
                    }
                break; }
            case C_BC: {
                uint32_t ubw = std::max(1u, align_up(lw, 4) / 4), ubh = std::max(1u, align_up(lh, 4) / 4);
                uint32_t padw = ubw * 4, padh = ubh * 4;
                std::vector<uint8_t> full((size_t)padw * padh * obpp);
                bcn_decode(b, lin, ubw, ubh, full.data(), padw, obpp);
                (void)pitch_texels;
                for (uint32_t y = 0; y < lh; y++) memcpy(dst + (uint64_t)y * lw * obpp, full.data() + (uint64_t)y * padw * obpp, (size_t)lw * obpp);
                break; }
            case C_PVR: {
                bool two = (b == TBF_PVRT2BPP || b == TBF_PVRTII2BPP);
                std::vector<uint8_t> full((size_t)std::max(lw, 16u) * std::max(lh, 16u) * 4);
                gxm_pvrtc_decode2(lin, (int)lw, (int)lh, two ? 1 : 0, (b == TBF_PVRTII2BPP || b == TBF_PVRTII4BPP) ? 1 : 0, full.data());
                memcpy(dst, full.data(), (size_t)lw * lh * 4);
                break; }
            case C_X8U24: {
                int sh = (t.swz == 1) ? 8 : 0;
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < lw; x++) {
                        uint32_t v; memcpy(&v, lin + ((uint64_t)y * pitch_texels + x) * 4, 4);
                        float d = (float)((v >> sh) & 0xFFFFFF) / 16777215.0f; memcpy(dst + ((uint64_t)y * lw + x) * 4, &d, 4);
                    }
                break; }
            case C_F32M:
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < lw; x++) {
                        uint32_t v; memcpy(&v, lin + ((uint64_t)y * pitch_texels + x) * 4, 4); v &= 0x7FFFFFFFu; memcpy(dst + ((uint64_t)y * lw + x) * 4, &v, 4);
                    }
                break;
            case C_YUV420: {   /* linear only: Y plane, then U,V (P3) or interleaved UV (P2); BT.601 limited range */
                uint32_t pitch = pitch_texels, ph2 = t.height;
                const uint8_t *Y = lin, *U = lin + (uint64_t)pitch * ph2, *V = U + (uint64_t)(pitch / 2) * (ph2 / 2);
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < lw; x++) {
                        int yy = Y[(uint64_t)y * pitch + x], uu, vv;
                        if (b == TBF_YUV420P3) { uu = U[(uint64_t)(y / 2) * (pitch / 2) + x / 2]; vv = V[(uint64_t)(y / 2) * (pitch / 2) + x / 2]; }
                        else { uu = U[(uint64_t)(y / 2) * pitch + (x / 2) * 2]; vv = U[(uint64_t)(y / 2) * pitch + (x / 2) * 2 + 1]; }
                        float c = (yy - 16) * 1.164f, d = (float)uu - 128, e = (float)vv - 128;
                        float r = c + 1.596f * e, g = c - 0.392f * d - 0.813f * e, bl = c + 2.017f * d;
                        uint8_t *o = dst + ((uint64_t)y * lw + x) * 4;
                        o[0] = (uint8_t)std::min(255.f, std::max(0.f, r)); o[1] = (uint8_t)std::min(255.f, std::max(0.f, g)); o[2] = (uint8_t)std::min(255.f, std::max(0.f, bl)); o[3] = 255;
                    }
                break; }
            case C_YUV422: {   /* packed YUYV (pairs share chroma) */
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < lw; x++) {
                        const uint8_t *s = lin + (uint64_t)y * pitch_texels + (x & ~1u) * 2;
                        int yy = s[(x & 1) * 2], uu = s[1], vv = s[3];
                        float c = (yy - 16) * 1.164f, d = (float)uu - 128, e = (float)vv - 128;
                        uint8_t *o = dst + ((uint64_t)y * lw + x) * 4;
                        o[0] = (uint8_t)std::min(255.f, std::max(0.f, c + 1.596f * e)); o[1] = (uint8_t)std::min(255.f, std::max(0.f, c - 0.392f * d - 0.813f * e));
                        o[2] = (uint8_t)std::min(255.f, std::max(0.f, c + 2.017f * d)); o[3] = 255;
                    }
                break; }
            case C_U2F10: {
                bool upper = (t.swz == 0 || t.swz == 1 || t.swz == 4 || t.swz == 5);
                static const uint16_t u2[4] = { 0, 0x3555, 0x3955, 0x3c00 };
                for (uint32_t y = 0; y < lh; y++)
                    for (uint32_t x = 0; x < lw; x++) {
                        uint32_t v; memcpy(&v, lin + ((uint64_t)y * pitch_texels + x) * 4, 4); uint16_t o[4]; int di;
                        if (upper) { o[3] = u2[v >> 30]; di = 0; } else { o[0] = u2[v & 3]; di = 1; v >>= 2; }
                        for (int i = 0; i < 3; i++) { o[di++] = f10_to_f16((uint16_t)(v & 1023)); v >>= 10; }
                        memcpy(dst + ((uint64_t)y * lw + x) * 8, o, 8);
                    }
                break; }
            }
            (void)ph; (void)pw;
        }
    return true;
}

VkComponentMapping tex_map1(uint32_t swz) { return map1(swz); }
