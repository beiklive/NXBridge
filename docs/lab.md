# NXBridge 实机开发套件 0.0.26

适用于单台已授权的 Switch。首次使用请先完成[安装与配对](setup.md)。命令在含 host 的目录下运行。Windows 可用 py，macOS 和 Linux 可用 python3。截图、按键与 WoPlay 日志无需签名私钥。SDK 程序启动、整机重启请求和签发自己的更新需使用自行编译的开发版及对应的 private/update.key。仅运行自己信任的开发程序。

## 局域网模式

局域网复用下文的命令及前后台权限。将每条命令中的 `host.lab` 换成 `host.lan`。局域网模式下不需要公网中继，断线也不会自动改用公网。电脑和 Switch 应处于能相互访问的私有 IPv4 网络。每台 Switch 同时使用一台调试电脑。

1. 已配置的开发机直接运行 `py -B -m host.lan serve`，让该终端保持运行。自动发现会等待设备，并在断线后重连。广播受阻可用 `py -B -m host.lan serve 192.168.1.50`，把地址换成首页显示的 IP。指定地址后只重连该地址。电脑重启后重新运行服务即可。前台服务按 Ctrl+C 停止。
2. 已处于局域网模式时跳过切换。若仍在公网且前台在线，在另一个终端执行 `py -B -m host.lan select`。没有公网连接时可在 Switch 探测首页按 ZR 切换。所选模式保存在 SD 卡 NXBridge 目录下的 `lan.mode`，不改原来的配对信息。Y 可断开或重新连接。
3. `py -B -m host.lan find` 显示已连接或发现的设备地址。运行 `py -B -m host.lan doctor --wait 10`，确认 online 为 true 且报告中 transport 为 lan。要切回公网，在局域网前台执行 `py -B -m host.lan cloud`，随后用 `py -B -m host.lab doctor` 核对。切换后旧端可能保留最近报告，须同时检查 online 和 transport。

电脑端命令示例

```powershell
py -B -m host.lan app -o before.jpg
py -B -m host.lan home -o home.jpg
py -B -m host.lan foreground -o back.jpg
py -B -m host.lan test build/smoke.nro --restart --cleanup -o run-01
py -B -m host.lan upgrade --manifest build/manifest.txt --wait
```

普通截图用 app 或 step。测试 NRO 需重新链接 0.0.24 及以上 SDK，旧库只认识公网。签名启动和重启提示仍使用原开发机的签名密钥。局域网升级从服务工作目录的 build 读取已签名的 manifest.txt 和 NXBridge.nro，也能用 `serve --releases DIR` 指定目录。只安装高于设备版本的已签名构建。便携包不附签名清单和签名私钥。

### 配对和迁移

已配对开发机上只在首次生成 LAN 配置时运行 `py -B -m host.lan init`。这一步使用现有的 private/relay.json、remote.conf、bridge-ca.pem 和 pki/ca.key，需要 cryptography。已生成的配置不会被覆盖。Switch 端沿用匹配的 remote.conf 和 bridge-ca.pem。首次安装的后台模块也应升级到 0.0.24 或更高版本。

另一台受信任的电脑解压便携包后，将单独交付的局域网配置包解压到包含 host 的根目录。所需文件为 private/lan.json、private/lan-device.json、private/bridge-ca.pem、private/lan.pem、private/lan.key。此配置具有设备控制权，只在自己的可信电脑之间私下传递。不要复制 CA 私钥或把配置放入公共压缩包。仅局域网操作无需 operator.json，公网切换到局域网的 select 命令需原公网操作配置。不要同时启动两个服务争用同一台设备。

## 读取 WoPlay 日志

使用 0.0.25 或更新的 NXBridge 和配套中继。先用 doctor 检查 online 为 true 且 features 含 wolog。局域网使用 host.lan，原 9444 私有中继使用 host.lab。无需 SDK 签名密钥，无需打开 WoPlay 的日志上传页面。

| 目的 | 局域网命令 |
|---|---|
| 列出可读文件、字节数和修改时间 | `py -B -m host.lan wolog list` |
| 检查前端末尾 60 行 | `py -B -m host.lan wolog tail frontend.log --lines 60` |
| 在后台等应用关闭，取前端、GBA 各核心及上一轮 | `py -B -m host.lan wolog pull --platform gba --previous --after-exit 180 -o logs-01` |
| 已关闭，指定前端和一个 NDS 核心 | `py -B -m host.lan wolog pull frontend.log nds/melonds.log --previous -o logs-02` |
| 取所有现存且可读的前端与核心日志 | `py -B -m host.lan wolog pull --all -o logs-03` |

Switch 可能独占正在写入的日志。此时 list 会缺少该文件，上一轮仍可能可读。优先等 WoPlay 完全关闭再采集本轮，避免重新启动导致轮换。仅按 HOME 会挂起应用。后台的 `--after-exit` 在 1 至 3600 秒内只查询状态，连续确认同一后台会话 pid 为 0 后才开始读取，不会操作手柄。应用换成其他进程会停止等待。NXBridge 前台可直接读取已释放的日志，省略等待参数。不要为了拿日志强制关掉用户未保存的游戏。

