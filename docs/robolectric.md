# apk2win

在 Windows 上直接运行 Android APK，不用虚拟机、不用模拟器镜像。

当前进度：**M2 完成，M3 进行中**。纯 Java 的 APK 能当作普通 Windows 窗口程序运行，F-Droid 上的真实应用 Editor（`org.billthefarmer.editor`）已经跑通：打字、保存文件、菜单、对话框都能用。应用可以在管理器里安装、启动、卸载，也能创建桌面快捷方式。带 arm64-v8a 原生库（`.so`）的应用也能运行了：原生代码在模拟的 ARM64 CPU 上执行，示例 `samples/hellojni` 的 JNI 调用全部可用。真实的 bionic（API 23 `libc.so`）现在也能完成主线程初始化和构造：Apotris 的 `libmain.so` 跑完构造函数、`JNI_OnLoad` 和 SDL 初始化，应用约 5 秒显示首帧（游戏画面还需要 M4 的 GLES）。

DEX → JVM 字节码现在由自研的 `DirectTranslator` 逐条指令翻译（converter c66），不再经过 dex2jar 的中间表示：Breezy Weather、Meshtastic 的全部方法都直接翻译，转换时间分别从 26 秒降到 13 秒、136 秒降到 60 秒，Meshtastic 也因此到了首帧。回归样本里 LibChecker、Breezy Weather、Termux、Device Info 等 10 个应用画面与基线一致。

## 工作原理

```
APK ──► launcher（普通 JVM）
         ├─ 二进制 AndroidManifest.xml → 文本 XML（AxmlDecoder + resources.arsc 名称表）
         ├─ classes*.dex → JVM 字节码 app.jar（自研 DirectTranslator 逐条翻译方法体，dex2jar 只出类骨架），再把 File 路径相关调用改写成 Android 形式
         ├─ rootfs/ 用 subst 映射成一个盘符（虚拟设备的 "/"）
         └─ 在该盘符上启动子 JVM ──► Robolectric 沙箱（真实 AOSP 框架代码，SDK 35）
              ├─ 原生图形模式：Skia/HWUI 的 Windows x64 DLL
              ├─ ActivityStack：startActivity / finish / 结果回传 / CLEAR_TOP / CLEAR_TASK
              ├─ Renderer：只在界面变化时合成所有可见窗口（Activity、对话框、弹出菜单）→ Swing 窗口
              ├─ InputRouter：鼠标 → 触摸，滚轮 → ACTION_SCROLL，键盘 → KeyEvent 或 InputConnection 提交文本
              └─ NativeBridge ──► a2w_native.dll（Rust）
                   ├─ ELF 加载器和动态链接器（RELA、RELR、Android APS2 压缩重定位）
                   ├─ ARM64 CPU：dynarmic JIT（默认）或 Unicorn（APK2WIN_CPU=unicorn，调试用）
                   ├─ 模拟的 JNIEnv / JavaVM：每个函数表项都是一个陷入桩，转去调用真实 JVM 的 JNI
                   └─ libc / liblog / libdl / libm 的高层模拟（malloc、字符串、printf 家族、日志等）
```

### 原生代码（arm64-v8a）

安装时，APK 里 `lib/arm64-v8a/*.so` 解压到 `/data/app/<包名>/lib/arm64/`。转换代码时，应用里的 `native` 方法被改写成调用 `NativeBridge.invoke(...)` 的普通方法，`System.loadLibrary` 改成 `NativeBridge.loadLibrary`。

