/* stubs.c — offline-friendly implementations: Sysmodule, Power, DebugLed, ScreenShot, AppUtil
 * (savedata on a host dir), Net/NetCtl/Http/Ssl (no network), Np, NpTrophy (signed out, trophies
 * logged), minimal CommonDialog (immediately finished/OK; runtime/media may override). */
#include "rt.h"
#include "../platform.h"
#include <stdlib.h>
#include <sys/stat.h>
#include <errno.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#  include <direct.h>
#  define mkdir1(p) _mkdir(p)
#else
#  define mkdir1(p) mkdir((p), 0777)
#endif

static void ret0(GuestCtx *c) { RET(0); }

/* ---------------- Sysmodule / Power / misc ---------------- */
static void sm_Load(GuestCtx *c) { RT_LOGI("sceSysmoduleLoadModule(0x%04x)", ARG(0)); RET(0); }
static void sm_IsLoaded(GuestCtx *c) { RET(0); }

/* ---------------- AppUtil ---------------- */
static void au_SystemParamGetInt(GuestCtx *c) {
    uint32_t id = ARG(0), v = 0;
    const char *lang = getenv("GR_LANG");
    switch (id) {
    case 1: v = lang ? (uint32_t)atoi(lang) : 1; break;   /* LANG: 1 = English (US) */
    case 2: v = 1; break;                                  /* ENTER_BUTTON: cross */
    default: v = 0;
    }
    if (ARG(1)) W32(c, ARG(1), v);
    RET(0);
}
static void save_path(char *out, size_t cap, const char *rel) {
    while (*rel == '/') rel++;
    snprintf(out, cap, "%s/save/%s", io_data_root(), rel);
}
static void mkparents(const char *path) {
    char tmp[1024]; snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p; p++) if (*p == '/') { *p = 0; mkdir1(tmp); *p = '/'; }
}
#define SLOTPARAM_SIZE 0x34C
static void slot_file(char *out, size_t cap, uint32_t id) { snprintf(out, cap, "%s/save/sce_sys/slot%u.bin", io_data_root(), id); }
/* Vita / Vita3K savedata folders keep all slot params in one sce_sys/sdslot.dat: "SDSL" header page (0x400 bytes, per-slot used bytes at 0x200),
 * then 256 slots of 0x400 bytes at 0x400 + id*0x400, each starting with a SceAppUtilSlotParam (same 0x34C layout as our slot<N>.bin:
 * status, title[64], subtitle[128], detail[512], iconPath[64], userParam, sizeKiB, SceDateTime @0x30C). A copied Vita3K folder works as is:
 * slot<N>.bin (written by this runtime) wins, sdslot.dat is the fallback. Returns true if the slot exists; out gets SLOTPARAM_SIZE bytes
 * (status forced 0 = valid, GRSLOT2 marker set) when out != NULL. */
