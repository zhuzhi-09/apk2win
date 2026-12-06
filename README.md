# apk2win

在 Windows 上直接运行 Android APK，不用虚拟机、不用模拟器镜像。

当前进度：**M2 完成，应用管理器可用**。纯 Java 的 APK 能当作普通 Windows 窗口程序运行，F-Droid 上的真实应用 Editor（`org.billthefarmer.editor`）已经跑通：打字、保存文件、菜单、对话框都能用。应用可以在管理器里安装、启动、卸载，也能创建桌面快捷方式。

## 工作原理

```
APK ──► launcher（普通 JVM）
         ├─ 二进制 AndroidManifest.xml → 文本 XML（AxmlDecoder + resources.arsc 名称表）
         ├─ classes*.dex → JVM 字节码 app.jar（dex2jar），再把 File 路径相关调用改写成 Android 形式
         ├─ rootfs/ 用 subst 映射成一个盘符（虚拟设备的 "/"）
         └─ 在该盘符上启动子 JVM ──► Robolectric 沙箱（真实 AOSP 框架代码，SDK 35）
              ├─ 原生图形模式：Skia/HWUI 的 Windows x64 DLL
              ├─ ActivityStack：startActivity / finish / 结果回传 / CLEAR_TOP / CLEAR_TASK
              ├─ Renderer：只在界面变化时合成所有可见窗口（Activity、对话框、弹出菜单）→ Swing 窗口
              └─ InputRouter：鼠标 → 触摸，滚轮 → ACTION_SCROLL，键盘 → KeyEvent 或 InputConnection 提交文本
```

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

含 arm64-v8a 等原生库的应用能安装，启动前会提示原生代码支持还在开发中（M3）。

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
| 右键、Esc、鼠标侧键 | 返回键 |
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

脚本命令（坐标是帧像素）：`wait:毫秒`、`tap:X,Y`、`swipe:X1,Y1,X2,Y2`、`scroll:X,Y,格数`、`text:文字`（非 ASCII 用 `\uXXXX`）、`key:[ctrl+|shift+|alt+]按键名`（AWT VK 名，如 ENTER、A）、`back`、`resize:WxH`、`shot:文件.png`（Android 帧）、`winshot:文件.png`（窗口实际显示的画面）、`dump`（View 树）、`windows`（窗口列表）、`quit`。

## 性能

启动时间线：每次启动打印一行 `[apk2win] startup: ...`。

- **首帧约 14 到 15 秒**（原来约 25 秒）。应用 JVM 只用 C1 编译器：启动阶段几千个框架类都只执行一次，C2 优化根本来不及回本。
- 刚跑完 Gradle 构建时会慢到 20 秒以上，这台虚拟机内存太紧。
- 剩下的启动时间主要花在 Robolectric 沙箱初始化（约 8 秒）和应用首次 `onCreate`（约 5 秒）。
- **画面没变化时不重画**：通过 View 脏标记、布局请求、窗口变化、ViewRootImpl 绘制回调判断，另有每秒一次的兜底重画。
- **帧传输零拷贝**：Skia 位图直接写进 Swing 双缓冲的底层数组，约 1 到 3 毫秒一帧（原来约 8 毫秒，外加整帧比较和复制）。

## 示例

`samples/hello`：不用 Gradle，只用 SDK 工具构建（`sh samples/hello/build.sh`）。它覆盖了按钮、ScrollView、第二个 Activity、EditText、startActivityForResult 这些场景。

## 路线图

- [x] M1：纯 Java 的 Hello World APK 在窗口里显示，点击可用
- [x] M2：多 Activity、键盘和中文输入、滚轮、返回键、窗口缩放和 DPI、弹出菜单和对话框、虚拟文件系统；跑通 F-Droid 上的 Editor
- [ ] M3：arm64-v8a 的 `.so`：ELF 加载器、bionic→Windows 兼容层、JNI 桥、ARM64→x64 翻译（计划用 Rust 写）
- [ ] M4：OpenGL ES（ANGLE）；扩大兼容范围
- [ ] 以后：用移植的 ART 和框架替换 Robolectric，获得接近真机的速度

## 已知问题

- targetSdk 35 的应用会被强制 edge-to-edge（Android 15 的行为，真机也一样）。用旧版平台 ActionBar 的应用，内容会画在标题栏下面。
- 软件渲染，没有 elevation 阴影，也没有 RenderThread 动画。
- Robolectric 下 `Activity.getCurrentFocus()` 返回 null，输入路由改用窗口根 View 的 `findFocus()`。
- 路径改写只覆盖应用自己的代码和 `Uri.fromFile`。框架内部其他地方，如果把路径显示给用户，仍可能出现 `X:\` 形式。
- 运行期间资源管理器里会多出一个映射盘符。如果应用进程被强制结束，映射会留到下一个应用退出时才清掉。
- 图标解码用的是 Java 自带的 ImageIO，不支持 WebP。只有 WebP 或矢量图标的应用会显示首字母图标。
- 剪贴板还没接到 Windows 系统剪贴板；输入法的组字过程（预编辑文字）不显示，只显示最终提交的文字。
