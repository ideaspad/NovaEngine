# 星潮随包 A 的逻辑与绘制命令回归

[双游戏契约](../../../../specs/012-game/contracts/application.md) · [玩法判据](../../../../specs/012-game/contracts/game.md) · [正式工程](../../../../games/Starfall/Application/Business.csproj) · [机库与战斗入口](../../../../games/Starfall/Application/Game/StarfallGame.cs)

本组使用同一个 [IApplication](../../../../hosts/windows/application/Entry.cs) 和两档正式工程。先在独立目录编译 CPU 测试宿主，再把每档真实的 `Game.Business.dll` 装入宿主。输入为带坐标的按下和释放，时钟由驱动分步提供。每次 `Presented` 只表示该组 CPU 命令已经由驱动接收。窗口、输入设备、实际展示、签名及封存另验。

## 准备和执行

用公开创作工具分别打开和导出 [Project](../../../../games/Starfall/Application/Project/nova.project.json)，取得含 `session.json` 和 `client/` 的开发目录与读包目录。提供同一 SDK 中的两档表现库及独立核过摘要的 Windows x64 `NovaEffects.dll`。从仓库根执行，输出目录须为全新仓外路径。环境变量分别指定 .NET 10、两个会话根、包含 `preview-Starfall` 和 `pack-Starfall` 的库目录、特效库及其 SHA-256。

~~~powershell
$out = Join-Path $env:TEMP ("Starfall " + [guid]::NewGuid().ToString("N"))
python -I -B -S -X utf8 tests/play/flow/fall/run.py --dotnet $env:DOTNET10 --preview $env:FALL_PREVIEW --pack $env:FALL_PACK --presentation $env:FALL_LIBS --effects $env:FALL_EFFECTS --effects-pin $env:FALL_EFFECTS_PIN --out $out
~~~

每档分别保存构建参数、依赖、输入、日志与真实本地模拟账本。两档的 `checks.json` 含逐航线命令摘要，应逐字节相同。开发档的 `observations.jsonl` 保留边界航线及失败恢复的逐帧观察和原始绘制行。运行结果在 `result.json` 中。

交付者另行记录 `result.json` 的 SHA-256。接收者从交接记录取摘要，运行[离线复核](verify.py)。默认核对两档的操作表、业务模块、514 份账本与开发档七条航线的原始命令。加 `--live` 同时核对当前工作区的构建与测试源码。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/fall/verify.py $out --pin $env:FALL_RESULT_PIN --live
~~~

## 怎样判读

- [预先冻结的 PLCASE-02](../oracle/README.md) 给出全部 256 种稳定选道和一次交会中途换道。全部在第一波后暂停一秒，恢复后仍按原时钟推进。独立统计稳定路线的 37 次胜利、56 次存活未达标和 163 次提前耗尽生命。另核对中点穿过的路线。
- 每局从独立空档进入，检查胜局领取前余额为零、点击后只新增一枚，12 颗反馈和面板奖励星分开验证。五颗或提前死亡不能发奖，再次点击不产生新星光。重试检查新身份，指定路线另走一次机库往返。
- [跨帧与生命周期反例](Lifecycle.cs) 在 CPU 宿主内替换场景提供者。确认构造延迟到安全点，激活异常确实发生在提交之后，显式回机库可以恢复。关闭后的迟到完成与失焦后松开不能触发新动作。正式入口不提供故障指令。
- 仅在开发档的隔离副本移除模板、写入非法速度、拒绝图片发布，检查机库和上一次绘制保留。把放置 18 移至首行并单独设为 80，按 16、17、18 比较半秒位移 20、20、40。重载前的按压不能起飞。改值后的战斗仍用 20 个模拟步换道，超长单帧最多接收 150 毫秒。
- 机库铭牌显示放置号末两位。三个末尾为 88 的编号会点亮全部笔画，最初用 88、188、288 触发了 129 条绘制命令的溢出。删去一段底边装饰后，上限为 12 条背景、三组各 38 条机位和两条起飞键，共 128 条。回归将第三个编号换为 `18446744073709551588`，复核可起飞、帧预算和完整十进制来源。绘制槽位和行号都不能替代来源身份。
