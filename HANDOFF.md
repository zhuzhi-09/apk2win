# 交接说明（2026-12-09）

给接手的 agent：先读 README.md（架构、用法、路线图），再读本文件。用中文回复用户；每个里程碑提交一次；在合适的检查点提醒用户压缩上下文。每条改动记录末尾用（doubao-dsf4.1）署名。

## 目标

不用虚拟化，在 Windows 上直接运行 Android APK。先支持 arm64-v8a，最终尽量“什么 APK 都能跑”，一步步来。

## 现状

| 里程碑 | 状态 |
|---|---|
| M1 纯 Java APK 渲染 | 完成 |
| M2 多 Activity、输入法、对话框、F-Droid Editor | 完成 |
| 虚拟 Android 存储（rootfs 用 `subst` 映射为盘符）、性能优化、应用管理器 | 完成 |
| M3.1 Rust 原生层：ELF 加载、Unicorn 后端、模拟 JNIEnv、libc HLE（commit 1ee46a0） | 完成 |
| M3.2 dynarmic JIT 后端，设为默认 | 完成（本次提交） |
| M3.3a Linux syscall 基础：`svc #0`、匿名 `mmap`、`brk`、基础进程/时钟查询 | 完成（commit 0e2bab3） |
| M3.3b CPU 可解除映射，Linux `munmap` | 完成（commit 79ffa5c） |
| M3.3c CPU 按页权限，Linux `mprotect` | 完成（commit 08e492a） |
| M3.3d rootfs 文件 syscall：`openat/read/write/close/lseek/ftruncate` | 完成（commit babc2e0） |
| M3.3e 私有文件 `mmap`，`fstat/newfstatat` | 完成（commit 256d8da） |
| M3.3f1 API 23 bionic 试验库与 system/lib64 依赖查找 | 完成（尚未端到端验证） |
| M3.3f2 bionic 实际加载与 Native smoke test | 完成（hellojni 的 bionic 加载、JNI 字符串与 fib(30) 验证通过；doubao-dsf4.1） |
| M3.3g 多线程 CPU/运行时支持 | 未开始 |
| M3.4 嵌套调用（原生→Java→原生） | 未开始 |
| M3.5 跑通一个带 .so 的 F-Droid 应用 | 进行中（Apotris 首帧 4.7s，游戏画面待 M4 的 GLES；Meshtastic 首帧 6.3s，见 M3.17） |
| M4 图形：GLES → ANGLE → D3D11（Windows 原生路线，用户已认可） | 未开始 |

M3.2 的结果：`fib(30)` 在 dynarmic 上约 8 ms，Unicorn 约 250 ms，真机约 5 ms。hellojni 在应用里四项调用都正确（截图验证过）。

## 原生层要点（native/）

- `cpu.rs`：`Cpu` trait；`new_cpu()` 默认 dynarmic，`APK2WIN_CPU=unicorn` 切换。
- `dynarmic_cpu.rs` + `dynarmic/shim.cpp`：
  - 客户内存是一块 4 GiB 保留区，客户地址 A 对应宿主 base + A。页表用绝对偏移，读写内联在 JIT 代码里。
  - 未映射或跨页访问走回调，回调报错并停机。
  - `svc` 让 JIT 停下，回到 Rust 处理陷入，所以处理函数里可以再次调用客户代码（嵌套 run）。
  - `run()` 遇到 `until` 地址上的 svc 就结束；运行时在 `RET_ADDR` 放了 `svc #2`。
  - 宿主写入已翻译过代码的页时，会使该范围的 JIT 缓存失效。
  - 限制：只支持 32 位客户地址空间；只有 1 个处理器的独占监视器。线程需要每个线程一个 Jit，且 processor_id 不同。
- Cargo features：`dynarmic`、`unicorn`（GPL），默认都开。`--no-default-features --features dynarmic` 构建出的 DLL 不含 GPL 代码。
- 运行时布局：

  | 区域 | 地址 |
  |---|---|
  | 桩 | 0x1000_0000 |
  | 数据 | 0x1010_0000 |
  | 堆 | 0x2000_0000–0x4000_0000 |
  | 库 | 0x4000_0000 起 |
  | 栈顶 | 0x8000_0000 |

- Java 侧：
  - `NativeRewriter` 把 native 方法和 `System.loadLibrary` 改写为调用 `apk2win.runtime.NativeBridge`。
  - `AppRegistry` 安装时把 `.so` 解压到 `/data/app/<pkg>/lib/arm64`。

## 构建与测试

``powershell
.\native\build.ps1                       # release 构建 a2w_native.dll
.\native\build.ps1 test '--' '--nocapture'
``

- 工具链不在 PATH 上。位置统一写在 `tools\paths.json`，PowerShell 脚本通过 `tools\env.ps1` 读取，Python 脚本通过 `tools\a2w_paths.py` 读取；再搬家只改这一个文件（另有 `native\build.rs` 和 `Home.java` 里的后备默认值）。当前位置：
  - Rust：`E:\DevTools\tools\rustup`、`E:\DevTools\tools\cargo`
  - CMake：`E:\DevTools\tools\cmake`
  - VS Build Tools：`E:\BuildTools`
  - Windows SDK：`E:\Windows Kits\10`
  - NDK：`E:\DevTools\android-sdk\ndk\30.0.16248370`
  - JDK 21：`%USERPROFILE%\.jdks\jdk-21`（`apk2win.ps1` 在 JAVA_HOME 不是 21+ 时自动去这里找）
- dynarmic 源码在 `E:\DevTools\tools\src\dynarmic`（azahar-emu fork，子模块已拉取），Boost 头文件在 `E:\DevTools\tools\src\boost`。
- 机器内存很紧（约 6.4 GB）。cl.exe 编译 dynarmic 时会堆溢出，要用 `$env:CARGO_BUILD_JOBS='1'`；预编译头已关闭。如果 Ninja 在配置阶段崩溃，删掉 `native\target\release\build\a2w-native\<hash>\out\build` 再编。
- 仓库在 `D:\Developing\apk2win`，开发工具和下载的镜像在 `E:\DevTools`。旧的 F:、G: 盘已不存在；下文历史记录里的 `G:` 路径只作记录。
- 运行应用并截图：

``powershell
$env:APK2WIN_OPTS = '"-Dapk2win.script=wait:6000;shot:E:\DevTools\tools\tmp\x.png;quit"'; .\apk2win.ps1 run com.example.hellojni
``

  脚本命令见 README（`tap:X,Y` 等）。

## 建议的下一步（M3.3）

参考 unidbg 的做法：

1. 加载真实 bionic（`libc.so`、`libm.so`、`libdl.so`、`linker` 的 arm64 版本，可以从 unidbg 的 Maven 包里拿）。
2. 在 `Runtime` 的 `svc #0` 分支实现 Linux syscall 模拟：mmap、brk、openat 映射到虚拟 rootfs、futex、clone 等。
3. 热点函数（memcpy、malloc）可以继续用宿主实现。
4. 线程：每个客户线程一个 `DynarmicCpu`（共享内存，需要把内存和 Jit 拆开），一个共享的 ExclusiveMonitor。
5. 之后去掉 `bridge.rs` 里的全局锁和嵌套调用限制，然后找一个带 .so 的 F-Droid 应用做端到端测试。

M3.3 当前实现细节：Linux AArch64 syscall 编号从 `x8` 读取，参数从 `x0..x5` 读取；实现 `clock_gettime`、`getpid/gettid`、uid/gid 查询、匿名和私有文件 `mmap`、`brk`、`munmap`、`mprotect`，以及基于 host 文件 API 的 `openat/read/write/close/lseek/ftruncate/fstat/newfstatat`。相对和绝对 Android 路径都从进程当前的 rootfs 盘符解析，拒绝 `..` 和 rootfs 外部路径。`openat` 暂时只接受 `AT_FDCWD`；文件共享映射暂不支持，stat 的设备号/inode/link count 是占位值。已接入 API23 bionic 的试验加载路径，但尚未实际加载；线程支持未开始。默认双后端 release 构建通过；尚未跑测试。

M3.3f1：`native/fetch-bionic.ps1` 从 `unidbg-android:0.9.9` 提取 SDK23 arm64 系统库到忽略目录 `rootfs/system/lib64`，并检查 SHA-1。加载器现在优先检查依赖 `.so` 的同目录，再检查 `/system/lib64`；`libc.so` 和 `libm.so` 不再被 HLE 名称表拦截。只确认脚本提取和默认 release 构建通过，尚未执行加载或应用验证。API 23 库较旧；bionic 初始化依赖的 syscall 覆盖还不完整。

M3.3f2 验证（doubao-dsf4.1）：API23 `libc.so` 中的 `pthread_getspecific` 读取 `TPIDR_EL0 + 8` 作为 TLS 指针；原先把 guest tid `1` 写在该字段，触发地址 `0xe9` 的非法访问。现在该字段指向模拟 TLS 存储，并为单线程场景实现 futex WAIT/WAKE 行为。`hellojni` 使用真实 bionic 启动成功，JNI 字符串往返正常，点击 `fib(30)` 正常；原生测试 5 项全部通过，dynarmic 的 fib(30) 约 10 ms、Unicorn 约 251 ms。运行中仍有未实现 syscall 167 的非致命警告；多线程和完整 bionic 兼容仍未支持。

M3.5 真实 APK 兼容性验证（2026-12-07，doubao-dsf4.1）：从 `meshtastic/Meshtastic-Android` 官方 GitHub Release 下载 F-Droid arm64 APK `v2.8.5`，SHA-256 `5c66c776f254dc6bced5d52a3939d47c4fb2329482fbb34227a9712b677d9723` 与 Release API digest 一致，APK v2 签名有效，签名证书 SHA-256 `a93b456568c175db0800a09f06777f892d812432adb8a3df73bc3e7f06c80c6d`。包内有 10 个 arm64 `.so`。初始 192 MB 堆和重试 512/768 MB 都在 dex2jar 转换时 OOM；将转换器改为跳过不参与运行的 DEX debug 元数据后，768 MB 下成功安装，转换 2,220 个类，但有 3 个方法转换失败（含 `CotXmlParser.parse`，ASM `Too many allocated bytes`）。初次启动时 `kotlinx.coroutines.Job$Key.<clinit>` 被错误转换为对 `java/lang/Object` 执行 `putstatic Job$Key`，JVM `VerifyError`，应用未进入 Activity，native `.so` 尚未加载。APK 位于本机忽略目录 `.cache/apks/androidApp-fdroid-arm64-v8a-release.apk`。

M3.5 DEX 转换跟进（doubao-dsf4.1）：新增 DEX visitor 按方法收集 `new-instance` 类型，并修正 dex2jar 将子类分配翻译成父类 `NEW` 的情况；Meshtastic 安装阶段合成了 3,013 个构造器，`javap` 检查 `JobSupport.invokeOnCompletion` 显示 `InvokeOnCancelling` 与 `InvokeOnCompletion` 的分配类型正确。应用仍在 Robolectric 创建应用时抛出 `VerifyError`，错误帧显示 `Object` 与 `JobNode` 类型不匹配，与检查过的生成 JAR 字节码不一致；沙箱中的实际类来源尚未定位，未进入 Activity，原生库没有加载。DEX 转换另有 3 个方法失败的问题仍在。该 APK尚未端到端跑通。

DEX 回归（doubao-dsf4.1）：使用新转换器重新安装并启动 `samples/hellojni/hellojni.apk`，API23 bionic、`JNI_OnLoad` 和首屏通过（仍有非致命 syscall 167 警告）；重新安装 F-Droid Editor 1.98 并启动到首帧通过。截图分别在 `.cache/shots/hellojni-postdexfix.png` 和 `.cache/shots/editor-postdexfix.png`。Meshtastic 的 VerifyError 仍未解决。

Termux 对照（doubao-dsf4.1）：官方 `termux/termux-app` v0.118.3 arm64 APK 的 SHA-256 与随 Release 发布的 checksum 文件一致，v2 签名验证通过；安装及 460 个类的转换成功。启动时在 `TermuxActivity.onCreate` 读取 credential-encrypted SharedPreferences 失败。手动将 Robolectric `UserManager.isUserUnlocked()` 设为 true 后该存储检查仍失败；该临时改动已撤销，Termux native 库尚未加载。此结果表明还需完善运行时 Direct Boot/用户存储状态。

Apotris 对照（doubao-dsf4.1）：从 `SanGraphic/Apotris-Android` 官方 Nightly Release 获取 arm64 APK，SHA-256 `5906b2e520f03563e2b3495a02e2b53ce7de33c388e21fd53b7a864c2d3dcca8` 与 Release API digest 一致，APK 签名验证通过。`com.apotris.android` v4.1.1b 成功安装并启动到 `ApotrisActivity`；`libmain.so` 及 API23 bionic、libz、libc++ 依赖均完成映射。native 初始化打印 `Pure virtual function called!` 并卡在首帧前，随后出现 syscall 167、198、135、134、94、242 未实现警告。测试进程已中止；日志保存在忽略目录 `.cache/logs/com.apotris.android.log`。说明动态库加载链路已走通，但 native 初始化、系统库 HLE 和图形功能仍不足以运行真实应用。

Apotris syscall 排查（doubao-dsf4.1）：为未实现 syscall 日志加入 guest PC、LR 和参数。Apotris 调用了 bionic `prctl(PR_SET_VMA_ANON_NAME)`（167，`libc.so+0x6ac28`）、`rt_sigaction(SIGABRT)`（134，`+0x6a3b8`）和 `rt_sigprocmask`（135，`+0x6ad90`）；另有 socket（198）、`_exit`（94）和 accept4（242）。实现了单 guest 线程下的信号 disposition/mask 存取，以及匿名映射命名的 no-op。`cargo check --release --no-default-features --features unicorn` 通过；完整 DLL 构建在 MSVC link 阶段以 LNK1108 失败（主机提交内存接近上限），因此这三个新分支尚未链接进 DLL，未对 APK 验证。Apotris 的 “Pure virtual function called!” 来自其 `libmain.so` 对 `__cxa_pure_virtual` 的导入；调用位置尚未追到，仍是首要 native 启动阻塞点。

Apotris ELF/bionic 跟进（doubao-dsf4.1）：找到并修正 Goblin `DynamicInfo.init_array` 被规范化成文件偏移、加载器却当 ELF 虚拟地址使用的问题；`DT_INIT` 和 `DT_INIT_ARRAY` 改从原始动态标签读取。此前 `libmain.so` 的首个初始化项被误读为 `__cxa_pure_virtual`；修正后确认文件中的 RELATIVE 重定位正确指向 `sdl2static_init`。补上最小 argc/argv/envp/auxv `KernelArgumentBlock` 并放入 bionic TLS preinit 槽后，API23 `libc.so` 初始化继续到 `pthread_setspecific`，但在 `libc.so+0x687fc` 对 `0x198` 执行 unmapped write；将模拟 TLS 保留区扩大到 64 KiB仍未改变该错误，需完善 bionic 主线程/TLS 初始化。Unicorn-only release 构建通过；在 `-Xmx512m` 下重跑可复现该错误。故障发生于 `libmain.so` 初始化前，Apotris 仍未启动。Unicorn 后端的 unmapped memory 诊断现在会输出访问类型、地址和宽度；`APK2WIN_NATIVE_TRACE=1` 会捕获 `__cxa_pure_virtual` 和显示 ELF 初始化数组/重定位信息。

M3.5 bionic 主线程 TLS（doubao-dsf4.1）：此前 libc.so 初始化在 `pthread_setspecific` 里 `WRITE_UNMAPPED at 0x198` 崩掉，根因不是 TLS 太小，而是 `TPIDR_EL0` 指向的槽数组里 slot 1 被写成了自引用。API 23 的布局是 `TPIDR_EL0 = &thread->tls[0]`，slot 1 必须指向独立的 `pthread_internal_t`；libc 的 `__pthread_internal_add` 会写 `thread->prev`（线程对象 +0x8），自引用时正好把 slot 1 清零，随后 `pthread_setspecific` 读 `[TPIDR+8]` 得到 0，key data 落到 `key*16+0xe8`（key 11 时即 0x198）。现在 `Runtime::new` 按 bionic 结构构造主线程对象：`tls[7]` 在 +0xb0、`key_data[141]` 在 +0xe8、`dlerror_buffer` 在末尾，总量 0xbb8；写 tid(+0x10)、cached_pid(+0x14)、`pthread_attr_t` 的 stack_base/size/guard（+0x20/+0x28/+0x30）、mmap_size=0，并填好 slot0=self、slot1=thread、slot3=kernel args、slot5=guard。另补 HLE `timespec_get`（libmain 的 nanotime.h 断言它返回 TIME_UTC，返回 0 会直接 abort）和 Linux `writev`（bionic 的日志/abort 路径）。诊断增强：Unicorn 未映射访问的错误信息带 pc/sp/tpidr/x8/x9，`APK2WIN_WATCH=<地址>` 可跟踪任意 8 字节槽的写入者。

M3.5 验证（doubao-dsf4.1）：`.\native\build.ps1 test --no-default-features --features unicorn` 与 `--features dynarmic` 均通过，hellojni 的 bionic 加载与 fib(30) 恢复，并新增 `bionic_thread_layout_*` 回归测试锁定结构偏移。hellojni 应用（真实 JVM + APK 路径）输出 `Hello from arm64 native code!`、`add(40,2)=42`、`reverse("apk2win")=niw2kpa`，截图 `.cache/shots/hellojni-tls.png`。Apotris（`APK2WIN_CPU=unicorn`、`APK2WIN_NATIVE_TRACE=1`、`-Dapk2win.hostJvmArgs=-Xmx512m`）完整跑完 `libmain.so` 的 DT_INIT/DT_INIT_ARRAY、`JNI_OnLoad` 返回 0x10004、SDL 的 SetupJNI/AUDIO/CONTROLLER，首帧 5.1 秒，日志中已无未实现 syscall；截图 `.cache/shots/apotris-tls3.png` 显示 Apotris 的触屏手柄（上方游戏画面仍黑，属 M4 的 GLES）。Apotris 在 UI 线程跑 `nativeRunMain`，暂不需要 `clone`/`pthread_create`，线程支持仍是下一步。默认的双后端构建（`.\native\build.ps1`）也用 dynarmic 复跑了一次：`libmain.so` 178 ms 完成加载，首帧 5.8 s，截图 `.cache/shots/apotris-dynarmic.png`。

M3.5 第二个真实应用：F-Droid 客户端（doubao-dsf4.1）：从 `f-droid.org/F-Droid.apk` 下载 2.0.3（12,774,751 字节，SHA-256 `DAC55A0D17B1EDF7E7286B48CFBD70C7C52FBB32A00AF062C68830A437C47959`），安装大 APK 需 `APK2WIN_OPTS='"-Xmx900m"'`（启动器默认 `-Xmx192m`，dex2jar 阶段会 OOM）。这个应用大、多 dex、纯 Kotlin，一次暴露了 DEX→JVM 转换的四个真实缺陷，现已全部修正（提交 `fix(launcher)`）：

1. class 文件类级修饰符：DEX 把 `ACC_STATIC` 之类带在类上，JVM 直接 `ClassFormatError`。新增 `legalClassAccess` 归一化类级标志。
2. `InnerClasses` 属性里重复了同一套修饰符，HotSpot 也会校验，此时报错信息指向的是**外部类**：`Illegal class modifiers in class .../KClassImpl: 0x419` 实际来自它内部的 `KClassImpl$WhenMappings` 条目（`0x0419` = `final + abstract + static`）。新增 `legalInnerAccess`：非成员类去掉 static/private/protected，接口去 final 补 abstract，`final+abstract` 去 final。本次 F-Droid 归一化了 7,362 处。
3. dex2jar 只输出 class，APK 里的 `META-INF/services/*` 全丢，导致 `kotlinx-coroutines` 找不到 Main dispatcher（`Module with the Main dispatcher is missing`），ACRA 等 ServiceLoader 框架同样失效。转换时改为把 12 个服务注册文件一起复制进 jar。
4. 之前按 `classesN.dex` 逐个调用 dex2jar，跨 dex 的接口调用被译成 `invoke-virtual`，运行时报 `IncompatibleClassChangeError: ... must be InterfaceMethodref constant`（`org.acra.plugins.Plugin.enabled`）。改为用 `MultiDexFileReader` 一次性读入所有 dex 再转换，另加 `fixInterfaceCallSites` 兜底（本次修正 823 条 invoke 指令）。

结果：F-Droid 2.0.3 现在能完成安装、dex 转换、Hilt 依赖注入与 ACRA 初始化，跑到 `App.onCreate` 之后，才在新位置失败——`VerifyError`（`androidx/work/Configuration.<init>` @188，`java/lang/Object` 与 `androidx/work/WorkerFactory` 冲突）。这是 dex2jar 复用寄存器导致局部变量类型合并成 `Object` 的老问题，需要按寄存器拆局部变量（与 Meshtastic 的 `VerifyError` 同源），属下一里程碑。

回归（doubao-dsf4.1）：用新转换器重装并启动 F-Droid Editor 1.98 正常，首帧 5.8 s，截图 `.cache/shots/editor-check2.png`；Apotris 与 hellojni 未受影响（转换与 native 层无交集）。F-Droid 日志在 `.cache/logs/fdroid-run7.out.txt`。

## 已知小问题

- Robolectric 的虚拟时钟让应用自己测的耗时显示为 0 ms。
- 每次启动有一行 PowerShell 的 `NativeCommandError` 输出，是 cargo 写 stderr 造成的，不影响结果。

M3.6 F-Droid 启动链继续打通（doubao-dsf4.1）：修完 ACRA/WorkManager 之后，启动阶段的失败一路走到「界面能出来」。这一轮又逮到四个 DEX→JVM 缺陷：
1. `INVOKESPECIAL` 指向间接父接口：上一轮把它降级成 `invokeinterface`，结果 bridge 方法自己调自己（`ShortHashCollector.enabled` → `StackOverflowError`）。改成沿父类链找回真正声明该方法的类（`BaseReportFieldCollector.enabled`），确实没有类声明时才考虑接口。
2. R8 的 `invoke-super` 自指（`RepositoryDaoInt.clear`）：`owner == 本类`时若直接把 owner 加进 `interfaces`，接口就成了自己的父接口，`ClassCircularityError`。改为先找父接口闭包里声明该方法的接口，再找 Kotlin `$DefaultImpls` 的静态实现（`invokestatic DefaultImpls.clear(this, x)`），都不行就原样保留。
3. 宽值（long/double）**参数**被单槽临时值覆盖：`CrashReportData.put(ReportField, long)` 里 `astore_3` 压掉了参数高半字，`lload_2` 读到垃圾。`repairWideLocalClobber` 原来只跟踪方法体里的 `lstore/dstore`，现在从方法描述符把宽参数也登记进去。
4. 离线验证工具：`VerifyAll.java`（ASM `CheckClassAdapter` + SimpleVerifier，classpath 带 app.jar 与 android-35-stubs.jar）可静态列出所有会被 JVM 拒绝的类，不需要触发运行。F-Droid 2.0.3 从 18 个坏类降到 16 个（剩下的是 androidx.window 的 fold 相关类和 okhttp 的 BouncyCastle/Http2 分支，都不是主路径）。

现状：F-Droid 2.0.3 首帧 6.8 s，Discover / Search / My apps 三个页面可正常切换（截图 `.cache/shots/nav-search.png`、`nav-myapps.png`）。仓库同步（真实联网拉 index-v1）尚未验证。

回退（doubao-dsf4.1）：第 3 条宽参数改动在 14:25 之后的构建上让 F-Droid 启动直接退出（无输出，exit 10），已从源码撤下，等磁盘腾出来再重编确认。

M3.7 F-Droid 真正跑通（doubao-dsf4.1）：上一轮"启动即静默 exit 10"的根因不是转换器，而是 Robolectric 的 Windows 分支，加上一处新的宽槽冲突。

1. 退出码 10 的来源已定位：`System.exit(10)` ← `org.acra.util.ProcessFinisher.killProcessAndExit` ← `ACRA ReportExecutor.execute`。即某个后台线程抛了未处理异常，ACRA 接管后按配置结束进程。它同时尝试把报告写成 `2026-12-07T17:13:11.486+0900.stacktrace`（Windows 非法文件名，含冒号）→ 写盘失败 → 直接 kill；随后 F-Droid 拉起 `CrashActivity` 去读这份报告，又抛 `FileNotFoundException`。所以 exit 10 只是 ACRA 的收尾动作，异常本身被吞掉了。
2. 拿到真凶的办法：`-Dapk2win.dumpUncaught` 从 `HostMain.main` 里、应用启动**之前**就装自己的 `UncaughtExceptionHandler`，并开一个 5 ms 轮询的看门狗线程不断抢占（应用启动时会用 ACRA 覆盖默认 handler）。原来的"每帧重设"太晚——崩溃发生在 `Application.onCreate` 里（约 4.6 s），首帧还没出来。
3. 真凶一：`org.robolectric.shadows.ShadowContextImpl.getDatabasePath` 的 "Windows is an abomination" 分支只按 `\` 切分，遇到用 `/` 写的绝对路径（Robolectric 给 WorkManager 的 `G:/…/org.fdroid.fdroid-dataDir/no_backup/androidx.work.workdb`）就 `substring(0, -1)`，抛 `StringIndexOutOfBoundsException`。新增本地 shadow `ShadowWindowsDatabasePath` 先把分隔符归一化。注意 `android.app.ContextImpl` 是隐藏类、不在编译类路径上，`@Implements` 必须用 `className` 字符串形式。
4. 真凶二：`okhttp3/internal/http2/Http2Writer.{pushPromise,headers}` 里 DEX 把 monitor 引用塞进一个寄存器，后面又用同一对寄存器放宽值（`astore 10` / `monitorenter` / `lstore 9` / … / `aload 10`），JVM 校验器报 `Type long_2nd is not assignable to reference type`。`repairWideLocalClobber` 新增"把宽值挪走"的反向规则，但**只对 monitor 槽生效，且只在该 monitor 的 store 早于宽值 store 时生效**——否则会误伤（试过通用 liveness 判定：F-Droid 上从 4 处暴涨到 10,065 处，还把 `SnapshotKt.overwritableRecord` 改坏、启动直接 VerifyError）。现在宽槽修复 6 处：4 处旧的 + Http2Writer 的 2 处。

验证（G:\apk2win、`APK2WIN_HOME` 已迁回项目根）：
- 首帧 7.0–9.7 s，`run` 正常 exit 0，无 ACRA 报告。
- 点 "Fetch repositories" 真联网同步成功，`rootfs\data\user\0\org.fdroid.fdroid\databases\fdroid_db` 187.9 MB，下次运行直接读缓存。
- Discover 显示完整目录：New apps / Recently updated / Most downloaded / Categories，图标与缩略图（网络图片）都能渲染。
- Search 输入 "mail" 出结果（Slow Mail、K-9 Mail、Tuta Mail…），应用详情页正常（作者、更新时间、Install 按钮、截图占位、Links）。

调试开关（默认全关）：`-Dapk2win.dumpUncaught`（启动前装 crash reporter + 看门狗）、`-Dapk2win.traceExit`（打印并阻断 exit，需配 `-Djava.security.manager=allow`）、`-Dapk2win.debugHost`（子进程退出码与完整命令行）、`-Dapk2win.debugWide`（宽槽搬移打印）、`-Dapk2win.seedOnly=<类名>`（宽参数修复 A/B）。

环境教训：这台机器的 PowerShell 是 5.1，`Set-Content -Encoding utf8` 会写出 BOM，javac 直接报 `illegal character: '\ufeff'`，改文件要用 `[IO.File]::WriteAllText(..., UTF8Encoding($false))`。另外残留的 java 进程会占住 `rootfs\data\app\<pkg>\base.apk`，导致 `install` 报 "being used by another process"，重装前先 `Stop-Process` 掉旧进程。

遗留：ACRA 报告文件名含冒号这条在 Windows 上必然失败（要不要把 `:` 改成 `-` 或在宿主侧转义，尚未决定）；应用详情页顶部有 "No internet" 横幅（Robolectric 的 ConnectivityManager 认为无网络）；真实"安装 APK"流程未验证；`no_backup/androidx.work.workdb` 仍落在 Robolectric 每次运行新建的临时目录，不持久。

M3.8 文件名、网络、帧时钟与服务宿主（doubao-dsf4.1）：前两项遗留（崩溃报告文件名、No internet 横幅）已修好并提交；第三项"真实安装"推进到"能下载、装不上"。

1. Windows 非法文件名：ACRA 用 `yyyy-MM-dd'T'HH:mm:ss.SSS` + 时区拼崩溃报告名，冒号让写盘必然失败，失败后 `ProcessFinisher` 直接杀进程（表现为只打 banner 就 exit 10）。新增 `AndroidPaths.name(String)`，只对**路径最后一段**里的 Windows 非法字符（`: * ? " < > |` 与控制字符）替换成 `-`，保留盘符；`PathCallRewriter` 在 `File.<init>` 的三个 String 重载前插入 `INVOKESTATIC AndroidPaths.name`（栈效果不变）。用 `-Dapk2win.crashAfter=<ms>` 注入后台崩溃实测写出 `...\app_ACRA-unapproved\2026-12-07T18-15-09.399+0900.stacktrace`（1152 B，JSON 完整）。副作用：`path/native calls rewritten` 从 1255 升到 1279 个类；F-Droid 自己的 `CrashReportFileNameParser` 按 `yyyy-MM-dd'T'HH:mm:ss.SSSZZZZZ` 解析文件名，净化后解析不了（当前路径未触发）。

2. 网络：`ShadowNetworkInfo.newInstance(CONNECTED, TYPE_WIFI, 0, true, true)` + `setActiveNetworkInfo`/`setNetworkInfo`/`setDefaultNetworkActive(true)`，再用 `ShadowNetwork.newInstance(TYPE_WIFI)` 建 network（`ShadowConnectivityManager.getActiveNetwork()` 是拿 active NetworkInfo 的 type 去 `netIdToNetwork` 查，id 必须是 TYPE_WIFI）+ `ShadowNetworkCapabilities` 加 WIFI/INTERNET/NOT_RESTRICTED/TRUSTED/NOT_METERED。结果：详情页"No internet"横幅消失，截图自动加载。

3. 帧时钟：点 Install 后主线程在 `SnapshotKt.advanceGlobalSnapshot`/`ShadowDisplayEventReceiver.scheduleVsync` 里 100% CPU 卡死——Robolectric 默认 unpaused 时 vsync 回调内联执行并推进时钟，Compose 的不确定进度条在同一次回调里再要下一帧，livelock。`AppStorage.setUpFrameClock()` 设 `ShadowChoreographer.setFrameDelay(16ms)` + `setPaused(true)` 后恢复（`-Dapk2win.inlineVsync` 可回旧行为）。

4. 服务宿主 `AppServices`：Robolectric 只记录 `startService` 的 intent，服务永不实例化，所以 WorkManager 的前台服务、`AppInstallService` 都不存在。按 `resolveService` 解析组件，用 `ServiceController.of(service, intent).create()` + `startCommand` 起服务，`stopService` 则 `destroy()`。服务必须活在主线程（`ServiceController.create` 会抛 `IllegalStateException: Expecting to be on main thread`），所以非主线程调用时 post 到主 Looper。

5. 安装握手 `AppInstaller`：F-Droid 2.0 的 `SessionInstallManager.requestPreapproval` 会注册 `InstallBroadcastReceiver`（action `org.fdroid.install.SessionInstallManager.install`）、`PendingIntent.send()` 给系统安装器、然后挂起等广播——宿主没有系统安装器，于是永久卡在 `Starting`。`ShadowAppContext` 覆写 `ContextImpl.registerReceiver` 的四个重载，发现该 action 就读出 receiver 的私有 `sessionId` 字段、1 s 后回一条 `STATUS_SUCCESS` 广播（每个 session 只批准一次，commit 那次的回调留给应用自己处理）。

验证：Discover→Search "mail"→Slow Mail→Install，状态依次 `Starting` → `PreApproved` → `Downloading` → `Installing` → `Error(msg=null)`；APK 真下载到 `rootfs\data\user\0\org.fdroid.fdroid\cache\c5d5d4...`（36 105 476 B，PK 头）。`ShadowAppInstaller`（`PackageInstaller` 的 shadow）跟踪到 `createSession -> 1`/`openSession 1`。卡点：`SessionInstallManager.install` 把文件写进 session 后 `commit(IntentSender)`，Robolectric 的 `ShadowSession.commit` 回来的状态被 F-Droid 判成失败（`InstallStateCannot find path 'Env:CUA_PACK_DIR' because it does not exist.(msg=null)`，无异常栈）。下一步就是让 commit 真正落到宿主：把 session 里写进去的 APK 交给转换器写进 `rootfs\data\app\<pkg>`（`base.apk` + `oat\app.jar`），再让 `PackageManager` 汇报已安装并发 `ACTION_PACKAGE_ADDED`。

调试开关（新增）：`-Dapk2win.crashAfter=<ms>`（后台线程注入 RuntimeException）、`-Dapk2win.inlineVsync`（关掉 paused 帧时钟）。`-Dapk2win.hostJvmArgs=-Drobolectric.logging=stdout` 能看到应用自身日志（`D/DetailsPresenter` 的 installState 序列就是这么读出来的）。
## M3.9 真实 APK 的第二批修缮：d8 合并构造器链 + procfs

提交 `d0cbaf8`。目标是从"F-Droid 能启动"扩到"另一个真 App 能到首帧"，样本用 `example-apk/Breezy Weather - v6.1.1.apk`（纯 Kotlin + Compose + WorkManager + SQLite，2.1 MB so）。

### 1. 四个连续的 VerifyError，全是 d8 合并构造器链
d8/R8 会把"中间构造器体为空"的继承链合并，直接调用某个祖先的 `<init>`。DEX 允许（校验器只要求接收者可赋值给声明类），JVM 不允许（要求 `<init>` 声明在被实例化的类里、初始化方法的第一个调用指向直接父类）。四种表现：

| 现象 | 样本 | 原始 DEX |
|---|---|---|
| `Call to wrong <init> method` | `androidx.work.d0.a()` | `new-instance Ld0;` + `invoke-direct Ljava/lang/Object;-><init>` |
| `Bad <init> method call` | `androidx.work.i0.<init>(I)`（extends `a.a`） | 构造器里直接 `invoke-direct Ljava/lang/Object;-><init>` |
| `NoSuchMethodError a.a.<init>` | 同上 | `a.a` 是抽象类、DEX 里**根本没有** `<init>` |
| `Bad type on operand stack in putfield` | `ca.f.<clinit>` | `new-instance Lca/f;` + `invoke-direct Lkotlinx/coroutines/x;-><init>`（跨多级祖先） |

修法集中在 `DexConverter`：
- `retargetSuperclassInits`：把待初始化的 `new` 和它的 `<init>` 配对，调用改回被分配的类；初始化方法里对 `this` 的第一次调用改回直接父类。两处都可能指向**多级祖先**，所以用 `isAncestor` 沿 `superClasses` 走链，而不是只比直接父类。
- 待定 `new` 在控制流边界（label/jump/switch/return/athrow）清空——`nc.b` 的 switch 第二个分支继承了第一个分支的 `new`，把 `super()` 改错了；同时也被"第一个匹配的构造器调用"消费掉（`yh.b` 先建 `ja.i` 再调自己的 `super()`）。
- 合成构造器改为**传递式补齐**（`Deque` 工作队列），因为转发体自身也可能需要父类上的同名构造器：`i0 -> a.a -> Object`、`ca.f -> ca.i -> kotlinx.coroutines.x`。抽象类允许带构造器（只有接口跳过）；framework 父类信任；`java/` 父类用宿主 JVM 反射校验（`java/lang/Enum.<init>(String,I)V` 是每个 Kotlin enum 都要的）。
- 合成数从 879（修复前）→ 1038 → 1082 → 1191 → 1298。

### 2. procfs 垫片
`BreezyWeather.onCreate` 读 `/proc/<pid>/cmdline` 判断"是不是主进程"，Windows 上抛 `FileNotFoundException`。`AndroidPaths.virtual` 把 `/proc/*/cmdline` 映射到 rootfs 上的 `proc` 目录并在首次访问时写入包名；`PathCallRewriter` 在 `File.<init>(String)` 前串上这一步。注意 `apk2win.rootDrive` 已经是带冒号的 `Y:`，拼路径要先去掉。

### 3. 当前卡点：Robolectric 的双类加载器
首/构造器类错误清零后，`BreezyWeather.onCreate` 深处抛
`ClassCastException: kotlin.jvm.internal.e cannot be cast to p9.c`，
两者都是 app.jar 里的类（`kotlin.jvm.internal.e` 实现 `p9.c`，即 Kotlin 的 `ClassReference` / `KClass`）。`-Xlog:class+load=info` 显示同一个 `p9.c` 被加载了两次：
- `3.521s __JVM_DefineClass__`（Robolectric 沙箱，`SandboxClassLoader`/instrumented）
- `3.769s file:.../app.jar`（宿主 system loader）

`InstrumentationConfiguration.shouldAcquire` 只对 `android.*`、`R$` 等少数包返回 true，其余委托父加载器，所以 app 类大多走宿主；少数被沙箱"acquire"的定义出第二份，跨副本的 `KClass` 强转就炸。下一步两个方向：(a) 把 app 的包全部塞进 `@Config(instrumentedPackages=...)`，让所有 app 类只从沙箱来；(b) 让 app.jar 只出现在沙箱的 URL 列表、不进宿主 `-cp`。

### 4. 工具
`tools/DexCode.java`：直接从 APK 的 `classes*.dex` 打印某个方法的 dalvik 指令（`DexCodeVisitor` 全套 stmt 重写）。正是靠它把上面四种形态和 dex2jar 的输出对上的。
`javac -encoding UTF-8 -cp <dex-*.jar 拼接> -d .cache\tools tools\DexCode.java`，
`java -cp ".cache\tools;<同上>" DexCode <apk> 'Lca/f;' '<clinit>'`。

### 5. 回归
InstallerX 1.7 仍是首帧 5.8 s（`startup: ... first frame 5.8s`），转换器改动没有拖累已有样本。
### 6. 双加载器的第一次尝试（提交 `99ee4e0`）
思路：把 app.jar 里的**每个包**都加进 Robolectric 的 `instrumentedPackages`，逼沙箱成为 app 类的唯一来源（`Apk2winRunner` 读 `-Dapk2win.appJar` 枚举包名，`HostLauncher` 传该属性）。

结论：思路成立（`instrumenting 602/803 app package(s)`），但代价是 Robolectric 的 `ClassInstrumentor` 会把转换后的类再改写一遍，`k2.a.<init>(I)V`（构造器开头就是 `tableswitch`，`switch(i)` 后调 `Object.<init>`）被改写成非法字节码：`VerifyError: Expecting a stackmap frame at branch target 6`，字节码里 tableswitch 的 default/low/high 也被打乱（`18 / 21 / 0`）。这不是转换器的问题，是改写器在这个形态上出错。

所以开关默认关闭（`-Dapk2win.instrumentAll`），默认行为与之前完全一致。下一步要么给改写器让路（类统一提升到 v52 且保证每个方法都有完整 StackMapTable），要么只对"跨 loader 断裂"的那几个包插桩，而不是全量。## M3.10 回归验收线，以及它当场抓到的两个退化

方向确认：JVM 保留作哑执行引擎，砍掉的是 Robolectric 的**测试外壳**（沙箱 ClassLoader + 运行期插桩），Rust 侧继续往 bionic/binder 深挖。动工之前先把"已经跑通的样本"固化成一键回归——产出速度不是瓶颈，验证才是。

### 1. 回归线

`tools\regress.ps1` + `tools\regress\apps.csv` + `tools\regress\baseline\`。

```
.\tools\regress.ps1                  # 全量：install -> run -> 截图 -> 与基线比对
.\tools\regress.ps1 -Only breezy     # 单样本
.\tools\regress.ps1 -NoInstall       # 复用已转换产物（改运行时才用）
.\tools\regress.ps1 -UpdateBaseline  # 接受当前截图为新基线
```

`apps.csv` 每行 `Name,Pkg,Source,Expect,WaitMs,Blocker`：

- `Expect=ok`：必须到首帧，且截图与基线差异 ≤2%（逐像素取三通道最大差，>24 记为差异；时钟/光标/动画的几像素不算）。
- `Expect=xfail`：必须**仍然失败**，且日志里仍含 `Blocker`。失败形态变了记 `DRIFT`，反而跑通了记 `FIXED`。
- `Expect=probe`：只记录，摸清后再提升。

`Source=installed` 表示用 `rootfs\data\app\<pkg>\base.apk` 当原始 APK（12 个已装包都有），先复制到 `.cache\regress\<stamp>\src\` 再 install，避免读写同一路径。产物落在 `.cache\regress\<stamp>\{logs,shots,src,summary.csv}`。有 `FAIL/DRIFT/SKIP` 则 exit 1。

脚本纯 ASCII、PS 5.1 兼容（`Parser::ParseFile` 校验过）。

### 2. 首跑就抓到三个问题

手工抽查只盯着当前在改的样本，`activitymanager` 和 `fdroid` 早就坏了却没人发现：

| 样本 | 现象 | 性质 |
|---|---|---|
| activitymanager | `VerifyError: Bad type on operand stack` @ `androidx/appcompat/widget/g1.n` | 真退化 |
| fdroid | 无首帧、无异常、exit 10 | 真退化（异常被 ACRA 吞了） |
| hellojni | `UnsatisfiedLinkError: a2w_native.dll: %1 is not a valid Win32 application` | 环境，见第 5 节 |

### 3. 两个退化同一个根因：CHECKCAST 插错了位置

`guardInvokespecial`（`d2ba743` 引入，为 DevCheck 的 R8 staticize 兜底）把 `CHECKCAST` 插在 `INVOKESPECIAL` **正前方**。但 receiver 在栈上位于**实参下面**，栈顶是最后一个实参：

```
static void n(g1, int[], int):        // appcompat
  0: aload_0   1: aload_1   2: iload_2
  3: checkcast g1                     // <- 作用在 int 上
  6: invokespecial TextView.setAutoSizeTextTypeUniformWithPresetSizes([II)V
```

DevCheck 当时能过，是因为它那条 staticize 调用**恰好没有额外实参**（`onCreate()V`），栈顶就是 receiver。带参数的调用一律炸。

修法（`DexConverter`）：

- `receiverPush(call)`：从 call 往前回走，按 `Type.getArgumentsAndReturnSizes` 算出实参占几个槽，逐个减掉指令的栈增量，减到 0 之后的**下一条**压栈指令才是 receiver，`CHECKCAST` 插在它后面。遇到 label/jump/switch 或算不出栈效果的指令就放弃这条调用，不猜。
- `stackDelta` / `primitiveDelta`：覆盖 load/store（含宽值）、数组、dup/pop、算术、转换、比较、字段与调用的栈效果；未知一律返回 null。
- `alreadyAssignable`：receiver 是 `ALOAD 0` 且方法描述符里 param0 的声明类型本来就满足校验器时，**不插** cast。coroutines 里绝大多数 staticize super 调用属于这种（`ChannelFlowOperator` 调 `ChannelFlow.collect`），以前全是白插的噪声。

**cast 目标是"当前类"，不是 call owner。** 这点绕了两次才回到原位，两次都是回归线当场拦下的：

1. 第一版按 call owner 判定"本来就兼容"，`devcheck` 立刻 `DRIFT`：`MainApp.onCreate$001(Application)` 里 `invokespecial Application.onCreate()V`，校验器要求 receiver 可赋值给 **MainApp**（JVMS 对 ACC_SUPER 的 invokespecial 规则），不是 Application。按 call owner 判就会跳过 cast，DevCheck 从 `libpairipcore.so` 退化成 `VerifyError`。
2. 第二版改成"call owner 是当前类的祖先才取当前类"，`fdroid` 又炸两处：Compose 的 `AndroidComposeView -> android/view/View`（`superClasses` 只有 app 类，走到 framework 就断，判不出祖先关系）、Room 的 `RepositoryDaoInt_Impl -> RepositoryDaoInt`（接口是 supertype 但不在**父类**链上）。

最终规则回到原来的那条：**一律 cast 到当前类**（`owner.name`），只是位置改对了，外加"param0 声明类型已等于当前类或其子类就不插"。上面四个样本按这条全部成立：DevCheck 插 cast，Compose / appcompat / coroutines / Room 直接跳过。

教训：`superClasses` 只是 app 内部的父类表，既不含 framework 也不含接口，拿它做"是否相关"的否定判断一定出错。xfail 样本的价值也在这里——它不只要求"仍然失败"，还要求"失败形态没变"，我自己这两次改坏都是它报出来的。

验证：activitymanager 恢复首帧（列表正常），fdroid 恢复首帧（Search 页、Recent searches、Categories 全在）。

### 4. 怎么把被吞掉的异常挖出来

fdroid 的日志只到 `start ...` 就没了，exit 10。`-Dapk2win.traceExit` 在 JDK 21 上装不上（`UnsupportedOperationException: The Security Manager is deprecated`，加 `-Djava.security.manager=allow` 也没救回来）。改用 `-Dapk2win.hostJvmArgs=-Drobolectric.logging=stdout`，ACRA 自己的 `E/ACRA` 日志就把真凶打出来了：

```
ClassCastException: FlowKt__CollectKt$launchIn$1 cannot be cast to ChannelFlowOperator
  at ChannelFlowOperator.collect$suspendImpl
```

同一个 loader，所以**不是**双加载器问题，就是上面那个 cast。教训：exit 10 = ACRA 收尾，先开 logcat 再猜。

### 5. 环境：native 产物被清零，磁盘见底

`native\target\release\a2w_native.dll` 是 **0 字节**（12/7 14:31:43），target 下所有 dll 副本同一时刻全被清零，cargo registry 缓存也只剩 61 MB。`apk2win.ps1` 只在 dll **不存在**时才重建，0 字节文件存在，所以不会自动修。

重编失败于 `LNK1201: error writing to program database`——不是代码问题，是 **G: 盘只剩 0.96 GB**。依赖源本身完好（dynarmic 24 MB / boost 139 MB / rustup 597 MB / cmake 143 MB）。

`G:\$RECYCLE.BIN` 占 **9.19 GB**。清空回收站即可腾出空间重编 native，但那是用户数据，未动。清掉的只有 Robolectric 每次运行留下的临时目录（`robolectric-AppHost_run*`、`robolectric-nativeruntime-assets`，可再生）。

所以当前 hellojni 的 FAIL 是环境性的，`Expect` 仍保留 `ok`，不降级成 xfail 掩盖它。

### 6. 样本状态

`editor`（org.billthefarmer.editor）首帧 9.5 s、`apotris` 首帧 5.3 s，都是这轮才确认的，editor 已提升为 `ok`。apotris 暂留 probe：它是 native 应用，DLL 修好后画面会变，现在落基线没意义。termux 仍卡 credential-encrypted SharedPreferences，mesh 无帧无异常。## M3.11 磁盘修好、native 复活，以及双加载器的真正形状

### 1. 环境恢复
用户清出空间后（G: 从 0.96 GB 到 7.45 GB），native 编译仍然 `LNK1201`。排查顺序：

- 最小复现：在 `native\target\linkprobe` 里用 cl.exe + link.exe /DEBUG 编译一个 `int main`，**成功写出 6.8 MB 的 pdb**。说明链接器和文件系统都没问题。
- 真正的病根是那次"全部产物同一时刻变成 0 字节"留下的烂场：cargo 认为各 crate 已经构建好，linker 却无法覆盖那些 0 字节的 .pdb。
- `Remove-Item native\target -Recurse -Force` 之后重建，`LNK1201` 消失。

新出现的失败是另一回事：`unicorn-engine-sys` 的 bindgen 打不开 NDK 的 `libclang.dll`（`LoadLibraryExW failed`）。文件本身完好（75 MB），所以先绕开它：**只编 dynarmic 后端**。

```
.\native\build.ps1 --no-default-features --features dynarmic     # 3 分 10 秒
```

产出 `a2w_native.dll` = 4 411 392 字节。hellojni 立刻恢复：`Hello from arm64 native code! (aarch64, 64-bit)`、`add(40,2)=42`、`reverse("apk2win")=niw2kpa`。

注意：`build.ps1` 里的 `$ErrorActionPreference='Continue'` 挡不住 PowerShell 把 cargo 的 stderr 包成 `NativeCommandError`，日志尾部会有一段吓人的红字，但 `Finished \`release\` profile` 才是结论。要干净的错误输出得用 `Start-Process -RedirectStandardError`。

### 2. 双加载器的真正形状（此前判断错了两处）

先用 `-Xlog:class+load=info:file=...` 全量记录一次 Breezy 启动（`.cache\logs\breezy-cls.txt`，10 551 条），再统计：

| | 数量 |
|---|---|
| 由沙箱定义（`__JVM_DefineClass__`） | 3 450 |
| 由宿主从 app.jar 加载 | 163 |
| **两边都有（重复定义）** | **119** |

关键在于 android 框架类也是两份：

```
[0.251s] android.app.Application source: file:/D:/Developing/apk2win/.deps/android-35-stubs.jar   ← 宿主
[1.001s] android.app.Application source: __JVM_DefineClass__                          ← 沙箱
[3.537s] android.view.View       source: __JVM_DefineClass__                          ← 沙箱
[5.409s] android.view.View       source: file:/.../android-35-stubs.jar                ← 宿主
```

即：**宿主加载器手里是 SDK 的 stub jar（方法体为空），沙箱手里是真正的 android-all**。两份都能"加载成功"，于是出现了一个完整但不干活的第二世界。

第二处误判：`InstrumentationConfiguration.shouldAcquire` 的默认返回值是 **true**（只有 `java.*`、`org.junit.*` 等被 `PACKAGES_TO_NEVER_ACQUIRE` 排除），并不是"只 acquire 少数包"。所以"把 app 的所有包加进 instrumentedPackages 才能消除双副本"这个结论是错的——`shouldAcquire` 根本不看 `instrumentedPackages`，它只看排除表。之前 `-Dapk2win.instrumentAll` 看起来有效，纯属它顺带改变了别的行为。

第三处：`org.robolectric.shadows.ClassNameResolver` 本身是**沙箱加载**的（4.653s），它为 `getApplicationClass` 解析 `org.breezyweather.BreezyWeather` 时也确实走沙箱（4.655s 定义成功）。第二份（5.411s，来自 app.jar）是**之后**才出现的——由 `AppComponentFactory.instantiateApplication(LoadedApk.getClassLoader(), className)` 这类入口带出来的，那条路上的 classloader 是宿主。

`Reflector` 里确实有 `ShadowContextImpl$ContextImplReflector.setClassLoader(ClassLoader)`，但它只能改 ContextImpl 的字段，改不了 LoadedApk，而且——

### 3. 我方代码根本来不及介入

在 `AppHost` 里加一个静态块（把 TCCL 钉到沙箱 + 打印 `[loaders]`），跑 Breezy 时 **一行都没打出来**，崩溃栈依旧是 `installAndCreateApplication ← beforeTest`。这说明 `Application` 的创建发生在沙箱加载 `AppHost` **之前**，所以任何写在 `AppHost.run()` 或它的静态初始化里的补救都太晚。

结论：**双加载器不是"配置没调对"，而是 Robolectric 环境的创建顺序 + 宿主 stub jar 共同决定的**。要单加载器，必须自己接管 `setUpApplicationState` / `installAndCreateApplication` 这一段——也就是"拆外壳"本身。这也正好解释了为什么必须拆：

- 宿主侧 `android-35-stubs.jar` 让 stub 版 android 类可以正常 resolve，于是跨世界的类型不匹配不会当场报错，而是拖到业务深处变成 `ClassCastException`；
- 沙箱侧真正的 android-all + 插桩无法和宿主侧共存于同一个对象图。

### 4. 状态
回归全绿（`no regressions`）：hello / activitymanager / installerx / fdroid / editor 五个 `PASS diff 0%`，hellojni 恢复首帧，libchecker / devcheck / breezy 三个 xfail 形态未变，apotris 首帧 5.7 s（probe）。

新增调试开关 `-Dapk2win.debugLoaders`（打印 AppHost 视角的加载器链与 TCCL）。它证明了自己跑不到，正好是第 3 节的证据。

### 5. 下一步（拆外壳的具体规格）
1. 不再走 JUnit：`HostMain` 直接构造 `SandboxClassLoader` + 自己的环境实现，不走 `RobolectricTestRunner`。
2. 环境实现只需要这些能力：注册 shadow、建 `ActivityThread`/`LoadedApk`/`ContextImpl`、`setUpApplicationState`、`setUpPackageStorage`、`RuntimeEnvironment` 的静态装配。可以从 `AndroidTestEnvironment` 逐段抄，但**必须自己持有 `LoadedApk` 的 classloader**，保证它等于沙箱加载器。
3. 宿主 `-cp` 去掉 `android-35-stubs.jar` 与 app.jar，app.jar 只进沙箱（`addURL` 或自己拼 URL 列表），这样宿主压根看不到 app 与 android 类，两个世界塌成一个。
4. 完成上述三点后，Robolectric 只剩 shadow 库和 android-all 的代码量，JUnit runner、沙箱 Instrumentation、stub jar 全部可以删掉。

## M3.12 单加载器落地：app 与 android 只剩一份

### 1. 做法

`app.jar` 不再进宿主 classpath，改由 `Apk2winRunner.configureSandbox` 反射调 `SandboxClassLoader.addURL` 挂到沙箱（`SandboxTestRunner.classBlock` 里调用，早于 `beforeTest`，所以早于 `Application` 创建——这正是 M3.11 第 3 节"我方代码来不及介入"的解法）。`config/` 目录仍留在宿主 `-cp`：它只有 `test_config.properties`，没有 class，宿主看不到就跑不成测试环境（撤掉会退化成 `org.robolectric.default` + `no handler for intent .../.MainActivity`）。

第二个必须处理的点：`AndroidConfigurer` 无条件 `doNotAcquirePackage("kotlin.")`，app 自带的 67 个 `kotlin.*` 类于是又只从宿主加载，`NoClassDefFoundError: kotlin/jvm/internal/l`。新增 `AppAwareConfig extends InstrumentationConfiguration`，反射复制基类 9 个字段，只对 app.jar 里**确实存在**的 `kotlin.` 类返回 `shouldAcquire=true`。第一版放行整个 app.jar，F-Droid 立刻 `IllegalAccessError: org.bouncycastle.jcajce.provider.digest.KMacSpi`（app 在 `app` loader、`SHA3$Mappings` 在沙箱），收窄到 `kotlin.` 后恢复。

宿主的 `android-35-stubs.jar` **不能撤**：把它挪到 `-Xbootclasspath/a:` 会让 hello 命中 `Stub!`（`android.os.BaseBundle.<init>` 抛 `RuntimeException: Stub!`），自建最小 stubs 又会在 `@Config` 成员默认值解析 `android.app.Application` 的继承链时 `TypeNotPresentException`。它只负责"让宿主的注解/反射看得见这些类型名"，沙箱对 android 类仍然优先取 android-all（否则一切都是 `Stub!`）。

### 2. 结果

回归五连 `PASS diff 0%`：hello / hellojni / activitymanager / installerx / fdroid / editor。特别是 **fdroid 的 bouncycastle 退化被这一改修好**（此前 `regress-sixth` 里还是 FAIL）。breezy 从 `ClassCastException` 一路推进到 `Application.onCreate`，说明双副本问题确实消失。

`installerx` 有一次 `FAIL diff 12.99%`，截图停在"配置"页——是上一轮崩溃留下的 SharedPreferences 记住了 tab，重新 install（清 data）后 `PASS diff 0%`。教训：改运行时后要重装，不能 `-NoInstall` 复用数据目录。

### 3. breezy 的新卡点：转换器把 `new` 的类型配错

双加载器消失后，暴露的是一串 `VerifyError`，全部落在 `DexConverter.fixDirectSuperclassInstantiations`：DEX 允许 `new-instance X` + `invoke-direct Y.<init>`（Y 是祖先），dex2jar 把 `new` 改写成 Y，而且**会重排相邻两个 `new`**，于是"第 k 个 `new` 对应第 k 个 DEX 分配"这条规则在大 Compose 方法里就错了。

逐个对上的三个站点（`tools\DexCode.java` vs `javap -c`）：

| 站点 | 现象 | DEX | 字节码 |
|---|---|---|---|
| `androidx/work/impl/v.a` @1094 | `putfield o7/e.a` 收到 `nc/b` | `new-instance o7/e` + `Object.<init>` | `new java/lang/Object` |
| `androidx/compose/animation/core/u.<init>(View)` @31 | `putfield a0.t` 收到 `yh/b` | `new-instance a0` + `yh/b.<init>` | `new yh/b`（`a0 extends yh/b`） |
| `k2/a.apply` @2551 | 实参 `ArrayList` 不是 `pi/a` | `new-instance pi/a` + `pi/a.<init>(J)V` | `new java/util/ArrayList` + `ArrayList.<init>(J)V` |

试过的修法：类型配对 + 用途配对（`requiredType` 从字段/溢出到局部变量再 `putfield` 的 owner 反推真正的类型），能把 `u(View)` 修对，但 `activitymanager`/`installerx`/`fdroid`/`libchecker` 四个样本立刻 `VerifyError` 退化（`j4.d.a` 里 `new IllegalStateException` 与 `new StringBuilder` 被对调）。**结论：靠 `new` 的类型和用途猜不可靠，必须回到 DEX 的寄存器流**（`new-instance vR,T` 后面跟的 `invoke-direct {vR,...}` 才是权威配对）。改动已存到分支 `wip/dex-new-typing`，`main` 回退到 c6 逻辑，回归恢复全绿。

### 4. 拆外壳的下一步（规格已细化）

M3.11 第 5 节那三条里，第 3 条（app.jar 只进沙箱）本段已完成。还剩：

1. `HostMain` 不走 `JUnitCore`：`AppHost` 的 `@RunWith`/`@Config`/`@GraphicsMode`/`@LooperMode` 全部去掉。
2. 自己装配环境。已确认可用的公开入口：`AndroidTestEnvironment(Sdk compileSdk, Sdk runtimeSdk, ShadowProvider[], TestEnvironmentLifecyclePlugin[])` 是 public 构造器，`setUpApplicationState(String, ConfigurationStrategy.Configuration, AndroidManifest)` 是 public 方法；`SandboxManager.SandboxBuilder.build(InstrumentationConfiguration, Sdk, Sdk, ResourcesMode.Mode, SQLiteMode.Mode)` 也能直接调。所以外壳不必重写环境，只要**自己持有 `Configuration` + `AndroidManifest` + `ShadowProvider[]` 并把 `LoadedApk` 的 classloader 钉成沙箱加载器**，剩下交给 `AndroidTestEnvironment`。
3. 之后 `junit-4.13.2.jar`、`junit-4.18.1.jar`（Robolectric 的 JUnit 适配层）、`android-35-stubs.jar` 才可能真正删掉。

## M3.13 两个新样本的结论，以及转换器配对的三次失败

### 1. `flar2.devcheck`（DevCheck v6.61）：跑不了，两个独立原因

`MainApp.<clinit>` → `com.pairip.StartupLauncher.launch` → `VMRunner.<clinit>` → `UnsatisfiedLinkError: dlopen failed: library "libpairipcore.so" not found`。

- 手上的文件是 AAB 的 `base.apk`（23,897,020 B），`jar tf` 里**没有任何 `lib/` 条目**，`lib/arm64-v8a/libpairipcore.so` 在单独的 arm64 split 里。
- 就算补上也没用：PairIP 是 Play 的加固壳，真实逻辑在 `assets/` 下 34 个 16 位随机名文件里，由 native VM 解密后执行。转换产物 3972 个类里 `com/pairip/` 只有 13 个。

回归里继续 `xfail: libpairipcore.so`。想看画面只能找 v5.x 那类没上壳的老版本。

### 2. `设备信息by流舟 vv2.9.16`（`com.liuzh.deviceinfo`）：装得上、能启动，卡在转换器

干净包：单 `classes.dex` 7.7 MB，只有 Bugly/umeng 四个 ABI 的 so，无壳。

- 安装：`-Xmx192m` 直接 `OutOfMemoryError`，`-Xmx1500m` 过。所以 `build.gradle` 的 `applicationDefaultJvmArgs` 从 `-Xmx192m` 提到 `-Xmx1024m`（够跑这个 7.7 MB dex 的 1067 个类）。
- 运行：`SplashActivity.onCreate` 先撞 `VerifyError a/a.t`（`LayoutInflater.MaterialButton` 那一处），再撞 `C0/b.run()V @2510`：`Type 'J2/c' is not assignable to 'D1/j'`。两处都是 dex2jar 把 `new` 的类型配错。
- 已作为 `probe` 进 `tools\regress\apps.csv`（`Source=installed`，避开中文路径），下一次全量回归会重转并记录它停在哪个类。

### 3. 转换器配对：三次尝试全部被证伪

`C0/b.run` 的 DEX 分配序列是 `J2/b, D1/j, J2/c, J2/b, D1/j, J2/c`，字节码那段却是 `new J2/b, new J2/c, new J2/c`。DEX 真正要的 `D1/j` 在字节码里根本没出现，而 `J2/c` 多了一份。

| 修法 | 依据 | 结果 |
|---|---|---|
| 规则 A：从使用点反推所需类型（`putfield` 字段类型、溢出到局部再 `CHECKCAST`/`invokevirtual` 的 owner） | 对象落地处 | 修好 `a/a.t`，但 c7 让 installerx（`Call to wrong <init> method`）、fdroid（`Bad type on operand stack`）、libchecker、apotris、termux 同时退化 |
| 规则 B：`new` 的类不声明正在调的 `<init>`，而恰好只有一个分配声明 | 构造器存在性 | c8 仍坏：`J2/c` 因为有合成 `(int,Object)` 构造器而与 `D1/j` 无法区分；fdroid 的 `new ApplicationComponentManager` 反而被搜到**内层对象**的 `Hilt_App$1.<init>` 上 |
| 规则 C：按类型做方法级普查（DEX 计数 vs 字节码计数） | 多重集对比 | 方法级计数恰好平衡（别的分支里有 `new D1/j` 抵掉），真正矛盾只在基本块级，方法级无从判定 |

最终把 `DexConverter` 回退到 c6 逻辑，`CONVERTER_VERSION` 提到 **c9** 以便重转。

结论（写给下一步）：**在字节码侧推断 `new` 的类型不可靠**——类型、用途、构造器存在性都能被合成类同时满足。权威信息只在 DEX 侧：`new-instance vR, T` 后面必然跟 `invoke-direct {vR, ...}, T.<init>`。下一步应先把**字节码局部槽 ↔ DEX 寄存器 `vR`** 的映射建起来（dex2jar 对每个方法的槽位分配是稳定的），再用它做一对一配对，这样 `J2/c` 与 `D1/j` 不需猜。

### 4. 环境事故：G 盘被回收站撑满，以及回归脚本没有超时

本轮多次重装和全量回归之后，G（16 GB）变成 0 字节可用，`fsutil volume diskfree` 与 `Get-Volume` 都报 0，任何写入（含 Robolectric 复制 nativeruntime 资产）都失败。占空间的是 `G:\$RECYCLE.BIN`：9.85 GB，其中 13095 条经 `$I*` 元数据反查确认来自 `D:\Developing\apk2win`（历轮 regress 目录、native 中间产物、旧 app.jar 与 base.apk 副本）。

- `Remove-Item`（PS 5.1）删这些文件时实际是把它们**搬进回收站**，所以"删了但不释放"。回收站里的条目对普通用户 `DELETE` 直接被拒（`Access denied`，文件本身可读可写），`Clear-RecycleBin` 与 `rd /s /q` 都卡住。
- 有效的绕法是**截断**：`[IO.File]::Open($path,'Open','ReadWrite').SetLength(0)`，只需写权限，一次回收 8.6 GB（598 个 ≥2 MB 的文件）。以后清盘优先用这个，不要指望 `Remove-Item`。
- `tools\regress.ps1` 同步等待 `apk2win.ps1 run`，**没有硬超时**。mesh 的子 JVM 会无视 `-Dapk2win.maxSeconds` 挂住（卡在启动早期，监督线程没接管），整条回归就停在那里，本段手动杀过两次。下一步应给每个样本加 `WaitForExit(ms)` + 超时 `Stop-Java`。


## M3.14 LibChecker 打通：Unsafe、主循环防护、ohos 桩

`com.absinthe.libchecker` 2.4.2 现在到首帧（`first frame 20.8s`），画面与基线 `diff 0%`，回归里已从 `xfail` 提升为 `ok`。它之前是三件套里最难的一个，卡点全在 `Application` 启动阶段，分四层剥掉：

1. **`sun.misc.Unsafe`**。`org.lsposed.hiddenapibypass` 的 `<clinit>` 用反射拿 `Unsafe`（`Class.getDeclaredMethod("getUnsafe")`），所以改 `INVOKESTATIC` 打不中。`UnsafeGetRewriter` 改成把**类字面量**换成 `apk2win.runtime.UnsafeAccess`，那个类的字段和方法沿用 JDK 的同名同签名，于是库自己的反射查得到；`--add-opens jdk.unsupported/sun.misc=ALL-UNNAMED` 让它读到真的那个。
2. **`Looper.loop()` 死循环**。防闪退库会往主 looper post 一个 `while (true) { try { Looper.loop(); } catch {} }`。真机上这是"重启主循环"，这里主循环由 `AppHost` 驱动，嵌套的那层永远不返回——libchecker 就挂在 `RuntimeEnvironment.setQualifiers` 里 idle 的时候。`LooperSupport.loop()` 在主线程直接返回，`LooperLoopRewriter` 再把跳回自身的那条 `goto` 改成 `return`，否则空转会烧满一个核。
3. **`ohos/` 命名空间**。一个跨平台 AAR 把鸿蒙那一半留在 DEX 里，`ya.e` 的 `ServiceLoader` 在初始化时解析 `ohos.app.AbilityContext`，Android 包里根本没有这个类。转换器现在给**每个被引用的 `ohos/` 类型造桩**，类还是接口由引用方式决定（`extends` / `invokeinterface` / `NEW`），并把 `ohos/` 当作框架父类来转发构造器。注意 `gb/a` 是 `class gb/a extends ohos.app.AbilityContext`、`yc/a` 又继承 `gb/a` 并把 `this` 传给接受该类型的调用，所以**不能**把 `gb/a` 改成继承 `Object`——那样 `yc/a` 校验失败（试过，报 `Bad type on operand stack`）。

接入顺序变成 `NativeRewriter(PathCallRewriter(LooperLoopRewriter(UnsafeGetRewriter(in))))`，`CONVERTER_VERSION` 到 c14。

## M3.15 Breezy 越过 VerifyError，卡在 WAL 的共享内存

`org.breezyweather` 6.1.1 现在过了全部字节码校验，进到打开数据库，最后停在 `PRAGMA journal_mode` 的 `SQLITE_IOERR_SHORT_READ`。中间四层：

1. **`new`/`<init>` 配对的三种错位**（都是 d8 把空构造器合并到祖先造成的）：
   - DEX 分配序列按**位置**对齐不可靠：dex2jar 会丢一条 `new`（`k9/a.j` 里 `y/q1` DEX 四次、字节码三次），而且**顺序也会换**（`androidx/work/q0.P` 先出 `new j0` 再出 `MutableLiveData`）。第一次对不上之后整段静默跳过，留下 `new b0/a`（抽象类）和 `new Object`（方法返回 `androidx.work.d0`）。改成认领剩余未匹配项。
   - `invokespecial` 可以指向祖先而 `new` 本身没错：`new-instance androidx/collection/f; invoke-direct androidx/collection/n1.<init>` 被 JVM 判 `Call to wrong <init>`。这时即使 `new` 不用改，也要把构造器改到分配的类。
   - 构造器不一定能从 `new` 的 `DUP` 后面找到：dex2jar 会把对象存进局部槽再算参数（`new; astore; ...; aload; invokespecial`），`androidx/work/impl/model/f.invoke` 只用这一种形态。补了这种配对，并且**嵌套分配要按深度跳过**，否则外层会被配上内层的构造器（`org/breezyweather/i.e()` 就是这样错了一轮）。
2. **native 侧一批文件 syscall**（全部由 `APK2WIN_SYSCALL_LOG` 逐个暴露）：`pread64`/`pwrite64`(67/68)、`gettimeofday`(169)、`fcntl`(25)、`ioctl`(29 → ENOTTY)、`fsync`/`fdatasync`(81/82)、`unlinkat`/`renameat`/`mkdirat`(34/35/38)、`nanosleep`(101)。
3. **`F_GETLK` 必须写回裁决**。打点显示 97 次 `fcntl` 全部成功、却重试了 89 次 `nanosleep`：`F_GETLK` 是"把结果写进 `struct flock`"的调用，我们返回 0 却没填，SQLite 读到栈上的垃圾就认定有别的进程持写锁。arm64 的 `struct flock64` 是 `short l_type, short l_whence` 之后 8 字节对齐的 `l_start@8 / l_len@16 / l_pid@24`，写 `l_type = F_UNLCK` 即可。
4. **剩下的缺口是 WAL 的 `-shm`**。日志显示 `ftruncate` 把 `-wal` 截到 3 字节后，按 4096 步长逐页写 1 字节，接着要 `mmap` 这块共享内存——而 shim 的 `mmap` 只做匿名映射（`flags=0x22, fd=-1`）。这不是一行的修补，需要**文件映射**这一层（`mmap(MAP_SHARED, fd)` + `msync` + `munmap` 回写）。`tools\regress\apps.csv` 里 breezy 的 blocker 写的是 `sqlite nativeOpen`，实际停在 WAL 阶段。

上一章"在字节码侧推断 `new` 的类型不可靠"仍然成立，但现在有了更省的做法：**不推断类型，只认领 DEX 的那一份分配**，一对一匹配不需要槽位映射。

## M3.16 Termux 打通：会话自杀、伪造描述符，最后把终端搬进 JVM

`com.termux` 0.118.3 现在进到终端（绿字 `Welcome to Termux!`、`$` 提示符、底部 ESC/CTRL/ALT/方向键栏），过程 15 秒以上不再自杀，回归里已从 `probe` 提升为 `ok`（`diff 0%`，首帧 26.3 s）。三层，每一层都在上一个修好后才露出来。

### 1. 会话不是读失败，是 waitFor 立刻返回

先前的判断（"reader 读不到 → session 结束 → service stopSelf → unbind → finish"）链对了但起点错了。真正的原因在 `TerminalSession$3`：

```
0: getfield mShellPid
7: invokestatic com/termux/terminal/JNI.waitFor:(I)I
10: istore_1
...
30: Handler.obtainMessage(4, Integer.valueOf(pid)) → sendMessage
```

`waitFor` 一返回就发 message 4，主线程 `onSessionFinished → removeFinishedSession → finishActivityIfNotFinishing`。我们的 syscall 层 `wait4` 对假 pid 立即回 `ECHILD`，所以**无论 pty 好不好，会话都会在一帧之内结束**。

定位手段值得留着：`FinishProbe.finish(Activity)` 在 `PathCallRewriter` 里替换 `INVOKEVIRTUAL finish()V`，先把堆栈打出来再调真 `finish()`。注意 dex 里 `TermuxActivity.this.finish()` 的 owner 是 **`com/termux/app/TermuxActivity`** 而不是 `android/app/Activity`，只按后者匹配会一条都改不到、堆栈什么都不打（第一次就是这么白跑的）。

修法：`JNI.waitFor` 重定向到 `PtyProcess.waitFor`，睡到应用退出为止。

### 2. 伪造的 `FileDescriptor` 读不出数据

`TerminalSession.wrapFileDescriptor` 只写 `FileDescriptor#fd`。Windows JDK 的读取路径优先看 `handle`，新对象是 0（不是 -1），`handleval()` 于是不回落 `_get_osfhandle(fd)`，第一次 `read` 就失败。`PtyFd.wrap` 把 `handle` 设成 `-1L` 是对的，但即便这样 CRT 描述符表这一环仍不可靠——native 侧 `_open_osfhandle` 出来的 fd 与 JVM 内部 `FileInputStream` 实际走的句柄不是一回事，容忍度太低，不值得继续调。

### 3. 终端整体搬进 JVM

`PtyStream` 用一对 `PipedInputStream`/`PipedOutputStream` 表示一个会话：`createSubprocess` 返回一个 id（101 起），并起一个 daemon 线程扮演 shell（欢迎语、回显、退格、`clear`/`help`/`echo`/`exit` 内建，其他命令回 `command not found`）。转换器把

- `INVOKESTATIC com/termux/terminal/JNI.createSubprocess(...)I` → `PtyStream.createSubprocess(...)I`（同签名，顺手把 `pid[0]` 填一个像样的值）；
- `com/termux/terminal/TerminalSession$1` 和 `$2` 里的 `NEW java/io/FileInputStream` / `FileOutputStream` → `PtyInputStream` / `PtyOutputStream`，构造器同为 `(FileDescriptor)`，内部按 descriptor 的 `fd` 数值查会话，查不到就回落到真文件流；
- 这两个线程里 `invokevirtual FileInputStream/FileOutputStream.*` 的 owner 改到 `InputStream`/`OutputStream`（改类后 receiver 类型变了，不改 owner 直接 `Bad type on operand stack`）。

两个必须知道的坑：

1. **改 `NEW` 会连带栈帧失效。** 原 `StackMapTable` 里还是 `java/io/FileInputStream`，`ClassWriter(reader, 0)` 原样保留就报 `VerifyError: Bad type on operand stack`。只对 `TerminalSession$1/$2` 这两个类切到 `COMPUTE_FRAMES`（自定义 `getCommonSuperClass` 在类不在 classpath 时回落 `Object`），其余类保持原帧不动。
2. **`--add-opens java.base/java.io=ALL-UNNAMED` 必须留着**，`PtyFd.number()` 要读 `fd` 私有字段。

### 4. 诊断开关的收敛

`FinishProbe` 的堆栈、`ActivityStack` 的字段 dump 现在都只在 `-Dapk2win.appLog=true` 时输出，正常跑不再刷屏。`native/src/pty.rs` 与 `runtime.rs` 的 pty/`clone`/`wait4`/`kill` 部分保留（`/dev/ptmx` 仍是设备层入口），但当前链路不再经过它。

### 5. 还没做的

`bash` 本身没有 fork 出来——现在的 shell 是 Java 侧模拟的。要真跑命令仍需 guest 多进程（fork 复制 CPU 实例 + `execve` 加载 guest ELF），`usr/bin/ls` 与 `usr/lib/libc++_shared.so` 也缺，那是下一阶段的事。另外 `G:\data` 到 `rootfs\data` 的 junction 是手工建的，尚未写进初始化流程。

## M3.17 自研方法体翻译器：不再修 dex2jar 的 IR

Device Info（`26c44e9`）和 Meshtastic（`508fa8d`）连着两轮都在修同一类问题：dex2jar 把 DEX 翻成它自己的中间表示再出字节码，`new` 和构造器的配对、宽类型局部槽、`-` 被改名成 `_` 都会在这一步丢信息，我们只能事后从字节码猜回来。Meshtastic 的 `CotXmlParser.parse` 更是让 dex2jar 的寄存器分配吃掉 1 GB 以上（`9e98f54` 先加了按方法的 OOM 兜底）。于是换路线：**方法体自己逐条翻译，dex2jar 只出类骨架**（`5744aca`，converter c66）。

### 1. DirectTranslator 的做法

- **一个 DEX 寄存器按类型拆成多个 JVM 局部**（I/F/J/D/L 各一个），类型由一个小的数据流推断决定（掩码求交）。不需要像 dex2jar 那样先合并寄存器再拆。
- **未初始化对象原样放在局部里**。JVM 允许 `new` 的结果存进局部，`invokespecial <init>` 会初始化所有副本，所以分配和构造器**天然配对**，前面几轮的配对补丁对这些方法都不再需要。
- **异常范围按指令切**：try 块里每条可能抛异常的指令单独一段 JVM 范围，在它第一次写局部之前结束。这和 ART 的语义一致（处理器只合并可抛指令执行前的状态）；不这样做 Breezy 会报 23 个 `Method owner expected Class found Object`。
- **活跃性分析 + 按使用次数重排局部编号**：常量和 move 只写之后真会读的那种类型，大方法才装得下，ASM 算栈帧也不会超 `ComputeLimits`（后处理阶段的上限也已调高）。
- **大的 `fill-array-data`** 用 Latin-1 字符串常量分块存，运行时经 `java.nio` 解码，避免方法体超 64 KB。
- **数组元素类型等推断收敛后才定**，否则 `Exif.toString` 这类方法会在中途按 null 数组选错类型。

翻译不了的方法（`invoke-custom`、`const-method-handle` 等）退回 dex2jar；dex2jar 也失败或 OOM 的，写成抛 `RuntimeException("apk2win: ... was not converted")` 的桩方法，而不是让整个类加载失败。

### 2. 结果

| | 直接翻译 | 转换耗时 |
|---|---|---|
| Breezy Weather | 61706/61706 方法 | 26 s → 13 s |
| Meshtastic | 95546/95546 方法 | 136 s → 60 s |

Meshtastic 从"没画面"到**首帧 6.3 s**。全量回归无退化：10 个 ok 样本 `diff 0%`，devcheck 仍是预期失败（`libpairipcore.so`），apotris、mesh 是 probe。

### 3. 顺带修的 LibChecker 回归

`UnsafeGetRewriter` 原来靠"`ldc "getUnsafe"` 紧挨着反射调用"来认 hiddenapibypass 的写法，新翻译器出的字节码顺序不同就漏了（`SecurityException: Unsafe`）。现在改成：只要类的常量池提到 `sun/misc/Unsafe`，就把其中的 `Class.getDeclaredMethod/getMethod/getDeclaredField/getField` 改成调 `UnsafeAccess` 的同名静态方法，问到 `Unsafe` 的 `getUnsafe`/`theUnsafe` 时返回我们的，其余转给 JDK。

### 4. 开关与遗留

- `-Dapk2win.directTranslate=false` 退回 dex2jar；`-Dapk2win.directDebug=true` 打印退回的方法和原因；`-Dapk2win.directTrace=<类->方法>` 打印逐条指令的推断状态。
- dex2jar 专用的修补（`new` 配对、宽槽播种、`retargetSuperclassInits`）现在**跳过直接翻译的方法**，只作用于退回 dex2jar 的那些。等更多样本验证没有退回后，可以整体删掉。
- 管理器和快捷方式启动 `run` 用 `-Xmx1024m`（升级转换器后首次 `run` 会重转）。

## M3.18 启动剖析：时间和内存花在哪

用户觉得"太重"，先量。数字都是这台机器上 `-Dapk2win.script=wait:N;quit` 跑出来的 `[apk2win] startup:` 行，内存是轮询 `Get-Process java` 的峰值。

| 应用 | 首帧 | 应用 JVM 峰值工作集 |
|---|---|---|
| hello | 4.7 s | 336 MB |
| Editor | 4.8 s | 343 MB |
| Breezy Weather | 6.5 s | 440 MB |
| Meshtastic | 6.0 s | 446 MB |

启动器 JVM 约 45 MB。启动后空闲 CPU 接近 0，没有忙等。

**Breezy 的时间线**：JVM 起来 0.3 s → 沙箱就绪约 3.3 s → `onCreate` 结束约 5.6 s → 首帧约 6.5 s。用 jstack 每 200 ms 采样一次（JFR 在这里几乎采不到样本：时间都在 VM 内部，执行采样器会跳过 `_thread_in_vm` 的线程），沙箱阶段的样本几乎都落在 `SandboxClassLoader.loadClass → maybeInstrumentClass → getByteCode / getResource / defineClass`：从 jar 读字节、查资源（含目录 URL 的文件存在检查）、定义类。`-Xlog:class+load` 统计：共约 1.97 万个类，其中 7559 个由沙箱 `defineClass`，**7265 个是 invokedynamic 生成的 LambdaForm 隐藏类**（Robolectric 预插桩的 android-all 里每个可 shadow 的调用点都走 indy），JDK 自身 3084 个，bcprov 498 个。

**试过的 JVM 开关**（Breezy，各跑两次）：

| 开关 | 首帧 | 结论 |
|---|---|---|
| 无 | 6.4–6.6 s | 基线 |
| `-XX:-BytecodeVerificationRemote` | 5.9–6.1 s | 省 0.5 s，但丢掉校验这层保护，不值 |
| 静态 CDS（只含 JDK 与宿主 jar 的类 + 预生成的 LambdaForm holder） | 6.0 s | 省 0.3–0.5 s，安全，34 MB |
| 动态 CDS（`-XX:+AutoCreateSharedArchive`，含沙箱类） | 4.6 s（共享归档 5.0 s） | 省 1.5–2 s，**但会崩 JVM** |

动态 CDS 的崩溃：用 hello 录的归档跑 Termux，`android.widget.Scroller` 从归档加载，它的 `new Scroller$ViscousFluidInterpolator`（hello 没用到、未归档）在解析时 `EXCEPTION_ACCESS_VIOLATION`（`jvm.dll+0x146fe0`，读 `0x6c`）。用 Termux 自己录的归档则正常（5.3 → 4.0 s），所以问题是**归档里的自定义加载器类去解析一个不在归档里的类**——任何应用走到录制时没走过的路径都可能触发。JDK 21.0.13，本机没有别的 JDK 可对比。首次录制那一跑也很慢（约 15–20 s）。

所以 `-Dapk2win.cds=true` 只作为实验开关保留（共享归档 `.cache/cds/host.jsa`），默认关。为了让所有应用能共用一个归档，`test_config.properties` 不再放到宿主类路径上：`Apk2winRunner.getBuildSystemApiProperties()` 直接从 `-Dapk2win.configDir` 读。

**往下减重的方向**（按收益/风险排序）：

1. 静态 CDS 默认开：安全、省约 0.4 s，需要一个生成步骤（录 classlist → `-Xshare:dump`），可以在安装时或首次启动后台做。
2. 减少 indy：Robolectric 的预插桩 jar 是 `-i7`（invokedynamic）版本，7000 多个 LambdaForm 是它的代价。若有非 indy 的插桩方式或自己离线插桩，可能省掉一大块沙箱时间和元空间。
3. 只加载用得到的东西：bcprov（498 类）、conscrypt、JUnit 外壳都在启动路径上，可按需延迟。
4. 解决动态 CDS 的崩溃（换 JDK 版本验证，或保证录制时把相关框架类全部加载）后再考虑默认开。

### 不插桩行不行：插桩用量统计（`tools/ShadowScan.java`）

完全不插桩不行：框架里的 native 方法、system_server 里的服务、硬件初始化都靠 shadow 顶替。但 Robolectric 的预插桩 jar 是**全量**拦截，统计（SDK 35）：

| 项 | 数量 |
|---|---|
| android-all 类 / 方法 | 53162 / 876324 |
| 被改成 indy 分派桩的方法（原体改名 `$$robo$$…`） | 约 32 万（286184 个原体） |
| indy 调用点 | 330245：方法分派 243477、静态 38070、构造/`__robo_data__` 初始化 32449、拦截器（intrinsic）1894，其余是普通 lambda/字符串拼接 |
| 带 `__robo_data__`（每个对象挂一个 shadow 实例的槽）的类 | 32449 |
| SDK 35 生效的 shadow（含 apk2win 自己的 3 个） | 603 个，落在 **536 个类**上 |
| `@Implementation` 方法 | **3767** |

也就是说，**约 99% 的分派桩查完 shadow 发现没有，再调回原方法**；运行时那 7000 多个 LambdaForm 就是这些桩链接时生成的。只拦截有 shadow 的方法、并且离线直接绑定（`invokestatic` 到 shadow 实现）就能省掉绝大部分。

离线绑定要处理的特殊情况：

- **shadowPicker：106 个**，几乎全是图形（legacy / native 两套）、`Looper`/`MessageQueue`/`SystemClock`（legacy / paused）、`AssetManager`（二进制 / 旧版）、SQLite。我们的运行模式是固定的，离线时按当前配置选定即可。
- **shadow 类继承另一个 shadow：110 个**，绑定时要沿 shadow 的父类链找实现。
- **`__constructor__` 实现 48 个、`__staticInitializer__` 实现 17 个**：构造器和静态初始化也要能被替换。
- **有实例状态的 shadow 244 个、`@RealObject` 251 个**：这些类及其子类的对象仍需要挂 shadow 实例；其余 3 万多个类的 `__robo_data__` 初始化可以去掉。
- `@Resetter` 198 个：测试之间重置用，我们不重置，可忽略。
- `looseSignatures`、`callThroughByDefault=false`、`inheritImplementationMethods`：SDK 35 下都是 0。
- 1894 个拦截器调用点（`System.nanoTime` 等换成虚拟时钟之类）要保留，但同样可以离线改成直接调用。
- `reflector` 的 `@Direct` 调用按 `$$robo$$` 名字找原体，所以被 shadow 的方法要保持现在的改名方式。

### 精简框架（`LeanFramework`）：只让有 shadow 的方法走 Robolectric 分派

依据上面的统计做的第一步。`InvokeDynamicSupport.bootstrap/bootstrapStatic` 的引导参数就是 `(MethodHandle original, int isNative)`；`ShadowWrangler.findShadowMethodHandle` 只查**定义类的精确 shadow**（再沿 shadow 自己的父类链找），找不到且非 native 就绑定 `original`。所以把这类调用点直接改成 `invokespecial/invokestatic original` 与运行时行为等价。

保守规则：native（flags = 1）一律保留；方法名与该类**任一** shadow（所有 picker 候选、所有 SDK 范围、沿 shadow 父类链）的 `@Implementation`/`@Filter` 方法名相同的保留（只比名字，不比签名）。另外 `$$robo$init` 里的 `bootstrapInit`：类及其框架父类链上都没有 shadow 时，Robolectric 存的是 `ShadowWrangler.NO_SHADOW` 这个没人比较的哨兵，改成存 `null`。静态初始化走的是普通调用 `RobolectricInternals.classInitializing`，拦截器（`bootstrapIntrinsic`）不动。

结果：272767 个调用点改直接调用，保留 8780 个（4143 有 shadow、4637 native）；28496 个类去掉 shadow 创建、3953 个保留。生成约 30 秒，放在 `.cache/lean/`（`stamp.txt` 记录版本、源 jar 与每个 shadow jar 的大小和时间，变了就重建；最初只记 jar 名，新增的 shadow 不会触发重建，M3.19 修掉）。

| | 首帧（第二次起） | 加载类数 | LambdaForm |
|---|---|---|---|
| hello 原版 → 精简 | 4.7 → 3.9 s | | |
| Breezy 原版 → 精简 | 6.5 → 5.4 s | 19.7k → 15.5k | 7265 → 3075 |

去掉 shadow 创建对 LambdaForm 数几乎没影响（3094 → 3075），剩下的主要来自保留的 shadow/native 调用点和应用自己的 lambda。下一步可以把保留的 shadow 调用点也离线直接绑定到 shadow 方法（要处理 picker、`__constructor__`、`@RealObject` 注入），或把 native 调用点绑定到 Robolectric 的 native 实现。

## M3.19 Breezy 的重建循环与权限请求

用户在 Breezy 里设了按地点昼夜切换深色模式之后，每次启动都在 `ActivityController.recreate` 里 NPE（关掉精简框架也一样）。

- 起因：`HomeFragment` 在 `onStart` 里给 AppCompat 设本地夜间模式，AppCompat 对同一个 Activity 调了**两次** `recreate()`。Robolectric 的 `ShadowActivity.recreate` 每次都往主 looper 投一个 `controller.recreate()`，第二个把刚重建好的新 Activity 又重建一遍；而且是在 `setup()` 的 `visible()` idle 里嵌套执行。
- 即使只执行一次、放到顶层：`controller.recreate()` 在 `visible()` 之后马上 `windowFocusChanged()`，要新窗口的 `ViewRootImpl`；我们的 vsync 是暂停的（`AppStorage.setUpFrameClock`，帧回调推迟 16 ms），idle 不推进时钟，第一次 traversal 不发生，`requireNonNull` 失败。
- 修法 `ShadowActivityRecreate`（继承 `ShadowActivity`）：`recreate()` 只记一个请求（同一实例多次调用合并，与真机一致）；`ActivityStack.update()` 每帧在顶层执行重建；重建期间 shadow `Activity.makeVisible()`，窗口一加上就直接调 `ViewRootImpl.doTraversal()`。原方法用自定义 `@ForType(Activity.class)` + `@Direct` 调（Robolectric 的 `ActivityReflector.makeVisible` 不是 `@Direct`，会递归）。
- 运行时权限请求（`android.content.pm.action.REQUEST_PERMISSIONS`）以前被当成外部 intent 丢掉，应用一直等结果（用户看到“黑屏”）。现在按 `checkSelfPermission` 的结果立即回复，相当于用户拒绝；安装时已授予的照常授予。
- `Home.frameworkDeps()` 的戳改为记录每个 shadow jar 的大小和时间：新加的 `makeVisible` shadow 要求精简框架保留这个调用点。代价是每次重新构建 apk2win 后首次启动要多约 30 秒重建 `.cache/lean`。

### 回归改在干净数据上跑

用户自己用过 Breezy、DevInfo 之后，回归把它们报成 FAIL（截图 99.8%、46% 不同），其实只是数据变了。`tools\regress.ps1` 现在在每个样本运行前把它在 rootfs 里的数据（`data/user/0/<pkg>`、`data/user_de/0/<pkg>`、`storage/emulated/0/Android/data/<pkg>`）改名挪到 `.cache\regress\stash`，跑完挪回（同盘改名，瞬间完成）；运行留下的数据也改名挪走，结束时尽力删除。脚本中途被杀时数据留在 stash，下次运行开头先还原。

两个样本的首次运行不是我们要测的：Termux 首次要装 bootstrap（从零装还不支持，基线靠的是手工放进去的 `usr`），F-Droid 首次要联网拉软件库（截图取决于网速）。`apps.csv` 新增 `Data` 列，这两个标 `seed`：从 `.cache\regress\seed\<pkg>` 的固定副本起步，副本在第一次运行时从当时的数据复制（F-Droid 约 181 MB），要重取就删掉那个目录。InstallerX 的基线换成首次启动的用户协议弹窗。

## M3.20 启动器交接后退出

运行中的应用原来是两个 JVM：启动器（约 46 MB）只是在等应用进程退出，顺带把输出抄到控制台和日志、最后卸载 rootfs 的 subst 盘符。现在没有控制台（快捷方式跑的是 javaw）或带 `-Dapk2win.detach=true`（管理器）时，启动器启动应用进程后就退出：

- 应用进程的输出直接追加到 `.cache/logs/<pkg>.log`，结束前写一行 `[apk2win] exit code N`，管理器从日志里读退出码。
- `data/system/apk2win-users` 里的登记换成应用进程的 pid（`RootFs.handOver`）；应用进程退出时由关闭钩子 `RootFs.releaseFromHost` 注销，最后一个用户执行 `subst X: /D`。实测进程当前目录在该盘上也能卸载（`subst` 从 `%SystemRoot%` 启动）。被强杀时盘符会留着，下次启动复用，和以前启动器被杀一样。
- 管理器从启动器输出的 `[apk2win] app process <pid>` 拿到应用进程句柄，用它判断运行状态。
- 从终端 `apk2win.ps1 run` 启动时行为不变（回归、计时脚本依赖输出和退出码）。

## M3.21 导航栏（返回 / 主页 / 最近任务）

窗口底部加了一条 40 dp 的黑色导航栏（`ScreenWindow.navigationBar`），不计入 Android 屏幕尺寸。

- ◁ 返回：与 Esc 相同，走 `KEYCODE_BACK`。
- ○ 主页：最小化窗口。`AppHost` 发现窗口最小化就 `ActivityStack.moveToBackground()`（顶层 Activity pause + stop），还原时 `moveToForeground()`（restart + resume，配置过期则补发）；后台期间 looper 照跑、不渲染。用户点标题栏最小化也是同一条路。
- □ 最近任务：打开 apk2win 管理器。必须经 PowerShell `Start-Process`（ShellExecute）启动：Java 在 Windows 上创建子进程总是继承句柄，管理器会拿着控制台启动器在等的输出管道，`apk2win.ps1 run` 一直不返回。顺带让控制台启动器在应用进程退出后最多再等 1 秒抄输出，不再等管道关闭。
- 自动化脚本新增 `nav:back|home|recents|restore` 和 `uishot:FILE`（整个窗口内容，含导航栏）。
- `-Dapk2win.navBar=false` 隐藏导航栏。

## M3.22 多开失败、管理器图标

- 用户反馈"只能同时开一个应用"。原因：精简框架 jar 原地重建，正在运行的应用开着旧 jar，Windows 不让替换，后续每个启动都在 `Home.frameworkDeps` 报"文件被另一进程使用"，启动器退出码 1（管理器显示"异常退出（代码 1）"，应用日志里什么都没有）。只在 apk2win 重新构建后、有应用开着时出现。现在每个版本放在 `.cache/lean/<戳的 SHA-256 前 12 位>/`，建完后尽力删除其它版本（被占用的留到下次）。实测 DevInfo 开着旧 jar 时其它应用照常启动，Editor、Breezy、DevInfo 三开正常。
- 管理器图标：安装时只能解出 PNG/JPEG 位图和位图组成的自适应图标，WebP、矢量图标显示字母占位。现在应用首帧后由应用自己用框架画一遍图标（`runtime.AppIcon`，`PackageManager.getApplicationIcon` → 192 px PNG），仅在 `icon.png` 不存在时；Breezy、Apotris、Meshtastic 已补上。没设图标的（两个 Hello 示例）仍是字母。
- 管理器：交接后状态栏显示"已启动"，去掉过时的"首次启动约 15 秒"；窗口 800×660、格子 136 高，两行名字和第三行都能显示；应用退出时丢掉图标缓存，新画的图标立刻可见。


## M3.23 R8 内联构造器：`new X` + 祖先 `<init>`（converter c67）

Breezy 设置页一开就崩：`ClassCastException: androidx.collection.x0 cannot be cast to String`（`v3.v.g`，NavGraph 构建时读 `NavDestinationImpl.route`）。

- R8 把多个类横向合并成 `androidx.compose.ui.node.o3`（字段全是 `Object`），`NavDestination` 的构造里直接 `new-instance o3` + `invoke-direct Object.<init>()`，再自己逐个填字段，`route`（`o3.e`）留空。ART 接受这种写法。
- 翻译器按"d8 合并空构造链"处理，把调用改成 `o3.<init>()V`。可 o3 本来就有一个同签名的构造器（Compose 那一份），它把 `e` 填成空的 `x0`，于是 route 变成了 map。
- 修法（`DirectTranslator.invoke`）：`new X` 后调用的是祖先的 `<init>(D)`，且 X 自己在 DEX 里已声明 `<init>(D)` 时，改调 `X.<init>(D, Void)` 并传 null。`DexConverter` 的构造器补全环节识别结尾的 `Ljava/lang/Void;` 标记，生成只转发到直接父类 `<init>(D)` 的合成构造器（父类缺的话照旧沿链补）。X 没有同签名构造器时行为不变。
- 只改了直译路径；dex2jar 回退路径（`retargetSuperclassInits`）还是旧逻辑。

## M3.24 旧式 View 动画卡在第一帧（Breezy 黑屏）

Breezy：侧栏打开位置列表，点"当前位置"返回首页，整屏黑。视图树正常，但首页 fragment 的根 `CoordinatorLayout` 挂着一个 `TranslateAnimation`，开始时间是 0，永远不结束，内容一直在屏幕外，只剩 DecorView 的黑底。

- `android.view.animation.Animation`（fragment 事务的进出场动画）按 `View.getDrawingTime()` 推进，也就是 `AttachInfo.mDrawingTime`。这个值由 ViewRootImpl 在它自己绘制前设置，`Renderer` 直接调 `decor.draw(canvas)`，它就一直是 0。
- 现在 `Renderer` 每次画图层前都把它设成 `SystemClock.uptimeMillis()`。
- 调试辅助：自动化脚本的 `dump` 会额外列出 alpha、位移、缩放、背景、裁剪和挂着的 Animation；新增 `hide:类名`，把这个类的视图全部设成透明，用来排查是谁画的。

## M3.25 PiliPlus 探测、框架类型层级、原生 abort（converter c68）

- 新增探测项 PiliPlus 2.2.1（Flutter，`com.example.piliplus`）。
- 第一关是 VerifyError：`au.onMethodCall` 里 `JSONException` 和 `NoSuchFieldException` 两个 catch 分支汇合，类型层级只收录了 stub jar 的 `android/`，求不出 `org/json/JSONException` 的父类，汇合结果成了 Object。现在 stub 里除 `java/`、`javax/` 外都收录，应用自带的同名类优先。
- 第二关：`libflutter.so` 要用 NDK 的 `ALooper_*`（未实现）→ FATAL → bionic `abort()`。`abort` 走 `tgkill(SIGABRT)` 和 `exit_group`，原生层原来不支持，进程既不崩也不退，主线程卡死，回归也卡死。现在 `tgkill` 给自己发 SIGABRT/SIGKILL/SIGSEGV，以及 `exit`/`exit_group`，都会让原生调用以错误返回，表现为 Java 异常崩溃。
- 要让 Flutter 真跑起来，至少还要 ALooper、timerfd、eventfd、线程，以及 GPU 表面（Skia/Impeller）。

## M3.26 原生多线程（客体 pthread）

原生层原来只有一个客体线程：`clone` 只假装 fork，`futex` 只看得到自己。Flutter 一启动就要开 UI/raster/IO 线程，所以先补线程。

- 模型：每个客体线程对应一个宿主线程，但同一时刻只有一个在跑客体代码或碰 runtime，持有 `threads::Gil`（公平的排号锁）的那个。所有线程共用一个 dynarmic JIT 和代码缓存，拿到锁的线程先装回自己的寄存器（`Cpu::save_context`/`load_context`，含 x0-x30、v0-v31 全 128 位、SP/PC/TPIDR、NZCV、FPCR/FPSR；切换时清独占监视器）。
- 让出锁的时机：futex 等待、`nanosleep`/`clock_nanosleep`/`usleep`、`sched_yield`，以及客体调 Java（`Call*Method`、`NewObject`、`MonitorEnter`）期间。另一个线程等锁超过 2 ms 时会 `HaltExecution` 停掉正在跑的 JIT（`a2w_dyn_preempt`），对方在块边界让出，所以客体自旋等待也不会卡死。
- `clone(CLONE_VM|CLONE_THREAD)`：新宿主线程从 svc 下一条开始跑，x0=0、栈和 TLS 取自参数；支持 `CLONE_SETTLS`、`PARENT_SETTID`、`CHILD_SETTID`、`CHILD_CLEARTID`（退出时清零并 futex 唤醒，`pthread_join` 靠它）。线程里的 `exit` 只结束该线程，`exit_group` 仍然报错。线程崩溃只打日志、结束该线程。
- futex：WAIT/WAKE/WAIT_BITSET/WAKE_BITSET/REQUEUE/CMP_REQUEUE，带相对或绝对超时；检查值和登记等待者都在锁内完成，不会漏唤醒。没有任何其他客体线程时，无超时的等待仍按以前返回 EINTR，免得单线程的调用方永远挂住。
- 新增 syscall：`gettid` 按线程、`set_tid_address`、`set_robust_list`、`sigaltstack`、`clock_nanosleep`。
- 线程身份：Java 线程调进来默认用客体主线程的身份。这是 bionic 自己线程表里登记过的那个，`abort()` → `raise` → `pthread_kill(pthread_self())` 要查这张表，查不到会落到 `_exit(1)`。只有主身份正被一个阻塞在原生代码里的线程占着时，别的 Java 线程才另配栈、TLS 和 tid（`Runtime::enter`/`leave`）。新线程通过真实 JavaVM 的 `AttachCurrentThreadAsDaemon` 拿自己的 JNIEnv（JavaVM 在第一次原生调用时用 `GetJavaVM` 记下）。
- 坑：锁一放开，别的线程就会改 runtime。`unlocked` 若用 `&mut self`，编译器认定这段时间没人改，把"恢复 `cur`"当成写回原值删掉了（症状：线程切换后 tid 一直是最后启动的那个线程，`pthread_join` 永远等不到）。现在放锁的地方 `unlocked_raw` 只拿裸指针。
- 原生调用 panic 时，锁由 drop guard 释放；被创建的线程里 panic 会被捕获。
- Unicorn（调试后端）换宿主线程驱动会崩，所以它拒绝开线程（clone 返回 EAGAIN），并改成每 10 ms 一个时间片。
- 验证：hellojni 新增 `apk2win_threads` / `threads(4)`：4 个线程抢互斥锁各加 10000 次，再用条件变量按环形顺序传 3 轮令牌；另有一个主线程忙等、靠抢占才能结束的用例，以及一个原生线程 Attach 到 JVM 调 `Integer.toHexString`。`native\build.ps1 test` 通过（dynarmic 跑 4 线程约 25 ms，加上忙等用例约 80 ms）；`--features unicorn` 通过（Unicorn 应拒绝开线程）。应用里显示 `threads(4) = 1040000, java from a thread: beef`，hellojni 基线截图已更新。
- PiliPlus 仍停在 `ALooper_*` 未实现，下一步是 ALooper（接上 Java 主线程的 Looper、`addFd` 回调）、timerfd、eventfd、epoll。

## M3.27 ALooper、timerfd/eventfd/epoll/pipe、dlopen（PiliPlus 走到 EGL）

- `native/src/io.rs`：不是文件的描述符（timerfd、eventfd、epoll、pipe）都放在 `Io` 里，它有自己的锁和条件变量，不在客体锁下。任何可能让描述符就绪的改动（settime、eventfd/pipe 写入、`ALooper_wake`、addFd、close）都会 notify。等待方重新检查，否则睡到最近的定时器到期。所以宿主线程不拿客体锁也能等。
- syscall：`eventfd2`、`timerfd_create/settime/gettime`（含绝对时间和周期）、`epoll_create1/ctl/pwait`（arm64 的 `epoll_event` 是 16 字节）、`ppoll`（普通文件视为总是就绪）、`pipe2`，以及这些描述符上的 read/write/close/fcntl（O_NONBLOCK 按描述符记）。阻塞读和等待都在 `unlocked` 里进行。不认识的描述符（socket 等）一律视为永不就绪。
- `native/src/looper.rs`：NDK 的 `ALooper_forThread/prepare/acquire/release/wake/addFd/removeFd/pollOnce/pollAll`，按客体线程 tid 一个 looper。引擎线程（Flutter 的 UI、raster、IO）自己调 `pollOnce` 跑循环。主线程的 looper 在 Android 上就是 Java 主 Looper 的原生部分，这里改由 Java 驱动：`NativeBridge` 第一次加载 .so 后启动守护线程 `apk2win-alooper`，它在 `waitMainLooper`（不拿客体锁）里等主 looper 有就绪 fd 或被唤醒，再往主 Handler post 一个 `pollMainLooper`，在主线程上跑回调。Flutter 的 platform task runner 靠这条路。
- `dlopen` 不再返回假句柄 1：会真加载库（绝对路径按 rootfs 解析；裸名字先找已加载库所在目录，再找 `/system/lib64`），返回库基址作为句柄。`dlsym` 按句柄查该库导出，`RTLD_DEFAULT`/全局句柄则走全局解析；`dlerror` 有真实消息。运行时自己实现的系统库返回全局句柄。Flutter 靠它打开 `libapp.so`（Dart AOT 快照）。
- 客体主线程的 tid 不再等于 pid。bionic 把 tid==pid 的线程当进程初始线程，去 `/proc/self/maps` 找栈；这里没有这个文件，Dart VM 的 `pthread_getattr_np` 就会失败（"Failed to retrieve stack bounds"）。换个 tid 后，bionic 改读线程结构里记下的栈范围。`cached_pid` 仍是 pid（之前写成了 tid，非主线程的 `getpid()` 会错）。
- 另加 syscall：`getrlimit`/`prlimit64`、`setpriority`/`getpriority`、`getrandom`。
- 验证：hellojni 新增 `apk2win_io`：线程里用 ALooper + timerfd 回调、跨线程的 eventfd + epoll、pipe 读写、`ALooper_wake`，四项全过（`io_dynarmic`）。
- PiliPlus 现在的进度：Dart VM 起来了，引擎线程和 shell 都建好了，停在 `eglGetDisplay` 未实现（应用关闭了 Impeller，走 Skia GL）→ `Could not create an Android GL environment` → FATAL。下一步二选一：真做 EGL/GLES（M4），或者先让 Flutter 走软件渲染（`--enable-software-rendering`，通过 `ANativeWindow_lock/unlockAndPost` 把像素交给 Java 侧的 Surface）。

## M3.28 EGL/GLES 走 ANGLE（M4 第一步，PiliPlus 画出首页骨架）

- 选择：直接做 EGL/GLES，失败才回退软件渲染。客体的 GLES 调用转给 ANGLE（`libEGL.dll`/`libGLESv2.dll`，D3D11 后端），不写自己的 GL 实现。`native\fetch-angle.ps1` 从 Electron 官方 Release（v43.9.2，ANGLE 2.1.28087）下载 Windows x64 包，按 Electron 发布的 SHA-256 校验，只取这两个 DLL 放进 `.deps\angle`（gitignore）。Electron 44 起把 ANGLE 静态链进 electron.exe，所以钉在 43。查找顺序：`APK2WIN_ANGLE_DIR`，再沿模块所在目录往上找 `.deps\angle` 或 `angle`。
- `native/src/gl.rs`：所有 GL/EGL 函数共用一个 HLE 转发器，签名表 `gl_sigs.rs`（约 1000 项）由 `tools/gen_gl_sigs.py` 从 NDK 头文件生成，Skia 用到的 CHROMIUM/ANGLE 扩展在脚本的 `EXTRA` 里手补（缺 `glBindUniformLocationCHROMIUM` 时 Skia 报 "Failed to set up Skia Gr context"）。按 Win64 约定调宿主（前 4 个参数按 fmask 区分整数/浮点寄存器）。客体内存是一整块宿主映射（dynarmic），指针直接 `host_base + guest`，所以 GLES 只支持 dynarmic 后端。绑定了缓冲区时作为偏移的指针参数（顶点属性、索引等）先 `glGetIntegerv` 查绑定再决定是否换算，ES3 才有的绑定查询按当前上下文版本开关。
- EGL 适配：`eglGetDisplay` 用 D3D11 平台（`APK2WIN_GL=warp` 走 WARP 软光栅，`APK2WIN_GL=off` 关掉 GL 让应用自己回退）；扩展串过滤掉 partial_update/buffer_age/swap_buffers_with_damage/Android fence 等；选配置时去掉 RECORDABLE/FRAMEBUFFER_TARGET，WINDOW_BIT 换成 PBUFFER_BIT；上下文属性只留版本。`glGetString` 拷进客体内存；`glMapBufferRange`/`glMapBufferOES` 给客体一份拷贝，unmap/flush 时写回。
- 窗口表面是宿主 pbuffer：`eglSwapBuffers` 用 `glReadPixels` 读回、上下翻转后把 ARGB 交给 Java；窗口尺寸变了就重建 pbuffer。`native/src/window.rs` 是 ANativeWindow（`fromSurface`、尺寸/格式、`setBuffersGeometry`、软件路径 `lock`/`unlockAndPost`，RGB565/RGBA 都支持），也就是回退用的软件渲染通道。
- Java 侧：Robolectric 的 SurfaceView holder 给的 Surface 是 null，回调从不触发。新增 `ShadowSurfaceViewHolder`，返回 `GlSurfaces.Holder`（反射造真 Surface，`new Surface()` 在 SDK 存根里是隐藏的）；`GlSurfaces` 管生命周期、把尺寸推给原生、在 SurfaceView 的位置画帧，并重画排在它后面的 View。
- Dart 需要 4 GB 对齐的压缩堆预留：dynarmic 客体空间从 4 GiB 扩到 16 GiB（`kSpaceBits = 34`，页表改 `VirtualAlloc` 按需提交）。≥256 MiB 的 PROT_NONE mmap 当作只占地址的预留（从 0x1_0000_0000 起），`MAP_FIXED`/`mprotect` 在预留里提交页，`munmap` 从预留里扣掉。
- JNI：直接缓冲区（229/230/231，地址在客体外时拷进客体，`leave()` 时写回）；`ClassLoader.loadClass` 接受斜杠类名（ART 接受，libdartjni 这么调；之前插件注册在 JniPlugin 中断，Dart 卡在等 media_kit 的 sleep 循环里）；`GetMethodID` 的类为 null 时报错而不是让 JVM 崩。
- syscall：`getcwd`（返回 "/"）、`faccessat`、`getdents64`、`dup`/`dup3`；`*at` 系列（openat、newfstatat、mkdirat、unlinkat、renameat、faccessat）接受目录 fd。修了老错：24 号之前当成 `sched_yield`，arm64 上它是 `dup3`，`sched_yield` 是 124。`O_RDONLY|O_CREAT` 合法（Dart 的 `File.create` 这么用，Rust 只肯为可写打开创建文件，原来报 EINVAL → Hive 初始化失败 → PiliPlus `exit(0)`）。HLE 补了 `__write_chk`/`__read_chk`（之前未实现返回 0，Flutter 无限重试 write，卡死）。
- 转换器：`<init>` 里参数寄存器原地映射到参数局部变量，不再在 `super()` 前拷贝（Robolectric 在 `super()` 处拆构造器，拷贝导致 VerifyError，音频服务那个类）。
- 诊断：`APK2WIN_HANG_DUMP=<秒>` 定期打印每个客体线程在做什么（syscall/HLE/等锁）和帧指针回溯；退出报错带回溯。
- 验证：hellojni 新增 `gl_dynarmic`（着色器、客户端顶点数组、VBO 偏移、读回像素）通过；应用里的 SurfaceView 画出 GL 方块，hellojni 基线已更新。PiliPlus：Dart main 跑完初始化，Skia GL 正常，首页骨架屏（卡片占位、底栏）由 GL 画出来了。
- 下一步：`AAssetManager_open`/`fromJava` 未实现，字体和资源加载不了，所以没有文字和图标；`socket`（198）未实现，没有网络内容；`getDisplay()` 在非 Activity Context 上抛异常（flutter_displaymode 插件）。

## M3.29 AAssetManager、系统字体、主线程身份、madvise（PiliPlus 有字有图标）

- `native/src/asset.rs`：AAssetManager（`fromJava`/`open`/`openDir`）和 AAsset（`getBuffer`/`getLength(64)`/`read`/`seek(64)`/`close`，`openFileDescriptor` 返回 -1）。Java 侧 `NativeBridge.readAsset`/`listAssets` 用 Robolectric 的 AssetManager 读 APK 里的 assets，打开时整份拷进客体内存（Flutter 用 AASSET_MODE_BUFFER）。PiliPlus 的 MaterialIcons、FontManifest 等由此加载，图标出来了。
- 系统字体：Skia 的 Android 字体管理器读 `/system/etc/fonts.xml`，字体目录是 `$ANDROID_ROOT/fonts`。Robolectric nativeruntime 已把整套 Android 字体（含 Noto CJK 和 fonts.xml，约 160 MB）解压到 `tmp/robolectric-nativeruntime-assets/fonts-*/fonts`（属性 `robolectric.nativeruntime.fontdir`）。`NativeBridge.mountFonts` 用新的 `mount(guest, host)` 把它挂到 `/system/fonts` 和 `/system/etc/fonts.xml`（`runtime::MOUNTS`，`guest_path` 先查挂载表）。`-Dapk2win.noSystemFonts=true` 可关。客体环境变量原来是空的，现在有 `ANDROID_ROOT=/system`、`ANDROID_DATA=/data`（没有 ANDROID_ROOT 时 Skia 去 `/fonts/` 找）。
- madvise：原来全部当建议忽略。`MADV_DONTNEED` 对私有匿名页必须清零，jemalloc 靠它清理回收的页再当 calloc 内存发出去。字体能加载后，Dart 的 class table 拿到了带字体 cmap 残留的“零”内存（`fb58 fb59 …`），在 `nativeRunBundleAndSnapshotFromLibrary` 里读到垃圾指针。现在 DONTNEED 把已映射页清零（共享文件映射除外）。
- 主线程身份：`Runtime::enter` 原来把客体主线程身份给“进来时它空闲”的任意宿主线程。Flutter 的 worker 线程（加载 libflutter、预取字体）长时间占着它时，Java 主线程只能拿临时身份，在那上面建的 platform MessageLoop（thread-local）之后就找不到了，偶发 `FATAL message_loop.cc(78) loop != nullptr`。现在每个宿主线程第一次进来时用 JNI 问 `NativeBridge.isMainThread()`（按线程缓存）：Java 主线程永远用主身份，被占用时释放锁等（最多 5 秒，超时打印警告后才用临时身份）；其他线程照旧。占用者按宿主线程 ID 记录（`main_holder`）。临时身份不足以跑 Flutter/Dart 初始化（试过让 worker 用临时身份：libc 构造函数读不到参数块；修了之后 Dart 仍出错），所以没走“只有主线程能用主身份”这条路。libc 的构造函数现在总在主身份的 TLS 上跑（它从那里取参数块）。
- 诊断：guest 出错信息带帧指针回溯；`APK2WIN_NATIVE_TRACE` 下还附 x0–x30。
- 验证：PiliPlus 连跑三次都出首帧，标签栏（直播/推荐/热门/分区/番剧/影视）、底栏（首页/动态/我的）中文字和图标都正常。hellojni 原生测试通过。
- 下一步：`socket`（198）未实现，首页没有网络内容；flutter_displaymode 的 `getDisplay()` 在非 Activity Context 上抛异常；`Settings.System screen_brightness` 不存在（插件打印异常，不致命）。

## M3.30 MiSans 作为系统字体

- `native/fetch-misans.ps1`：从 hyperos.mi.com 下载 `MiSans.zip`（简中，2025-07 版）和 `MiSans_Global_ALL.zip`（每个文种一个内层 zip），按 SHA-256 校验，在内存里打开内层 zip，只取静态字重，统一改名为 `MiSans<文种>-<字重>.ttf`（藏文只有 OTF），放进 `.deps/misans`（121 个文件，约 150 MB），然后删掉压缩包。Global 包里那份旧的 MiSans.zip 跳过；没有后缀的文件（`MiSansThai.ttf`）算 Regular；可变字体（`*VF.ttf`）不要。官方更新文件后校验会失败，需要改脚本里的哈希。
- `apk2win.runtime.SystemFonts.apply(字体目录, misans目录)`：把 MiSans 硬链接（不同卷时复制）进 Robolectric 解压的 AOSP 字体目录下的 `misans/`，原版 `fonts.xml` 存成 `fonts.aosp.xml`，再由它生成新 `fonts.xml`：`sans-serif` 换成 MiSans Latin 全部字重；每个文种的 MiSans family 插在同语言第一个 AOSP family 前面（zh-Hans 是 SC 加 L3，zh-Hant,zh-Bopo 是 TC，还有 und-Arab/Thai/Deva/Gujr/Guru/Khmr/Laoo/Mymr/Tibt）。后来按“全部语言都用 MiSans”扩展：ja、ko 的 family 前面也插 MiSans（SC 加 L3，MiSans 有假名和汉字）；除 monospace/serif-monospace 外的具名字体族（sans-serif-condensed、serif、casual、cursive、sans-serif-smallcaps、source-sans-pro）也换成 MiSans Latin，等宽保留是因为 MiSans 是比例字体，终端会对不齐。MiSans 没有字形的文字（谚文、希伯来、亚美尼亚、格鲁吉亚、孟加拉、泰米尔、emoji 等，用 fontTools 查过 cmap）仍落到 Noto，否则是方块。字重按名字映射：Thin 100、ExtraLight 200、Light 300、Normal 350、Regular 400、Medium 500、Demibold 600、Semibold 650、Bold 700、Heavy 900（文件 OS/2 里的值不标准，Regular 是 330）。没有 MiSans 或 `APK2WIN_SYSTEM_FONT=aosp` 时还原原版。
- 两处调用：启动器在起应用 JVM 前处理所有已解压的 `fonts-*`（框架的 Typeface 在 Robolectric 加载原生运行时时就读 fonts.xml，没有中途替换的口子；每次重装 jar 会换哈希、解压一份新目录，新目录第一次运行时 Java 视图仍是 AOSP，下次起生效）；`NativeBridge.mountFonts` 挂载前也调一次，原生侧当次就生效。
- 验证：PiliPlus 的 Skia 加载的是 `/system/fonts/misans/*`；Activity Manager 的 Java 视图文字换成了 MiSans（和基线比约 1% 像素差）。
- 许可：可免费商用，要求注明使用了 MiSans，不得修改字形。NOTICE 已注明；字体不进仓库。
- 回归基线（tools/regress/baseline）已全部按 MiSans 重拍：hello、hellojni、installerx、fdroid 超过阈值，逐张看过只有字形和换行变化。没装 MiSans 的机器跑回归会报这些应用的截图差异。

## M3.31 socket、DNS、TLS 根证书、帧时钟（PiliPlus 加载出首页内容）

- `native/src/net.rs`：客体 socket 映射成宿主 Winsock socket（手写 ws2_32 FFI）。宿主 socket 一律非阻塞（FIONBIO），客体的阻塞标志单独记；阻塞调用在释放客体锁后等就绪（`io.wait`），非阻塞的返回 EAGAIN，`connect` 返回 EINPROGRESS。覆盖 socket/bind/listen/accept(4)/connect/getsockname/getpeername/sendto/recvfrom/setsockopt/getsockopt/shutdown/sendmsg/recvmsg，以及 socket fd 上的 read/write/readv/writev/ioctl(FIONREAD/FIONBIO)/close。Linux 和 Windows 的 sockaddr 只有 AF_INET6 的值不同（10 对 23），其余直接拷；IPv6 socket 关掉 V6ONLY。常用 sockopt 换成 Windows 值（SO_ERROR 的值转成 errno，SO_LINGER 的 int 转 u16），不认识的忽略。Winsock 错误码转 Linux errno。AF_UNIX 和 socketpair 返回 EAFNOSUPPORT。
- epoll：socket 是 `Special::Socket`，就绪状态用 WSAPoll 查，等待方每 4 ms 重查一次（Winsock 没有能并进我们 condvar 的通知）。补上 EPOLLET：每个 (epfd, fd) 记已报告的事件，没有新变化不再报，socket 读写后重新武装；EPOLLONESHOT 报一次后停用；epoll_ctl 增改删时清掉记录（和 Linux 一样，新注册会报当前已成立的事件）。Dart 的事件处理器用的就是 EPOLLET。
- DNS：bionic 的 `getaddrinfo` 去问 netd 的 dnsproxyd（unix socket），没法走。新增 `rt.export_override`（压过已加载库里的同名符号），`getaddrinfo`/`freeaddrinfo` 换成调 Windows `getaddrinfo`（释放锁后调），结果按 bionic 的 48 字节 `struct addrinfo` 在客体堆里建链表，错误码换成 EAI_*。
- TLS 根证书：Dart 的 SecureSocket 把 `/system/etc/security/cacerts`（新版是 `/apex/com.android.conscrypt/cacerts`）当 BoringSSL 的哈希目录用。`apk2win.runtime.SystemCerts` 从 Windows 的受信任根（`KeyStore "Windows-ROOT"`，用户装的代理根证书也会一起带上）生成 PEM，每张证书按 OpenSSL 的新（规范化名字的 SHA-1）、旧（MD5）两种主体哈希各写一份 `<hash>.<n>`。启动器写到 `.cache\cacerts`（一天重建一次），`NativeBridge.mountCerts` 挂到上面两个路径。用 `openssl x509 -subject_hash(_old)` 核对过全部文件名。
- 帧时钟：Robolectric 的时钟从接近 0 开始，而应用代码（没插桩）读的是真实 `System.nanoTime()`。Flutter 的 VsyncWaiter 按 `System.nanoTime() - frameTimeNanos` 报帧时间，每帧都像是“宿主开机时长”之前的，引擎打印 `Reported frame time is older than the last one; clamping` 并把帧时间夹成 0，动画永远停在第一帧（PiliPlus 的封面图淡入一直是占位图）。`AppStorage.alignClock` 启动时把框架时钟拨到真实时钟，`AppHost` 推进时把不足 1 ms 的余数留到下次，两者不再漂开。
- 诊断：`APK2WIN_NATIVE_TRACE` 下打印 socket 调用、涉及 socket 的 epoll_ctl/epoll_pwait、getaddrinfo、newfstatat；再加 `APK2WIN_GL_TRACE=1` 打印每个线程第一次调用的每个 GL 函数。
- 验证：PiliPlus 首页从 api.bilibili.com 拉到推荐列表（标题、播放量、弹幕数、时长、UP 主），封面图从 i0–i2.hdslb.com 下载（webp）、解码、上传纹理后显示出来。全量回归无退化。
- 遗留：flutter_displaymode 的 `getDisplay()` 在非 Activity Context 上抛异常；一个插件的 MethodChannel 调用 NPE（`p40.onMethodCall`）；AF_UNIX/socketpair 没做。

## M3.32 Pixel World（类型层次补全）

- Pixel World（`io.github.zhuzhi09.pcl_pw`，Flutter，Minecraft 启动器，nightly ce26b08）第一次跑就在 `xk.j` 报 VerifyError：`JSONException` 和 `NoSuchFieldException` 两个 catch 合流后成了 `Object`，再调 `Throwable.getMessage()`。和 PiliPlus 当年同一类问题，但这次根因在 `DexConverter.TypeHierarchy.isAssignable`：只对首尾两端调 `resolve`（从宿主 JDK 查父类），中间节点不查，`NoSuchFieldException → ReflectiveOperationException → Exception` 走到第二步就断了，合流退回 `Object`。PiliPlus 当初没出事，大概是别的合流碰巧先把中间类解析进了缓存。现在 BFS 每走到一个节点都 `resolve`。
- 验证：Pixel World 画出首次设置向导（欢迎页、7 步侧栏、三张功能卡片，MiSans 字体），首帧约 40 s（含转换缓存）。全量回归无退化；加进 `tools\regress\apps.csv`（probe，Source=installed，APK 在 example-apk 里不入库）。
- 遗留：libflutter 打印一次 `Poll failed: Address family not supported by protocol`（某个 socket 族返回了 EAFNOSUPPORT），界面不受影响；向导之后的流程（游戏目录、网络、账号）还没点。
- 注意：Windows PowerShell 5.1 的 `Get-Content -Raw` 会把无 BOM 的 UTF-8 当 ANSI 读，改 HANDOFF.md 别用它做替换。

## M3.33 网易云音乐：大应用转换、易盾加固壳（进行中）

- 中文路径：本机 ANSI 代码页是 932，Java 用它解码命令行，「乐」变 `?`，install 找不到文件。`apk2win.ps1` 另把参数放进 `APK2WIN_ARGV`（环境变量按 UTF-16 读），`Main.unicodeArgs` 在个数相同、除 `?` 外逐字一致时改用它。
- 大应用转换（20 个 dex、169 MB、17.8 万类、100 万方法，1 GB 堆）：
  - 先只读类头（`SKIP_CODE`，方法只留 `<init>`、注解只留 collectClzInfo 要的 4 种），再按类下标 `reader.accept(node, idx, cfg)` 逐类读代码、转换、丢弃。
  - `directMethods`（百万条字符串）反过来记 `dex2jarMethods`；`collectNewInstances` 挪到转换之后，只为 dex2jar 写的方法收集。
  - zipfs 加 `useTempFile`；直译器 OOM 时退回 dex2jar；指令数×寄存器数超过 800 万（`-Dapk2win.maxMethodCells`）的方法直接写抛异常的桩；超过 5 万类打 10% 进度。
  - 结果：转换 137 s、6 次 Full GC（之前 30 分钟以上，GC 占满）。整个 install 仍约 17 分钟，大头是 zipfs 关闭时把 17.8 万个临时文件打包、再加后处理，待优化。
- `AndroidProps`：转换器把应用自己的 `System.getProperty` 改走它，`java.vm.version` 回 `2.1.0`（各种 MultiDex 都靠它判断 VM 自带多 dex）。
- 原生层，为易盾 `libnesec.so` 补的通用能力：
  - ELF：goblin 整体解析失败时，用去掉段头表、并把 .dynstr 里非 ASCII 字节换成 `?` 的副本解析，段内容仍从原文件映射。初始化跑完后从内存重读 .dynsym/.dynstr（`Lib.rescan`），JNI_OnLoad 等名字是运行时解密的。
  - `/proc/self/maps`、`/proc/<pid>/maps`：按 PT_LOAD 段给真实权限和文件偏移，并列出客体自己 mmap/munmap/mprotect 的内存（`Vmas`）。libnesec 映射一页 RWX 匿名内存，再在 maps 里确认，以此决定解密代码时用 RWX 还是 RW。
  - `dladdr`；`getppid` 返回 600，`/proc/600/cmdline` 是 `zygote64`。
  - 文件型 `MAP_FIXED`：libnesec 先预留一段，再把自身 .so 分块映射进去。
  - 线程给自己 tgkill 且装了处理函数时，同步调用处理函数。这是反调试：SIGTRAP 处理函数不跑就当有调试器，之后不注册 native 方法。
  - 嵌套调用（native → Java → native）：`unlocked` 把暂停的客体 sp 压进线程局部栈，`enter` 在其下方开新栈帧，嵌套的 `leave` 不放主线程身份、不提前回写数组副本。
  - `APK2WIN_JNI_TRACE=1`：打印 FindClass / Get(Static)MethodID / Get(Static)FieldID / AllocObject / NewObject。
- 现状：libnesec 三个初始化函数、JNI_OnLoad（注册 MyJni 的 11 个方法）、`attachBaseContext` 都跑完了。但 `MyJni.load` 读完 `publicSourceDir`、`dataDir` 后查了 `NEDialog.showRiskMessage`，没有把真实应用类名写进 `MyApplication.strAppName`（初值就是 MyApplication 自己），于是 `newApp` 又是 MyApplication，`onCreate` 无限递归。真实应用类是 `com.netease.cloudmusic.CloudMusicApplication`（Tinker 式，委托 `CloudMusicApplicationLike` → `MusicApp`），业务代码完整，没被抽空。
- 全量回归无退化。

## M3.34 网易云音乐出界面：绕过易盾壳（转换器 c70）

结果：网易云音乐 9.6.22 的 MainActivity 正常创建，首帧约 67 s，显示它自己的「用户条款和隐私政策提示」对话框。已加入回归（probe，90 s）。

- 易盾壳查到底：`MyJni.load` 读完 APK 路径后又读两遍 `/proc/self/maps`，随后放弃，既没调风险对话框，也没写 `strAppName`。它从没打开 base.apk 或 assets 里加密的 `nedata.db`。把 `publicSourceDir` 设成设备路径、在 maps 里列出 base.apk，都没有改变结果。推测它在找 ART 的库来 hook 类加载，基于 JVM 的运行时走不通。
- `ShellBypass`（启动器）：manifest 的 application 是已知壳类（目前只有易盾 `com.netease.nis.wrapper.MyApplication`，代码留在 DEX 里的那种）时，扫描转换后的 jar，找真正的 Application 并改写 manifest。规则：Application 的具体子类、没有子类、不在壳的包里、优先在应用自己的包里；有多个时选继承链经过 Tinker `TinkerApplication` 的那个（真机上它先启动）。安装时做一次，已安装的应用在启动时补做一次（扫描约 15 s），改过之后不再扫描。
- Tinker / 动态 so：
  - `ApplicationInfo.primaryCpuAbi`（隐藏字段）：有原生库时填 `arm64-v8a`（`ShadowAppContext.getApplicationInfo`）。
  - `Context.getClassLoader()` 返回 `AppClassLoader`：类和资源全部委托给沙箱加载器，额外带一个 `pathList`，字段按 `DexPathList` 的布局（`nativeLibraryDirectories` 等）。Tinker 的 `installNativeLibraryPath` 往里加目录，`System.loadLibrary` 会在这些目录里找 so。
- `org.lsposed.hiddenapibypass.HiddenApiBypass` 替身（放在 apk2win 自己的 jar 里，沙箱先于 app.jar 找到它）：原库用 Unsafe 直接读 ART 的 Class/ArtMethod 结构，在 HotSpot 上是野地址，JVM 直接崩。这里本来就没有隐藏 API 限制，所以用普通反射实现同一套接口。
- 原生层：
  - 加载顺序：先把整组库映射并重定位完，再按依赖顺序跑构造函数和 JNI_OnLoad（`link_library` / `initialize_library`）。libmmkv 的 libc++ 构造函数会调用 libmmkv 导出的符号，原来那时 libmmkv 还没重定位，会跳到 PLT0 的文件内偏移。
  - FindClass、Get(Static)MethodID/FieldID、AllocObject、ThrowNew 都走 `unlocked`：它们可能触发类初始化，静态块是 Java 代码，可能回到 native（MMKV 的静态块会 `loadLibrary`）。
  - **注意**：`apk2win.ps1` 不会编 native，改了 Rust 要先跑 `native\build.ps1 --no-default-features --features dynarmic`（`CARGO_BUILD_JOBS=1`）。
- `PackageInfo.signatures`：用 base.apk 的 v1 签名证书填（`AppSignatures`，在包信息注册之后第一次 `getPackageManager` 时填）。网易云 native 不判空就取长度，JVM 会崩。只有 v2+ 签名的 APK 仍是 null。
- 数据目录提前：`ShadowAppContext.createAppContext` 在 Robolectric 创建应用 Context 之前调用 `AppStorage.beforeAppContext`，`attachBaseContext` 里就能看到 `/data/user/0/<pkg>` 和 `/storage/emulated/0`。原来要等应用创建完才迁移，MMKV 拿到 `G:/...` 临时路径后初始化失败。另外 `getExternalFilesDir` 一直返回 Robolectric 临时目录（`EXTERNAL_FILES_DIR` 没跟着改），这次一并修正。
- 转换器（c70）：
  - `invoke-super` 调用框架或 JDK 接口的默认方法（`Application.ActivityLifecycleCallbacks.onActivityPreCreated`）时，也生成 `InterfaceMethodref`。原来只认应用自己的接口。
  - 类里有 invokespecial/invokestatic 引用接口方法时，类版本提到 52（版本 50 不允许，报 "Illegal type at constant pool entry"）。
  - 网易云这次是对已安装的 jar 做同样的版本修补后验证的，没有完整重转一遍（完整重转约 17 分钟）。
- 启动入口：跳过 `android:enabled="false"` 的 MAIN/LAUNCHER 组件。网易云在唯一启用的 `IconChangeDefaultAlias` 前面列了一个禁用的 LeakCanary 页和约 190 个禁用的图标别名。已安装的应用 `app.properties` 里存的是旧值，只有重装才会更新（网易云已手动改过）。
- 还没解决的：nblog/bilog 用 boost::filesystem 时 abort（signal 6），已转成 Java 异常，被应用吞掉，不影响启动；`dl_iterate_phdr` 未实现（libpoison 调用，返回 0）；ReLinker 兜底路径报 `Looked for: [armeabi-v7a]`，说明 `Build.SUPPORTED_ABIS` 不对。

## M3.35 网易云音乐：设备 ABI、dl_iterate_phdr、nblog 的 abort

结果：三项都在运行日志里生效——应用代码跑起来时设备 ABI 已经是 arm64-v8a，`dl_iterate_phdr` 有了实现（不再报 unimplemented），nblog/bilog 不再 abort。首帧 45.5 s（冷启动）、11.9 s（转换已缓存），网易云的「用户条款和隐私政策提示」对话框正常显示。native 单测 12 个通过。

- ABI 的来源与改法：Robolectric 的 `Build` 静态字段在类初始化时由 `ro.product.cpu.*` 系统属性算出（instrumented android-all 把它设成 `armeabi-v7a`），而 `Build` 在 Robolectric 于 `@Test` 之前 `installAndCreateApplication` 时就已经初始化，应用 `attachBaseContext` 里的 ReLinker 读到的就是旧值，于是兜底路径报 `Looked for: [armeabi-v7a]`。
  - 新增 `apk2win.runtime.DeviceAbi`，在 `ShadowAppContext.createAppContext` 最前面（早于 `AppStorage.beforeAppContext`）调用：先 `Class.forName("android.os.Build", true, loader)` 强制初始化，再设 5 个 `ro.product.cpu.*` 属性（abilist/abilist64=`arm64-v8a`，abilist32 空，abi=`arm64-v8a`，abi2 空），再用反射改写 `SUPPORTED_ABIS`、`SUPPORTED_64_BIT_ABIS`（`{arm64-v8a}`）、`SUPPORTED_32_BIT_ABIS`（空数组）、`CPU_ABI=arm64-v8a`、`CPU_ABI2=""`，最后回读打印。instrumented android-all 去掉了这些字段的 final，可以反射赋值。
  - 日志：`framework ABI: SUPPORTED_ABIS=[armeabi-v7a] SUPPORTED_64_BIT_ABIS=[armeabi-v7a, armeabi] …` → `device ABI: SUPPORTED_ABIS=[arm64-v8a] SUPPORTED_64_BIT_ABIS=[arm64-v8a] SUPPORTED_32_BIT_ABIS=[] CPU_ABI=arm64-v8a CPU_ABI2=`。
- `dl_iterate_phdr`（`elf.rs` + `hle.rs`）：`Lib` 记下 `phdr` 地址（有 PT_PHDR 用 `p_vaddr`+bias，没有就把 `e_phoff` 落到包含它的 PT_LOAD 里换算）、`phnum`，首次调用时为 `dlpi_name` 在客体堆上分配 C 字符串缓存。HLE 按 bionic 语义填 `struct dl_phdr_info`（0 `dlpi_addr` / 8 `dlpi_name` / 16 `dlpi_phdr` / 24 `dlpi_phnum`(u16) / 32 `dlpi_adds` / 40 `dlpi_subs` / 48 `dlpi_tls_modid` / 56 `dlpi_tls_data`，26..32 补零），先快照库列表（回调里可能 dlopen 新库），再逐个用 `rt.call` 回调，返回非 0 立即返回该值。`adds` 取当前库数。
  - 结构性验证：`hle::dl_iterate_phdr_tests` 两个单测（64 字节布局、phnum 截断到 16 位）。
  - 活体验证：临时关掉 urandom 修复做 A/B（开关已删）时，日志里 `[native] dl_iterate_phdr: 11 libraries to 0x40079108` 出现 9 次、换库后 `12 libraries` 出现 8 次，全程没有 `unimplemented function dl_iterate_phdr`，回调里也没有崩。最终构建里这个调用点（MMKV 的 terminate 路径）不再被走到，所以不再打印，属于预期。
- nblog/bilog 的 abort：根因不是 boost::filesystem，而是 `/dev/urandom` 不存在。rootfs 里没有 `dev/`，`openat "/dev/urandom"` 返回 ENOENT（紧跟 `D/NBLOG: has log locker true` 之后），libc++ 的 `random_device` 抛 `std::system_error`，boost::filesystem 包成 `filesystem_error`，没人接就 `std::terminate`；易盾 `libGXAnalyzeCore` 注册的 terminate 回调走进 MMKV 的 flush，MMKV 内部 abort（`tgkill(tgid, tid, 6)`，`x0/x1/x2 = tgid/tid/6`），apk2win 转成 Java 异常被应用吞掉。A/B 关掉修复即复现 abort、打开即消失，归因成立。
  - 修法：`open_guest_file` 开头把 `/dev/urandom`、`/dev/random` 接到合成的 1 MiB 随机文件（`%TEMP%\a2w-urandom-<pid>`，按长度复用，每次 open 从 0 开始并重新登记 fd）。它不是真设备，读超过 1 MiB 会 EOF，目前没有调用者读那么多。
  - 顺手补了 `flock`(32)：MMKV 的 `InterProcessLock` 原来 40 次全部 `-38(ENOSYS)`；单进程语义下 `LOCK_UN` 恒成功、fd 有效就返回 0、否则 `EBADF`。现在 74 次全 ok。
  - MMKV 自报正常：`version v1.2.13.1, page size 4096, arch arm64-v8a`、`current API level = 35`。
- 还没做的：
  - `inotify_init1`(26) 仍未实现，bilog 打 `E/BILOG: notify init failed` 后继续，不致命。
  - `/dev/ashmem` 仍 ENOENT，MMKV 回退到 fcntl 加锁，初始化能过。
  - `dl_iterate_phdr` 只列已加载的库，不含可执行本体和 vDSO；`dlpi_tls_modid`、`dlpi_tls_data` 恒 0。
  - 日志里的 `java.lang.NullPointerException: scenes must not be null`（`CoreInitTask.init`）在早先的运行记录里也有，属应用侧既有问题，与这三项无关。
- 验证：`.\native\build.ps1 test --no-default-features --features dynarmic` → 7 个单测 + 5 个 hellojni 集成测试全过；`gradle -q --no-daemon installDist` 通过。运行日志 `.cache\ncm-final2.log` / `.cache\ncm-final.log`：`[apk2win] startup: launcher done 1.0s | host jvm up 1.1s | sandbox ready 9.7s | activity created 11.5s | first frame 11.9s`、`[apk2win] screenshot D:\Developing\apk2win\.cache\shots\ncm-final2.png (420x780)`，`raised signal 6`、`unimplemented function`、`terminate called` 的计数都是 0；截图见 `.cache\shots\ncm-final.png`、`ncm-final2.png`。syscall 表 `.cache\ncm-syscalls-final.tsv`：`flock 74/74 ok`、`openat 134 次 16 失败`（改前 `flock 40 次 0 ok`、`openat 54 次 11 失败`）。

（doubao-dsf4.1）

## M3.36 wkernel：app_process64 跑通 am help

结果：`wkernel.exe --rootfs android-rootfs --env CLASSPATH=/system/framework/am.jar /system/bin/app_process64 /system/bin com.android.commands.am.Am help` 现在把 `STUB_ACTIVITY_HELP` 的 603 字节用法说明打到 stdout（首行 `usage: am [subcommand] [options]`；换行按 CRLF 落盘后 617 字节），并以退出码 0 结束；`… com.android.commands.am.Am start -n x/y` 也能走完 Java 层：stub 把 `Error: wkernel has no activity manager service; "am start -n x/y" cannot run.` 写到调用方 err fd，退出码 0，不是静默消失也不是崩溃。`/bin/sh -c "uname -a; echo ok"`、`dalvikvm64 -help` 输出不变。

一共四层根因，按发现顺序：

- **第一层：缺 init 环境变量，`AndroidRuntime::start` 直接返回、静默 exit(0)。** 现象是 stderr 里 `[android D/AndroidRuntime] >>>>>> START com.android.internal.os.RuntimeInit uid 0 <<<<<<` 之后一次 `nr=79`(newfstatat) 返回 0 就结束，stdout 空，退出码 0。原因是 `AndroidRuntime::start` 里 `getenv("ANDROID_ROOT"/"ANDROID_ART_ROOT"/"ANDROID_I18N_ROOT"/"ANDROID_TZDATA_ROOT")` 任一为 NULL 时直接跳 epilogue，不打任何日志。
  - 修法：`mod.rs` 新增 `android_init_env(rootfs)`（只在 rootfs 下存在 `system/bin/app_process64`/`app_process` 时生效），在 `run_cli` 的默认 env 之后、`cfg.env` 之前 push `ANDROID_ROOT=/system`、`ANDROID_DATA=/data`、`ANDROID_ART_ROOT=/apex/com.android.art`、`ANDROID_I18N_ROOT=/apex/com.android.i18n`、`ANDROID_TZDATA_ROOT=/apex/com.android.tzdata` 和 `BOOTCLASSPATH=/apex/com.android.art/javalib/{core-oj,core-libart,core-icu4j,okhttp,bouncycastle,apache-xml}.jar:/system/framework/framework.jar`（BCP 顺序是从 `boot.oat`/`boot-framework.oat` 里读出的构建期原文）。修完立刻出现 `[android I/AndroidRuntime] Using default boot image`、`Calling main entry com.android.commands.am.Am`。
- **第二层：servicemanager 回的不是可用 binder。** 原来 `build_svcmgr_reply` 只对 `SurfaceFlinger` 给 handle，其它服务回 `binder=0`（等于 null），Am 报 "Can't connect to activity manager"；改成所有服务都给 handle 后又撞上 libbinder 的 `Stability::set` 拒绝 0（`Can only set known stability, not 0.`，合法值 {3=vendor,12=system,63=vintf}）。
  - 修法：`fd.rs` 的 `BinderState` 加 `services: Mutex<Vec<String>>` + `service_handle`/`service_name`（同名复用，handle=index+1；trace 里能看到 `servicemanager lookup "activity" -> handle 1`、`"package" -> handle 2`），reply 里的 stability 从 `0i32` 改成 `12i32`(system)。
- **第三层：`am help` 的用法文本不在客户端，是服务端回给它的。** 用 `dexdump -d` 反汇编 `am.jar`（导出 `.cache/am_classes.dex`、`.cache/am_dump.txt`）确认 `Am.onRun()` 只有 `instrument` 和 `runAmCmd(getRawArgs())` 两条分支，`onShowUsage` 也只是 `runAmCmd(new String[]{"help"})`；整个 dex 里不存在 `usage`/`subcommand`/`start-activity` 字样，`services.jar` 里也只有 `"Activity manager (activity) commands:"`。真机的文案来自 system_server 的 `IBinder.shellCommand`。
  - 修法：`fd.rs` 加 `BINDER_TYPE_FD=0x6664_2a85`、`SHELL_COMMAND_TRANSACTION=0x5f43_4d44`（`'_CMD'`，trace 里是 `code=1598246212`）；`syscall.rs` 新增 `handle_shell_command`：按 offsets 读 flat_binder_object，取 `BINDER_TYPE_FD` 的 `data[off+8..off+12]` 当调用方 fd（实测 14/15/16 = dup 出来的 0/1/2），再解析 `writeStringArray`（count + 每条 len/utf16/NUL，4 字节对齐）得 args；`args[0]=="help"` 或空 → 把 `STUB_ACTIVITY_HELP` 写进 out fd，否则把 `Error: wkernel has no activity manager service; …` 写进 err fd，最后 `queue_binder_reply` 回 int 0（`Parcel.readException()` 读 0 = 无异常）。
  - 这里踩过一个坑：第一版拿"整个对象区末尾"当字符串数组起点，但 `shellCommand` 的 parcel 顺序是 3 个 fd 对象 → 字符串数组 → 2 个尾随 binder 对象（ShellCallback、ResultReceiver），于是 count 从 binder 对象里读成 0、args 恒空（靠 `args.is_empty()` 兜底才凑合走 help 分支，`am start` 完全不行）。改成用最后一个 fd 对象末尾（`fds_end`）当起点后 `args` 正常，trace 里能看到 `args=["help"]`、`args=["start","-n","x/y"]`。
- **第四层：usage 打出来了，进程却不退出。** 主线程停在 `art::JII::DestroyJavaVM` → `ThreadList::WaitForOtherNonDaemonThreadsToExit` → `ConditionVariable::WaitHoldingLocks`，13 个客体线程全在阻塞（5 个 JIT、Signal Catcher、perfetto_hprof、HeapTaskDaemon、RefQueue/Finalizer/FinalizerWatchdog、libbinder 池线程）。取证（对 libart.so 反汇编，符号化 `libart` 要加 0x12a000，`WaitForOtherNonDaemonThreadsToExit` 在 0x5c0b80）：
  - `5c0b8c: mrs x8, TPIDR_EL0` / `5c0b90: ldr x21, [x8, #0x38]` → `Thread::Current()` 就是 TLS slot 7；等待循环里 `5c0c64: ldr w9, [x9, #0x14]` / `5c0c68: cbnz w9, …` → `Thread::daemon_` 在 `Thread+0x14`（非 0 即 daemon）。
  - 按这两个偏移逐线程读客体内存（`WKERNEL_DUMP_ART=1` 的 `[art]` 行）：主线程 slot 7 是 0，其余 12 个线程 `daemon=1`，只有 `tid=115`（`Binder:100_1`，libbinder 池线程）是 `daemon=0`。
  - 主线程 slot 7 为 0 不是 bug：AOSP 的 `ThreadList::ShutDown()` 是 `if (contains) { Runtime::Current()->DetachCurrentThread(); } WaitForOtherNonDaemonThreadsToExit();`，先把自己 detach 掉再等别人，所以此时 `self == nullptr` 正常，真正卡住的是"表里还有一个非 daemon 线程"。
  - 那个线程永远退不出去：它 attach 到 JVM 之后一直停在 wkernel 模拟的 `/dev/binder` 阻塞读上（trace 里 `binder(/dev/binder) blocking read tid=115`），而 wkernel 永远不会有 incoming transaction 把它唤醒。
  - 修法：`BINDER_WRITE_READ` 的纯读分支（`write_size==0` 且本次没读到数据）里，如果调用线程不是进程主线程（即池线程），直接返回 `-EBADF`，并打一行 `binder(...) pooled read tid=… -> EBADF (no incoming transactions)`。libbinder 的 `IPCThreadState::joinThreadPool` 对 `-EBADF` 是跳出循环而不是重试，线程随之退出，ART 的 `thread_exit_cond_` 被唤醒，`DestroyJavaVM` 继续走完（后面 `SuspendAllDaemonThreadsForShutdown` 最多抱怨/等 2 s，然后按"假定已挂起"继续），进程正常退出。

顺带修的真问题：

- **logd 报文头长度不是固定的**：实测 liblog 报文里 prio 落在 index 11（`00 64 00 8b … 06 61 73 68 6d 65 6d 00 …`，prio=`0x06`、tag=`ashmem`），而 Java 侧 `Log.println_native` 的报文头不一样，旧代码硬编码 `data[11]`/`data[12..]` 会把 tag 切错（表现为 `[android ?/�] Oactivity`）。`fd.rs` 新增 `decode_log_msg(data) -> Option<(prio, tag, msg)>`：在 `0..min(40)` 里找"prio∈1..=7 且 NUL 结尾的可打印 tag(≤32)"的位置再切；`WKERNEL_LOGD=1` 时打印全部级别（ART 全量启动日志、abort 信息都从这里看）。
- `handle_binder_ioctl` 里的 `SHELL_COMMAND_TRANSACTION` 分支和 `write_guest_fd`（走 `t.proc.fds` + `OpenFd::write_arc`）是这轮新加的；`BR_FAILED_REPLY` 兜底分支保留。

调试脚手架（都在环境变量后面，不带就不影响正常跑）：`WKERNEL_SAMPLE_PC=1` 打开看门狗（每 2 s 检查 guest 是否 idle>2 s，打印 `[stuck] tid/nr/pc/a…`、每线程 nr/pc、futex 所在 maps 行、futex 阻塞 backtrace；`WKERNEL_DUMP_MAPS=1` 额外 dump 整个 maps）；`WKERNEL_DUMP_ART=1` 打印每线程 `[art] tid=… attached: slot38 0 -> 0x…`（TLS slot 7 的变化 + guest backtrace，用来抓 JNI attach 现场）和 `[stuck]` 时的 `[art] tid=… thread=0x… daemon=…` 表；`WKERNEL_SIGQUIT=1` 在 idle>6 s 时给客体 Signal Catcher（nr=137 的线程）塞一个 SIGQUIT，让 ART 自己 dump 线程表（实测信号被消费、Signal Catcher 转去 `SuspendAll`，但客体线程全停在我们这边的阻塞 syscall 里、不响应挂起请求，所以 dump 出不来）。符号化用 `llvm-symbolizer`；`libutils.so`/`libandroid_runtime.so` 只有 dynsym，出不来函数名，只能按最近导出符号估（attach 现场落在 `libandroid_runtime+0x8bb4` 附近，也就是 `AndroidRuntime::getJNIEnv()` 那一带，说明池线程是通过 JNI attach 进 ThreadList 的）。

验证（PowerShell，`D:\Developing\apk2win`）：

- `& native\target\release\wkernel.exe --rootfs android-rootfs --env CLASSPATH=/system/framework/am.jar /system/bin/app_process64 /system/bin com.android.commands.am.Am help` → stdout 首行 `usage: am [subcommand] [options]`（603 字节文本，CRLF 落盘 617 字节），退出码 0。
- `… com.android.commands.am.Am start -n x/y` → stderr 末行 `Error: wkernel has no activity manager service; "am start -n x/y" cannot run.`，退出码 0。
- `& native\target\release\wkernel.exe /bin/sh -c "uname -a; echo ok"` → `Linux apk2win 6.6.0-wkernel #1 SMP PREEMPT Mon Dec 14 2026 aarch64 Linux` + `ok`，退出码 0。
- `& native\target\release\wkernel.exe --rootfs android-rootfs /apex/com.android.art/bin/dalvikvm64 -help` → `dalvikvm: [options] class [argument ...]` 及完整选项列表，退出码 0。
- `.\native\build.ps1 test --no-default-features --features dynarmic` → 库单测 8 passed / 0 failed，`bionic_thread_layout_dynarmic` ok；`hellojni` 那 4 个（fib/io/gl/threads）因为工作区里没有 `rootfs\`（`native/fetch-bionic.ps1` 生成、被 gitignore）而报 `libhellojni.so needs libc.so, not found beside the library or in /system/lib64`，与本次改动无关。

还没做到的：

- `am` 的用法文本是 wkernel 自己合成的（`STUB_ACTIVITY_HELP`），不是 `ActivityManagerShellCommand` 的原文；真文案要 system_server 跑起来才有。承载它的链路（ART、JNI、libbinder、`/dev/binder`、带 stdio fd 的 `SHELL_COMMAND_TRANSACTION`）是真实 Android 代码。
- `am start -n x/y` 只到"Java 层正常报错"：错误文本由 stub 写到调用方 err fd，`Am` 自己没打印 "Error type 2"（那需要一次真的 RemoteException）。
- 客体线程的挂起/checkpoint 请求仍不生效：线程停在我们这边的阻塞 syscall（futex / binder read / `read(4)`）里时不会跑 ART 的 suspend check，所以 SIGQUIT 的线程 dump、`SuspendAll` 都会卡住；留待以后做"阻塞 syscall 可被挂起请求打断"。
- 启动期那个 `dex2oat64` 子进程（`--boot-image=/apex/com.android.art/javalib/boot.art --single-image --compiler-filter=verify …`）行为还不稳定：有时 `compiler_driver.cc:1142] Failed to resolve class Lcom/android/i18n/phonenumbers/NumberParseException;` → `Runtime aborting...` → SIGABRT 退出（父进程照跑），有时在 mmap + `PR_SET_VMA` 循环里一直长。`[android I/AndroidRuntime] Using default boot image` 之后没有任何 image 报错，所以"ART 为什么判 boot image 不可用而触发 dex2oat"仍未查明。

（doubao-dsf4.1）

## M3.37 wkernel：/dev/wkfb 窗口，Skia 画到 Windows 窗口

结果：`/dev/wkfb` 接进 wkernel 了。客体 write 一帧（16 字节头 + RGBA）就在宿主弹出一个 Win32 窗口显示；客体 read 拿到 16 字节一条的输入事件。冒烟帧（320x240 渐变，`cat /tmp/frame.rgba > /dev/wkfb`）落盘后与输入字节级一致（0 个像素差异）。主要目标达成：`app_process64` 下跑 `WkfbDemo`，用 Android 自己的 `android.graphics.Bitmap` + `Canvas` + `Paint`（libhwui 里的 Skia）画出 480x320 的一帧——背景、圆角矩形、带描边的圆、直线、描边矩形、三角形、一行 `wkernel + Skia` 文字——`Bitmap.copyPixelsToBuffer` 取 RGBA 写进 `/dev/wkfb`，然后循环 read 输入：autotap 注入按下后画布上多出一个红色圆点、帧号从 `0f` 变 `1f`。不开 headless 跑，桌面上确实出现标题 `wkernel - Android` 的窗口（`EnumWindows` 查到 `hwnd=723436`、类名 `WkernelFbWindowClass`、rect `208,208 496x359`），窗口里显示的就是这一帧。

接入方式（照 `/dev/binder`、eventfd、管道的样子）：

- `mod.rs`：加 `pub mod fb;`；`Kernel` 多一个 `fb: Arc<fb::FbState>`，在 `Kernel::new` 里建——一个内核一份，于是 `fork`/`execve` 出来的进程打开 `/dev/wkfb` 都指向同一个窗口、同一个事件队列、同一个 dump 路径。
- `fd.rs`：`OpenFd::Wkfb { state, nonblock }`，实现 `guest_path`/`read`/`write`/`poll_revents`，并在 `read_arc`/`write_arc` 里像 `PipeRead`/`EventFd` 那样先把 `Arc<FbState>` 摘出来再调用——阻塞的 read 因此不握着 fd 的互斥量，`syscall.rs` 里那句 `t.unlocked(...)` 也照旧把 GIL 放掉，别的客体线程能继续跑。`poll_revents` 里"有事件才 POLLIN、永远 POLLOUT"，和 eventfd 同一套写法，`poll`/`ppoll`/`epoll_wait` 都走它。
- `syscall.rs`：`open_resolved` 认 `name == "wkfb"`（顺带把 `O_NONBLOCK` 传进去）、`stat_resolved` 的字符设备白名单加 `wkfb`（`0o020666`）、`stat_open_fd` 也认（`fstat` 得到字符设备）。
- `vfs.rs`：`/dev` 的 `getdents64` 列表加 `("wkfb", DT_CHR)`。
- `fb.rs` 修的三处：dump 前 `create_dir_all` 父目录（原来 dump 到不存在的 `.cache\fb\` 会静默无输出）；`WM_DESTROY` 里把 `window_started` 复位（原来关一次窗以后再也不开）；新增 `WKERNEL_FB_TRACE=1` 打每次 write/事件。

踩到的坑，按发现顺序：

- **零字节头就没有帧**：头一条冒烟我直接把 320x240 的纯 RGBA 塞进 `/tmp/frame.rgba`，结果 `cat: write error: Invalid argument`。协议是"16 字节头 + 像素"的一整帧，文件必须自带头；`FbState::write` 见到开头不是 `WKFB` 就清空缓冲返回 `-EINVAL`，这是对的，错的是素材。
- **一帧分两次 write 是常态**：`cat` 把 307216 字节拆成 262144 + 45072，`FbState.pending` 累积分片后才算成帧，所以 trace 里第一行是 `frame 0x0 (pending 262144)`、第二行才是 `frame 320x240 (pending 0)`。Java 侧 `FileOutputStream` 也是先 header 再像素，同样靠这个累积。
- **"卡死"其实是 JIT 在编译**：`WkfbDemo` 第一次跑到 `Typeface.create("sans-serif", …)` 就再也不往下走，6 s、14 s 都没有下文，`[stuck]` 一次都没打——因为 ART 的 `System.exit` 看门狗线程每 200 ms 一个 nanosleep，会把 `LAST_SYSCALL_MS` 刷掉，idle 检测永远不触发。为此加了 `WKERNEL_PC_DUMP=1`（每秒抢一次 GIL 采当前运行线程的 PC 再对 maps 归位，见下），采样落在 `libart-compiler.so`/`libvixl.so` 上：不是死锁，是 JIT 在 dynarmic 下编译字体那条链路的方法，慢。熬过去之后 `typeface = android.graphics.Typeface@…`、`measureText ok 247.0`、`drawText ok` 全出来了，首帧从进程启动算约 14 s，之后每帧 27~125 ms。
- **`System.exit()` 结束不掉进程**：一开始用"空闲 N 毫秒就 `System.exit(0)`"做自动退出的看门狗，结果进程永远不消失（`[pc]` 一直停在 `libc +0x604f8`）。主线程此时正阻塞在 `/dev/wkfb` 的 read 上（宿主 condvar），shutdown 等不到它，等于 M3.36 那条"阻塞 syscall 不可被打断"的另一副面孔。改成：read 放 daemon 线程，主线程只在 `doneLock` 上 `wait(200)`，空闲超时或 `EVT_CLOSE` 之后从 `main` 正常返回，`DestroyJavaVM` 一路走完，进程干净退出（`VM exiting` 之前还打印了 `exiting after 2 frame(s) in 15392 ms`）。
- **d8 不吃目录**：build-tools 35 的 `d8.bat` 拿 `classes` 目录当输入直接 `Unsupported source file type`。先把 class 打成 `classes.jar` 再喂它就好了；另外 `d8`/`javac` 往 stderr 写警告会让 `$ErrorActionPreference='Stop'` 把脚本打断，`build.ps1` 里因此改成 Continue + 查 `$LASTEXITCODE`。
- **确认窗口别用 `FindWindowW`**：PowerShell 里 `[DllImport(CharSet=CharSet.Unicode)] FindWindowW` 会被 .NET 拼成 `FindWindowWW`，静默返回 0，白等 60 s。改 `EnumWindows` + `GetWindowTextW` 才看到窗口（顺便确认类名、标题、rect）。
- 顺带一条：`app_process64` 启动时那个 `dex2oat64` 子进程还是老样子会 `Failed to resolve class Lcom/android/i18n/phonenumbers/NumberParseException;` → `Runtime aborting...`（父进程照跑，和 M3.36 记的一致）。

调试脚手架（都带环境变量才开，不设就完全不进热路径）：`WKERNEL_FB_TRACE=1` 打每次 write 的字节数/当前帧尺寸/pending 长度和每条入队事件；`WKERNEL_PC_DUMP=1` 每秒采一次"当前正在跑的客体线程"的 PC，按 `/proc/self/maps` 归到"模块 + 段权限 + 偏移"打 `[pc] pid=… pc=… lib… +0x…`——这是抓"用户态空转、一个 syscall 都不发"那类卡死唯一有效的办法，`[stuck]` 对那种情况无用。`WKERNEL_FB_HEADLESS=1` 不开窗、`WKERNEL_FB_DUMP=<路径>` 每帧落一张 BMP（写的是 BMP，扩展名不影响；内容 32bpp top-down BGRA）、`WKERNEL_FB_AUTOTAP=x,y,延迟毫秒[;…]` 在首帧后注入按下/抬起。

验证（PowerShell，`D:\Developing\apk2win`）：

- 宿主冒烟：`$env:WKERNEL_FB_HEADLESS='1'; $env:WKERNEL_FB_DUMP='…\.cache\fb\smoke.bmp'; & native\target\release\wkernel.exe /bin/sh -c "cat /tmp/frame.rgba > /dev/wkfb"` → 退出码 0，trace `[wkfb] write 262144 …` / `[wkfb] write 45072 bytes -> frame 320x240 (pending 0)`；落盘 `.cache\fb\smoke.bmp` 307254 字节（54 字节 BMP 头 + 320x240x4），把 BMP 还原成 RGBA 与输入逐像素比对 → 差异 0。
- Skia 首帧（无 autotap）：`$env:WKERNEL_FB_DUMP='…\frame1.bmp'` + `--env CLASSPATH=/data/local/tmp/wkfb-demo.jar --env WKFB_DEMO_EXIT_MS=2000 /system/bin/app_process64 /system/bin WkfbDemo` → 退出码 0，`[demo] frame 1 (first frame) 79 ms`，落盘 `.cache\fb\frame1.bmp` 614454 字节（480x320）。取色：`5,5=#181c26`（背景）、`60,60=#e9783c`（圆角矩形）、`300,90=#3cc8be`（圆）、`300,30=#fafafa`（描边）、文字带 y=270..315 近白像素 1753 个（Roboto 真字形）。PNG 版 `.cache\fb\frame1.png`。
- autotap 后：`WKERNEL_FB_AUTOTAP=120,200,800` → `[wkfb] event kind=0 x=120 y=200`、`[demo] frame 2 (touch kind=0 @120,200) 34 ms`、`[wkfb] event kind=2 …`，落盘 `.cache\fb\frame2.bmp`，`(120,200)` 处像素 `#df3738`（`argb(220,255,60,60)` 叠在 `#181c26` 上的精确值），(90..150,170..240) 附近红色像素 1020 个。PNG 版 `.cache\fb\frame2.png`。
- 真窗口：不设 headless、`WKERNEL_FB_AUTOTAP=120,200,1200`、`WKFB_DEMO_EXIT_MS=15000` → `EnumWindows` 查到 `723436|7484|WkernelFbWindowClass|wkernel - Android|208,208,496x359`，桌面截图 `.cache\fb\window-desktop.png`、窗口裁剪 `.cache\fb\window-shot.png`（能看见形状、`wkernel + Skia`、以及 autotap 点的红圆）。
- 回归：`… com.android.commands.am.Am help` → 退出码 0，首行 `usage: am [subcommand] [options]`；`/bin/sh -c "uname -a; echo ok"` → `Linux apk2win 6.6.0-wkernel #1 SMP PREEMPT Mon Dec 14 2026 aarch64 Linux` + `ok`，退出码 0；`.\native\build.ps1 test --no-default-features --features dynarmic --lib` → `8 passed; 0 failed`。

工具与产物：`tools/wkfb-demo/WkfbDemo.java`（Skia 画帧 + 读事件 + 画触点圆）、`tools/wkfb-demo/WkfbPoll.java`（fd 语义自测：ppoll 空闲时只报 POLLOUT、`O_NONBLOCK` 读应 `EAGAIN`、epoll 注册后可读性）、`tools/wkfb-demo/build.ps1`（javac → `classes.jar` → d8 → `wkfb-demo.jar`，顺手拷到 `android-rootfs/data/local/tmp/`）；冒烟素材 `linux-rootfs/tmp/frame.rgba`（自带头的一帧 320x240 横向红/纵向绿渐变）。

还没做到的：

- `WkfbPoll` 只跑到前两项检查就停了（`poll(timeout=0) = 1 revents=4`、`ok poll returns POLLOUT while idle`、`ok poll reports no POLLIN while idle`），`O_NONBLOCK` 的 `EAGAIN`、`epoll_wait` 看到第二条记录这两段还没有结果——类已经编进 jar，命令是 `WKERNEL_FB_HEADLESS=1 WKERNEL_FB_AUTOTAP=20,20,1000 … /system/bin/app_process64 /system/bin WkfbPoll`，下次接着跑即可。
- 从非主线程 `System.exit()` 结束不掉进程这条没有在内核里解决，只是让 demo 绕开了；根因还是"客体线程阻塞在宿主的等待里时，`exit_group`/挂起请求叫不醒它"（M3.36 已记的同一条）。
- 只有"整帧拷出来再 write"这一条路（`copyPixelsToBuffer`）。真机的 `Surface`/EGL 那条链（`libui` + gralloc + `eglSwapBuffers` → `/dev/wkfb`）没做，所以窗口尺寸固定跟帧走、没有 resize 重传。
- 首帧 ~14 s 里大头是 JIT 在 dynarmic 下编译字体/Typeface 相关方法（`WKERNEL_PC_DUMP=1` 能看到 PC 一直落在 `libart-compiler.so`），不是 Skia 慢；要更快得考虑关 JIT（`-Xint`）或让 ART 走 interpreter-only 的 image，没试。

（doubao-dsf4.1）

## M3.38 wkernel：修完 BOOTCLASSPATH/dex2oat64、WkfbPoll 全项与可中断阻塞 syscall

结果：M3.37 遗留的三项内核/自检问题全部收尾通过。

1. **补全 12 jar `BOOTCLASSPATH` 消除 `dex2oat64` 启动中止**（`native/src/wkernel/mod.rs` `android_init_env`）：
   - `NumberParseException` 位于 `/system/framework/ext.jar`，此前只列到 `framework.jar` 导致 ART 判定 boot image 校验不匹配并派生 `dex2oat64` 中止。补全 `ext.jar:telephony-common.jar:voip-common.jar:ims-common.jar:framework-atb-backward-compatibility.jar` 后，`WKERNEL_LOGD=1` 下 `WkfbDemo`、`WkfbPoll`、`Am help` 均无 `dex2oat64` 报错或中止；`WkfbDemo` 进程内耗时从 ~15.4 s（M3.37）降至 `9.86 s`（`wall_ms=17243`，2 帧+2 s 退出）。
2. **`/dev/wkfb` 非阻塞语义与 `WkfbPoll` 全项通过**：
   - `syscall.rs` 补全 `fcntl(F_GETFL/F_SETFL)` 与 `ioctl(FIONBIO)` 对 `OpenFd::Wkfb` 的 `nonblock` 支持。
   - Android 11 的 `android.system.Os` 未公开 `epollCreate1`，`tools/wkfb-demo/WkfbPoll.java` 补充走 `android.os.MessageQueue.addOnFileDescriptorEventListener`（底层为 `libutils` `Looper` 的原生 `epoll_create1`/`epoll_ctl`/`epoll_pwait`）。实测 `POLL TEST OK`（退出码 `0`）：`POLLOUT` 空闲就绪、无 `POLLIN`、`O_NONBLOCK` 读返回 `EAGAIN`、`ppoll` 唤醒读取第一条 `DOWN`（16 B）、`MessageQueue` epoll 读取第二条 `UP`（16 B）。
3. **可中断阻塞 syscall**（`fb.rs`、`fd.rs`、`process.rs`、`syscall.rs`）：
   - 为 `FbState`、管道、eventfd、timerfd、`wait_poll` 及 `nanosleep`/`clock_nanosleep` 实现按 ≤20 ms 分片等待 + `should_wake()` 检查；`exit_group` 与线程信号投递均调用 `wake_all_blocked()` / `fb.wake_all()`。实测主线程阻塞在 `/dev/wkfb` 读时，守护线程调 `System.exit(0)` 可立即唤醒并以退出码 `0` 干净退出（`6.27 s`）。
4. **回归**：`cargo test --lib --no-default-features --features dynarmic`（8 passed / 0 failed）、`/bin/sh -c "uname -a; echo ok"`、`fastfetch --pipe`、`Am help`（退出码 `0`，无 dex2oat 中止）、`getprop ro.product.cpu.abilist64`（`arm64-v8a`）全部通过。

## M3.39 wkernel：路线 B 首个真实 APK Activity 界面与交互闭环

结果：完成真实 `.apk` Activity 在 Windows Win32 窗口中的首帧渲染与点击交互闭环。

1. **内核支撑**（`native/src/wkernel/syscall.rs`、`process.rs`）：
   - 实现 Linux ARM64 系统调用 `270`（`process_vm_readv`），使 ART 的 `art::SafeCopy` / `FaultManager::IsInGeneratedCode` 可正常读取受控代码页信息，从而把托管层的隐式空指针访问从致命 `SIGSEGV`/`debuggerd` 中止转为 Java `NullPointerException`。
   - `process.rs` 的 `deliver_signal` 增加仅在 `--trace` 下输出的 `SIGSEGV` PC/LR/SP 诊断日志。
2. **WkHost 进程内宿主与 FakeServices**（`tools/wkhost/**`、`tools/build-wkhost.ps1`、`run-apk.ps1`）：
   - `FakeServices.java` 注入伪系统服务到 `ServiceManager`（`display`、`window`、`package`/`permissionmgr`/`appops`/`user`、`activity`/`activity_task`、`accessibility`、`input_method`、`input` 等），含 `IActivityManager.getContentProvider`（返回带 uid=1000 `ApplicationInfo` 与 `IContentProvider` 代理的 `ContentProviderHolder`）及 `IInputManager.getInputDeviceIds`/`getInputDevice`（通过 `KeyCharacterMap.CREATOR.createFromParcel` + `InputDevice` 14 参构造，消除 `PhoneWindow.preparePanel` 的 `KeyCharacterMap$UnavailableException`）。
   - `stubs/android/net/...` 补全 `TetheringManager` / `WifiFrameworkInitializer` 编译进 `wkhost-bootstubs.jar`（供 `SystemServiceRegistry.<clinit>` 初始化，配合 `conscrypt.jar` 与 `framework-statsd.jar`）。
   - `WkHost.java` 完成 `SurfaceSession`、`ActivityThread.systemMain()`、`LoadedApk`、`ContextImpl.createActivityContext()`、`Activity.attach` / `onCreate` / `onStart` / `onResume` / `makeVisible`、`DecorView.draw` 软光栅输出到 `/dev/wkfb` 以及触摸事件回注 `activity.dispatchTouchEvent`。
   - `tools/demoapp` 提供测试 APK（`com.wkernel.demo`，含 `MainActivity`、`TAP ME` 按钮与 `Taps` 计数展示）。
3. **验证结果（PowerShell，`D:\Developing\apk2win`）**：
   - 无头 AutoTap（`.\run-apk.ps1 -Apk /data/app/com.wkernel.demo/base.apk -Headless -Dump <scratch>\wkfb-post.bmp -AutoTap "270,510,1500" -TimeoutSec 40`）：输出 `[wkhost] SurfaceSession ok`、`[wkhost] frame #1 in 468 ms`..`frame #7`、`[wkhost] touch action=0/1 x=270 y=510`、`[demo] Taps: 1`，转成 PNG 后视觉确认界面完整渲染 `"Wkernel Demo"`、`"Hello from an APK on wkernel"`、`"TAP ME"` 与 `"Taps: 1"`。
   - 非无头真窗口冒烟（`.\run-apk.ps1 -Apk /data/app/com.wkernel.demo/base.apk -TimeoutSec 35`）：`EnumWindows` 于 ~24 s 检出可见窗口（`cls='WkernelFbWindowClass'`、`title='wkernel - Android'`），真实鼠标点击触发 `[demo] Taps: 1`..`4` 与 `[wkhost] frame #1`..`#8`（~192–441 ms/帧），stderr 无异常堆栈。
   - 回归全绿：`.\native\build.ps1 test --lib --no-default-features --features dynarmic`（`8 passed; 0 failed`）、`/bin/sh -c "uname -a; echo ok"`（退出码 `0`）、`Am help`（退出码 `0`，无 `dex2oat64` 中止）、`WkfbPoll`（`POLL TEST OK`，退出码 `0`）。
- **已知局限与观测到的延迟瓶颈**：
   - 实测首帧冷启动 ~22–24 s（dynarmic 下 ART JIT 与框架初始化），单帧软件重绘 ~190–470 ms（~2–5 FPS），且当前触摸一次会触发 2–3 次整屏重绘，叠加全局 GIL 与 `fb.rs` 宿主逐帧拷贝 + `StretchDIBits(HALFTONE)`，交互有明显卡顿。
   - 当前仍走 `DecorView.draw` 整帧拷贝到 `/dev/wkfb`，尚未接通 SurfaceFlinger / EGL / VSync 及窗口缩放重排。
   - `.gitignore` 中的 JAR/APK（`wkhost.jar`、`wkhost-bootstubs.jar`、`android-rootfs/data/app/com.wkernel.demo/base.apk`）需通过 `.\tools\build-wkhost.ps1` 重新生成。

## M3.40 wkernel：dynarmic fastmem / RW 页表直通、零拷贝 blit 与点击重绘合并

结果：定位并打通内存直通、宿主帧拷贝与冗余重绘三处主要瓶颈，冷启动缩减约 6.5 s、无头点击帧耗时从 ~262–369 ms 降至 148–151 ms。

1. **`dynarmic/shim.cpp` 内存与缓存热路径修复**：
   - 修复 `a2w_dyn_map_external` / `a2w_dyn_protect` 原先只在 `prot == 7` 时写入页表的问题，改为 `(prot & 3) == 3`（所有 `PROT_READ | PROT_WRITE` 堆/栈/Bitmap/ashmem 页全部进入 JIT 直通页表，不再回落 C++ 虚函数回调）。
   - 开启 `conf.fastmem_pointer = reinterpret_cast<uintptr_t>(c->base)`（`fastmem_address_space_bits = 34`、`recompile_on_fastmem_failure = true`），并在 `a2w_dyn_protect` 对私有页按连续区间同步 `VirtualProtect`（`CopyFromGuest` / `CopyToGuest` 在宿主访问受限私有页时临时解保护并还原）。
   - `a2w_dyn_map_external` 与 `a2w_dyn_protect` 仅在区间确实包含已翻译代码页（`code[p] != 0`）时才调 `InvalidateCacheRange`，避免对纯数据/堆页 `mprotect` 时反复刷新 JIT 缓存。
2. **`fb.rs` 零拷贝 blit**：
   - `FbInner.bgra` 改为 `Arc<Vec<u8>>`，`FbState::write` 预分配精确大小缓冲完成 RGBA→BGRA 转换，`WM_PAINT` 锁内仅 `Arc::clone` 避免每帧 2 MB 拷贝；当客户区与帧尺寸一致（1:1）时直接走 `SetDIBitsToDevice`，仅窗口被缩放时回退 `SetStretchBltMode(HALFTONE)` + `StretchDIBits`。
3. **`WkHost.java` 重绘合并与耗时拆分**：
   - 单次触摸将原先最多 2–3 次整屏重绘合并为 `dispatchTouchEvent` 后的一次队列末尾调度（`removeCallbacks(scheduleRedraw)` + `post(scheduleRedraw)`），落在异步 `mPerformClick` 之后。
   - 前 10 帧输出 `draw` / `copy` / `write` 分段耗时。
4. **验证对比（PowerShell，`D:\Developing\apk2win`）**：
   - `SurfaceSession ok` 耗时：`6554 ms`（M3.39） → `4695 ms`（M3.40）。
   - Win32 窗口弹窗耗时（`EnumWindows` 检出可见 `WkernelFbWindowClass`）：`~24 s` → `17.57 s`（`17572 ms`）。
   - 无头 AutoTap（`com.wkernel.demo`）：`frame #1` `490 ms (draw=440 copy=25 write=25)`，`frame #4` `148 ms (draw=126 copy=7 write=15)`，`frame #5` `151 ms (draw=131 copy=6 write=14)`，输出 `[demo] Taps: 1` 且截图确认界面渲染正常；真窗口交互实测达 `[demo] Taps: 1..8`，`frame #8` 低至 `20 ms`。
   - 全部回归通过：`cargo test --lib --no-default-features --features dynarmic`（`8 passed; 0 failed`）、`/bin/sh -c "uname -a; echo ok"`（退出码 `0`）、`Am help`（退出码 `0`）、`WkfbPoll`（`POLL TEST OK`，退出码 `0`）。
5. **性能诊断备注**：对比 `-Xusejit:false`（首帧仍在 25 s 档）与分段日志可见，当前单帧 85%+ 时间（`draw=126~183 ms`）花在 `DecorView.draw` 软光栅路径的 dynarmic CPU 翻译执行与 `precise_faults`（`check_halt_on_memory_access=true` 会关闭 JIT `GetSetElimination` 优化）+ 全局 GIL，而非像素拷贝/写 `/dev/wkfb`。

## M3.41 wkernel：点亮首个真实第三方 APK（`Activity Manager - v5.3.4.apk`）

结果：在不改动 `example-apk/` 源文件的前提下，完成首个真实第三方 AndroidX/Room/Glide APK（`com.activitymanager`）的完整界面渲染与 Win32 窗口展示。

1. **内核系统兼容修复**（`native/src/wkernel/vfs.rs`、`syscall.rs`）：
   - `vfs.rs`：补充 `/sys` 及 `/sys/devices/system/cpu/{cpu0..cpu3,present,online,possible,cpufreq}` 目录枚举（解决 Glide 线程池按 `/sys/devices/system/cpu/cpu*` 数核得到 `0` 抛出 `IllegalArgumentException`）以及 `/proc/sys/kernel/random/boot_id`（供 `libcutils` ashmem 读取）。
   - `syscall.rs`：`fcntl` 补充 `F_GETLK`（`5`）/ `F_OFD_GETLK`（`36`）写回 `F_UNLCK`（解决 Android SQLite/Room `PRAGMA journal_mode` 报 `SQLITE_PROTOCOL`）；`/dev/ashmem`（`OpenFd::Memfd` 且 `is_ashmem`）的 `fstat`/`newfstatat`/`statx` 改为字符设备类型 `0o020666`（`S_IFCHR`）、返回非零且与 `/dev/ashmem` 一致的 `st_rdev` 和 inode，并补齐 `ASHMEM_SET_PROT_MASK`/`ASHMEM_GET_PROT_MASK` ioctl（消除 `CursorWindow: ashmem_create_region() failed: errno=25`）。
2. **`run-apk.ps1` 与 `WkHost`/`FakeServices` 增强**：
   - `run-apk.ps1`：自动调 `aapt2 dump badging` 提取包名与 `launchable-activity`，按包名部署到 `android-rootfs/data/app/<pkg>/base.apk`，并解压 `lib/arm64-v8a/*.so` 到 `lib/arm64/`。
   - `tools/wkhost/stubs/android/os/ext/SdkExtensions.java`：提供 `android.os.ext.SdkExtensions` 桩进 `wkhost-bootstubs.jar`（供 `androidx.core.os` 初始化）。
   - `FakeServices.java`：补充 `ParceledListSlice`、`resolveContentProvider`/`getProviderInfo`/`getServiceInfo`/`getInstalledPackages`/`getInstalledApplications`/`queryIntentActivities`/`getPackageUid`/`getPackagesForUid` 等，补充常用 Android 11 系统服务代理，并让 `IContentProvider.call("LIST_*")` 返回空 `HashMap<String, String>`（修复 `EditText`/`DeviceConfig` 访问空 `entrySet()` 导致 `SearchView` 初始化失败）。
   - `WkHost.java`：`getPackageArchiveInfo` 拉取 `GET_PROVIDERS | GET_SERVICES`，优先匹配 `.MainActivity`，调用 `ActivityThread.installContentProviders` 安装 App ContentProvider（含 `androidx.startup.InitializationProvider`），增加 `OnGlobalLayoutListener` 与启动前 5 s 定期刷新调度。
3. **验证结果（PowerShell，`D:\Developing\apk2win`）**：
   - `Activity Manager` 无头验证（55 s）：`installContentProviders (2)` 成功，无 SQLite/`CursorWindow`/SearchView 异常，`frame #1`..`#10` 持续渲染（`frame #9/#10` 降至 `8 ms`）；截图 visually verified 显示蓝色 Material ActionBar（`Activity Manager`、搜索与菜单图标）及 RecyclerView 列表项（Glide 适配图标 + `Activity Manager` / `com.activitymanager`）。
   - `Activity Manager` Win32 真窗口验证（55 s）：`EnumWindows` 于 `35.66 s` 检出可见窗口（`cls='WkernelFbWindowClass'`、`title='wkernel - Android'`），渲染 `frame #1`..`#9` 且 stderr 无异常。
   - 全部 5 项回归通过：`cargo test --lib --no-default-features --features dynarmic`（`8 passed; 0 failed`）、`/bin/sh -c "uname -a; echo ok"`（退出码 `0`）、`Am help`（退出码 `0`）、`WkfbPoll`（`POLL TEST OK`，退出码 `0`）、`com.wkernel.demo` AutoTap（`[demo] Taps: 1`、`frame #1`..`#10`）。

## M3.42a wkernel：GPU 透传管道（`libGLES_wkernel.so` → `svc #0x7747` → ANGLE Direct3D 11 + Win32 HWND）

结果：通过 Android 11 真实 `/system/lib64/libEGL.so` + `/system/lib64/libGLESv2.so` 完整走通硬件 GPU 透传渲染，实现无头 1250.0 FPS 与真实 Win32 D3D11 窗口 61.7 FPS 硬件呈像。

1. **客体端 ARM64 厂商 EGL/GLES 驱动生成**（`tools/gen_wkgpu_so.py`）：
   - 从 `native/src/gl_sigs.rs` 读取全部 1014 个 EGL/GLES 符号，生成标准 ARM64 ELF64 共享库 `android-rootfs/vendor/lib64/egl/libGLES_wkernel.so`（70256 字节，含 bionic `linker64` 校验所需的完整 `PT_LOAD`/`PT_DYNAMIC`/`PT_PHDR` 与 7 项节头表 `.hash`/`.dynsym`/`.dynstr`/`.text`/`.dynamic`/`.shstrtab`，`e_shentsize=64`）。
   - 每个导出符号为 12 字节极薄桩函数（`movz w16, #idx; svc #0x7747; ret`）。`android-rootfs/` 已 gitignore，换机后需执行 `python tools/gen_wkgpu_so.py` 重新生成。
2. **内核属性与 ANGLE D3D11 透传引擎**（`native/src/wkernel/gpu.rs`、`props.rs`、`mod.rs`、`process.rs`、`fb.rs`）：
   - `props.rs`：`build_default_prop_area()` 设置 `ro.hardware.egl=wkernel`、`ro.opengles.version=196608`、`hwservicemanager.ready=true`（使 `libEGL.so` 自动加载 `libGLES_wkernel.so` 且不阻塞等待 `hwservicemanager`）；`ro.config.avoid_gfx_accel` 暂保留 `true` 待 M3.42b 切换。
   - `process.rs`：`SharedProc` 增加 `gpu: Mutex<GpuState>`，`run_loop` 截获 `svc #0x7747` 分发给 `gpu::handle_hypercall`。
   - `gpu.rs`：加载 `.deps/angle/{libEGL.dll, libGLESv2.dll}`（D3D11 后端），实现 `eglGetDisplay`/`eglGetPlatformDisplay*`、`eglInitialize`/`eglQueryString`、`eglChooseConfig`/`eglGetConfigAttrib`、`eglCreateContext`、`eglCreateWindowSurface`/`eglCreatePbufferSurface`（支持 `WKERNEL_GPU_WINDOW=1` 绑定 `WkernelGpuWindowClass` 真 Win32 HWND，及 `WKERNEL_GPU_HEADLESS=1` + `WKERNEL_GPU_DUMP` 离屏回读 32bpp BMP）、`eglGetProcAddress`（可执行客体跳板页）、`glGetString*`/`glMapBuffer*` 与通用 AAPCS64 参数转发器；`fb.rs` 将 `write_bmp` 设为 `pub(crate)` 复用。
3. **测试程序与验证（PowerShell，`D:\Developing\apk2win`）**：
   - `tools/wkgpu-demo/WkgpuDemo.java` + `build.ps1` 编译至 `android-rootfs/data/local/tmp/wkgpu-demo.jar`（3649 字节），调用真实 `android.opengl.EGL14` + `GLES20` 编译 GLSL 着色器绘制旋转 RGB 渐变三角形。
   - GPU 识别：`vendor=Google Inc. (VMware)`、`renderer=ANGLE (VMware, VMware SVGA 3D (0x00000405) Direct3D11 vs_5_0 ps_5_0, D3D11-9.17.7.2)`、`version=OpenGL ES 3.0 (ANGLE 2.1.28087 ...)`。
   - 无头模式（`WKERNEL_GPU_HEADLESS=1`）：带每帧 `WKERNEL_GPU_DUMP` 落盘 BMP 跑满 120 帧耗时 `1169 ms`（`102.7 FPS`），截图视觉验证确认深色背景与 RGB 渐变三角形清晰准确；关闭落盘纯跑 120 帧耗时 **`96 ms`（`1250.0 FPS`）**，退出码 `0`。
   - 真 Win32 窗口模式（`WKERNEL_GPU_WINDOW=1`）：`EnumWindows` 检出可见窗口 `cls='WkernelGpuWindowClass'`、`title='wkernel - Android GPU'`，120 帧耗时 `1946 ms`（**`61.7 FPS`**，D3D11 DXGI VSync），退出码 `0`。
   - 全部 5 项回归通过：`cargo test --lib --no-default-features --features dynarmic`（`8 passed; 0 failed`）、`/bin/sh -c "uname -a; echo ok"`（退出码 `0`）、`Am help`（退出码 `0`）、`WkfbPoll`（`POLL TEST OK`，退出码 `0`）、`com.wkernel.demo` AutoTap（`[demo] Taps: 1`、`frame #1`..`#9`）。

## M3.42b wkernel：将 `WkHost` Android UI 接入硬件 GPU 渲染（`HardwareRenderer` + `SkiaOpenGLPipeline` → ANGLE D3D11）

结果：在 M3.42a GPU 透传管道基础上，打通 `SurfaceFlinger` Binder 显示查询与 `IDisplayEventConnection` 桩、`WkHost` 的 `HardwareRenderer` + `RenderNode` + `Surface(new SurfaceTexture(0))` 硬件加速链路及 D3D11 窗口鼠标/关闭输入闭环；无需 `gralloc` HAL 分配器即可直接在真 Win32 D3D11 GPU 窗口与无头离屏模式渲染 `com.wkernel.demo` 与真实第三方 APK `Activity Manager - v5.3.4.apk`。

1. **`SurfaceFlinger` 与 `IDisplayEventConnection` Binder 桩**（`native/src/wkernel/syscall.rs`）：
   - `libhwui.so` 的 `RenderThread` 启动时经由 `libnativedisplay.so` 的 `ADisplay_acquirePhysicalDisplays` 与 `AChoreographer_create` 请求真实 `SurfaceFlinger` Binder 服务。
   - 在 `syscall.rs` 补充 `"SurfaceFlinger"` 事务分发：`code=35`（`GET_PHYSICAL_DISPLAY_IDS`）、`code=7`（`GET_PHYSICAL_DISPLAY_TOKEN`）、`code=3`（`GET_DISPLAY_INFO`）、`code=11`（`GET_DISPLAY_CONFIGS`）、`code=12`（`GET_ACTIVE_CONFIG`）、`code=27`（`GET_COMPOSITION_PREFERENCE`）、`code=4`（`CREATE_DISPLAY_EVENT_CONNECTION` 返回 `"SurfaceFlinger:display_event"` 句柄）。
   - 补充 `"SurfaceFlinger:display_event"` 事务分发：`code=1`（`STEAL_RECEIVE_CHANNEL` 分配非阻塞 `EventFd` 经 `BINDER_TYPE_FD` 返回给 `BitTube::readFromParcel`）、`code=2`（`SET_VSYNC_RATE`）、`code=3/4`（`REQUEST_NEXT_VSYNC`/`REQUEST_LATEST_CONFIG`），使 `RenderThread`、`Choreographer` 与 `EglManager` 在零 `SurfaceFlinger` 进程下完整就绪。
2. **D3D11 GPU 窗口输入/关闭闭环、尺寸与双 config 支持**（`native/src/wkernel/fb.rs`、`gpu.rs`）：
   - `fb.rs` 将 `set_dimensions`、`scale_client_coords`、`set_lbutton_down`、`is_lbutton_down`、`start_autotap_if_needed` 提取为 `pub(crate)` 与 `gpu.rs` 共用。
   - `gpu.rs` 将 `Arc<FbState>` 绑定到 `WkernelGpuWindowClass` 的 `GWLP_USERDATA`，把 `WM_LBUTTONDOWN` / `WM_MOUSEMOVE` / `WM_LBUTTONUP` 与 `WM_CLOSE` 实时写入 `/dev/wkfb` 事件队列；解析 `WKERNEL_GPU_SIZE` 同步目标窗口尺寸；`eglChooseConfig` 在窗口模式下保留 `EGL_WINDOW_BIT | EGL_PBUFFER_BIT` 双位以兼容 `libhwui.so` 的 1x1 哑 pbuffer + 主窗口双 surface；`handle_swap` 在尺寸 `>= 64x64` 时触发 AutoTap 并支持 `WKERNEL_GPU_DUMP`（回退 `WKERNEL_FB_DUMP`）回读 BMP。
3. **`WkHost` 硬件渲染管线与 `run-apk.ps1` 默认启用 GPU**（`tools/wkhost/src/com/wkernel/host/WkHost.java`、`run-apk.ps1`）：
   - `WkHost.java` 新增 `--gpu` / `--software`，保留 `ThreadedRenderer.disable(true)` 避免 `ViewRootImpl` 与宿主冲突，通过反射调用 `HardwareRenderer.disableVsync()`，创建 `SurfaceTexture(0)` → `Surface` 并强引用保活，创建绑定 `RenderNode$AnimationHost` 动态代理（`isAttached=true`、转发 `registerAnimatingRenderNode` / `registerVectorDrawableAnimator` 到 `HardwareRenderer`，支持点击时的 Material `RippleForeground` 硬件动画）的 `RenderNode`；每帧 `try/finally` 保证 `endRecording()` 后调用 `createRenderRequest().setWaitForPresent(true).syncAndDraw()`；初始化失败时自动回退 `/dev/wkfb`。
   - `run-apk.ps1` 默认启用 `--gpu` 并配置 `WKERNEL_GPU_{WINDOW,HEADLESS,SIZE,DUMP}`，提供 `-Software` 切换软光栅，同时修复原地运行已部署 APK 时的 `Copy-Item` 自覆盖报错。
4. **验证结果（PowerShell，`D:\Developing\apk2win`）**：
   - 无头 GPU `com.wkernel.demo` + AutoTap `"270,510,1500"`（带落盘）：`GPU HardwareRenderer initialized (540x960)`、`ANGLE loaded`、`gpu frame #1..#7` 全部 `res=0` 且无任何渲染异常、`[demo] Taps: 1`，截图 PNG 视觉确认 `"Wkernel Demo"`、`"Hello from an APK on wkernel"`、`"TAP ME"` 与橙色 `"Taps: 1"`；关闭落盘纯跑无头 GPU：`gpu frame #1..#6` 均 `res=0`（`record=85..207 ms`、`syncDraw=159..618 ms`、`total=285..817 ms`，当前包含帧同步与 JIT 编译开销，尚未超过 CPU 软光栅直出路径，主要为基线能力打通）。
   - 无头 GPU `Activity Manager - v5.3.4.apk`（60 s 窗口，`example-apk/` 只读未改）：`gpu frame #1..#8` 全部 `res=0`（`#8` 含落盘 `265 ms`：`record=64` / `syncDraw=201`），截图 PNG 视觉确认蓝色 Material Toolbar、搜索/菜单图标、Glide 图标与 `Activity Manager` / `com.activitymanager` 列表项完整渲染。
   - 真 Win32 D3D11 GPU 窗口冒烟：
     - `com.wkernel.demo`：`EnumWindows` 检出可见窗口 `cls=WkernelGpuWindowClass`、`title='wkernel - Android GPU'`（`556x938`），AutoTap 触发 `[demo] Taps: 1`，发送 `WM_CLOSE` 后经 `/dev/wkfb` 事件通知 `System.exit(0)` 干净退出（`VM exiting with result code 0`）。
     - `Activity Manager - v5.3.4.apk`：`EnumWindows` 检出可见窗口 `cls=WkernelGpuWindowClass`、`title='wkernel - Android GPU'`（`556x938`），`gpu frame #1..#6` 全通过，发送 `WM_CLOSE` 干净退出（`VM exiting with result code 0`）。
   - 全部 6 项回归通过：`cargo test --lib --no-default-features --features dynarmic`（`8 passed; 0 failed`）、`/bin/sh -c "uname -a"`（退出码 `0`）、`Am help`（退出码 `0`）、`WkfbPoll`（`POLL TEST OK`，退出码 `0`）、`WkgpuDemo` 无头（`120 frames in 96 ms (1250.0 FPS)`，`GPU DEMO OK`）、`.\run-apk.ps1 -Software` 软光栅回退（`[demo] Taps: 1`，`frame #1..#9`）。

## M3.43 wkernel：真多核（共享地址空间 + 每线程一个 dynarmic 核）

结果：去掉了全局单核 `Gil`。每个客体线程有自己的 `DynarmicCpu`，共享一个 16 GiB 地址空间（`DynarmicSpace`）和一个 `Dynarmic::ExclusiveMonitor(128)`，客体线程真正并行执行。无头 GPU 跑 `com.wkernel.demo`，稳定后每帧从 M3.42b 的 `total=285..817 ms` 降到 4–24 ms。

改动：
- `native/dynarmic/shim.cpp`：拆成引用计数的共享 `Space`（`SRWLOCK mem_lock`、`ExclusiveMonitor`、核登记表）和每线程 `Cpu`。一个核做了 `IC IVAU`、`Unmap`、`Protect`、`WriteHost`，就把要失效的范围排进其它核的 `inv_ranges` 并 `HaltExecution(kHaltInvalidate)`，那个核在 `a2w_dyn_run` 里处理掉。新增 `a2w_dyn_clone_core`、`a2w_dyn_space_*`。
- `native/src/dynarmic_cpu.rs`：`DynarmicSpace`（`Clone + Send + Sync`）、`DynarmicCpu::{clone_core, space_handle}`。新单测 `multicore_exclusive_atomics`：两个核各做 10000 次 `LDAXR/STXR`，结果 20000。
- `native/src/wkernel/process.rs`：删掉 `Gil`、`preempter_slot`、`GuestThread::ctx`。`SharedProc.vm` 改成 `Mutex<VmState>`，`GuestThread.cpu` 是这个线程自己的核。
- `native/src/wkernel/syscall.rs`：所有访问客体内存的地方都改用 `t.cpu` 或 `vm.space`。futex 的 WAIT 和 CMP_REQUEUE 都在持有 `t.proc.futexes` 锁时读 `uaddr` 并比较、入队，避免多核下丢唤醒。`brk`、`mmap`、`munmap`、`mremap`、`mprotect`、`madvise` 只在局部作用域持有 `vm` 锁，调用 `refresh_proc_snapshots()` 之前已经释放。给别的线程发信号时，在 `tctrl` 锁内调用它的 `preempter` 叫醒它。
- `elf.rs`、`mod.rs`、`gpu.rs` 跟着改成新接口。

验证（2026-12-15，`D:\Developing\apk2win`）：
- `.\native\build.ps1 test --lib --no-default-features --features dynarmic`：`9 passed; 0 failed`，包括 `multicore_exclusive_atomics`。
- 无头 GPU `com.wkernel.demo` + AutoTap `"270,510,1500"`，带落盘连跑 3 次、不带落盘跑 1 次，都打出 `[demo] Taps: 1`、`gpu frame #1..#10`，`res=0`。首帧约 540 ms，之后 `#7..#10` 为 4–50 ms。截图确认 "Wkernel Demo"、"TAP ME"、"Taps: 1" 都在。
- `Activity Manager - v5.3.4.apk` 无头 GPU：`gpu frame #1..#10` 都 `res=0`，每帧 23–612 ms，落盘正常。
- 回归：`/bin/sh -c "uname -a; echo ok"` 退出码 0；`Am help` 退出码 0；`WkfbPoll` 打出 `POLL TEST OK`；`WkgpuDemo` 无头 `120 frames in 92 ms (1304.3 FPS)`、`GPU DEMO OK`；`.\run-apk.ps1 -Software` 打出 `Taps: 1`，`frame #1..#10` 每帧 5–141 ms。
- 没测：真窗口 `WkernelGpuWindowClass` + `WM_CLOSE` 退出。

注意：
- 每个客体线程有自己的 JIT 代码缓存，每多一个线程宿主内存多占约 25–30 MiB。跑 Activity Manager 时系统可用内存降到约 600 MB，内存紧的机器上线程多的应用可能不够，下一步可以考虑缩小 `WORKER_CODE_CACHE_BYTES` 或让核按需扩容。
- stderr 每建一个核打一行 `[a2w] core N MiB: commit used -XXXX MiB (avail ...)`，"used" 是负数，计算有问题，只影响这行日志。
- `run-apk.ps1` 结束时退出码 124 是脚本的超时，demo 自己不会退出，不是错误。

## M3.44 wkernel：每个核的内存开销从 24.5 MB 降到 4.5 MB

问题：M3.43 之后每个客体线程有自己的 dynarmic 核，实测每多一个工作核进程私有内存多 24.5 MB。其中 16 MiB 是 dynarmic A64 后端每个核固定一张的快速分派表（`fast_dispatch_table`，0x100000 项 × 16 字节，就算关掉 FastDispatch 也照样分配），8 MiB 是建核时就整块提交的代码缓存（`PRELUDE_COMMIT_SIZE = 16 MiB`，大于缓存本身，所以整块提交）。网易云这类上百线程的应用，光这两项就要 2 GB 以上。

改法：给 dynarmic 打补丁 `native/dynarmic/patches/per-core-memory.patch`：
- A64 快速分派表缩到 0x10000 项（1 MiB，和 A32 后端一样大），mask 改成 `0xFFFF0`。
- `PRELUDE_COMMIT_SIZE` 改成 1 MiB。代码缓存的保留大小不变，只是按需提交，dynarmic 原本就会在每个块编译前 `EnsureMemoryCommitted`。

`native/build.ps1` 编译前把 `native/dynarmic/patches/*.patch` 打到 `A2W_DYNARMIC_SRC` 的检出里（已打过就跳过，打不上就报错），`build.rs` 监视 `dynarmic/patches` 目录，补丁变了会重编 dynarmic。换机器重新 clone dynarmic 后直接跑 `build.ps1` 即可。

另外，`shim.cpp` 每建一个核打的那行内存日志原来算出来是负数、而且每次都打。现在只在设了 `A2W_CORE_LOG=1` 时才打，显示这个核实际提交了多少 KiB。

验证（2026-12-15）：
- 单独建 16 个工作核测进程私有内存：每核 24.5 MB，只缩分派表后 9.5 MB，再改按需提交后 4.5 MB。`A2W_CORE_LOG=1` 显示每核提交约 4.1–4.6 MiB。
- 无头 GPU `com.wkernel.demo`：进程私有内存 1705 MB → 1461 MB（约 25 个宿主线程）；帧时间不变（`gpu frame #8..#10` 为 5–7 ms）。
- 多核压力测试：`com.wkernel.demo` 无头 GPU + AutoTap 连跑 20 次，20/20 都打出 `[demo] Taps: 1` 和 `gpu frame #1..#10`，没有卡住。
- `.\native\build.ps1 test --lib --no-default-features --features dynarmic`：`9 passed; 0 failed`；`Am help` 退出码 0。

剩下的大头（约 1.4 GB）是 ART 自己：boot image、oat 文件和 Java 堆，不是多核造成的。
## M3.45 wkernel：zygote 快照，启动到首帧从 10.1 s 降到 5.4 s

做法和 Android 的 zygote、twoyi 的快速启动同一思路：与应用无关的那段启动只做一次，存成快照，之后每次直接恢复。

1. **保存**（`native/src/wkernel/snapshot.rs`，`prctl(0x57534E50 'WSNP')`）：
   - 设了 `WKERNEL_ZYGOTE_SAVE=<文件>` 时，guest 调这个 prctl，wkernel 先冻结其他所有线程，再把整个进程写盘后退出（退出码 0）。没设时返回 `-EINVAL`，guest 照常运行。
   - 写盘内容：内存只存非零页；memfd/ashmem 的共享映射按对象去重；打开的文件按类型分别序列化（宿主文件记路径、访问模式和偏移；管道、eventfd、timerfd、epoll、binder 的状态都存），共享关系也保留；另外存每个线程的寄存器、信号掩码和 sigaltstack，以及 sigaction、brk 和单调时钟读数。
   - 拒绝保存的情况：进程不止一个，GPU 已初始化，或 `/dev/wkfb` 已打开。
2. **冻结**（`process.rs`、`syscall.rs`）：
   - `SharedProc.freeze` 置位后，其他线程会在系统调用边界停下（`park_frozen`）。被打断的阻塞调用（futex、sigtimedwait、rt_sigsuspend、binder 读，以及走 `make_interrupt_check` 的管道、poll、nanosleep 等）会返回 `-EINTR`。
   - 主循环看到冻结中的 `-EINTR` 时不写 x0，而是把 PC 退回 `svc`，所以恢复后线程会原样重发这个调用。这和 CRIU 的系统调用重启是同一种做法。
3. **恢复**（`wkernel --restore <文件> -- 参数...`）：
   - 在新内核里按原 pid/tid 重建进程，单调时钟从快照时刻接着走（`Kernel::new_with_uptime`）。
   - 发起快照的线程从 prctl 返回 1，并从新增的 `/dev/wkargs`（每行一个参数）读取这次的参数。
   - 其余线程各自起一个宿主线程，重新发出原来的阻塞调用。
4. **WkHost**：
   - 新增 `--zygote [--size WxH] [--density dpi]` 模式：先做 Looper、FakeServices、`ActivityThread.systemMain`、系统 Context 这些通用初始化，再预加载 `/system/etc/preloaded-classes`（12108 个类成功，17 个失败）以及 `ZygoteInit.preloadResources/preloadTextResources`，最后请求快照。
   - 恢复后跳过已做的初始化。如果显示参数和快照不一致，会用 `FakeServices.setDisplay` 改过来并打警告；但 DisplayInfo 可能已被缓存，所以快照按尺寸和 dpi 分文件存。
5. **run-apk.ps1**：
   - 默认使用 `.cache/zygote/zygote-<Size>-<Density>.snap`。快照不存在，或 `.key` 记录的 wkernel.exe、wkhost.jar、bootstubs、framework.jar、preloaded-classes（大小和 mtime）以及 BOOTCLASSPATH 有变化，就先自动建一次（约 10 s）。建快照失败时自动退回冷启动。
   - `-NoSnapshot` 强制冷启动；`-Trace` 也走冷启动。`RUNAPK_DEBUG=1` 打印实际命令行。

实测（Activity Manager APK，headless GPU，计时含 PowerShell 启动）：
- 首帧：冷启动 3 次为 10.21 / 10.20 / 10.01 s；快照恢复连跑 10 次全部画满 10 帧，首帧在 5.37–5.68 s 之间。
- 快照：保存约 0.8–0.9 s，文件 245 MiB（12 个线程、26 个 fd）；恢复约 0.21 s。
- 恢复后的进程工作集 654 MB，冷启动是 1514 MB，因为只有非零页被写回；私有提交量两者都约 1.66 GB。
- 截图与冷启动一致。
- Breezy Weather、DevCheck、LibChecker 在冷启动下就在同一步失败，属于兼容性问题，与快照无关；用快照时只是早失败 3–5 s。
- 回归：单元测试 9 passed；`uname -a` 和 `Am help` 退出码 0；`WkfbPoll`（需 `WKERNEL_FB_AUTOTAP=100,50,1000`）`POLL TEST OK`；`WkgpuDemo` `GPU DEMO OK`。

已知限制和后续：
- 快照不含 dynarmic 已翻译的代码，恢复后框架代码要重新翻译。首帧前那 ~3 s 应用阶段主要就是这部分，翻译缓存落盘是下一步。
- WkHost 的 `-AutoTap` 在 GPU 和软件两种模式下都没有产生 touch 日志，冷启动也一样，属于原有问题。
- 冷启动时出现过一次卡在 ART 启动后、WkHost 无任何输出的情况（40 s 无进展），之后 5 次未复现，原因未查。

## M3.46 wkernel：进程间真正的 binder（内核级驱动），真实 servicemanager 跑通

这是模式二（开机常驻、多个应用共用系统服务）的地基。原先 `/dev/binder` 只是单个进程内的桩，不会把事务转给别的进程。

1. **`native/src/wkernel/binder.rs`（新）**：按 Linux 驱动的模型实现，每个设备节点（binder/hwbinder/vndbinder）一个 `BinderDevice`，由 `Kernel::binder_device` 管理，所有进程共享。
   - 每次 open 得到一个 proc，各自有句柄表、mmap 接收缓冲（首次适配分配，`BC_FREE_BUFFER` 时释放）和线程表。
   - 对象翻译：
     - 本地对象（`BINDER_TYPE_BINDER`）跨进程时变成节点，接收方拿到一个句柄；
     - 句柄回到对象的属主进程时，还原成原来的本地对象（ptr/cookie）；
     - 句柄转给第三个进程时，重新映射成第三方的句柄；
     - `BINDER_TYPE_FD` 会 dup 到目标进程（带 `O_CLOEXEC`）。
   - 事务路由：
     - `BC_TRANSACTION` 进目标 proc 的公共队列；
     - 如果目标进程有某个线程正在等发送方的回复，这次调用就直接交给那个线程，所以回调嵌套能成立；
     - `BC_REPLY` 沿事务栈返回发起的线程；
     - 发往同一节点的 oneway 调用串行执行，前一个的缓冲区释放后才放行下一个。
   - 线程池：`BC_ENTER_LOOPER`/`BC_REGISTER_LOOPER` 登记线程；没有空闲线程且未达上限时，下发 `BR_SPAWN_LOOPER` 请求多开一个。
   - 上下文管理者：支持 `BINDER_SET_CONTEXT_MGR(_EXT)`。
   - 死亡通知：`BC_REQUEST/CLEAR_DEATH_NOTIFICATION` → `BR_DEAD_BINDER` / `BR_CLEAR_DEATH_NOTIFICATION_DONE`；进程退出时（`Kernel::mark_exited`，或 fd 的最后一个引用释放时），等它回复的调用方收到 `BR_DEAD_REPLY`。
   - binder fd 可以 poll，有待处理的工作就报 POLLIN；servicemanager 就是用 Looper 的 epoll 来等事务的。
   - 引用计数从简：节点第一次被别的进程引用时，通过发送方线程给属主发 `BR_INCREFS` + `BR_ACQUIRE`（与 Linux 一样放在发送线程的队列里，赶在 Parcel 回收之前处理），之后永远不发 RELEASE/DECREFS。宁可泄漏，也不提前释放。
2. **兼容单应用模式（`syscall.rs`）**：
   - 没有 servicemanager 时，句柄 0 和它发出去的句柄仍由内核里的桩服务应答（`stub_transaction`：servicemanager 查找、`_CMD`、SurfaceFlinger），这类句柄在句柄表里记为 `Stub(name)`。
   - 删除了原来“池线程空读就返回 EBADF”的特例，改成更接近真机的做法：阻塞读每 20 ms 检查一次，发起调用的那个 fd 如果已被关闭就返回 EBADF（`IPCThreadState::stopProcess()` 就是靠关 fd 让池线程退出，DestroyJavaVM 才不会一直等下去）。
   - 被信号或快照冻结打断时返回 EINTR，返回前先把 `write_consumed` 写回，重发时不会把写缓冲再执行一遍。
3. **快照**：binder 的状态改为序列化 `ProcSnapshot`（mmap、已分配缓冲、桩句柄、线程池/looper 状态）。如果 proc 持有指向其他进程的引用、有正在进行的事务，或者自己就是上下文管理者，就拒绝快照。
4. **宽松 SELinux（`vfs.rs`、`syscall.rs`）**：servicemanager 会 CHECK `selinux_status_open` 和 `getcon`，所以：
   - `statfs("/sys/fs/selinux")` 返回 `SELINUX_MAGIC`；
   - 提供 `/sys/fs/selinux/{status,enforce,deny_unknown}`，enforcing=0，deny_unknown=0；
   - 提供 `/proc/<pid|self|thread-self>/attr/current`（servicemanager 是 `u:r:servicemanager:s0`，其他进程是 `u:r:su:s0`）；
   - 没有 `class/` 目录，所以 `selinux_check_access` 一律放行；
   - 由此产生的 `SELinux` 日志（“Unknown class …”、netlink）不再打印。
5. **测试 `tools/binder-test/BinderTest.java`**（`build.ps1` 生成 `/data/local/tmp/binder-test.jar`）：
   `wkernel --rootfs android-rootfs /system/bin/sh -c "/system/bin/servicemanager & sleep 2; CLASSPATH=/data/local/tmp/binder-test.jar /system/bin/app_process64 /system/bin BinderTest server & sleep 1; CLASSPATH=/data/local/tmp/binder-test.jar /system/bin/app_process64 /system/bin BinderTest client"`

实测：
- 真实 `/system/bin/servicemanager` 启动后，`service list` 输出 `0 manager: [android.os.IServiceManager]`；`service check manager` 为 found，`service check nosuch` 为 not found。
- `BinderTest` 连跑 3 次都是 9/9 通过（`BINDER TEST OK`）：服务注册与查找、接口描述符、echo、服务端在处理调用时反向回调客户端（嵌套事务）、传管道 fd、200 个 oneway 调用全部到达且顺序不乱、第二次查找拿到同一个代理对象、服务端退出后客户端收到死亡通知、之后 `pingBinder` 返回 false。
- 回归：单元测试 9 passed；`uname` 退出码 0；`Am help` 退出码 0；`WkfbPoll` POLL TEST OK；`WkgpuDemo` GPU DEMO OK。WkHost 快照重建后（13 个线程，binder 池线程现在常驻）恢复 4 次，首帧 5.51–5.55 s；冷启动首帧 10.36 s；均无报错。

后续（模式二）：
- 共用的系统服务进程：FakeServices 独立出来，或者跑真的 system_server；
- 从快照派生应用进程；
- Launcher3；
- 多进程整机快照；
- 真正的引用计数和释放。

安全隔离路线（SELinux 现在是宽松模式，以后可以改严格）：
1. 目前保持宽松。SELinux 守的是 guest 内部的边界（应用之间、应用和系统服务之间）；宿主机的安全靠 wkernel 只暴露 rootfs，与 SELinux 无关。
2. **先补 uid 隔离（随模式二一起做）**：现在所有进程都是 uid 0，binder 的 `sender_euid` 固定为 0，所以 servicemanager 的“应用 uid 不能 addService”检查形同虚设，应用之间也能互读数据目录。要做的：每个应用分配 uid（10000+）、binder 报告调用方的真实 uid/pid、文件访问按 uid/mode 检查。
3. **严格模式第一层（用户态查询生效）**，做成开关 `WKERNEL_SELINUX=enforcing`：
   - 用 `system/etc/selinux/plat_sepolicy.cil`（1.6 MB）加 `mapping/*.cil` 编出二进制策略。rootfs 里没有 vendor 策略和 precompiled_sepolicy，需要补一个最小的 vendor 部分；
   - wkernel 解析二进制策略，实现 `/sys/fs/selinux/access`、`context`、`class/<name>/index` 和 `perms/`，enforce=1；
   - 每个进程带真实标签，exec 时按策略做域转换（servicemanager、system_server、untrusted_app 等）。
   这样 servicemanager、system_server 自己发起的权限检查就会按真实策略判断。
4. **严格模式第二层（wkernel 内核侧强制）**：按 `file_contexts` 给文件打标签，在 open、binder、socket 等系统调用里查策略。工作量很大，看需要再定。

## M3.47 wkernel：模式二打通（常驻系统服务进程 + 应用进程，都从 zygote 快照派生）

采用方案 B：假服务变成真正的 AIDL 服务，放进一个常驻的系统服务进程，应用通过 binder 调用。

1. **假服务改为生成的 Stub 子类**（两种模式共用）：
   - `tools/fwclasses/FwClasses.java`：用 gradle 缓存里的 dex2jar，把 rootfs 的 `framework.jar` 转成 class jar（`.cache/fwclasses/framework-classes.jar`），作为编译类路径，这样隐藏的 `IFoo.Stub` 可以被继承。`build-wkhost.ps1` 在 framework.jar 变化时自动重转。
   - `tools/wkhost/gen/GenStubs.java`：用 ASM 读接口方法，为 26 个服务加 `IWindowSession`、`IContentProvider`（基类 `ContentProviderNative`）生成 `com.wkernel.host.gen.S_*`，每个方法都转给 `FakeServices.call(...)`。
   - 去掉了 `java.lang.reflect.Proxy`：服务对象现在是真正的 `Binder`，有真正的 `onTransact`。应用拿到的是 `Stub`/`BinderProxy`，不再有 `$Proxy` 特征。
   - wkhost 编译时 framework 类排在 `android.jar` 前面（与运行时的 API 30 一致）。
2. **WkHost 新增两种参数**：
   - `--system`：系统服务进程。以 uid 1000 运行，把 26 个服务和一个控制服务 `wkhost` 注册到真 servicemanager，然后进入 `Looper.loop()`。
   - `--remote`：应用进程。
     - 先初始化 `AppOpsManager`（它的静态初始化会去取 package 服务），再清掉 `ServiceManager.sCache` 和框架里缓存的服务单例（`ActivityThread.sPackageManager/sPermissionManager`、`WindowManagerGlobal`、`IActivityManagerSingleton`、`IActivityTaskManagerSingleton`）；
     - 等系统进程发布 `wkhost`；
     - `registerPackage`/`setConfig` 通过 `wkhost` 发给系统进程。系统进程为每个包分配 uid（10000 起），应用随即 `setgid`/`setuid` 切换过去。
   - 窗口在 `addToDisplayAsUser` 时拿到真正的 InputChannel 对（服务端那一头留在系统进程，暂未使用）。
3. **内核**：
   - `socketpair(AF_UNIX)`：支持 STREAM、DGRAM、SEQPACKET，以及 read/write、`sendto/recvfrom/sendmsg/recvmsg`（暂不传 SCM_RIGHTS）、poll、非阻塞、`getsockopt(SO_TYPE…)`。这种 fd 拒绝快照。
   - 有真 servicemanager 时，内核仍直接应答 `getService/checkService("SurfaceFlinger")`（`KERNEL_SERVICES`）。
   - **pid 命名空间**（`process.rs` 的 `PidNs`）：从快照恢复的进程继续看到快照里的 pid/tid（bionic 和 ART 都缓存了这些 id），内核内部用全局 id。
     - 翻译的范围：getpid/getppid/gettid/set_tid_address/clone/wait4 的返回值；kill/tkill/tgkill/wait4/prlimit/sched_*/setpriority/ioprio/pgid 系列的参数；`/proc/<pid>` 路径；CLONE_*_SETTID 写入的值。
     - 命名空间外的 id 读出来是 0。binder 的 `sender_pid` 暂时报全局 pid。
   - **`--zygote <snap>` 与 `execve("/dev/wkzygote", argv)`**：调用进程原地变成快照里的进程，类似 exec，全局 pid 不变。快照里的其他线程用新的全局 tid 启动，binder 线程状态按 tid 映射迁移过去。`argv[1..]` 按 pid 存放，由 `/dev/wkargs` 读出。有 `--zygote` 时，内核时钟从快照时刻开始走，单调时钟不会倒退。
   - **uid/gid**：每个进程一份（real/effective/saved）。实现了 `get*id`、`setuid/setgid/setreuid/setregid/setresuid/setresgid/getresuid/getresgid`，fork 时继承。binder 的 `sender_euid` 报调用方的真实 euid。
4. **`run-apk.ps1 -Resident`**：组合成 `sh -c "servicemanager & /dev/wkzygote --system … & /dev/wkzygote <apk> --remote …"`；加 `-NoSnapshot` 时改用 app_process 冷启动。

实测（Activity Manager）：
- 模式二从快照启动：两个 ART 进程各用约 0.27 s 恢复，系统服务在 0.97 s 发布完，应用首帧 6.3–7.0 s（无头模式）。
- 截图正确：列表里的应用来自系统进程的 `getInstalledPackages`。
- 系统进程看到的调用方 uid 是 10000；唯一一条 uid 0 的调用发生在 setuid 之前。
- 模式二冷启动首帧 11.6 s。
- 回归：
  - 模式一快照恢复首帧 5.35–5.51 s，与改动前持平；
  - BinderTest OK；单元测试 9 passed；uname、id、ps 正常。

已知问题和后续：
- 模式二的输入仍是 WkHost 自己直接注入，没有经过 InputChannel。
- 模式二目前只跑一个应用，还没做：从系统进程拉起其他应用进程、Launcher3、任务切换。
- binder `sender_pid` 还没按命名空间翻译。
- 文件权限还不按 uid 检查。

## M3.48 wkernel：模式二开机进桌面，从桌面拉起应用进程；客体内存按需提交

1. **桌面 `tools/wklauncher`（`com.wkernel.launcher`）**：
   - 自己写的极简桌面，只有一个 Activity，带 `MAIN` 和 `HOME`。用 `queryIntentActivities(MAIN/LAUNCHER)` 列出应用，显示成 4 列网格，点击就 `startActivity`。之所以不用 Launcher3：rootfs 里没有任何系统应用，Launcher3 需要另外下载或从 AOSP 编译。
   - 测试钩子：如果存在 `/data/local/tmp/wklauncher.autostart` 且内容是一个包名，桌面起来 1.5 s 后自动点这个应用（无头运行时没法点）。
   - `build-wkhost.ps1` 把小应用的构建抽成了 `Build-SmallApk`，demo 和 launcher 共用。
2. **系统服务进程**：
   - **包注册表**：启动时扫描 `/data/app/*/base.apk`，5 个应用约 0.6 s。用 `WkHost.parseApk` 解析；`findActivity` 用 `PackageParser` 读 intent filter，找出 LAUNCHER/HOME Activity；每个包分配一个 uid。
   - 假的 PackageManager 改为按包名查注册表：`getPackageInfo/ApplicationInfo/ActivityInfo/ServiceInfo/ProviderInfo`、`getInstalledPackages/Applications`、`getPackageUid/PackagesForUid`、`resolveContentProvider`，以及 `queryIntentActivities`（支持显式组件、LAUNCHER、HOME）。只有一个包时，行为与原来相同。
   - **`startActivity*`**（只在系统服务进程里生效）：解析出目标包和 Activity。如果该包没在运行，就用 `ProcessBuilder("/dev/wkzygote", apk, "--remote", "--activity", cls, …).inheritIO()` 拉起一个新进程，并起一个线程等它退出；如果已在运行，只返回 `START_TASK_TO_FRONT`（还没做切到前台）。
   - `--home`：发布服务后启动 HOME 应用；`--gpu`/`--software` 会传给子进程。
   - 应用模式下，没指定 `--activity` 时，改为按 manifest 里真正的 LAUNCHER Activity 启动，不再用 `MainActivity` 猜。
3. **内核**：
   - **`clone(CLONE_VM)` 不带 `CLONE_THREAD`**（vfork / ProcessBuilder 用的就是这种）：子进程借用父进程的地址空间直到 exec，不再复制整个地址空间。原先从系统服务进程 fork 会复制几百 MB，直接撞到 commit 上限。
   - `execve("/dev/wkzygote")` 成功后，凭据重置为 root，由新进程自己 setuid 到应用 uid（与 zygote 相同）。系统服务进程本身是 uid 1000，不能直接把子进程设成应用 uid。
4. **客体内存按需提交（`dynarmic/shim.cpp`）**：
   - `Map` 只把页面标为 `mapped = 3`（已映射，尚未提交）。一个首先被调用的向量化异常处理器 `LazyCommitHandler` 在第一次访问时提交；每次异常提交对齐的 64 KiB 块（相邻、保护属性相同的懒页），按该页的客体保护属性提交。如果是真正的越权访问，第二次异常会交给 dynarmic 或客体处理。
   - 宿主侧绕过保护的读写（ReadHost/WriteHost 的 unprotect 分支、MemoryReadCode）会先调用 `CommitPage`。
   - 每个 space 的页表元数据（约 80 MB）改为只保留地址、按 64 KiB 提交。
   - `DynarmicSpace::is_committed`：fork 复制和快照保存都跳过没碰过的页（读它们会导致提交）。
   - 原因：ART 会映射很大的区域（例如 768 MB 堆），以前按 VMA 大小全部提交，3 个 ART 进程就超出了这台 8 GB 机器的 commit 上限。
5. **`run-apk.ps1 -Resident` 不带 `-Apk`**：开机进桌面，相当于 `servicemanager & /dev/wkzygote --system … --home`。

实测（无头模式，快照已缓存）：
- 开机到桌面首帧 5.97 s，桌面列出 4 个应用（DevCheck 的 APK `getPackageArchiveInfo` 失败，被跳过，这是已有的兼容问题）。
- 从桌面点 Activity Manager：系统服务进程 0.3 s 拉起新进程（uid 10001），点击后 5.7 s 出首帧。
- 内存：系统服务进程、桌面、Activity Manager、servicemanager 同时运行时，wkernel commit 1.87 GB，工作集 1.73 GB，每个 ART 进程约 560 MB。
- 回归：
  - 模式一快照恢复首帧 5.36–5.37 s（偶尔 5.73 s），冷启动 10.41 s，都与之前持平；
  - BinderTest OK；单元测试 9 passed。

后续：
- 快照内存目前每个进程各复制一份（245 MB）。如果改成多进程共享、写时复制，每个应用可以省下大约 200 MB 以上，这是模式二下一步最大的内存收益。
- 每个应用一个窗口，还没有合成到一个屏幕、没有任务切换和返回桌面、没有“已运行则切到前台”。
- 输入仍由各进程自己注入，没走 InputChannel。

## M3.49 wkernel：补上 AOSP 系统组件（Launcher3、设置、相册等）

1. **来源**：Google 官方的 Android 11 arm64 AOSP 模拟器镜像 `arm64-v8a-30_r02.zip`（dl.google.com/android/repository/sys-img/android/，548,363,615 字节，SHA-1 `e96298145a5e0bfd6da4816f51b06c520d8dba72`），构建号 `RSR1.210722.013.A4`。镜像里的 `framework.jar` 与现有 rootfs 的 SHA-1 完全一致（`9ae87c5f…`），确认是同一构建，系统应用自带的 odex/vdex 可以直接用。下载在 `D:\DevTools\dl\sysimg30`；单连接只有约 0.2 MB/s，改用 8 段并行 range 下载（`pget.sh`）后约 3 MB/s。
2. **`tools/extract-android-apps.py`**：
   - 这个镜像的 `system.img` 是 GPT 磁盘（vbmeta + super），super 里有 system、system_ext、product、vendor 四个逻辑分区。脚本解析 liblp 元数据，找到各分区的偏移。原来的 `extract-android-rootfs.py` 只读了第一个 ext4，也就是 system。
   - 按分区提取 `WANT` 列表：
     - system：SettingsProvider、DocumentsUI、PackageInstaller、ExternalStorageProvider、MediaProviderLegacy，以及 MediaProvider APEX（解出到 `/apex/com.android.mediaprovider`）；
     - system_ext：Launcher3QuickStep、Settings、StorageManager、etc、framework；
     - product：Gallery2、DeskClock、Calendar、SettingsIntelligence、etc、lib64。
   - 补上 `/system/product → /product`、`/system/system_ext → /system_ext` 两个符号链接，新符号链接并入 `.wkernel-symlinks.tsv`。
   - `--list` 只列出目录和大小，并比对 framework.jar。
   - rootfs 增加约 110 MB。WebView（128 MB）暂未提取。
3. **系统服务进程**：
   - 扫描 `/system/{priv-app,app}`、`/system/product/…`、`/system/system_ext/…`（`<dir>/<dir>.apk`）以及 `/data/app`，共 17 个应用。系统应用加 `FLAG_SYSTEM`，priv-app 再加 `PRIVATE_FLAG_PRIVILEGED`，`nativeLibraryDir` 指向应用目录下的 `lib/arm64`。
   - 假服务从 26 个扩到 61 个：content、wallpaper、launcherapps、shortcut、appwidget、usagestats、role、device_policy、alarm、jobscheduler、network_management、bluetooth_manager、account、netstats、netpolicy、telephony.registry、phone、isub、storagestats 等。
   - `install()` 和 `build-wkhost.ps1` 的 Stub 生成都改为从 `SERVICES` 表读取，只需维护一处。
   - `ILauncherApps`：`getLauncherActivities`、`resolveActivity`、`getApplicationInfo`、`isPackageEnabled`、`startActivityAsUser`（从系统服务进程拉起应用）。
   - `IUserManager`：只有用户 0（owner，PRIMARY|ADMIN|FULL），没有其他 profile。
   - 模式二下真 servicemanager 对未知服务返回 null（模式一由内核桩返回一个总是失败的句柄），所以设置会对 `network_management` 等服务直接空指针，这类服务必须真的注册。
4. **BOOTCLASSPATH** 加入 `/apex/com.android.mediaprovider/javalib/framework-mediaprovider.jar`（`MediaStore` 在里面，相册需要）。
5. **内核**：每个缺失的 binder 服务名只打印一次 `[wkernel] pid N: no binder service "X"`，方便定位还要补什么。
6. **`run-apk.ps1 -HomePackage`**：模式二的桌面包名，默认还是 `com.wkernel.launcher`；`WkHost --system --home=<pkg>` 用于指定 HOME 包。

现状：
- **设置**：模式一和模式二都能显示主页面（从桌面拉起，独立进程，uid 10010）。存储一栏显示“NaN% used”，因为存储服务是假的。
- **相册**：能打开到“Albums”页，但是空的。查询发给了假的 ContentProvider；要显示照片，需要真的 MediaProvider 作为内容提供者进程运行。
- **日历、时钟、文件**：出现在桌面上，还没逐个测。
- **Launcher3**：起不来。它用 `Bitmap.createBitmap(Picture)` 生成 `Config.HARDWARE` 位图（图标阴影、角标），需要 gralloc / `AHardwareBuffer` 分配图形缓冲区，我们没有，拿到 null 后崩在 `DotRenderer`。其他用硬件位图的应用（例如 Glide）也会碰到这个问题。
- 回归：模式一 Activity Manager 首帧 5.33 s。

下一步（硬件位图）：需要能分配 `AHardwareBuffer`（gralloc 的 allocator 和 mapper），EGL 侧还要支持 `EGL_NATIVE_BUFFER_ANDROID` 导入。EGL 已经经由 `svc #0x7747` 进入 wkernel 的 Rust 实现，导入可以在内核里做；难点在分配端。

## M3.50 wkernel：硬件 Bitmap（gralloc 模拟 + 非屏幕窗口的 EGL）

**问题**：没有 gralloc HAL（allocator/mapper），`Bitmap.createBitmap(Picture)`、`Bitmap.copy(HARDWARE)`、AImageReader、AHardwareBuffer 都拿不到图形缓冲区。另外内核的 EGL 驱动把所有窗口表面都画到屏幕上，从不对 guest 的 `ANativeWindow` 做 dequeue/queue。Launcher3 因此崩在 `DotRenderer`（硬件 Bitmap 为 null）。

**`native/guest/wkgfx.c` → `/system/lib64/libwkgfx.so`**：
- 第一个 guest 端 C 库，用 NDK 编译：`tools/build-wkgfx.ps1`，由 `build-wkhost.ps1` 一起调用。
- `run-apk.ps1` 用 `LD_PRELOAD` 注入每个 Android 进程（包括 zygote 快照）。快照 key 包含这个 .so。
- 只依赖 libc/libdl，EGL/GL 用 dlsym 找。

1. **gralloc**：
   - 用同名导出符号接管 libui 的 `GraphicBufferAllocator`（构造、`allocate`、`allocateHelper`、`free`）和 `GraphicBufferMapper`（构造、`preloadHal`、`importBuffer`、`freeBuffer`、`getTransportSize`、`isSupported`、`lock*`、`unlock*`）。
   - libui 内部也经 PLT 调用这些函数，所以预加载库优先生效。
   - 缓冲区是 memfd。native_handle 带 1 个 fd 加 11 个 int（魔数 `WGKB`、宽、高、stride、格式、层数、usage、大小、全局 id = pid<<32|序号），过 binder、fork 都能用。
   - 支持 RGBA/RGBX/BGRA/565/888/FP16/1010102/BLOB/Y8/Y16/YV12/NV21/YCbCr_420_888（含 lockYCbCr）。
2. **非屏幕窗口的 EGL**：
   - 接管 `eglCreateWindowSurface`、`eglDestroySurface`、`eglSwapBuffers`、`eglSwapBuffersWithDamageKHR`。
   - 判定屏幕窗口：WkHost 在 `HardwareRenderer.setSurface` 之前用 `Os.setenv("WKGFX_PRESENT", Surface.mNativeObject)` 标出屏幕窗口。注意 `mNativeObject` 是 `android::Surface*`，它的 `ANativeWindow` 基类在 +16 字节处（前面是 RefBase 的 vptr 和 mRefs）。
   - 其他窗口先 `NATIVE_WINDOW_API_CONNECT`：
     - 连上的：设格式 RGBA_8888，改用一个 pbuffer 作渲染目标。pbuffer 带私有属性 `0x7747`，内核看到它就不会把这个 pbuffer 当 HWND。swap 时从窗口 dequeue 一块缓冲，`glReadPixels`（上下翻转）写进去，再 queue。
     - 连不上的（例如没有真合成器的 SurfaceView）：照旧画到屏幕。
3. **`EGL_NATIVE_BUFFER_ANDROID` 图像**：
   - 用缓冲区内存建一张 GL_TEXTURE_2D，再 `eglCreateImageKHR(EGL_GL_TEXTURE_2D_KHR)`，随后删掉纹理名（图像保有存储）。
   - 每块缓冲只建一个 EGLImage，程序调 `eglDestroyImageKHR` 时只减引用，缓冲释放时才真正销毁。这样 HWUI 上传线程（独立 context）`glTexSubImage2D` 写入的内容，渲染线程再建图像时看到的是同一块存储。
   - 调用线程没有当前 context 时（HWUI 的上传线程正是这样，真驱动不需要 context），借用 wkgfx 的私有 context + 1×1 pbuffer。
   - CPU 写锁之后标脏，下次建图像时重新上传；离屏 swap 写完后直接刷新已有图像。

**内核**：
- GL 指针参数改用 `Cpu::host_addr`（shim `a2w_dyn_host_addr`）。memfd/ashmem 的共享映射（`MapExternal`）不在 `host_base + addr`，原先按 `base + addr` 传给 ANGLE，在 `glTexImage2D` 里访问违例。
- ANGLE 在无表面 context 里拒绝 fence sync（`EGL_BAD_MATCH`），HWUI 会因此丢弃上传结果。现在 `eglCreateSyncKHR`/`eglCreateSync` 失败时改为 `glFinish`，返回一个已触发的假 sync（`FAKE_SYNC`）；对它的 wait、destroy、getAttrib 都直接成功。
- `sensorservice` 加入 `KERNEL_SERVICES`。native SensorManager 对缺失的服务每秒重试，共 60 秒；模式二里真 servicemanager 查不到它，Launcher3 会卡一分钟。

**WkHost / 假服务**：
- 补上 `ActivityThread.sMainThreadHandler`（真 `main()` 会设）。SharedPreferences 从后台线程回调监听器时要用它，Launcher3 建数据库时崩在这里。
- 新增 `app_prediction` 服务（共 62 个）。
- `build-wkhost.ps1` 的 Stub 正则允许服务名带点（`telephony.registry` 之前没生成）。

**结果**：
- demoapp 新增两张硬件 Bitmap 自测：左边 `copy(HARDWARE)`（蓝底黄圆），右边 `createBitmap(Picture)`（绿底白叉）。两张都正确显示，方向和颜色无误。
- Launcher3（QuickstepLauncher）：
  - 模式一首帧 7.8 s。
  - 模式二 `-Resident -HomePackage com.android.launcher3` 首帧约 11.8 s（Launcher3 进程启动后约 8.7 s）。
  - 显示搜索框和底部渐变，桌面是空的：AOSP 默认布局里的拨号、短信、浏览器等应用都不存在，属正常。应用列表已通过 `getLauncherActivities` 拿到，在上滑打开的 All Apps 里，要有输入才能验证。
- 回归：
  - 模式一 Activity Manager 首帧 5.46–5.49 s（之前 5.33–5.37 s，多出的是预加载开销）。
  - 设置首帧 6.8 s。
  - 模式二默认桌面首帧 7.3 s。
  - BinderTest OK，单元测试 9 个通过。
- 调试：`WKGFX_DEBUG=1 run-apk ...` 时，wkgfx 会打印每个离屏窗口。

**后续**：
- 离屏 swap 现在走 CPU（`glReadPixels` + 上传），可以改成 GPU 直接拷到缓冲区的 EGLImage。
- 上传线程写入的硬件 Bitmap 只存在于 GPU 图像里，跨进程传递（parcel）的话，对方看到的是空内存。
- TextureView/SurfaceTexture 消费端（`GL_TEXTURE_EXTERNAL_OES`）还没测。
- 壁纸（Launcher3 背后现在是 WkHost 画的白底）。

## M3.51 wkernel：输入（Launcher3 可上滑、点开应用、BACK 返回）

**输入路由（`fb.rs`）**：
- 事件队列里每条记录带目标进程：`(owner pid, record)`，0 表示谁先读到算谁的。
- GPU 窗口（HWND）记录归属进程（`set_window_owner`），窗口来的鼠标和按键事件只给该进程（`push_window_event`）。
- 没有窗口来源的事件（无头运行、脚本输入、wkfb 软件窗口）给"前台"进程。前台是一个栈：
  - 进程在内核里创建屏幕窗口表面（`eglCreateWindowSurface` 主路径）时入栈到顶。
  - 进程退出时（`Kernel::mark_exited` → `process_exited`）出栈，并给露出来的下一个进程发 `EVT_RESUME`(6)，WkHost 收到后重绘。
- 读者身份：`syscall::handle` 入口把当前进程 pid 记进线程局部变量（`fb::set_current_process`）；`read`/`poll` 只看属于自己的记录。
- 无头 dump 和脚本输入只针对前台进程的帧，所以模式二的截图就是"屏幕上"那个应用。
- Win32 窗口按键：Esc/Backspace → BACK(4)，Home → HOME(3)，以 `EVT_KEY_DOWN/UP` 带 Android keycode 送出。
- `WKERNEL_FB_AUTOTAP`（`run-apk -AutoTap`）扩展为脚本，用 `;` 分隔：
  - `x,y,delay`：点击；
  - `x1,y1,x2,y2,duration,delay`：滑动，每 16 ms 一个 MOVE；
  - `key,<keycode>,delay`：按键。

**WkHost**：
- 按键事件 → `activity.dispatchKeyEvent`；按键抬起后（以及 300 ms 后再查一次）如果 Activity 已 finishing，就 `System.exit(0)`，相当于最后一个 Activity 结束、应用退出。
- 每帧调用 `ViewTreeObserver.dispatchOnDraw()`。真的 ViewRootImpl 会做这一步，WkHost 自己画 decor 时漏了。Launcher3 的 All Apps 列表要等"下一次 draw"（`DEFER_UPDATES_NEXT_DRAW`）才放出来，之前一直是 0 项。
- 假服务：
  - `IActivityTaskManager.finishActivity` 返回 true：`Activity.finish()` 只有在它返回 true 时才置 `mFinished`。
  - `onBackPressedOnTaskRoot` 回调 `requestFinish`：Android 11 根 Activity 按 BACK 时交给系统决定，这里的决定是让它结束。
- 调试开关：
  - `/data/local/tmp/wkhost.stacks`：文件内容为秒数 N，N 秒后打印所有 Java 线程栈和当前 View 树（含 RecyclerView 条目数）；用文件是因为快照子进程沿用快照里的环境变量。
  - `/data/local/tmp/wkhost.npetest`：每个 WkHost 进程启动时测一次 ART 隐式空指针检查。
  - `WkHost --npe-test`：单独跑这个测试。

**内核修复**：
- **`process_vm_readv/writev` 的 pid 按 PID 命名空间翻译**（加入 `handle_in_ns`）。这是个严重隐患：
  - ART 的 SIGSEGV 处理程序（隐式空指针检查，即编译代码里的 NPE）用 `process_vm_readv(getpid())` 安全地读自己的内存，getpid() 是命名空间里的 pid（100）。
  - 内核原先按全局 pid 解析，读到了别的进程（servicemanager），ART 于是认定"不是生成代码"，交给 bionic 崩溃处理（打印 Fatal signal 11 后卡死或 exit 1）。
  - 模式一里全局 pid 碰巧也是 100，所以一直没暴露。模式二里任何一次编译代码中的 NPE 都会让进程崩溃，设置被 Launcher3 拉起后就死在这里。
- **GL 串行化**：
  - 所有 guest 进程和线程共用一个 ANGLE 显示（一个 D3D11 设备和 immediate context），不能多线程同时用。`handle_hypercall` 加全局锁。
  - ANGLE D3D11 的状态缓存只在 `eglMakeCurrent` 时同步，所以换了线程（宿主线程标识）时，先把本线程的 context 解绑再重新绑定。
  - 之前只有 RenderThread 用 GL，所以没暴露；现在 HWUI 上传线程和 wkgfx 私有 context 会并发，Launcher3 大量图标上传时会在 `glDrawArrays` 里崩溃。
- 调试：
  - `APK2WIN_GL_TRACE=1` 单独即可打印 GL 调用，不再需要 `--trace`。
  - `WKERNEL_FAULTS=1` 打印每个 guest 内存错误：回溯、SIGSEGV 处理程序、altstack，以及之后 60 个 syscall 和 sigreturn 去向。
  - 同一位置连续出错，或出错后以非零码退出时，会自动打印出错位置（`LAST_FAULT`）。

**结果**（模式二，`-Resident -HomePackage com.android.launcher3`，全程脚本输入、无头截图）：
- 上滑 → All Apps 显示 9 个应用和图标（图标是硬件 Bitmap）。
- 点"设置" → `LauncherApps.startActivityAsUser` → 系统进程拉起设置进程（uid 10010），截图切到设置。
- BACK → 设置 finish 并以 0 退出 → Launcher3 收到 RESUME 重绘，回到 All Apps。
- 模式一：demo 点击计数 1、2 正常；Launcher3 上滑能打开 All Apps（列表为空，模式一只注册它自己）。
- 回归：
  - 模式一 Activity Manager 首帧 5.53–5.59 s（上一版 5.46–5.49 s，多出来的是 GL 锁开销）。
  - 模式二默认桌面首帧 7.3 s。
  - 单元测试 9 个通过，BinderTest OK。

**还不支持**：
- 应用内打开第二个 Activity（例如设置里点"显示"会请求 SubSettings）：系统进程回答"already running"，WkHost 一个进程只承载一个 Activity，需要进程内的 Activity 栈。
- HOME 键回桌面（应用放到后台）。
- 多点触控、滚轮、文字输入（IME）。

## M3.52 wkernel：应用内多 Activity

**做法**：每个应用进程在 WkHost 里有一个 Activity 栈（一个任务，标准启动模式）。
- `WkInstrumentation`（新文件）替换 ActivityThread 的 Instrumentation，字段从原对象复制。所有 startActivity 都经过它的三个 `execStartActivity` 重载：Activity 发起、Fragment（带 who 字符串）发起、AsUser 发起。
- 目标是本包的 Activity 时（显式组件，或隐式 intent 经 PackageManager 解析到本包；activity-alias 用 `targetActivity`）留在本进程：把 intent 复制一份，post 到主线程执行 `WkHost.startOwnActivity`。其他包的照旧交给（假的）ActivityManager，模式二里由系统进程启动成新进程。
- `startOwnActivity` 按 Android 的顺序：
  1. 旧栈顶 `performPause`；
  2. 新 Activity 走创建流程 `createActivity`，即原 main 里的 5a–6a 抽出来的部分，包括 makeVisible 和 preDraw/globalLayout 监听；
  3. 旧栈顶 `performStop`；
  4. 入栈，渲染和输入改指新栈顶。
  启动失败时恢复旧栈顶；若是 ForResult，回 `RESULT_CANCELED`。
- 渲染循环每帧检查栈顶 `isFinishing()`，是的话 `finishTop`：
  1. pause/stop/destroy，并 `removeViewImmediate` 它的 decor；
  2. 若是 ForResult，把 `mResultCode/mResultData` 用 `dispatchActivityResult(who, requestCode, ...)` 交给下面那个；
  3. 下面那个 `performRestart` + `performResume`，重新布局重绘；
  4. 栈空则 `System.exit(0)`（模式二里回到桌面，见 M3.51）。
  原来按键后 `exitIfFinished` 的做法去掉了；工具栏 ←（up 导航）同样走 finish 这条路。
- 渲染循环、输入线程、栈打印都改为取栈顶 Activity 和 decor，不再固定是启动时那一个。

**假服务**：
- `registerReceiver*`：过滤条件含 `ACTION_BATTERY_CHANGED` 时返回一个 sticky 电池 intent（满电、AC 充电）。之前返回 null，设置的"电池"页 `getBatteryLevel` NPE。
- `IBatteryStats.getStatisticsStream`：返回一个空 `BatteryStatsImpl` 序列化后的 `ParcelFileDescriptor.fromData`。之前返回 null，BatteryStatsHelper 退回到无计时器的 `new BatteryStatsImpl()`，后台加载 NPE，导致整个进程退出。

**结果**（模式二，`-Resident -HomePackage com.android.launcher3`，全程脚本输入、无头截图）：
- Launcher3 上滑 → 点"设置" → 点"电池"（SubSettings，显示 100% Full）→ 点"省电模式"（第三层 SubSettings）→ 工具栏 ← 回电池页 → BACK 回设置首页 → BACK 设置退出 → 回到 Launcher3 All Apps。
- 模式一里设置同样能进出子页面。
- 回归：
  - demo 点击 1、2；
  - Activity Manager 首帧 5.41–5.50 s；
  - 模式二默认桌面首帧 7.2 s。

**还没做 / 没验证**：
- `startActivityForResult` 的结果回传代码已写，但还没有应用实测过。
- 启动模式：singleTop/singleTask、`FLAG_ACTIVITY_CLEAR_TOP/NEW_TASK` 都按标准模式处理。
- 没有切换动画；透明或对话框主题的 Activity 只画栈顶，下面那个不画。
- `startActivities`（多个 intent）没有拦截。
- 不保存或恢复状态：不调用 `onSaveInstanceState`，旧 Activity 也不会被回收。

（以上几项在 M3.53 里补上了，见下节。）

## M3.53 wkernel：Activity 栈补全（结果回传、启动模式、对话框/透明叠层、状态保存与 recreate）

**生命周期统一成一个"可见性"过程**（`WkHost.applyLifecycle`，类似 AMS 的 ensureActivitiesVisible）：
- 从栈顶往下数，遇到第一个不透明的为止，这一段是"可见"的；更下面的都 `performStop`。
- 可见但不是栈顶的：已停止的先 `performRestart`，再保持暂停；栈顶先交付挂起的结果，再 `performResume`。
- 每个 `ActivityRecord` 记 `stopped`、`translucent`、`floating`、`noHistory`、`saved`（上次停止时保存的状态）、`pendingResults`，以及 `info/intent/token`。
- 停止时（非 finishing）调 `callActivityOnSaveInstanceState`，和 Android P+ 一样在 onStop 之后。
- 栈空时 `System.exit(0)`。

**结束**：渲染循环每帧扫整个栈（不只栈顶）里 `isFinishing()` 的记录，逐个 `removeRecord`（stop → destroy → removeViewImmediate），然后跑一次 `applyLifecycle`。
- 这样 "`startActivity(B); finish();`"（启动页常见）里的 A 也会被回收。
- 如果栈里只剩一个，而且还有已 post 未执行的本进程启动（`sPendingStarts`），就先不回收，免得进程提前退出。
- 结果：被移除的记录若有 `resultTo`，把 `mResultCode/mResultData` 挂到 `resultTo` 的 `pendingResults`，在它下次恢复前用 `dispatchActivityResult` 交付。
  - 修了一个 bug：`mResultCode` 以前用 `getHiddenInt` 读，只查子类字段，读不到就当 `RESULT_CANCELED`；现在直接读 `Activity.mResultCode`。

**启动模式和 flag**（`startOwnActivity`）：
- `NEW_TASK|CLEAR_TASK`：清空栈后新建。
- `singleTask/singleInstance`，或 `CLEAR_TOP`，且栈里已有同类：移除它上面的。
  - 若是 singleTask 或 singleTop，交 `onNewIntent`；否则（标准模式 + CLEAR_TOP）连它也销毁，新建一个。
- `REORDER_TO_FRONT`：已有实例移到栈顶并交 `onNewIntent`。
- `singleTop`（launchMode 或 `FLAG_ACTIVITY_SINGLE_TOP`）且栈顶就是它：`onNewIntent`，先暂停再恢复。
- 复用已有实例时，若请求的是 ForResult，回 `RESULT_CANCELED`。
- `FORWARD_RESULT`：新页面接过调用者的 `resultTo/requestCode`。
- `noHistory`（manifest 或 intent flag）：被不透明页面盖住时直接 finish 并移除。
- `WkInstrumentation` 也拦截 `execStartActivities` / `execStartActivitiesAsUser`：全部 intent 都是本包时按顺序逐个启动。

**对话框和透明 Activity**：
- 创建时读主题的 `windowIsFloating` 和 `windowIsTranslucent`（以及 `Window.isFloating()`），这类页面下面那个保持暂停，不停止，并且照样绘制。
- 渲染循环从第一个可见记录画到栈顶，`drawRecord`：有 `FLAG_DIM_BEHIND` 先画 `dimAmount` 的黑色遮罩，再平移到窗口位置画 decor。
- 浮动窗口（对话框）的尺寸：
  - 按 `lp.width/height` 测量（WRAP_CONTENT 先试 `config_prefDialogWidth`，同 `ViewRootImpl.measureHierarchy`）。
  - 位置用 `Gravity.apply(lp.gravity, ...)`（gravity 0 即居中）。
  - ViewRootImpl 有时已经自己布局过，所以位置每帧按当前尺寸重新计算。
- 触摸事件先 `offsetLocation(-x, -y)` 再交给栈顶 Activity。点到对话框外面时坐标出界，Activity 自己判断 `closeOnTouchOutside` 并 finish，和真机一致。

**recreate / 重建**：
- `Activity.recreate()` 在 Android 11 会给 ActivityThread 的 H 发 `RELAUNCH_ACTIVITY`(160)。本进程的 Activity 不在 `mActivities` 表里，原来会被静默忽略。
- 现在给 `ActivityThread.mH` 装了 `Handler.mCallback`（`installRelaunchHook`），截下属于本栈的 token，执行 `relaunch`：
  1. 置 `mChangingConfigurations`，stop（保存状态），`retainNonConfigurationInstances()`；
  2. destroy 旧实例；
  3. 用保存的 Bundle 和 NonConfigurationInstances 新建（`onCreate(saved)`、`onRestoreInstanceState`、`onPostCreate(saved)`；attach 收到 `lastNonConfigurationInstances`，ViewModel 能保留）；
  4. 替换栈中原位置，并把指向旧实例的 `resultTo` 改指新实例。
- 其他 token 交回原来的 callback。

**isTaskRoot**：假 `IActivityTaskManager.getTaskForActivity(token, onlyRoot=true)` 只对栈底返回任务号，其余返回 -1（`WkHost.isRootToken`）。之前所有页面都自认为是任务根，BACK 走 `onBackPressedOnTaskRoot`。
- 模式二里应用进程拿到的是系统进程的 `IActivityTaskManager` binder 代理，系统进程看不到应用的栈。所以 `useRemote()` 之后用 Java 动态代理包一层（`FakeServices.wrapActivityTaskManager`，替换 `ActivityTaskManager.IActivityTaskManagerSingleton` 的实例）：`getTaskForActivity(token, onlyRoot=true)` 对非栈底的 token 本地回答 -1，其他调用原样转给系统进程。
  - 实测（Launcher3 → Activity Test → Second → Task，连按三次 BACK）：Task、Second 的 BACK 直接 finish，不再询问系统进程；只有 Main（栈底）走 `getTaskForActivity` + `onBackPressedOnTaskRoot`，然后应用以 0 退出，回到桌面。

**测试应用 `tools/acttest`**（`com.wkernel.acttest`，`build-wkhost.ps1` 一起打包到 `/data/app/com.wkernel.acttest/base.apk`）：
- 界面全部用代码生成。顶部 200 px 是状态行，下面每个按钮 100 px，第 k 个按钮中心在 y = 150 + 100k（x = 270）。
- 主页按钮：
  1. ForResult → Pick（点 1 返回 `RESULT_OK, v=42`）；
  2. singleTop 启动自己；
  3. 对话框；
  4. 透明；
  5. Second；
  6. recreate。
- Second：1 是 `CLEAR_TOP|SINGLE_TOP` 回主页，2 是 singleTask 的 Task。Task：1 是 Second。
- 日志以 `[acttest]` 开头，状态行显示 created 次数、newIntent 次数、result、保存/恢复的内容。

**结果**（全部无头脚本输入 + 截图验证）：
- ForResult：`onActivityResult rc=7 code=-1 v=42`。
- singleTop 自启动：`onNewIntent #1`，没有新建实例。
- recreate：`Main onCreate #2 restored=saves=2 result=rc=7 ...`，结果在重建后保留。
- 对话框：居中（540x417 at 0,271）、背后主页变暗可见；点 Close 或点对话框外面都会关闭，主页 `onResume`。主页只 pause 不 stop。
- 透明页：底部橙色半透明面板，主页透出来。
- Second → Task(singleTask) → Second#2 → 再启动 Task：Second#2 销毁，Task `onNewIntent #1`；BACK（非根，直接 finish，不再走 onBackPressedOnTaskRoot）回 Second；再 `CLEAR_TOP` 回主页 `onNewIntent`。
- 回归：
  - 模式二 Launcher3 → 设置 → 电池 → 省电模式 → ← → BACK → BACK 退出 → 回到桌面。All Apps 现在有 10 个应用，设置的位置是 (457,400)。
  - demo 点击 1、2；Activity Manager 首帧 5.31–5.34 s。

**还没做**：
- 切换动画。
- 配置变化（旋转、深色模式切换）触发的自动 relaunch：没有配置变化源。
- 进程被杀后的状态恢复。
- 模式二里跨进程的 ForResult（结果要经系统进程转交）。
- 系统进程的其他"关于某个 Activity"的问答（如 `isTopOfTask`、`getActivityDisplayId`）同样看不到应用的栈，按需再接到本地。
- 浮动窗口的 `relayout` 仍回报全屏 frame。
- HOME 键、多点触控、滚轮、IME。

## M3.54 wkernel：向真机行为对齐（linker 命名空间、/proc、stat、系统属性）；网易云音乐跑过加固壳

起因是试跑网易云音乐 v9.6.22（带网易易盾加固）。思路是不绕过任何检查，只修 wkernel 和真机 Android 11 不一致的地方。本节改动除我之外，大部分由 Antigravity 完成，我做了 review 和回归。

**linker 命名空间**（`tools/extract-android-rootfs.py`，重新生成 `linkerconfig/ld.config.txt`）：
- "system" 命名空间改为 `visible = false`。libnativeloader 发现有导出的 "system" 时，会把应用的 classloader 命名空间链到它。但进程的 libc、liblog 等加载在 "default" 里，链接又不传递，结果应用的 native 库会再加载一份 libc，报 "TLS symbol ... using IE access model"。隐藏后退回链到 "default"。
- `run-apk.ps1` 的快照 key 加入 `ld.config.txt`。

**`/proc/<pid>/maps`**（`process.rs`、`elf.rs`、`syscall.rs`）：
- `Vma` 新增 `file_off`、`shared` 两个字段，在 split、coalesce、protect 时都正确传递。
- ELF 段按 `p_offset` 记录文件偏移；mmap 文件和 memfd 时记录 `off`。
- 输出格式：`MAP_SHARED` 显示 `s`；文件映射的 dev 为 `00:01`，inode 和 `stat()` 一致；未命名匿名页不再显示 `[anon]`。
- 支持 `prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME)`，显示为 `[anon:<name>]`。

**`/proc` 其他文件**（`vfs.rs`）：
- 合成 `/proc/1`（init）的 cmdline、comm、stat、status、attr/current，并在 `/proc` 目录列表里列出。
- `/proc/<pid>/cmdline` 改为实时读取客体内存 `[arg_start, arg_end)`，对应 Linux 的 `mm->arg_start`。`elf.rs` 的 `write_initial_stack` 按 Linux 顺序排列 argv 字符串，`Process.setArgV0` 改名后立刻可见。
- `status` 增加 `TracerPid: 0`，Uid、Gid 和线程数改为真实值；`stat` 的线程数也改为真实值。
- `prctl(PR_SET_NAME)` 在主线程上同步进程的 comm。

**stat 与权限**（`syscall.rs`）：
- `/data/app/*` 的 stat、fstat、statx 返回属主 `system:system`（1000:1000）。
- `faccessat(W_OK)` 对 `/data/app/`、`/system/`、`/apex/`、`/vendor/` 返回 `EACCES`。

**系统属性**（`props.rs`）：默认属性改为 Android 11 正式版（user/release-keys）。设备是 Pixel 5（redfin），`ro.secure=1`、`ro.debuggable=0`。

**WkHost / 假服务**：
- `ActivityThread.mBoundApplication`：设置 processName、appInfo、info、config，并调用 `Process.setArgV0(进程名)`。之前 `Application.getProcessName()` 返回 null。
- `getPackageInfo` 带 `GET_SIGNATURES`/`GET_SIGNING_CERTIFICATES` 时填充签名，读证书但不校验整个 APK。
- `getPackageUid`："android"、"system" 返回 1000；应用 uid 不大于 0 时回退到 10000。
- `IStorageManager.getVolumeList` 返回主存储卷 `/storage/emulated/0`，`getVolumeState` 返回 mounted。之前 `Environment.getExternalStorageDirectory()` 数组越界。

**调试**：
- `WKERNEL_FAULTS` 下，进程以非零码 `exit_group` 时打印 guest 回溯。
- `--trace` 下打印 faccessat 的路径。
- 快照格式升到 `WKSNAP03`。

**结果**：
- 网易云音乐跑过加固壳的全部检查和 `Application.onCreate`，进入应用自身的初始化。
- 70 多个线程并发时，创建线程失败（`clone` 返回 EAGAIN，原因是 dynarmic 核心建不出来），应用 abort。
- 回归：
  - 单元测试 9 个通过。
  - demo 点击 1、2。
  - acttest 的 ForResult、singleTop、recreate、singleTask、BACK、CLEAR_TOP 都正常。
  - 模式二 Launcher3 → 设置 → BACK 退出（0）→ 回到 All Apps。

**已知问题**：
- 宿主可用提交内存不足时（实测只剩约 1.8 GB），dynarmic 新建核心会失败。即使代码缓存退到 4 MiB 也申请不到。
  - 有时设置进程以 127 退出（`/dev/wkzygote restore failed`）。
  - 有时宿主直接崩溃：`constant_pool.cpp:19`，代码区内存没提交成功仍然写入，所有 guest 进程一起退出。正确做法是只让这次 clone 或 exec 失败。（M3.55 已修，见下节。）
- 网易云的线程 EAGAIN 很可能也是这个原因，需要在内存充足时重测。
- 普通文件上的 FIONREAD 仍返回 ENOTTY（真机返回剩余字节数）。

## M3.55 宿主内存不足时不再整体崩溃

**做法**：用 Job 对象给每个进程设提交上限（`ProcessMemoryLimit`），制造真实的提交失败；再用 ctypes 写的小调试器抓致命异常并符号化。demo 正常峰值约 500 MiB，在 200–475 MiB 之间分档测试。

**根因与修复**：
- dynarmic `EnsureMemoryCommitted` 不检查 `VirtualAlloc(MEM_COMMIT)` 返回值，提交失败后继续写 → 访问违规。新补丁 `native/dynarmic/patches/host-oom.patch`：
  - 新增 `TryEnsureMemoryCommitted`，失败时不推进 `committed_size`；构造期失败抛 `Xbyak::Error`，`CreateCore` 会减半重试，到 4 MiB 下限后再等约 2 s。
  - `GetBlock` 提交失败先清空整个代码缓存复用已提交的空间。
  - `GetCurrentBlockThunk`（被 JIT 代码调用）接住 C++ 异常：异常穿过 JIT 帧会被 /GS 检查 fast-fail（0xC0000409）。现在清空缓存、以新停止原因 `HaltReason::JitOutOfMemory` 走 FORCE_RETURN 正常退出。
  - `Common::Pool` 检查 `malloc` 返回值（原来对空指针写，`basic_block.cpp:38`），并修了此时同一块被释放两次的问题。
- `shim.cpp`：
  - `JitOutOfMemory` 时每 80 ms 重试，约 2 s 后仍失败只让该线程出错（只结束这个 guest 进程）。
  - `CommitHostMemory`：按需提交带约 2 s 重试（页文件扩展中的拒绝常是暂时的）。按需提交失败时不再把页标成已提交。
  - `CommitRangeLocked`：回调 Read/Write/WriteExclusive/MemoryReadCode 和 `ReadHost`/`WriteHost` 直接访问前先提交，失败时给 guest 报内存错误、给宿主侧读写返回失败。
  - `a2w_dyn_space_commit`：快照恢复往 `host_base` 直接写之前先提交，失败时 exec 报错。

**第二轮（修掉剩下的崩溃）**：
- 400 的真正原因不是页表本身：JIT 走页表路径（fastmem 失败后重编译的块、独占访问）时直接写还没提交的懒页（`mov [r11+r12], rax`），提交失败后 dynarmic 发现故障点不是 fastmem 补丁位置，断言退出。修法：懒页（`mapped==3`）不放进页表，页表项为空，JIT 改走回调；回调里提交成功后由 `CommitPage` 补上页表项（fastmem 访问被 `LazyCommitHandler` 提交的页，也是第一次走回调时补上）。`Protect` 对懒页同样不写页表项。
- `Map`/`MapExternal` 先用 `CommitMeta` 提交 mapped/protection/code/page_host/table 这几张表对应的范围，失败返回 ENOMEM。原来是写表时按需提交，失败直接崩溃。
- guest 页提交失败（访问本身合法）时，回调报故障类型 2，内核像 Linux 的 OOM killer 一样直接 SIGKILL 该进程（137，日志 `killed: out of host memory`）。原来发 SIGSEGV，guest 的处理函数会反复碰到同一个提交失败，每次重试约 2.4 s，表现为长时间卡住。
- 线程栈（350/325）：新模块 `wkernel/hoststack.rs`，guest 线程进入 `run_loop` 时一次性提交栈顶 256 KiB（实测最深 164 KiB，`WKERNEL_STACKSTAT=1` 可打印），把 guard 页移到下面，并同步 TEB 的 `StackLimit`。不同步的话异常展开会认为下面的帧非法，直接 fast-fail。提交失败就按 OOM 结束该 guest 进程。
- `GuestThread` 加 `Drop`，先清掉自己的 preempter 再释放 CPU。原来快照恢复中途 spawn 失败时 `?` 提前返回，没启动的线程 CPU 已经释放，但 preempter 还挂着，被 OOM 结束的线程调 `wake_all_blocked` 时访问已释放内存（0xC0000005）。

- GPU 路径：GL/EGL 调用把 guest 指针（`host_base + addr`）直接交给 ANGLE/显卡驱动，长度往往事先不知道（客户端顶点数组、纹理、读回）。驱动碰到懒页、提交又被拒时，没有能接住的地方。现在用**应急提交储备**：
  - shim 预先提交 8 MiB 储备（`RefillReserve`，Space 创建时和每次 GPU 调用开始时补满）。
  - `handle_hypercall` 外面包 `dynarmic_cpu::with_host_call`。调用期间 `LazyCommitHandler` 提交失败，就先释放一部分储备腾出提交额度，再提交出错的那一页，驱动照常执行完。
  - 本次调用一旦用过储备，后面的缺页只试一次，不再做约 2 s 的重试。
  - 调用返回后，如果用过储备，就按 OOM 结束该 guest 进程（137，`killed: out of host memory in a GPU call`）。
  - 测试开关：`A2W_TEST_HOSTCALL_OOM=1`（env）或 `a2w_test_refuse_host_call_commits`（单元测试 `host_call_survives_refused_commit`）。demo 正常跑时驱动碰不到懒页（数据 guest 已经写过），这条路径由单元测试确定性覆盖。

**结果**（第二轮后每档一次，都不再崩溃）：
- 475/450/425：宿主存活到超时。
- 400/375：guest 页提交失败，进程被 OOM 结束（137）。
- 350：guest 页提交失败，进程被 OOM 结束（137）。
- 325：加储备后多占 8 MiB，现在在新建核心时就失败，进程以 1 退出（连跑 3 次一样）。主线程（快照恢复也在它上面跑）启动时也预提交 256 KiB 栈；加储备后它曾先于 guest 线程栈溢出。
- 300/250/200：新建核心失败，进程以 1 退出。
- 回归：demo 点击 1、2；acttest 的 ForResult、singleTop、recreate（saves=2，result 保留）、Second → Task、CLEAR_TOP 都正常；模式二 Launcher3 → 设置 → BACK 退出（0）。

**仍未处理**：
- 栈超过预提交的 256 KiB 之后再增长失败，仍然会崩（概率很低）。
- 在提交上限下建 zygote 快照（峰值约 1380 MiB）会失败，run-apk 退回冷启动。

## M3.56 窗口适配屏幕、拖动更跟手

**窗口过大**：guest 画面是 540×960，加上标题栏后比笔记本屏幕的工作区（实测高 870）还高。
- `fb::fitted_window_rect` 按工作区等比缩小客户区（留 3% 边），水平居中、顶部对齐。fb 窗口和 GPU 窗口都用它。
- GPU 窗口用 `EGL_ANGLE_window_fixed_size`（`create_fixed_window_surface`）：surface 固定为 guest 尺寸，present 时拉伸到客户区，不会被裁掉。扩展不可用时退回普通窗口 surface。
- 触摸坐标原本就按客户区换算（`scale_client_coords`）。
- 实测窗口 469×845，画面完整。

**卡顿**（模式二设置页拖动列表，`[wkhost] gpu frames:` 每 2 s 一行，前 10 帧之后才打印）：
- 渲染节拍：原来每次画完再 `postDelayed(16)`，帧本身约 17 ms，实际只有约 25 fps。现在按开始时间算下一拍。
- 移动事件合并：原来每个 `EVT_MOVE` 单独 post 到主线程，主线程慢时排起长队，画面越拖越落后。现在一个 move 还在排队时，后来的只更新它的坐标（相当于 Android 的输入批处理）；UP 之前排队的 move 照常先执行。
- 结果（每 2 s 帧数）：冷启动第一次拖 22 → 52；热身后 49–53 → 73–85（约 40 fps）。
- 剩下的主要是冷启动：新代码第一次运行要现场 JIT 编译，单帧仍可能到约 1 s。

**回归**：demo 点击 1、2；acttest 全部正常；模式二 Launcher3 → 设置 → BACK 退出（0）。

## M3.57 冷启动卡顿：查清是 dynarmic 编译，三处提速

**测量**（`WKERNEL_PERF=1`）：
- 渲染线程每次 swap 打印一行 `[wkperf pid tid] frame N`：距上次 swap 的墙钟时间、线程 CPU 时间、dynarmic 编译耗时和块数、GL 调用耗时、调用次数、等锁时间、最慢的调用。
- 还会打印 `phases` 一行：编译时间拆成 translate、优化 pass、emit 三段，以及翻译读取的 guest 指令数。
- 编译计时在 dynarmic 里，按线程统计（`perf-compile-stats.patch`，`dynarmic_a64_thread_compile_stats` / `_phase_stats`）。
- 指令计数在 shim 的 `MemoryReadCode` 里（`a2w_thread_code_reads`）。
- Rust 侧接口是 `dynarmic_cpu::thread_compile_stats` / `thread_phase_stats`。
- `run-apk.ps1` 可用环境变量 `WKERNEL_EXE` 指定 exe。用途：另一个 wkernel 正在运行、占用了 `wkernel.exe` 时，拿新编的 exe 测试（必须放在 `native\target\release` 下，ANGLE 的 dll 从 exe 所在目录找）。

**结论**：冷启动卡的几乎全是 dynarmic 把 ARM 代码编译成 x86。
- 设置页 RenderThread 的头几帧每帧编译约 1 万个块，200–400 ms；GL 调用只有 1–3 ms，ANGLE 编译着色器也不是瓶颈。
- 块平均约 5.3 条 guest 指令，编译一个块约 25–35 µs，其中 emit 约占 70%。
- 外部采样（挂起线程取 RIP）显示：真正在跑的 CPU 时间里，guest 代码只占 16%；寄存器分配占约 13%，全局独占监视器占 6%。

**提速**：
- `perf-hot-paths.patch`（dynarmic）：
  - `RegAlloc` 的 `ValueLocation` / `EndOfAllocScope` 原来每次都扫 96 个位置（32 个寄存器加 64 个 spill 槽）。现在只扫用到过的：`live_count` 记录用过的 spill 上限，`scope_touched` 位图记录本条 IR 指令碰过的位置。
  - `ExclusiveMonitor::CheckAndClear` 原来每次成功的独占写都扫满 128 个核的保留地址。现在只扫到做过 `ReadAndMark` 的最大核号（`scan_limit`）。ART 大量使用 CAS，所以这一条对稳态也有帮助。
- WkHost 补上 `ActivityThread.setupGraphicsSupport` 做的 `HardwareRenderer.setupDiskCache(codeCacheDir)`（`setupShaderDiskCache`）。
  - 原来 Skia 每次启动都要在 RenderThread 上重跑 SkSL 编译器生成着色器，这是大量第一次执行的代码，dynarmic 得全部现场编译。
  - 现在着色器程序存到 `/data/data/<pkg>/code_cache/com.android.skia.shaders_cache`，第二次启动起直接读取。

**结果**（设置页，模式二，命中着色器缓存）：
- 首帧 1083 → 593 ms。
- 第 2–4 帧 226/293/424 → 204/48/13 ms。
- 滚动开始后两帧各 200 多 ms 的编译尖峰消失。
- 桌面首屏 1105 → 约 600 ms。
- 第一次启动某个 app 仍要编译一次着色器。

**窗口模式（2026-12-16 补充）**：
- 进程退出后，它的 GPU 窗口原来留在屏幕上（显示最后一帧）。在上面点击会转给前台进程，坐标却是这个死窗口的，看起来像"触控绑错窗口"。
- 现在 `fb.process_exited` 会给该进程的窗口发 `WM_WK_DESTROY`，由窗口线程关掉，不再回发 EVT_CLOSE。
- 实测：设置页按 BACK 退出后，GPU 窗口数 2 → 1。
- 窗口模式下 `eglSwapBuffers` 只要 0–1 ms，也没有等 GL_LOCK，所以垂直同步不是卡顿原因。
- 剩下的卡顿和无窗口模式一样，都是新代码第一次执行时的编译：
  - 桌面拉开应用列表时连续 5 帧共编译约 5 万块，约 930 ms。
  - 设置页滚动中途，第一次碰到新动作时有 100–150 ms 的编译停顿。

**剩下的方向**：
- 每个 guest 线程有自己的 Jit 和代码缓存，同一进程里不同线程、不同进程之间都会重复编译同样的代码。共享或持久化代码缓存是下一步的大头，但改动大。

**回归**：dynarmic_cpu 单元测试 4 个通过；demo 点击 1、2；acttest 全部正常；模式二 Launcher3 → 设置 → BACK 退出（0）。4 个 dynarmic 补丁在全新检出上能按顺序应用。

## M3.58 代码缓存太小导致反复重编：改为 64 MiB

**测量**（`WKERNEL_PERF=1` 时 shim 每编译 5 万块打印一行 `[a2w] compiled blocks`）：
- 统计四个数：总编译次数，以及按线程、按进程、跨所有进程去重后的块数。
- 钩子是 dynarmic 里的 `a2w_compile_hook`（`perf-compile-stats.patch`）。

**发现**：Launcher3 → 设置 → 滚动这一场景下：
- 总共编译了 380 万次，按线程去重只有 70 万。也就是同一个线程把同一块代码编了 5 遍以上。
- 原因：代码缓存只有 16 MiB（主线程）/ 8 MiB（其它线程）。dynarmic 的缓存一满就把所有块整个丢掉，从头重编。
- 一个块编出来平均约 700 字节（`check_halt_on_memory_access` 让代码更长），十几万块远超 16 MiB。

**修改**：
- `CreateCoreUnsafe` 把代码缓存下限提到 64 MiB，可用 `A2W_CODE_CACHE_MIB` 覆盖。
- `process.rs` 里的常量另一会话正在改，所以没动它，在 shim 里设下限。
- 缓存是先保留地址空间、写到哪提交到哪（host-oom 补丁的 `TryEnsureMemoryCommitted`），所以上限本身只占地址空间。
- 提交内存失败时仍然整体清空缓存后继续，不会崩。

**结果**（同一场景）：

| | 旧（8–16 MiB） | 新（64 MiB） |
|---|---|---|
| 总编译次数 | 380 万 | 70 万 |
| 桌面拉开应用列表（第 4、5 帧） | 306 + 201 ms | 175 + 8 ms |
| 设置首帧 | 670 ms | 约 400 ms |
| 设置第 2 / 4 / 5 帧 | 227 / 218 / 212 ms | 27–31 / 8–9 / 7–8 ms |
| 设置滚动（每 2 s 帧数） | 78 | 86–105 |
| 进程私有内存峰值 | 约 2000 MiB | 约 2490 MiB |

- 256 MiB 和 64 MiB 的结果相同，说明没有线程用到 64 MiB。
- 多出的约 490 MiB 就是保留下来的编译结果（70 万块 × 约 700 字节）。

**内存上限下的配套修改**：缓存变大后，在有提交上限的情况下内存会更早耗尽，暴露出几个老问题，一并修了。
- JIT 代码总预算（`perf-jit-commit-budget.patch`）：
  - `block_of_code.cpp` 里包了一层 `VirtualAlloc` / `VirtualFree`，按每个代码缓存的基址累计已提交量。
  - 超过 `a2w_jit_commit_limit` 就当作提交失败处理：该线程清空自己的缓存，复用已提交的空间。
  - 预算由 shim 设定（`SetJitCommitBudget`）：进程或作业有内存上限时取上限的 1/4，否则 1 GiB；`A2W_JIT_COMMIT_MIB` 可覆盖，0 表示不限。
- `CommitHostMemory` 快速失败：
  - 原来每页提交失败都要重试 2 秒，一次跨很多 lazy 页的大写入（如 read() 进大缓冲区）看起来像卡死。
  - 现在一次完整重试失败后进入快速失败状态：只要提交还在被拒绝，就一直只试一次；直到有一次成功，或者连续 2 秒没有被拒绝。
- `CreateCore`：缓存下限放在外层。内存紧张时"减半重试"的逻辑重新生效（之前每次减半后又被下限拉回 64 MiB）。
- wkernel 的 Rust 全局分配器带 16 MiB 应急储备（`bin/wkernel.rs` 的 `reserve_alloc`）：
  - Rust 分配失败时先释放储备、再重试一次，不再直接 abort 整个宿主。
  - 之后每 4096 次成功分配尝试取回储备。
- 内存上限扫描（`jobrun.py`，demo，快照先在不限内存时建好）：
  - 250–500 MiB 全部正常结束：rc 1（CreateCore 失败）或 137（OOM 杀进程），没有卡死，没有宿主崩溃。
  - demo 能完整跑完的门槛从约 425 MiB 升到 500 MiB 以上，这是用内存换速度。
- 已知遗留：在 300 MiB 这种极低上限下同时冷启动和建快照，应急储备用完后仍可能 abort。旧配置在这种场景下同样会 abort。

**下一步：共享编译结果**
- 同一场景按进程去重后是 43 万块，跨进程去重后是 23 万块。
- 所有线程共用一份代码，能把编译量和这部分内存再压掉 40%（按进程共享）到 2/3（跨进程共享）。
- 难点：
  - 编出的代码里写死了每个线程自己的东西：callbacks 指针、`&conf`、tpidr 指针、监视器指针、fast dispatch 表地址，以及 prelude 里的 page table 和 fastmem 基址。
  - 多线程同时执行时，块之间的链接补丁和失效处理要保证安全。
  - 缓存满了整体清空时，必须先让所有线程停下来。

## 开源准备

- Apache-2.0：`LICENSE`、`NOTICE`。原生层默认只编 dynarmic，Unicorn（GPL-2.0）改为 `--features unicorn` 才编。
- 去掉仓库里写死的个人 JDK 路径：`apk2win.ps1` 先看 JAVA_HOME，不是 21+ 时到 `%USERPROFILE%\.jdks` 里找。

## M3.59 设置子页面崩溃；窗口按垂直同步呈现（2026-12-16）

用户在常驻模式下点进设置的子页面时多处崩溃，终端日志给出了三类原因。逐个修复后，又用无窗口直接启动的方式检查了 19 个子页面，又补了几处。

**rootfs 缺 Wi-Fi 模块**
- 网络和互联网、关于手机：`ClassNotFoundException: android.net.wifi.WifiManager`。当初提取 rootfs 时没有带 `com.android.wifi` APEX。
- 从本机已有的系统镜像 `D:\DevTools\dl\sysimg30\arm64-v8a-30_r02.zip` 取出 `framework-wifi.jar`，放到 `/apex/com.android.wifi/javalib/`，并加入 BOOTCLASSPATH（`run-apk.ps1`，也计入快照键）。`tools/extract-android-rootfs.py` 现在也会提取该 APEX。
  - 提取时不必解压出 3 GB 的 system.img：先解压成 NTFS 稀疏文件，实际只占约 1.4 GB。
- 删掉 bootstubs 里的 `WifiFrameworkInitializer` 桩，改用真类。
- 新增假 `wifi` 服务（`IWifiManager`）：报告 Wi-Fi 关闭、热点关闭；`getConnectionInfo` 返回空的 `WifiInfo`。
- `GenStubs` 的类路径改成可以接受多个 jar（用 `;` 分隔），`build-wkhost.ps1` 会把 `framework-wifi.jar` 转成 class 文件，一起参与生成和编译。

**TetheringManager 桩缺方法**
- 连接的设备页：`NoSuchMethodError isTetheringSupported`。
- 桩补全为 `ConnectivityManager` 用到的全部方法，统一报告不支持网络共享。
- 没有改用真的 `framework-tethering.jar`：它的构造函数会起线程轮询服务，每次调用最多阻塞 10 秒。

**缺少的系统服务和初始化**
- 新增假服务：`color_display`（夜间模式）、`usb`、`vrmanager`、`dreams`、`network_score`、`media_router`、`telecom`、`slice`。
- `WkHost` 在安装假服务后调用 `ActivityThread.initializeMainlineModules()`，与 `ActivityThread.main` 一致。否则 `SubscriptionManager` 拿不到 `TelephonyServiceManager`，会空指针。
- 免打扰策略查询返回空 `Policy`（声音页）。
- `IStorageStatsManager` 返回空 `StorageStats`（应用列表的后台加载线程）。
- 通用规则：没有专门处理的调用，如果带 `IResultReceiver` 参数，就回一个空结果。否则内容捕获之类的同步调用每次要等 5 秒才超时（隐私页卡 30 秒）。

**结果**
- 无窗口逐个启动以下子页面，全部出首帧、无崩溃：显示、网络、关于手机、连接的设备、Wi-Fi、应用列表、通知、电池、存储、声音、安全、位置、账号、无障碍、系统、隐私、日期时间、语言和输入法、蓝牙。
- 剩下缺的只有原生服务（SurfaceFlinger、audio、sensorservice），都不致命。

**窗口按垂直同步呈现**
- 用户反馈画面有撕裂。窗口表面现在每次 swap 前设置交换间隔：
  - 默认 `WKERNEL_FPS=60`，即间隔 1：等垂直同步，不撕裂，帧率上限为屏幕刷新率。
  - `30` 和 `20` 分别等 2 个、3 个垂直同步。
  - `0` 恢复不等待，可能撕裂。
- `run-apk.ps1 -Fps 30` 可以直接设置。
- 实测（窗口模式，设置页连续滑动）：60 和 0 都是每 2 秒 90–108 帧，说明应用本身没跑到 60，帧率限制没有生效的机会；30 时稳定在每 2 秒 57–65 帧。

回归测试全部通过：单元测试、demo、acttest、常驻模式下的设置页。

## M3.60 线程上限与客体地址空间：网易云音乐能进主界面（2026-12-16）

用户要求装网易云音乐。它早已在 `/data/app/com.netease.cloudmusic`，但在 wkernel 上一进 MainActivity 就崩。查出三个对所有应用都适用的问题：

- **每进程线程上限 128**：
  - `shim.cpp` 的 `kMaxCores = 128`，第 129 个线程的 `clone` 静默返回 EAGAIN。网易云的 RenderThread 因此建不起来（`thread constructor failed: Try again`）。
  - 改为 1024。用完时打印一次警告。
  - 闲置的核编号不占内存；独占监视器只扫描到用过的最大编号。
- **客体地址空间只有 16 GiB（34 位）**：
  - mmap 窗口 `0x1_0000_0000..0x3_e000_0000`（11.5 GiB）被占满：网易云的原生分配器保留了约 9 GiB 的 `PROT_NONE` 地址，加上 bionic 的 2 GiB CFI shadow。之后 mmap 返回 ENOMEM，`pthread_create` 失败。真机给应用的是 39 位地址空间。
  - 改为 37 位（128 GiB）：`shim.cpp kSpaceBits`、`cpu.rs GUEST_SPACE`、`process.rs MMAP_MAX_ADDR = 0x1f_e000_0000`。
  - 客体空间、页表、各个位图都只保留不提交，所以内存成本不变。分配仍从低地址开始，只有原来会失败的部分会落到 16 GiB 以上。
  - 初始栈和 sigreturn 页位于 16 GiB 附近，本来就记录为 VMA，`find_free` 会跳过它们。
- **mmap 的地址提示**：
  - Hermes（React Native）给的提示地址约 1.5 TiB，超出客体空间，原先直接返回 ENOMEM（`Failed to initialize the young gen`）。
  - 现在提示不在窗口内时忽略它，另找地址，与 Linux 行为一致（`syscall.rs` 的一个条件）。

结果：
- 网易云音乐能进主界面并出首帧（偶尔 6 s，通常 0.2 s）。
- 之后仍会随机崩溃：在 libart、libbilog 的后台线程里访问垃圾地址，每次的地址、线程都不同。
- 去掉 JIT 提交预算、改回 8 MiB 代码缓存都不能稳定消除。
- 应用带网易易盾加固壳，按约定不继续往壳的方向分析，留作遗留问题。

`process.rs` 和 `syscall.rs` 里另一个会话有尚未提交的联网改动；本次提交只包含上面两处一行级的修改，它们的改动仍未提交。

回归测试全部通过：单元测试、demo、acttest、常驻模式下的设置页。

## M3.61 搬家后修复环境；Android 16 x86_64 rootfs 补全（2026-12-23）

**x86_64 路线的现状**
- 实验在 `experiments/x86dbt`（x86→x86 翻译器），进程模型设计在 `docs/x86dbt-process-model.md`，数字和用法见 `experiments/x86dbt/README.md`。
- 还没有接入 wkernel。

**工具路径**
- 仓库搬到 `D:\Developing\apk2win`，开发工具搬到 `E:\DevTools`、`E:\BuildTools`、`E:\Windows Kits\10`。原来十来个脚本各写一份绝对路径，搬家后大半失效。
- 现在统一写在 `tools\paths.json`，由 `tools\env.ps1` 和 `tools\a2w_paths.py` 读取。环境变量（`A2W_NDK`、`A2W_MSVC` 等）仍可覆盖。

**Android 16 rootfs（`tools/extract-android16-rootfs.py`）**
- 基础镜像是 `google_apis` 36.1：Digitalis 预编译包需要 QPR2，而 AOSP default 没有 36.1。镜像由用户自己下载，仓库不分发。
- 这个镜像里的模块叫 `com.google.android.art`、`com.google.android.tzdata6` 等，旧脚本认不出，所以 rootfs 里没有 ART。现在映射到 AOSP 挂载名；缺任何一个需要的 APEX 就报错退出。
- 提取时删除 Google 闭源转译（`libndk_translation*`、它的 arm 库和配置），并把 `build.prop` 里的 `ro.dalvik.vm.native.bridge` 改成 `libberberis_arm64.so`。原来靠单独的 `digitalis.prop`，而 `build.prop` 仍指向 Google 的转译；`ro.*` 属性以先设置的为准，有用错的风险。该文件已去掉。

**arm64 性能重测**
- 动态链接的 `bench-aarch64-dyn`（真实应用的情况）合计 449–464 ms，同机的 wkernel/dynarmic 是 500–515 ms，大致持平、略快。之前记录的 663 ms 没有复现，原因未查。

## M3.62 wkernel 联网：AF_INET/AF_INET6、控制台信号、共享文件映射写回（2026-12-23）

另一个会话写好但一直没提交的改动，检查、修正后提交。

**内容**
- `inet.rs`：客体 TCP/UDP socket 映射到宿主 Winsock。宿主 socket 一律非阻塞，阻塞语义在我们这边等待。
- 控制台：Ctrl+C 发 SIGINT 给前台进程组，不再直接杀掉 wkernel；`termios` 改为内核的 36 字节布局（原来写 60 字节，会越界写客体栈）；`setpgid` 支持指定进程。
- `MAP_SHARED` 的可写文件映射写回文件（apt 的包缓存靠它）。映射是文件的一份副本。

**检查时修掉的问题**（都先用 `tools/guest-tests` 复现）
- 映射写回：
  - 进程退出、execve 时没有写回；fork 的子进程、mremap 之后丢失写回记录；mprotect 后来加的写权限不算。
  - 原来按路径重新打开文件，文件改名后会写进同名的另一个文件。现在持有自己的句柄。
  - 原来整段写回，会盖掉别处写入的内容。现在按页比较哈希，只写改过的页。
- socket：
  - `SO_RCVTIMEO`/`SO_SNDTIMEO` 被忽略，带超时的读会永远等下去。
  - 对方半关闭时误报 `POLLHUP`；`SO_REUSEADDR` 会让两个程序监听同一端口；`MSG_WAITALL` 不等满；UDP 的端口不可达错误、`SHUT_RD` 后的读、绑定前的 `getsockname` 等返回值与 Linux 不一致。
- epoll（原有问题，联网后才要紧）：
  - 监视中的 fd 被 `close()` 后连接不断开，同号的新 fd 注册报 EEXIST。现在 epoll 只持弱引用。
  - 支持 `EPOLLONESHOT` 和 `EPOLLRDHUP`；等待期间能看到其他线程对集合的修改。

**已知限制**
- 安卓侧还不能解析域名：bionic 的 `getaddrinfo` 要问 netd 的 `dnsproxyd`，wkernel 没有实现，所以安卓应用实际还上不了网。Ubuntu 一侧正常，但 rootfs 的 `/etc/resolv.conf` 是空的，要自己写 `nameserver`。
- `EPOLLET` 仍按水平触发处理：功能对，但监视可写事件时会空转。
- 同一文件的两个映射在写回之前互相看不到修改。
- 组播、原始套接字、`recvmmsg` 不支持。

**验证**
- `tools/guest-tests/run.ps1`：31 项全过，约 5 秒，不需要外网。
- Ubuntu：DNS 解析加外网 HTTP 请求；`apt-cache gencaches`。
- 单元测试、demo、acttest、常驻模式设置页、Breezy 首帧。
- Ctrl+C 没有在真控制台里试过。

## M3.63 x86_64 Ubuntu 跑起来了：fork、execve、信号、终端（2026-12-23）

- 用法：`.\ubuntu-x86.ps1`（交互 bash）。rootfs 用 `tools\fetch-ubuntu.ps1 -Arch amd64` 下载，放在 `ubuntu-rootfs-amd64/`（已忽略）。
- 实现在 `experiments/x86dbt/linux_proc.inc`。每个客体进程是一个 Windows 进程，`fork` 用 `RtlCloneUserProcess` 写时复制，`execve` 在进程内完成。pid、退出码、进程组、待处理信号放在共享内存里。
- 日常命令比 arm64 Ubuntu（wkernel/dynarmic）快 1.8–6.3 倍，数字见 `experiments/x86dbt/README.md` 第 4 节，用 `ubuntu-bench.ps1` 复测。
- `dbt.exe` 改为高熵 ASLR：Windows 自己的内存不再占用客体需要的低 4 GiB。
- 踩过的坑：
  - 克隆进程没有控制台连接，要 `AttachConsole` 回根进程。
  - `CreatePipe` 依赖一个不会继承的内部句柄，改用命名管道。
  - 当前目录句柄也不继承，连位于当前目录之下的绝对路径都会打不开。
  - 控制台读取不能取消，要先等到有按键再读，否则 Ctrl+C 要等下一个键才生效。
- 还没有：网络（所以不能 `apt install`）、共享文件映射写回、Ctrl+Z、文件权限位。
- 回归 `experiments/x86dbt/regress.ps1` 共 6 项，第 6 项是 Ubuntu 的 39 个检查。

## M3.64 x86_64 Ubuntu 可以日常用：网络、apt、作业控制、权限（2026-12-23）

- 网络（`linux_net.inc`）：Winsock 在克隆进程里不能用，所以所有宿主 socket 由会话的第一个进程持有，其余进程通过命名管道请它代办。支持 TCP/UDP、epoll、eventfd、流式 Unix socket。`resolv.conf` 为空时按 Windows 的 DNS 设置自动写。
- `apt update`、`apt install` 可用，装过 jq、python3、less、file。
- 内存（`linux_mem.inc`）：共享文件映射写回、跨 fork 的匿名共享内存、uid/gid 跟踪。
- 作业控制（Ctrl+Z、fg、bg）、文件权限位、硬链接、flock/fcntl 锁、`/proc/<pid>`（ps、top）、NTFS 不允许的文件名、新建目录区分大小写。
- 一个影响面很大的坑：客体代码里发生缺页时，Windows 把异常信息写在 rsp 正下方，会冲掉 System V ABI 的 128 字节红区。liblzma 因此崩溃。现在内存一次提交，只有特别大的预留区才按需提交。安卓路线同样受益。
- 还没有：伪终端（`/dev/ptmx`，所以 apt 会提示 Can not write log）、文件属主、边沿触发 epoll。
- 回归：`regress.ps1` 六项，其中 Ubuntu 55 项、网络与内存 31 项；`test-mem.ps1` 另有 43 项，单独运行。

## M3.65 x86_64 Ubuntu：线程信号、真实的 /proc（2026-12-24）

**已完成（提交到 `db6ad01`）**
- 信号送到任意线程（`linux_proc.inc`）：每个 `Ctx` 有自己的 `tpending`、`wake_ev`、线程句柄；每个进程一个 `signal_watcher` 线程，用 `poke_thread()` 把目标线程从阻塞调用或翻译代码里叫出来。发给进程的信号先给主线程，主线程屏蔽时给其他线程。
- `pthread_cancel`、多线程 `setuid`（glibc 会检查 `si_code == SI_TKILL` 和 `si_pid`）、`sigwait`、`SIGSTOP`/`SIGCONT` 全线程生效、从任意线程 `execve`。
- `/proc/<pid>/task`、线程名、每线程 CPU 时间；`/proc/stat`、`meminfo`、`cpuinfo`、`loadavg` 都是真实值；`/sys/devices/system/cpu`。`htop`、`top -H`、`ps -L` 可用。
- 克隆进程的坑又多了三个：
  - `CreateEvent`/`OpenEvent` 按名字找对象时依赖一个不继承的目录句柄，要用 `NtCreateEvent` 加完整路径。
  - PEB 里的控制台句柄要清零，否则它的编号被管道复用后，创建线程时会卡死。
  - 线程不能用 `ExitThread` 结束（会跑 DLL 清理代码），要用 `TerminateThread` 结束自己。
- apt 换成 JAIST 镜像，原配置备份在 rootfs 的 `/etc/apt/ubuntu.sources.orig`。

**独立复查和修复**
两个代理复查（一个读代码找竞态，一个跑真实多线程程序），问题都有复现，已全部修复。新测试在旧程序上确认会失败。

| 问题 | 原因 | 修法 |
|---|---|---|
| 多线程程序启动子进程，约 10 次卡死 1 次 | `fork` 与翻译器加锁顺序相反 | `do_fork` 用 `std::lock` 一次拿齐所有锁，拿不齐就全放开重来 |
| 从线程 `execve` 时崩溃 | 旧主线程的 `Ctx` 已释放，仍被引用 | 主线程身份先移交，旧 `Ctx` 等其他线程都走了再释放（`g_old_main`） |
| 两个线程同时 `execve`、主线程先退出后 `execve`，卡 30 秒 | 互相等待 | 只有第一个成功，其余线程退出；主线程的退出循环也检查 `must_leave` |
| 创建线程时收到已屏蔽的信号，进程被杀 | 新线程登记时信号屏蔽字还没设置 | 设置完再登记（`publish_ctx`） |
| `SIGSTOP` 后其他程序也卡住 | 线程被挂起时可能拿着跨进程的锁 | 不再挂起，线程在安全点自己停（`park`） |
| 关闭套接字后对方收不到 | 克隆进程继承了 Windows 套接字 | 套接字不可继承 |
| `asyncio` 子进程卡死、CPU 占满 | Windows 上等待中的读会占用管道的写配额，非阻塞写看到的是"已满" | 先用 0 字节读等数据，再按实际数量读 |
| `multiprocessing.Pool` 退出时卡死 | 同步句柄上有读在等时，别的线程查询该管道也被堵住 | 客体管道改为异步句柄（`pipe_io`） |
| `multiprocessing` 的锁、队列不可用 | 没有 `/dev/shm`；futex 只在进程内有效 | `/dev/shm` 里的文件真正共享映射；共享内存里的 futex 走 `Shared::futexes` |
| 符号链接表被多线程无锁读写 | 自查发现，没有实际撞见过 | `LinkMap` 加锁 |

修完后又做了第二轮复查，再修：`execve` 期间丢失 `SIGCONT`、`SIGSTOP` 能被屏蔽、线程 `raise(SIGSTOP)` 后还会多跑一段、两个读者同时等一个管道时写者卡住、非阻塞读被别的读者抢走数据后卡住、写未触碰过的大块内存报 `EFAULT`、标准输出接 Windows 程序时 `poll` 一直说不可写、`/dev/shm` 文件映射后不能截短、`ps` 不显示 T 状态。

- 测试：`test-threads.c`（28 项）、`test-pthread.py`（9 项，含 `multiprocessing` 和 `asyncio`），另有 `test-threads sockets` 作为第一个进程单独跑。完整 `regress.ps1` 通过，约 1 分钟，性能不变。
- 复查发现但没修的少见情况：
  - `/dev/shm`：先映射后 `ftruncate`、偏移不是 64 KB 的倍数、带 `PROT_EXEC` 或固定到预留区中间时，映射退回私有副本（只有 `--trace` 会提示）；`mremap` 不能放大；映射期间截短后内容清零但文件大小不变。
  - `FUTEX_WAKE_OP` 对共享内存无效。
  - 标准输入来自 Windows 程序且一个进程正在读它时，另一个进程对它 `poll` 会等到读结束。

**已解决：arm64 动态基准偶发段错误或卡死（老问题）**
- 失败率：修复前 48 次失败 10 次（`b9f5565` 和 `0b4bc57` 一样，都是 21%），修复后 72 次 0 失败。
- 根因：memfd 的 `MAP_PRIVATE` 映射被做成了共享映射。Berberis 用一个 memfd 作为多张 64 MB 地址表的初始内容，结果几张表是同一块内存。两个库的地址对 32 MB 取余后重叠时，表项互相覆盖，程序跳到错误的代码。库的位置随机，所以是偶发。现在用 `FILE_MAP_COPY`（写时复制）。
- 与线程、JIT 失效、红区都无关。昨晚说加锁改法"失败更多"是样本太小造成的误判。
- 排查方法：把 `random_bytes` 换成固定种子后 100% 重现；再逐个关掉 Berberis 的部件（环境变量 `BERBERIS_MODE=interpret-only` 或 `lite-translate-or-interpret`、`BERBERIS_FLAGS=disable-heavy-opts`、`BERBERIS_CHAIN=0`），纯解释模式也失败，从而排除 JIT。
- 顺带修的真实缺陷（不是根因）：
  - 代码块从 A 页跨到 B 页、只改 B 页时，进入它的旧跳转没有断开（`invalidate_code_page`）。
  - `mmap`/`munmap`/`mprotect` 无锁读写翻译器的页集合；只读代码被 `munmap` 后旧翻译没有失效（`drop_code_range`）。
  - 机器满载时，线程 `raise(SIGSTOP)` 后可能多跑一段。
- 新测试：`test-threads.c` 的 `changed code that crosses a page` 和 `private mappings of a memfd`，在旧程序上确认会失败。

**之后**
- 安卓 16 的 zygote：已验证，见 M3.66。
- 用户试过 `chroot`，这个系统调用还没有。
- Ubuntu 可选项：把翻译结果缓存到磁盘（启动一个程序约 27 ms，多半花在重新翻译系统库上）；伪终端 `/dev/ptmx`。

## M3.66 安卓 16：zygote 跑通（2026-12-24）

**结论：`RtlCloneUserProcess` 能复制多线程的 ART，安卓 16 这条路可行。** 原版 `app_process64 --zygote` 完整启动，并按请求孵化应用进程。应用进程走到 `ActivityThread` 前打开 `/dev/binder` 失败，这是下一步。

| 项目 | 结果 |
|---|---|
| 启动到接受请求 | 约 1.7 秒，其中完整预加载 0.7 秒 |
| 从请求到子进程进入框架代码 | 约 60 毫秒 |
| 连续孵化 3 个应用 | 约 0.25 秒，zygote 不受影响 |

**测试**（都在 `regress.ps1` 第 4 步）
- `ZygoteTest.java` + `zygotetest.c`：ART 按 zygote 的流程 fork，子进程继续跑 Java、GC、JIT、新线程、空指针异常；4 个子进程并行。
- `zygote-init.c`：代替 init 做 zygote 需要的事（类路径、目录、套接字、标准输入输出接 `/dev/null`），`zygote-init ask ...` 代替 system_server 发请求。

**为此补的东西**
- `linux_android.inc`：会话启动时由 `build.prop` 生成属性区 `/dev/__properties__`。目前只读，`setprop` 还不行（需要 property_service）。
- 解包脚本现在解出全部 36 个 APEX（以前 8 个），`ld.config` 改为所有库都在默认命名空间，否则每个命名空间会各自加载一份 libc。
- 大块 `mprotect`：以前把 512 MB 的堆设为不可访问时会整块提交内存，之后每写一页触发一次异常，fork 后的子进程因此慢 25 倍（6.4 秒降到 0.27 秒）。
- `mremap` 支持 `MREMAP_DONTUNMAP`，大块只搬有内容的部分（CMC 垃圾回收搬整个堆）。
- `SO_PEERCRED` 是真实身份（zygote 只接受 uid 1000）；`getsockname` 返回 AF_UNIX 路径；`waitid`；`mount`/`unshare` 直接成功；`PR_CAPBSET_READ` 有边界；`/sys/fs/cgroup` 的控制文件可写但不起作用。
- 命令行参数在栈上按 Linux 的顺序连续排列（zygote 会改写自己的名字）。

**注意**
- 启动参数必须带 `-Xgc:CMC`：官方启动镜像是按它编译的，不带就用不上镜像。内核没有 `userfaultfd` 时它退回"停顿压缩"，目前每次停 10–20 毫秒。
- 内存偏大：zygote 实占约 500 MB，提交量约 750 MB。原因之一是文件映射都读成私有副本（框架和启动镜像也是）。子进程与它共享实际内存，但 Windows 会给每个子进程再记一份提交量，应用一多可能先用完提交上限。可改为真正的文件映射（只读、写时复制）。
- 日志里 `libc failed to set pipe buffer size`、`cutils-trace Error opening trace file`、`Aconfig...` 都无害。

**下一步：binder**
- wkernel 有 Rust 实现（`native/src/wkernel/binder.rs`，单进程内），x86dbt 每个客体进程是独立的 Windows 进程，需要跨进程的版本。
- 顺序：binder → `servicemanager` → `system_server` → 画面、输入、声音。

## M3.67 安卓 16：跨进程 binder（2026-12-24）

**结论：原版 `servicemanager`、`service`、`libbinder` 能在我们的 binder 上互相调用。** zygote 孵化的应用跑到 `ActivityThread.attach`，向 `servicemanager` 要活动管理服务，得到"没有"后退出，因为 `system_server` 还没启动。

**做法**（`linux_binder.inc`，规则照 Linux 的 `binder.c`）
- 会话的第一个进程当驱动，保存所有节点、引用、事务和缓冲区。每个客体线程一条管道，每次打开设备另有一条管道，断开即表示进程死亡。
- 接收方映射的是一块共享内存，驱动用 `ReadProcessMemory` 直接从发送方读入，数据只复制一次。
- 文件描述符：文件、管道、memfd 的句柄经驱动转交；套接字按编号转交引用。eventfd、epoll、timerfd 不能传。
- `poll` 用事件通知，空闲时不轮询驱动。
- 坑：线程只有在进来时手上没有自己的事，才能取整个进程的活。否则死亡通知会被普通线程取走，随它退出而丢失。

**测试**：`test-binder.c`（19 项，用安卓自己的 `libbinder_ndk`）：嵌套回调、单向调用保序、传管道和共享内存、400 KB 数据、数据过大报错、并发、引用计数、死亡通知。连跑 10 次（含三路并行）全过。

**性能**：驱动一次往返约 20 微秒，一次完整调用约 150–320 微秒，主要是线程唤醒。以后可以改成共享内存加事件，省掉管道。

**同时补的**
- `setprop`：连接 `/dev/socket/property_service` 时由 `set_property()` 直接改共享的属性区，等待属性的进程会被唤醒。`ctl.*` 只当作成功，不会真的启停服务。
- `timerfd`；宽容模式的 SELinux 文件（`selinux_file`）；`/dev/binder`、`hwbinder`、`vndbinder`。

**还没有**
- `BC_TRANSACTION_SG` 的缓冲区对象（`PTR`/`FDA`，HIDL 用），冻结通知，单向调用刷屏检测。
- 用 `sendmsg` 在 AF_UNIX 套接字上传文件描述符（zygote 与 system_server 之间也用到），可复用 `pack_fd`/`unpack_fd`。

**下一步**：降内存（已完成，见 M3.68），再启动 `system_server`。

## M3.68 x86dbt 降内存（2026-12-24）

| | 之前 | 现在 |
|---|---|---|
| zygote 提交量 | 751 MB | 259 MB |
| zygote 实占 | 503 MB | 232 MB（其中约 67 MB 与其他进程共用） |
| 空 shell 提交量 | 176 MB | 31 MB |

**改了什么**
- 系统文件（`/system`、`/apex`、`/usr` 下的私有映射）是真正的文件映射，写时复制，所有进程共用（`map_file_view`）。
  - 用"占位符"（`VirtualAlloc2`、`MapViewOfFile3`）可以按 4 KB 对齐，普通映射只能按 64 KB。克隆进程会继承这些映射，包括改过的页。
  - 可写的大映射先设成只读，写到时才按 64 KB 开启写时复制，因为 Windows 给所有可写页预留提交量。
  - 其他路径的文件仍读成私有副本：Windows 不允许缩短正在映射的文件，而程序会这样改自己的文件。
  - 坑：把预留退回占位符时 `VirtualFree` 必须给出完整大小，给 0 会失败。
- 代码缓存：附近没有空地址时，以前每翻译一块就新开一个 256 KB 的区，一个空 shell 开了 632 个。现在在大块预留旁边留出位置，实在没有就用远处已有的区。
- `madvise(DONTNEED)`：64 KB 以上改为退还再申请，不再逐页写零。别的线程正好访问时会等它完成（`g_renew_mu`）。
- 设为不可访问的大块内存：用 `MEM_WRITE_WATCH` 找出从没写过的页退还。

**还剩的大头**（zygote）：翻译器自己的数据约 50 MB（`g_host_blocks` 等，约 10 万个代码块），启动镜像解压后的数据约 40 MB，翻译后的代码约 25 MB。

**下一步**：启动 `system_server`。

## M3.69 安卓 16 进桌面：方案（2026-12-24，进行中）

**目标（用户用 /goal 设定）：安卓 16 主界面出现，Launcher3 正常工作。** 镜像里的桌面是 `/system_ext/priv-app/NexusLauncherRelease`，即谷歌版 Launcher3（包名 `com.google.android.apps.nexuslauncher`，类名仍是 `com.android.launcher3.*`）。用户同意额度快用完时自己定计划任务续跑。

**路线：原版 `system_server` + 原版 SurfaceFlinger + 原版 HAL 服务，我们只模拟内核设备。** 不沿用安卓 11 那套自写的假系统服务。

1. **分区**：完整镜像在 `D:\claude-work\sysimg36full\system.img`（从 `E:\DevTools\dl\sysimg36\x86_64-36.1_r04.zip` 解出，内含 system、system_ext、product、vendor）。`extract-android16-rootfs.py --system-img <它>` 会解出全部分区，跳过大应用。
2. **3D**：客体 Vulkan 驱动 `vulkan.x86dbt.so` 只做转发，由 SwiftShader（`vk_swiftshader.dll`）执行；安卓自带的 ANGLE 在它上面提供 GLES。
   - 已验证：SwiftShader 在克隆进程里正常，条件是 fork 之前就 `LoadLibrary`（克隆进程里加载 DLL 会失败）。`VK_EXT_external_memory_host` 可以直接画进指定内存，行距等于宽×4。
   - 已验证不行：克隆进程里 D3D11（硬件和 WARP）都返回 `8000ffff`；ANGLE 的 Windows 版要注册窗口类，也不行。
   - csrss 的共享只读区（`0x7ff4…`）不会被克隆继承，需要时可以在 fork 前存一份、子进程按原地址补回。
3. **缓冲区**：原版 `allocator-service.minigbm` + `mapper.minigbm`。minigbm 自带"哑缓冲"后端（驱动名如 `evdi`、`vkms`），模拟 `/dev/dri` 的 `CREATE_DUMB/MAP_DUMB/PRIME_*` 即可，缓冲就是 memfd。
4. **合成**：原版 `composer3-service.ranchu` 的 guest 模式（CPU 合成），通过 DRM 原子提交送显，由会话的第一个进程开 Windows 窗口显示。
5. **启动**：把 `zygote-init.c` 扩成小 init，按需启动各服务；`ctl.start` 要转给它。
6. **输入**：模拟 `/dev/input/event0`。

**进度（05:35）：开机动画正常显示。** 原版 `surfaceflinger`、`allocator-service.minigbm`、`composer3-service.ranchu`、`bootanimation` 都在跑。
- 文件：`linux_drm.inc`（`/dev/dri/card0` 报名 `virtio_gpu`，`renderD128` 报名 `vkms`；窗口在辅助进程 `dbt.exe --display`）、`linux_vulkan.inc`、`vulkan-icd.c` + `gen_vulkan_icd.py`（客体驱动 `/vendor/lib64/hw/vulkan.x86dbt.so`）、`android-init.c`（小 init，解析原版 `.rc`，用法：`android-init <服务名>... wait:<属性>`）。
- `vk_swiftshader.dll` 要放在 `dbt.exe` 旁边，目前从本机 Chrome 目录复制，不能随项目分发。
- 环境变量 `X86DBT_SHOT=<文件.bmp>`：不开窗口，把画面存成文件，调试用。
- 坑：minigbm 把行宽对齐到 64 像素，SwiftShader 不支持，所以从 binder 里的 `allocate2` 请求取真实宽度（`note_buffer_width`）；合成器要用 `ro.vendor.hwcomposer.mode=client`；栅栏必须是真的文件描述符，不能给 -1；`vkBindImageMemory2` 会带 `VkNativeBufferANDROID`。
- 自定义系统调用：`0x7747` 调 Vulkan，`0x7748` 查函数，`0x7749` 取下一条 `ctl.*` 请求，`0x774A` 建栅栏。

**下一步（从这里接着做）：`system_server`**
- 第一次试跑：`android-init servicemanager wait:servicemanager.ready vendor.graphics.allocator vendor.hwcomposer-3 surfaceflinger installd zygote`。`system_server` 已进入 `SystemServer`，45 秒内走到 `ReadingSystemConfig`。日志存在 `D:\claude-work\ss-first.txt`。
- 第一个障碍：`installd` 一启动就空指针崩溃（SIGSEGV，地址 0），`system_server` 会等它。
- 预计之后还要：`keystore2`、`apexd`（或替身）、`vold`、`netd`、`statsd`、`suspend_control`、health HAL、`audioserver`、`idmap2d` 等，按日志里"Waited for service"逐个补。
- 会话临时目录 `D:\claude-work\temp\claude\s\087324269232\scratchpad` 里的脚本：`b.sh` 编译 dbt.exe，`ai.sh` 编译 android-init，`icd.sh` 编译 Vulkan 驱动，`lc.sh` 重写 ld.config，`sf.sh` 只跑图形，`ss.sh <秒>` 跑整个系统（日志 `ss.txt`，画面 `shot.bmp`），`png.py` 转 PNG。
- 还没回归：图形这批改动之后只跑过 binder 测试，完整的 `regress.ps1 -Busy` 要补跑。

**进度（05:45）：`system_server` 开始启动服务，卡在等 `apexservice`。**
- `installd` 已能启动（原因是缺 `/init.environ.rc` 里的环境变量，`android-init` 现在会读它）。
- ashmem 已实现：memfd 支持 ashmem 的控制命令，`sys.use_memfd=true`，另加 `/dev/ashmem*` 和 `boot_id`。
- `system_server` 过了 `InitializeProtoLog`、`PlatformCompat`，停在 `ApexManagerTiming getActiveApexInfos_noCache`，等 `apexservice`。原版 `apexd` 要 loop/device-mapper 设备；先试它能否直接注册服务，不行就写一个替身服务，按已解包的 `/apex/*` 回答，并生成 `/apex/apex-info-list.xml`（现在没有）。
- 日志里大量 `Unknown class service_manager`：SELinux 类映射缺这一项（`/sys/fs/selinux/class/`），只是刷屏，但应补上。
- 45 至 60 秒的整机试跑：`ss.sh 60`。图形批次之后完整回归仍未跑。

**进度（05:55）：`apexservice` 解决，`system_server` 走到 `PackageManagerService` 首次扫描。**
- 原版 `apexd` 能用：它是按需服务，没人用就退出；`android-init` 现在处理 `ctl.interface_start`，有人等哪个接口就启动 `.rc` 里声明它的服务。
- 整机启动列表（`D:\claude-work\ss.sh`）：servicemanager、allocator、hwcomposer-3、surfaceflinger、system_suspend、light、health、keymint、sensors、keystore2、gatekeeperd、vold、netd、gpu、idmap2d、installd、zygote。
- 仍崩溃：`netd`（要 `/sys/fs/bpf/netd_shared/*`，即 eBPF）、`vendor.sensors-hal-multihal`（要模拟器的 qemu 管道）。前者 `system_server` 的网络服务会等，要做替身或模拟 bpf；后者可不启动。
- fs-verity 的 ioctl 返回"不支持"，只是警告。

**进度（06:00）：`system_server` 在包管理里卡死，不是慢。**
- 最后的日志是 `LegacyAppOpStateParser No existing app ops`，之后 `system_server`（48 线程、410 MB）CPU 为 0；看门狗 15 秒后报 `Blocked in handler on main thread`。
- 找卡点：`D:\claude-work\sst.sh 130` 带跟踪运行，结果在会话临时目录的 `sst.txt`；`lastcalls.py` 列出每个线程停在哪个系统调用。嫌疑：第二次等 `apexservice`（它这时正在退出）、并行解析 APK 的线程。
- 要 Java 栈得有 `tombstoned`，它需要 `AF_UNIX` 的 `SEQPACKET`（现在 `linux_net.inc` 的 `case 41` 在安卓下对非流式套接字返回"没有这个调用"）和 `SCM_RIGHTS`。`socketpair` 目前不分类型，一律按字节流处理，消息边界会丢；输入通道 `InputChannel` 用的就是 `SEQPACKET`，做触控之前必须修。
- `android-init` 新增 `sh:<命令>`：与服务并行跑一条命令，调试用，例如 `sh:sleep 45; kill -3 $(pidof system_server)`。

**进度（06:10）：本地套接字支持 `SEQPACKET` 和 `SCM_RIGHTS`**（`linux_net.inc` 的 `Channel`，测试 `test-unix.c`，编到 `/data/local/tmp/test-unix`）。
- 测试只剩一处失败：memfd 先用 `write` 写过、没有 `mmap`，再传给别的进程，内容丢失。`pack_fd`（`linux_binder.inc`）此时新建了共享段，但旧内容在别处，要先看 `dbt.cpp` 2079、2128、2243 行 memfd 的读写，再把内容拷进去。binder 测试全过；`test-unix` 还没加进 `build.ps1` 和 `regress.ps1`。
- 下一步：用 `tombstoned`（已在 `ss.sh` 里）取 `system_server` 的 Java 栈：`X='sh:sleep 45; kill -3 $(pidof system_server); sleep 8; cat /data/anr/trace_*' bash ss.sh 62`。
- 已知：跟踪运行里主线程每秒醒一次又继续等（Java 的 `wait(超时)`），第一个 `system_server` 最后退出，zygote 重启了整套服务，像是看门狗所为。

**进度（06:20）：包管理的"卡死"已解决，下一个障碍是 APEX 列表为空。**
- 原因：`ro.cp_system_other_odex` 应由 system_ext 的 0 覆盖 system 的 1（`write_properties` 原来是先到先得，已改成后面的分区覆盖前面的），否则等 `sys.cppreopt=finished` 100 秒。
- memfd 的 `pread/pwrite/readv/writev` 和 `ftruncate` 保留内容已补，`test-unix` 全过；`tombstoned` 能用，可以取 Java 栈：`X='sh:sleep 42; for p in $(ps -A -o PID,NAME | grep app_process | while read a b; do echo $a; done); do kill -3 $p; done; sleep 9; cat /data/anr/trace_*' bash ss.sh 62`。
- 现在：`PackageManagerService` 抛 `There must be exactly one permissions manager; found []`。推测（未验证）：权限控制器在 `com.android.permission` 这个 APEX 里，而原版 `apexd` 没有激活任何 APEX，返回空列表，所以 `/apex/*/priv-app` 没被扫描。办法：写替身 `apexservice`，按 `/apex/*/apex_manifest.pb` 回答 `getActivePackages`/`getAllPackages`，并生成 `/apex/apex-info-list.xml`。
- `bpf.progs_loaded=1` 试过，会让 `gpuservice` 崩溃，已撤回。`dbt.exe` 需要用 `b.sh` 重编。

**里程碑（12-24 11:51）：安卓 16 主界面（Launcher3）显示出来了。** 开机约 1 分钟；截图 `D:\claude-work\launcher-first.png`。脚本备份在 `D:\claude-work\x86dbt-scripts`：`bg.sh <秒>` 开机并每 10 秒截图（确认没有别的会话在跑），`st.sh` 看进度，`ss.sh` 是完整的服务列表，`wipe.sh` 清 `/data`，`cr.sh <秒> <进程>` 取原生崩溃栈，`sym2.py` 解析符号，`mem.ps1`/`memlog.ps1` 看内存。
- 内存回收器：没有 `userfaultfd` 时 ART 的 CMC 会写坏堆，所以用 `odrefresh --compile` 重编译成 CC（`od.sh`，约 5 分钟，产物在 `/data/misc/apexdata/com.android.art`，清 `/data` 时不能删）。
- 新增：`linux_bpf.inc`（BPF 映射表，程序只登记不执行）、`linux_input.inc`（触摸屏和键盘）、`apex-service.c`（代替 `apexd`）、`iptables-restore.c`（替身）、`x86dbt.rc`；`linux_net.inc` 里有 netlink 应答、抽象套接字名、`SCM_RIGHTS`；`linux_binder.inc` 支持 HIDL 的散布缓冲。
- 缺硬件的服务由 `tools/extract-android16-rootfs.py` 的 `drop_missing_hardware` 去掉清单。
- 内存：整套约 6 至 7 GB 提交量（8 GB 内存的机器很紧）。首进程的 `memory_guard` 在剩余不足 1.5 GB 时让 Windows 扩容页面文件，实在不够就结束会话。**同一时间只能跑一套。**
- 小块内存不能"用到才提交"：缺页时 Windows 会往客体栈顶下方写异常记录，破坏 System V 的红区。
- 用户解锁要靠干净的 `/data`：首次开机中途崩溃会留下半套锁屏密钥，之后永远解不开，这时用 `wipe.sh`。
- 已知问题：偶尔开机卡在 `StartAudioService`（音频硬件服务没注册上）；权限控制器偶发段错误（地址 1）；图形是纯软件渲染。

**目标达成（12-24 12:20）：窗口里用鼠标操作 Launcher3。** 启动：`experiments\x86dbt\android.ps1`（约 1 分钟；鼠标当手指，滚轮滚动，右键或 Esc 返回，中键回桌面，关窗口就结束）。截图 `D:\claude-work\win.png`。
- 开机后 `android-init` 会自动：标记设备已完成设置（否则 HOME 键和设置都不理人）、关锁屏、报告满电（否则熄屏）、停用 9 个用不上的应用、让 SurfaceFlinger 自己合成全部图层（`1008`，否则合成器只输出最上面一层）。
- 首次开机仍会出现锁屏一次，第二次起没有。
- 换过 `/data` 或重新解包之后，要装入 `/vendor/bin/x86dbt-apexd`、`x86dbt.rc`、Vulkan 驱动、`iptables-restore`，并跑一次 `odrefresh`：现在靠 `x86dbt-scripts` 里的 `vs.sh`、`icd.sh`、`ai.sh`、`lc.sh`、`od.sh`，还没有合成一个安装脚本。
- 接下来可做：每个应用约 350 MB 提交量，要继续压；接显卡；装第三方 APK 并试 arm64 转译；联网（DNS 走 netd）；偶发的 `StartAudioService` 卡住。

### M3.70 硬件图形加速（12-24 用户要求）

**现状（已实测）：** 这台机器是 VMware 虚拟机，显卡是 `VMware SVGA 3D`。D3D11 硬件设备可用，功能级别 11_0；**没有任何 Vulkan 驱动**（`vkCreateInstance` 返回 -9）。克隆出来的进程不能用 D3D11（`8000ffff`），必须由普通的辅助进程来画。
**所以不走 Vulkan，走 GLES：**
1. 辅助进程（现有的 `dbt.exe --display`）加载 Windows 版 ANGLE（`libEGL.dll`、`libGLESv2.dll`，后端 D3D11，本机 Electron 类程序自带，只供开发用，分发时要自己编译）。
2. 客体装一套自己的 `libEGL`/`libGLESv2` 驱动（`ro.hardware.egl=x86dbt`），把调用编成命令流，经共享内存环形缓冲送给辅助进程，每个客体线程一条，需要返回值的调用才同步等待。函数表可以像 `gen_vulkan_icd.py` 那样从头文件生成。
3. 图形缓冲：先用 minigbm 的共享段（辅助进程上传、回读），跑通后改成辅助进程里的 D3D 纹理，跨进程只传编号，避免拷贝。
4. SurfaceFlinger 的 RenderEngine 和应用的 HWUI 都用 `skiagl`，最后一帧由辅助进程直接显示，不再经过 GDI。
**先做的验证（决定值不值得做）：** 在普通进程里用 ANGLE/D3D11 跑一段类似桌面的负载（大图模糊、多层混合，720x1280），和 SwiftShader 比帧时间。虚拟显卡不一定快很多。
镜像里自带 gfxstream 的客体端（`libGLESv2_enc.so`、`libEGL_emulation.so`），但它要模拟器的宿主库配合，本机没装模拟器；要用得先问用户能否下载。

### M3.71 内存优化（12-24 用户要求：安卓能在 4 GB 设备上跑，我们为什么这么吃内存）

**基线（开机到桌面，约 48 个进程）：** 提交量合计约 9.6 至 10 GB；开机前后空闲物理内存从约 3.6 GB 降到约 0.4 GB。
**原因（zygote 和应用进程实测）：**
1. Linux 只算碰过的页，Windows 一申请就全额计入。zygote 私有内存约 290 MB，其中约 120 至 150 MB 从没碰过。
2. 分叉：Linux 的写时复制页只算一份，Windows 给每个克隆按可写私有内存全额计提交量（物理上仍共享）。约 15 个应用进程乘以每个 300 MB 以上，是最大的一块。
3. 翻译出来的代码和元数据每进程一份，这是真占物理内存的。
4. 约 30 个原生服务，每个 35 至 50 MB。
5. SwiftShader 在每个有界面的进程里各跑一份；图形转发（M3.70）会顺带去掉。
**做法，按收益排：**
- 分叉前让 zygote 把没碰过的大块退回"只保留不提交"，需要时再提交。前提是解决红区问题：缺页时 Windows 把异常记录写在客体 rsp 下方，会破坏 System V 的 128 字节红区。先想办法让翻译后的代码不怕这个，再放开门槛（现在 `LAZY_MIN` 是 256 MB）。
- 原生服务：主线程栈 8 MB 全提交、固定缓冲等逐项减；能不启动的不启动。
- 应用：低内存参数（`ro.config.low_ram` 之类）逐个试，`max_cached_processes=4` 要核实是否生效。
- 目标：提交量 5 GB 以内，物理内存 2 GB 左右。是目标，不是已证实能到。

**安排（12-24 中午）：** 用户今晚会给出连接宿主机或物理机的通道和调试方法，有老的 Intel 核显机器和新的 NVIDIA 机器各一台。所以 M3.70 等真显卡到位再做：先在 NVIDIA 上开发，再到 Intel 核显上验证兼容和性能。两台都要先确认 Vulkan 版本和 `VK_EXT_external_memory_host`，以及克隆进程里能不能直接用真显卡的 Vulkan 驱动（D3D11 不行，Vulkan 没试过），再决定转发 Vulkan 还是 GLES。在那之前先做 M3.71。

### M3.72 显卡加速（D3D11）已接通，60 帧（12-24 下午）

**用户决定：** 先走 D3D11（虚拟机里就能测），再做 Vulkan；老的 Intel 核显机器装的是 Debian，不是 Windows。
**验证（720x1280，桌面类负载）：** 带模糊的一帧含读回：SwiftShader 34.6 ms，D3D11 2.5 ms；每帧 CPU 时间 198 ms 对 0.6 ms。
**结构：**
- 客体驱动 `/vendor/lib64/egl/libGLES_x86dbt.so`（`gl-driver.c` + 生成的 `out/gl-driver.inc`）：每个客体线程一条 256 KB 命令环（`gl-protocol.h`），大块数据由辅助进程直接读写客体内存。
- 宿主端 `linux_gl.inc`（在 `dbt.exe --display` 里）+ 生成的 `out/gl-host.inc`：每条环一个线程，用 ANGLE 的 D3D11 后端执行。ANGLE 不支持多线程同时各用一个上下文，所以轮流执行（`GlTurn`），换线程时重新绑定。
- `gen_gl.py` 从 NDK 头文件生成两端。系统调用 0x774B 至 0x774E。
- 图形缓冲就是 D3D 纹理，按 dmabuf 的编号在进程间识别；只有 usage 带 CPU 读写的才和共享内存同步。窗口也由 ANGLE 直接画，不走 GDI。
- 窗口表面：先画在自己的画布上，提交时翻转拷进窗口的缓冲（ANGLE 的 pbuffer 行序与安卓相反）。缓冲到提交时才取，早取会把帧率压到 30。
- 着色器缓存 `out/gl-cache.bin`。ANGLE 的三个 DLL 放在 `dbt.exe` 旁边（开发时从本机的 Electron 程序复制，**分发时要自己编译**）。没有这些 DLL 或设 `X86DBT_GL=0` 就退回 SwiftShader。
- 调试：`X86DBT_GLSTAT=1` 每秒打印各函数耗时；`X86DBT_PROPS="名=值;名=值"` 改属性。
**一起修掉的问题：**
1. **等待和定时太粗**：`eventfd` 靠每 5 至 15 ms 看一眼，`timerfd`、`nanosleep` 只有 15.6 ms 精度。现在有登记等待者、可打断的套接字等待（AFD poll）和高精度定时器。消息循环唤醒从平均 10.5 ms 降到 0.04 ms。测试 `test-wait.c`。
2. **分叉后唤醒丢失**：父进程线程正在等堆锁或 futex 时被复制，等待名单跟着进了子进程，之后的唤醒发给了不存在的线程。表现为某个服务起不来、开机卡住（现场看到振动服务的进程卡在堆锁上）。`forget_waiters()` 在子进程里清空。单独的压力测试没有复现过旧问题，靠多次开机观察。
3. `far jump pad out of space` 会让整个进程退出（系统服务因此重启过一次）：跳板按目标复用，满了就不直连。
**效果（设置里来回滚动）：** 帧时间中位数 40 ms 降到 5 ms，卡顿帧约 50% 降到 2%，合成器漏帧 62 降到 0。抽屉（带模糊）用 CPU 画时是 81 ms。
**还没做：** GLES 3.1（本机 D3D11 功能级别只给 3.0）、YUV 缓冲（视频）、GLES 1、EGL 色彩空间；Vulkan 应用仍用 SwiftShader。内存还没降（M3.71）。

### M3.73 内存：提交量 9.4 GB 降到 3.9 GB（12-24 下午）

开机到桌面、约 50 个进程，同样的测法（`mm.sh`）：

| 步骤 | 总提交量 | 普通应用 | 系统服务进程 |
|---|---|---|---|
| 开始 | 9.4 GB | 约 350 MB | 1520 MB |
| 跳转表改为每进程一张 | 8.3 GB | 约 330 MB | 1180 MB |
| 内存用到才提交 | 5.7 GB | 约 215 MB | 907 MB |
| 登记信息和出口代码压缩 | **3.9 GB** | **约 145 MB** | **626 MB** |

**做法：**
1. **跳转表**（`g_table`）：原来每个线程 1 MB，并且每次代码失效都要扫所有线程的表。现在每进程一张 512 KB，表项是翻译块地址，块前 8 字节是客体地址，所以单次写入就是原子的。
2. **按需提交**（`linux_pager.inc`）：第一个进程是其他所有进程的调试方。缺页时 Windows 先通知调试方，此时还没往程序的栈上写异常记录，所以不破坏 System V 红区。补上内存（一次 64 KB）后程序毫无察觉。实测每次约 60 微秒，4096 次红区零损坏。128 KB 以上的私有匿名内存都这样处理（`lazy_min()`），`madvise(DONTNEED)` 直接退还内存。
   - 子进程自动继承调试方；`NtDebugActiveProcess` 返回"已有调试方"是正常的。
   - 新进程启动时 ntdll 会触发一次断点，要放行；关闭无效句柄在有调试方时会抛异常，也要放行。
   - 其他异常转给进程自己前，先确保栈下方有内存，否则 Windows 写不下异常记录会直接结束进程。
   - `X86DBT_PAGER=0` 关闭，`=2` 打印所有事件。只用于安卓；第一个进程自己不受益。
3. **翻译块登记信息**：`BlockHead` 和指令对应表放在代码旁边，`BlockSet` 是只存地址的哈希表。出口代码 98 字节降到 33 字节，只有一个目标的间接跳转只留 1 个比较槽。同一程序的翻译结果 1.89 MB 降到 1.10 MB，翻译快 38%。
4. 去掉没人用的影子返回栈内存；安卓主线程栈 8 MB 改 2 MB。
**调试工具：** `/proc/<pid>/maps` 能看别的进程，匿名内存有名字；`lab.py <winpid> <maps 文件>` 按名字统计提交量和实际内存。`up.sh`、`g.sh "命令"` 可以往运行中的安卓发命令。
**还可以做：** 母进程翻译好的代码让子进程共享；boot.art 约 32 MB 每个应用按全额计；原生服务继续精简。

**同一天又修的两个偶发问题：**
- `FUTEX_LOCK_PI` 一族原来没实现却返回成功，两个线程会同时拿到同一把锁。音频服务用的就是这种锁，这才是 `StartAudioService` 偶发卡死的原因。测试在 `test-wait.c`，旧版必现。
- 低 4 GB 的建议地址小于 256 MB 时被忽略，ART 就一页一页地试，表现为 dex2oat 卡死（起点是随机的，约四分之一概率）。
- 修后连续开机 8 次全部成功（`boots.sh 8`），回归全过。

### M3.74 内存继续降，目标空载 2 GB（12-24 下午，用户："试试吧"）

**用户要求：桌面体验不应该杀后台应用。** 所以 `max_cached_processes 4` 和"开机后 `am kill-all`"都撤掉了，只有 Windows 内存真的紧张时才该回收（还没做，见下）。
**量法改了：** 共享内存不算在任何一个进程头上，所以现在看整台电脑在启动前后的差值（`base.ps1` 记启动前，`mem.ps1` 报差值），不能只加各进程的私有内存。旧数字（9.4、3.9 GB）是各进程之和，按新量法 3.9 GB 对应 4.3 GB。
**做了什么：**
1. `share_memory()`（`linux_mem.inc`）：zygote 第一次分叉前，把已有内存（含翻译好的代码，共约 95 MB）搬进一个共享段，所有进程只读映射。写到哪里，调试方就把那 16 KB 改成写时复制。Windows 只对改成写时复制的部分计提交量（用小程序验证过）。`X86DBT_SHARE=0` 关闭，`=1` 打印。
   - 翻译过代码的页要从调试方的名单里拿掉（`protect_code_page`），否则改代码时我们不知道。
2. 文件映射：`/system_ext`、`/product`、`/vendor` 和 ART 输出也直接映射文件。其他文件只给非零内容分配内存（`load_sparse`）；应用搜索的索引原来白占约 240 MB。
3. 图形缓冲的段用 `SEC_RESERVE`，CPU 要用才提交。主线程栈用到才提交。按需提交的门槛降到 32 KB（`X86DBT_LAZY` 可调，单位 KB）。
**一起修的旧问题：**
- **开机时快时慢（16 或 44 秒）：** 关闭 binder 描述符时要叫醒在驱动里等的线程（`binder_flush`），开机动画靠它退出；否则系统等满 30 秒超时。
- **罕见卡死：** 分叉后堆锁丢唤醒，`WakeByAddressAll` 清不干净旧等待名单。独立测试 `clone-lock-test.cpp`：不处理 20/20 卡死，旧修法 6/40，现在 0/40。做法是让这些锁在克隆进程里长时间自旋，不进等待名单。
**还没做：** 把 Windows 的真实内存压力告诉安卓（现在 PSI 是固定的"没有压力"），这样 lmkd 才会在需要时回收后台应用。

### M4.0 桌面体验（12-24 用户定的下一步，M3.74 复查通过并提交后开始）

**用户原话：** "后面可以开始做桌面体验适配了 比如直接用Windows输入法 多窗口适配 三大金刚键适配这样的 包括launcher常驻模式和后台模式（如果后台模式只提供apk运行框架能否更精简？这个后面再做 先做桌面体验）"
**顺序（先做桌面体验，后台模式的精简放最后）：**
1. **三大键**（返回、桌面、最近任务）：放到 Windows 窗口上，并配键盘快捷键；安卓自己的导航条隐藏。现有：右键或 Esc 返回，中键回桌面。
2. **Windows 输入法**：客体装一个很小的 `InputMethodService`，窗口把输入法组好的文字交给它提交；它报告光标位置，候选框才能跟着光标走。
3. **多窗口**：每个安卓应用一个 Windows 窗口。设想是每个窗口一块虚拟显示屏，由系统权限的常驻小程序（`app_process` 运行，不用装）创建；画面本来就是显卡纹理，辅助进程可以直接显示；触摸和按键按显示屏编号送；窗口改大小就改虚拟屏大小。未验证。
4. **两种模式：** launcher 常驻（像现在，有安卓桌面）和后台模式（没有安卓桌面，只有应用窗口）。后台模式能否更精简，后面再做。

### M4.1 安装和运行第三方 APK（12-24 傍晚）

**复查结论（M3.74）：** 连续开机 25 次全部成功（15 至 18 秒），4 次测量 0 漏帧，回归全过。空载（保留后台应用）：提交量 2.6 至 2.7 GB，物理内存 1.6 至 1.8 GB。
**拖放安装：** APK 拖到窗口上即安装（`linux_desktop.inc`，复制到 `/data/local/tmp/install/<n>.apk`，由 `android-init.c` 执行 `pm install`，结果写回 `<n>.txt`）。**还没用鼠标真的拖过。** 命令行测试用 `app.sh <名字>`（安装、启动、截图）。
**实测（`example-apk`，只读取，复制到 `/data/local/tmp/a/`）：**

| 应用 | 结果 |
|---|---|
| LibChecker、Activity Manager | 正常 |
| MT 管理器 | 打开到许可协议（没有替用户点同意） |
| Breezy Weather（只有 arm64） | 正常，首次启动 7 秒 |
| Termux | 解压完成，缺伪终端 `/dev/ptmx`，崩溃 |
| PiliPlus（arm64，Flutter） | 不崩溃，停在启动图，在大量翻译代码，未查完 |
| 网易云音乐 | 加载自带的加固保护库后退出。按用户规则不分析加固 |
| DevCheck | 文件本身缺少分包，装不了 |

**为此修的问题：** 目录里有打开的文件时 Windows 不让改名，改为逐个移动（`move_dir`）；`/data/user/0` 现在是指向 `/data/data` 的链接（自动迁移旧数据）；一个映射跨多块预留区（`claim_placeholder`）；共享内存映射到不是 64 KB 对齐的地址（`map_section_at`，arm64 翻译需要）；两个线程同时写和执行同一页翻译代码时误判为非法访问（`on_fault`）。
**下一步：** 1) 伪终端；2) `/proc/<pid>/cmdline` 和 `ps` 应显示应用自己改过的进程名（现在都是 `app_process64`，国产应用常靠它判断进程）；3) PiliPlus；4) 联网；5) 然后按 M4.0 做三大键、Windows 输入法、多窗口、两种模式。

### M4.2 三大键、拖放安装、进程名（12-24 16:30，已实测）

- **三大键**：窗口下方一条栏（返回、桌面、最近任务），按住等于长按。快捷键：Esc 或 Alt+左 返回，Alt+Home 桌面，Alt+R 最近任务；鼠标右键返回、中键桌面仍可用。安卓自己的导航条用属性 `qemu.hw.mainkeys=1` 关掉。窗口分两层：外框类 `x86dbt`（标题、按键栏、接收拖放），画面是子窗口 `x86dbt-view`。代码在 `linux_desktop.inc`。
- **拖放安装**：用投递 `WM_DROPFILES` 的方式测通（LibChecker 装上，标题显示"已安装"）。没有用真鼠标拖过。
- **进程名**：`/proc/<pid>/cmdline` 读进程栈上的参数区，所以应用改名后 `ps` 和应用自己都能看到。
- `zygote-init.c`：有自己编译的启动镜像时不再指定 CMC（回归偶发 SIGSEGV 的原因；正式系统本来就用 CC）。
- 网易云音乐仍在自带的加固库加载后退出，不处理。
- 测试脚本：`wu.sh` 启动窗口版，`win.ps1 -nav 0/1/2` 按三大键，`-drop <文件>` 模拟拖放。
**下一步：Windows 输入法。**

### M4.3 和真机比对，补缺口（12-24 16:45，进行中）

**用户的办法：** 不分析加固壳，只比较我们和真机的区别，把真正缺的补上。山寨机都能跑网易云，所以不是"认证"问题。**不伪造机型或认证身份。**
- `tools/probe/probe.sh`（只读，按关键词滤掉序列号、地址、账号）在手机和我们这边各跑一次，`compare.py <phone.txt> <ours.txt>` 比较。我们的结果在 `D:\claude-work\ours.txt`；手机的等用户给（`D:\claude-work\phone.txt`）。
- 已发现的缺口：没有网络（NetworkAgent 0 个）；没有传感器；没有解码器（`media.c2`、`media.player` 没起）；`/proc` 缺三十多项（`self/limits`、`cgroup`、`mountinfo`、`oom_score_adj`、`environ`、`auxv`、`net/*`、`vmstat`、`sys/kernel/*` 等）；`/proc/self/maps` 没有偏移、设备号、inode；`/sys/class/*` 基本是空的。
- **WebView 已补**：提取脚本原来把 `/product/app` 几乎全跳过，现在留下 `WebViewGoogle` 和 `TrichromeLibrary` 并解压（`unpack_apps`），已放进当前 rootfs（来自 `D:\claude-work\sysimg36full\system.img`）。系统已认出 134 版。
- 有 WebView 后 zygote 会中止：`accept` 出来的连接 `getsockname` 必须返回监听方的路径，已修（`linux_net.inc`）。
- 网易云仍然退出。没有 WebView 之外的线索，继续补缺口。
- 开机不久量到 3.7 GB，是装着的 Breezy Weather（arm64）在后台更新，单它就 740 MB：Berberis 的 `memfd:child` 占 384 MB（写时复制的表，实际在内存 298 MB）。系统本身没变。**arm64 应用的这张表以后要省**；量空载内存前先卸载测试应用。
**下一步：** 1) 上面的内存；2) `/proc` 缺项和 maps 的偏移、inode；3) 联网（netd 的 DNS、ConnectivityService 要有一个网络）；4) 解码器服务；5) 传感器；6) Windows 输入法、多窗口、两种模式；7) 伪终端、PiliPlus、"文件"应用打不开内容。

**进度（12-24 17:00）：`/proc` 补齐**（`linux_procfs.inc`）：limits、cgroup、mountinfo、mounts、environ、auxv、oom_score_adj（可写，lmkd 能设优先级了）、sys/kernel、sys/vm、sys/fs、net/*（只有表头）、vmstat、swaps、devices 等；status 补全；maps 有偏移、设备号、inode，和 stat 一致。采集脚本里的缺项从三十多个降到 10 个。
- `X86DBT_MISSING=1` 打印没实现的系统调用。系统服务用到但缺的：27 mincore、222 timer_create（lmkd 的看门狗）、434 pidfd_open、448 process_mrelease、323 userfaultfd；54、55、49、51、44 是个别套接字种类。网易云启动后没有碰到新的未实现调用，它仍然退出。
- 主程序（ELF 加载器放的段）在 maps 里还没有名字，应该是 `/system/bin/app_process64`。
- **接着做：** 上面几个调用、主程序的 maps 名字、联网、解码器服务、传感器。

### M4.4 联网（12-24 17:00，已实测）

- 原来就能用 IP 连外网，缺的是 DNS 和"安卓认为有网络"。
- `dbt.exe` 启动时把 Windows 通外网的网卡的地址、网关、DNS 写进属性 `x86dbt.net.*`（`windows_network`，`linux_android.inc`；启动后网络变了不会更新）。
- 新的 Java 常驻程序 `desktop/src/x86dbt/Desktop.java`（`x86dbt-desktop.jar` 放 `/system/framework`，`x86dbt.rc` 里的服务 `x86dbt-desktop`，uid 1000，开机完成后由 `android-init` 启动），用 `NetworkAgent` 登记一个以太网。编译用的系统接口桩在 `desktop/stubs`。`desk.sh` 单独编译并安装它。以后多窗口、输入法也放这里。
- `captive_portal_mode 0`：不去连谷歌的检测网址，直接算可用。
- 结果：默认网络 100，状态 VALIDATED，`example.com` 解析并返回 HTTP 200。
- 没做：`eth0` 在 netlink、ioctl、`/proc/net` 里还不存在（`NetworkInterface` 枚举不到）；网络变化不跟踪；ICMP 套接字不支持（`ping`）。
- PiliPlus 仍停在启动图，网易云仍退出：都不只是网络问题。

### M4.5 音视频编解码，边沿触发的 epoll，CPU 时钟（12-24 17:20，已实测）

- 启动列表加了 `media.swcodec`、`mediaextractor`、`media`、`drm`。`cameraserver` 不启动：加上它的那次开机卡在动画（日志里反复等 `activity` 和 `sensor_privacy`），原因没查。
- 编解码器的缓冲区来自 `/dev/dma_heap/system`（`dma_heap_ioctl`，`linux_drm.inc`），以前没有，所以服务登记了、格式也列得出，但一用就失败（err 14）。**只看格式列表不算可用。**
- `CodecTest.java`（用 `app_process` 跑，类路径 `/data/local/tmp/codectest.jar`）解真实文件：3 秒 Vorbis、`screenrecord` 录的 45 帧 720×1280 H.264，都对。没有放进 `regress.ps1`（要整个安卓），`build.ps1` 也还不编译它。
- **修了联网带来的空转**：`netd` 的 `doh-handler` 开机后占十几秒 CPU。原因是 epoll 不认 `EPOLLET`，Rust 的 tokio/mio 都用它。现在 `EpollSet` 记下报告过的状态，程序读过或没写完之后才再报告（`edge_touch`、`EdgeGen`，`linux_net.inc`），宁可多报不漏报。测试在 `test-wait.c` 的 `edges()`。
- `CLOCK_PROCESS_CPUTIME_ID`、`CLOCK_THREAD_CPUTIME_ID` 以前返回墙上时间，现在是真的（`cpu_clock`）；`CLOCK_REALTIME_COARSE` 以前返回开机时间，也改了。
- **内存涨了**：空闲时少 2.06 GB 可用内存、多 3.21 GB 提交（M4.0 前后是 1.6–1.8 和 2.6–2.7）。多了四个媒体服务和 `x86dbt.desktop`（一个完整的 Java 进程）。可以试：媒体服务用到时再启动；`x86dbt.desktop` 从 zygote 分出来而不是 `app_process`。
- 网易云仍退出，系统记录的退出状态是 0；不是编解码的问题。
- `screenrecord` 给相对路径时，媒体扫描器会把整个 `/` 扫一遍（广播里的路径是空的）：测试时用绝对路径。

### M4.6 arm64 应用提速，应用数据不再丢失，WebView 孵化进程（12-24 18:45，已实测）

- **PiliPlus（Flutter，arm64）能用了**：以前一直停在启动图，其实是慢到走不完。安卓的 arm64 转译器每写一小段代码，我们就把整页已翻译的代码作废重译。现在作废的块先寄存（`g_parked`，带源代码的校验值），再用到时内容没变就直接取回（`take_back`）；间接跳转按目标页建索引（`g_page_pics`），不再每次扫全部；只清掉受影响的块。PiliPlus 启动中取回 137 万次、翻译 123 万块。同时修了一个竞态：查到译文和登记跳转之间代码被改写，会连到作废的译文。压力测试 `test-jit.c`。
- **应用数据以前每次开机都被清空**：我们不存文件属主，`installd` 认为数据目录坏了，删掉重建（日志 `trying to recover`，每次约 200 条）。现在属主存在 NTFS 扩展属性 `$LXUID`/`$LXGID`（`set_lx`、`do_chown`），新文件归创建者。旧数据由 `android-init` 按 `packages.list` 一次性补属主（标志：`/data/data` 的属主还是 0）。权限检查仍然不做。
- **WebView 孵化进程以前一启动就崩**：`/data/user/0` 改成链接后，它在自己的 tmpfs 里再建同名链接得到 EEXIST。挂载只是"假装成功"，所以 tmpfs 之下已有的同名目录、链接现在算建成（`under_tmpfs`）。
- 补了：`O_TMPFILE` 和对应的 `linkat`（没有它 `tombstoned` 一转储就退出，现在 `kill -3` 能得到 Java 线程栈，在 `/data/anr`）、本地数据报套接字（用只听本机的 UDP 实现）、`timer_create` 一族（`linux_timers.inc`）、`mincore`、`pidfd_open`、`pidfd_send_signal`、`process_mrelease`、`waitid(P_PIDFD)`。
- 诊断：`X86DBT_EXIT=1` 打印每个进程怎么结束、翻译了多少；`prof.sh <winpid> <秒>` 采样最忙的线程。
- 更正 M4.5：开机卡在动画未必是 `cameraserver`；18:32 那次是逐个重建应用数据太慢。
- **网易云**：自己在 `Thread-5` 里以退出码 28 结束，不是崩溃（以前记的"退出状态 0"是系统没收到，不对）。易盾官方文档说检测到环境异常可以配置为退出程序，没有公开退出码的含义。已排除：缺系统调用、网络、编解码、速度、WebView、文件属主。
- 还没解决：系统里应用的退出原因仍是 UNKNOWN；`setsockopt` 对日志套接字、`userfaultfd`、`settimeofday` 没实现；`mmap` 的程序本体在 maps 里没有名字。

### M4.7 和真机逐项对比：应用沙箱、`/proc`、`/sys`、网卡（12-24 19:20，已实测）

- **有真机可以对比了**：用户的手机（安卓 16，arm64），Termux 的 SSH，密钥登录，只读，不用 `su`（Termux 有 su 授权而网易云没有，和 root 有关的差异不作数）。`tools/probe/probe.sh`（总览）、`access.sh`（逐个路径：应用能不能看、列、读）、`compare.py`；我们这边要用 `asapp <uid>`（`asapp.c`，用应用的用户、组和 SELinux 标签运行程序）。
- **应用沙箱**（`linux_access.inc`）：以前任何应用都能读系统的一切。现在按真机的答案拒绝：大部分 `/proc/*`、`/sys/class/*`、列 `/`、`/dev`、`/system/bin` 等；别的用户的进程看不见（hidepid=2，组 3009 除外）。按 **SELinux 标签**（`untrusted_app` 等）而不是 uid 判断：孵化进程的子进程先换 uid 后换标签，中间还要用孵化进程的权限。标签存在 `ProcName::label`，`ps -Z` 可见。
- `/proc/self` 补齐：`mem`、`pagemap`（全零）、`smaps`、`smaps_rollup`、`fdinfo`、`ns`、`attr`、`sched`、`cpuset` 等；`status` 的字段和真机一样，信号掩码是真的；主程序和链接器在 `maps` 里有名字了。`/sys`：CPU 频率（来自 Windows）、拓扑、网卡、电源。
- 网卡枚举：netlink 的 `RTM_GETLINK`/`RTM_GETADDR` 和 `SIOCGIF*`，应用拿不到硬件地址，和真机一样。
- 根目录里真机都有的：`/sdcard`、`/storage/self/primary`、`/mnt/user/0`、`/cache`、`/odm`、`/oem`、`/dev/cpuset` 等，属主和权限照真机（`android-init.c`）。系统分区的文件默认 0644，程序 0755、组 shell。
- 扩展属性 `user.*` 存在 NTFS 的扩展属性里：`installd` 靠它记数据位置，没有时每次开机都"迁移"，会删数据。
- 系统如实自称 apk2win（以前带着谷歌模拟器的 `ro.kernel.qemu=1`、goldfish、品牌 google），`ro.debuggable=0`；`userdebug/dev-keys`、转译器、SELinux 未强制都照实保留。
- 应用的退出原因能记录了（`SIGCHLD` 带上子进程的用户和状态）。开机 14 秒。
- `X86DBT_MISSING=1` 还会列出被拒绝的调用（`refused:`）。整个系统只有十来种，没有一种来自网易云。
- **网易云**：主程序在 `maps` 里有名字之后，退出码从 28 变成 208（稳定），仍在一个后台线程里主动退出。

### M4.8 arm64 一致性、系统服务、命名空间（12-24 20:00，已实测）

- `tools/probe/arm64.c`：arm64 程序在真机上必然看到的行为（信号现场、寄存器、自修改代码、系统调用、libc 与文件是否一致），手机和我们各跑一遍对比。Digitalis 大部分都对。修了：`brk` 的 `si_code`（转译器用 `raise()` 自己发信号，内核里认出来改成 `TRAP_BRKPT`；SIGILL 不能这样改，它会当成自己崩溃）、`process_vm_readv/writev`。还差：`ptrace`（真机可用，我们 ENOSYS）、`hlt` 应为 SIGILL、`AT_PLATFORM` 为空、没有 ESR 信息、未知调用在真机上会被 seccomp 用 SIGSYS 终止。
- **ABI 信息**：只有 arm64 库的应用以前看到 `Build.CPU_ABI=x86_64`，而 `os.arch=aarch64`。老版本 AOSP 会一起改，安卓 16 只剩 `os.arch`。`native-bridge.c`（`libx86dbt_bridge.so`）包在 Berberis 外面补上这一步，其余原样转发。`tools/probe/abiapp` 是检查用的最小应用。
- **系统服务**：以前提取脚本按"电脑没有这些硬件"删掉了功能声明，结果 `WifiManager` 等是空的。`x86dbt-features.xml` 加回 Wi-Fi、电话、USB（状态如实是关闭、无卡）。蓝牙不加：`com.android.bluetooth` 没有硬件服务会反复崩溃。`cameraserver` 默认启动。
- **链接器命名空间**：以前是手写的一个公共空间；现在开机时用安卓自带的 `linkerconfig` 生成（3072 行，手机 3151 行）。旧配置备份在 `D:\claude-work\linkerconfig-old`。
- **修了翻译器崩溃**：较大的共享文件映射用 `mremap` 扩大时，新增部分还没有内存就去读。米游社因此退出（退出码 98 = dbt 自己崩溃，99 = `die`）。它现在走到启动页，然后被自己的 `TimeoutException` 结束（我们太慢）。
- **酷安能正常打开。**
- **网易云的结论**：退出是 `libnesec-x86.so`（易盾自带的 x86 原生模块，不经过转译器）在后台线程里调用 `exit`，参数是个地址，所以退出码 28、208 都没有意义。安装包和手机上的校验值相同，签名正确。公开资料：Waydroid 上用 libhoudini 能开、用 libndk 不能（一篇博客，没写版本）。是加固库自己的决定；原因要看它内部才知道，按约定不做。
- **libhoudini**：用户同意在本机做对照。下载的版本（supremegamers 仓库，安卓 13 那份）启动时声明"仅限 Windows 版 Google Play 游戏"并对任何程序都报致命错误，没法对照，已换回。不附带、不托管、不自动下载；开源后转译器可由用户自行替换。文件在 `D:\claude-work\houdini`，`nb.sh` 切换。

### M4.9 属性目录和 vdso（12-24 20:10，已实测）

- `/dev/__properties__` 现在和真机一样是目录：`property_info`（按 AOSP `property_info_parser.h` 的格式，由镜像里四份 `property_contexts` 生成）、`properties_serial`、每个标签一个 128 KB 的稀疏文件（`linux_props.inc`）。和手机上的 `property_info` 对比：共有的 1350 条规则里 1348 条标签相同。
- `[vdso]`：`vdso.c` 编译成 1.8 KB 的真 ELF（`gen_vdso.py` 生成 `vdso.h`，改了 `vdso.c` 要重新生成），映射在 `SIGRET_PAGE` 后面，`AT_SYSINFO_EHDR` 指向它；里面仍是系统调用。补了 `getcpu`。没有 `[vvar]`。
- 用 `probe.sh` 以应用身份对比，剩下的差异：CPU 数量等数值、`Seccomp: 0`（真机 2，我们没有过滤，照实报）、`meminfo` 少 35 个字段、挂载表很短、`/dev/ptmx`、`/dev/tun` 没有、主线程栈上限 2 MB（真机 8 MB）。
- 网易云：不变，仍由 `libnesec-x86.so` 主动退出。能用公开资料和真机对比找到的主要差异都补过了；没有补的是固有事实（x86 处理器、转译器、`userdebug/dev-keys`、SELinux 不强制、没有 seccomp），这些不伪装。

### M5.0 声音，PiliPlus 播放视频（12-24 20:55，已实测）

- **安卓以前从来没有声音**：没有 `/dev/snd`，音频 HAL 用空设备。现在 `linux_sound.inc` 实现 ALSA 播放设备 `pcmC0D0p` 和空的混音器 `controlC0`（HAL 打不开它就放弃声卡），数据经共享内存的环（`SoundRing`），由窗口进程用 WASAPI 播放。没有声卡或没有窗口进程时按时钟走。没有麦克风。
- 开播时先垫 250 毫秒静音：测试机的声音设备刚开始会多吸走约 175 毫秒，否则断流，听起来是爆音。断流后重新垫 80 毫秒；最低存量超过 100 毫秒就每次少放一帧，慢慢收回，免得声音落后画面。`X86DBT_MISSING=1` 每秒打印断流次数和速率。连续播放 9 秒 0 次断流。
- 音量：第一次开机把媒体音量设成最大（标记 `settings global x86dbt_volume`），由 Windows 调音量。
- **视频卡在第一帧的原因是声音**：（1）memfd 从非 64 KB 倍数处映射、又不指定地址时失败，音频服务无限重试并堆出 640 个线程；（2）跨进程 futex 不认 memfd（`shared_futex_key`），混音线程等不到唤醒。测试都在 `test-mem.c`。
- PiliPlus：1080p H.264 用它自带的 FFmpeg 软解，约 22 帧/秒，声音画面同步。启动到主页约 40 秒。它提示"无法加载解码器"是因为 FFmpeg 跳过纯软件的系统解码器，而我们只有软件的；在它的设置里关掉硬解就不提示。真正的硬解要做一个 Codec2 组件，用 Windows 的 D3D11/Media Foundation 解码。
- 媒体扫描器扫整个系统盘：是测试时 `screencap -p 相对路径` 触发的，数据能保留之后任务每次开机重跑（用户的日志涨到 300 MB）。已从 `androidx.work.workdb` 删掉那些任务，测试脚本改用绝对路径。**测试时一律用绝对路径。**
- **没解决**：PiliPlus 启动时约 6 次里崩 1 次（Dart 代码里一个错误的压缩指针，`addr 600f37c112e0`），原因没查。
- `SoundTest.java`（`app_process` 跑，参数：采样率 秒数）、`meter.ps1`（读 Windows 输出音量）、`upw.sh`（带窗口且能跑命令）。

### M5.1 压缩上下文前的状态（12-24 21:05）

**adb（已完成，见 M5.2）**
- `adbd` 在镜像里：`/apex/com.android.adbd/bin/adbd`，服务定义在 `apex/com.android.adbd/etc/init.rc`（`adbd`，`disabled`，`socket adbd seqpacket 660 system system`，参数 `--root_seclabel=u:r:su:s0`）。属性里 `ro.adb.secure=0`（不用在手机上确认）。
- **用户的要求（21:08）：和真机一样，要手动开启。** 默认不启动；在"开发者选项"打开"USB 调试"（`settings global adb_enabled=1`，系统随后设置 `persist.sys.usb.config`/`sys.usb.config` 含 `adb`）才启动 `adbd`，关掉就停；`ro.adb.secure=1`，第一次连接弹窗确认电脑的密钥（`AdbDebuggingManager`，要 `/dev/socket/adbd`）；"USB 调试"只监听本机，局域网要另外手动开"无线调试"。先验证 `ro.debuggable=0` 时开发者选项能不能正常打开。
- 最初的计划（开机就启动、不确认，已被上一条取代，端口和监听的做法仍可用）：`write_properties` 加 `service.adb.tcp.port=5555`；`android-init.c` 开机完成后像 `x86dbt-desktop` 那样启动 `adbd`；**只监听本机**：`net_sys` 的 bind 里，`adbd` 绑定任意地址时换成 127.0.0.1（IPv6 双栈套接字换成 ::ffff:127.0.0.1），因为不需要认证，不能让局域网连进来。
- 要留意：`adbd` 用 minijail 换到 uid 2000，可能用到 `prctl` 的 PR_GET/SET_SECUREBITS（27、28，现在没实现）；电脑上的 adb 会自己扫 5555 端口，设备可能显示成 `emulator-5554`。
- 测试顺序：`adb connect 127.0.0.1:5555`、`adb shell 命令`、`push/pull`、`install`。之后补 `/dev/ptmx` 和 `/dev/pts`（交互式 shell，Termux 也要）、`logcat`（要跑真的 logd，现在日志直接写到 stderr）。
- adb 在 `E:\DevTools\android-sdk\platform-tools\adb.exe`（37.0.1）。

**之后的顺序（用户认可或提过的）**
1. adb（用户说"先试试adb"）。
2. Windows 输入法、多窗口、桌面常驻/后台两种模式。
3. 显卡硬解：Codec2 组件加 D3D11/Media Foundation；先确认虚拟机的显卡支不支持。
4. PiliPlus 启动偶发崩溃（约 7 次 1 次）；arm64 启动慢（约 40 秒）；米游社启动超时。
5. 内存：空闲曾量到 2.06 GB，之后又多了服务，没重新量；目标 2 GB 以内，不靠杀后台。
6. 小缺口：麦克风、`ptrace`、`meminfo` 字段、挂载表、主线程栈 8 MB。

**网易云**：放下了，用户取消了目标。用户说让 Antigravity 查公开资料，结果还没贴回来；贴回来后先核对来源，绕过加固的办法不用。用户如果给旧版官方安装包可以测。

**怎么干活**
- 脚本目录 `D:\claude-work\temp\claude\s\087324269232\scratchpad`（备份在 `D:\claude-work\x86dbt-scripts`）：`b.sh` 编译 dbt（只显示错误；失败时没有 `out/dbt.exe`）、`ai.sh` 编译安装 android-init、`up.sh` 无窗口启动、`upw.sh` 有窗口且能跑命令、`g.sh "命令" 秒` 在安卓里执行、`end.ps1` 只结束自己的会话、`prof.sh` 采样、`meter.ps1` 音量、`nb.sh` 切换转译器（现在是 digitalis）。根文件系统 `/data/local/tmp`：`st.sh <n>` 启动 PiliPlus n 次、`asapp`、`probe.sh`、`access.sh`。
- 用户自己启动：`experiments\x86dbt\android.ps1`，日志 `%TEMP%\x86dbt-android.log`。用户开着窗口时不要启动第二个，也不要在同一个根文件系统上跑别的 dbt（会改写属性文件）；测试用 `ubuntu-rootfs-amd64`。
- 回归约 6 分钟，期间不能启动安卓，也不能重编译 `out/dbt.exe`。先 `git add`，通过后再提交。从不推送。
- 真机对比：`D:\claude-work\ssh\phone.sh <脚本>`（只读，不用 su）。用户可能已关掉 SSH。

### M5.2 adb、伪终端、logcat（12-24 21:25，已实测）

- **用法和真机一样，默认关**：设置 → 关于 → 连点 7 次"版本号" → 系统 → 开发者选项 → 打开"USB 调试"。然后 `adb connect 127.0.0.1:5555`，安卓里弹窗点"允许"。重启后开关保持，关掉就停。
- 实现：系统（`AdbService`）发 `ctl.start/stop adbd`，`android-init.c` 照做，并记到 `persist.sys.usb.config`（真机上由 USB 管理器写，它在这里不启动）。`persist.adb.*` 和这一条保存在 `/data/property/<名字>`（安卓 9 以前的格式），其他 `persist.*` 仍然不保存。`ro.adb.secure=1`；`service.adb.listen_addrs=tcp:localhost:5555` 让 adbd 只监听本机，网络层没改。
- **"无线调试"打不开**：安卓要求先连上 Wi-Fi，我们给它的是以太网。所以现在局域网连不进来。
- **伪终端**（`linux_pty.inc`）：`/dev/ptmx`、`/dev/pts/<n>`，Ubuntu 也能用。两端是根进程里的一种"套接字"（`HostSock::pty`），引用计数、等待、继承、跨进程传递都沿用套接字的；行规程（回显、退格、Ctrl+C/Z、^D、窗口大小、挂断）在根进程。每个会话的控制终端在 `ProcSlot::ctty`，前台进程组在 `Shared::pty_pgrp`。测试 `ubuntu-pty.py`（20 项，已进回归）。
- **logcat**：真的 `logd` 只在打开调试时运行（省内存），之前的日志看不到；`write_log` 把每条日志加上发送者的 pid/uid 交给它，同时照旧写到 stderr。
- **顺带修掉的老 bug**：（1）断网时 `netd` 死循环，占满一个核并锁住全部网络命令：netlink 删除规则永远回答成功，现在记着规则，删完回答 ENOENT（`routing_rule`）；（2）"无限久"的等待换算溢出变成 0，调用者空转（`whole_seconds`）；（3）补了 `splice`、`sendfile`。
- 诊断：`X86DBT_TRACE=<程序名>` 只跟踪一个程序的系统调用（按实际文件名，toybox 的命令都叫 toybox）。
- 没解决：`uiautomator` 退出时卡死过 1 次（约 10 次里），停在虚拟机关闭阶段，不占 CPU，可能是丢了一次唤醒，也许和 PiliPlus 的偶发问题有关；`signalfd` 没有实现（Ubuntu 的 `script` 要用）；`adb shell` 的 SELinux 标签是 `su`（真机是 `shell`）。
- 真机对照的说明：`adb root` 不能用（`ro.debuggable=0`），和正式版手机一样。

### M5.3 剪贴板、电量（12-24 21:50，已实测）

- **通道** `linux_link.inc`：共享内存里两个 1 MB 的环，一条消息是 {类型, 长度, UTF-8 文字}；安卓里是设备 `/dev/x86dbt`（只有 root 和 system 能打开，对别人不存在），窗口进程里是 `link_put/link_get`，每轮消息循环看一次（最多晚 100 毫秒）。**输入法也用它。**
- **剪贴板**（`linux_desktop.inc`，`Desktop.java`）：只传文字，最多 30 万字。Windows → 安卓：窗口在前台时才传，切回来时传当前内容；带 `ExcludeClipboardContentFromMonitorProcessing` 等标记的不传。安卓 → Windows：窗口在前台或刚离开 3 秒内才传（用户没要求，防止后台应用冲掉 Windows 的剪贴板）；安卓标为敏感的加上不进历史、不上云的标记。
- 助手 `x86dbt.desktop` 现在以 root 启动，登记网络、打开通道后降成 `shell`（uid 2000）：安卓只让 `shell` 和 SystemUI 在后台读剪贴板。用 `shell` 名义写剪贴板，SystemUI 才认"不要弹浮层"。改了 `x86dbt.rc`，要拷到 `/vendor/etc/init/`。
- 测试：`ClipTest.java`（`app_process` 跑），脚本 `cliptest.sh`、`clip.ps1`（先 `save` 再测，最后 `restore`；只存图片）。`X86DBT_FRONT=1` 让窗口总算作在前台。
- **电量始终显示 67（用户要求）**：`cmd battery set present 1` 去掉问号；电池百分比默认打开（用户自己关掉后不再改）。
- 音乐测试：`/sdcard/Music/`，MT 管理器的 `bin.mt.plus/.MusicPlayerActivity` 能直接放。播放整首歌，安卓一侧 0 次断流；最后一段由用户听，还没反馈。
- **要修**：媒体库报 `Volume external_primary not found`，相册、音乐类应用看不到内部存储的文件。

### M5.4 正常关机（12-24 22:10，已实测）

- **点窗口的 ×**：窗口发 `shutdown` 给 `android-init.c`，它执行 `svc power shutdown`；安卓存好状态后设 `sys.powerctl`，init 给各服务发 SIGTERM、最多等 1 秒，然后退出，整个会话随之结束。实测 2.6 秒。在安卓里关机走后半段。以前点 × 是直接结束所有进程。
- **重启**：init 以状态 75 退出，`android.ps1` 看到 75 就重新启动。
- **强制结束**：再点一次 ×；或 20 秒没关完；或安卓还没启动完（`Shared::booted`）时点 ×。用冻住 `system_server` 的办法测过。
- 测试脚本 `close.sh x|power|reboot|twice`。
- 教训：`cmd battery` 的顺序，`present` 必须最后设，否则安卓看到一块空电池会自动关机（用户看到过一次）。

### M5.5 Windows 输入法（12-24 22:35，已实测）

- **安卓一侧** `ime/`：小应用 `x86dbt.ime`（12 KB，没有键盘界面），装在 `/system/app/X86dbtIme/`，第一次开机设为默认（标记 `settings global x86dbt_ime`，之后用户可以换别的）。它把组字串和选好的字交给输入框，并上报焦点和光标坐标。`ime/build.ps1` 打包，签名密钥第一次自动生成在 `.cache/x86dbt-ime.jks`（换了密钥要先删掉安卓里它的旧数据）。镜像里原本没有任何输入法。
- **Windows 一侧** `linux_ime.inc`：窗口接 IMM32 消息，只有安卓的焦点在文本框时才启用；密码框和没有输入框时按键直接给安卓。窗口改成了 Unicode 窗口（表情面板、语音输入走 `VK_PACKET`）。
- 候选框位置：应用报坐标就跟着光标；只报文字不报坐标（Flutter）就用最后一次点击处；什么都不报（终端）也用点击处，并由 Windows 自己显示拼音。
- 通道：`/dev/x86dbt` 按打开者分两条线，system 是剪贴板，`x86dbt.ime`（按 `packages.list` 里的 uid 认）是输入法。安卓发来的消息会立刻叫醒窗口。
- 实测：微软拼音（组字、标点、中英切换、Esc、退格、表情）、微软日语（换字、上屏）；桌面搜索框、PiliPlus、Termux、密码框。没测：第三方输入法（搜狗等）、网页里的输入框、手写和语音。
- 测试脚本 `keys.ps1 "zh; click 300,80; nihao; wait 500; shot 1; {SPACE}"`，只在安卓窗口位于前台时才发键。没有输入框时 Esc 就是"返回"，应用忙时会落到下一个应用上，测试时别乱发。

### M5.6 内部存储和媒体库（12-24 22:25，已实测）

- **原因**：`vold` 要用 `/dev/fuse` 挂 `/storage/emulated`，打不开就把主存储标成 `UNMOUNTABLE`，媒体库不建 `external_primary`，图库、音乐、选文件都是空的。
- **做法**（`linux_fuse.inc`）：`/dev/fuse` 只完成挂载握手（发一个 `FUSE_INIT`，收下回答，之后没有请求），读写仍直接走 `/storage/emulated/0` 这个真目录，不经过媒体库，所以没有真机上"分区存储"的权限检查。`mount("fuse")` 把 `/mnt/user/0/emulated`、`/mnt/pass_through/0/emulated` 换成指向 `/storage/emulated` 的链接，`umount` 时换回，`android-init` 开机时也换回。
- `/data/media/0` 现在是指向 `storage\emulated\0` 的 NTFS 目录联接，每次启动重做（根文件系统搬家后也对）；原来里面的东西先合并过去，两边有同名文件就不动、保持分开并打印一行。
- **自动更新**（`linux_media.inc`）：窗口进程用 `ReadDirectoryChangesW` 盯着内部存储，安静 1.5 秒后让助手调 `content call … scan_file`，超过 4 个就 `scan_volume`。不管 `Android/` 和隐藏文件。所以从资源管理器拷进 `android-rootfs-x86_64\storage\emulated\0` 的文件会自动出现。`X86DBT_MISSING=1` 打印扫描了什么。
- 实测：音乐带歌名歌手时长，图片带尺寸，选图界面有缩略图；从 Windows 拷入、批量、删除都会更新。**第一次测试时监视没有反应，之后三次启动都正常，没复现，原因不明**；给扫描命令加了 30 秒超时。
- 镜像里没有相册和音乐应用，要自己装。
- 存储挂上后，应用的 `Android/data/<包名>` 由 `vold` 创建，它要用 `FS_IOC_FSGETXATTR/FSSETXATTR` 等设置配额编号，现在接受但不起作用（没有配额）。
- （已修，见 M5.7；下面的怀疑是错的）**酷安启动几秒后崩溃**（`pool-9-thread-1`，SIGSEGV，地址每次以 `e7e` 结尾）。与媒体库无关：20:28 编译的旧版本也崩（`cool.sh <旧 exe>` 对照）。它在 19:36 左右还能用，所以可疑的是 `03371cd`（19:49）、`76a1e28`（19:56），或者它自己的数据变了。没有崩溃报告，因为 `crash_dump` 要 `ptrace`。不分析它的加固壳。

### M5.7 标志位在 ret 之后还要用（12-24 22:40，已实测）

- **酷安崩溃的原因是翻译器的老 bug**，18:42 的版本也有，不是当天改坏的：它自带的 `libdu.so` 用 UPX 压缩，加载时自己解压；UPX 的 `getbit` 用进位标志返回结果，而我们翻译 `ret` 时用 `cmp` 比较返回地址，把标志位毁了，于是解压走偏、越界。编译器生成的代码从不在返回后用标志位，所以一直没暴露。
- 修法（`dbt.cpp`：`wants_flags`、`keeps_flags`、`forget_region`）：翻译 `call` 时看返回处的几条指令，如果先读标志位，就把附近 3 MB（同一个库）记下来，那里的 `ret` 和间接 `call` 改用不碰标志的写法，已经翻译的块作废重做。其他代码速度不变。`X86DBT_MISSING=1` 会打印 `flags are used after the call at …`；整个安卓启动过程里一次都没有。
- 没有处理的：在 `call` 附近看不出来、而是间接把标志位传给别处的写法。
- 测试 `test-flags.c`（已进回归；旧版本稳定失败）。
- 实测：酷安连续 3 次正常启动。米游社这次 20 秒没有退出，到了首次启动的授权界面，没有继续点。网易云不变，仍然自己退出。
- 单独加载一个库来复现崩溃的办法：小程序 `dlopen` 它，`X86DBT_SEGV=1` 打印崩溃处的指令和寄存器；`old.ps1 <提交>` 编译旧版本对照。

### M6.0 多窗口：调查结果（12-25，只做了试验，正式代码没动，方案等用户点头）

- **做法：每个应用一块虚拟屏幕**（`DisplayManager.createVirtualDisplay`，和 scrcpy 的 new display 一样），每块屏幕对应一个 Windows 窗口。试验程序 `VdTest.java`（在 `D:\claude-work\x86dbt-scripts`，`vd.sh` 编译），以 `shell` 身份就够。
- 实测都行：建屏 12–50 毫秒；改大小后应用重新布局；`am display move-stack <任务> <屏幕>` 把主屏上已打开的应用搬过去，进程不重启；三个应用同时处于 resumed；`injectInputEvent` 加 `setDisplayId` 的触摸和 `input -d` 的文字都到对的窗口；输入框的焦点会连到我们的输入法（没有在独立屏幕里实际用拼音打过字）。
- 滑动帧率（试验程序用 ImageReader 接收，CPU 上还有别的负载）：酷安 35、设置 19（三个应用同时开）。
- 画面：虚拟屏幕的缓冲区和主屏一样来自 gralloc，窗口进程按编号就能拿到显卡里的纹理（`screen_buffer`），应该不用复制；这一条只看了代码，没有试。
- 没选安卓自带的桌面窗口模式：镜像没启用（没有 `freeform_window_management`），而且所有窗口都画在同一块屏幕里，不能变成独立的 Windows 窗口。没有实际试。
- 内存：三个应用加三个试验进程，提交内存从 3.6 GB 到 5.2 GB，8 GB 的测试机只剩约 0.9 GB。

### M6.1 多窗口：每个应用一个 Windows 窗口（12-25 08:40，第一版，已实测）

- **安卓一侧** `desktop/src/x86dbt/Windows.java`（在助手 `x86dbt.desktop` 里，`shell` 身份）：监听任务栈，应用一到主屏前台就建一块虚拟屏幕，用 `moveRootTaskToDisplay` 搬过去（进程不重启）。一个应用打开另一个应用，后者也有自己的窗口；同一应用的多个任务留在一起。留在主屏的包名在 `STAY`。每帧用 `desktop/native.c`（`/system/lib64/libx86dbt_desktop.so`）取出缓冲区描述符，通过 `/dev/x86dbt` 的 ioctl `0x5801` 交出。
- **Windows 一侧** `linux_windows.inc`（窗口进程）：按缓冲区编号直接用显卡里的纹理画（`gl_draw`，每个窗口一个 EGL surface），没有复制。消息编号在 `linux_link.inc`（`MSG_WIN_*`）。
- **行为**：窗口有应用自己的图标、名字和任务栏分组；安卓像素和 Windows 像素一比一，1dp = 1/96 英寸；缩放后 80 毫秒重新排版；应用要求横屏时窗口变横，之后恢复；触摸和滚轮由助手注入到对应屏幕，键盘仍走 `/dev/input/event1`，由安卓的焦点决定去向（窗口激活时调 `focusTopTask`）；× 等于从最近任务划掉（`removeTask`，不强制停止）；最小化不暂停；桌面上再点图标会恢复已有的窗口。
- **开关**：主窗口标题栏右键菜单"每个应用一个窗口"，默认开，保存在 `persist.x86dbt.windows`。关掉时应用搬回主窗口，不重启。显卡不可用时没有多窗口。
- 输入法：虚拟屏幕要设 `setDisplayImePolicy(LOCAL)`，否则拿不到光标坐标；安卓换屏幕时会重建输入法服务，所以 `Ime.java` 的线路改成整个进程一条。
- **实测**：设置、酷安、MT 管理器同时开；酷安滚动 246 帧里 7 帧超时、中位数 7 毫秒；拼音在酷安搜索框里正常；PiliPlus 播放视频、全屏、退出全屏，声音 0 次断流；带着应用窗口关机 3.7 秒。内存：三个小应用时提交 4.9 GB，8 GB 的测试机剩约 0.8 GB。
- **还没做/没测**：Termux 和游戏、多指触摸、窗口位置和大小不记忆、从 Windows 开始菜单直接打开应用、最近任务界面里点其他窗口的应用、通知点开的应用、应用窗口拖入 APK。
- 测试脚本：`wins.ps1 [图片]` 列出并截取各窗口，`keys.ps1 "at x,y; drag x,y1,y2; size w,h; close; mode" 窗口标题`。

### M6.2 降内存（12-25，已实测）

- **量法**：`freed.sh`，结束安卓前后各看一次整机的可用内存和提交内存，差值就是安卓用的。逐个进程相加不准（共享的部分会重复算）。`pm.ps1`、`names.ps1`、`reg.py`、`regn.py`、`sec.py` 看每个进程的内存归谁。
- **结果**（同一台 8 GB 测试机，整机差值，物理内存 / 提交内存，MB）：

  | | 之前（`1a26647`） | 现在 |
  |---|---|---|
  | 开机后空闲 | 2299 / 4094 | 1647 / 3317 |
  | 设置、酷安、MT 管理器同时开 | 2811–3182 / 5466–5489 | 2468–2578 / 4534–4606 |

  同一版本两次测量，物理内存会差几百 MB，提交内存稳定。冷启动没有变慢（设置 1.1 秒，酷安 4.6 秒，MT 2.1 秒），开机仍是 16–19 秒。
- **翻译器自己的表也共享**（`dbt.cpp`：`Pool`、`PageSet`、`PageLists`、`BlockSet`）：块表、跳转表以前每个进程一份。现在放在一个 1 GB 的保留区里，zygote 第一次 fork 之前和客户机内存、翻译好的代码一起放进共享段；之后每个进程的新内容写在自己的 `now` 层，`old` 层共享。
- **用不着的翻译会丢掉**（`dbt_forget.inc`，开头有说明）：多数代码只在启动时跑一次。进程安静下来（5 秒内新翻译不到 32 KB、CPU 不到 5%）并且自己的翻译超过 1.5 MB，就全部作废，还要用的下次重新翻译（每块约 2 微秒）。先切断所有进入旧代码的跳转，等每个线程都经过一次 `dispatch()` 再释放。两次之间至少隔 30 秒，逐次加倍到 10 分钟。zygote 不丢，否则每个应用冷启动慢 0.1–0.4 秒。
- **`/data/app`、`/data/dalvik-cache` 直接映射文件**，不再读进每个进程的私有内存（酷安每个进程省 60 MB）。Windows 允许改名和删除映射中的文件，覆盖安装试过。
- **`artd` 现在能预编译**：`android-init` 以前不理会 `.rc` 里的 `capabilities`，`artd` 不是 root，`chown` 失败，所以从来没有产物。现在 init 按 `.rc` 给，`linux_mem.inc` 的 `has_cap()` 按能力检查。已对所有第三方应用执行 `cmd package compile -m verify`。
- **顺带发现并修好的**：
  - 改写正在运行的跳转时，4 或 8 字节的字段如果跨缓存行，别的核会读到一半新一半旧，跳到不存在的地方。这是老问题，只是平时很少改写。现在 `Emit::keep_whole` 保证这种字段在一个缓存行里。
  - **拆分映射时别的线程没有停**（`linux_mem.inc`：`OthersStopped`、`SavedPages`、`drop_file_views`、`make_private`）：Windows 只能整块卸掉一个映射，所以解除其中一段时要先存下其余部分、卸掉、再映射回来。这期间别的线程写的会丢，读的会出错。`munmap`、`mmap` 覆盖、`madvise` 都会走到。这是老问题，但 `/data/app` 改成直接映射后变得常见：PiliPlus 14 次启动崩 4 次（坏指针、`No cluster defined for cid 0`），提交 `1a26647` 是 16 次 0 崩。现在拆分时让本进程其他线程停住；停住期间不能分配内存，所以缓冲区事先备好。测试 `test-threads split`（已进回归，旧版本每次都失败）。
  - 空的哈希表也占一点池子里的内存，子进程第一次作废代码时把它释放了，之后整个系统停住（时钟不走、PiliPlus 停在启动画面）。
  - 池子只用不还地址，运行十几个小时会用完：现在分两半轮换。
  - `ro.hw_timeout_multiplier=3`：arm64 应用第一次启动要翻译两遍，安卓默认 5 秒没回应就弹"没有响应"。
- **开关**：`X86DBT_FORGET=0` 从不丢，`=2` 不停地丢（测试用，回归里线程测试用它再跑一遍）；`X86DBT_EXIT=1` 会打印 `forgets N KB of code`。
- **试过没用上**：ART 的 JIT 缓存改成按需提交，能再省约 160 MB 提交内存（不省物理内存），但 `system_server` 会崩，已撤回，原因没查。
- **剩下的大头**：酷安的推送进程约 300 MB，是应用自己的；`system_server` 约 155 MB。没有靠关后台应用来降数字。
- 没查的：客户机里 `service list` 会卡住。
- **教训**：对照旧版本时要确认程序真的换了（`cp` 报 `Device or resource busy` 就没换成，那次把新版的崩溃当成了旧版的）；偶发问题要数次数，`st6.sh <exe> <次数>` 连续启动 PiliPlus 并统计。
- 修好后 PiliPlus 连续 10 次启动全部成功（约 36 秒到主页），视频播放正常。M5.0 记的“约 6 次崩 1 次”可能也是上面拆分映射的问题，没有单独证实。

### M6.3 PiliPlus 启动为什么要 36 秒（12-25，只调查，没改代码）

- **原因**：改写已翻译过的代码页太贵。Berberis 每翻译一小段 arm64 代码，就往自己的代码缓存里写（`memmove_avx2` 复制译文，`PatchChainSite` 改跳转）。那些页被我们写保护，每写一次触发一次异常；安卓里的进程都有调试器（根进程，做按需内存，见 `linux_pager.inc`），异常要先绕到根进程再回来。
- **实测** `smc.c`（写代码页并执行，每次）：Ubuntu 进程（没有调试器）5 微秒，安卓进程 134–144 微秒，和页里有多少块、有多少线程关系不大。
- PiliPlus 启动时每秒约 4000 次这样的异常（`X86DBT_PAGER=3` 的 `fault of its own`），约占 56% 的时间；采样里主线程有 57% 停在 `libc.so` 和 `libberberis_arm64.so`（主要是上面两个函数），两者一致。主线程另有 37% 在我们的翻译器和系统里（作废、取回、重新登记等，没有细分）；真正在跑翻译好的 arm64 代码只有约 4%。
- **不是所有 arm64 应用都这样**：取决于第一次跑到的 arm64 代码有多少。PiliPlus 是 Flutter，界面和逻辑全是 arm64，启动翻译约 13 万段；米游社主要是 Java（ART 直接生成 x86），7.6 秒出画面，arm64 不到 1 万段。代码翻译好之后的计算速度见 `experiments/x86dbt/README.md` 第 3 节，和 dynarmic 相当。
- **做法设想**（没做）：让这类写入不触发异常。写代码页触发过异常的那条指令，重新翻译成先检查地址是否在代码缓存里，是就转到我们的函数里写并作废相应的块。这类指令只有几条。ART 自己的 JIT 也会受益。
- 另外发现：启动 20 秒后有一个线程不停地轮询网络（`poll_fd`、`net_call`），约占半个到一个核，没查。
- 工具：`tl.py <包名/活动> <秒> <名字>` 启动应用并采样所有线程（`map/ap.exe`），`apr.py <名字>` 汇总，`gsym.py <名字> <库>` 看库里哪些函数最忙。

### M6.4 PiliPlus 启动从 47 秒到约 7.5 秒（12-25，已实测）

时间都是安卓自己报的 `Displayed`（启动到第一帧）。改之前 47–51 秒；各步之后 18、12、9、7 秒左右。测试机同时在被远程桌面使用时会整体慢 13% 左右，所以**只能比较同一轮里交替测的数字**（`cmp.sh`）。

- **写代码页不再触发异常**（`dbt.cpp`：`g_code_filter`、`emit_store_check`、`K_STORE`）：一条写指令触发 16 次异常后，它被重新翻译成先查表的形式。查到那一页有译文就进 `dispatch()`。安卓里写一次代码从 137 微秒降到约 1 微秒。`X86DBT_STORES=0` 关掉。
- **只作废真正改到的块**（`store_to_code`、`forget_block`）：memfd 双映射时，页一直保护着，数据从第三个映射（`MemfdView::alias`）写进去。
- **多数写入连 `dispatch()` 都不用进**（`CodePage`、`emit_late_store`）：每页按 64 字节一格记有没有译文，生成的指令自己查、自己写第三个映射，写完再查一次。约定：翻译的一方先置位再读代码，写的一方先写再查位，所以两边至少有一边会发现对方。PiliPlus 启动时这类写入有 365 万次。
- **改跳转只改指向**（`retarget`）：Berberis 把代码段连起来时只改末尾 `jmp` 的 4 个字节，现在不重新翻译那一块。为此直接跳转的存根数据要 8 字节对齐，存根里出来的线程要确认存根的目标没变才能连接。
- **快速求指令长度**（`dbt_len.inc`）：多数指令原样复制，不再用 Zydis 完整解码。`X86DBT_CHECK=1` 每条都和 Zydis 比对，已在 Ubuntu、开机、PiliPlus、酷安上跑过，全部一致。
- **`/proc/self/maps`**：Berberis 有约 6900 个 4 KB 的映射，以前每个占 64 KB 地址、各占一行；现在连着放（`small_mapping`）并合并成一条。生成时不用 `snprintf`。原来占启动时间约 10%，现在约 1%。
- 其他：查找和连接只加一次锁（`lookup_and_link`）；块表的指针高 16 位存哈希的一部分；写日志不等根进程回答。
- **`membarrier` 以前是假的**，只返回成功。现在用 `FlushProcessWriteBuffers`。
- **关应用窗口可能让整个安卓垮掉**（多窗口第一版就有）：`gl_forget` 取得轮次后没有切换图形状态，下一次画主窗口用了别的应用的状态，ANGLE 空指针，窗口进程没了，surfaceflinger 再也起不来。用户在我测试时碰到过一次。压力脚本 `closing.ps1`：以前 4–16 轮就崩，现在 60 多轮正常。同时，图像和表面改由有轮次的线程统一销毁（`gl_bury`）。
- **`berberis.chain` 默认关掉**（`linux_android.inc`）：它让 Berberis 直接改写运行中的跳转，把代码段连起来。开着时 PiliPlus 启动约 6–11 次崩 1 次（Dart 消息损坏、堆损坏、坏指针），关着时上百次启动一次没崩。上游公开的源码里没有这个功能，我们用的预编译包是第三方编译的。`test-jit` 模拟这种改写没有发现我们的错误，所以更可能是它自己的问题，**没有证实**。以前跑得慢，并发低，不容易碰到。
- **关掉它不再损失速度**（`emit_narrow_lookup`、`PicSite::turn_gate`）：不连接时每段以 `mov ecx, [单元]; jmp rcx` 结尾，目标 32 位、标志位没人用，翻译成 `cmp ecx, 目标; jne; jmp`。没登记满时，新目标直接进 `dispatch()` 登记；以前先查全局表，表里有就永远登记不上。登记不上满 8 次就放弃，改查全局表；漏了这一条时 `bench-aarch64-musl` 从 1.03 秒变成 4.7 秒（1 亿次进 `dispatch()`），现在回归会检查这个次数。`bench-aarch64-dyn`：963 → 约 600 毫秒（开着连接约 575）。普通 x86 代码的间接跳转也有“查到表就不登记”的问题，没改。
- 试过没用的：锁先自旋；提高二档优化的阈值（启动只快 0.4 秒，长期运行会慢）。
- **剩下的 7.5 秒**：主线程基本一直在忙，大头是 13 万段代码每次都要从 arm64 翻译成 x86，再过我们一遍。要再大幅缩短，得让译文跨启动保留，而 Berberis 没有这个功能。
- 测试：`test-jit.c` 加了两项（写到代码旁边的每个字节都到位；代码段连接和断开时别的线程在跑）。工具：`tl2.py`、`inc.py`（真正的调用栈采样）、`dbgw.exe <pid>`（等进程崩溃并打印调用栈）、`many-host.sh <exe> <次数>`（启动成功率）、`t.sh`、`cmp.sh`（对比属性）。

### M6.5 重新打开和保存译文：调查结果（12-25，只调查，没改代码）

- **重新打开**：现在关应用窗口调 `removeTask`，安卓随即结束进程（`Killing … remove task`），所以每次都是冷启动，6.8–7.8 秒。进程还在时只要 0.1–0.4 秒（单窗口模式下按主页键再打开，4 次）。多窗口下没有测。
- **译文能不能复用：能**。`snap2.py` 从 Windows 读出 PiliPlus 启动后 Berberis 的全部译文（约 14.7 万段、65 MB），比较不同的启动：
  - 99.8% 是同一批地址（按库内偏移算）。
  - 逐字节相同的只有 1%，因为代码里写着绝对地址，跳转距离也随位置变。把这些抹掉后至少 78% 相同；没有细查剩下的，比较方法本身比较粗糙。
  - 代码里的地址常量几乎都能重新算出来（`consts.py`）：库内地址、某个地址在翻译表里的单元（表基址加偏移）、表基址。95% 的段最多只有一个别的常量，就是开头的执行计数器，它是翻译函数的参数。
- **能不能交还给转译器：有口子**。`TryLiteTranslateAndInstallRegion(pc, LiteTranslateParams)` 是导出函数，一档翻译都经过它，返回译文的 32 位地址和长度。我们的翻译器可以在执行到它的入口时换成自己的实现：查缓存，原来的 arm64 代码没变就把存好的译文重定位后交回去。译文放哪都行，只要在 4 GB 以下。访问内存出错时的恢复地址要一起存，由 `FindRecoveryCode`（也导出）查。**还没有做原型，这部分是推断。**
- **能快多少（按采样估算，没有实测）**：只省 Berberis 的翻译约 20%，7 秒到 5.5 秒左右；再把我们自己的 x86 译文也存下来，约 3–3.5 秒。
- 缓存要按库文件的内容区分；预编译包换版本就得作废；每个应用几十 MB。

### M6.6 自己的窗口：一体式标题栏、收起、关机按钮、主屏幕跟随窗口（12-25，已实测）

**用法**
- 没有 Windows 标题栏，栏的颜色取自画面最上面一行（`linux_frame.inc`）。左边是返回（主窗口还有主屏幕、最近任务），右边是 ⋯、最小化、最大化、↓。
- **↓ 是收起，不是关闭**（用户要求不用 ×，会误导）。应用的显示器关掉，活动变成 `STOPPED`，进程留着。主窗口多一个红色按钮：关机、重新启动；关机途中变成“强制结束”。
- 收起的应用在任务栏的安卓图标里（`linux_away.inc`），双列卡片，可以恢复、结束、全部结束。第一次收起时提示一次（标记 `out/tray-hint`）。
- ⋯：始终置顶；主窗口有“每个应用一个窗口”，应用窗口有“结束应用”。
- 右键是长按（出菜单），返回是 Esc、鼠标侧键或标题栏。主屏幕上滑动不再误开通知栏：平时禁止展开，从状态栏往下拉时才放开（`shade`）。

**主屏幕跟随窗口**
- 安卓的画布与显示器一样大（最大 2560×1600），窗口改大小时改安卓的逻辑尺寸，并用 `setDisplayProjection` 把它一比一放在画布中间（`Windows.java` 的 `mainSize`、`project`）。安卓 16 忽略“不缩放”的设置，会自己放大，所以以前四周被裁掉。显示器有变化时安卓会改回去，所以在监听里和每 2 秒各设一次。
- 切换途中只画底色（`g_curtain_until`）。不能用普通子窗口去盖，显卡画的内容在它上面。应用窗口在应用重新排版前按原比例画，不拉伸。
- **触摸坐标按实际投影算**（`touch_frame`），不是按安卓自己算的放大后的区域。
- **`EVIOCGMTSLOTS` 对触点编号要答 -1**。以前答 0，等于 10 个手指都按着；安卓在屏幕尺寸变化时会重读，之后长按全部失效。

**性能**（各测一次，反复开关应用列表 10 秒）

| | 画布同显示器，小窗口 | 画布同显示器，大窗口 | 画布同小窗口 |
|---|---|---|---|
| 中位帧时间 | 13 ms | 13 ms | 13 ms |
| 90% 的帧 | 21 ms | 21 ms | 19 ms |
| 掉帧 | 8.6% | 9.1% | 6.1% |
| GPU（各引擎合计） | 31% | 31% | 30% |
| 显存（动画时） | 61 MB | 154 MB | 43 MB |

- `X86DBT_SCREEN=宽x高` 指定画布大小，供对比。

**一起修的**
- `android.ps1`：重新启动时旧进程可能还开着日志，新的一轮打不开就直接结束，重启变成关机。现在等日志放开。重启到桌面约 24 秒。

**测过**：完整回归；随机压力 `stress.ps1` 60 秒 53 轮（打开、收起、恢复、改大小、最大化、结束）窗口进程没有崩；两种窗口模式；重启、关机。
**没测**：输入法候选框的位置（只看了代码）、显示器缩放不是 100%、强制结束、收起后视频和声音的情况、贴边分屏。

**待查**：空闲时整个安卓约占 50% 单核，其中主进程 30–40%，主要是六个内核态各 3–5% 的线程，像是替别的进程转发 binder 或网络的线程，没有证实，也没有和旧版对比。

**下一步**：保存译文（M6.5）；用户想要的多标签窗口（标签可以拖出成独立窗口，像浏览器）。

脚本：`ui.ps1`（点窗口、截图）、`stress.ps1`、`power.sh`（重启和关机）、`perf.sh`、`gpu.ps1`、`top.ps1`、`thr.ps1`。

### 待办：KernelSU 管理器当 root 和模块的管理界面（用户 12-25 提出，说后面再做；只分析过，没有验证）

- **思路**：管理器和 `ksud` 不改，由我们的系统调用层回答 KernelSU 的内核接口。原版的内核部分用不了，带 `.ko` 的模块也不行。
- **第一步**：管理器显示已安装、能授权 `su`、能跑脚本和改属性的模块。要做：选定一个管理器版本（新旧接口不同）并核对接口和许可证；按应用授权（已有 `g_cred`、`g_caps`）；`android-init` 在开机各阶段通知 `ksud`。
- **第二步**：替换系统文件的模块。现在 `mount`（165）除 tmpfs、fuse 和 `/data/media` 外只返回成功，`unshare`、`setns` 也是，所以要做真正的文件叠加。新版 KernelSU 的挂载由单独的元模块做，官方的是 meta-overlayfs（有 x86_64 版）。
- **最后**：Zygisk、LSPosed，要先有 `ptrace`。
- **约定**：默认关闭，由用户手动开启；只在安卓里有效，不给 Windows 权限；不做隐藏 root。
- 资料：https://kernelsu.org/guide/metamodule.html

### M6.7 保存 arm64 译文，PiliPlus 首次启动 8 秒到 3.7 秒（12-25，已实测）

`TotalTime`，同一台机器同一时段：`X86DBT_KEEP=0` 为 7.5–8.4 秒，开着为 3.7–4.2 秒。第一次运行（还没有缓存）约 9.6 秒，因为要边跑边记。

**做法**（`dbt_keep.inc`，开头有说明）
- 在 Berberis 的四个函数入口截住（`K_HOOK`）：`TryLiteTranslateAndInstallRegion` 查缓存，`InstallTranslated` 记录，`HeavyOptimizeAndInstallRegion` 同样处理第二档，`FindRecoveryCode` 回答出错恢复点。
- 代码里的地址换成可重算的形式：离本段 arm64 地址的距离、计数器、翻译表的单元、表基址、Berberis 自己的地址、入口变量。认不出来就不存（14 万段里 1–9 段）。
- 用之前核对记录的校验和、参数、arm64 代码的哈希。缓存按库文件（编号、大小、时间）和 Berberis 的内容区分，换了就作废，过期文件自动删。
- 文件在 `android-rootfs-x86_64.kept/`，PiliPlus 加系统库约 95 MB。删掉只是下次重新记。
- `X86DBT_KEEP=check`：命中也照常翻译并逐字节比较。跨两次开机比过约 43 万段，没有不同。
- 有第二档的就直接用；第二档会失败的也记下来（1.8 万段，以前每次白做）。

**同时省下的**
- 整段一次翻译（`translate_locked` 里的 `region`），`call` 的返回点登记成入口；跳向“未翻译”的直接连过去，目标装好时把等着的跳转接上（`kept_jump`）。应用里的块从 52 万降到 24 万，间接跳转进 `dispatch()` 从 55 万降到 16 万。
- 抢锁先等一会儿再睡（`lock_translations`）。
- `/proc/self/maps`：去掉长度为 0 的条目，相邻的同类匿名内存合并；只问状态时不生成内容。
- Berberis 的 64 MB 表以前每张整个复制，现在写到哪 1 MB 才占哪 1 MB（`later`）。PiliPlus 私有内存 1498 → 589 MB。

**一起修的内核错误**（用户用米游社时碰到：同意协议后卡死，后来整个安卓反复重启，最后内存耗尽）
- `execve` 没有清掉信号的 flags、restorer、mask。Berberis 会去读旧的 restorer 指向的代码，读到无效地址，又正拿着锁，于是卡死。
- `/sys/fs/cgroup` 应归 system（`cgroups.json`）。否则系统服务给网页的隔离进程建组失败，它当成致命错误，安卓就重启。
- memfd 的封印（`F_ADD_SEALS`）和 ashmem 的访问限制以前不记，Chromium 发现共享内存不是只读就中止。
- 程序里的 `int3`、`ud2` 以前直接结束进程，现在是信号。
- 测试加在 `test-wait.c`。

**没解决、没测**：
- 开机卡住过一次（约二十次里一次，发生在 `READY` 之前），原因没查。
- 米游社的图片偶尔读取超时；同时段安卓和 Windows 各下载 24 次都没有失败，应是线路。
- 没有给缓存总大小设上限。
- 别的应用的首次启动时间没有系统地比。

工具：`bd.py`、`bda.py`、`xref.py`（看 Berberis 的代码）、`who.py`（谁调用的）、`gstk.py`、`sigs.py`（客户机线程的寄存器和栈、信号表）、`go.sh <exe> <次数> [环境变量]`；`X86DBT_KEEP_TELL=1` 打印缓存统计，`X86DBT_SLOW=<毫秒>` 打印慢的系统调用。

### M6.8 标签页窗口（12-25，已实测）

- **标签页模式**（默认开，⋯ 菜单里切换；关着时有标记文件 `out/no-tabs`）：新应用开在最近用过的窗口里，成为它旁边的标签。安卓主屏幕始终是第一个标签。
- 标签：左右拖换顺序，拖离标题栏变成独立窗口（接着由 Windows 移动），把窗口拖到另一个的标题栏上就合并（蓝色提示）；中键收起；右键菜单有移到新窗口、收起、结束应用。标题栏的 ↓ 收起整个窗口和里面全部标签。
- **做法**（`linux_tabs.inc`）：每个应用仍是自己的顶层窗口，同组的位置相同，只显示当前那个。所以画面、触摸、输入法都没有改。
- 在后面的标签 3 秒后休眠（和收起一样，活动变成 `STOPPED`），点回来恢复。所以视频会停。
- 测过：切换、换顺序、拖出、合并、两种模式来回切、收起和找回、最大化时切换、最小化恢复、随机压力 55 秒 52 轮（`stress.ps1` 加了标签操作）。
- **没测**：用真实鼠标拖出后接着移动窗口（测试是发消息模拟的）；多显示器、缩放不是 100%。
- PiliPlus 连续启动 12 次都成功，11 次 3.7–4.0 秒，1 次 7.2 秒，没查。

### M6.9 Ubuntu 的 inotify（12-25）

- **起因**：opencode 停在 `Starting background server...`。它的监视线程调 `inotify_init1` 得到 `ENOSYS` 就退出，主线程一直等它说“准备好了”。现在不用设 `OPENCODE_DISABLE_FILEWATCHER` 也能进界面（约 6 秒）；只测到界面，没有登录和对话。
- **做法**（`linux_notify.inc`）：每个进程一个线程，用 `ReadDirectoryChangesExW` 监视整个根目录，再按路径分给各个监视。不逐个目录打开：Windows 不让改名下面有东西被打开着的目录。别的进程和 Windows 程序的改动也能看到。
- 跨目录移动 Windows 报成删除加新建，用文件编号认出来，还原成 `MOVED_FROM`/`MOVED_TO`。
- 加监视前先把已有的变化取完（`notify_sync`），所以不会收到加之前的事。
- **和 Linux 不同**：没有 `IN_OPEN`、`IN_ACCESS`、`IN_CLOSE_NOWRITE`；`IN_CLOSE_WRITE` 是文件 100 毫秒没有新改动后推测出来的，不是真的看到关闭；`IN_ATTRIB` 只在被监视的文件删除时有；符号链接的增删看不到；fork 后父子进程各收一份。
- **安卓没有改**，仍是从不报告变化的那种。
- 测试：`test-inotify.py`（26 项，已加进 `regress.ps1`）。
- 仍缺：`signalfd`（289，`script` 命令因此跑不了）、`preadv2`（327，opencode 会自己换别的办法）。

### M6.10 空闲时的 CPU、缓存上限、开机卡住（12-25）

- **空闲占用 49% → 10–15%（单核）**。原因：Windows 的管道有数据时不通知，等待里只要有管道，就每 5 毫秒看一次；logd、netd、statsd、lmkd 都这样等。
  - 现在等待的一方登记在 `g_sh->pipe_waits`（管道的编号、自己事件的名字），写、读、关闭、退出时去叫醒（`pipe_changed`，`linux_proc.inc`）。跨进程有效；写的一方被强杀时靠 100 毫秒一次的检查。
  - 管道到达到被看见 0.14 毫秒（以前最多 5 毫秒）。输入设备和显示合成器用同样的办法（`INPUT_NEWS`、`DRM_NEWS`）。
  - 滑动桌面：一帧中位数 13 → 11 毫秒，掉帧 8.6% → 4.6%（各测一次，动作次数不完全相同）。
  - 顺序很要紧：写的一方先做、后查有没有人等；等的一方先登记、后看。退出时也要先关掉管道再查，否则对方刚好在中间登记，就要等满 100 毫秒（回归里碰到过一次，修后 25 次最慢 0.62 毫秒）。
  - 从外面接进来的管道（重定向的标准输入输出）没有编号，仍是每 5 毫秒看。
  - 测试：`test-wait.c` 的 `pipes()`。
- **译文缓存上限 2 GB**（`X86DBT_KEEP_MB`），超过时从最久没用的开始删到四分之三。用 60 MB 试过。
- **开机卡住没有重现**：连续 14 次都是 15–16 秒。那一次停在解锁用户时（`RecoverySystemService` 的 `onUnlockingUser` 之后），日志没有留下原因。再碰到时：`boots2.sh <次数>` 会停在现场；`vmas.py <winpid> <文件>` 从 Windows 读客户机的内存布局和线程，`gstk.py` 看栈。

### M6.11 signalfd（12-25）

- `signalfd`（282）、`signalfd4`（289）：信号当作文件来读。取信号和 `rt_sigtimedwait` 共用 `take_queued`（`linux_proc.inc`），`poll`/`epoll`/阻塞读由信号监听线程叫醒。`rt_sigtimedwait` 的 siginfo 因此也多了 `si_uid` 和子进程的结束状态。
- Ubuntu 的 `script`、`scriptreplay` 能用了。测试：`test-wait.c` 的 `signal_files()`。
- 和 Linux 的差别：同一个信号排队多次只算一次（实时信号也是，`ssi_int` 只有定时器的有值）；没有专门支持 `EPOLLET`；没有试过通过 socket 把它传给别的进程。

### M6.12 应用兼容性（12-25）

- **Vulkan 黑屏**：以前向应用报告有 Vulkan，其实是 CPU 算的 SwiftShader，画面也到不了窗口。新的 Flutter 应用（Impeller）优先选 Vulkan，就是全黑。现在有显卡 OpenGL 时，驱动如实返回 0 个设备（`ro.x86dbt.vulkan=none`，`vulkan-icd.c`），特性列表里也没有 Vulkan，应用自己退回 OpenGL ES。`X86DBT_VULKAN=1` 恢复旧样子。
- **安卓的 ANGLE 名单**：13 个游戏（Minecraft 等）被系统指定用“OpenGL 转 Vulkan”，在这里等于 CPU 渲染。`android-init.c` 在没有人设过时把它们设为 `native`。
- **`GL_HALF_FLOAT_OES`（0x8D61）**：ANGLE 的 ES3 接口不认，顶点属性没设上，之后 `glDrawElements` 读空地址。`gl-driver.c` 换成 `GL_HALF_FLOAT`。Minecraft 的画面因此完整。
- **低 2 GB 地址用光**：Berberis 的代码全部要放在 2 GB 以下（`MAP_32BIT`），我们翻译它的 32 MB 块也在那里，大应用有约 25 块。满了以后每次申请都要扫一遍再失败（10 毫秒级），Minecraft 建世界停在“正在加载资源包”，3 分钟没过。
  - 翻译块改放 2–4 GB（`get_slab_for`）；没有空位后 1 秒内直接回答没有（`g_low_full_until`）。
  - `munmap` 以前只还内存不还地址。现在 2 GB 以下的记下来，满了时把没人用的还给 Windows（`low_give_back`）。
  - 之后建世界约 1 分钟进入游戏，能走动、转视角。
- **安装器**：`lib/x86_64` 的库不到 `lib/arm64-v8a` 一半时按 arm64 装（安卓默认选 x86_64，应用缺库就崩）。验证用的是同一段脚本，没有真的拖文件。
- 关掉竖屏应用在宽窗口里的教学框（它教的分屏这里没有）。
- 测试：`test-jit.c` 的 `low_memory()`，`test-gl.c` 的半精度浮点。

| 应用 | 结果 |
|---|---|
| Activity Manager 5.3.4、LibChecker 2.4.2、Breezy Weather 6.1.1、Termux 0.118、酷安、PiliPlus 2.2.1 | 能用（只看了首页） |
| PixelWorld nightly | 修好，约 6–10 秒进首页 |
| Minecraft 1.19.22 | 修好，进了世界；900×560 窗口约 25 帧/秒，进程占约 3 GB 内存 |
| InstallerX 1.7、设备信息 2.9.16、MT 管理器 2.26.8 | 能启动，停在用户协议（没有替用户同意） |
| 米游社 2.92 | 能启动到选游戏页；图床在这条线路上不通（Windows 直接下载也超时），有一次随后自己退出 |
| DevCheck 6.61 | 装不上：APK 是拆分包的一部分，真机也一样 |
| 网易云 | 起不来，和以前一样 |

- **没做**：Minecraft 的帧率和内存没有优化；它没有 Google 服务，登录没有试；没有真正的显卡 Vulkan（虚拟机里没有）；横屏应用在竖着的标签页窗口里不会自己变横。
- 工具：`compat.sh <包名> <秒> [apk]`、`low.py <winpid>`（低 4 GB 里有什么）、`armst.py`/`armstr.py`（arm64 线程的寄存器、它在处理的字符串）。

### M6.13 Minecraft 的帧率（12-25）

- **不是显卡**：窗口从 480×320 到 1700×1000（像素差 11 倍）帧率一样，显卡占用约 5%。
- **慢在第一次玩**：译文还没有保存过，要边玩边翻译。有保存的译文后，改动前后都是 61 帧（到刷新上限），走动、大窗口也是。
- **从零翻译时**（`X86DBT_KEEP=0`，同一个世界，进世界后连续三段各约 16 秒）：

| | 改动前 | 改动后 |
|---|---|---|
| 帧/秒 | 11.4 → 14.5 → 18.1 | 28.9 → 35.3 → 33.9 |
| 进程累计 CPU | 559 秒 | 414 秒 |

- **原因**：间接跳转的快查表用地址低 16 位当格号，Berberis 新生成的代码按 64 字节对齐，只用得到约 1000 格。4 秒里主线程有 2.1 万个目标，互相挤掉，每次走 `dispatch()` 并独占 `g_xlate_lock`（主线程 40% 的时间）。
  - 格号改用 `crc32` 指令（不动标志位），见 `table_entry`、`emit_lookup`。
  - 已知的目标、跳转点又不能再记更多时，只用共享锁。
- **同时修了一个会卡死的老错误**：一段保存的译文里，每个调用返回点都复制一份剩下的指令表，总量没有算进预留，跨过已提交的内存就出错；出错的线程拿着 `g_xlate_lock`，异常处理又要它，整个进程停住。现在返回点共用主表（`BlockHead::insn`），写之前先提交。实际碰到过一次。
- 首次进世界的头 30 秒仍会掉到几帧（正在翻译）。游戏进程仍占约 2.6–2.8 GB。
- PiliPlus 启动 3.5–4.0 秒，没有变慢。
- 工具：`bt.exe <winpid>`（准确展开所有线程的调用栈，查锁死用；`bt.cpp`、`bt.ps1`）、`miss.py`（一条线程因什么目标进 `dispatch`）、`swaps.sh`（准确的帧率，要 `X86DBT_GLSTAT=1`）、`mccold.sh`/`mcgo.sh`/`mcfps.sh`/`mcwalk.sh`（Minecraft 的对比流程）。

### M6.14 常用应用兼容性（12-25，第二批）

从各家官网和 F-Droid 下载了 23 个应用，逐个安装、启动、截图。国内应用的协议没有替用户同意，所以大多只看到协议页。

| 应用 | 结果 |
|---|---|
| 微信 8.0.81、支付宝、淘宝、B 站、百度地图、WPS、QQ 音乐（都是 arm64） | 能启动，停在登录或隐私协议页 |
| 抖音 32.2.6（官网包名是 `com.ss.android.ugc.aweme.mobile`） | 能刷视频；刚装好的头几分钟很卡，之后 40–53 帧/秒；再次启动 2.4 秒。崩溃已修（见 M6.15）；用户碰到过一次“无法加载”，没有重现 |
| Telegram、Signal、Element、K-9、AntennaPod、NewPipe、Organic Maps、VLC、mpv、LocalSend、RetroArch、Firefox | 能启动到首页、引导页或权限提示 |
| KOReader | 能启动，停在“允许管理所有文件” |
| 京东 | 装不上：官网的包只有 32 位库，这里只有 64 位 |
| 优酷 | 自己退出，提示“您的安装包非32位安装包”。`Build` 里的架构已经是 arm64-v8a，它查的是别的；没有去拆它，也没有改设备属性 |

修好的：

- **画面服务崩溃（KOReader）**：应用用 16 位色的缓冲时，ANGLE 不给它建图像，surfaceflinger 随即 `SIGABRT`，整个安卓界面跟着重启。
  - `linux_gl.inc`：565、888 在显卡上改用 RGBA，CPU 读写时转换（`GlBuffer::wide`）。
  - 视频的 YUV（YV12、NV21、YCbCr_420_888）以前没有做，现在在 CPU 上转成 RGBA（`yuv_to_rgba`，SSE2）。`MediaCodec` 直接输出到窗口能用了：360p 约 100 帧/秒，720p（画面简单）约 116 帧/秒。色彩按行数选 BT.601 或 BT.709，不看缓冲自己的说明；没有 HDR。
  - 不认识的格式显示成黑色，不再让系统崩溃。
- **多重采样的显示配置**（Telegram 的开头图标是空的）：以前一个都没有，要求它的应用就不画。现在有 4 倍采样的三种，是真的采样（`GlSurface::config` 3，合并在 `copy_flipped`）。只有明确要求的应用才会选到。
- **命名管道 `mkfifo`**（Element 一启动就崩溃，Realm 数据库要用）：以前 `mknod` 没有实现。`linux_fifo.inc`，做法和伪终端一样；文件用 Windows 的“系统”属性标记。
- **应用换任务时窗口被拆掉**（K-9）：第一个页面结束、马上在新任务里继续的应用，窗口会消失。`Windows.java` 的 `gone()` 等最多 0.3 秒，找同一应用的新任务接着用。
- **应用先按手机尺寸启动、再改成标签页的尺寸**：Telegram 在平板布局里因此是空的。现在一开始就用标签页的尺寸（`app_config`）。
- **网卡选错**：开着代理或 VPN 时，安卓看到的是虚拟网卡的地址（198.18.0.1）。现在优先选有网关的以太网或 Wi-Fi；DNS 仍用 Windows 首选的那个。连接本身一直是 Windows 决定怎么走，没有变。
- **组播**：以前加入组播只是假装成功。现在 `IP_ADD_MEMBERSHIP`、`MCAST_JOIN_GROUP` 等是真的（只有 IPv4）。LocalSend 因此能发现局域网里的设备。Windows 上同时开着 LocalSend 时端口冲突，要关掉一个。

- 测试：`test-gl.c` 的多重采样，`ubuntu-test.sh` 的命名管道和组播。YUV 和窗口的两处没有自动测试，是人工看的。
- 知道但没做：surfaceflinger 崩溃重启后，媒体库进程报过 `SQLITE_PROTOCOL`；Firefox 单独跑时主进程约 1.2 GB，8 GB 的机器上和别的应用一起开过一次把提交内存用光，安卓按保护措施自己结束了。
- 工具：`many2.sh <名:包名:秒>...`（装、开、截图、卸）、`shots.sh`（开后隔几秒截图）、`warm.sh`（重启后的帧率）、`ag.py`（整个进程按调用栈汇总）、`axml.py`（APK 的包名和入口）、`memw.ps1`。

### M6.15 安卓自己的 IP、抖音崩溃、开机动画（12-26）

- **网络模式**（`linux_box.inc`，设置用 `network.ps1`，下次启动安卓时生效）：

| | shared（默认） | nat | bridge（直通） |
|---|---|---|---|
| 安卓的地址 | 和 Windows 一样 | 10.0.2.15，Windows 是 10.0.2.2 | 局域网里另一个地址 |
| Windows 访问安卓 | 127.0.0.1 | 127.77.0.2 | 那个地址 |
| 局域网访问安卓、互相发现 | 能 | 不能 | 能 |
| 同一个端口两边都能用 | 不能 | 能 | 能，除非 Windows 的程序独占端口 |

  - 没有自己的协议栈，也没有虚拟网卡：连接仍由 Windows 建立，走哪条线路也由它决定（代理照常有效），只在主进程里换地址。所以直通模式下 MAC 和 Windows 相同，访问外网时对方看到的也和 Windows 一样；只有局域网内的 TCP 连接和指定了端口的 UDP 用自己的地址。
  - 安卓的 127.0.0.1 在后两种模式里是 127.77.0.1，和 Windows 的分开。UDP 在 NAT 里像路由器一样换端口（`box_port` 是安卓以为的端口）。直通时回环地址和另一个地址之间的 UDP，Windows 不让发，走第二个 socket（`box_other`）。
  - 直通要给网卡加第二个地址：`network.ps1 bridge` 找一个没人用的（.240 往下），弹窗要管理员确认；`SkipAsSource`，Windows 自己不用它；网卡用 DHCP 时先打开 `dhcpstaticipcoexistence`。`network.ps1 remove` 撤销。**加地址这一步没有真的执行过**，只试了找地址；直通的逻辑是借用现有地址测的。
  - 只有 IPv4。NAT 和直通里 adb 应当用 `adb connect 127.77.0.1:5555`，因为 adbd 只监听回环地址（没有试过；以前这里写的 127.77.0.2 是错的）。NAT 不把组播传出去。
  - 测试：`test-box.ps1`/`test-box.py`（在 Ubuntu 里跑，Windows 是另一方），NAT 已加进回归。`X86DBT_NET=nat` 或 `"bridge 地址"` 临时指定。
- **抖音第二次启动就崩溃**：YV12 缓冲少了内存。安卓规定颜色平面的行宽是 16 的倍数，minigbm 按 64 对齐算好了，我们为了 SwiftShader 又改回真实宽度（720 宽的视频是 360，应该是 368 或更多），应用写到末尾就越界。现在 8 位的缓冲不改（`linux_drm.inc`，`CREATE_DUMB`）。以前颜色平面的行也是错开的。
- **开机动画跑到右边**：动画按整个显示器画；安卓在开机中途自己套用上次的窗口大小，之后只剩左上角那块。那时我们的服务还没有启动，改不了投影，所以窗口保留最后一张好的画面，直到动画结束（`Shared::boot_picture`、`gl_show`）。靠安卓日志里 “Display with ID 0 updated” 这行判断时机。
- 调试：`X86DBT_HOLD=秒`，进程因信号要结束时先停住，好用 `armst.py` 看寄存器。
- 问过能不能用 LineageOS 23（安卓 16）：需要 x86_64 的系统镜像。它有 `virtio_x86_64` 和模拟器两种编译目标；没有查到官方现成的 23 版 x86_64 下载。没有试。

### M6.16 网易云音乐能打开了（12-26）

- 官网最新版 **9.6.48**（12 月 18 日构建）不再像 9.6.22 那样自己退出。我们没有为此做什么：里面仍有同一个加固库 `libnesec-x86.so`，差别是新版本自己的，还是 9.6.22 之后我们补的东西起了作用，没有分开试。
- 同意协议后卡死（主线程等 Cookie 存储，后者在 `NEDeviceID.getWifi` 里等 netlink 的回答），是我们的错，已修：
  - 它用 `RTM_GETADDR` 查地址时只设了 `NLM_F_DUMP` 两位中的一位（`0x100`）。Linux 对查询只要有任意一位就算，我们要求两位都有，于是既不列出也不报错。
  - 现在：查单个网卡会回答，没有就回 `ENODEV`；不支持的查询回 `EOPNOTSUPP`；应用查网卡硬件信息时发送就失败（`EACCES`，按 SELinux 策略的规定，没有在真机上核对）；netlink 的 `SO_RCVTIMEO` 有效。
  - `X86DBT_MISSING=1` 会列出回答了错误的 netlink 查询。测试：`test-unix.c` 的 `netlink()`。
- 现状：能到登录页，启动约 10 秒；登录和播放没有试（要用户自己登录）。横向窗口里登录页的文字会和广告重叠，是它按细长屏幕排的。
- 下载：`https://music.163.com/api/android/download/latest2` 是 32/64 位合包，`latest` 只有 32 位。经代理很慢，直接走网卡（`curl --interface`）2 秒。

### M6.17 从零安装、README、wKernel64（12-26）

- 用户同意公开推送：远端 `origin`（GitHub `zhuzhi-09/apk2win`，公开仓库）。仍然只在用户开口时推送。
- **从零安装验证过**：解出全新的安卓目录 → `install.ps1` → `android.ps1`，第一次 43 秒到桌面，第二次 32 秒，没有崩溃的服务。以前有三样东西只在手工改过的目录里有，都补上了：
  - `install.ps1`（新）：把 `build.ps1` 的产物放进安卓目录。`iptables-restore`、`ip6tables-restore` 在安卓里是链接，要换成我们的文件。
  - 模块清单 `/apex/apex-info-list.xml` 以前开机中途才写，第一次开机时 `linkerconfig` 和 `servicemanager` 都读不到，系统起不来。现在 `android-init` 先运行 `x86dbt-apexd list`。
  - `E:\DevTools\dl\sysimg36\system.img` 是早期只含 system 分区的旧文件，解包会报找不到 `app`；要用完整的（`fetch-android16-x86_64.py --extract-system-img` 得到的就是）。
- 没有重新验证的：重新下载镜像、在另一台电脑上编译。
- `README.md` 重写，讲现在的主线；旧的（Robolectric 路线）移到 `docs/robolectric.md`。
- x86_64 内核单独开源为 **wKernel64**（`https://github.com/zhuzhi-09/wKernel64`），面向 Linux 发行版。引擎源码两边各有一份，**以 apk2win 的 `experiments/x86dbt` 为准**（用户定的）：只在这里改，跑完回归后用 `tools\sync-wkernel64.ps1` 复制过去，在那边编译、测试、提交。
- arm64 内核单独开源为 **wKernel-AArch64**（`https://github.com/zhuzhi-09/wKernel-AArch64`），**以那个新仓库为准**（用户定的，和 x86_64 相反）：以后只在那边改。这里的 `native/` 留作历史，不再动，也不把修复搬回来；它还带着新仓库里已修好的错误（向别的进程发 `kill`、`O_NOFOLLOW` 的值、`F_GETFL`、覆盖链接的改名、带冒号的文件名、`rmdir`/`mkdir`）。

### M6.18 扩大应用测试（12-27，第三批）

用户的筛选标准：有 Windows 客户端的先不测，浏览器除外。定了 20 个，10 个拿到了官网、GitHub 或 F-Droid 的安装包；其余 10 个用户同意用应用宝的。应用宝的下载有防机器人检查，没有绕过，由用户用自己的浏览器下载，再按应用宝给的 MD5 核对。用户允许替他点这 20 个应用的隐私协议；登录和系统权限不替他点（通知一律点“不允许”）。

| 应用 | 结果 |
|---|---|
| 知乎 11.21、美团 12.71、StreetComplete 65.1 | 能用到首页或地图；知乎第一次启动 18 秒，第二次 8 秒 |
| 菜鸟 8.11、Keep 9.1 | 到登录页 |
| Mihon 0.21.3、OsmAnd 5.5.4 | Mihon 停在引导页（要选文件夹）；OsmAnd 到地图，没有下载离线地图 |
| Brave Beta 1.103（x86_64） | 修好四处后能打开网页（维基百科首页） |
| 快手 14.8 | 第一次能刷视频，但很卡（刚装好在翻译，CPU 100%，同时可用内存只剩几百 MB）。**之后每次启动约 10 秒退出**：它后来下载的安全组件（`files/.0/lib/…/libweapon*.so`）让 x86 一侧跳进 arm64 的代码。没有去分析它 |
| 携程 | 官网给的是 2023 年的 32 位包，没有装 |
| 12306 5.9、得物 6.7、番茄小说 7.5、米家 11.10（应用宝） | 12306 到引导页，得物、番茄小说到首页，米家到选地区。得物启动约 15–23 秒 |
| 个人所得税 2.3（应用宝） | 打不开：加固壳没有还原主界面的代码，`MainActivity` 没有调 `super.onCreate()`，安卓结束了它。没有去分析 |
| 小红书、拼多多、大众点评、滴滴（应用宝） | 应用宝网页给的都是 32 位包，没有装 |
| 微博（应用宝） | 用户的下载停住了，没有测 |

修好的：

- **登录页、支付页在标签页里全黑**：这些窗口设了 `FLAG_SECURE`，而标签页的虚拟屏幕没有标成安全的，安卓就把它涂黑。现在屏幕带 `VIRTUAL_DISPLAY_FLAG_SECURE`；shell 没有资格建这种屏幕，所以 `Desktop.java` 从 root 退到 **system**（以前是 shell）。Windows 自己的截屏仍然能截到它们。
- **服务还没起来就打开的应用留在主屏幕**：`Windows.java` 的 `adopt()` 在得到窗口尺寸后的 5 秒里，把正在显示的应用接进标签页。
- **开机时主窗口最小化着，应用就没有标签页**：拿不到窗口尺寸就什么都没告诉服务。现在用窗口恢复后的尺寸（`app_config`）。
- **创建描述符的调用不检查标志**（`memfd_create`、`eventfd2`、`pipe2`、`dup3`、`accept4`、`epoll_create1`、`timerfd_create`、`inotify_init1`）：Chromium 用错误的标志试探有没有这个调用，拿到成功就自己退出。
- **`eventfd` 传给别的进程后不能用**：`linux_event.inc`，传出去的那一刻搬到第一个进程里，像命名管道那样。只是 fork 继承的仍然各有一份。
- **`mmap(MAP_FIXED)` 盖在正在使用的内存上不是一步完成**：别的线程这时读到，会收到不该有的 `SIGSEGV`。现在登记正在换的范围，撞上的线程等它换完再试（`SwapScope`、`wait_for_renewal`）；memfd 不再先露出一段零。普通文件的私有映射仍然会先是零。
- **`EFAULT`**：`getrlimit` 等几个调用的结果地址不可写时，现在返回错误（`bad_answer`，只管表里那几个；其他调用遇到坏地址仍然会让进程以 98 退出）。Chromium 的网页进程故意这样试。
- **跳到不能解码的地方**不再让进程以 99 退出，而是像真机那样给 `SIGILL`，那里不是代码就给 `SIGSEGV`。
- **译文区写满时进程以 99 退出**（`VirtualAlloc commit code slab failed (0)`，得物）：Berberis 的代码整块翻译，最大的一块有 59 KB，要预留 542 KB，而选区时只保证剩 256 KB。现在 `get_slab_for` 按实际需要挑。178 万块里大于 24 KB 的约 200 块，所以少见，大应用用得久才碰上。
- **`fork` 时编号的地址是空的**：带 `CLONE_CHILD_SETTID` 而没有给地址，Linux 不当错误，我们写了空地址，子进程以 98 退出（番茄小说）。
- `SO_COOKIE` 是 8 字节（netd 一直在日志里抱怨）。
- 测试：`test-unix.c` 的 `refused()`、`flags()`、`events()`、`replaced()`。标签页的三处没有自动测试，是人工看的。换身份后，Windows → 安卓的剪贴板看到过能用；安卓自己的剪贴板浮层因此又弹出来，改用 `setPrimaryClipAsPackage` 以 shell 的名义写，就不弹了。安卓 → Windows 没有重新试。
- 调试：`X86DBT_SEGV` 现在还打印出错的那一页的状态和这个线程最后 40 次系统调用；`=2` 时连空指针、`int3` 也打印。

注意：

- 使用手册在 `docs/guide`、`docs/help`、`docs/more`（12-27，对照代码核对过），用 VitePress 做成网页 <https://zhuzhi-09.github.io/apk2win/>：推送 `main` 时 `.github/workflows/docs.yml` 自动更新。安装步骤和试过的应用在 README 的 `#region` 里，网页引用它们，不要另写一份。本地预览：`docs` 里 `npm install`、`npm run dev`。核对时发现、还没改的：应用的窗口不接受拖进来的 APK，只有主屏幕接受；从 `bridge` 直接换成别的方式，加的地址会留在网卡上。
- 有标签页时，`input tap` 不带 `-d <屏幕号>` 会点到主屏幕上；屏幕号从 `dumpsys activity activities` 里查。
- `uiautomator dump` 挂住过一次（菜鸟的权限框），要用 `timeout` 包着。
- 启动器的 RenderThread 在一次开机时崩溃过（`libhwui`，空指针），之后没有重现，原因不明。
- 有一次 Windows 的提交内存只剩 290 MB，`memory_guard` 结束了安卓。页面文件没来得及变大。

### M6.19 图标（12-27）

- 图标是安卓机器人站在一个窗口前面（用户选的方案 D）。`experiments/x86dbt/icon/make.py` 画出 `icon.svg`、`icon-small.svg`（16 到 24 像素用，部件更少更大）和 `apk2win.ico`；`dbt.rc` 把它编进 `dbt.exe`。
- `android_icon(n)`（`linux_away.inc`）按要的大小从 exe 里取，标题栏、标签、任务栏和时钟旁边都用它；exe 里没有图标时（例如 wKernel64 那份）退回系统的默认图标。
- 机器人按 CC BY 3.0 使用，必须署名：`NOTICE`、`README.md`、网页页脚都写了。Windows 徽标不能用（微软的商标规定）。
- 手册里的图改成了矢量图。`dbt.exe` 换图标后跑过全部回归（27 项通过）；窗口上的图标是人工看的。

### M6.20 `/proc` 和 `statfs` 照真机补齐（12-27）

起因是反重力查 DevCheck 闪退时列出的几处差异。逐条和用户的真机（安卓 16，Termux，没有用 root）比过再改：

- **`statfs`、`fstatfs`**：以前除了两个目录都说是 ext4，也不管名字存不存在。现在 `/proc`、`/sys`、`/dev`、`/dev/pts`、`/sys/fs/cgroup`、memfd、管道、套接字各报各的类型，数字和真机一致；不存在的名字给 `ENOENT`，没有的描述符给 `EBADF`（`fs_stat`）。
- **`/proc` 里文件的 `fstat`** 和按名字 `stat` 的结果一样（以前编号和属主都是 0）。
- **`/proc/self/maps`** 按地址排好，`[stack]` 在它该在的位置，不再和栈底的保护页重叠。
- **`/proc/self/map_files`**：以前是空的。真机上普通应用能列出自己的，每个有文件的映射一个链接，能读出指向哪里，没有特权打不开（`EPERM`）。进程不可转储（`PR_SET_DUMPABLE` 为 0，换身份后就是这样）时整个目录打不开（`EACCES`）；这一条是按内核的规则写的，手机上没有条件验证。别的进程的仍然是空的。
- 没有做：`ptrace`。真正实现是大工程，只对自检回答“成功”就是造假。
- 测试：`test-unix.c` 的 `procfs()`，在改之前的程序上会失败。`events()` 里有一处竞争（两次写之间就读），偶尔误报，也改了。

DevCheck 6.81 仍然在同一个地方退出：它的保护组件（Google Play 的自动完整性保护）不让它运行，和上面几条无关。没有分析它，也不隐藏 Berberis。

**DevCheck 5.48 能用**（12-27，用户从 APKMirror 下载，签名和 6.61、6.81 相同）：这一版没有那层保护，装 `base` 加 `split_config.x86_64` 就行，不经过 Berberis。信息面板、硬件、系统三页都看过，处理器、频率、内存、`/data` 大小和电脑一致。

- 它面板上的存储写 512 GB：安卓把 `/data` 和 `/system` 所在分区的大小相加再往上取整，而我们两处都报整块盘的大小（120 GB）。没有改。
- 它的画面一直在动，`uiautomator dump` 拿不到内容，要看截图。