static bool sdslot_param(uint32_t id, uint8_t *out) {
    if (id >= 256) return false;
    char sf[1024]; snprintf(sf, sizeof sf, "%s/save/sce_sys/sdslot.dat", io_data_root());
    FILE *f = fopen(sf, "rb"); if (!f) return false;
    uint8_t hdr[8]; uint8_t sp[SLOTPARAM_SIZE]; bool ok = false;
    if (fread(hdr, 1, 8, f) == 8 && memcmp(hdr, "SDSL", 4) == 0 && fseek(f, 0x400 + (long)id * 0x400, SEEK_SET) == 0
        && fread(sp, 1, sizeof sp, f) == sizeof sp) {
        for (size_t i = 0; i < sizeof sp && !ok; i++) if (sp[i]) ok = true;
        if (ok) { uint16_t y; memcpy(&y, sp + 0x30C, 2); if (sp[4] == 0 && y == 0) ok = false; }   /* empty title and no date = unused slot */
    }
    fclose(f);
    if (ok && out) { memcpy(out, sp, sizeof sp); memset(out, 0, 4); memcpy(out + 0x31C, "GRSLOT2", 8); }
    return ok;
}
/* Read slot <id>'s param (SLOTPARAM_SIZE bytes, status normalised to 0). false = slot does not exist. */
static bool slot_read_param(uint32_t id, uint8_t *out) {
    char sf[1024]; slot_file(sf, sizeof sf, id);
    FILE *f = fopen(sf, "rb");
    if (f) {
        size_t n = fread(out, 1, SLOTPARAM_SIZE, f); fclose(f);
        if (n < SLOTPARAM_SIZE) memset(out + n, 0, SLOTPARAM_SIZE - n);
        if (memcmp(out + 0x31C, "GRSLOT2", 8) != 0) memset(out, 0, 4);   /* legacy file: always valid */
        return true;
    }
    return sdslot_param(id, out);
}
static void au_DataSave(GuestCtx *c) {
    /* (SceAppUtilSaveDataFileSlot *slot, SceAppUtilSaveDataDataSaveItem *items, uint num, mountPoint, SceSize *requiredKiB) */
    uint32_t slot = ARG(0), items = ARG(1), num = ARG(2);
    for (uint32_t i = 0; i < num; i++) {
        uint32_t it = items + i * 0x40;
        const char *rel = G2HS(R32(c, it));
        uint32_t buf = R32(c, it + 4), size = R32(c, it + 8);
        uint64_t off = R64(c, it + 0x10);
        int mode = (int)R32(c, it + 0x18);
        char host[1024]; save_path(host, sizeof host, rel ? rel : "");
        mkparents(host);
        if (mode == 2) { mkdir1(host); continue; }
        FILE *f = (mode == 1) ? fopen(host, "wb") : fopen(host, "r+b");
        if (!f) f = fopen(host, "w+b");
        if (!f) { RT_LOGE("savedata: cannot write %s", host); RET(0x80100606); return; }
        if (buf && size) {
#ifdef _WIN32
            _fseeki64(f, (long long)off, SEEK_SET);
#else
            fseeko(f, (off_t)off, SEEK_SET);
#endif
            fwrite(G2H(buf), 1, size, f);
        }
        fclose(f);
        RT_LOGI("savedata: saved %s (%u bytes @%llu mode %d)", rel, size, (unsigned long long)off, mode);
    }
    if (slot && R32(c, slot + 4)) {
        char sf[1024]; slot_file(sf, sizeof sf, R32(c, slot));
        mkparents(sf);
        uint8_t sp[SLOTPARAM_SIZE];
        memcpy(sp, G2H(R32(c, slot + 4)), SLOTPARAM_SIZE);
        memset(sp, 0, 4);                                   /* status = 0 (valid): save completed */
        memcpy(sp + 0x31C, "GRSLOT2", 8);                   /* marks files written by this runtime (older ones stored status 1) */
        time_t tt = time(NULL); struct tm *tmv = localtime(&tt);
        if (tmv) {                                          /* SceDateTime @0x30C */
            uint16_t dt[6] = { (uint16_t)(tmv->tm_year + 1900), (uint16_t)(tmv->tm_mon + 1), (uint16_t)tmv->tm_mday,
                               (uint16_t)tmv->tm_hour, (uint16_t)tmv->tm_min, (uint16_t)tmv->tm_sec };
            memcpy(sp + 0x30C, dt, sizeof dt); memset(sp + 0x318, 0, 4);
        }
        FILE *f = fopen(sf, "wb");
        if (f) { fwrite(sp, 1, SLOTPARAM_SIZE, f); fclose(f); }
        RT_LOGI("savedata: slot %u param written (%s)", R32(c, slot), f ? "ok" : "FAILED");
    }
    if (ARG(4)) W32(c, ARG(4), 0);
    RET(0);
}
static void au_SlotGetParam(GuestCtx *c) {
    uint8_t sp[SLOTPARAM_SIZE];
    bool ok = slot_read_param(ARG(0), sp);
    RT_LOGI("savedata: SlotGetParam(slot %u) -> %s", ARG(0), ok ? "found" : "SLOT_NOT_FOUND");
    if (!ok) { RET(0x80100641); return; }   /* SLOT_NOT_FOUND */
    if (ARG(1)) memcpy(G2H(ARG(1)), sp, SLOTPARAM_SIZE);
    RET(0);
}
static void au_SlotSetParam(GuestCtx *c) {
    char sf[1024]; slot_file(sf, sizeof sf, ARG(0));
    struct stat st;
    if (stat(sf, &st) != 0 && !sdslot_param(ARG(0), NULL)) { RET(0x80100641); return; }
    mkparents(sf);
    FILE *f = fopen(sf, "wb");
    if (f && ARG(1)) fwrite(G2H(ARG(1)), 1, SLOTPARAM_SIZE, f);
    if (f) fclose(f);
    RET(0);
}
static void au_DataRemove(GuestCtx *c) {
    /* (slot*, SceAppUtilSaveDataRemoveItem *items {dataPath, mode, reserved[36]} (0x2C?), num, mountPoint) */
    uint32_t items = ARG(1), num = ARG(2);
    for (uint32_t i = 0; i < num; i++) {
        const char *rel = G2HS(R32(c, items + i * 0x30));
        char host[1024]; save_path(host, sizeof host, rel ? rel : "");
        remove(host);
        RT_LOGI("savedata: removed %s", rel ? rel : "?");
    }
    RET(0);
}

