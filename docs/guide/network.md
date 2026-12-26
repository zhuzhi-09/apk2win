# 网络

默认和 Windows 共用一个地址，不用设置就能上网。VPN 和 TUN（虚拟网卡）模式的代理对安卓同样有效；只在 Windows“代理”设置里填了地址的那种，不会自动生效。

## 三种方式

| | shared（默认） | nat | bridge |
|---|---|---|---|
| 安卓的地址 | 和 Windows 相同 | 10.0.2.15 | 局域网里另一个地址 |
| 从 Windows 连安卓 | 127.0.0.1 | 127.77.0.2，只支持 TCP | 安卓的那个地址 |
| 从安卓连 Windows | 127.0.0.1 | 10.0.2.2 | Windows 的局域网地址 |
| 局域网里的设备能找到安卓 | 能 | 不能 | 能 |
| 两边能用同一个端口 | 不能 | 能 | 多数能 |

```powershell
.\experiments\x86dbt\network.ps1            # 看设成了哪种
.\experiments\x86dbt\network.ps1 nat        # 换一种，下次启动安卓时生效
```

- 平时用 `shared`。LocalSend 这类要在局域网里互相发现的应用也用它，但要先关掉 Windows 上的同一个程序，否则端口冲突。
- Windows 防火墙可能会问是否允许 `dbt.exe`。只有想让局域网里的设备连进来时才需要允许，安卓自己上网不受影响。
- 安卓只在启动时读一次 Windows 的网络设置。换了 Wi-Fi、开关了 VPN 或代理以后，重启安卓。
- 在 `nat` 和 `bridge` 里，安卓中只监听 127.0.0.1 的程序要用 `127.77.0.1` 连。
- 只支持 IPv4。

## 关于 bridge

它会弹出管理员确认，给 Windows 的网卡加第二个地址。这一步还没有实际执行过，不熟悉网络设置的话不要用。不想用了，**一定要这样撤销**：

```powershell
.\experiments\x86dbt\network.ps1 remove
```

直接换成 `shared` 或 `nat` 的话，加的地址会留在网卡上，之后 `remove` 也找不到它，只能到 Windows 的网络设置里手动删。
