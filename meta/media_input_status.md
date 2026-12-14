# media + input status (agent: media/input)

Build: part of the top-level CMake (libs rt_media, rt_input; aliases gr_media/gr_input). Verified: `cmake --build build` links grport.exe.
Standalone harness (no game boot): 
  cmake -S runtime/media/test -B <dir> -G Ninja -DCMAKE_C_COMPILER=gcc -DCMAKE_CXX_COMPILER=g++ && cmake --build <dir>
  media_test mp4|video|audio|aout|pvf|jpeg|input|at9 ... (see test_main.c header)

## Done (code in runtime/input, runtime/media)
- SceCtrl (Read/Peek Positive/Negative, sampling mode), SceTouch (front/back, ids, panel info, rear-touch regions), SceMotion
  (filter thread, state/sensor/basic orientation, reset/tilt/deadband). Smoke-tested only; axis/quaternion convention UNVERIFIED on
  device (knobs GR_MOTION_QUAT_MODE, GR_GYRO_INVERT, GR_GYRO_UNIT, GR_ACCEL_SIGN). See input/PLATFORM_NEEDS.md.
- SceAudio: ports, volume, blocking paced output, mixer -> one 48 kHz stereo stream. Pacing verified in harness (aout).
- SceAudiodec: ATRAC9 (type 0x1003, LibAtrac9) and AAC (0x1005, FDK-AAC). AAC verified bit-exact vs ffmpeg (lag-aligned).
  ATRAC9 compiled and wired but NOT yet tested with real data (no stream extracted from .sxd; sxd bank at 'WAVE' chunk holds
  config word + rate 48000; data chunk follows). CodecEngine = bump allocator.
- SceMp4 demuxer (own MP4 parser), SceVideodec/Avcdec (OpenH264 -> NV12 in guest buffer): 716/716 frames of ep0103.mp4 match ffmpeg
  (PSNR > 78 dB), PTS ascending, drain via DecodeStop works.
- SceJpeg (stb_image, RGBA, 16-aligned pitch), ScePvf (stb_truetype on game fonts from memory), SceScreenShot no-ops.
  Jpeg/PVF built, not exercised (no test run yet; CFF .otf support in stb untested).

## Unnamed SceMp4 NIDs
94E1305D, A870587F, CB91CEBC, D2871F1C, EFE299C9 = vtable slots 15..19 of the game's Mp4 player class (vtable 0x8151b0ac) after
JumpPTS/PTSToTime/TimeToPTS; each wrapper passes only the handle (+args). No caller found in the decomp, so they are logged stubs
returning 0 (registered as sceMp4_unk_<nid>). sceMp4 struct layouts (unit 0x38, stream info 0x158, PTS 90 kHz, duration ms) were
inferred from decomp_009.c and are documented in media/mp4.inc.c.

## Open / next
- Verify at runtime: sceMp4OpenFile path form (resolved via host file then Gravite.psarc suffix match), allocator/io structs ignored.
- Test ATRAC9 once the game reaches sound loading (log lines "audiodec: ..."); frame decode uses bytes-used from LibAtrac9.
- Video colour order: UV interleaved U first (GR_VDEC_NV21=1 swaps).
- PVF/JPEG test with harness commands pvf/jpeg.

## Hard-float ABI fix
Float args/returns now use c->vfp.f[] (s0..): scePvfSetResolution/SetEM/SetCharSize, PointToPixel/PixelToPoint H/V (float in s0, ints in r0/r1,
result in s0), sceMotionSetAngleThreshold/RotateYaw (arg s0), sceMotionGetAngleThreshold (returns s0). Audio volumes are ints; no other
float imports in media/input. Harness pvf command updated.

## Movie stall fix (ep00-01c intro movie, now plays to the end)
Root causes (all in runtime/media):
1. sceMp4GetNextUnit must PEEK, not consume: the game's demux thread retries it when it cannot allocate the AU buffer
   ("SKIP DATA" path); only sceMp4GetNextUnitData consumes (advances the stream). Previously AUs were dropped on retry.