/* GR_SAVE_SELFTEST=1: on sceAppUtilInit write slot 0 (+ data0000.bin / data0020.bin) through the real
 * sceAppUtilSaveDataDataSave path with synthetic data, to test save -> Continue without playing to an autosave. */
static void au_Init(GuestCtx *c) {
    if (getenv("GR_SAVE_SELFTEST")) {
        uint32_t sv[6]; memcpy(sv, c->r, sizeof sv); uint32_t sp13 = c->r[13];
        uint32_t slot = rt_galloc(16, 4), param = rt_galloc(SLOTPARAM_SIZE, 4), items = rt_galloc(0x80, 8);
        uint32_t data = rt_galloc(4096, 4), path0 = rt_galloc(32, 4), req = rt_galloc(4, 4), stk = rt_galloc(16, 8);
        memset(G2H(param), 0, SLOTPARAM_SIZE); memset(G2H(items), 0, 0x80);
        W32(c, param, 1); strcpy((char *)G2H(param) + 4, "Auto-Save");
        strcpy((char *)G2H(param) + 0x44, "Selftest save"); strcpy((char *)G2H(param) + 0xC4, "Synthetic");
        uint32_t dsz = 4096;
        for (int i = 0; i < 4096; i++) ((uint8_t *)G2H(data))[i] = (uint8_t)(i * 7);
        FILE *rf = strlen(getenv("GR_SAVE_SELFTEST")) > 1 ? fopen(getenv("GR_SAVE_SELFTEST"), "rb") : NULL;   /* value = path of a real data file */
        if (rf) { data = rt_galloc(1 << 20, 4); dsz = (uint32_t)fread(G2H(data), 1, 1 << 20, rf); fclose(rf); }
        strcpy((char *)G2H(path0), "data0000.bin");
        W32(c, slot, 0); W32(c, slot + 4, param);
        W32(c, items, path0); W32(c, items + 4, data); W32(c, items + 8, dsz); W32(c, items + 0x18, 1);
        c->r[0] = slot; c->r[1] = items; c->r[2] = 1; c->r[3] = 0; W32(c, stk, req); c->r[13] = stk;
        au_DataSave(c);
        RT_LOGI("savedata SELFTEST: DataSave -> %08x", c->r[0]);
        memcpy(c->r, sv, sizeof sv); c->r[13] = sp13;
    }
    RET(0);
}

/* ---------------- Net / NetCtl / Http / Ssl ---------------- */
#define NET_ERROR_ENETDOWN 0x80410132
static __thread uint32_t t_net_errno;
static void net_ErrnoLoc(GuestCtx *c) { if (!t_net_errno) t_net_errno = rt_galloc(4, 4); RET(t_net_errno); }
static void net_fail(GuestCtx *c) { RET(NET_ERROR_ENETDOWN); }
static void net_Htons(GuestCtx *c) { uint16_t v = (uint16_t)ARG(0); RET((uint16_t)((v >> 8) | (v << 8))); }
static void net_InetPton(GuestCtx *c) {
    unsigned a, b, cc, d;
    if (ARG(0) == 2 && sscanf(G2HS(ARG(1)), "%u.%u.%u.%u", &a, &b, &cc, &d) == 4) {
        W32(c, ARG(2), a | (b << 8) | (cc << 16) | (d << 24)); RET(1); return;
    }
    RET(0);
}
static void netctl_GetInfo(GuestCtx *c) { RET(0x80412108); }   /* not connected */
static void netctl_Register(GuestCtx *c) { if (ARG(2)) W32(c, ARG(2), 1); RET(0); }
static void http_fail(GuestCtx *c) { RET(0x80431082); }      /* network unavailable */

