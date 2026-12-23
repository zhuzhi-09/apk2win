# x86dbt 进程模型与地址空间设计（Android 16 / API 36）

本文档定义 `wkernel` 转向 **x86_64 Android 16（API 36）+ 无虚拟化用户态翻译器（x86dbt）+ Digitalis（Berberis）arm64 原生桥接** 后的进程模型、`fork` 写时复制、内核状态跨进程共享方案以及虚拟地址空间布局。

---

## 1. 为什么采用「一个安卓进程 = 一个 Windows 进程」

在原 arm64 + dynarmic 方案中，客体访存全部经过软件地址转换，因此单个 Windows 进程可以容纳多个客体地址空间。

而在 x86dbt 方案中，翻译后的客体代码**直接读写宿主虚拟地址**（零软件 MMU 开销，这是稳态达到原生 1.1–1.35× 的核心前提）：

1. **地址空间独占**：每个 Android 进程（`zygote64`、`system_server`、各 App）都需要完整的、互不干扰的 47-bit 用户态虚拟地址空间（PIE 主程序、`linker64`、ART 4 GiB 以下压缩指针堆、Berberis 执行区、mmap 池）。
2. **故障与生命周期隔离**：一个 App 触发不可恢复的 `SIGSEGV`/OOM 只终止对应的 Windows 进程，不会拖垮 `zygote` 或其它应用。
3. **原生 OS 调度与 VEH**：每个 Windows 进程拥有独立的 Vectored Exception Handler（用于 ART 隐式空指针检查、栈溢出保护、JIT 写保护失效），以及独立的 Win32 线程调度和句柄表。

### 进程拓扑

```
┌──────────────────────────────────────────────────────────┐
│  wkernel-daemon.exe（常驻内核协调进程）                    │
│  - PID/TID/进程树、wait4、跨进程信号路由                  │
│  - Binder 驱动、Unix Socket 路由、SCM_RIGHTS 句柄中转     │
│  - /dev/__properties__ 只读共享区、/proc 全局视图         │
│  - 跨进程 futex、GPU/显示合成与输入分发                   │
└───────────────┬──────────────────────┬───────────────────┘
                │ Named Pipe + Shm     │ Named Pipe + Shm
        ┌───────▼────────┐     ┌───────▼────────┐
        │ wkernel-proc   │     │ wkernel-proc   │
        │ (zygote64)     │────▶│ (app process)  │
        │  x86dbt + VEH  │fork │  x86dbt + VEH  │
        │  本地 VMA/线程 │ CoW │  本地 VMA/线程 │
        └────────────────┘     └────────────────┘
```

- **`wkernel-daemon`**：维护跨进程内核状态，不执行任何客体指令。
- **`wkernel-proc`**：每个安卓进程对应一个实例，内置 x86dbt 翻译器、本地 VMA 管理、本地快速路径 syscall（内存、本地文件、进程内 futex、线程）。

---

## 2. `fork` 写时复制（Copy-on-Write）方案

> **2026-12-23 更新**：实测 `RtlCloneUserProcess`（NT 内核自带的写时复制进程克隆，无公开文档）可用：
> 克隆后的进程里内存、TLS、堆、线程、VEH、嵌套克隆都正常，一次 fork+exit+wait 约 4–6 ms，
> 翻译缓存一并继承。`experiments/x86dbt/linux_proc.inc` 已用它跑通 Ubuntu 的 bash。
> 本节下面基于 `FILE_MAP_COPY` 的方案保留作备选：如果将来某个 Windows 版本不再支持克隆，再实现它。
> 克隆进程缺的东西（控制台连接、`CreatePipe`、当前目录句柄）和处理办法见 README 第 4 节。
> 尚未验证：多线程的 ART（zygote）克隆，以及图形、binder 句柄的继承。

Windows 用户态不提供公开、稳定的 POSIX `fork()`（内核未文档化的进程克隆会破坏 CSRSS/Win32/CRT 状态）。本方案完全基于公开 Win32 API（Section + `FILE_MAP_COPY`）实现硬件级写时复制。

