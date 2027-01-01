# 星港正式业务 A 的命令回归

[PLRACE-03](../../../../specs/012-game/work.md) · [两作操作](../../../../specs/012-game/contracts/game.md#starport) · [正式接入](../../../../specs/012-game/contracts/application.md)

正式模块由项目编译，使用 `Project.Game`，独立于原作入口。固定宿主的 `Start` 装入项目，`Update` 借用输入和绘制缓冲，`Presented` 才发布相应的布局，`CancelInput` 撤销捕获。开发档额外允许 `Reload` 和 `Inspect`。切换入口不改原作的航迹、时钟上限、左右键动作、贴图槽或连续尾焰。原作仍按 [S1](../../../../games/Starport/README.md) 的方法复验。玩家档不暴露重读或观测方法。

启动时按组件的 state 选出共享、中文已落稳、独立三类布局。未拆分时中文已落稳沿用共享值。F5 读取整个候选，失败保留当前布局和本局进度。重读成功但画面尚未换版时，在原按钮完成的点击由游戏拒绝，原因是 `binding_changed`。这项检查防止旧按压作用到新的控件。新展示后再点生效。按钮拒绝提示使用随包已有贴图和画笔。失焦或捕获取消后先确认恢复帧，迟到的释放无效。

验收按 [PLTRACE-03](../../../../specs/012-game/contracts/session.md) 分开比较点击、受理、原始高度参数、火箭中心和喷焰。右键文案切换不证明落地。CPU 用例只复核实际模块提交的绘制命令和开发档观测，窗口、GPU 与独立玩家档实操另行验收。

## 在项目根复跑

使用[已验证运行库和两档星港类型库](../../loop/install/README.md)，并核对安装摘要。以下路径为 Windows x64 本机示例。使用 Python 3.11+、.NET SDK 10.0.405、CoreCLR 10.0.16 和未创建的仓外输出目录。

~~~powershell
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$matrix = 'E:/NovaS3-typefactory-check/candidate3'
$pin = '1b56593744b2e8614df142df46db39344d2356c8002552a0dc9ebc96d70f2f42'
python -I -B -S -X utf8 tests/play/flow/port/run.py --dotnet $net --candidate $matrix --runtime-pin $pin --out 'E:/NovaS4-Port/星港 双档复核'
~~~

[运行脚本](run.py)先核对安装、项目类型源码和两档生成库。仅在仓外复制[正式工程](../../../../games/Starport/Application/Business.csproj)，使用其中的 `Project` 和对应的类型表，生成独立的发行内容包。两档各自编译本测试的 CPU 入口和正式业务项目，核验模块的项目、档位和宿主摘要。这里的 `Nova.Desktop.dll` 只包含[正式接口](../../../../hosts/windows/application/Entry.cs)与[命令测试](Program.cs)，不能替代正式宿主签发、冷启动或实机验收。游戏代码没有测试依赖。

## 结果如何复核

- `summary.json` 保留源清单、实际依赖摘要、开发档和玩家档各五种尺寸的两局命令摘要。每档每尺寸 278 帧，共 1,390 帧。确认首次落稳、400 毫秒末段反向和换语、失焦取消、新局无旧粒子、时间上限及 120 Hz 连续喷焰。后 120 帧逐帧按可见粒子中心分别统计左右下限。
- `parity` 另将[原作](../../../../games/Starport/Scripts/Game.cs)和正式入口放在相同时钟、同一批输入下。固定种子 20270101，每档每尺寸 4,096 帧，含 354 次起降操作、364 次换语以及按钮间隙、越界点击和不同长度的时间步。每个点击在同帧内按下并释放，以原放置值逐帧逐位比较两者提交的所有绘制命令，保留首个分歧帧。按压态皮肤、跨帧取消与热改用其他场景单独测量。
- 开发档另测 60 帧。将 18 号放置移至第一行并改右键，校验 1、2、3、378、420、540 六种宽度的半开命中，另验 0 和 541、重复角色、图片发布回调失败、修复和撤销。回调失败由测试模拟，实际 PNG 解码另走窗口验证。
- 在 48 颗粒子仍存活时，另测 21 帧，核对超量丢弃、中英文切换与重试提示、同帧重读后的拒绝、晚一帧释放的取消，以及新点击恢复。重读时的拒绝留下 `binding_changed` 和空请求号。正常请求号关联本局实际手势。按住下一帧先发布新一代布局，之后松开时不再产生决定。
- 每档分别换成另一档的 `Nova.Assets.dll`、`Nova.SceneAssets.dll`。期望退出码 2，分别记录 `reader_profile_mismatch` 与 `adapter_profile_mismatch`。恢复正确库后完整复跑，结果必须与原来一致。玩家业务模块没有 `Reload` 或 `Inspect` 方法。