/* ---------------- Np ---------------- */
#define NP_ERROR_SIGNED_OUT 0x80550006
static void np_GetNpId(GuestCtx *c) { RET(NP_ERROR_SIGNED_OUT); }
static void np_GetServiceState(GuestCtx *c) { if (ARG(0)) W32(c, ARG(0), 1); RET(0); }   /* SIGNED_OUT */
static void np_GetContentRating(GuestCtx *c) { if (ARG(0)) W32(c, ARG(0), 0); if (ARG(1)) W32(c, ARG(1), 18); RET(0); }
static void np_fail(GuestCtx *c) { RET(NP_ERROR_SIGNED_OUT); }
static void np_CreateCtx(GuestCtx *c) { RET(1); }
static void trophy_CreateContext(GuestCtx *c) { if (ARG(0)) W32(c, ARG(0), 1); RET(0); }
static void trophy_CreateHandle(GuestCtx *c) { if (ARG(0)) W32(c, ARG(0), 1); RET(0); }
static void trophy_Unlock(GuestCtx *c) {
    RT_LOGI("TROPHY unlocked: id %d", (int)ARG(2));
    if (ARG(3)) W32(c, ARG(3), 0xFFFFFFFFu);
    RET(0);
}

/* ---------------- CommonDialog (minimal) ---------------- */
static int g_dlg_status[4];   /* 0 msg, 1 savedata, 2 netcheck, 3 trophy setup */
static void dlg_init(GuestCtx *c, int k, const char *what) { RT_LOGI("%s (auto-finished)", what); g_dlg_status[k] = 2; RET(0); }
static void msg_Init(GuestCtx *c) {
    /* SceMsgDialogParam: ... userMsgParam @+0x24 -> {buttonType, const char *msg} ; log the text */
    RT_LOGI("sceMsgDialogInit");
    g_dlg_status[0] = 2; RET(0);
}
/* SceSaveDataDialogParam (game uses sdk layout): mode @0x50 (1 fixed, 2 list, 3 user msg, 4 system msg,
 * 5 error code, 6 progress), dispType @0x54 (1 save, 2 load), listParam* @0x5c.
 * ListParam: items* @0, num @4, focusPos @8, focusId @0xC; item = 16 bytes {slotId, ...}.
 * Result: mode @0, result @4 (0 ok, 1 cancel, 2 abort), buttonId @8, slotId @0xC, slotInfo* @0x10
 * (SlotInfo {isExist, slotParam*}). The list dialog is auto-answered: LOAD picks the newest existing slot,
 * SAVE picks the focused slot (or the first item). */
static uint32_t g_sd_mode, g_sd_disp, g_sd_list;
/* Platform slot picker (plat_savedata_pick, platform.h). LIST dialogs stay RUNNING (status 1) while the platform UI is open; GetStatus polls
 * it and flips to FINISHED (2) when the player picked a slot (g_sd_picked >= 0) or cancelled (-1). PLAT_PICK_AUTO = no UI -> auto-pick below.
 * Message/confirm dialogs (mode 3/4/5/6, "overwrite?" / "saved!") stay auto-OK: the Android picker asks the overwrite question itself
 * before it returns a slot in save mode, so the game never needs its own yes/no. */
#define SD_MAX_SLOTS 256
static PlatSaveSlot g_sd_slots[SD_MAX_SLOTS];
static int g_sd_nslots, g_sd_pickmode, g_sd_pickfocus;
static int g_sd_picking;          /* a platform picker is open */
static int g_sd_picked = -9;      /* -9 none yet, -1 cancelled, >= 0 slot id */

