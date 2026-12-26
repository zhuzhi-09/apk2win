<img src="docs/public/logo.svg" alt="" width="96" align="right">

# apk2win

在 Windows 上直接运行 Android 应用：不用虚拟机，不用 WSL，不需要管理员权限。

现在的做法是在普通的 Windows 进程里运行一套完整的 **Android 16（x86_64）**：真正的 ART、系统服务和桌面。Linux 系统调用由我们自己实现，x86_64 代码经过一层很薄的翻译，图形交给 Windows 的显卡驱动（ANGLE / Direct3D 11）。每个应用是一个 Windows 窗口，或者一个窗口里的标签页。只有 arm64 版本的应用也能运行，由 [Berberis](https://android.googlesource.com/platform/frameworks/libs/binary_translation/) 加 [Digitalis](https://github.com/YHYxxc/vendor_digitalis_prebuilts) 转译。

> 这是一个实验项目，由个人开发，不是成品。能不能运行某个应用，只有试了才知道。

*Runs a real Android 16 userland on Windows in user mode, without a virtual machine, WSL or administrator rights. An x86-to-x86 translator plus our own implementation of the Linux system calls; graphics go through ANGLE to Direct3D 11. The documentation is in Chinese.*

只想在 Windows 上跑 x86_64 的 Linux 发行版（例如 Ubuntu）？同一个内核单独放在 **[wKernel64](https://github.com/zhuzhi-09/wKernel64)**。arm64 的版本在 [wKernel-AArch64](https://github.com/zhuzhi-09/wKernel-AArch64)，慢很多。

## 现在能做什么

- 约 16 秒启动到桌面（在下面这台测试机上）。
- 每个应用一个窗口或标签页，可以改大小、放进任务栏；关机、收起、最近任务都在标题栏。
- 键盘、中文输入法、鼠标、滚轮、剪贴板、声音都接到了 Windows；把 APK 拖到主屏幕上就会安装。
- 显卡加速的 OpenGL ES 3.0；系统解码的视频可以直接显示。
- 翻译好的代码会保存下来，应用第二次启动快得多。
- 网络可以和 Windows 共用地址，也可以给安卓单独的地址（NAT 或直通）。
- `adb` 和真机一样，在开发者选项里打开。

### 试过的应用（2026 年 12 月 25–27 日）

<!-- #region tested -->

| 结果 | 应用 |
|---|---|
| 能用，或能刷视频、进游戏 | 酷安、PiliPlus、Termux、LibChecker、Breezy Weather、PixelWorld、抖音、Minecraft 1.19、Brave、StreetComplete |
| 能打开，只看到首页、登录页或协议页 | 微信、支付宝、淘宝、B 站、百度地图、WPS、QQ 音乐、网易云音乐、Telegram、Signal、Element、K-9、AntennaPod、NewPipe、Organic Maps、VLC、mpv、LocalSend、RetroArch、Firefox、KOReader、知乎、美团、菜鸟、Keep、Mihon、OsmAnd、铁路 12306、得物、番茄小说、米家 |
| 用不了 | 只有 32 位库的应用（例如京东官网包，应用宝网页上的小红书、拼多多、大众点评、滴滴）、优酷（自己检查设备后退出）、快手（第一次能用，之后每次启动约 10 秒就退出）、个人所得税（启动就退出） |

“能打开”只说明启动了，没有逐个功能测过。登录、支付、扫码、摄像头这类功能大多没有试。

<!-- #endregion tested -->

## 需要什么

<img src="docs/images/works-on-my-machine.svg" alt="徽章：在我的机器上能跑" title="在我的机器上能跑" width="130" align="right">

<!-- #region needs -->

- 64 位 Windows 11。开发和测试只在一台机器上做过：6 核、8 GB 内存。
- 内存 8 GB 能用但偏紧，安卓本身约占 2–3 GB，大应用还要另加 1–3 GB。
- 约 10 GB 磁盘：下载的镜像 3 GB，解出来的系统 2.5 GB，其余留给应用和保存的翻译结果。编译工具另算。
- 编译工具：
  - Visual Studio Build Tools（C++）和 Windows SDK
  - Android SDK：build-tools 35、platform android-35、NDK 30
  - JDK 17 或 21，Python 3
  - 带子模块的 [azahar-emu/dynarmic](https://github.com/azahar-emu/dynarmic) 源码，只用其中的 Zydis

工具的位置写在 [`tools/paths.json`](tools/paths.json)，也可以用环境变量覆盖（`ANDROID_HOME`、`A2W_NDK`、`A2W_MSVC`、`A2W_WINSDK`、`A2W_DYNARMIC_SRC` 等，见 [`tools/env.ps1`](tools/env.ps1)）。

<!-- #endregion needs -->

## 从头装起来

<!-- #region install -->

系统镜像要你自己从 Google 下载（下面第一条命令会做），仓库里没有，也请不要再分发。

```powershell
pip install ext4

# 1. 下载 Android 16 x86_64 镜像（约 2 GB）和 Digitalis，再解成一个目录
python tools\fetch-android16-x86_64.py --extract-system-img
python tools\extract-android16-rootfs.py

# 2. 编译
.\experiments\x86dbt\build.ps1

# 3. 把我们的驱动和服务放进安卓目录；第一次会下载 ANGLE（约 150 MB）
.\experiments\x86dbt\install.ps1

# 4. 启动
.\experiments\x86dbt\android.ps1
```

从全新解出来的系统启动，第一次约 45 秒到桌面，之后越来越快，稳定后约 16 秒。语言一开始跟随 Windows 的区域格式，在设置里可以换。

<!-- #endregion install -->

### 操作

**怎么用、出了问题怎么办，见[使用手册](https://zhuzhi-09.github.io/apk2win/)**（[仓库里的版本](docs/manual.md)）。

| Windows | 安卓 |
|---|---|
| 左键 | 触摸 |
| 右键 | 长按 |
| 滚轮 | 滚动 |
| Esc、鼠标侧键、标题栏的箭头 | 返回 |
| 把标签拖出标题栏 | 变成单独的窗口 |
| 把 `.apk` 拖到主屏幕上 | 安装 |

### 网络

```powershell
.\experiments\x86dbt\network.ps1 shared   # 和 Windows 共用地址（默认）
.\experiments\x86dbt\network.ps1 nat      # 安卓用自己的内部地址 10.0.2.15
.\experiments\x86dbt\network.ps1 bridge   # 局域网里单独一个地址，要管理员确认一次
```

下次启动安卓时生效。`bridge` 里给网卡加地址的那一步还没有实际执行过。

## 工作原理

```
Windows 进程 dbt.exe（每个安卓进程对应一个）
 ├─ 翻译器：x86_64 → x86_64，改写 syscall、fs/gs、跳转，其余指令原样执行
 ├─ Linux 内核接口：进程、信号、内存、文件、socket、epoll、futex、binder、ashmem……
 ├─ arm64 应用：Berberis / Digitalis 先转成 x86_64，再经过上面的翻译器
 └─ 辅助进程：窗口、ANGLE（Direct3D 11）、声音、输入法、剪贴板
```

- `fork` 用的是 Windows 没有公开文档的 `RtlCloneUserProcess`，以后的 Windows 版本有可能改变它。
- 翻译器自己的开销很小：同一个测试程序约为 Windows 原生的 0.88–1.01 倍耗时。arm64 代码要慢几倍。
- 细节见 [`experiments/x86dbt/README.md`](experiments/x86dbt/README.md)（英文）和 [`docs/x86dbt-process-model.md`](docs/x86dbt-process-model.md)。完整的开发记录在 [`HANDOFF.md`](HANDOFF.md)。

## 限制

- **不是安全沙箱。** 安卓里的程序以你的 Windows 用户身份运行。不要用它跑不信任的应用。
- 不支持 32 位应用。
- 没有 Google Play 服务。依赖它的登录和推送用不了。
- 应用能如实看到这是 x86 设备、测试版系统、SELinux 不强制。会检查这些的应用可能拒绝运行，我们不伪装，也不绕过应用的保护。
- 只有 OpenGL ES 3.0，没有显卡加速的 Vulkan。
- 没有麦克风、摄像头、蓝牙、定位、指纹和传感器。
- 应用装好后的头几分钟会比较卡，因为代码要边跑边翻译。

## 仓库里还有什么

项目换过几次路线，旧的都还在：

| 位置 | 内容 |
|---|---|
| [`experiments/x86dbt/`](experiments/x86dbt) | **现在的主线**：x86_64 的安卓 16 |
| [`native/`](native)、`wkernel.ps1` | wkernel：用 dynarmic 运行 arm64 的 Linux 和安卓，速度慢得多，不再是重点。能跑 Linux 的部分单独放在 [wKernel-AArch64](https://github.com/zhuzhi-09/wKernel-AArch64) |
| [`src/`](src)、`apk2win.ps1` | 最早的路线：把 DEX 转成 JVM 字节码，在 Robolectric 上运行，说明在 [`docs/robolectric.md`](docs/robolectric.md) |

## 测试

```powershell
.\experiments\x86dbt\regress.ps1
```

需要装好上面的安卓目录；有 `ubuntu-rootfs-amd64`（`tools\fetch-ubuntu.ps1 -Arch amd64`）时会一起测 Ubuntu。跑的时候不要启动安卓。

## 许可证

[Apache License 2.0](LICENSE)，第三方组件见 [NOTICE](NOTICE)。Android 是 Google LLC 的商标，Windows 是微软集团的商标，本项目和 Google、微软都没有关系。

图标里的安卓机器人基于 Google 创作并分享的作品修改，按 [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/) 许可使用。上面提到的应用归各自的作者所有。
