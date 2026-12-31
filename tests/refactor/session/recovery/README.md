# RFOBS-03 断线恢复与同帧补采

[TEST-011-10](../../../../specs/011-refactor/spec.md) · [重试判据](../../../../specs/011-refactor/contracts/agent.md) · [开发会话](../../../../docs/architecture/target/devtools.md) · [Windows 基线](../windows/README.md)

一次发奖可以同时留下两种结论。项目已确认发奖，应用已提交并呈现，第一次请求截图却因缓冲区短一个字节而失败。重连时先查原命令。只有截图需要补采，不能再点一次，也不能重新执行游戏更新来补图。

## 复跑

从项目根使用 Python 3.11+、.NET 10 x64、MSVC、Windows SDK、CMake 和 Ninja。下列输出均使用不同的仓外新目录。`$dotnet` 为 `dotnet.exe` 的绝对路径。`$base` 是已封存的 RFOBS-02 原版构建目录，含 Trace 套件、`sdk.json`、工程和开发包。构建脚本默认核对原版 r02 的 `report.json` 摘要。使用独立复建版本时加 `--base-pin` 及该次保存的摘要。

```powershell
python -B -X utf8 tests/refactor/session/recovery/test_recovery.py --dotnet $dotnet --out $cpu
python -B tests/refactor/session/recovery/test_build.py
python -B tests/refactor/session/test_observe_request.py -v
python -B -X utf8 tests/refactor/session/recovery/build.py --base $base --dotnet $dotnet --out $build
```

[test_recovery.py](test_recovery.py) 以独立计数器测试实际命名管道，覆盖只读拒绝、实例和版本失配、异内容重试、截断消息、显式取消、断开连接、回执丢失、补采异常与历史过期。此处不启动图形设备。开发包使用原始 [RewardCards.cs](../../fixtures/RewardCards.cs)、[项目入口](RewardGame.cs) 和新的私有 Windows 宿主，保留原套件与公共 SDK。

设备采集前按[协作规程](../../../../docs/engineering/COLLABORATION.md)登记 Windows-CoreCLR、Windows-D3D12、`device:gpu-10de-24c9`、`device:gpu-01`。传入构建时保存的 `report.json` 摘要 `$buildPin`。脚本核对硬件与开发包后，每种场景新启一个实例。

```powershell
python -B tests/refactor/session/recovery/drive.py --build $build --build-pin $buildPin --dotnet $dotnet --out $runs
```

保存 `manifest.json` 和采集时输出的 SHA-256。逐项核对清单与证据的摘要后，可在无设备的环境重读对话和图像。下例复验成功发奖一组，其余可选 `readonly`、`disabled`、`denied`。

```powershell
python -B tests/refactor/session/test_observe_request.py --case granted --replay "$runs/granted/proof" --raw "$runs/granted/raw" --out $verification
```

## 操作与回执

[开发主机](RewardHost.cs)从已验证的绝对路径启动游戏。父进程通过继承的标准输出取得一次性端点信息并保持标准输入写端，关闭时游戏退出。客户端连接[本机同用户命名管道](../../../../engine/bridges/dev_session/LocalSession.cs)，每次重连先以 `hello`、协议 2 和原会话标识核对身份。一次仅服务一个连接。默认只读。驱动游戏时启动器和 [CLI](../../../../tools/qa_cli/observe_request.py) 都须显式允许控制。协议 1 的[无图形会话](../README.md)保留原接口。

每次操作附带会话、运行实例、代次、构建、活动内容版本与挂载代次。命令正文只有项目列出的命令名，不接收路径、脚本或隐式参数。UTF-8 JSON 每条一行，最多 4096 字节。断线时丢弃未换行的残片，释放连接并取消待执行命令。

| 操作 | [回执记录](../../../../engine/bridges/dev_session/CommandHistory.cs) |
| --- | --- |
| `submit` | 新序号从 1 连续递增，同时仅一项排队。同序号同正文查已有结果，异正文拒绝 |
| `execute` | 调用前核对已排队命令。送达子进程后通知 `running`，处理完成后记录原始业务状态和提交回执。重复请求不再运行游戏 |
| `query` | 序号 0 读当前状态。正序号读指定命令及其补采记录。只保留最近 32 条，淘汰的序号返回 `expired/history` |
| `cancel` | 只取消尚未执行的命令。已经执行则返回 `conflict/too_late`，不回滚已发奖励 |
| `capture` | 原帧读回失败时对当前保留帧重画一次。新帧已取代它时返回 `expired/frame`。重复取已完成的补采只返回保存的图像回执 |

`execution=applied` 表示项目完成本次命令。发奖是否成功要看项目的 `state.result`。丢失游戏响应会记录 `unknown` 并停止该实例上的新业务。客户端断线后可以重连同一宿主。宿主退出后历史随之失效。外部持久余额、跨进程重启恢复和实际奖励服务均不在本次验证范围。

## 逐项判定

- [采集脚本](drive.py)在桌面外的隐藏窗口定向投递坐标 (720,270)，按下和放开分属两帧。授予、拒绝和经过 501 毫秒由项目约定的开发按键触发。设备路径只验证注入输入及 D3D12 单视口，不覆盖物理鼠标、桌面合成和多视口。
- [独立断言](../test_observe_request.py)使用预存[业务真值](../../fixtures/rewards.json)。禁用时请求为 0。拒绝时请求为 1，右卡发奖和爆发都为 0，拒绝原因保留。成功时仅右卡发奖 1 次、爆发 1 次并产生 12 颗星。
- [原生采集](capture.cpp)让第一次读回申请少 1 字节，检查容量失败未额外提交。客户端收到执行进度即断开，重连只查原命令。补采沿用原帧、原提交、纹理挂载、目标和设备，核对新围栏值及完整 RGBA。原失败仍在 `receipt`，成功补采另存于 `capture`。
- 另用一个新序号把同一领奖回执送入项目，核对发奖和爆发次数没有增加。推进特效时钟 501 毫秒后存活数为 0。后续截图请求不允许拿当前图像冒充旧帧。
