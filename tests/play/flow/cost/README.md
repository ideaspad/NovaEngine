# 两作已存 CPU 样本的离线复核

[TASK-012-08 的编辑回路](../../../../specs/012-game/evidence/TASK-012-08.md) · [S3 原作绘制批次](../../loop/measurement/README.md) · [S4 正式工程改值](../editscale/README.md) · [计时边界](../../../../specs/012-game/data-model.md#cost)

[复核程序](replay.py)只读已有档案。S3 在每款游戏内对照四路相同精灵输入。S4 在每个工程和模板规模内对照同一步改值的几种读取方式。两批使用相同的 dotnet.exe，Nova.Scene.dll 摘要不同，工作也不同。报告分开列出，不能用两批的耗时相减计算提速。

## 复算原记录

在仓库根用 Python 3.11+ 和 PowerShell 执行。下例给出原验收机路径。在其他机器复核可只搬迁 S3 的 plan.json、summary.json、inputs 和 raw，以及 S4 的 summary.json 和 samples.jsonl.gz。工具只启动仓库中的 Python 校验器，不执行归档命令或制品。

~~~powershell
$tool = 'tests/play/flow/cost'
$batch = 'E:/NovaS3-Typemetric/report'
$edits = 'E:/NovaS4-Latency/app01'
$batchPin = '765c1ea28f629f73d188feab707d26ff5990891d7159b82c61894a9d9e528a67'
$editsPin = '0da6042489925a00799d9bac1511799a8ca29a2e4e1c887d33564ffffbedc1e0'
$params = @('--batch', $batch, '--batch-pin', $batchPin, '--edits', $edits, '--edits-pin', $editsPin)
python -I -B -S -X utf8 -m unittest discover -s $tool -p 'test_*.py' -v
python -I -B -S -X utf8 "$tool/replay.py" @params
if ($LASTEXITCODE) { throw 'CPU replay failed' }
~~~

两个摘要分别对应两份 summary.json。S3 取自[原批次记录](../../loop/measurement/README.md)。S4 来源为 [08 的规模试验](../../../../specs/012-game/evidence/TASK-012-08.md) 所记 evidence.json，原件 SHA-256 为 `61596a0ff3696ed8b7de1b246d53b0cd09c1061620be131a1d582f7393afaa50`，取其 artifacts 中的 app01/summary.json。其他批次从独立交接取得摘要，保留首次失败和后续复验各自的输入。

如有同批开发安装目录，可同时传入两款，另核声明、代码、资产及程序集。若省略，报告的 applicationInputs 为 false。需要保存报告时，指定已有仓外目录中的新文件。以下示例假定临时目录在仓库与输入目录以外。

~~~powershell
$app = 'E:/NovaS4-1dc/Stage01'
$out = Join-Path $env:TEMP ("cost-" + [guid]::NewGuid() + ".json")
python -I -B -S -X utf8 "$tool/replay.py" @params --starfall "$app/Starfall-preview/app" --starport "$app/Starport-preview/app" --out $out
if ($LASTEXITCODE) { throw 'Preview input verification failed' }
Get-FileHash -Algorithm SHA256 -LiteralPath $out
~~~

## 如何读报告

- **spriteBatch** 由[原校验器](../../loop/measurement/run.py)逐帧核对指令和计数。原批次 24 个进程、5,760 帧。每款每路三轮，每轮 240 帧含预热 16 帧。共 672 个处理样本、669 个同进程相邻启帧间隔。处理、启帧间隔和帧外间隙按纳秒分别取最近秩 P50、P95、P99 和最大值。工作集与提交量峰值含进程启动、预热和写出。托管线程分配、GC 暂停只覆盖这段 CPU 批次，原生分配未知项保留 null。
- **previewEdits** 在[原始记录核验](../editscale/verify.py)外检查两款应用 SDK、公共场景和语言库、各自声明、样本数和命令数。每组 processToFirstReplyMs 为启动工作进程到第一条响应，initialLoadMs 为其中第一次加载和逻辑步。每组各一笔，不清系统缓存。另列常驻增量 csharp、清索引 csharpFull 和高层入口重新创建 World 的 clientMs。两条 C# 编辑路径另计当前线程分配字节，保留原序列、最大值及中位数。
- **failures** 记录每个坏输入摘要、诊断、保留内容和修复后的摘要。出错须保留旧实例、旧请求失效。修复须发布新实例，内容可以恢复成原值。首开、无效值、移动、断引用、漏通知、修复和同字节换版均不计入普通改值。版本、输入或样本缺损时复核失败，未测指标不能填零。

原 S4 每组五次普通改值，共 20 次，另复核 10 次预期失败及恢复。下表为各组中位数。

| 游戏 | 额外模板 | 增量 ms | 清索引 ms | 高层重建 ms | 增量分配 B | 清索引分配 B |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 星潮 | 0 | 1.9395 | 1.2689 | 2.4646 | 111488 | 143528 |
| 星潮 | 4000 | 105.7940 | 833.7761 | 799.0884 | 12191632 | 96286808 |
| 星港 | 0 | 2.0144 | 2.3993 | 2.5413 | 125592 | 158472 |
| 星港 | 4000 | 113.4366 | 875.4971 | 970.3938 | 12206960 | 96301136 |

4,000 模板档每次增量解码 1 个定义，仍检查 8,010 项目录与元数据。unmeasured 保留保存至正确展示、应用冷启、初次加载分配、整局分配与停顿、整局内存、实际游戏帧间隔和显示间隔。屏幕截图和受控逻辑步不能提供实际呈现时间戳。成功只说明两组历史证据复算一致，正式 PLROUND-03 仍按[前置和工作表](../../../../specs/012-game/work.md)执行。
