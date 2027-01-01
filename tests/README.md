# 从改动找到测试

[星潮与星港](../games/README.md) · [双游戏验收](../specs/012-game/contracts/game.md) · [项目测试指南](../docs/engineering/TESTING.md) · [平台作业](library/platform/README.md)

从仓库根运行下列命令，使用 Python 3.11 或更高版本。把系统临时目录和每次测试的输出放在仓库之外。保留首个失败的日志、输入和制品，重跑选新目录。

## 先看改了什么

| 改动或症状 | 先查哪里 | 在什么条件下复验 |
| --- | --- | --- |
| 机库出发、暂停、回机库或多次装入 | [完整循环](play/loop/flight/README.md)、[归属](play/loop/ownership/README.md)、[安全点](play/loop/transitions/README.md) | [遍历](play/loop/enumeration/README.md)与[批次](play/loop/batch/README.md)分开测，延迟提交见[在途资源](play/loop/inflight/README.md) |
| 界面、画序、重绘或喷焰异常 | [窗口复跑](play/view/desktop/README.md)、[已显示版](play/view/snapshot/README.md)、[画面对照](play/view/reports/README.md) | 区分提交与可见，分开查[星港按钮](play/view/starport/README.md)、[多行](play/view/text/README.md)、[列表](play/view/list/README.md)、[反馈](play/view/feedback/README.md)与[喷焰](play/view/plume/README.md) |
| 从画面定位组件、授权或恢复继承 | [会话安装](play/session/cli/VERIFY.md)、[点选](play/session/preview/README.md)、[源修改](play/session/edit/README.md) | [业务后果](play/session/outcome/README.md)另需对应命令及权威事实，不能用截图补齐 |
| C# 声明、工厂或场景读取异常 | [创作工具制包](../docs/engineering/PLAY_AUTHORING.md)、[类型负例](play/types/negative/README.md)、[同型重复挂载](play/types/multiple/README.md) | 核对项目、配置、类型表与工厂摘要，再查[客户端](play/types/consumer/README.md)与[裁剪成本](play/types/measurement/README.md) |
| JSON 编辑、来源、撤销或显示结果不一致 | [命令与事务](play/edit/transaction/README.md)、[外部接收](play/edit/authoring/README.md)、[实机复查](play/edit/desktop/README.md) | 查[源与包差分](play/edit/parity/README.md)、[增量计数](play/edit/scale/README.md)，再分别核对[机库](play/edit/hangar/README.md)和[按钮](play/edit/portplay/README.md) |
| 需要验收两款正式游戏与随包 A | [独立构建和实玩](play/flow/endtoend/README.md)、[业务结果](play/session/results/README.md)、[签发和安装反例](play/desktop/rejection/README.md) | 复核游戏窗口、受理、账本或轨迹、反馈和失效操作。按[封存步骤](../tools/cli/verify/seal/README.md)交接签发版本 |
| SDK 搬迁、断点、工作区或发行包有误 | [独立安装指南](../docs/engineering/PLAY_SDK.md)、[故障工具](play/kit/check_failures.py)、[接收器](play/first/receive.py) | 分别验两款的编译输入、回执和 PDB。交付后用[文件核验](play/first/offline.py)检查故障副本。真实输入和画面分别用 [play.py](play/acceptance/play.py) 和 [frames.py](play/acceptance/frames.py) 复查 |
| 新增 C# 文件后游戏没变化，或换路径就找不到图片 | [工程准备](library/gameplay/test_managed_cli.py)与[旧命令对照](library/gameplay/test_game_inputs.py) | 先跑下方工程测试。对照 `Scripts/`、组装后的源文件、两套纹理与横竖屏标记，再编译玩家包 |
| 星潮换道、收集或胜负出错 | [路线模型](library/starfall/model/ModelTests.cs) | CPU 的 `model` 覆盖 256 条路线。先查每波水晶、护盾与生命，再查结算 |
| 星潮画面、暂停或按钮不一致 | [飞行与暂停](library/starfall/flight/verify.py)、[界面](library/starfall/hud/HudTests.csproj) | CPU 查 `flight`、`build-hud`、`hud`。真实像素与点击另跑 [Windows](library/starfall/windows.py) 或 [Web](library/starfall/web.cjs) |
| 星港换语言、升降、重启或尾焰异常 | [操作与喷焰](library/starport/model/PortTests.cs)、[生命周期](library/starport/model/Lifecycle.cs) | CPU 的 `starport` 核对五种尺寸、120 Hz 双侧喷焰、重入、重新绑定与迟到停止。实际显示另核截图 |
| 平台异常、恢复后第一次操作丢失 | [Windows](../ci/library/windows/README.md) · [Android](../ci/library/android/README.md) · [iOS](../ci/library/ios/README.md) · [桌面 Web](../ci/library/web/README.md) · [移动 Web](../ci/library/mobile_web/README.md) | 按[协作规程](../docs/engineering/COLLABORATION.md)预约所需桌面、GPU 或真机。记录目标、后端、制品摘要、前后台变化和下一次真实输入 |

