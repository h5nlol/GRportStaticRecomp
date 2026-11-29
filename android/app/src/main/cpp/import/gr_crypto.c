/* Own implementation of the primitives declared in gr_crypto.h (table AES, SHA-1/256, HMAC, inflate).
 * Written from the public specifications (FIPS-197, FIPS 180-4, RFC 2104, RFC 1950/1951). */
#include "gr_crypto.h"
#include <string.h>

/* ---------------------------------------------------------------- AES */
static uint8_t g_sbox[256], g_isbox[256];
static uint32_t g_te[4][256], g_td[4][256];
static int g_tables_ready;

static uint32_t ror32(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
static uint8_t xt(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80) ? 0x1B : 0)); }
static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t r = 0;
    while (b) { if (b & 1) r ^= a; a = xt(a); b >>= 1; }
    return r;
}

static void tables_init(void) {
    if (g_tables_ready) return;
    uint8_t p = 1, q = 1;
    do {
        p = (uint8_t)(p ^ (p << 1) ^ ((p & 0x80) ? 0x1B : 0));
        q ^= (uint8_t)(q << 1); q ^= (uint8_t)(q << 2); q ^= (uint8_t)(q << 4);
        if (q & 0x80) q ^= 0x09;
        uint8_t x = (uint8_t)(q ^ ((q << 1) | (q >> 7)) ^ ((q << 2) | (q >> 6)) ^ ((q << 3) | (q >> 5)) ^ ((q << 4) | (q >> 4)));
        g_sbox[p] = (uint8_t)(x ^ 0x63);
    } while (p != 1);
    g_sbox[0] = 0x63;
    for (int i = 0; i < 256; i++) g_isbox[g_sbox[i]] = (uint8_t)i;
    for (int i = 0; i < 256; i++) {
        uint8_t s = g_sbox[i];
        uint32_t t = ((uint32_t)xt(s) << 24) | ((uint32_t)s << 16) | ((uint32_t)s << 8) | (uint32_t)(xt(s) ^ s);
        g_te[0][i] = t; g_te[1][i] = ror32(t, 8); g_te[2][i] = ror32(t, 16); g_te[3][i] = ror32(t, 24);
        uint8_t si = g_isbox[i];
        uint32_t d = ((uint32_t)gmul(si, 14) << 24) | ((uint32_t)gmul(si, 9) << 16) | ((uint32_t)gmul(si, 13) << 8) | (uint32_t)gmul(si, 11);
        g_td[0][i] = d; g_td[1][i] = ror32(d, 8); g_td[2][i] = ror32(d, 16); g_td[3][i] = ror32(d, 24);
    }
    g_tables_ready = 1;
}

