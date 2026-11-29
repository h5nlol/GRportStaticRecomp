# Codegen speed (fp32 fast path, rt_lookup direct map) - 2026-11-28

## Review of the previous agent's work
- `runtime/guest_fp.h` at 08:28 was byte-identical to the committed version (a no-op rewrite); the real draft was `build_speed_guest_fp.new.h`
  (native-float fast path). Reviewed: correct in design; adopted.
- NOTE `runtime/guest_fp.h` is GENERATED: edit `recomp/test/fp/parts/20_float.h`, then `python recomp/test/fp/build_header.py`.
  The fast path now lives in `parts/20_float.h` (guest_fp.h regenerated; identical to the draft).

## Changes
1. fp32 fast path (`fp32_add/sub/mul/div/sqrt`): if both inputs are normal or +-0 (`fp32_fin`) compute with native float and return unless the
   result is denormal/min-exponent-tiny (`fp32_tiny`, where FZ flushes pre-rounding) -> else the exact old path (`*_slow`, double round trip).
   NaN/inf/denormal inputs always take the slow path; NaN results cannot occur on the fast path. sqrt fast path: positive normal only.
   Bit-identical to the old implementation (also holds for NEON `nf_*`, which call fp32_*).
2. `rt_lookup`/`rt_call` (runtime/core/rt_imports.c): direct-mapped table `(addr-0x81000000)>>1 -> 1+index into g_func_table`
   (uint32 entries, ~10 MB lazily committed calloc for the 5.2 MB code segment, first entry wins on duplicates); old open-addressed hash kept as fallback
   for addresses outside the segment. (The old lookup was already a hash, not a binary search.)
3. Other wins: inspected generated C (gen_006 f_8130199c etc.): flags are already lazy (ca/cb compare operands, dead flags eliminated by gcc),
   memory accesses have no bounds checks (mem + u32), so no cheap generator-level win was found; no translate.py change was made.

## gen/ and gen60s2/
Regeneration with the unchanged generator reproduces gen/ byte-identically (checked gen_000, gen_006, func_table.c, funcs.h; ~2 min), so the
existing patches and the GSPIN/GBARRIER spin-loop changes in recomp/translate.py are preserved and no regeneration was needed (both fixes are in
headers/runtime, picked up at compile time). gen60s2 uses the same generator + `--patches meta/patches_60fps.json --stage 2`; not rebuilt.

## Verification
- `recomp/test/fp32_fast/run.py 1000000000`: 1e9 random + 33^2 edge pairs x {fz,dn} x {add,sub,mul,div,sqrt} vs the old double-round-trip reference: 0 mismatches.
- `difftest.py insn` (thumb 744 pass), `insn --arm` (arm 1018 pass), `func --leaf-only --limit 1500`: 1080/1080 pass, 0 failures.
- `recomp/test/fp/fptest.py` (VFP/NEON vs unicorn): 35160/35160 cases pass.
- Full build in build_speed (gen -O2, RelWithDebInfo, gcc) OK; Continue-repro runs to 2700 frames at 30 fps, no UNIMPL/fatal.

## Measurement
- Desktop gameplay scenario (Continue repro, sampler, 40 s): guest code is ~0.1-0.15% of samples in both builds (30 fps vsync-capped,
  threads 70-94% in OS waits); old 68 vs new ~55 guest-function samples of ~47k = noise. Desktop cannot show the gain; the win is on the phone
  where the main thread is CPU bound.
- Microbench (fp32 mul+add+sub+div on random normal inputs, gcc -O2, 400M iterations): old 1.97 s -> new 1.30 s (1.5x), identical checksum.
- rt_lookup: not microbenchmarked (one dependent load instead of a hash probe loop).
Files: runtime/guest_fp.h (generated), recomp/test/fp/parts/20_float.h, runtime/core/rt_imports.c, recomp/test/fp32_fast/{fp32_fast_test.c,run.py}.
Tools: build_speed/prof.sh (sampler), build_speed/bench.
