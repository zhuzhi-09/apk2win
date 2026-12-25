# x86_64 Linux and Android 16 on Windows without virtualization

The measurements below are from December 2026, from the time when this began as a feasibility test.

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

### Dynamic arm64, the case real apps hit

`bench-aarch64-dyn` (libc proxied to the x86_64 one by Digitalis) against the static bionic
build under wkernel, same machine and session, 2026-12-23. Range of 5 runs (3 for dynarmic):

| phase  | wkernel / dynarmic (static bionic) | Berberis + x86dbt (dynamic bionic) |
|--------|-------------------:|------------------:|
| sieve  | 28.5–28.9 ms | 21.5–22.0 ms |
| calls  | 177–189 ms | 111–115 ms |
| qsort  | 55.6–57.4 ms | 93.6–96.2 ms |
| memory | 40.4–43.5 ms | 27.9–28.9 ms |
| hash   | 95.4–104 ms | 70.6–83.6 ms |
| tls    | 101–102 ms | 119–121 ms |
| total  | **500–515 ms** | **449–464 ms** |

So arm64 app code runs at about the speed it has today: compute and calls are faster, `qsort`
(proxied libc calling back into arm64 code) and TLS are slower. An earlier run of the same test
gave 663 ms; the cause of the difference was not looked into.

### Static musl, same binary on both sides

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
- **Digitalis `16arm64_qpr2` needs an Android 16 QPR2 (`36.1`) rootfs.** On `36.0` its
  `arm64/linker64` crashes (`si_addr=0xfab`): `offsetof(pthread_internal_t, bionic_tls)` is
  `0x2f8` in the `36.0` x86_64 `linker64`, while Digitalis reads `0x300`. There is no AOSP
  `default` 36.1 image, so the rootfs comes from the `google_apis` one (see Rootfs below).
- **Static bionic arm64 (`bench-aarch64`) finding**: NDK 30 static `libc.a` (Scudo) hardcodes
  ARM64 TBI pointer tagging (`orr x11, x0, #0x200000000000000`), which Berberis does not mask
  in software.

## 4. Ubuntu x86_64

`.\ubuntu-x86.ps1` starts an interactive Ubuntu 24.04 bash. Same Ubuntu release and script
(`ubuntu-bench.ps1`) as the arm64 one under wkernel, 2026-12-23, best of 3 runs in ms:

| | x86_64, x86dbt | arm64, wkernel | |
|---|---:|---:|---:|
| bash loop, 300k steps | 1239 | 3227 | 2.6x |
| perl loop, 3M steps | 190 | 674 | 3.5x |
| perl regex over 400k lines | 132 | 514 | 3.9x |
| sha256sum 64 MB | 112 | 701 | 6.3x |
| gzip 8 MB of text | 274 | 716 | 2.6x |
| sort 400k lines | 306 | 1108 | 3.6x |
| awk over 400k lines | 95 | 337 | 3.6x |
| grep over 400k lines | 54 | 175 | 3.2x |
| start one program | 27 | 55 | 2.1x |
| 20 forks | 240 | 620 | 2.6x |
| find /usr | 219 | 399 | 1.8x |

Processes (`linux_proc.inc`):
- `fork` is `RtlCloneUserProcess`, an undocumented ntdll call: the kernel clones the address
  space copy-on-write. Memory, inherited handles and translated code are all there in the
  child. About 4-6 ms including exit and wait in a bare test, 10-12 ms from bash.
- `execve` stays in the process and loads the new program. Most of the 27 ms to start one is
  translating ld.so and libc again; a translation cache on disk would help.
- What a cloned process lacks, and what is done about it: the console connection (attach on
  first use, 2 ms), `CreatePipe` (named pipes instead), the current directory handle
  (absolute paths, directory moved away from the rootfs).
- Pipes are asynchronous Windows pipes: on a synchronous one a waiting read blocks even a look at
  the pipe from another thread. A read waits with 0 bytes first, because Windows takes the size
  of a waiting read off the room that writers see.
- A stopped process is not suspended. Each thread stops itself where it holds no lock.

Memory shared between processes (`linux_mem.inc`): anonymous shared memory is a view of a
pagefile section. A `MAP_SHARED` file mapping is a copy whose changed pages go to the file on
msync, munmap, fork, execve and exit; two mappings do not see each other's writes before that.
Files in `/dev/shm` are the exception and really shared, which `shm_open`, `sem_open` and Python's
`multiprocessing` need. `WaitOnAddress` works within one process only, so futexes in shared memory
go through a table that all processes see.

- Winsock does not work in a cloned process either. The first process of a session owns all
  host sockets and the others reach it through a named pipe (`linux_net.inc`).
- Private mappings of system files are real copy-on-write views, shared by all processes
  (`map_file_view`). Placeholders allow page-granular addresses and offsets. Other files are read
  into private memory, because Windows does not let anybody shorten a mapped file.
- Page faults must be rare in guest code: Windows writes the exception record right below rsp,
  over the 128-byte red zone of the System V ABI. So memory is committed up front, except for
  very large reservations.

`apt install` works, and so do pseudo terminals (`linux_pty.inc`), owners and modes of files (kept in NTFS
extended attributes), edge-triggered `epoll`, `inotify`, `signalfd`, named pipes, abstract Unix sockets with
descriptors passed over them, and IPv4 multicast. `HANDOFF.md` says where each of them still differs from Linux.

## Android 16

The whole system runs: init's work is done by `android-init.c`, then come Android's own `servicemanager`,
`surfaceflinger`, `zygote`, `system_server`, the launcher and applications. The first process of the session
is the binder driver (`linux_binder.inc`) and owns the sockets. A helper process (`dbt.exe --display`) has the
windows, Direct3D 11 through ANGLE, sound, the input method and the clipboard. Each application gets a virtual
display of its own, whose pictures go to a Windows window or tab (`desktop/`, `linux_windows.inc`,
`linux_tabs.inc`). `linux_android.inc` writes the system properties.

    powershell -File experiments\x86dbt\install.ps1    # after build.ps1: puts our parts into the rootfs
    powershell -File experiments\x86dbt\android.ps1    # starts it; about 16 s to the home screen here
    powershell -File experiments\x86dbt\network.ps1    # shared, nat or bridge

## Rootfs

    python tools\fetch-android16-x86_64.py --extract-system-img
    python tools\extract-android16-rootfs.py

Users download the image from Google themselves; it is never committed or redistributed. The
extract script maps Google's module names (`com.google.android.art`) to the AOSP mount points,
deletes Google's closed-source ARM translator (`libndk_translation*` and its arm libraries), and
points `ro.dalvik.vm.native.bridge` in `build.prop` at Digitalis.

## Build and run

Tool locations are in `tools\paths.json`.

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