static uint32_t rd32be(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void wr32be(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static uint32_t subword(uint32_t w) {
    return ((uint32_t)g_sbox[w >> 24] << 24) | ((uint32_t)g_sbox[(w >> 16) & 255] << 16) | ((uint32_t)g_sbox[(w >> 8) & 255] << 8) | g_sbox[w & 255];
}

void gr_aes_init(GrAes *a, const uint8_t *key, int key_bytes) {
    tables_init();
    int nk = key_bytes / 4;
    a->rounds = nk + 6;
    int total = 4 * (a->rounds + 1);
    for (int i = 0; i < nk; i++) a->ek[i] = rd32be(key + 4 * i);
    uint8_t rcon = 1;
    for (int i = nk; i < total; i++) {
        uint32_t t = a->ek[i - 1];
        if (i % nk == 0) {
            t = subword((t << 8) | (t >> 24)) ^ ((uint32_t)rcon << 24);
            rcon = xt(rcon);
        } else if (nk > 6 && i % nk == 4) {
            t = subword(t);
        }
        a->ek[i] = a->ek[i - nk] ^ t;
    }
    for (int r = 0; r <= a->rounds; r++) {
        for (int j = 0; j < 4; j++) {
            uint32_t w = a->ek[(a->rounds - r) * 4 + j];
            if (r > 0 && r < a->rounds)
                w = g_td[0][g_sbox[w >> 24]] ^ g_td[1][g_sbox[(w >> 16) & 255]] ^ g_td[2][g_sbox[(w >> 8) & 255]] ^ g_td[3][g_sbox[w & 255]];
            a->dk[r * 4 + j] = w;
        }
    }
}

void gr_aes_encrypt_block(const GrAes *a, const uint8_t in[16], uint8_t out[16]) {
    const uint32_t *rk = a->ek;
    uint32_t s0 = rd32be(in) ^ rk[0], s1 = rd32be(in + 4) ^ rk[1], s2 = rd32be(in + 8) ^ rk[2], s3 = rd32be(in + 12) ^ rk[3];
    uint32_t t0, t1, t2, t3;
    rk += 4;
    for (int r = 1; r < a->rounds; r++, rk += 4) {
        t0 = g_te[0][s0 >> 24] ^ g_te[1][(s1 >> 16) & 255] ^ g_te[2][(s2 >> 8) & 255] ^ g_te[3][s3 & 255] ^ rk[0];
        t1 = g_te[0][s1 >> 24] ^ g_te[1][(s2 >> 16) & 255] ^ g_te[2][(s3 >> 8) & 255] ^ g_te[3][s0 & 255] ^ rk[1];
        t2 = g_te[0][s2 >> 24] ^ g_te[1][(s3 >> 16) & 255] ^ g_te[2][(s0 >> 8) & 255] ^ g_te[3][s1 & 255] ^ rk[2];
        t3 = g_te[0][s3 >> 24] ^ g_te[1][(s0 >> 16) & 255] ^ g_te[2][(s1 >> 8) & 255] ^ g_te[3][s2 & 255] ^ rk[3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
#define FE(a_, b_, c_, d_, k_) ((((uint32_t)g_sbox[(a_) >> 24] << 24) | ((uint32_t)g_sbox[((b_) >> 16) & 255] << 16) | ((uint32_t)g_sbox[((c_) >> 8) & 255] << 8) | g_sbox[(d_) & 255]) ^ (k_))
    wr32be(out, FE(s0, s1, s2, s3, rk[0]));
    wr32be(out + 4, FE(s1, s2, s3, s0, rk[1]));
    wr32be(out + 8, FE(s2, s3, s0, s1, rk[2]));
    wr32be(out + 12, FE(s3, s0, s1, s2, rk[3]));
#undef FE
}

void gr_aes_decrypt_block(const GrAes *a, const uint8_t in[16], uint8_t out[16]) {
    const uint32_t *rk = a->dk;
    uint32_t s0 = rd32be(in) ^ rk[0], s1 = rd32be(in + 4) ^ rk[1], s2 = rd32be(in + 8) ^ rk[2], s3 = rd32be(in + 12) ^ rk[3];
    uint32_t t0, t1, t2, t3;
    rk += 4;
    for (int r = 1; r < a->rounds; r++, rk += 4) {
        t0 = g_td[0][s0 >> 24] ^ g_td[1][(s3 >> 16) & 255] ^ g_td[2][(s2 >> 8) & 255] ^ g_td[3][s1 & 255] ^ rk[0];
        t1 = g_td[0][s1 >> 24] ^ g_td[1][(s0 >> 16) & 255] ^ g_td[2][(s3 >> 8) & 255] ^ g_td[3][s2 & 255] ^ rk[1];
        t2 = g_td[0][s2 >> 24] ^ g_td[1][(s1 >> 16) & 255] ^ g_td[2][(s0 >> 8) & 255] ^ g_td[3][s3 & 255] ^ rk[2];
        t3 = g_td[0][s3 >> 24] ^ g_td[1][(s2 >> 16) & 255] ^ g_td[2][(s1 >> 8) & 255] ^ g_td[3][s0 & 255] ^ rk[3];
        s0 = t0; s1 = t1; s2 = t2; s3 = t3;
    }
#define FD(a_, b_, c_, d_, k_) ((((uint32_t)g_isbox[(a_) >> 24] << 24) | ((uint32_t)g_isbox[((b_) >> 16) & 255] << 16) | ((uint32_t)g_isbox[((c_) >> 8) & 255] << 8) | g_isbox[(d_) & 255]) ^ (k_))
    wr32be(out, FD(s0, s3, s2, s1, rk[0]));
    wr32be(out + 4, FD(s1, s0, s3, s2, rk[1]));
    wr32be(out + 8, FD(s2, s1, s0, s3, rk[2]));
    wr32be(out + 12, FD(s3, s2, s1, s0, rk[3]));
#undef FD
}

void gr_aes_ecb_encrypt(const GrAes *a, const uint8_t *in, uint8_t *out, size_t len) {
    for (size_t i = 0; i + 16 <= len; i += 16) gr_aes_encrypt_block(a, in + i, out + i);
}
void gr_aes_ecb_decrypt(const GrAes *a, const uint8_t *in, uint8_t *out, size_t len) {
    for (size_t i = 0; i + 16 <= len; i += 16) gr_aes_decrypt_block(a, in + i, out + i);
}
void gr_aes_cbc_decrypt(const GrAes *a, uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len) {
    uint8_t prev[16], cur[16];
    memcpy(prev, iv, 16);
    for (size_t i = 0; i + 16 <= len; i += 16) {
        memcpy(cur, in + i, 16);
        uint8_t t[16];
        gr_aes_decrypt_block(a, cur, t);
        for (int j = 0; j < 16; j++) out[i + j] = t[j] ^ prev[j];
        memcpy(prev, cur, 16);
    }
    memcpy(iv, prev, 16);
}
void gr_aes_cbc_encrypt(const GrAes *a, uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len) {
    uint8_t prev[16];
    memcpy(prev, iv, 16);
    for (size_t i = 0; i + 16 <= len; i += 16) {
        uint8_t t[16];
        for (int j = 0; j < 16; j++) t[j] = in[i + j] ^ prev[j];
        gr_aes_encrypt_block(a, t, prev);
        memcpy(out + i, prev, 16);
    }
    memcpy(iv, prev, 16);
}
void gr_aes_ctr_xor(const GrAes *a, uint8_t ctr[16], const uint8_t *in, uint8_t *out, size_t len) {
    uint8_t ks[16];
    for (size_t i = 0; i < len; i += 16) {
        gr_aes_encrypt_block(a, ctr, ks);
        size_t n = len - i < 16 ? len - i : 16;
        for (size_t j = 0; j < n; j++) out[i + j] = in[i + j] ^ ks[j];
        for (int k = 15; k >= 0; k--) if (++ctr[k]) break;
    }
}

/* ---------------------------------------------------------------- SHA-1 */
static uint32_t rol32(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }

static void sha1_block(uint32_t h[5], const uint8_t *p) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) w[i] = rd32be(p + 4 * i);
    for (int i = 16; i < 80; i++) w[i] = rol32(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6; }
        uint32_t t = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = t;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}
void gr_sha1_init(GrSha1 *c) {
    c->h[0] = 0x67452301; c->h[1] = 0xEFCDAB89; c->h[2] = 0x98BADCFE; c->h[3] = 0x10325476; c->h[4] = 0xC3D2E1F0;
    c->n = 0; c->fill = 0;
}
void gr_sha1_update(GrSha1 *c, const void *d, size_t n) {
    const uint8_t *p = (const uint8_t *)d;
    c->n += n;
    while (n) {
        size_t k = 64 - c->fill; if (k > n) k = n;
        memcpy(c->buf + c->fill, p, k); c->fill += k; p += k; n -= k;
        if (c->fill == 64) { sha1_block(c->h, c->buf); c->fill = 0; }
    }
}
void gr_sha1_final(GrSha1 *c, uint8_t out[20]) {
    uint64_t bits = c->n * 8;
    uint8_t pad = 0x80;
    gr_sha1_update(c, &pad, 1);
    pad = 0;
    while (c->fill != 56) gr_sha1_update(c, &pad, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    gr_sha1_update(c, len, 8);
    for (int i = 0; i < 5; i++) wr32be(out + 4 * i, c->h[i]);
}
void gr_sha1(const void *d, size_t n, uint8_t out[20]) { GrSha1 c; gr_sha1_init(&c); gr_sha1_update(&c, d, n); gr_sha1_final(&c, out); }
void gr_hmac_sha1(const uint8_t *key, size_t klen, const void *d, size_t n, uint8_t out[20]) {
    uint8_t k[64] = {0}, ip[64], op[64], inner[20];
    if (klen > 64) gr_sha1(key, klen, k); else memcpy(k, key, klen);
    for (int i = 0; i < 64; i++) { ip[i] = k[i] ^ 0x36; op[i] = k[i] ^ 0x5C; }
    GrSha1 c;
    gr_sha1_init(&c); gr_sha1_update(&c, ip, 64); gr_sha1_update(&c, d, n); gr_sha1_final(&c, inner);
    gr_sha1_init(&c); gr_sha1_update(&c, op, 64); gr_sha1_update(&c, inner, 20); gr_sha1_final(&c, out);
}

/* ---------------------------------------------------------------- SHA-256 */
static const uint32_t K256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
    0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
    0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
    0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
    0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
    0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
static void sha256_block(uint32_t h[8], const uint8_t *p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = rd32be(p + 4 * i);
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = hh + S1 + ch + K256[i] + w[i];
        uint32_t S0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + mj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}
void gr_sha256_init(GrSha256 *c) {
    static const uint32_t iv[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(c->h, iv, sizeof iv); c->n = 0; c->fill = 0;
}
void gr_sha256_update(GrSha256 *c, const void *d, size_t n) {
    const uint8_t *p = (const uint8_t *)d;
    c->n += n;
    while (n) {
        size_t k = 64 - c->fill; if (k > n) k = n;
        memcpy(c->buf + c->fill, p, k); c->fill += k; p += k; n -= k;
        if (c->fill == 64) { sha256_block(c->h, c->buf); c->fill = 0; }
    }
}
void gr_sha256_final(GrSha256 *c, uint8_t out[32]) {
    uint64_t bits = c->n * 8;
    uint8_t pad = 0x80;
    gr_sha256_update(c, &pad, 1);
    pad = 0;
    while (c->fill != 56) gr_sha256_update(c, &pad, 1);
    uint8_t len[8];
    for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
    gr_sha256_update(c, len, 8);
    for (int i = 0; i < 8; i++) wr32be(out + 4 * i, c->h[i]);
}

/* ---------------------------------------------------------------- inflate (canonical-Huffman, bit-serial decode) */
typedef struct {
    const uint8_t *in; size_t in_len, in_pos; uint32_t bitbuf; int bitcnt;
    uint8_t *out; size_t out_cap, out_pos;
    const uint8_t *dict; size_t dict_len;
    int err;
} Inf;
typedef struct { uint16_t count[16]; uint16_t sym[288]; } Huff;

static int inf_bits(Inf *s, int need) {
    uint32_t v = s->bitbuf;
    while (s->bitcnt < need) {
        if (s->in_pos >= s->in_len) { s->err = 1; return 0; }
        v |= (uint32_t)s->in[s->in_pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = v >> need;
    s->bitcnt -= need;
    return (int)(v & ((1u << need) - 1));
}
static int huff_build(Huff *h, const uint8_t *len, int n) {
    uint16_t offs[16];
    memset(h->count, 0, sizeof h->count);
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    if (h->count[0] == n) return 0;
    int left = 1;
    for (int l = 1; l < 16; l++) { left <<= 1; left -= h->count[l]; if (left < 0) return left; }
    offs[1] = 0;
    for (int l = 1; l < 15; l++) offs[l + 1] = (uint16_t)(offs[l] + h->count[l]);
    for (int i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
    return left;
}
static int huff_decode(Inf *s, const Huff *h) {
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= inf_bits(s, 1);
        if (s->err) return -1;
        int count = h->count[l];
        if (code - count < first) return h->sym[index + (code - first)];
        index += count; first += count; first <<= 1; code <<= 1;
    }
    return -1;
}
static const uint16_t LBASE[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint16_t LEXT[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t DBASE[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint16_t DEXT[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int inf_codes(Inf *s, const Huff *lc, const Huff *dc) {
    for (;;) {
        int sym = huff_decode(s, lc);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (s->out_pos >= s->out_cap) return -2;
            s->out[s->out_pos++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            sym -= 257;
            if (sym >= 29) return -1;
            int len = LBASE[sym] + inf_bits(s, LEXT[sym]);
            int ds = huff_decode(s, dc);
            if (ds < 0 || ds >= 30) return -1;
            size_t dist = DBASE[ds] + (size_t)inf_bits(s, DEXT[ds]);
            if (s->err) return -1;
            if (s->out_pos + (size_t)len > s->out_cap) return -2;
            if (dist > s->out_pos + s->dict_len) return -1;
            for (int i = 0; i < len; i++) {
                uint8_t b;
                if (dist > s->out_pos) b = s->dict[s->dict_len - (dist - s->out_pos)];
                else b = s->out[s->out_pos - dist];
                s->out[s->out_pos++] = b;
            }
        }
    }
}

long gr_inflate_raw(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap, const uint8_t *dict, size_t dict_len) {
    Inf s; memset(&s, 0, sizeof s);
    s.in = in; s.in_len = in_len; s.out = out; s.out_cap = out_cap; s.dict = dict; s.dict_len = dict ? dict_len : 0;
    int last;
    do {
        last = inf_bits(&s, 1);
        int type = inf_bits(&s, 2);
        if (s.err) return -1;
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0;
            if (s.in_pos + 4 > s.in_len) return -1;
            unsigned len = s.in[s.in_pos] | (s.in[s.in_pos + 1] << 8);
            unsigned nlen = s.in[s.in_pos + 2] | (s.in[s.in_pos + 3] << 8);
            s.in_pos += 4;
            if ((len ^ 0xFFFF) != nlen || s.in_pos + len > s.in_len || s.out_pos + len > s.out_cap) return -1;
            memcpy(s.out + s.out_pos, s.in + s.in_pos, len);
            s.in_pos += len; s.out_pos += len;
        } else if (type == 1) {
            Huff lc, dc;
            uint8_t l[288];
            int i = 0;
            for (; i < 144; i++) l[i] = 8;
            for (; i < 256; i++) l[i] = 9;
            for (; i < 280; i++) l[i] = 7;
            for (; i < 288; i++) l[i] = 8;
            huff_build(&lc, l, 288);
            for (i = 0; i < 30; i++) l[i] = 5;
            huff_build(&dc, l, 30);
            if (inf_codes(&s, &lc, &dc)) return -1;
        } else if (type == 2) {
            static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            Huff lc, dc;
            uint8_t l[320];
            int nlen = inf_bits(&s, 5) + 257, ndist = inf_bits(&s, 5) + 1, ncode = inf_bits(&s, 4) + 4;
            if (s.err || nlen > 286 || ndist > 30) return -1;
            int i;
            for (i = 0; i < 19; i++) l[i] = 0;
            for (i = 0; i < ncode; i++) l[order[i]] = (uint8_t)inf_bits(&s, 3);
            if (s.err) return -1;
            if (huff_build(&lc, l, 19) != 0) return -1;
            i = 0;
            while (i < nlen + ndist) {
                int sym = huff_decode(&s, &lc);
                if (sym < 0) return -1;
                if (sym < 16) l[i++] = (uint8_t)sym;
                else {
                    int rep, val = 0;
                    if (sym == 16) { if (i == 0) return -1; val = l[i - 1]; rep = 3 + inf_bits(&s, 2); }
                    else if (sym == 17) rep = 3 + inf_bits(&s, 3);
                    else rep = 11 + inf_bits(&s, 7);
                    if (i + rep > nlen + ndist) return -1;
                    while (rep--) l[i++] = (uint8_t)val;
                }
            }
            if (s.err) return -1;
            if (l[256] == 0) return -1;
            int e = huff_build(&lc, l, nlen);
            if (e < 0 || (e > 0 && nlen - lc.count[0] != 1)) return -1;
            e = huff_build(&dc, l + nlen, ndist);
            if (e < 0 || (e > 0 && ndist - dc.count[0] != 1)) return -1;
            if (inf_codes(&s, &lc, &dc)) return -1;
        } else return -1;
    } while (!last);
    return (long)s.out_pos;
}

static uint32_t adler32(const uint8_t *p, size_t n) {
    uint32_t a = 1, b = 0;
    while (n) {
        size_t k = n > 5552 ? 5552 : n;
        for (size_t i = 0; i < k; i++) { a += p[i]; b += a; }
        a %= 65521; b %= 65521; p += k; n -= k;
    }
    return (b << 16) | a;
}

long gr_zlib_inflate(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap, const uint8_t *dict, size_t dict_len) {
    if (in_len < 6) return -1;
    if ((in[0] & 0x0F) != 8 || ((in[0] << 8) | in[1]) % 31) return -1;
    size_t pos = 2;
    int fdict = (in[1] >> 5) & 1;
    if (fdict) {
        if (!dict) return -1;
        uint32_t id = rd32be(in + 2);
        if (adler32(dict, dict_len) != id) return -1;
        pos += 4;
    }
    long n = gr_inflate_raw(in + pos, in_len - pos, out, out_cap, fdict ? dict : NULL, fdict ? dict_len : 0);
    if (n < 0) return -1;
    return n;   /* the adler32 trailer is not required: zRIF data may sit in a padded 512-byte slot */
}
