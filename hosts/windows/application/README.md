# Windows x64 游戏宿主

[安装与运行约定](../../../specs/012-game/contracts/application.md) · [模块入口](Entry.cs)

游戏程序以零参数启动。按 Esc 或关闭窗口退出，失焦暂停，恢复的第一帧不累计后台时间。存档按本地用户所在的 LOCALAPPDATA 下 Nova/、项目小写名称和 preview、pack 档位分开。测试进程将该目录定向到独立空目录。无需改变系统级设置。

## 开发会话

仅开发档接受 `--session <config.json>`。指定 UTF-8 文件，字段为 width、height、divisor、phaseX、phaseY、passive、out、discovery。后三个采样参数可为 0，未指定的尺寸取安装值。out 指向本次空的绝对目录。discovery 为安装版 Agent 从本工程发现的 sdkId、buildId、contentRevision、sourceRevision，可在不查来源时省略。按动作保留最近 32 份命令，输入使用窗口消息，标准输入不接受指针或赋值。

启动后写一行 JSON，含 ok、pid、hwnd、width、height、logicalWidth、logicalHeight、divisor、phaseX、phaseY、passive、host、identity、session、saveRoot。其后标准输入与输出按行 UTF-8，一个 JSON 请求对应一个回复。

- `{"op":"step","number":1,"elapsed":0,"sample":true}` 推进一帧。number 从 1 逐一递增。elapsed 是纳秒，限 500000000。sample 请求保存 RGBA。可选 dropReadback、disconnect 只限开发会话的结果记录链。F5 通过窗口发键消息，下一步重读。开发帧返回 ok、number、elapsed、clock、edges、held、observation、receipt、gpu、rows、history、latestSeq、filename、sha256、cancelCount、refresh、imagePins 和 reloadError。observation 对应 IApplication.Inspect()，使用 camelCase，edges 同 S3。receipt 是本次可见画面的实际凭据。没有交付到会话的图像不记录为已取得。
- `{"op":"query","seq":1,"session":"<原会话号>"}` 查询原操作。`{"op":"capture","seq":1,"session":"<原会话号>"}` 请求补图。会话号来自发出操作时的回复，序号从 1 开始。仅用序号不足以确定操作。回复含 ok、reply、latestSeq、session。查询不推进游戏。成功换版后，紧邻的上一会话仅支持剩余历史查询，两个会话合计最多 32 项。旧会话补图返回 `session_mismatch`，当前会话只可重绘仍在展示的原命令。
- 发送 ASCII 行 `stop` 有序关闭。最后一行含 ok、closed、frames。

被动采集使用本进程自有可见窗口，按 (clientX × divisor + phaseX, clientY × divisor + phaseY) 得到逻辑坐标。客户区捕获和设备读回分开比较。玩家档没有上述入口。

## SDK 配对

宿主的 FrameLoop 以内部构造器创建借用的 GameFrame。通过 UnsafeAccessor 连接这一版 Nova.Language.dll 的私有帧布局，头版本为 0x4e470002。宿主与语言库在 SDK 清单中一起锁定，游戏工程只消费 Update 参数。此处不提供原生 Session 服务，停止与关闭由窗口负责。更换帧布局或构造签名时需配套重建宿主、复验两个档位，不支持自行替换单个运行库。
