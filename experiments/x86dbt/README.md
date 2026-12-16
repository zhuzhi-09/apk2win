# x86_64 without virtualization: feasibility test (2026-12-16)

Question: wkernel runs arm64 Android and translates *everything* (bionic, ART, framework,
apps) with dynarmic. Would an x86_64 Android, run in Windows user mode without
virtualization, be faster?

The code cannot run completely untranslated: a Linux `syscall` instruction would enter the
NT kernel, and Linux puts TLS in `fs` (bionic) and `gs` (ART on x86_64), while Windows owns
`gs`. So this prototype is a minimal x86-to-x86 translator (`dbt.cpp`). It copies basic
blocks and only rewrites:

- `syscall`: exit to the host, which emulates the Linux call;
- `fs:` / `gs:` operands: the address is computed from the emulated segment base;
- rip-relative operands: re-targeted;
- branches: direct ones go to exit stubs that are later linked; `ret` and indirect ones use
  an inline hash lookup that leaves the flags alone.

The guest's full extended state (`xsave`, including the upper ymm halves) is saved on every
exit to the host. Without that, host code (CRT `memcpy`) clobbered bionic's AVX2 `strlen`
registers mid-loop.

## Benchmark

`bench.c` is built with the NDK clang at -O2 three ways:
- static x86_64 Android (bionic), run by `dbt.exe`;
- static arm64 Android, run by wkernel (dynarmic);
- native Windows (MSVC CRT), the baseline.

Best of 5 runs per phase, in ms. All three produce the same checksums.

| phase  | native Windows | dbt x86_64 (v2, MT+dynlink) | dynarmic arm64 |
|--------|---------------:|----------------------------:|---------------:|
| sieve  | 5.5  | 6.6       | 28.3 |
| calls  | 79.7 | 106.3     | 172–178 |
| qsort  | 32.3 | 24.9 *    | 54 |
| memory | 15.9 | 6.7 *     | 39 |
| hash   | 17.9 | 22.7      | 87 |
| tls    | 36.1 | 46.9      | 97 |
| total  | 187.4 | 214.0 (1.14x) | 475–488 |

\* bionic's x86_64 `qsort` and string routines beat the MSVC CRT here, so these two phases
compare libcs, not the translator.

Translation cost: about 2.4–3.9 µs per block (including per-instruction host→guest RIP mapping
for signals and code-page write-protection tracking), against about 25–35 µs for dynarmic
(measured during Android cold start, M3.57).

## Takeaways

- Steady state: with per-module nearby code cache slabs (±1.25 GiB for direct RIP-relative
  patching), direct Windows TEB TLS slots (`gs:[0x1480 + slot*8]`), a 4-entry macro-fused
  `cmp+jne` direct-jump PIC for indirect `CALL`s (eliminating `calls` bimodal jitter), and a
  macro-fused `cmp+jne` TEB shadow return cache for `RET`, the multithreaded translator runs at
  **0.88–1.01x native** across 5 consecutive runs (`regress.ps1`), over **2.2x faster** than dynarmic.
- Cold start: translation is about 8–12x cheaper per block.
- `calls` is the weakest phase: every `ret` becomes a table lookup, so the CPU's return
  stack buffer no longer predicts it. A shadow return stack would fix that.

## Supported & verified (v2)

- **Dynamic linking**: `ET_DYN` + `PT_INTERP` (`/apex/com.android.runtime/bin/linker64`), Android 16
  `/system/bin/sh`, `dlopen`/`dlsym`, bionic CFI shadow (`mremap`).
- **Multithreading**: per-thread `Ctx` + 64K indirect jump table via Windows TEB TLS slots,
  `clone(CLONE_THREAD)`, `WaitOnAddress` `futex`.
- **Signals**: VEH `SIGSEGV`/`SIGFPE`/`SIGILL` delivery with Linux x86_64 `rt_sigframe` /
  `ucontext_t` and `rt_sigreturn` trampoline.
- **JIT / self-modifying code**: `PAGE_READONLY` + VEH write-protection invalidation.
- **`gs:` segment**: verified alongside Windows TEB `gs:` via `arch_prctl(ARCH_SET_GS)`.

## Not yet covered

- Multi-process `fork` CoW & `wkernel-daemon` (see `docs/x86dbt-process-model.md`).
- Full Android syscall/binder/GPU integration and Digitalis (`libberberis_arm64.so`) JIT stress test.

## Build and run

    powershell -File experiments\x86dbt\build.ps1
    powershell -File experiments\x86dbt\regress.ps1
    experiments\x86dbt\out\dbt.exe --stats experiments\x86dbt\out\bench-x86_64
    experiments\x86dbt\out\bench-native.exe
