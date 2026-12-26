# adb

adb 是从电脑上控制安卓的开发工具，平时用不着。命令在 Android SDK 的 `platform-tools` 里，要自己装，并加进 PATH。

和真机一样，默认是关的，要自己打开：

1. 设置 → 关于模拟设备（About emulated device）→ 连点 7 次“Build 号”（Build number）。
2. 设置 → 系统 → 开发者选项 → 打开“USB 调试”。
3. 在 Windows 上连接，然后在安卓的弹窗里点“允许”：

   ```powershell
   adb connect 127.0.0.1:5555
   ```

`nat` 和 `bridge` 方式下，地址应当是 `127.77.0.1:5555`，没有试过。“无线调试”打不开，`adb root` 不能用。
