# NXBridge 安装与配对

下载 [GitHub Release](https://github.com/beiklive/NXBridge/releases/latest) 里的 `*-portable.zip`。需要 Python 3.10+，以及一台已安装 Atmosphère、可运行 hbmenu 的 Switch。使用完整应用模式。有些固件、启动器或内存不足的环境会限制截图、手柄或后台启动。

## 电脑端

打开解压后的 `nxbridge-debug`，确认其中有 `host/lan.py`。在该目录运行命令。下文使用 `python`，Windows 可改为 `py`，macOS 和 Linux 可用 `python3`。若系统限制全局安装，用 `python -m venv .venv` 建立虚拟环境并激活，后续终端使用同一解释器。

```sh
python -m pip install -r requirements.txt
python -B -m host.pair
```

首次运行生成独立的本地 CA、服务证书和配对令牌。每个目录配对一台设备。已有 `private/` 时工具拒绝覆盖。仅使用局域网无需服务器。若同时需要远程模式，首次配对时改用 `python -B -m host.pair --server https://relay.example.org:9444`，替换为自己的真实地址，并参考仓库中的 `docs/remote.md`。不要对同一目录运行两次配对。

## Switch 端

将便携包中的 `switch/` 和生成的 `private/sdcard/switch/` 依次合并到 SD 卡根目录。若使用源码构建，第一份目录来自 `*-switch.zip`。最终目录如下。

```text
switch/NXBridge/
  NXBridge.nro
  LICENSE
  NOTICES.txt
  remote.conf
  bridge-ca.pem
  lan.mode
```

仅在电脑上保管其余 private 文件。不要分享 SD 卡上的 remote.conf。升级保留现有配对，覆盖程序文件即可。更换配对前先停止旧会话和自启。不要覆盖存档或其他软件的目录。

## 测试连接

1. 打开 NXBridge。`lan.mode` 让新安装从局域网开始，首页 ZR 切换线路，Y 断开或重连。
2. 在电脑上运行 `python -B -m host.lan serve` 并保持该终端运行。若已运行，无需重复启动。重启电脑后重新执行。
3. 在同目录另开终端执行以下命令，确认 online 为 true，transport 为 lan，并打开截图。

```sh
python -B -m host.lan doctor --wait 10
python -B -m host.lan app -o first.jpg
```

同一局域网需允许设备互访。发现使用 UDP 19445，电脑连接 Switch 的 TCP 19445。操作 API 只监听电脑本机 127.0.0.1 的 19444 端口。局域网无需路由器端口映射。

## 排查与停用

| 现象 | 检查 |
|---|---|
| 找不到 host 模块 | 进入含 host 文件夹的根目录，核对 Python 解释器 |
| 没有发现设备 | 确认两端网络可互访，关闭多余服务。广播受阻时在服务终端按 Ctrl+C，改用 `python -B -m host.lan serve SWITCH_IP`，把 SWITCH_IP 换成首页的地址 |
| TLS 或认证失败 | 检查时间、证书有效期和同一批配对文件，保留证书校验 |
| 没有后台能力 | 检查完整应用模式、Atmosphère 和后台状态。勿删除未知的同名模块 |
| 命令超时 | 先查 doctor 与当前画面，避免重复按键 |
| 日志缺少当轮文件 | 先确认开启文件日志。应用可能仍持有文件，完整关闭应用后再读 |

后台运行期间，手持模式同时按机身 + 和 − 可停止会话。开启自启后，进入后台管理页按 Y 关闭自启，再按 B 结束会话。仅停止电脑端服务不会取消设备自启。若开机异常，可在关机后将 SD 卡上 `atmosphere/contents/42000000004e5842/flags/boot2.flag` 改名为 `boot2.flag.disabled`。卸载前备份工作区，核实上述模块确属 NXBridge。

完整手册见 [项目仓库](https://github.com/beiklive/NXBridge#readme)。
