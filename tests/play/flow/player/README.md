# 独立玩家窗口取证

[双游戏玩法](../../../../specs/012-game/contracts/game.md) · [桌面接入约定](../../../../specs/012-game/contracts/application.md) · [窗口机制](../../../../hosts/windows/application/window/README.md) · [星潮实玩](../player_fall/run.py) · [星港实玩](../player_port/run.py)

PLRACE-01 至 03 和 PLROUND-01 的 Windows x64 玩家档使用同一个[进程外驱动](player_window.py)。两款程序按零参数启动，游戏使用自身时钟。驱动不连接开发会话，不向游戏进程写数据，不提供测试专用入口。只在已登记的本机独占桌面使用真实窗口。运行中若切换前台、操作桌面、遮挡客户区或系统拒绝前台，本次保留失败记录，另开新目录复验。

[零参数开发档补验](../endtoend/README.md)复用相同的前台和像素采集机制。只有 PreviewWindow 接受开发档并提供 F5，使用独立的 nova.play.realtime-preview.v1 记录。本文的 Window 和玩家复核器仍只接受 pack。

## 复核已有记录

在项目根执行以下命令。第一条只跑 CPU 用例。第二条核对一次已取得的玩家运行记录。第三条在同一检查中叠加已安装应用的原文件核对。目录可以整体搬移。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/player/test_player.py -v
python -I -B -S -X utf8 tests/play/flow/player/verify_player.py <含capture.json的目录>
python -I -B -S -X utf8 tests/play/flow/player/verify_player.py <含capture.json的目录> --app <同版应用安装目录>
~~~

[离线检查](verify_player.py)核对时间、窗口坐标、健康回执、模块来源、进程端点计数和 P6，仍须按游戏复核操作及可见结果。只读记录本身不能证明签发身份。验收方须从独立留存的摘要取得可信制品和采集输入，另核对签章与完整包。

**PLROUND-02 业务 B。** 默认采集与离线复核仍要求 A。按[更新驱动步骤](../driver/README.md)用 `expected(inputs, "B")` 取得本次候选的版本、模块和清单摘要，分别作为 `Window` 与 `verify_player.verify` 的 `expected_business` 关键字参数传入。不要用待检查的健康回执填写预期。原安装的 `modulePin`、`manifestPin` 始终指向 A。实际启动的版本及两个摘要在 `health` 中。挂起恢复与强停后重新启动分别复测。只有明确要求强停已确认 B 的用例可传 `expected_forced_stop=True`，只接收强停标记、未发正常关闭请求、退出码为 1 且采集完整的记录。常规退出失败仍归失败。

默认先等窗口正常显示。若已登记的空闲桌面没有把前台交给新窗口，可在运行采集脚本的 PowerShell 会话设置 `$env:NOVA_TEST_PLAYER_FOCUS = 'restore'`。此选项只给采集器使用，不进入玩家进程。常规请求无效时，采集器在首次启用前只对自己的游戏窗口请求最小化后恢复。请求本身不算获得前台。系统未交前台、检测到桌面输入或其他进程切换时不执行游戏操作。保留失败记录并在新目录重跑。设置为 `default` 可恢复默认方式。

启动或恢复时，系统可能先交还前台，再把活动窗口和键盘焦点交给游戏。采集器在原有超时内等三者都指向本次启动的窗口。首次获得前台后不再请求激活。其他窗口取得焦点、丢失前台或发生外部输入时立即失败。回执 `idle` 按启动及每次恢复记录 `foregroundAt`、`focusedAt`，若有等待另记 `pendingFocus` 次数。恢复后仍须保持 150 毫秒连续检查，操作和采样时对焦点缺失直接判失败。

## 怎样采集

1. 使用 `Window(app, work, canvas=(960, 540), local=None)` 上下文。app 指向已经核对的独立安装，work 使用仓外全新目录。默认存档根为此次 `work/local`，同档重启时把上次的 `w.local` 传给新窗口。每个子进程独立设置 LOCALAPPDATA、工作目录和临时目录。PATH 只留系统目录。完整画布尺寸须符合该安装的声明。
2. 只向本次启动的前台子窗口发送同步 Win32 消息。每条边用 `down`、`up` 或一对 `tap`，分别记录设计坐标、实际可点客户区坐标、采样后的逻辑坐标和鼠标捕获状态。前台不可得时只在未发生其他输入的前提下按系统空闲策略请求本窗口正常显示，失败不会继续派发事件。没有全局输入注入，也没有修改前台策略。
3. `read` 在 DwmFlush 后从可见客户区复制 RGB，前后均检查所有权、前台、焦点、遮挡和客户区位置。立即返回可供判图的 `Frame`，同时计算原始 P6 的 SHA-256。按 `monotonic` 秒标记 `start` 和 `time`，窗口消息返回时刻和可见帧采样时刻分开。不能将它们当成内部帧号或精确战斗步。
4. `cancel` 发送 WM_CANCELMODE。`minimize` 和 `background` 通过系统实际最小化原窗口并核对失焦，恢复后检查捕获已丢弃。后者可在块内启动另一份独立存档的程序，验证两个进程同时存活时的状态隔离。按住后取消、迟到的松开和新点击需由具体游戏另验画面。
5. 正常退出通过 WM_CLOSE，要求返回码 0。采集目录保留原始 `capture.json`、`health.json`、日志和画面。含错误的运行不可签收。[进程核对](player_probe.py)按子进程实际创建时间和 PID 对应首帧确认，比较业务 A、清单、依赖和安装路径。业务程序集从内存载入，实际执行身份来自该次健康回执。模块表另查私有 CoreCLR、D3D12、图形桥与运行库。只记录本进程在观察时点的 IPv4、IPv6 TCP 与 UDP 条目数，不能从零计数推断进程全程或整个设备离线。

采集回执的 `captureStorage` 为 `after-close` 时，每个窗口在内存保留最多 128 MiB 原始 P6，超限即失败。为避免磁盘延迟挤占输入时间，退出上下文时才在 work 下按序新建文件并读回复核，届时才能使用 `Frame.path`。中途失败仍尝试保存已有帧，若名称冲突则保留原文件、标记该次无效，继续保存其他帧。回执中 `flushed`、`pixelStart`、`time`、`checked` 和 `buffered` 分别记录刷新返回、开始采图、采图返回、可见性复核结束和编码缓存完成的时刻。`writeStart` 和 `writeEnd` 包围单帧写入及读回检查。操作卡只使用实际输入和采样时刻。

所有窗口测试属于 Windows 本机实测。定向消息不能代替物理鼠标和触屏，最小化与恢复不代表实际 Alt+Tab。开发工具隔离、异机交接和后制业务分项验收。
