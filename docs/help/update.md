# 更新和卸载

## 更新

先关机，然后：

```powershell
git pull
.\experiments\x86dbt\build.ps1
.\experiments\x86dbt\install.ps1
```

装好的应用和数据会保留。

## 各个文件夹里有什么

| 文件夹 | 内容 |
|---|---|
| `android-rootfs-x86_64` | 整个安卓，包括应用、登录状态和你的文件。**删了就没有了** |
| `android-rootfs-x86_64.kept` | 保存的翻译结果，最多约 2 GB。关机后可以删，只是应用下次启动会慢 |
| `ubuntu-rootfs-amd64` | Ubuntu，用过才有，包括你在里面的文件。**删了就没有了** |

## 卸载

1. 关机，把 `android-rootfs-x86_64\storage\emulated\0` 里要留的文件复制到别处。
2. 用过 `bridge` 的话，运行 `.\experiments\x86dbt\network.ps1 remove`。
3. 删掉整个 apk2win 文件夹。应用、登录状态和里面的文件会一起删除，找不回来。

没有在 Windows 里安装服务或驱动，但外面还有几样东西，想清理干净可以删：

- 下载的系统镜像，约 3 GB。位置由 `tools\paths.json` 里的 `devtools` 决定，在它下面的 `dl\sysimg36` 和 `dl\digitalis-16arm64_qpr2`。
- 日志 `%TEMP%\x86dbt-android.log`。
- Windows 防火墙里名为 `dbt` 的规则，点过“允许”才有。
- 为了编译单独装的工具。