### 2.1 VMA 分类与映射策略

客体所有内存映射按 `fork` 语义分为四类：

| 客体映射类型 | 底层 Windows 支撑 | `fork` 时父/子映射方式 | 物理内存行为 |
|---|---|---|---|
| 只读文件/ELF RO 段/`.apk`/`.vdex`/`.oat` | 文件 `CreateFileMapping` | `DuplicateHandle` + 同地址 `MapViewOfFile3(FILE_MAP_READ)` | 零拷贝共享 |
| `MAP_SHARED`（`ashmem`/`memfd`/共享文件） | 文件或页文件 `CreateFileMapping` | `DuplicateHandle` + 同地址 `MapViewOfFile3(FILE_MAP_WRITE)` | 零拷贝共享且互通写 |
| `MAP_PRIVATE` 文件映射（ELF `.data`/`.bss`、COW 文件） | 文件 `CreateFileMapping` | `DuplicateHandle` + 同地址 `MapViewOfFile3(FILE_MAP_COPY)`（仅已提交区间） | 硬件级 CoW |
| `MAP_PRIVATE \| MAP_ANONYMOUS`（ART heap、堆、`brk`、大块匿名页） | 页文件 `CreateFileMapping(INVALID_HANDLE_VALUE, ...)` | 见下方 **对称 CoW 协议**（仅对已提交区间建 `FILE_MAP_COPY`） | 硬件级 CoW |
| `PROT_NONE` 大块保留区（ART heap reserve、CFI shadow 2 GiB 等） | `VirtualAlloc2(..., MEM_RESERVE \| MEM_RESERVE_PLACEHOLDER)` | 子进程同地址仅做占位符保留，**不建 `FILE_MAP_COPY`** | 零提交额度 |
| 小型临时区 / 当前线程栈（≤ 数 MB） | 普通 `VirtualAlloc` 或小 Section | 仅拷贝已提交页（`WriteProcessMemory`） | 开销极低（数十 KB） |

> **关键约束：`FILE_MAP_COPY` 提交额度（Commit Charge）**
> Windows 映射 `FILE_MAP_COPY` 视图时，内核会按**整个视图的完整大小**立即扣除系统提交额度（即使尚未写入任何页）。ART 堆保留区、bionic CFI shadow（2 GiB）等存在大量 `PROT_NONE` 未提交区间，绝不能整段映射 `FILE_MAP_COPY`；必须只对实际已提交（committed）的连续区间建立 `FILE_MAP_COPY` 视图，其余未提交区间保持 `MEM_RESERVE_PLACEHOLDER`（零提交额度）。

### 2.1.1 部分 `munmap` / `mprotect` / `madvise` 与占位符 API

传统 Win32 `VirtualAlloc` / `MapViewOfFileEx` 只能按整段映射卸载，无法直接支撑 Linux 对大块 `mmap` 做中间挖洞（部分 `munmap`）、拆分保护属性或按子区间重映射。本方案统一采用 Windows 10 1803+ 内存占位符 API（`kernelbase.dll`）：

- **保留与拆分**：客体地址池与大块 `mmap` 使用 `VirtualAlloc2(..., MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS)` 预留。当需要对其中子区间 `[a, b)` 执行文件/Section 映射、部分 `munmap` 或独立 `mprotect` 时，先调用 `VirtualFree(a, b - a, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)` 将原占位符拆分为独立的 `[base, a)`、`[a, b)`、`[b, end)` 占位符。
- **替换映射与还原占位符**：在拆分出的 `[a, b)` 上调用 `MapViewOfFile3(..., MEM_REPLACE_PLACEHOLDER)` 挂载 Section 视图；部分 `munmap([a, b))` 时调用 `UnmapViewOfFile2(hProc, a, MEM_PRESERVE_PLACEHOLDER)` 卸载视图并原地还原为占位符，必要时再用 `VirtualFree(..., MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)` 与相邻空闲占位符合并。
- **`madvise(MADV_DONTNEED)`**：对私有可写已提交页可拆出子区间重新零化或 `VirtualAlloc(..., MEM_RESET)` / 重新映射干净视图以回收提交页。