static void sd_fill_slot(PlatSaveSlot *o, uint32_t id) {
    uint8_t sp[SLOTPARAM_SIZE];
    memset(o, 0, sizeof *o);
    o->id = (int)id;
    if (!slot_read_param(id, sp)) return;
    o->exists = 1;
    memcpy(o->title, sp + 4, 63);
    memcpy(o->subtitle, sp + 0x44, 127);
    memcpy(o->detail, sp + 0xC4, 255);
    uint16_t dt[6]; memcpy(dt, sp + 0x30C, sizeof dt);
    if (dt[0]) snprintf(o->date, sizeof o->date, "%02u/%02u/%04u %02u:%02u", dt[1], dt[2], dt[0], dt[3], dt[4]);
    char ic[65]; memcpy(ic, sp + 0x2C4, 64); ic[64] = 0;
    if (ic[0]) {   /* "savedata0:xxx.png" or relative: look inside the save dir */
        const char *r = strchr(ic, ':'); r = r ? r + 1 : ic;
        char hp[1024]; save_path(hp, sizeof hp, r);
        struct stat st; if (stat(hp, &st) == 0 && S_ISREG(st.st_mode)) snprintf(o->icon, sizeof o->icon, "%s", hp);
    }
}
static void sd_capture(GuestCtx *c, const char *what) {
    uint32_t p = ARG(0);
    if (!p) { RET(0x80100600); return; }
    g_sd_mode = R32(c, p + 0x50); g_sd_disp = R32(c, p + 0x54); g_sd_list = R32(c, p + 0x5c);
    if (g_sd_picking) plat_savedata_abort();   /* never orphan an open picker */
    g_sd_picking = 0; g_sd_picked = -9;
    g_dlg_status[1] = 2;
    const char *dis = getenv("GR_SAVE_PICKER"), *ls = getenv("GR_LOAD_SLOT");
    if (g_sd_mode == 2 && g_sd_list && !(dis && dis[0] == '0') && !(g_sd_disp == 2 && ls && *ls)) {
        uint32_t items = R32(c, g_sd_list), num = R32(c, g_sd_list + 4), focus = R32(c, g_sd_list + 0xC);
        bool load = g_sd_disp == 2;
        g_sd_nslots = 0;
        for (uint32_t i = 0; i < num && items && g_sd_nslots < SD_MAX_SLOTS; i++) {
            PlatSaveSlot *o = &g_sd_slots[g_sd_nslots];
            sd_fill_slot(o, R32(c, items + i * 16));
            if (load && !o->exists) continue;
            g_sd_nslots++;
        }
        g_sd_pickmode = load ? 2 : 1;
        g_sd_pickfocus = R32(c, g_sd_list + 8) == 6 ? (int)focus : -1;
        if (g_sd_nslots > 0) {
            int r = plat_savedata_pick(g_sd_pickmode, g_sd_slots, g_sd_nslots, g_sd_pickfocus);
            if (r == PLAT_PICK_PENDING) { g_sd_picking = 1; g_dlg_status[1] = 1; }
            else if (r != PLAT_PICK_AUTO) g_sd_picked = r;
        }
    }
    RT_LOGI("%s: mode %u disp %u list %08x (%s)", what, g_sd_mode, g_sd_disp, g_sd_list,
            g_sd_picking ? "RUNNING, platform picker open" : g_sd_picked != -9 ? "finished by platform pick" : "auto-finished");
    RET(0);
}
static void sd_Init(GuestCtx *c) { sd_capture(c, "sceSaveDataDialogInit"); }
static void sd_Continue(GuestCtx *c) { sd_capture(c, "sceSaveDataDialogContinue"); }
static void sd_Abort(GuestCtx *c) {
    if (g_sd_picking) { plat_savedata_abort(); g_sd_picking = 0; g_sd_picked = -1; g_dlg_status[1] = 2; RT_LOGI("savedata: dialog aborted by the game"); }
    RET(0);
}
static bool slot_mtime(uint32_t id, uint64_t *key) {
    uint8_t sp[SLOTPARAM_SIZE];
    if (!slot_read_param(id, sp)) return false;
    uint16_t dt[6]; memcpy(dt, sp + 0x30C, sizeof dt);
    *key = ((((((uint64_t)dt[0] * 13 + dt[1]) * 32 + dt[2]) * 24 + dt[3]) * 60 + dt[4]) * 60 + dt[5]);
    return true;
}
static void sd_Result(GuestCtx *c) {
    uint32_t r = ARG(0);
    if (!r) { RET(0x80100600); return; }
    uint32_t slot = 0, items = 0, num = 0, focus = 0;
    int cancelled = 0;
    if (g_sd_mode == 2 && g_sd_list && g_sd_picked != -9) {   /* the player chose in the platform picker */
        items = R32(c, g_sd_list); num = R32(c, g_sd_list + 4);
        slot = num && items ? R32(c, items) : 0;
        if (g_sd_picked < 0) cancelled = 1; else slot = (uint32_t)g_sd_picked;
    } else if (g_sd_mode == 2 && g_sd_list) {
        items = R32(c, g_sd_list); num = R32(c, g_sd_list + 4);
        if (R32(c, g_sd_list + 8) == 6) focus = R32(c, g_sd_list + 0xC);
        slot = num && items ? R32(c, items) : 0;
        if (g_sd_disp == 2) {            /* LOAD: newest existing slot */
            uint64_t best = 0; bool any = false;
            for (uint32_t i = 0; i < num; i++) {
                uint32_t id = R32(c, items + i * 16); uint64_t k;
                if (slot_mtime(id, &k) && (!any || k > best)) { any = true; best = k; slot = id; }
            }
            /* GR_LOAD_SLOT=N (launcher save picker): load slot N instead of the newest, if it is listed and exists */
            const char *ls = getenv("GR_LOAD_SLOT");
            if (ls && *ls) {
                uint32_t want = (uint32_t)strtoul(ls, NULL, 10); uint64_t k;
                for (uint32_t i = 0; i < num; i++)
                    if (R32(c, items + i * 16) == want && slot_read_param(want, (uint8_t[SLOTPARAM_SIZE]){0}) && slot_mtime(want, &k)) { slot = want; break; }
                RT_LOGI("savedata: GR_LOAD_SLOT=%s -> slot %u", ls, slot);
            }
        } else {                          /* SAVE: focused slot if listed */
            for (uint32_t i = 0; i < num; i++) if (R32(c, items + i * 16) == focus) slot = focus;
        }
    }
    W32(c, r, g_sd_mode); W32(c, r + 4, cancelled ? 1 : 0); W32(c, r + 8, cancelled ? 0 : 1); W32(c, r + 0xC, slot);
    uint32_t si = R32(c, r + 0x10);
    int exists = 0;
    if (si && !cancelled) {
        uint8_t spd[SLOTPARAM_SIZE];
        exists = slot_read_param(slot, spd);
        W32(c, si, exists);
        uint32_t sp = R32(c, si + 4);
        if (sp && exists) memcpy(G2H(sp), spd, SLOTPARAM_SIZE);
    }
    RT_LOGI("sceSaveDataDialogGetResult: mode %u -> %s slot %u exists %d", g_sd_mode, cancelled ? "CANCELLED" : "picked", slot, exists);
    RET(0);
}
static void nc_Init(GuestCtx *c) { dlg_init(c, 2, "sceNetCheckDialogInit"); }
static void tr_Init(GuestCtx *c) { dlg_init(c, 3, "sceNpTrophySetupDialogInit"); }
static void msg_Status(GuestCtx *c) { RET(g_dlg_status[0]); }
static void sd_Status(GuestCtx *c) {
    if (g_sd_picking && g_dlg_status[1] == 1) {
        int r = plat_savedata_pick(g_sd_pickmode, g_sd_slots, g_sd_nslots, g_sd_pickfocus);
        if (r != PLAT_PICK_PENDING) {
            g_sd_picking = 0; g_sd_picked = r == PLAT_PICK_AUTO ? -1 : r; g_dlg_status[1] = 2;
            RT_LOGI("savedata: platform picker answered %d", g_sd_picked);
        }
    }
    RET(g_dlg_status[1]);
}
static void nc_Status(GuestCtx *c) { RET(g_dlg_status[2]); }
static void tr_Status(GuestCtx *c) { RET(g_dlg_status[3]); }
static void msg_Term(GuestCtx *c) { g_dlg_status[0] = 0; RET(0); }
static void sd_Term(GuestCtx *c) { if (g_sd_picking) { plat_savedata_abort(); g_sd_picking = 0; } g_dlg_status[1] = 0; RET(0); }
static void nc_Term(GuestCtx *c) { g_dlg_status[2] = 0; RET(0); }
static void tr_Term(GuestCtx *c) { g_dlg_status[3] = 0; RET(0); }
static void msg_Result(GuestCtx *c) {
    /* SceMsgDialogResult {int mode; int result; int buttonId; ...} */
    if (ARG(0)) { W32(c, ARG(0) + 4, 0); W32(c, ARG(0) + 8, 1); }   /* OK / YES */
    RET(0);
}
static void nc_Result(GuestCtx *c) { if (ARG(0)) W32(c, ARG(0), 1); RET(0); }   /* USER_CANCELED */
static void tr_Result(GuestCtx *c) { if (ARG(0)) W32(c, ARG(0), 0); RET(0); }
static void sd_SubStatus(GuestCtx *c) { sd_Status(c); }   /* RUNNING while the platform picker is open: the game checks SubStatus before GetResult, RET(2) made it auto-load the newest save behind the picker (fb s25_16) */

