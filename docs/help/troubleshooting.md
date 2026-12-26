# 出了问题

## 先保存日志

日志每次启动都会清空重写，**要在重启安卓之前复制出来**。在 apk2win 文件夹里打开终端：

```powershell
Copy-Item $env:TEMP\x86dbt-android.log $HOME\Desktop\android-log.txt
```

## 现象和办法

| 现象 | 怎么办 |
|---|---|
| 提示“禁止运行脚本” | 在这个窗口里先运行 `Set-ExecutionPolicy -Scope Process Bypass -Force`，再运行原来的命令。只对当前窗口有效 |
| `Android is running already` | 安卓还在后台。点时钟旁边的安卓图标 →“安卓主屏幕” |
| 安卓突然整个消失 | 多半是内存不够。日志里有 `nearly out of memory` 就是。关掉一些程序再启动 |
| “只能安装 APK 文件” | 拖进来的不是 `.apk`。打包文件不行，去找单个的 `.apk` |
| “安装失败”，弹出 `INSTALL_FAILED_NO_MATCHING_ABIS` | 只有 32 位的包，换 64 位的 |
| “安装失败”，弹出 `INSTALL_FAILED_MISSING_SPLIT` | 这只是拆分包的一部分，换完整的包 |
| “安装失败”，弹出 `INSTALL_FAILED_UPDATE_INCOMPATIBLE` | 和已装的签名不同。要先卸载旧的，它的数据会丢失 |
| 应用打开后马上退出 | 再开一次。还是这样，看[哪些应用用不了](./apps.md#用不了的) |
| 应用没有自己的标签页，出现在主屏幕里 | 看主屏幕的 ⋯ 菜单，“每个应用一个窗口”要勾着。勾着还这样，重启安卓 |
| 上不了网 | 先确认 Windows 能上网，再重启安卓。换过网络方式的话，换回 `shared`；用的是 `bridge` 就运行 `.\experiments\x86dbt\network.ps1 remove` |
| 没有声音 | 看 Windows 的音量合成器里有没有把它调低 |
| 复制的内容没有过去 | 点一下安卓的窗口再粘贴，只有窗口在前面时才会传 |
| 视频提示“无法加载解码器” | 在应用的设置里关掉硬件解码 |
| 电量一直是 67% | 正常。这个数字是固定的，和电脑的电量无关 |

## 报告问题

到 [GitHub](https://github.com/zhuzhi-09/apk2win/issues) 上提。写清楚应用的名字和版本、做了什么、看到了什么，再附上日志。**日志里可能有个人信息**（应用名、网址、网络地址），公开之前先看一遍。