### 2.2 匿名可写内存的对称 CoW 协议

Windows 中若进程 A 以 `FILE_MAP_WRITE` 写入页文件 Section，进程 B 以 `FILE_MAP_COPY` 映射同一 Section，B 的写入是私有的，但 A 后续的写入仍会穿透到 Section 的 prototype PTE 并被 B 看到。要获得**对称 POSIX CoW**（`fork` 之后父子任一方写入都互不影响）：

1. **首次 `fork`（典型场景：`zygote64` 预加载完毕后派生 App）**：
   - `zygote64` 在 `fork` 前按 Android 规范已退回单线程状态。
   - 对每个已写入的页文件 Section 支撑的私有可写 VMA：
     - 父进程将自身视图从 `FILE_MAP_WRITE` 切换为 `FILE_MAP_COPY`（`UnmapViewOfFile` + 原地址 `MapViewOfFileEx(..., FILE_MAP_COPY)`；Section 本身的 prototype PTE 保留了此前所有已写数据）。
     - 父进程将 Section 句柄 `DuplicateHandle` 给子进程。
     - 子进程在**完全相同的客体虚拟地址**上 `MapViewOfFileEx(..., FILE_MAP_COPY)`。
   - 此后父子共享全部物理页，任一方首次写入任意 4 KiB 页时，由 Windows MMU 触发硬件写时复制。
2. **多代 `fork`（对已是 `FILE_MAP_COPY` 且又被写脏的 VMA 再次 `fork`）**：
   - 通过 `QueryWorkingSetEx`（检查 `Shared == 0` 的私有脏页）或写保护追踪识别出已被父进程写脏的页，仅为这些脏页创建新的增量页文件 Section 或直接通过 `WriteProcessMemory` 同步到子进程；未写脏的页仍直接共享原 Section。
3. **64 KiB 粒度对齐**：
   - Windows `MapViewOfFileEx` 要求基址和偏移按 64 KiB（`0x10000`）对齐。
   - 客体动态 `mmap` 分配器默认按 64 KiB 粒度分配地址（完全符合 Linux ABI）。
   - 对于 ELF 加载或 `MAP_FIXED` 产生的非 64 KiB 对齐子区间（4 KiB 边界），按所在 64 KiB 槽位合并管理，或退化为局部私有页拷贝。
4. **`vfork` / `clone(CLONE_VFORK)` / `posix_spawn` 快路径**：
   - 子进程紧接着执行 `execve` 时，跳过父进程大块 VMA 重建，直接以目标 ELF 启动新 `wkernel-proc`，避免无谓映射。

### 2.3 `fork()` 执行时序与地址冲突重试

1. 父进程调用 `fork`/`clone`（非 `CLONE_THREAD`），向 `wkernel-daemon` 申请新 `child_pid`。
2. 父进程以 `CREATE_SUSPENDED` 创建子进程 `wkernel-proc.exe --fork-bootstrap <pipe_handle>`。
3. **挂起态地址段预留（冲突检测与重试）**：
   - 在调用 `ResumeThread` **之前**（此时子进程仅加载了 `ntdll.dll` 与 `wkernel-proc.exe` 映像，Win32 堆与大多数系统 DLL 尚未初始化），父进程直接调用 `VirtualAlloc2(child_proc, base, size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS)` 在子进程内预留父进程全部已用客体地址段。
   - **冲突重试策略**：若 Windows ASLR 恰好把 `ntdll`/PEB/TEB/主映像随机落入某个客体已用区间导致 `VirtualAlloc2` 失败，父进程立即 `TerminateProcess(child_proc, 0)` 销毁该子进程并重新 `CreateProcess(..., CREATE_SUSPENDED)`（最多重试 8 次；同时将 `wkernel-proc.exe` 固定/高位链接以把冲突概率降到极低）。若连续 8 次仍冲突则返回 `-ENOMEM`。
