# Havok hang (A) and Havok CPU burn (B) - root cause and fix (2026-11-28)

## Root cause
Guest spin-waits compiled by gcc/clang into infinite loops. Guest code `L: ldrsb r0,[r1,#0x20]; cmp r0,#2; bne L` (Havok job
completion wait, inside FUN_8130199c) is a call-free loop of plain loads (`LD8` = memcpy), so the C compiler hoisted the
load out of the loop and emitted `if (x != 2) for(;;);` (`jmp .` in the disassembly). The worker that reached it never
returned, the other worker spun in the lock-free semaphore (FUN_812833fe: `ldrex; cmp #0; ble L; sub; strex`), GraviteMain
waited on hkSem forever and the display stopped.
Reproduction (fast, deterministic, no 300 s script): copy `build/data/save` into a data dir and use
`GR_AUTOTOUCH="38-42/1.0:0.19,0.72"` (Continue on the title card; needs a build with the Savedata dialog fix, e.g. build_core).
Baseline build hung 3 of 3 times within ~70 s of loading the save.
Evidence: external sampler (build_hang/tools/sampler.c: suspend + GetThreadContext every 5 ms, resolve RIP with nm via
tools/resolve.py) showed one thread with 100% of samples at a single address (`jmp .` inside f_8130199c) and the other
at 3 addresses in f_812833fe.
Phone (B): same guest loops were not hoisted there but spun at full speed: each worker 65% "guest code" = idle spin
in f_812833fe / f_8130199c (+35% hkSem wait), matching the PERF lines in s25_log2.log.

## Fix
- recomp/translate.py: every backward branch whose loop body (linear region) contains a memory load and no call/import
  is emitted as `{ GSPIN(spin); goto L; }` (loop without stores) or `{ GBARRIER(); goto L; }` (with stores).
  ~1700 loops in gen. Loops that call anything are untouched.
- runtime/guest.h: `GBARRIER()` = compiler memory barrier (forces the loads to be re-issued every iteration);
  `GSPIN(s)` = barrier + counter, every 1024 iterations calls `rt_spin_wait(level)`; `GYIELD()` for ARM YIELD/WFE
  (previously nops, now emitted by recomp/ops_int.py).
- runtime/core/kernel.c `rt_spin_wait`: levels <64 (65k iterations) free; then SwitchToThread/sched_yield; after ~2M
  iterations (several ms of pure spinning = idle worker) 100 us high-res timer wait (Windows) / 50 us nanosleep (POSIX).
  Cuts the idle Havok worker burn, frees cores/little cores for GraviteMain/DrawThread on the phone.
- runtime/rt_stub.c: stub `rt_spin_wait` for the difftest harness.
- gen/ and gen60s2/ regenerated (python recomp/main.py ...; gen60s2 with `--patches meta/patches_60fps.json --stage 2`).

## Verification
- Desktop, build_hang/fix (gen, -O2), same save-load scenario + scripted stick/CROSS (soak.sh), 6 runs, 3 in parallel:
  A1-A3 ran 400-480 s, B1-B3 420 s, all kept presenting frames to the end (last present line within 10-20 s of end,
  25-30 fps while 3 instances share the GPU), zero hangs (baseline: 3/3 hangs within ~70 s). Results: build_hang/soak_results.txt.
- Havok worker CPU (sampler, same scene, 25 s window, 5 ms samples): before = both workers ~65% of samples in guest code
  (f_8130199c / f_812833fe), 34% waiting; after = workers 91-100% in OS waits, 0% in the two spin functions; fps unchanged
  (30, vsync-capped in gen), i.e. ~1.3 cores of pure spin burn removed.
- recomp difftests: `difftest.py insn` and `insn --arm`: 0 failures (thumb 744 pass, arm 1018 pass, rest skipped by unicorn);
  `func --leaf-only --limit 1500` (against build_hang/gen_t): 1080/1080 functions pass.
## Notes
- The hang was NOT a lost kernel wakeup and not NEON/VFP: check (3) of the brief was negative (sema signal/wait behaved).
- The test exe was linked with build_gxm/librt_gxm.a (runtime/gxm was mid-edit and did not compile); core/media/input/gen are fresh.
- NPC/city/draw-bound slowness (s25_log4: DrawThread 69%, Havok ~1%) is sceGxmDraw in runtime/gxm, not guest code; no further
  codegen change was made. Candidates if guest code shows up later: fp32 add/sub/mul via native float with a normal-input
  fast path (currently double round trip + FZ checks per op, guest_fp.h fp32_*), direct-mapped rt_lookup table.
- Tools: build_hang/tools/{sampler.c,resolve.py,getpid.ps1}, prof.sh, soak.sh (external sampling profiler for Windows).
