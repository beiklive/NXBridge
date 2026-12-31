# 快速截图与按画面执行步骤

操作端从 NXBridge 项目根目录运行。使用已配对的 `private/operator.json`，其他路径可用 `--config` 指定。中继需支持 `/v1/step`。命令会先查询一次状态，绑定当前设备会话。旧中继不支持时会停止并提示升级。

0.0.12 支持设备端连续按键和 320 × 180 预览。操作端会先核对当前会话支持的能力。配对设备或中继仍在 0.0.11 时，可继续使用原有全尺寸单步命令。流程中有不支持的操作时，操作端会在发出第一步前停止。

## 前台实机计时

0.0.14 在下一次轮询时通过 `report.last_frame` 上报最近一次成功传图的分段耗时。用 `id` 核对该帧，结果可能比收到 JPEG 稍晚。下列数据均来自设备单调时钟。

| 字段 | 范围 |
| --- | --- |
| input_wait_ms | 收到指令到开始截图，包含按键、回中、画面等待和调度 |
| capture_ms | 系统截图与取回 JPEG |
| dispatch_ms | 取回截图到上传线程开始处理 |
| preview_ms | 预览图转换，原图通常为零 |
| upload_ack_ms | 发起上传到收到中继确认 |
| bytes | 上传 JPEG 的字节数 |

中继收到 JPEG 后即可回复操作端。设备收到上传确认的时间可能更晚，因此评估调试速度请直接测量操作端收到图片的时间。

Switch Lite、Application 模式、同一私有中继。下表为各 12 次请求的中位数，复用连接，方向键按住 60 毫秒，额外等待为零。未计入模型阅读图片和决定下一步的时间。

| 操作 | 0.0.11 | 0.0.12 | 0.0.14 |
| --- | ---: | ---: | ---: |
| 仅原图 | 207.84 ms | 154.14 ms | 144.65 ms |
| 仅预览 | — | 93.67 ms | 97.97 ms |
| 按键与原图 | 296.26 ms | 224.33 ms | 207.18 ms |
| 按键与预览 | — | 200.09 ms | 199.42 ms |

0.0.14 在测试格执行四组「右、右、左、左」，每键 60 毫秒，间隔 40 毫秒，只在每组末尾返回一次预览。整组中位数 534.70 毫秒。单步预览的本地参考图匹配另测 10 次，中位数 0.41 毫秒。

## 单步操作

第一条命令只截图。第二条按右方向键 100 毫秒，松开后等 120 毫秒取图。每步通过一个 HTTPS 请求直接取得 JPEG。

```powershell
py -B host/nx.py step -o first.jpg
py -B host/nx.py step RIGHT --ms 100 --settle 120 -o second.jpg
```

按键名和 `--left X Y`、`--right X Y` 摇杆参数沿用 `input`。多个按键同时按下。按键时长 `--ms` 为 40 到 1500 毫秒，默认 120。松开到取图之间的等待 `--settle` 为 0 到 1500 毫秒，默认 100。只截图时省略两个时间参数。截图必须写入新文件。

## 快速预览和连续按键

需要判断选中框、按钮等大轮廓时可以使用 `--preview`。检查文字、纹理和显示异常时省略这个选项，获取原始 JPEG。

```powershell
py -B host/nx.py step --preview -o preview.jpg
py -B host/nx.py step RIGHT --preview --ms 60 --settle 0 -o right.jpg
py -B host/nx.py step --sequence RIGHT RIGHT LEFT --gap 60 --ms 60 --settle 50 --preview -o final.jpg
```

`--sequence` 按顺序执行 1 到 8 次操作，设备在最后一次松开后取图。上面的第三条命令向右两次、向左一次，只返回最后一帧。序列中的 `ZL+ZR` 代表同时按下两个键。序列不能混用单步的按键列表和摇杆参数。两次按键之间的松开时间 `--gap` 默认 60 毫秒，可设为 40 到 500 毫秒。总按键时长、所有间隔与末尾等待合计最多 4500 毫秒。

**仅在已知界面使用连续按键。** 序列中途不检查画面。需要逐步判断选项、确认退出或处理弹窗时，请在 `flow` 里分成单步。超时或中断时部分按键可能已经生效，先查看当前画面再决定下一步。

## 短时观察

```powershell
py -B host/nx.py watch --seconds 5 --interval-ms 150 -o latest.jpg
```