## 工程测试与 CPU 回归

**检查工程和资源。** 先用[项目工具](../tools/project_builder/nova_game.py)列出两个工程的输入，再运行使用临时目录的测试。若新增文件未进入 `result.sources`，对照[清单与文件选择用例](library/gameplay/test_managed_game.py)检查它是否位于该工程的 `Scripts/` 下。组装成功后，仍需单独验证编译、启动和玩家操作。

```powershell
python -B tools/project_builder/nova_game.py inspect --project games/Starfall
if ($LASTEXITCODE) { throw '星潮工程检查失败' }
python -B tools/project_builder/nova_game.py inspect --project games/Starport
if ($LASTEXITCODE) { throw '星港工程检查失败' }
python -B -m unittest discover -s tests/library/gameplay -p "test_*.py" -v
```

**检查游戏逻辑和绘制命令。** 在 Windows x64 的 MSVC 开发终端运行，需 Windows SDK 和 Windows PowerShell。先用 `dotnet --list-sdks` 确认 .NET 10。若 SDK 在独立目录，改用该目录为 `$net` 赋值，目录下须有 `dotnet.exe`。以下命令只用 CPU，图形检查使用 Null RHI。

```powershell
$net = Split-Path (Get-Command dotnet.exe).Source
$out = Join-Path ([IO.Path]::GetTempPath()) ("NovaGameChecks-" + [guid]::NewGuid().ToString('N'))
python -B ci/library/verify_game.py --dotnet $net --out $out
if ($LASTEXITCODE) { throw "回归失败，检查终端与 $out 中的日志" }
```

[默认 all](../ci/library/verify_game.py) 共 18 步，包含原生服务、资源、星潮、星港和 Circuit。先看 `steps.json` 中首个非零 `exit` 或 `confirmed: false`，再读同名的 `<步骤名>.log`。进程成功退出也可能缺少必要的覆盖记录。若尚未写出步骤，先查终端报错和工具链。加 `--suite circuit` 仅执行 Circuit 的模型与帧两步。

**复查已有星港截图。** 将 `$capture` 指向同一批 PNG 和一份 `observed.jsonl` 或 `events.jsonl` 所在目录。全屏图直接使用下面的命令。若截图含顶部系统栏，另传 `--top` 加实测物理像素数。

```powershell
python -B tests/library/starport/screens.py $capture --particles
```

[回放](library/starport/screens.py)检查时序、图像摘要、按钮字图、火箭位置和连续喷焰。旧录制只说明采集当时的画面。120 Hz 的 CPU 输入也不能证明手机实测帧率。

## 保留原验收口径

- **LIB**　按[主机回归](../ci/library/README.md)单独执行工程、工具和历史用例。双游戏 CPU 回归不能替代主机检查或各端实跑。
- **REF**　运行 `python -B tests/refactor/check.py --list` 查看分组与回放所需材料。[星辉商店](refactor/consumer/README.md)用于框架练习，[工具对照](refactor/acceptance/trials/README.md)另验开发者与 Agent 的接手结果。
- **PLAY**　依照[双游戏计划](../specs/012-game/plan.md)逐项交证。分开记录两款游戏、每个目标与实测版本，保留缺失项。外部作者原创、盲测和产品放行按[产品验证](../docs/engineering/PRODUCTION_VALIDATION.md)单独签收。

## 迁移测试时

1. 游戏源码与素材归 `games/`，工程创建、组装和导出归 [tools/project_builder](../tools/project_builder/)。测试目录只保留调用、夹具、录制和独立判据。新增生产工具通过公开入口交付，脱离测试树也须可用。
2. 先冻结迁移前的套件、具体用例名和跳过项。[LIB 主机脚本](../ci/library/verify_host.py)按测试目录派生组名，[REF 分组](refactor/check.py)与[旧终审注册表](final-review/verify.py)另有显式路径。从 `tests/` 一次发现可能漏掉子树。迁移后按名称逐项核对，有改名就记录新旧映射，保留失败、负例和历史输入。
3. 保留 [Circuit 快照](refactor/baseline/run.py)和 [Orbit 复用星潮贴图](library/relay/assemble.py)的对照。同步检查消费者、CI 和文档，再在干净目录复跑。替代路径通过并完成独立复核后，才按原计划处理旧入口。
