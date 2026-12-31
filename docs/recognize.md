# 本地识别已知画面

在开发电脑上准备几张同分辨率的 Switch JPEG 原图，每个预期状态选一张。收到新截图后，Python 可以直接比较图像并返回状态名。参考图保存在开发电脑，无需传到中继或交给模型逐张查看。此方法适合固定菜单、选中框和按钮。遇到陌生界面、需要读文字或场景变化较大的游戏画面，仍需查看原图。

## 回放示例

在 NXBridge 目录使用 Python 3.10+ 和 Pillow 9.1+。缺少依赖时运行 `py -m pip install "Pillow>=9.1"`。以下 PowerShell 示例仅回放已有截图，不连接主机，也不发送按键。将 `$env:SHOTS` 指向包含三张实际截图的目录。

```powershell
$env:SHOTS = 'shots'
@'
from pathlib import Path
from os import environ
from host.recognize import Matcher, parse_region

root = Path(environ["SHOTS"])
refs = {"first": (root / "01-start.jpg").read_bytes(),
        "second": (root / "02-right.jpg").read_bytes()}
matcher = Matcher(refs, parse_region("22,150,484,238"))
result = matcher.match((root / "03-restored.jpg").read_bytes())
print(result)
'@ | py -B -
```

这里的 `label` 应为 `first`。重复使用同一个 `Matcher` 时只需解码新截图。单次比较也可使用 `match(jpeg, refs, region=None, threshold=0.90)`。

## 选择比较区域

`x,y,width,height` 使用原图像素坐标，原点在左上角。省略区域则比较全屏。优先选择能同时看清多个候选按钮和选中边框的范围，排除滚动标题、时间、动画和视频。以下区域来自 WoPlay 的 1280 × 720 实机截图。调整布局或分辨率后请重新取样。

| 画面 | 区域 | 识别目标 |
| --- | --- | --- |
| WoPlay 游戏列表 | `22,150,484,238` | 前两张卡片和焦点边框 |
| 游戏详情页 | `630,290,270,76` | 启动按钮，排除下方预览视频 |
| 退出确认弹窗 | `400,435,600,80` | 取消、重置、退出三个按钮 |

## 判读结果

图像最多缩至 160 × 90。在每个像素取 RGB 三通道中最大的绝对差，再用变化最大的 2% 像素计算分数。这样能辨别大背景上的小面积高亮变化。`score` 范围为 0 到 1，表示相似度，不能作为正确概率。

| `reason` | `label` | 条件 |
| --- | --- | --- |
| `matched` | 参考图名称 | 达到阈值，且没有接近的第二候选 |
| `below_threshold` | `None` | 最高分低于阈值，默认 0.90 |
| `ambiguous` | `None` | 最高分达标，但领先第二名不足 0.02 |

自动流程只在识别到预期名称时执行下一步。未匹配时先看截图，或等待过渡动画结束后重新取图。控制指令可能已生效，不要按识别失败自动重发。单参考图无法比较候选之间的差距，尤其在相邻按钮功能互斥时，应给各个状态都留一张参考图。选区太小可能漏掉弹窗，做流程判断时需要验证不同画面在该区可区分。

无效 JPEG、越界选区、不同分辨率或参数错误会抛出 `ValueError`。仅在开发电脑安装 Pillow 即可运行本地识别。