4. 预留成功后，父进程执行 Section 句柄复制（`DuplicateHandle` 到子进程句柄表，仅针对已提交区间）并通过启动管道发送：
   - VMA 描述表（地址、长度、权限、Section 句柄/偏移、少量需拷贝的栈/脏页数据）
   - 客体 FD 表（已 `DuplicateHandle` 的原生句柄 + daemon 虚拟 FD ID）
   - 当前线程完整快照（`Ctx` 16 GPR + `rflags` + `next_rip` + `fs_base` + `gs_base` + `xsave` + `sigmask` + `rt_sigaction` 表 + `clear_child_tid`）
5. `ResumeThread` 启动子进程；子进程在进入客体前利用父进程预留好的占位符，通过 `MapViewOfFile3(..., MEM_REPLACE_PLACEHOLDER)` 原地重建全部 VMA，向父进程回发 `ACK`。
6. 子进程将 `Ctx.gpr[RAX] = 0`，直接跳入 x86dbt `ENTER`；父进程收到 `ACK` 后返回 `child_pid`。
7. **翻译缓存不继承**：子进程从空代码缓存按需翻译（x86dbt 翻译约 1.6–2.5 µs/块，且可避免跨进程补丁/失效复杂性）。

---

## 3. 内核状态跨进程共享

为保证低延迟与高吞吐，采用**热路径进程内直出 + 跨进程状态集中托管**的分层架构：

### 3.1 进程本地（零 IPC）

- **x86dbt 运行时**：翻译器、代码缓存、间接跳转表、VEH 写保护与信号拦截。
- **内存管理**：本地 VMA 表、`brk`、`mprotect`、`madvise`、私有匿名 `mmap`。
- **线程与私有锁**：`clone(CLONE_THREAD)` 直接创建 Windows 线程；`FUTEX_PRIVATE_FLAG` 直接走进程内哈希表 + `WaitOnAddress`（Android 99% 以上的锁属于此类）。
- **普通文件与管道 I/O**：直接持有 Win32 `HANDLE`，`read`/`write`/`pread64`/`fstat`/`lseek` 直接调用 Win32 API（`fork` 后重复的 Win32 文件句柄在 NT 内核层面天然共享文件偏移量，符合 POSIX `struct file` 语义）。
- **信号表**：`rt_sigaction`、`rt_sigprocmask`、`sigaltstack` 本地维护。

### 3.2 跨进程共享（`wkernel-daemon` + 共享内存）

| 子系统 | 共享机制 | 说明 |
|---|---|---|
| **进程树 / PID / `wait4`** | Daemon 内存表 + Event | 统一分配 PID/TID；子进程退出（含异常崩溃）通过 Win32 进程句柄等待可靠回收并唤醒父进程 `wait4`，发送 `SIGCHLD` |
| **跨进程信号**（`kill`/`tgkill`） | Daemon 路由 + 共享原子位图 + 线程中断 | 见下方 **3.3 异步信号中断已链接循环** |
| **Binder（`/dev/binder`）** | **共享内存环形缓冲区** + Win32 Event 门铃 | 每个 Binder 客户端与 daemon 之间建立双向共享内存 SPSC 环形队列（`tx_ring`/`rx_ring`），普通 `BC_TRANSACTION`/`BR_TRANSACTION` 纯用户态零拷贝入队，仅队列由空转非空时 `SetEvent` 唤醒，**不走 Named Pipe**；Named Pipe 仅用于建连、握手与携带 `BINDER_TYPE_FD` 时的 `DuplicateHandle` 句柄中转 |
| **Unix Domain Socket** | Daemon 名称注册表 + Named Pipe | 支撑 `/dev/socket/zygote`、`property_service`、`logd`、`InputChannel`；`SCM_RIGHTS` 通过 daemon 中转 `DuplicateHandle` |
| **系统属性（`/dev/__properties__`）** | 只读共享 Section | Daemon 初始化标准属性及 Digitalis 属性（`ro.dalvik.vm.native.bridge=libberberis_arm64.so`、`ro.dalvik.vm.isa.arm64=x86_64`、`ro.enable.native.bridge.exec=1`），所有进程只读映射，零 IPC 读取 |
| **虚拟 FD**（`memfd`/`ashmem`/`eventfd`/`timerfd`） | Section 句柄 + 共享原子状态页 | `memfd`/`ashmem` 直接传页文件 Section 句柄；`eventfd` 用共享内存计数 + Win32 Event |
| **跨进程 Futex**（非 `PRIVATE`） | Daemon 按 `(section_id, offset)` 索引 | 仅当未带 `FUTEX_PRIVATE_FLAG` 且地址位于共享 Section 时走 daemon |
| **`/proc` 文件系统** | 本进程直接读本地，跨进程查询 daemon | 如 `/proc/<other_pid>/{cmdline,status,stat,oom_score_adj}` 由 daemon 汇总返回 |
| **显示 / GPU / 输入** | Daemon（或独立合成进程）+ 共享帧缓冲 | 窗口事件、触控输入与 Surface 提交集中管理 |

