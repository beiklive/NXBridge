# NXBridge

**用电脑或 AI 助手调试 Nintendo Switch 实机上的自制程序。**

NXBridge 把截图、手柄输入、日志和程序测试放进同一套命令行工具。两台设备接入同一局域网即可使用，也支持自行部署 HTTPS 中继。日常操作不需要签名私钥。

[下载 v0.0.26 便携包](https://github.com/beiklive/NXBridge/releases/download/v0.0.26/NXBridge-0.0.26-portable.zip) · [安装与配对](docs/setup.md) · [AI Skill](skills/nxbridge-debug/SKILL.md) · [English](docs/README.en.md)

![NXBridge 前台探测页预览，使用模拟数据](docs/screens/remote.png)

## 三步取得第一张截图

需要一台已能运行 hbmenu 的 Switch、Atmosphère 环境和 Python 3.10+。推荐从完整应用模式启动。以下命令在便携包解压后的 `nxbridge-debug` 目录执行。Windows 也可用 `py`，macOS 和 Linux 通常用 `python3`。

**1. 在电脑上生成自己的配对资料。** 仅首次配对需要执行。

```sh
python -m pip install -r requirements.txt
python -B -m host.pair
```

**2. 安装到 SD 卡。** 先把包内的 `switch/` 合并到 SD 卡根目录，再把 `private/sdcard/switch/` 合并到同一位置。保留电脑上的 `private/`，禁止把整个目录复制到卡上或发给他人。从 hbmenu 启动 NXBridge。

**3. 保持以下命令运行。**

```sh
python -B -m host.lan serve
```

另开终端，进入同一目录。

```sh
python -B -m host.lan doctor --wait 10
python -B -m host.lan app -o first.jpg
```

看到 `online` 为 true、`transport` 为 lan 后，打开 `first.jpg` 核对画面。取图使用新文件名。首次连接失败请查看[排查步骤](docs/setup.md)。

## 可以做什么

| 场景 | 操作 |
| --- | --- |
| 查看设备状态 | 查询版本、运行模式、应用 PID、前台性能指标和可用功能 |
| 操作并验证画面 | 发送方向键、组合键、摇杆或短序列，直接取回原图或 320×180 预览 |
| 跨应用调试 | 临时返回 HOME、恢复 NXBridge，或退出前台并交给后台模块 |
| WoPlay 排障 | 按机种读取前端及核心日志，等待应用关闭后自动取回被占用的日志 |
| 自制程序开发 | 分块收发工作区文件，签名启动接入 SDK 的 NRO，采集事件并运行画面回归 |

```sh
python -B -m host.lan home -o home.jpg
python -B -m host.lan foreground -o resumed.jpg
```

这两条命令适用于已连接、具备 `handoff` 能力的 NXBridge 前台。每次执行后先检查画面。HOME 是切换键，超时后重复发送可能返回原应用。

## 交给 AI 调试

便携包根目录包含 `SKILL.md` 和配套的 `host/` 工具。可把整个 `nxbridge-debug` 目录放入 Codex 的个人技能目录，再在该目录完成配对。也可把源码仓库中的 [Skill](skills/nxbridge-debug/SKILL.md) 安装到个人技能目录，并让助手从仓库根目录运行命令。

> 使用 $nxbridge-debug 检查局域网中的已配对设备，只截图和读取状态，告诉我当前界面。不要操作手柄。

AI 只需要访问本机工具。不需要把配对资料、私钥或完整日志贴进对话。

## 下载和开发

| 文件 | 用途 |
| --- | --- |
| [便携包](https://github.com/beiklive/NXBridge/releases/latest) | 首次使用推荐。含 Switch 安装文件、电脑工具、SDK、Skill 和示例 |
| `*-switch.zip` | 只更新 Switch 程序。保留已有配对文件 |
| `*-sdk.zip` | C/C++ 开发库、头文件、命令行工具和示例 |
| `manifest.txt` 和 `NXBridge.nro` | 为自己的中继提供配套的签名更新文件 |
| `SHA256SUMS` | 校验发布附件 |

GitHub 的 Source code 压缩包仅包含源码。公开的预编译版本信任本项目的发布公钥。要自行签名启动测试 NRO、发起整机重启确认或签发自己的更新，请按[构建指南](docs/build.md)使用独立开发密钥重新编译。普通 NRO 不会自动获得 SDK 日志和生命周期控制能力。

- [命令、后台交接、日志与 SDK](docs/lab.md)
- [操作序列](docs/fast.md)和[画面识别](docs/recognize.md)
- [自建 HTTPS 中继与更新](docs/remote.md)
- [版本记录](CHANGELOG.md)和[安全说明](SECURITY.md)

## 停止调试

前台按 Y 断开连接。后台调试时可同时按住机身 + 和 − 结束本次会话。若开启过开机连接，还需进 NXBridge 的后台管理页关闭自启。已授权的后台能看到系统弹窗及其他应用画面，也能发送输入。只在自己的测试机或明确授权的设备上使用。

NXBridge 是独立的自制软件项目，与 Nintendo 无隶属关系。项目代码使用 [MIT 许可证](LICENSE)。第三方组件见 [NOTICES.txt](NOTICES.txt)。
