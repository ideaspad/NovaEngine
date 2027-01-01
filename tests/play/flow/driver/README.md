# 开发档的真实窗口采集

[宿主协议](../../../../hosts/windows/application/README.md) · [正式工程](../../../../specs/012-game/contracts/application.md) · [预先冻结的操作](../oracle/README.md) · [从命令查结果](../../../../specs/012-game/contracts/session.md)

[Window](window.py) 用于 Windows x64 上已安装的 preview。设备由集成负责人单独预约。桌面需可见且无遮挡。只向本进程启动的游戏窗口同步发送消息，不移动鼠标。默认使用非激活窗口，不能据此断言已验证物理鼠标、Alt+Tab 或玩家档。采集依赖仓内[客户区读取器](../../acceptance/desktop.py)和[业务与模块核对器](../player/player_probe.py)，它们不进入 SDK 或玩家包。

## 操作

从仓库根执行以下命令即可复核驱动。单元测试使用 CPU，覆盖采样相位、错误边沿、取消旧按压、丢失画面、重复补图和失败记录，不启动游戏。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/driver/test_window.py -v
python -I -B -S -X utf8 tests/play/flow/driver/test_sync.py -v
python -I -B -S -X utf8 tests/play/flow/driver/test_update.py -v
~~~

实机脚本把本目录加入自己的 Python 模块搜索路径，传入单款开发档的安装目录或可执行文件、新建的仓外取证目录。下例只采启动帧。

~~~python
from window import Window

with Window(app, work, canvas=(960, 540)) as window:
    opening = window.frame("opening", sample=True)
~~~

- 每次启动用独立档。只有验证重启和恢复时，显式传入同一 `local` 目录。驱动仅为子进程设置 `LOCALAPPDATA`。启动后核对 HWND 持有人、画布尺寸、档案位置、宿主与业务模块的摘要。首个成功帧须匹配进程的健康回执。
- 普通窗口容易被短暂遮挡时，可向非激活会话传入 `floating=True`，或只在采集进程的环境里设置 `NOVA_CAPTURE_FLOATING=1`。采集器先选取避开已有置顶工具的矩形，再仅将自有窗口置顶。在 `start` 中分别记录请求和实际使用的窗口层。每步仍检查用户输入是否变化、窗口归属、客户区尺寸与遮挡，失败时保留证据。
- `frame(name, elapsed, mouse=("down", x, y))` 发送按下，下一步可用 `"up"` 释放。时间用纳秒。传 `"click"` 时，同一步按下并释放。`tap(name, (x, y))` 分两步。设置 `f5=True` 将在本次指针消息之前发送 F5。首帧和取消后的恢复帧实际时长须为零。
- `cancel("focus")`、`cancel("cancel")`、`cancel("capture")` 分别向该 HWND 投递失焦、取消、捕获改变消息。恢复后可发送 `mouse=("late", x, y)`，此时不能出现任何指针边沿。
- `divisor` 等分画布宽高。逻辑坐标等于客户区像素坐标乘以 `divisor` 后加 `phase`。输入不可静默移位。若需要最近的可操作位置，由调用者显式调用 `snap(x, y)`。
- 传入 `discovery` 固定 SDK、构建、内容和源修订。以 `query(seq)` 查询同一回执。`supplement(seq)` 只在启动明确传入 `control=True` 且宿主允许时可补图。两种请求默认绑定最近一帧的会话。F5 换版后，传 `session=old["session"]` 仅可读取仍保留的历史，旧命令不得在新会话上重绘。首次成功补图查新展示号并比对画面。重复请求只能读原回执，不增加逻辑帧或命令号。

## 静止帧与桌面合成

一次开发档 `step` 返回后，宿主等待下一条命令。即使设备读回已完成，第一次 `DwmFlush` 后取到的客户区仍可能是上一帧。只有在此期间，且本帧有已核验的 RGBA，才允许针对同一设备回执重采桌面。首次对齐立即结束。否则最多加采两次，从首次复制完成起计 100 ms。这个上限只限制可接受的追加观察，不设定发布预算或保证系统调用在限时内返回。

每次都检查自有窗口、位置、输入干扰和遮挡。重采不重发指针、F5 或任何宿主命令，不推进帧号。持续不符、超过时限、遮挡、错误摘要均导致验收失败。实时玩家档、断线、丢失读回、历史补图不走此路径。

同一采样只占 `steps` 中的一条 `capture`。发生重采时，`priorSamples` 依次保存前面各幅 P6 的文件名、SHA-256 和 `observedNs`，图片随其他日志进入 `logs`。最后一次保留常规文件名和字段。所有样本均在本步观察结束后写盘。只有整次采集成功，才可把该步的 `observedNs` 用作编辑到可见结果的终点，等待同一帧期间的时间都包括在内。

独立复核成功记录时，按 `priorSamples` 和最终截图的顺序核对每个 P6 的原始摘要与采样时刻。时刻须严格递增，首尾相距不得超过 100 ms。将同一份 RGBA 投影为 P6，前面的各幅都应与投影不同，最后一幅必须逐字节相同。