### 3.3 异步信号如何打断正在已链接循环中运行的线程

Android ART GC suspend（`SIGUSR1`）及 `kill`/`tgkill` 需要在目标线程处于**已直接链接的基本块紧密循环**（不返回 `THUNK`、不执行 syscall）时及时送达信号，否则会导致全进程 GC 挂起死锁：

1. **阻塞在宿主 syscall 中**：目标线程正在 `WaitOnAddress`/`WaitForSingleObjectEx` 等可中断等待时，信号分发线程在置位 `ctx->pending_signals` 后同步 `SetEvent(ctx->wake_event)`，syscall 返回 `-EINTR` 并在返回客体前立即检查 `pending_signals` 投递信号帧。
2. **正在已链接代码缓存循环中运行**：
   - 信号分发线程先原子置位 `ctx->pending_signals`，随后对该线程调用 `SuspendThread(hThread)` + `GetThreadContext(hThread)`。
   - **情形 A（`Rip` 不在代码缓存内）**：说明线程正处在宿主 C++/Rust 代码或 `ntdll` 锁内，**绝不强改上下文**，立即 `ResumeThread`（它返回 `THUNK`/离开 syscall 时会自动检查 `pending_signals`）。
   - **情形 B（`Rip` 位于代码缓存内的安全指令边界）**：通过 `g_host_blocks` 的指令偏移表查出 `Rip` 对应的精确客体指令地址 `guest_rip`，且确认 `Rip` 不在多指令重写序列（`emit_segment` / `emit_lookup` / `emit_rip_rel_far`）中间：
     - 将 `ctx->kind = K_SIGDELIVER`、`ctx->fault_rip = guest_rip`，把 `Context.Rip` 改为 `THUNK` 后 `SetThreadContext` + `ResumeThread`；线程恢复后立刻经 `THUNK` 完整保存寄存器与 `xsave`，进入 `dispatch()` 投递异步信号帧。
   - **情形 C（`Rip` 恰好落在多指令重写序列中间）**：不直接改 `Rip`，改为把 `Context.EFlags |= 0x100`（单步陷阱 `TF`）或将目标线程的 `TABLE` 置空后 `ResumeThread`，在 VEH 收到下一条安全边界的 `EXCEPTION_SINGLE_STEP` 时清 `TF` 并转入 `THUNK` 投递信号。

---

## 4. 虚拟地址空间布局（Windows x86_64 47-bit）

Windows x86_64 用户态空间为 `0x0000_0000_0000` .. `0x7FFF_FFFF_FFFF`（128 TiB）。布局设计遵循三个约束：
1. **保护低 4 GiB**：ART 的压缩引用堆（32-bit heap reference）和 `boot.art` 需要 `< 4 GiB` 的低地址空间。
2. **宿主与客体严格分区**：确保 `fork()` 时子进程在客体区间内无 Windows DLL / 宿主堆碰撞。
3. **多线程 `Ctx` 零固定地址冲突**：不再把 `Ctx` 放在单一固定地址，改用 Windows 宿主原生 `gs:[TEB_TLS_OFF]`。