const RtExport rt_exports_core_stubs[] = {
    E(sceSysmoduleLoadModule, sm_Load), E(sceSysmoduleUnloadModule, ret0), E(sceSysmoduleIsLoaded, sm_IsLoaded),
    E(scePowerSetConfigurationMode, ret0), E(sceKernelSetGPO, ret0),
    E(sceScreenShotSetParam, ret0), E(sceScreenShotSetOverlayImage, ret0), E(sceScreenShotEnable, ret0),
    E(sceScreenShotDisable, ret0),
    E(sceAppUtilInit, au_Init), E(sceAppUtilShutdown, ret0), E(sceAppUtilSystemParamGetInt, au_SystemParamGetInt),
    E(sceAppUtilSaveDataDataSave, au_DataSave), E(sceAppUtilSaveDataSlotGetParam, au_SlotGetParam),
    E(sceAppUtilSaveDataSlotSetParam, au_SlotSetParam), E(sceAppUtilSaveDataDataRemove, au_DataRemove),
    E(sceAppUtilDrmOpen, ret0), E(sceAppUtilDrmClose, ret0),
    /* net */
    E(sceNetInit, ret0), E(sceNetTerm, ret0), E(sceNetErrnoLoc, net_ErrnoLoc), E(sceNetHtons, net_Htons), E(sceNetNtohs, net_Htons),
    E(sceNetInetPton, net_InetPton), E(sceNetSocket, net_fail), E(sceNetSocketClose, ret0), E(sceNetBind, net_fail),
    E(sceNetListen, net_fail), E(sceNetAccept, net_fail), E(sceNetConnect, net_fail), E(sceNetSend, net_fail),
    E(sceNetRecv, net_fail), E(sceNetSetsockopt, net_fail), E(sceNetResolverCreate, net_fail), E(sceNetResolverDestroy, ret0),
    E(sceNetResolverStartNtoa, net_fail), E(sceNetEpollCreate, net_fail), E(sceNetEpollControl, net_fail),
    E(sceNetEpollWait, net_fail), E(sceNetEpollDestroy, ret0),
    E(sceNetCtlInit, ret0), E(sceNetCtlTerm, ret0), E(sceNetCtlInetGetInfo, netctl_GetInfo),
    E(sceNetCtlInetRegisterCallback, netctl_Register), E(sceNetCtlInetUnregisterCallback, ret0),
    E(sceNetCtlAdhocRegisterCallback, netctl_Register), E(sceNetCtlAdhocUnregisterCallback, ret0),
    E(sceSslInit, ret0), E(sceSslTerm, ret0),
    E(sceHttpInit, ret0), E(sceHttpTerm, ret0), E(sceHttpCreateTemplate, http_fail), E(sceHttpDeleteTemplate, ret0),
    E(sceHttpCreateConnectionWithURL, http_fail), E(sceHttpDeleteConnection, ret0), E(sceHttpCreateRequestWithURL, http_fail),
    E(sceHttpDeleteRequest, ret0), E(sceHttpSendRequest, http_fail), E(sceHttpAbortRequest, ret0), E(sceHttpReadData, http_fail),
    E(sceHttpGetStatusCode, http_fail), E(sceHttpGetResponseContentLength, http_fail), E(sceHttpGetAllResponseHeaders, http_fail),
    E(sceHttpParseResponseHeader, http_fail), E(sceHttpAddRequestHeader, ret0), E(sceHttpSetAuthEnabled, ret0),
    E(sceHttpSetAutoRedirect, ret0), E(sceHttpSetConnectTimeOut, ret0), E(sceHttpSetSendTimeOut, ret0), E(sceHttpSetRecvTimeOut, ret0),
    E(sceHttpGetLastErrno, ret0), E(sceHttpsLoadCert, ret0), E(sceHttpsUnloadCert, ret0), E(sceHttpsEnableOption, ret0),
    E(sceHttpsDisableOption, ret0), E(sceHttpsGetSslError, ret0),
    /* np */
    E(sceNpInit, ret0), E(sceNpTerm, ret0), E(sceNpCheckCallback, ret0), E(sceNpManagerGetNpId, np_GetNpId),
    E(sceNpGetServiceState, np_GetServiceState), E(sceNpManagerGetContentRatingFlag, np_GetContentRating),
    E(sceNpBasicInit, ret0), E(sceNpBasicTerm, ret0), E(sceNpBasicRegisterHandler, ret0), E(sceNpBasicUnregisterHandler, ret0),
    E(sceNpBasicCheckCallback, ret0),
    E(sceNpActivityInit, ret0), E(sceNpActivityTerm, ret0), E(sceNpActivityPostStatus, np_fail),
    E(sceNpScoreInit, ret0), E(sceNpScoreTerm, ret0), E(sceNpScoreCreateTitleCtx, np_CreateCtx), E(sceNpScoreDeleteTitleCtx, ret0),
    E(sceNpScoreCreateRequest, np_CreateCtx), E(sceNpScoreDeleteRequest, ret0), E(sceNpScoreAbortRequest, ret0),
    E(sceNpScoreGetBoardInfo, np_fail), E(sceNpScoreRecordScore, np_fail), E(sceNpScoreGetRankingByRange, np_fail),
    E(sceNpScoreGetRankingByNpId, np_fail),
    E(sceNpTrophyInit, ret0), E(sceNpTrophyTerm, ret0), E(sceNpTrophyCreateContext, trophy_CreateContext),
    E(sceNpTrophyDestroyContext, ret0), E(sceNpTrophyCreateHandle, trophy_CreateHandle), E(sceNpTrophyDestroyHandle, ret0),
    E(sceNpTrophyAbortHandle, ret0), E(sceNpTrophyUnlockTrophy, trophy_Unlock),
    /* common dialog */
    E(sceCommonDialogUpdate, ret0), E(sceCommonDialogSetConfigParam, ret0),
    E(sceMsgDialogInit, msg_Init), E(sceMsgDialogGetStatus, msg_Status), E(sceMsgDialogGetResult, msg_Result), E(sceMsgDialogTerm, msg_Term),
    E(sceSaveDataDialogInit, sd_Init), E(sceSaveDataDialogGetStatus, sd_Status), E(sceSaveDataDialogGetResult, sd_Result),
    E(sceSaveDataDialogTerm, sd_Term), E(sceSaveDataDialogAbort, sd_Abort), E(sceSaveDataDialogContinue, sd_Continue),
    E(sceSaveDataDialogFinish, ret0), E(sceSaveDataDialogSubClose, ret0), E(sceSaveDataDialogGetSubStatus, sd_SubStatus),
    E(sceNetCheckDialogInit, nc_Init), E(sceNetCheckDialogGetStatus, nc_Status), E(sceNetCheckDialogGetResult, nc_Result),
    E(sceNetCheckDialogTerm, nc_Term), E(sceNetCheckDialogAbort, ret0),
    E(sceNpTrophySetupDialogInit, tr_Init), E(sceNpTrophySetupDialogGetStatus, tr_Status),
    E(sceNpTrophySetupDialogGetResult, tr_Result), E(sceNpTrophySetupDialogTerm, tr_Term),
    { 0, 0, 0 }
};