### 桌面采样分段计时

收到完整的宿主应答后，驱动复用已空闲的应答读取线程，并行读取本帧 RGBA、核对路径与 SHA-256、执行整数相位投影。窗口归属与遮挡检查、`DwmFlush`、GDI 取像、像素比对始终由采集线程完成。首次取像后如仍须等待投影，等待会占用原有重采时限。不得在拿到投影后重新起算 100 ms。所有图片写完后仍要独立重读 RGBA 和最终 P6，逐字节复核。

新录制的这类 `capture` 步骤用同一单调时钟 `perf_counter_ns` 记下以下诊断字段。旧录制缺少这些字段时，只能使用原有的整段时间。某一步抛错时可能只有该段的开始时间。

| 字段 | 时间范围 |
| --- | --- |
| `readbackTiming.startNs/endNs` | 工作线程实际执行读回文件验证及投影的起止，可能与首拍重叠。 |
| `sampleTiming[]` | 从首次观察到末次观察，每次一项。按顺序对应 `priorSamples` 和最终图。 |
| `startNs`、`flushStartNs/flushEndNs` | 当次可见性检查开始，以及桌面同步调用的起止。 |
| `pixelsStartNs`、`observedNs`、`pixelsEndNs` | 进入 GDI 取像、完成复制与同步、返回 Python。原始采样时刻是中间的 `observedNs`。 |
| `ppmStartNs/ppmEndNs`、`compareStartNs/compareEndNs` | 转换 P6 和比较原始字节的起止。首拍两段之间可能等待工作线程。 |
| `writeStartNs/writeEndNs` | 观察全部结束之后，每张 P6 的创建、写入和关闭。 |

以相邻时间戳的差值排查延迟，避免把并行区间求和。整步 `endNs - beginNs` 包含归档时间。宿主逻辑时钟仍按命令的 `elapsed` 推进。即使迟到的图像与读回完全一致，超过上限仍然失败。针对这种情况的[单测](test_sync.py)使用虚拟时钟复现全黑首图及迟到约 467 ms 的正确重拍。

## 复核材料

`capture.json` 记录启动、实际进程和窗口、步骤、帧、查询、模块、健康回执、时刻、关闭结果与第一处错误。保留 `input.json`、`commands.txt`、`replies.jsonl` 和 `window.log`。核对有效运行时还需检查档位、版本、退出码、`closed` 以及是否存在错误。

启用 `sample` 后，`file` 是取证目录内的客户区 P6，`screen` 为其 SHA-256。帧的 `filename` 从 `output/` 下取 RGBA，`sha256` 为其摘要。以画布相位独立换算 RGB 并逐字节比较。断线或撤去回读时可留下客户区证据，但不能用它补造原始回读。命令历史的图像保存在 `output/<会话号>/`，第一次合法重绘另留 `recovered-<帧号>.ppm`。设备画面和业务事实由各案独立校验。

## PLROUND-02 同一安装的业务更新

[更新与恢复契约](../../../../specs/012-game/contracts/recovery.md)要求先取得四档 A 的独立收据，再另行编译和签发候选。[更新驱动](update.py)只调用签发工具的 `verify` 和 `stage`，不需要私钥。向 `Live(app, candidate, dotnet, issuer, trust, sdk_pin)` 传入单档安装目录、已签发的三文件目录、.NET 主程序、Nova.Issuer.dll、另行留存的 SPKI 公钥 Base64 和 SDK 清单摘要。首次验签后，`live.check()` 复查全部安装文件与候选摘要。请单独保管验收报告的摘要。

1. 新建独立的 LOCALAPPDATA 目录。每次启动给 `Window` 同一个 `local` 和新的 `work`。默认只认 A。预期 B 时传 `expected_business=update.expected(live.inputs, "B")`。此三元组固定版本、程序集摘要、清单摘要。开发会话同时核对宿主、应用、档位、PID、会话和本次构建。首帧展示号须与健康回执相同。
2. 在 A 有效展示后调用 `publish(inputs, save_root, folder, live)`。传入该游戏的实际存档根，勿使用日常用户档。工具从独立的 `delivery` 目录暂存更新，随即将来源改名为 `delivery-retained` 供复核。核对版本仍为 A 的后续操作。整机是否断网须单独记录。
3. 冷启 B 前后使用 `snapshot(inputs, save_root, folder, label, live)`，标签为 `before` 和 `after`。开发会话首帧之前应已提交尝试，玩家档在进程启动前取样。复核 `selection.json` 和实际槽位的签名及三份文件。首次就绪、尝试、确认的代次依次为 1、2、3。调用 `verify_chain(inputs, ready, before, after, first)` 和 `health(inputs, work, version, first)`。再次冷启已确认的 B 时，`first=False`，代次仍为 3。每次换新的取证目录。
4. 回放时先比对独立获得的报告摘要。向 `publish`、`snapshot` 传入 `save_root=None`、`live=None`，从保留的候选副本、原始选择记录和回执复算。驱动仅覆盖正常更新，故障后的隔离、回退、账本与可见行为须按各游戏的独立用例复核。
