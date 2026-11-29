/* Small self-contained crypto primitives for the game importer (own implementation, no external deps):
 * AES-128/256 (ECB/CBC/CTR), SHA-1, SHA-256, HMAC-SHA1, zlib inflate with optional preset dictionary. */
#ifndef GR_CRYPTO_H
#define GR_CRYPTO_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t ek[60];   /* encryption round keys */
    uint32_t dk[60];   /* decryption round keys (equivalent inverse cipher) */
    int rounds;
} GrAes;

void gr_aes_init(GrAes *a, const uint8_t *key, int key_bytes);   /* 16 or 32 */
void gr_aes_encrypt_block(const GrAes *a, const uint8_t in[16], uint8_t out[16]);
void gr_aes_decrypt_block(const GrAes *a, const uint8_t in[16], uint8_t out[16]);
/* len must be a multiple of 16; in/out may alias; iv is updated (chaining value after the call) */
void gr_aes_cbc_decrypt(const GrAes *a, uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len);
void gr_aes_cbc_encrypt(const GrAes *a, uint8_t iv[16], const uint8_t *in, uint8_t *out, size_t len);
void gr_aes_ecb_encrypt(const GrAes *a, const uint8_t *in, uint8_t *out, size_t len);
void gr_aes_ecb_decrypt(const GrAes *a, const uint8_t *in, uint8_t *out, size_t len);
/* CTR with a 128-bit big-endian counter; any length; in/out may alias; ctr is advanced */
void gr_aes_ctr_xor(const GrAes *a, uint8_t ctr[16], const uint8_t *in, uint8_t *out, size_t len);

typedef struct { uint32_t h[5]; uint64_t n; uint8_t buf[64]; size_t fill; } GrSha1;
void gr_sha1_init(GrSha1 *c);
void gr_sha1_update(GrSha1 *c, const void *d, size_t n);
void gr_sha1_final(GrSha1 *c, uint8_t out[20]);
void gr_sha1(const void *d, size_t n, uint8_t out[20]);
void gr_hmac_sha1(const uint8_t *key, size_t klen, const void *d, size_t n, uint8_t out[20]);

typedef struct { uint32_t h[8]; uint64_t n; uint8_t buf[64]; size_t fill; } GrSha256;
void gr_sha256_init(GrSha256 *c);
void gr_sha256_update(GrSha256 *c, const void *d, size_t n);
void gr_sha256_final(GrSha256 *c, uint8_t out[32]);

/* zlib stream (RFC1950) -> out. If the stream sets FDICT, `dict` is used (else fails). Returns bytes produced
 * or -1 on error / overflow of out_cap. The adler32 check is performed. */
long gr_zlib_inflate(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap, const uint8_t *dict, size_t dict_len);
/* raw deflate (no zlib header) */
long gr_inflate_raw(const uint8_t *in, size_t in_len, uint8_t *out, size_t out_cap, const uint8_t *dict, size_t dict_len);

#ifdef __cplusplus
}
#endif
#endif
