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

| phase  | native Windows | dbt x86_64 | dynarmic arm64 |
|--------|---------------:|-----------:|---------------:|
| sieve  | 5.3  | 6.2       | 28.3 |
| calls  | 78   | 89–107    | 172–178 |
| qsort  | 32   | 22.5 *    | 54 |
| memory | 15.2 | 6.6 *     | 39 |
| hash   | 17.5 | 22.5      | 87 |
| tls    | 35   | 41–43     | 97 |
| total  | 183  | 191–206   | 475–488 |

\* bionic's x86_64 `qsort` and string routines beat the MSVC CRT here, so these two phases
compare libcs, not the translator.

Translation cost: about 1.6 µs per block, against about 25–35 µs for dynarmic (measured
during Android cold start, M3.57).

## Takeaways

- Steady state: the x86-to-x86 translator runs at 1.1–1.35x native. dynarmic runs this
  arm64 code at 2.2–5.3x native. Overall, about 2.4x faster than dynarmic on this test.
- Cold start: translation is about 20x cheaper per block. The roughly 700k blocks compiled
  in the Launcher3 -> Settings run would cost about 1 s instead of about 20 s.
- `calls` is the weakest phase: every `ret` becomes a table lookup, so the CPU's return
  stack buffer no longer predicts it. A shadow return stack would fix that.

## Not covered by this test

- Threads, signals, self-modifying or JIT code (ART's JIT would need write tracking),
  dynamic linking.
- ART's use of `gs`: it takes the same path as `fs`, but has not been run.
- arm64 app libraries would still need a translator (dynarmic as a native bridge) at
  today's speed.
- Syscall-heavy work: each syscall saves and restores the full state; not measured.

## Build and run

    powershell -File experiments\x86dbt\build.ps1
    experiments\x86dbt\out\dbt.exe experiments\x86dbt\out\bench-x86_64
    experiments\x86dbt\out\bench-native.exe
    copy experiments\x86dbt\out\bench-aarch64 android-rootfs\data\local\tmp\
    native\target\release\wkernel.exe --rootfs android-rootfs --cwd / /data/local/tmp/bench-aarch64