`watch` 只请求预览，不发送按键。用能够自动刷新文件的查看器打开 `latest.jpg` 即可观察画面。目标路径必须是新文件，运行时仅保留最新帧。默认持续 5 秒，可指定 1 到 60 秒。请求起点之间至少相隔 150 毫秒，可设为 100 到 2000 毫秒。上一帧还没收到时会等它返回，实际帧率受网络和设备影响。到时停止发起请求，已经发出的请求可能稍后完成。命令结束时输出帧数、传输字节数、平均帧率及耗时。

## 自动识别与连续操作

用 Pillow 在操作端本地比较参考图。纯截图无需安装 Pillow。将刚才的首项截图用作参考，按左键返回首项并检查是否选中。

```powershell
py -m pip install Pillow
py -B host/nx.py step LEFT --expect first.jpg --region 16,146,490,245 --wait-ms 1500 -o restored.jpg
```

`--expect` 检查操作后的截图。在 1280 × 720 的 WoPlay 游戏列表中，示例区域包含前两张卡片和选框，避开时钟和滚动标题。区域顺序是左上角横坐标、纵坐标、宽、高，省略时比较全屏。可用 `--threshold` 调整最低匹配分数，默认 0.90。参考图之间需同尺寸。使用 `--preview` 时可直接沿用 1280 × 720 的原图和原选区坐标，操作端会在发送指令前缓存缩小后的参考图。也可以直接用 320 × 180 的参考图及其选区坐标。动画、布局或封面变化都可能影响匹配。更多示例见[参考图识别](recognize.md)。

若需要等待载入或动画结束，可指定 `--wait-ms`（0 到 30000 毫秒，默认 0，需要 `--expect`）。计时从本步骤首次发出请求开始。画面未匹配或中继暂时返回 HTTP 502 `capture_failed` 时，会在时间窗内**只重取截图**，两次请求起点至少相隔 200 毫秒。匹配成功即继续，无需等满时间。时间窗结束后不会发出新的重取请求，已发送的请求仍会等待结果。其他网络或设备错误会直接中止。

将下面内容保存为与两张参考图同目录的 `check.json`。第一步只截图检查起始界面，后续步骤在前一步匹配成功后执行。每一步都要有 `expect`，引用 `references` 中的名称。可以在单步中指定 `region`、`threshold` 覆盖共用值，也可用 `wait_ms` 为该步设置等待时间。参考图路径相对于计划文件。

```json
{
  "references": {"first": "first.jpg", "second": "second.jpg"},
  "region": "16,146,490,245",
  "steps": [
    {"expect": "first"},
    {"buttons": ["RIGHT"], "ms": 100, "settle": 120, "wait_ms": 1500, "expect": "second"},
    {"buttons": ["LEFT"], "ms": 100, "settle": 120, "wait_ms": 1500, "expect": "first"}
  ]
}
```

```powershell
py -B host/nx.py flow check.json -o captures
py -B host/nx.py flow check.json --preview -o preview-captures
```

预览设置按单步 `preview`、计划顶层 `preview`、命令行 `--preview` 的顺序取第一个明确指定的值。计划中使用布尔值 `true` 或 `false`。当已确认位于第一项且只需检查最终画面时，可以将上例后两步合成下列一步。

```json
{"sequence": ["RIGHT", "LEFT"], "ms": 60, "gap": 60, "settle": 90, "preview": true, "expect": "first"}
```

`flow` 预先检查计划并缓存参考图，尽量复用同一 HTTPS 连接。截图按顺序写为 `001.jpg`、`002.jpg`、`003.jpg`，每一步只写最后收到的图。若画面与预期不同、匹配分数太低或无法区分候选图，默认保留该帧并以退出码 1 停止。设置等待时间后，会先按上述规则重取截图。会话变化或通信超时会停止流程。按键不会自动重发。出现超时时，按键可能已生效，请先用单步截图核实当前状态。

输出 JSON 中的 `prepare_ms` 和 `connect_ms` 分别记录本地预处理和连接查询状态的耗时。每步 `requests` 包含首次请求与重取次数，`step_ms` 累计请求耗时，`recognize_ms` 累计本地识别耗时，`elapsed_ms` 包含该步的全部等待和写图时间。可通过 `match.label`、`match.score` 和 `match.reason` 判断停在哪个画面。整条命令的 `http_requests` 包含最初的状态查询和各步请求，耗时见 `total_ms`。