目录固定为 `sdmc:/WoPlay/Fronter/logs/`。按 list 实际结果选择 `frontend.log`、`<机种>/<核心 ID>.log` 或旧版 `<机种>.log`。上一轮增加 `.previous` 后缀。tail 最多读取末尾 64 KiB。pull 的输出目录必须尚不存在，保留层级并写入 snapshot.json，记录进程、传输线路、字节数、修改时间和每份文件的 SHA-256。单文件上限 2 MiB。出现轮换或截断会重新列目录再尝试一次，检查退出码和 errors 后再使用结果。文件日志未开启或没有写出时无法补录。对照前端启动记录和核心 session ID，避免混用不同轮次。

## 远程控制 HOME

在工具目录运行 `py -B -m host.lab doctor` 查看当前会话。0.0.25 的 NXBridge 探测页、后台模块、中继和电脑工具要配套使用。按目标选择命令，每次给 -o 指定新文件。

| 命令 | 行为 |
|---|---|
| `py -B -m host.lab app -o before.jpg` | 查询应用并保存画面。省略 -o 和 --preview 时不抓图。 |
| `py -B -m host.lab home -o home.jpg` | 从前台自动交接到后台，短按一次系统 HOME。也支持已经就绪的后台会话。 |
| `py -B -m host.lab step RIGHT --ms 90 --settle 300 -o right.jpg` | 按右方向键并取图。 |
| `py -B -m host.lab step PLUS -o options.jpg` | 发送 +。减号写作 MINUS。NXBridge 首页虚拟输入只进入手柄测试格。 |
| `py -B -m host.lab foreground -o back.jpg` | 从 HOME 恢复由 home 挂起的 NXBridge，等前台接管后取图。 |
| `py -B -m host.lab background -o after.jpg` | 退出前台 NRO，保持后台在线。可能回到 hbmenu 或 HOME。 |
| `py -B -m host.lab capture` | 仅限后台，发送系统相册截图键。它可能写入相册，普通远程截图用 app 或 step。 |

优先使用 home 暂时切换。HOME 是切换键，已经显示桌面时重复发送可能返回应用。button_sent 表示按键已发送。Pillow 可根据图标栏与图块给出 home_likely 提示，主题或遮挡可能影响识别，需用截图确认。程序 ID 反映应用进程，无法单独区分 HOME 覆盖层。bridge_suspended 标识本次交接所关联的 NXBridge 进程，彻底退出后需要用后台手柄从 hbmenu 重新打开。

启动、退出应用时可能发生 session_changed。只重新查询 app 和截图，不重放按键。新后台会话可在 pid 为零时操作桌面。管理页暂停远程控制。手持模式机身同时按加减键可结束后台调试。

## 第一轮 SDK 测试（自签构建）

从完整应用模式的 hbmenu 打开 NXBridge，在探测首页按 Y。已连接时直接执行以下命令。下列相对路径从项目或解压后的 SDK 根目录开始。

```powershell
py -B -m host.lab doctor --wait 20
py -B -m host.lab test build/smoke.nro --restart --cleanup -o reports/run01
```

第一条命令等待设备上线。离线时退出码为 2。第二条命令验证并上传示例，签名启动，确认新会话的运行编号和文件摘要，读取日志，截图，向右再向左，验证 03、04、03，重启程序一次并返回 NXBridge。打开 reports/run01/report.html 查看截图、逐步耗时、运行数据与结果。每次指定新目录。命令返回非零退出码时检查报告和 doctor。

- 省略 --restart 可跳过重启。重启保留任务编号，创建新的设备会话。示例按 + 或运行 60 秒会主动返回。其他应用由自己的退出逻辑决定。
- --cleanup 在核对最终回执并下载日志后删除本次结果和本次新上传的程序。已有构建保留。签名失败、设备突然离线、程序报错时可能保留诊断文件。用 ls 查看，再按摘要移除指定文件。
- 连接中断时，状态读取最多尝试三次。重新运行 put 会检查同摘要的未完成片段，前缀一致时从下一个分块继续。已提交文件不会被覆盖。按键、启动和更新命令不会在网络超时后自动重发。
- 自启模块负责后台截图与手柄。只有前台 NXBridge 能管理开发目录、签名启动应用和接收更新。目标程序运行中可查询状态、截图、控制手柄、观察日志，或请求结束和重启。正常 HBL 交接后自动回连。需要从系统异常恢复时，重新打开 NXBridge 查看上次结果。

## 自定义画面检查

先准备目标应用的参考图。在 JSON 计划所在目录放置两张 1280×720 的参考图。下例选择示例程序的高亮条，按原图像素填写 x、y、宽、高。若刚运行过上面的示例，把以下内容存为 reports/run01/check.json 即可复用实机图。

