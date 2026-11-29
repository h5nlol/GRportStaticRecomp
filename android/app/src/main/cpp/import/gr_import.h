/* Game importer: PS Vita .pkg + license (zRIF / rif / work.bin) -> <files>/ux0/app/PCSA00011 + <files>/eboot.bin.elf.
 * Pure C, streaming (the PKG is never loaded into memory). Used by the Android app (JNI, libgrimport.so) and by the
 * desktop test harness (tools/import_test.c). */
#ifndef GR_IMPORT_H
#define GR_IMPORT_H
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GR_TITLE_ID "PCSA00011"
#define GR_IMPORT_MARKER "import_complete.txt"   /* in <files>, written last */

/* random-access source of the .pkg (SAF file descriptor on Android, FILE* on the desktop) */
typedef struct {
    int (*read)(void *ctx, uint64_t off, void *buf, size_t n);   /* 0 on success, exactly n bytes */
    void *ctx;
    uint64_t size;
} GrImportSource;

enum { GR_PH_PREPARE = 0, GR_PH_EXTRACT, GR_PH_DECRYPT, GR_PH_FINISH };

typedef struct {
    GrImportSource src;
    const char *zrif;                 /* base64 zRIF string, or NULL */
    const uint8_t *rif; size_t rif_len;   /* raw .rif / work.bin (512 bytes), or NULL */
    const char *dest_root;            /* the app's files dir */
    /* progress: phase, bytes done, bytes total, current item. Return non-zero from the callback to cancel. */
    int (*progress)(void *ud, int phase, uint64_t done, uint64_t total, const char *item);
    void *ud;
} GrImportParams;

enum {
    GR_OK = 0, GR_ERR_PARAM = 1, GR_ERR_LICENSE = 2, GR_ERR_PKG = 3, GR_ERR_WRONG_GAME = 4, GR_ERR_WRONG_VERSION = 5,
    GR_ERR_IO = 6, GR_ERR_CRYPTO = 7, GR_ERR_PFS = 8, GR_ERR_SELF = 9, GR_ERR_CANCELLED = 10, GR_ERR_NOKEYS = 11
};

/* returns GR_OK or an error code; msg receives a short human readable text (always set) */
int gr_import_run(const GrImportParams *p, char *msg, size_t msg_cap);

/* helpers shared with the harness */
int gr_import_is_complete(const char *dest_root);            /* marker + eboot.bin.elf + Gravite.psarc present */
int gr_import_delete_game(const char *dest_root);            /* removes game data + elf + marker (keeps saves) */
const char *gr_import_expected_sha256_hex(void);

#ifdef __cplusplus
}
#endif
#endif