### 4.1 地址区间划分

```
0x0000_0000_0000_0000 ── 0x0000_0000_000F_FFFF  (1 MiB)    保留/空指针保护区（不可访问）
0x0000_0000_0040_0000 ── 0x0000_0000_0FFF_FFFF  (~252 MiB) 非 PIE 静态 ET_EXEC 与传统 brk
0x0000_0000_1000_0000 ── 0x0000_0000_FFFF_FFFF  (3.75 GiB) ART 低 4 GiB 专用区（boot.art / 32-bit heap / MAP_32BIT）
0x0000_0001_0000_0000 ── 0x0000_5554_FFFF_FFFF  (~85 TiB)  保留未用（避开常见硬编码地址冲突）
0x0000_5555_0000_0000 ── 0x0000_5555_FFFF_FFFF  (4 GiB)    PIE 主程序（app_process64）与 brk 堆
0x0000_5556_0000_0000 ── 0x0000_5FFF_FFFF_FFFF  (~10 TiB)  动态链接器（/system/bin/linker64）与系统 .so
0x0000_6000_0000_0000 ── 0x0000_67FF_FFFF_FFFF  (8 TiB)    客体动态 mmap 池（APK/DEX/ODEX、ART JIT、Berberis exec_region、线程栈）
                         └─ 0x0000_67FF_FE00_0000 向下     客体主线程栈（8 MiB）+ sigreturn trampoline 页
0x0000_6800_0000_0000 ── 0x0000_68FF_FFFF_FFFF  (1 TiB)    x86dbt 宿主运行时区（不参与 fork 继承）：
                         ├─ +0x0000_0000 (4 MiB)           间接跳转哈希表 TABLE（256K entries，RIP-relative 可达）
                         ├─ +0x0040_0000 (64 MiB ~ 1 GiB)  翻译代码缓存 CODE_CACHE（按需提交）
                         └─ +0x4000_0000                   每线程 Ctx + XSAVE 池（每线程 16 KiB，64B 对齐）
0x0000_7000_0000_0000 ── 0x0000_7FFF_FFFF_FFFF  (16 TiB)   Windows 宿主专用区（wkernel-proc.exe、ntdll/kernel32、宿主堆/栈、TEB/PEB）
```

### 4.2 多线程 `Ctx` 与 `fs:` / `gs:` 共存机制

- **客体 `fs:`（Bionic TLS）与 `gs:`（ART 线程指针）**：全部由 x86dbt 在翻译阶段改写为基于 `ctx->fs_base` / `ctx->gs_base` 的显式地址计算（通过 `arch_prctl(ARCH_SET_FS / ARCH_SET_GS)` 更新）。
- **宿主原生硬件 `gs:`**：客体代码永不直接触发硬件 `gs:` 段访问，因此硬件 `gs` 在客体执行期间**始终指向当前 Windows 线程的 TEB**。
- **零锁获取当前线程 `Ctx*`**：
  - 进程启动时调用一次 `TlsAlloc()` 获取固定槽位 `tls_slot`（保证 `< 64`，在 Windows x64 TEB 中的偏移为固定常量 `0x1480 + tls_slot * 8`）。
  - 翻译代码中的 thunk、间接跳转查找以及 `fs:`/`gs:` 重写，只需一条指令 `mov reg, qword ptr gs:[0x1480 + slot*8]` 即可取到当前线程专属 `Ctx*`，再按 `Ctx` 内部固定偏移存取 `gpr[]`、`s1..s3`、`fs_base`、`gs_base`、`xsave` 指针。
  - 这样每个线程完全独立，无全局锁竞争，且不占用任何通用寄存器（保留全部 16 个 x86_64 GPR 给客体）。

### 4.3 JIT / 自修改代码写保护（覆盖 ART JIT 与 Berberis）