2. sceAudiodecDecode used ctrl.inputEsSize as the AU size; that field is an OUTPUT (bytes consumed), the game never resets it, so
   every AU after the first was fed with the previous AU's length -> FDK parse errors 0x4002/0x4004 -> audio never advanced ->
   avPlayer queues filled ("mspace out of memory" spam = game's retry loop, harmless). Size now comes only from the
   GetNextUnitData history (16384 entries, addr -> size), falling back to maxEsSize.
Result (desktop, GR_AUTOTOUCH as in the task): movie decodes 4800/4800 AUs in real time (~30 fps, pts ascending, drain via
DecodeStop), AAC plays through sceAudioOut, game continues after ~273 s of run time to the first dialogue scene
("Meow! (The paw icon appears whenever touch controls are possible.)", frame_t300.0s.png) - text rendering via ScePvf works.
ATRAC9: decoding works for the first frames of each sound; "Failed to decode ATRAC9 data" (0x82000002) appears after 4/32 frames
(stream end/garbage read past data, game continues). Not investigated further.
Note: core's gheap logs one warning per failed AU allocation (thousands of lines) while the demux waits; consider rate-limiting.

## Round 3 (ATRAC9 fix, cleanup, input scripting)
- ATRAC9: the game advances its source pointer by ctrl.inputEsSize (+ a per-superframe pad it keeps itself). We reported the parsed
  bit length (br.Position/8), which can be shorter than the CBR frame; now reports the fixed frame size (superframeSize/framesInSuperframe)
  like the hardware decoder. (Verification: see run notes below.)
- Debug dumps removed from audiodec/videodec/vfs. core/mem.c: gheap OOM warning rate-limited (first 8, then every 1024th).
- Input scripting (runtime/input/input.c), env GR_INPUT_SCRIPT, ';'-separated, times in seconds on the log clock:
  press:T0-T1:CROSS+START | tap:T:x,y | swipe:T:x0,y0>x1,y1:dur | stick:T0-T1:lx,ly[,rx,ry] | gyro:T0-T1:gx,gy,gz[,ax,ay,az]
  Works on top of whatever plat_get_input returns (so also with GR_AUTOTOUCH).

## Round 4 (ATRAC9 fixed, input-scripted playthrough) - Nov 28
- ATRAC9 ROOT CAUSE: frames inside a superframe are packed back to back with variable length; the game (FUN_8134fc92, decomp_014.c) advances its
  source pointer by ctrl.inputEsSize per sceAudiodecDecode call (one FRAME per call), and adds its own ushort pad (struct+6) after the last frame
  of a superframe. inputEsSize must be the bytes the decoder consumed for THAT frame (parsed length), plus on the last frame of a superframe the
  unused tail of the fixed-size superframe (448 B here). The old fixed 112 B per frame and the old parsed length without tail both lost sync.
  outputPcmSize is ignored by the game (it counts 256 samples/decode itself); maxEsSize = min(superframe,1024).
  Also: if a frame starts a new superframe (superframe flag bit) while we think we are mid-superframe (game restarted a stream without
  ClearContext) libatrac9 returns 0x82000000 -> we resync (IndexInSuperframe=0) and retry once; the hardware decoder resyncs on that flag too.
  Result: 590 s desktop run (clean build, FAAD2) with ZERO "ATRAC9"/"Failed to decode" lines (before: one error at 86 s after 11798 frames;
  before that: error after 1 frame). Realtime cutscene audio should now work on the phone too.
- Input scripting works: GR_INPUT_SCRIPT taps (tap:T:0.9,0.9 every 6 s) advance the 'Meow' dialogue (paw icon) at ~285-320 s; the game then
  enters free-roam in the starting alley (Kat + cat) at ~320 s (frame_t320 in meta/shots run2). Use GR_DUMP_DIR=<own dir> for frame dumps:
  meta/shots is shared with other agents and frame_t* files there get deleted by them.
## Blockers found (by owner)
- core (threads/kernel/recomp): INTERMITTENT FULL HANG at ~317 s right after the Meow dialogue when the game loads demo ep01_01p / ComicDemo ep01_02c
  (log: fios open /arc0/lua/Game/Demo/ep01_01p.evb at 303 s). GraviteMain waits on hkSem (Havok job semaphore) forever; both HavokWorkerThreads
  stay 'running' with no import call for 80+ s (spinning in guest code at lr=814493a7 memcpy / 814496f5 fabsf region), SceGxmDisplayQueue
  stops ("last import clock"). Happened 2 of 3 runs with the script variant that stops tapping at 312 s; the run that kept tapping until 400 s
  passed. Suspect a guest spin-wait on plain loads (LD32 is a plain memcpy load, the C compiler at -O1 may hoist it out of a loop with no
  calls) or a missing barrier/exclusive; fix would be in guest.h (relaxed-atomic/volatile loads) => full gen rebuild. Not fixed (out of media scope).
- gxm: none seen blocking in the alley; frames look right (lit scene, character models). 30 fps with gen (not 60).
- Input mapping (other agent): R1/stick behaviour not verified here.
- Scripted gameplay verified (run5, 430 s, taps to 400 s + stick:335-350:128,0 forward, stick right, press R1): Kat runs through the alley, climbs
  crates/stairs, camera follows; stick works. Hang did not occur in this run (so the Havok hang is intermittent). Float/R1 effect not conclusive
  in the frames (character was blocked by crates); frames: build_media/shots/frame_t3*.png. 0 ATRAC9 lines in the log.

## Choppy audio in all modes (2026-11-29, audio_out.inc.c)
**Root cause (from phone_log.log):** `AAudio stream: ... burst 960 frames, perf mode 10` (NONE) instead of the usual `burst 96/192, perf mode 12` (LOW_LATENCY) of every earlier log: on that run the device refused the low-latency path and calls back with 960 frames. Our port queue allowed at most 2 grains = 512 frames (grain 256, "one pending grain" like the Vita), so every callback found < 960 frames queued and zero-filled the rest = constant dropouts, independent of fps mode. (Pacing change / locks / ADPF not involved: sndx thread cpu 1-3 %, blocked in sceAudioOutOutput 97 % as designed.) The desktop SDL callback (512) was exactly at the limit.
**Fix:** the queue depth now follows the device: `sceAudioOutOutput` blocks while count > len + largest callback size seen (ring +8192 frames); latency grows by one device callback (20 ms) only. Underrun counter + per-5 s log line `audio: N callbacks (F frames) in ... ms, U port underruns` (queued < callback size) to verify on the phone; U should be ~0 (a few at port start). Not changed: AAudio setup (could request low latency again but the OS decides).
Note: check with the tester whether another audio route (bluetooth, screen recording, other app) was active on that run; with perf mode 10 latency is higher but audio is now continuous.
