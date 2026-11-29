/* TEMPLATE for keys_private.h (which is git-ignored). Same layout, all zeros: a build with this file would
 * import nothing. Generate the real header with `python android/tools/gen_keys_private.py`. */
#ifndef GR_KEYS_PRIVATE_H
#define GR_KEYS_PRIVATE_H
#include <stdint.h>

#define GR_KEYS_ARE_REAL 0

/* PKG container keys for key type 2, 3, 4 (AES-128) */
static const uint8_t GR_PKG_KEYS[3][16] = {{0}};
/* PFS (sce_pfs) key derivation constants */
static const uint8_t GR_PFS_HMAC_KEY0[20] = {0};
static const uint8_t GR_PFS_HMAC_KEY1[20] = {0};
static const uint8_t GR_PFS_IV0[16] = {0};
static const uint8_t GR_PFS_CONTRACT_KEY0[16] = {0};
/* zRIF zlib preset dictionary (1024 bytes) */
static const uint8_t GR_ZRIF_DICT[1024] = {0};
/* SELF metadata keys (AES-256 key + IV) per key revision and system version range */
typedef struct { int keyrev; uint64_t minver, maxver; uint8_t key[32]; uint8_t iv[16]; } GrSelfMetaKey;
static const GrSelfMetaKey GR_SELF_META_KEYS[] = {{0, 0, 0xFFFFFFFFFFFFFFFFULL, {0}, {0}}};
#define GR_SELF_META_KEY_COUNT (sizeof(GR_SELF_META_KEYS) / sizeof(GR_SELF_META_KEYS[0]))
/* NPDRM application key: [0] key revision < 2, [1] otherwise */
static const uint8_t GR_SELF_NPDRM_KEYS[2][16] = {{0}};

#endif