- **加载：** `.so` 映射进模拟 CPU 的地址空间，先加载它依赖的非系统库，再做重定位，执行 `DT_INIT`、`DT_INIT_ARRAY` 和 `JNI_OnLoad`。导入的系统库函数（`libc.so` 等）由 Rust 实现的宿主函数提供。还没实现的函数调用时打印一次警告，返回 0。
- **调用：** native 方法先查 `RegisterNatives` 注册表，再按 `Java_包_类_方法` 符号名查找。参数按 AAPCS64 放进寄存器和栈，`JNIEnv*` 指向模拟的函数表。客户代码执行到函数表里的桩时触发 `svc` 陷入，Rust 把客户的句柄换成真实的 JNI 引用，再调用宿主 JVM。
- **构建：** `.\native\build.ps1`（`apk2win.ps1` 发现 DLL 不存在时会自动调用）。需要 Rust（MSVC 版）、CMake、VS Build Tools，以及 NDK 里的 libclang。路径默认是这台机器上的位置，可以用 `A2W_TOOLS`、`A2W_NDK`、`A2W_MSVC`、`A2W_WINSDK` 环境变量覆盖。dynarmic 从源码编译：需要带子模块的 [azahar-emu/dynarmic](https://github.com/azahar-emu/dynarmic) 和 Boost 头文件，位置用 `A2W_DYNARMIC_SRC`、`A2W_BOOST` 指定。`.\native\build.ps1 test` 运行测试。
- **bionic 试验库：** 运行 `.\native\fetch-bionic.ps1`，从 unidbg Maven 包提取 Android 6.0 / API 23 的 arm64 系统库到 `rootfs/system/lib64`。运行时会在应用依赖目录找不到依赖时搜索这里的库。该版本用于验证加载路径，兼容性尚未确认；详见 [BIONIC-NOTICE.md](../native/BIONIC-NOTICE.md)。
- **ANGLE（GLES）：** 运行 `.\native\fetch-angle.ps1`，从 Electron 官方 Release（v43.9.2，约 150 MB 压缩包，按官方 SHA-256 校验）取出 `libEGL.dll` 和 `libGLESv2.dll` 放到 `.deps/angle`。原生代码的 OpenGL ES 调用转给 ANGLE，由 Direct3D 11 执行；没有 ANGLE 时 GL 不可用，应用只能走软件渲染。
- **系统字体（可选）：** 运行 `.\native\fetch-misans.ps1`，从小米官网下载 MiSans 全套（简中、繁中、生僻字 L3 和拉丁、阿拉伯、泰文、天城文等 10 个文种，静态字重，约 150 MB）放到 `.deps/misans`。装了之后它就是客体的 Android 系统字体，Java 视图和原生代码（Flutter/Skia）都用它，所有 MiSans 覆盖到的语言都优先用 MiSans（等宽字体除外；谚文、emoji 等 MiSans 没有的字仍用 Noto）；没装或设 `APK2WIN_SYSTEM_FONT=aosp` 时用 Robolectric 自带的 AOSP 字体（Roboto、Noto）。MiSans 可免费商用，许可要求注明使用了 MiSans、不得修改字形。
- **调试：** 设置环境变量 `APK2WIN_NATIVE_TRACE=1`，会打印库的加载地址、依赖和 RegisterNatives。

## 虚拟文件系统

`rootfs/` 就是虚拟设备的根目录 `/`：

| Android 路径 | 实际位置 |
|---|---|
| `/data/app/<包名>/` | 已安装的应用：`base.apk`、`app.properties`、`icon.png`，以及转换好的代码 `oat/` |
| `/data/user/0/<包名>`（`/data/data` 是指向它的 junction） | 应用私有数据：shared_prefs、files、databases |
| `/data/user_de/0/<包名>` | 设备加密存储区 |
| `/storage/emulated/0`（`/sdcard`、`/storage/self/primary` 是指向它的 junction） | 共享存储，含 Download、Documents、DCIM 等 |

启动时，launcher 用 `subst` 把 `rootfs` 映射到一个空闲盘符（从 Z: 往前找），再以这个盘符为当前盘启动应用进程。这样 `/storage/emulated/0/a.txt` 这类路径会直接解析到 `rootfs` 里。多个应用同时运行时共用同一个盘符：每个运行中的 launcher 在 `/data/system/apk2win-users` 里登记自己，最后一个退出的负责取消映射。应用代码里调用的 `File.getPath()`、`File.separator`、字符串拼接 `File`，以及框架里的 `Uri.fromFile()`，都会返回 Android 形式的路径。数据在多次运行之间保留。

## 运行环境

- JDK 21（Robolectric 运行 SDK 35 需要；`apk2win.ps1` 会自动切换过去）
- `.deps/android-all-instrumented-15-robolectric-14663667-2-i7.jar`（207 MB，来自 Maven Central，SHA-1 `b16dd9e0c1d05167e9a3e8910637d0daa20dc732`）
- 首次运行会从 Android SDK 复制 `android.jar`，存为 `.deps/android-35-stubs.jar`（通过 `ANDROID_HOME` 定位 SDK）
- Robolectric 会把原生运行时和约 460 MB 字体解压到 `.cache/tmp`

## 应用管理器

```powershell
gradle -q --no-daemon installDist
.\apk2win.ps1
```

窗口里列出已安装的应用，显示图标和名称。名称按系统语言取，图标从 `resources.arsc` 解析，自适应图标会合成前景层和背景层；找不到能用的位图时显示首字母图标。

- **安装：** 点“安装 APK…”或把 .apk 拖进窗口。同一个包名再装一次就是更新，数据保留。
- **启动：** 双击应用，或点“启动”。每个应用在自己的窗口和进程里运行，可以同时开多个。
- **卸载：** 可以选择保留数据。
- **其他按钮：** 清除数据、打开数据目录、查看日志（`.cache/logs/<包名>.log`）、创建桌面快捷方式（用 javaw 启动，不弹控制台）。
- **创建管理器快捷方式：** 把管理器本身放到桌面。

含 arm64-v8a 原生库的应用会显示“arm64 原生库在模拟 CPU 上运行（实验性）”。只有其他 ABI（armeabi-v7a、x86 等）原生库的应用，启动前会提示可能无法运行。

## 命令行

```powershell
.\apk2win.ps1 install app.apk          # 安装或更新
.\apk2win.ps1 list
.\apk2win.ps1 run <包名|app.apk>       # .apk 会先安装（内容相同就跳过）
.\apk2win.ps1 uninstall <包名> [--keep-data]
.\apk2win.ps1 clear-data <包名>
.\apk2win.ps1 shortcut <包名>          # 桌面快捷方式
.\run.ps1 app.apk                      # 等同于 run
```

| 操作 | 对应 Android 输入 |
|---|---|
| 左键点击、拖动 | 触摸 |
| 滚轮 | 滚动 |
| 右键、Esc、鼠标侧键、导航栏 ◁ | 返回键 |
| 导航栏 ○、最小化窗口 | 主页：应用转入后台（当前 Activity 走 onPause/onStop），还原窗口时 onRestart/onResume |
| 导航栏 □ | 最近任务：打开 apk2win 应用管理器 |
| 键盘 | 按键；在文本框里通过 InputConnection 提交文字，支持中文输入法 |
| 拖动窗口边缘 | 改变屏幕尺寸，触发配置变更 |

`APK2WIN_OPTS` 里每个 `-D` 参数的值如果带空格或分号，要整个加双引号：

```powershell
$env:APK2WIN_OPTS = '-Dapk2win.stats=true "-Dapk2win.script=wait:2000;shot:.cache\shots\a.png;tap:240,150;quit"'
.\apk2win.ps1 run com.example.hello
```

| 选项 | 作用 |
|---|---|
| `apk2win.script` | 脚本化运行（见下表） |
| `apk2win.size=420x780` | 初始窗口大小，单位 dp |
| `apk2win.maxSeconds=N` | N 秒后自动退出，测试时防止卡住 |
| `apk2win.stats=true` | 每 5 秒打印一次循环、绘制、传输耗时 |
| `apk2win.debugInput=true` | 打印按键路由过程 |
| `apk2win.hostJvmArgs="..."` | 给应用进程追加 JVM 参数，用于实验 |
| `apk2win.managerShot=文件.png` | 管理器测试用：截取窗口后退出（可配合 `apk2win.managerSelect=包名`） |
| `apk2win.directTranslate=false` | 转换时退回 dex2jar 翻译方法体（新转换器出问题时临时用；改了要删掉旧 `oat/` 或升版本才会重转） |
| `apk2win.navBar=false` | 不显示窗口底部的导航栏（返回 / 主页 / 最近任务） |
| `apk2win.leanFramework=false` | 用 Robolectric 原版的预插桩 android-all，不用精简过的（对比或排查问题时用） |
| `apk2win.cds=true` | 实验：应用 JVM 用 AppCDS 动态归档（`.cache/cds/host.jsa`），启动快约 25%，但 JDK 21 下可能崩溃，见「性能」 |
| `apk2win.directDebug=true` | 转换时打印每个退回 dex2jar 的方法及原因 |
| `apk2win.directTrace=类->方法` | 转换时打印匹配方法每条指令的寄存器推断状态 |

脚本命令（坐标是帧像素）：`wait:毫秒`、`tap:X,Y`、`swipe:X1,Y1,X2,Y2`、`scroll:X,Y,格数`、`text:文字`（非 ASCII 用 `\uXXXX`）、`key:[ctrl+|shift+|alt+]按键名`（AWT VK 名，如 ENTER、A）、`back`、`resize:WxH`、`shot:文件.png`（Android 帧）、`winshot:文件.png`（窗口实际显示的画面）、`dump`（View 树）、`windows`（窗口列表）、`quit`。

## 性能

启动时间线：每次启动打印一行 `[apk2win] startup: ...`。

- **首帧约 4 到 5.5 秒**（hello 约 3.9 秒，Breezy Weather 约 5.4 秒）。应用 JVM 只用 C1 编译器：启动阶段几千个框架类都只执行一次，C2 优化根本来不及回本。
- **精简框架**：Robolectric 的预插桩 android-all 把约 32 万个框架方法都改成"先查 shadow 再调原方法"的 invokedynamic 桩，而真有 shadow 的方法不到 4000 个。`LeanFramework` 把没有 shadow 的 27 万个调用点改成直接调用原方法，首次运行时生成到 `.cache/lean/<哈希>/`（约 30 秒；之后只有框架 jar 或 apk2win 自身的 jar 变了才重建，新版本放进新目录，不碰正在运行的应用打开着的旧 jar）。Breezy 首帧 6.5 → 5.4 秒，加载的类从 1.97 万降到 1.55 万。`-Dapk2win.leanFramework=false` 退回原版 jar。
- **内存**：应用进程峰值约 290 MB（hello、Editor）到 415 MB（Breezy）。从快捷方式或管理器启动时，启动器把应用交给应用进程后就退出，运行中只有这一个进程；从终端 `apk2win.ps1 run` 启动时启动器（约 45 MB）留下来转发输出和退出码。
- 启动剖析（Breezy）：JVM 启动 0.3 秒；Robolectric 沙箱就绪约 3 秒，几乎全花在沙箱类加载器读取、定义框架类上（共加载约 1.97 万个类，其中约 7100 个是 invokedynamic 生成的 LambdaForm）；应用 `onCreate` 约 2.3 秒；首帧绘制约 0.9 秒。启动后空闲 CPU 接近 0。
- `-Dapk2win.cds=true`（实验）：用 JDK 的 AppCDS 动态归档，Breezy 首帧 6.5 → 4.6 秒；但 JDK 21 下，归档里的沙箱类解析一个未归档的类时会让 JVM 崩溃（Termux 复现），默认关闭。
- **画面没变化时不重画**：通过 View 脏标记、布局请求、窗口变化、ViewRootImpl 绘制回调判断，另有每秒一次的兜底重画。
- **帧传输零拷贝**：Skia 位图直接写进 Swing 双缓冲的底层数组，约 1 到 3 毫秒一帧（原来约 8 毫秒，外加整帧比较和复制）。

## 示例

`samples/hello`：不用 Gradle，只用 SDK 工具构建（`sh samples/hello/build.sh`）。它覆盖了按钮、ScrollView、第二个 Activity、EditText、startActivityForResult 这些场景。

`samples/hellojni`：用 NDK 编译的 arm64-v8a JNI 示例（`sh samples/hellojni/build.sh`）。覆盖按符号名绑定、`RegisterNatives`、字符串往返（`GetStringUTFChars` / `malloc` / `NewStringUTF`）、`snprintf`、`__android_log_print`，以及一个纯计算的 `fib(30)`。`fib(30)` 在 dynarmic 后端上约 8 毫秒，在 Unicorn 后端上约 250 毫秒（真机约 5 毫秒）。

## 路线图

- [x] M1：纯 Java 的 Hello World APK 在窗口里显示，点击可用
- [x] M2：多 Activity、键盘和中文输入、滚轮、返回键、窗口缩放和 DPI、弹出菜单和对话框、虚拟文件系统；跑通 F-Droid 上的 Editor
- [ ] M3：arm64-v8a 的 `.so`
  - [x] Rust 原生层：ELF 加载器和链接器、Unicorn CPU 后端、模拟 JNIEnv、libc 高层模拟，hellojni 跑通
  - [x] dynarmic 后端（默认），Unicorn 保留做调试
  - [x] Linux syscall 基础（`svc #0`、匿名 `mmap`、`brk`、`munmap`、进程身份和时钟查询）
  - [x] 真实 bionic 主线程：`pthread_internal_t`、TLS 槽、libc 构造函数（API 23）
  - [ ] 线程（`clone` / `pthread_create`）、嵌套调用（原生 → Java → 原生）
  - [x] rootfs 文件 syscall：`openat/read/write/close/lseek/ftruncate`
  - [x] 私有文件 `mmap` 与 `fstat/newfstatat`
  - [x] Linux 按页 `mprotect`，dynarmic 受限页访问走权限检查回调
  - [ ] 跑通一个带 `.so` 的 F-Droid 应用（Apotris 已到首帧，游戏画面待 M4）
- [ ] M4：OpenGL ES（ANGLE）；扩大兼容范围
  - [x] EGL/GLES 转发到 ANGLE（D3D11），SurfaceView 显示 GL 画面；Flutter 应用 PiliPlus 由 Skia GL 画出首页
  - [x] AAssetManager 和 Android 系统字体（默认 AOSP 那套，可换成 MiSans），PiliPlus 首页有中文字和图标
  - [x] 原生 socket 走 Winsock、DNS 走 Windows、TLS 根证书取自 Windows 受信任根；PiliPlus 首页加载出推荐视频和封面
- [ ] 以后：用移植的 ART 和框架替换 Robolectric，获得接近真机的速度

## 已知问题

- targetSdk 35 的应用会被强制 edge-to-edge（Android 15 的行为，真机也一样）。用旧版平台 ActionBar 的应用，内容会画在标题栏下面。
- 软件渲染，没有 elevation 阴影，也没有 RenderThread 动画。
- Robolectric 下 `Activity.getCurrentFocus()` 返回 null，输入路由改用窗口根 View 的 `findFocus()`。
- 路径改写只覆盖应用自己的代码和 `Uri.fromFile`。框架内部其他地方，如果把路径显示给用户，仍可能出现 `X:\` 形式。
- 运行期间资源管理器里会多出一个映射盘符。如果应用进程被强制结束，映射会留到下一个应用退出时才清掉。
- 图标解码用的是 Java 自带的 ImageIO，不支持 WebP。只有 WebP 或矢量图标的应用会显示首字母图标。
- 剪贴板还没接到 Windows 系统剪贴板；输入法的组字过程（预编辑文字）不显示，只显示最终提交的文字。
- 原生代码目前的限制：
  - 只支持 arm64-v8a。
  - 所有原生调用共用一个模拟 CPU 和一个栈，按调用顺序串行执行。
  - 不支持嵌套调用（原生代码调 Java，Java 再调原生方法），会抛异常。
  - `pthread_create` 等线程函数还没有实现。
  - libc 只模拟了常用的一部分。
- Robolectric 的 `SystemClock` 是虚拟时钟，在一帧之内不走，所以应用自己测的耗时会显示为 0 毫秒。
- Unicorn 后端默认不编进去（它是 GPL-2.0）。调试要用的话：`.\native\build.ps1 --features unicorn`，这样编出的 DLL 要按 GPL 分发。

## 许可证

apk2win 以 [Apache License 2.0](../LICENSE) 发布，第三方组件见 [NOTICE](../NOTICE)。

`tools/regress/baseline/` 里的截图是各应用在 apk2win 里的运行画面，只用作回归测试基线，界面版权归各应用作者所有。
