# RFFLOW-02 星辉商店交互与补采

[运行说明](README.md) · [01 采集约定](contract.md) · [任务与实测](../../../specs/011-refactor/evidence/TASK-011-14.md)

## 开发入口

游戏使用同一份可编辑工程和试玩画面。保留 `--play`、源版 `--capture` 和包版 `--capture` 的协议。仅开发版编译 Interaction、InteractionFrame 与 SecondView。使用 [Program.cs](game/Program.cs) 启动，参数均为绝对路径，EVIDENCE 必须是工程之外的新目录。

```text
dotnet Counter.dll --exercise --input PROJECT --out EVIDENCE
```

由交互驱动启动本命令并处理管道。程序调用 `Play.Exercise(string project, string output)`，复用 Play.WithSession、同一组游戏对象、输入处理和带装饰的实际绘制。只向本进程的隐藏窗口发定向消息。业务请求和返回分开，允许画出尚未结算的中间帧。游戏不写工程。发布用的包版没有此入口。

## 保存握手

驱动先独立运行 01，保留 RECORD/regression。另将同批正常顺序的 A 复制到 RECORD/exercise/work。游戏从这份副本首开，在下列三个时机各向标准输出写一行 UTF-8 JSON 并刷新，等驱动核对会话和当前有效的 PreviewSnapshot.Digest、完成写入后，再接收一行响应。

| phase | 等待时机 | 写到副本的 assets/scene.json |
| --- | --- | --- |
| save | 右侧按钮已按下，尚未松开 | 同批 01 预览且已合入的 B，右侧放置 17 的剑透明度 0.5 |
| broken | B 生效，旧按压已松开 | 同批坏引用场景 |
| repair | 坏引用已报错，仍显示 B | 恢复已确认的 B |

游戏请求、驱动应答与最后一条游戏通知的形状如下。pid 和 qpc 为整数，session 是进程新建的 GUID。前三次应答的 sha256 是实际写入的场景字节摘要，末次通知的 sha256 是整个 interaction.json 的摘要。摘要均为小写十六进制 SHA-256。

```json
{"phase":"save","session":"…","pid":1234,"qpc":123456789,"revision":"…"}
{"phase":"save","session":"…","sha256":"…"}
{"phase":"done","session":"…","pid":1234,"file":"interaction.json","sha256":"…"}
```

每次握手后通过 F5 走试玩的重载路径。三个回合共享 PID、会话、World、场景和卡片实例。拒绝替换后，保留可用版本、输入来源及本次故障。输出共四条游戏消息，标准错误单独保存，成功退出码为 0。顺序、内容、读集、写集或进程异常均应终止本次验收并保留现场。

## 交互次序

| 帧名 | 观察点 |
| --- | --- |
| initial、held、edited、released | 从 A 开始，右按钮按下跨越保存和 F5，松开时旧按压失效，不能领取 |
| broken、repaired | 坏引用拒绝，修复后仍为 B，左侧、模板和业务不变 |
| disabled-ready、disabled | 切到禁用并实际按下、松开，不产生请求 |
| denied-ready、denied-down、denied-pending、denied | 重置后提出请求，先等待，再显式拒绝，不能发奖或发射 |
| ready、stale、down、pending | 重置为可领取，旧代响应无效，当前请求等待新回执 |
| birth、duplicate | 成功结算一次，右侧在本帧发射十二颗星，重送同一响应不重复生效 |
| sample、second、short、retry | 取有效快照，投影第二视口，再提交主视口使短缓冲读回失败，重交原画序补采 |
| fade、boundary、expired | 复核晚期投影、寿命边界与到期回收 |

按 Stopwatch 的频率记录单调时间。出生以后的采样目标为 0、125000、375000、500000、501000 微秒。先等到目标再取样，分别保留真实计时点和效果时钟，目标值不表示实际提交恰好在该微秒完成。效果按固定步长采样，发射当帧先走 1000 微秒，将此时的效果时钟作为粒子年龄零点。重复响应记录拒绝原因，不增加发奖、发射次数或粒子年龄。

此序列共 14 条窗口输入、10 条事件、22 次布局和 25 次设备提交。成功时右侧有 12 颗存活粒子。裁剪、重叠和字形外一像素保护区都会影响实际看到的亮点数，因此分别检查粒子状态、可见投影和去重后的着色像素。粒子年龄达到 500 毫秒时已回收，下一次采样再确认仍为零。

## 原始记录

RECORD/exercise 保留 work、commands.jsonl、saves.jsonl、save.json、process.json、stdin.log、stdout.log、stderr.log。其 evidence 目录保存 interaction.json 及原图，字段使用 01 的序列化规则。

- 顶层包含 schema、pid、session、frequency、width、height、inputs、events、frames。inputs 是窗口收到的 CounterInput。events 按先后保存 frame、kind、qpc、request、accepted、applied、reason。
- 每帧记录 name、inputCount、eventCount、mode、pressed、hover、live、feedback、game、revision、reads、hashes、fault、request、pending、claimed、elapsedUs、qpc、render、originQpc、targetUs、waitStartQpc。输入和事件按累计数量归入相邻帧，分开核对业务响应与绘制结果。
- render 包含 file、sha256、receipt、view、quads、labels、stars、viewport、deltaUs、leftEvent、rightEvent、left、right、source、beginQpc、endQpc、capacity。view 是 01 的原始投影，quads 是装饰后的实际提交画序，labels 与 stars 给出装饰画面的文字和星光位置。左右效果快照各自包含 report、states、particles。
- 正常帧在 960×540 的 RGBA8 图像上读回 2073600 字节。second 复用 sample，将右剑区域 (636,212,128,112) 先裁剪再放大两倍，放在同一画幅左上 (8,8,256,224)。viewport 记录源区、目标区、缩放倍数、背景、原命令数、投影命令数及对应的原画序索引。
- short 重新提交 sample 的主视口命令，仅提供 2073599 字节，必须已提交和呈现，状态为 3，读回为 0，file 与 sha256 均为 null。retry 使用 Display.Redraw，取得新回执和与 sample 相同的原图。三个观察帧不推进效果时钟。

## 离线复查

RECORD/summary.json 封存本轮文件与独立回归的摘要。使用采集时另存的摘要执行 [interact.py](interact.py) 的 verify，先核回归及保存，再从同一份原档重算以下三组结果。

- [业务与来源](../acceptance/interactions.py)使用 `verify(record, pin=pin)`，按原输入和响应重放状态，交叉核对磁盘写集、进程和时钟。
- [星光与字形](../acceptance/stars.py)使用 `verify(record)`，核对两个效果实例、投影、文字保护及两个按钮范围内的像素。
- [第二视口与补采](../acceptance/viewports.py)使用 `verify(record)`，核对画序、坐标映射、全幅图像差异、短缓冲回执和重画。

原图、计数、动作、时钟、覆盖范围与回执须相互吻合。单独的帧名、成功标记或最终画面不能证明整个过程。
