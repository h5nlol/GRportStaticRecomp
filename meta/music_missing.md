# Missing Area Background Music — Root Cause Analysis

## Summary / Root Cause

**Single root cause:** `sceAudioOutGetAdopt()` in `runtime/media/audio_out.inc.c:211` returns **`0`** instead of **`1`**, with an inverted comment:

```c
static void ao_GetAdopt(GuestCtx *c) { RET(0); }   /* 0: this application is not displaced by system BGM */
```

On PS Vita (`psp2/audioout.h:163-171`), `sceAudioOutGetAdopt(SceAudioOutPortType type)` returns:
- **`1`** when the port type **is adopted** by the application (audio is allowed to play; **not** displaced by system/user BGM),
- **`0`** when the port type is **not adopted** (displaced by system BGM, e.g. the user is playing music in the Vita Music app — games are expected to mute their own BGM),
- `< 0` (`SCE_AUDIO_OUT_ERROR_INVALID_PORT_TYPE = 0x8026000A`) on an invalid port type.

Because `ao_GetAdopt` returns `0`, Gravity Rush's `sndx` sound engine believes system BGM has taken over `SCE_AUDIO_OUT_PORT_TYPE_BGM` (`1`) and **forces the volume of every BGM instance to `0`** while still streaming and decoding it normally. SFX, voices, and MP4 cutscene audio are unaffected because they do not set the `sndx` user-BGM-overrideable flag.

---

## End-to-End Evidence

### 1. Game code (`meta/decomp/`)

1. **BGM slots mark themselves as BGM (`+0x14 = 1`):**
   - `FUN_8114a13a` (`0x8114a13a`, `meta/decomp/decomp_004.c:60762-60772`) initializes the 4 BGM player slots at `DAT_81689a80` (stride `0x20`) with `*(uint8_t *)(slot + 0x18) = 1` (offset `+0x14` from the embedded sub-struct at `slot + 4`).
2. **BGM playback sets flag bit 2 (`0x04`) when creating `sndx` instances:**
   - `FUN_81149ec6` (`playBgm`, `decomp_004.c:60435`) -> `FUN_8116420a` (`0x8116420a`, `decomp_005.c:25433-25437`), as well as `FUN_81164152` (`decomp_005.c:25376-25380`), `FUN_81163fac` (`decomp_005.c:25232-25236`), and `FUN_81164314` (`decomp_005.c:25502-25506`):
     ```c
     uVar2 = 2;
     if (*(char *)(param_4 + 0x14) != '\0') {
       uVar2 = 6;   // 0x02 | 0x04 -> sets bit 2 (BGM / system-BGM muteable)
     }
     iVar1 = FUN_81255ba8(local_30, local_2c, uVar2);
     ```
   - Non-BGM callers (SFX and voices, `decomp_005.c:24714, 24729, 24915, 24924, 25067, 25077, 25152, 25167`) pass `0` or `2` (bit 2 clear).
   - `FUN_81255ba8` (`0x81255ba8`) -> `FUN_812552c2` (`0x812552c2`, `decomp_009.c:32691, 33075`) copies `(param_5 & 4) != 0` into `*(bool *)(instance + 0x92)`.
3. **`sndx` polls `sceAudioOutGetAdopt(1)` every tick:**
   - At init, `FUN_812525dc` (`0x812525dc`, `decomp_009.c:29896`) initializes `*(uint32_t *)(DAT_8159b040 + 0x308)` (`puVar2[0xc2]`) to `1` (adopted).
   - Every tick, `FUN_812542dc` (`0x812542dc`, `decomp_009.c:31630-31635`) calls `FUN_81266e14` (`0x81266e14`, `decomp_009.c:50414-50421`):
     ```c
     bool FUN_81266e14(void) {
       int iVar1 = sceAudioOutGetAdopt(1);   // SCE_AUDIO_OUT_PORT_TYPE_BGM
       return iVar1 != 0;
     }
     ```
     and writes `(uint)(iVar4 != 0)` to `*(uint32_t *)(DAT_8159b040 + 0x308)`. Because `ao_GetAdopt` returns `0`, this flag flips to **`0`** on the first tick.
4. **All 6 `sndx` volume-calculation sites mute instances with `+0x92 != 0` when `*(DAT_8159b040 + 0x308) == 0`:**
   - `FUN_812529ae` (`0x812529ae`, `decomp_009.c:30195-30207`)
   - `FUN_8125326c` (`0x8125326c`, `decomp_009.c:30936-30967` and `31299-31330`)
   - `FUN_812542dc` (`0x812542dc`, `decomp_009.c:31724-31754`)
   - `FUN_812549d8` (`0x812549d8`, `decomp_009.c:32102-32132`)
   - `FUN_812552c2` (`0x812552c2`, `decomp_009.c:32852-32882`)
   - In each site, `FUN_81264614()` (`0x81264614`, `decomp_009.c:47869-47873`) returns `*(int *)(DAT_8159b4bc + 0x120)` (zero-initialized in `decomp_009.c:48789-48792`, meaning auto/follow system adopt state). When `FUN_81264614() == 0` and `*(int *)(DAT_8159b040 + 0x308) == 0`, the computed gain `iVar4` is forced to **`0`** and passed to `FUN_812567de(voice, 3, 0)`.