ART 的 x86_64 JIT 与 Digitalis（Berberis）的 arm64→x86_64 JIT 都会向可执行页动态写入或修补 x86_64 机器码：

1. **翻译即写保护**：当 x86dbt 翻译客体页 `P` 上的指令时，将 `P` 记入 `translated_pages` 集合，并通过 `VirtualProtect(P, 4096, PAGE_READONLY)` 撤掉其宿主页写权限（客体视角 VMA 仍为 `PROT_READ|PROT_WRITE|PROT_EXEC`）。
2. **VEH 拦截写失效**：当客体写入页 `P` 时，CPU 触发 `EXCEPTION_ACCESS_VIOLATION`（写异常），VEH 确认 `P` 属于已翻译的可写页，失效 `P` 上受影响的翻译块后恢复 `PAGE_READWRITE` 并返回 `EXCEPTION_CONTINUE_EXECUTION`。
3. **双映射 JIT 页（`memfd` 分别映射 RW 与 RX）**：
   - Android 10+ ART JIT 常用同一 `memfd` 的双视图（一处 RW 写、一处 RX 执行）。记录 `memfd` 的 `(shm_id, page_off)` 到所有映射视图的反向索引，写入 RW 视图或触发 `mprotect`/刷写点时同步失效对应 RX 视图的翻译块。
4. **Berberis 代码缓存高频写入策略（需尽早实测）**：
   - Digitalis 的 `libberberis_exec_region.so` 在运行 arm64 应用时会持续向同一片可执行代码缓存（exec region）追加翻译块并修补跳转，如果每次写都触发 VEH 写保护并清空全进程翻译缓存，会引发严重的反复重译抖动。
   - 应对策略：
     - **页级/块级细粒度失效**：按客体页（4 KiB）甚至缓存行区间精确移除 `g_blocks` 与直接链接边，绝不做全表清空；
     - **写入窗口延迟重保护**：某页因写入被恢复为 `PAGE_READWRITE` 后，在当前写入批次内保持可写（直至下一次实际执行到该页新块时才重新 `PAGE_READONLY`），避免连续写入同一页时反复进出 VEH；
     - **实测验证**：接入 `libberberis_arm64.so` 后优先实测 Berberis 热翻译阶段的 `jit_inval` 次数、VEH 延迟与双视图行为，必要时为 Berberis exec region 引入独立代码缓存 slab 与版本戳校验。

---

## 5. 演进路线（与现有代码零冲突）

1. **镜像与桥接准备**（本阶段）：
   - 编写下载/校验/提取脚本，下载 AOSP default x86_64 Android 16（API 36 `r02`，844 MB）与 Digitalis `16arm64_qpr2` 预编译包，核对 `MANIFEST.txt` 版本匹配后用 NTFS 稀疏文件解压 `system.img`。
2. **x86dbt 引擎升级**（独立目录推进，不触碰 `native/src/wkernel/` 中另一会话未提交的联网文件）：
   - 阶段 A：动态链接（`ET_DYN` + `PT_INTERP` `/system/bin/linker64` + 完整 `auxv`），跑通 Android 16 的动态链接 `/system/bin/sh`。
   - 阶段 B：多线程（TEB `gs:[tls]` 每线程 `Ctx` + `clone(CLONE_THREAD)` + 进程内 `futex` + 并发安全的翻译缓存）。
   - 阶段 C：信号分发（VEH 捕获 `SIGSEGV`/`SIGFPE`/`SIGILL` + x86_64 `rt_sigframe` + `rt_sigreturn` trampoline）与 JIT 写保护失效。
3. **接入 wkernel 与多进程 `fork`**：
   - 接入 `wkernel` 系统调用层（x86_64 syscall 号与 ABI 适配）、实现 `wkernel-daemon` + `FILE_MAP_COPY` CoW `fork`，推进至 `app_process64` / `zygote64` 启动，再按 `digitalis-prebuilts.mk` 属性启用 Berberis 验证 arm64 应用。
