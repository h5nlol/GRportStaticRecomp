/* platform.h — services the runtime needs from the host app (port/desktop: Windows+SDL2,
 * port/android: NativeActivity). Plain C, no Vulkan headers needed (handles are void-pointers or uint64_t).
 * Owner: runtime core. Implementations: desktop/platform_sdl.c, android/.../platform_android.c.
 *
 * Threading: plat_pump_events() runs on the host main thread (the one that created the window).
 * Everything else may be called from any thread (guest threads, audio thread, GPU thread).
 */
#ifndef RT_PLATFORM_H
#define RT_PLATFORM_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- paths ---- */
const char *plat_app_root(void);    /* decrypted app dir (eboot.bin, Gravite.psarc, sce_sys) = app0: */
const char *plat_data_root(void);   /* writable root: <root>/save = savedata0:, <root>/ux0 = ux0: */
const char *plat_meta_dir(void);    /* where functions.json / missing_functions.txt live (may equal data root) */

/* ---- logging ---- */
void plat_log(int level, const char *line);   /* level: 0 debug,1 info,2 warn,3 error; line has no '\n' */
void plat_fatal(const char *msg);              /* show/record a fatal error (does not need to return) */

/* ---- window / Vulkan surface ---- */
/* Instance extensions the surface needs (VK_KHR_surface + platform one). Valid after plat_init. */
const char *const *plat_vk_instance_extensions(uint32_t *count);
/* Create a VkSurfaceKHR for VkInstance `instance`; writes it to *out_surface (VkSurfaceKHR*). 0 = ok. */
int  plat_vk_create_surface(void *instance, uint64_t *out_surface);
/* vkGetInstanceProcAddr of the loader the platform uses (cast to PFN_vkGetInstanceProcAddr). */
void *plat_vk_get_instance_proc_addr(void);
void plat_get_drawable_size(int *w, int *h);
int  plat_surface_generation(void);   /* increments when the surface was lost/recreated (Android) */

/* ---- input snapshot ---- */
/* Vita button bits (SceCtrl) */
enum {
    PLAT_BTN_SELECT = 0x00000001, PLAT_BTN_L3 = 0x00000002, PLAT_BTN_R3 = 0x00000004, PLAT_BTN_START = 0x00000008,
    PLAT_BTN_UP = 0x00000010, PLAT_BTN_RIGHT = 0x00000020, PLAT_BTN_DOWN = 0x00000040, PLAT_BTN_LEFT = 0x00000080,
    PLAT_BTN_L2 = 0x00000100, PLAT_BTN_R2 = 0x00000200, PLAT_BTN_L1 = 0x00000400, PLAT_BTN_R1 = 0x00000800,
    PLAT_BTN_TRIANGLE = 0x00001000, PLAT_BTN_CIRCLE = 0x00002000, PLAT_BTN_CROSS = 0x00004000, PLAT_BTN_SQUARE = 0x00008000,
    PLAT_BTN_PS = 0x00010000,
};
typedef struct PlatTouch { int id; float x, y; } PlatTouch;   /* x,y normalized 0..1 over the panel */
#define PLAT_INPUT_HAS_QUAT 1
typedef struct PlatInput {
    uint64_t timestamp_us;
    uint32_t buttons;                 /* PLAT_BTN_* */
    uint8_t  lx, ly, rx, ry;          /* 0..255, 128 = centre (Vita convention, y down) */
    int      front_count, back_count;
    PlatTouch front[8], back[4];
    float    gyro[3];                 /* rad/s, Vita device axes (x right, y up, z towards viewer) */
    float    accel[3];                /* specific force in g, screen axes (flat face-up = 0,0,+1) */
    int      has_motion;              /* 1 if gyro/accel are real sensor data (or emulated by mouse) */
    /* Optional hardware-fused orientation & sensor timestamps (zero-init safe for existing platforms) */
    float    quat[4];                 /* {x, y, z, w} screen->world from TYPE_GAME_ROTATION_VECTOR */
    int      has_quat;                /* 1 if quat[] is valid hardware-fused orientation */
    int      motion_epoch;            /* incremented by platform on display rotation change or user recenter */
    uint64_t motion_ts_us;            /* latest hardware sensor timestamp in us (0 = use wall clock) */
    /* Gravity Slide tilt steering (zero-init safe): while slide_active, runtime/input injects a roll of -slide_stick * GR_SLIDE_TILT_DEG
     * degrees (about the screen normal) into the motion state the game reads. slide_stick: -1 (left) .. +1 (right). */
    int      slide_active;
    float    slide_stick;
} PlatInput;
#define PLAT_INPUT_HAS_SLIDE 1
void plat_get_input(PlatInput *out);

/* ---- audio ---- */
/* Open one output stream (stereo s16). cb is called on the audio thread to fill `frames` frames. */
typedef void (*PlatAudioCb)(void *user, int16_t *out, int frames);
int  plat_audio_open(int rate, int channels, PlatAudioCb cb, void *user);   /* 0 = ok */
void plat_audio_close(void);


/* ---- savedata slot picker (SceSaveDataDialog list mode) ----
 * Non-blocking: the runtime keeps the guest dialog RUNNING and calls plat_savedata_pick() on every sceSaveDataDialogGetStatus poll with the
 * same arguments until it stops returning PLAT_PICK_PENDING. The first call starts the picker UI; the call that returns a result consumes it.
 * mode: 1 = save (existing slots ask "overwrite?", empty slots are shown), 2 = load (only existing slots are listed). */
#define PLAT_PICK_PENDING (-2)   /* UI still open */
#define PLAT_PICK_AUTO    (-3)   /* platform has no UI: the runtime auto-picks (newest slot when loading, focused slot when saving) */
/* return value -1 = cancelled, >= 0 = chosen slot id */
typedef struct PlatSaveSlot {
    int  id;
    int  exists;                 /* 1 = slot holds a save (slot param readable), 0 = empty (save mode only) */
    char title[64];              /* slot name, e.g. "Auto-Save" */
    char subtitle[128];          /* episode text */
    char detail[256];            /* play time / reputation / gems (may contain newlines) */
    char date[24];               /* "MM/DD/YYYY HH:MM" or "" */
    char icon[160];              /* absolute path of the slot thumbnail if the game wrote one (png/jpg), else "" */
} PlatSaveSlot;
int  plat_savedata_pick(int mode, const PlatSaveSlot *slots, int n, int focus);
void plat_savedata_abort(void);   /* sceSaveDataDialogAbort/Term while a picker is open: close it */

/* ---- lifecycle ---- */
int  plat_should_quit(void);
void plat_pump_events(void);          /* host main thread only */
void plat_request_quit(void);

#ifdef __cplusplus
}
#endif
#endif