```json
{
  "references": {"three":"001.jpg", "four":"002.jpg"},
  "region":"512,208,384,16",
  "threshold":0.90,
  "steps":[
    {"expect":"three","wait_ms":800},
    {"buttons":["RIGHT"],"ms":80,"settle":80,"expect":"four","wait_ms":800},
    {"buttons":["LEFT"],"ms":80,"settle":80,"expect":"three","wait_ms":800}
  ]
}
```

```powershell
py -B -m host.lab test build/smoke.nro --plan reports/run01/check.json --cleanup -o reports/run02
```

手柄输入只在每一步首次请求发送。等待期间仅复查画面。超时或识别结果不明确会停止计划、保留最后一帧并尝试结束本任务。会话发生变化时不会向新会话发按键。目标程序没有继续产生帧、非零失败码或回执不一致也会使测试失败。使用 --plan 测试其他程序时请按实际界面调整参考图和操作。

## 独立命令

```powershell
py -B -m host.lab launch build/smoke.nro
py -B -m host.lab doctor
py -B -m host.lab logs --seconds 3
py -B -m host.lab metrics --seconds 3
py -B -m host.lab step RIGHT --ms 90 --settle 90 -o next.jpg
py -B -m host.lab restart
py -B -m host.lab finish
py -B -m host.lab ls results
```

- doctor 只读。status 提供原始报告。需要前台状态时检查 online、mode 和 report.target_sdk。SDK 运行时 mode 为 target。切换任务后按新会话重新订阅日志。probe、screenshot、input、step、watch、flow、upgrade 沿用原命令参数，可用各命令的 --help 查询。
- logs 输出 JSON 行，每次轮询带回最近 12 条事件。missed 是序号缺口。每条消息最多 256 字节。重启后序号重置，同一任务的磁盘日志继续追加。单个日志约 2 MiB 时轮转一次，保留 .log.previous。
- metrics 的 cpu_hz、gpu_hz、emc_hz 是频率。core_busy_permille 对应采样核心，单位为千分之一。soc_mc、board_mc、skin_mc 为毫摄氏度。process_bytes 和 limit_bytes 反映系统对进程内存的计量，包含 HBL 预留堆。fps_milli 除以 1000 得到 SDK 每秒调用 nxbFrame 的次数。无计数器、首次采样或传感器不可用时可为 null。
- 文件管理仅在 sdmc:/switch/NXBridge/work 下的 builds、data、results 生效。每个目录只支持一层文件，名称最长 96 个 ASCII 字符，可使用字母、数字、点、下划线和短横线，不能以点开头或结尾，不能包含连续两个点。文件上限 256 MiB，块大小 256 KiB，NRO 上限 128 MiB。

```powershell
py -B -m host.lab put data/input.bin input.bin
py -B -m host.lab info data/input.bin
py -B -m host.lab get data/input.bin copy.bin
py -B -m host.lab remove data/input.bin --sha256 <从上一步获取的完整摘要>
py -B -m host.lab get results/<任务编号>.log target.log
py -B -m host.lab crash <任务编号>
```

## 请求整机重启

在前台探测页连接后运行 `py -B -m host.lab reboot`。此命令签名启动 SDK 中的 build/reboot.nro。返回的 prompt_requested 仅表示已请求显示确认页。先保存所有应用进度。机身手柄松开加减键后，同时按住 + 和 − 三秒才会调用系统重启。按 B、离开前台、运行 finish 或等待 30 秒均取消。虚拟手柄不能代替机身确认。

重启可能改变当前引导环境。若已启用开机连接并重新进入 Atmosphère，可用 doctor 查看后台模块。单独的 restart 仅重载本次 SDK 应用。

## 接入 C/C++ 程序

使用 devkitPro、devkitA64、libnx、switch-tools 和 Makefile 所列 Switch portlibs。SDK 根目录执行 make -B 可重建示例。将 sdk 加入头文件路径，用 C++ 链接器链接 build/libnxbridge.a，参考 Makefile 的链接顺序。测试程序从示例的 examples/smoke.cpp 开始改动即可。

1. 调用 nxbStart() 验证同一 HBL 进程的交接并启动调试线程。普通独立启动返回 false。若需要兼容普通启动，只在成功时运行下列 SDK 逻辑。SDK 会调用 socketInitializeDefault 和 curl_global_init，避免与应用的服务清理顺序冲突。
2. 在主循环每帧调用 nxbFrame()，返回 false 时退出循环。丢失前台焦点会结束调试。nxbLog 记录事件，nxbFailure 接收非零失败码和描述。主动停止和重启要求主循环仍能响应。
3. 先结束子线程，释放图形、音频等应用资源，再调用 nxbFinish() 并退出。SDK 通过 NextLoad 返回 NXBridge。不要覆盖 SDK 设置的返回路径。
4. 可选链接 build/crash.o 注册 libnx 异常处理器。已有异常处理器时省略该对象。正常退出会删除预留文件。若发生异常且文件系统仍可用，crash 命令解析 48 字节记录中的原因、ESR、PC、LR、SP 和 FAR。保留对应 ELF 及模块加载基址以便进一步定位。断电、系统崩溃和处理器接管前的中断可能没有有效记录。
