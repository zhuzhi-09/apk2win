# x86_64 without virtualization: translator prototype & Android 16 verification

Question: wkernel runs arm64 Android and translates *everything* (bionic, ART, framework,
apps) with dynarmic. Would an x86_64 Android, run in Windows user mode without
virtualization, be faster?

The code cannot run completely untranslated: a Linux `syscall` instruction would enter the
NT kernel, and Linux puts TLS in `fs` (bionic) and `gs` (ART on x86_64), while Windows owns
`gs`. So `dbt.cpp` is an x86-to-x86 translator. It copies basic blocks into per-module nearby
code cache slabs (±1.25 GiB for direct RIP-relative patching) and rewrites:

- `syscall`: exit to the host, which emulates the Linux call;
- `fs:` / `gs:` operands: read from dedicated Windows TEB TLS slots (`gs:[0x1480 + slot*8]`);
- rip-relative operands: re-targeted in-place via 32-bit displacement;
- branches: direct ones link to translated targets; indirect `call`/`jmp` use a 4-entry
  macro-fused `cmp+jne` direct-jump PIC falling back to a per-thread 64K hash table; `ret`
  uses a macro-fused `cmp+jne` TEB shadow return cache.

The guest's full extended state (`xsave`, including upper ymm/zmm halves) is saved on every
exit to the host.

## 1. x86_64 Benchmark (`bench.c`, static bionic vs native Windows vs dynarmic arm64)

Best of 5 reps per phase, in ms. All produce the same checksums (`sink 222275385761256196`).

| phase  | native Windows | dbt x86_64 (v2, MT+dynlink) | dynarmic arm64 (bionic) |
|--------|---------------:|----------------------------:|------------------------:|
| sieve  | 5.5  | 6.6       | 28.3 |
| calls  | 79.7 | 73–85     | 172–178 |
| qsort  | 32.3 | 24.9 *    | 54 |
| memory | 15.9 | 6.7 *     | 39 |
| hash   | 17.9 | 22.7      | 87 |
| tls    | 36.1 | 38–46     | 97 |
| total  | 187.4 | 184–222 (0.88–1.01x across 5 runs) | 475–488 |

\* bionic's x86_64 `qsort` and string routines beat the MSVC CRT here, so these two phases
compare libcs, not the translator.

Translation cost: ~2.4–3.9 µs per block (including per-instruction host→guest RIP mapping for
signals and code-page write-protection tracking), against ~25–35 µs for dynarmic (M3.57).

## 2. Android 16 (API 36) `dalvikvm64` HelloArt verification

Running real Android 16 ART (`HelloArt.java`, `fib(30)=832040`) directly under `dbt.exe`:

| mode | `fib(30)` time | blocks translated | x86dbt translation | `jit_inval` |
|------|---------------:|------------------:|-------------------:|------------:|
| interpreter (`-Xusejit:false`) | 56–61 ms | 61,465 | 171 ms (2.78 µs/blk) | 0 |
| ART JIT (`-Xusejit:true -Xjitthreshold:100`) | **8 ms** | 77,854 | 215 ms (2.76 µs/blk) | 29 |

Verified: ART `gs:` thread pointer, Signal Catcher (`rt_sigtimedwait` + `tgkill`), GC threads,
dual-mapped `memfd` `JitCodeCache`, and VEH write-protection invalidation.

## 3. ARM64 translation: Digitalis (Berberis) + x86dbt vs wkernel/dynarmic (same binary)

Same static arm64 binary (`bench-aarch64-musl`, compiled without Scudo ARM64 TBI pointer
tagging) run under both translators:

| phase  | wkernel / dynarmic | Berberis + x86dbt |
|--------|-------------------:|------------------:|
| sieve  | 28.3 ms | 23.9–35.5 ms |
| calls  | 195.2 ms | 114.6–175.0 ms |
| qsort  | 297.7 ms | 357.6–575.9 ms |
| memory | 331.4 ms | 302.8–363.5 ms |
| hash   | 113.0 ms | 197.1–204.4 ms |
| tls    | 107.2 ms | 180.6–206.4 ms |
| total  | **1072.9 ms** | **908–1560 ms** |

Measured overhead breakdown on `bench-aarch64-musl` under Berberis + x86dbt:
- Page-level fine-grained invalidation reduced re-translation from 778,696 blocks (1,220 ms)
  down to **47,087 blocks (208.6 ms)**.
- `jit_inval`: **1,130** invalidations taking **108.0 ms** (~95 µs/inval, dominated by linear
  64K `TABLE` scan per invalidation; startup/first-rep only, zero steady-state cost).
- **Dynamic arm64 (`bench-aarch64-dyn`) finding**: on the current Android 16 base (`36.0`,
  `x86_64-36_r02.zip`) rootfs, Digitalis `16arm64_qpr2` (`36.1`) crashes in `arm64/linker64`
  (`ScopedTrace`, `si_addr=0xfab`) due to a real AOSP 36.0 vs 36.1 QPR2 ABI mismatch:
  `offsetof(pthread_internal_t, bionic_tls)` is `0x2f8` in `36.0` x86_64 `linker64`
  (`__init_bionic_tls_ptrs+0xf`), while `16arm64_qpr2` `arm64/linker64` reads `0x300`
  (`__libc_init_main_thread_late+0x1c`). Dynamic arm64 benchmarking with Digitalis's proxied
  `libc` requires an Android 16 QPR2 (`android-36.1`) rootfs.
- **Static bionic arm64 (`bench-aarch64`) finding**: NDK 30 static `libc.a` (Scudo) hardcodes
  ARM64 TBI pointer tagging (`orr x11, x0, #0x200000000000000`), which Berberis does not mask
  in software.

## Build and run

    # Build dbt.exe, bench-x86_64, bench-aarch64, bench-aarch64-dyn, bench-aarch64-musl, bench-native.exe, hello.jar
    powershell -File experiments\x86dbt\build.ps1

    # Full regression (5-run bench <= 1.30x native, /system/bin/sh, test_features, dalvikvm64 interp+JIT, Berberis)
    powershell -File experiments\x86dbt\regress.ps1

    # Manual Android 16 dalvikvm64 HelloArt (JIT):
    experiments\x86dbt\out\dbt.exe --stats --rootfs android-rootfs-x86_64 ^
      /apex/com.android.art/bin/dalvikvm64 ^
      -Xbootclasspath:/apex/com.android.art/javalib/core-oj.jar:/apex/com.android.art/javalib/core-libart.jar:/apex/com.android.art/javalib/okhttp.jar:/apex/com.android.art/javalib/bouncycastle.jar:/apex/com.android.art/javalib/apache-xml.jar:/apex/com.android.i18n/javalib/core-icu4j.jar:/apex/com.android.conscrypt/javalib/conscrypt.jar ^
      -Xnoimage-dex2oat -Xusejit:true -Xjitthreshold:100 -cp /data/local/tmp/hello.jar HelloArt

    # Manual Digitalis Berberis run:
    experiments\x86dbt\out\dbt.exe --stats --rootfs android-rootfs-x86_64 ^
      /system/bin/berberis_program_runner_arm64 /data/local/tmp/bench-aarch64-musl