### 2. Why SFX, voices, and cutscenes still play

- **SFX / voices:** Created with flags `0` or `2` (`instance + 0x92 == 0`), so all 6 volume paths bypass the `DAT_8159b040 + 0x308` check.
- **Cutscene videos (MP4/AAC):** `avPlayer` decodes AAC via `SceAudiodecUser` (`0x1005`) and outputs directly to its own `SceAudio` port 1 (`FUN_81049232`/`FUN_810492e0`, `decomp_001.c:6343, 6421`), never touching `sndx` or `sceAudioOutGetAdopt`.

### 3. Game music assets & streaming path (verified working)

- **Archive contents (`ux0/app/PCSA00011/Gravite.psarc`):** 100 BGM entries (50 pairs) under `sxd/bgm*.sxd1` + `sxd/bgm*.sxd2` (`bgm01`–`bgm40`, variants like `bgm15_2`, `bgm_gameover`), out of 304 total `sxd/` files. Each `.sxd1` is a 272-byte SXDF header (`REQD`, `NAME`, `WAVE` chunks describing 48 kHz stereo ATRAC9); the paired `.sxd2` holds 1.2–3.7 MB of ATRAC9 stream data.
- **Streaming & decode imports:** The game does **not** import `SceNgs`, `SceSas`, or `SceAtrac` (verified in `meta/imports.json`; all audio/FIOS2 imports are implemented). It uses Sony's internal `sndx` software mixer (`sndx_audioout_psp2.c`):
  - `GraviteMain` loads `.sxd1` via `sceFiosFileGetSizeSync` + `sceFiosFHOpen` / `sceFiosFHRead`.
  - `sndx_stream_schedule_thread` (`0x81263381`) opens and streams `.sxd2` via `sceFiosFileGetSizeSync`, `sceFiosFHOpen`, `sceFiosFHRead` / `sceFiosFHPread`, `sceFiosOpWait` / `sceFiosOpGetError` / `sceFiosOpDelete` / `sceFiosFHClose` (`decomp_000.c:3940-4120`).
  - `sndx_out_thread` (`0x81266e29` -> `FUN_81266e3c`, `decomp_009.c:50445`) decodes ATRAC9 via `sceAudiodecCreateDecoder(type=0x1003)` + `sceAudiodecDecode`, mixes all `sndx` voices in software, and writes to `SCE_AUDIO_OUT_PORT_TYPE_MAIN` (port 0, 256 samples, 48 kHz stereo) via `sceAudioOutOutput`.
- **Log confirmation (`meta/tester/fb_1130*/phone_log.log`, `s25_log2.log`, `s25_log6.log`):**
  - BGM files open and stream with zero errors:
    - `fb_1130/phone_log.log:2432-2446`: `fios open /arc0/sxd/bgm01.sxd1 -> fh 49 (archive, 272 bytes)`, `fios open /arc0/sxd/bgm01.sxd2 -> fh 49 (archive, 2886112 bytes)`, `audiodec: decoder 16384 type 0x1003 created`
    - `fb_1130/phone_log.log:4036-4040`: `fios open /arc0/sxd/bgm12.sxd1 -> fh 40 (archive, 272 bytes)`, `fios open /arc0/sxd/bgm12.sxd2 -> fh 40 (archive, 2738720 bytes)`
    - `s25_log6.log`: also loads `bgm05`, `bgm23`, `bgm36`, `bgm38`, `bgm39`.
  - **0 `UNIMPL` warnings** and **0 `audiodec` / ATRAC9 decode errors** across all checked tester logs; `sndx_out_thread` runs continuously at ~2–4% CPU calling `sceAudiodecDecode` and `sceAudioOutOutput`.

---

## Desktop (Windows) Impact

**Yes — the Windows desktop build has the exact same bug.** Both Windows (`grport.exe`) and Android (`libgravityport*.so`) compile the same `runtime/media/media_all.c` -> `runtime/media/audio_out.inc.c` (`ao_GetAdopt`). `build_media/data/runtime.log` shows the same `sndx_out_thread` opening port 0 and creating ATRAC9 (`0x1003`) decoders while `ao_GetAdopt` returns `0`.

---

## Concrete Fix

In **`runtime/media/audio_out.inc.c`** at line **211**, change `ao_GetAdopt` (`sceAudioOutGetAdopt`) to validate the port type and return **`1`** (adopted):

```c
static void ao_GetAdopt(GuestCtx *c) {
    int type = (int)ARG(0);
    if (type < 0 || type > 2) { RET(0x8026000A); return; }   /* SCE_AUDIO_OUT_ERROR_INVALID_PORT_TYPE */
    RET(1);   /* 1: port type is adopted by this app (not displaced by system BGM) */
}
```

No other runtime, FIOS2, ATRAC9, or generated-code changes are needed. Rebuilding `rt_media` (and relinking the Android `.so` libs / Windows `grport.exe`) fixes BGM on both Android and Windows.
