# PLEDIT-01 / 02　星潮机库

[机库的验收约定](../../../../specs/012-game/contracts/edit.md)从[星潮结构化工程](../../../../games/authoring/Starfall/)中的两个放置开始。测试在仓外副本写源，使用[生成的工厂](../../../../tools/binding_generator/project_types.py)和[项目场景加载器](../../../../sdk/packaging/authoring/SceneClient/ProjectScene.cs)创建真实 C# 组件。每次成功装入后调用一次 `World.Advance(0.5f)` 和 `EndFrame()`，读取实际位置与起点之差。逻辑帧仅用于识别这次观察。画面呈现、视口点选和 Flight 战斗回归须另验。

## 复跑

从仓库根执行。选用支持 TxF 和 USN 的 Windows NTFS 卷，使用 Python 3.11 以上版本和 .NET 10 SDK。把 `$work` 设成仓外未使用的绝对路径，`$sdk` 指向项目 SDK 安装目录，`$dotnet` 指向对应的 dotnet.exe。仅使用可信工程及编译产物。测试脚本对自己的副本自动批准预期写集。

```powershell
$project = 'games/authoring/Starfall'
$tool = 'tools/binding_generator/project_types.py'
$runner = 'tests/play/edit/hangar/run.py'
$flags = @('-I', '-B', '-S', '-X', 'utf8')
$build = @{}
foreach ($profile in 'preview', 'pack') {
    $build[$profile] = python @flags $tool --project $project --profile $profile --sdk $sdk --dotnet $dotnet --out "$work/$profile" | ConvertFrom-Json
    if ($LASTEXITCODE -ne 0) { throw "Failed $profile" }
}
python @flags $runner --dotnet $dotnet --preview "$work/preview" --preview-pin $build.preview.pin --pack "$work/pack" --pack-pin $build.pack.pin --out "$work/result"
python @flags tests/play/edit/hangar/test_hangar.py -v
```

已有两份构建时可直接指定 `--preview` 和 `--pack`。两个可选的 `--preview-pin` 和 `--pack-pin` 分别核对各自的 `build.json`。未传时锁定测试启动时读到的摘要。测试开始和结束均复核产物、SDK 标识、项目声明及原始输入。项目代码和观察器各编译一次，普通资产改动直接由预览重读。全部源编辑结束后，再为每个观察点生成交付包。发布进程仅接收隔离目录中的 `catalog.json`、`startup.pack` 及对应摘要。

## 核对结果

| 观察点 | 按原放置号识别的目标 | 按当时场景顺序的半秒位移 |
| --- | --- | --- |
| 新增第三架 | 16、17、18 继承模板 40 | 20、20、20 |
| 只给 18 写覆盖 | 80 | 20、20、40 |
| 输入 −1 | 拒绝，保留 80 及旧场景实例 | 20、20、40 |
| 修复、重排 | 60，18 移到首位 | 先 20、20、30，再 30、20、20 |
| 恢复继承 | 18 仍在首位，删除该项覆盖 | 20、20、20 |
| 改模板、删字段 | 三架先继承 60，再使用声明默认 15 | 先 30、30、30，再 7.5、7.5、7.5 |
| 先重排再调速，删除后恢复 | 18 退役，19 保留首位及速度 80 | 40、20、20 |

- 双局各持一份 World。按根 GUID 和完整放置链统计运行实例，键同时包含进程、会话、世界、场景代次、装入实例、逻辑帧、工程版本、对象与组件。仅授权单局时拒写共享源。测试还读取参数覆盖 40 和 76，核对同值遮盖与异值遮盖都阻止写回。授权改源后，只显式重开第一局，第二局仍保留旧值，直到单独重开。
- 新增、退役和重放置均同时验证场景与身份账。第一项事务移动完成后注入 I/O 错误，核对磁盘及版本完整回滚。另见[进程中断测试](../transaction/test_transaction.py)及[悬空覆盖引用测试](../structure/run.py)。
- 撤销调速使用排序前独立副本。改模板、移动依赖及同字节重写会使旧撤销提案失效。重新查询并核准后，恢复速度且不丢并发修改。
- `result.json` 提供分阶段顺序、速度、位移、版本及拒绝原因。`inputs.json` 记录调用和构建标识。`trace.jsonl` 保留来源、静态引用、授权摘要、事务回执和运行观察。完整 C# 消息位于 `preview/`、`branches-probe/`、`pack/` 的请求与响应日志。失败时保留现场，复跑另选新目录。

[反例单测](test_hangar.py)独立检查顺序、物体身份、速度与位移、共享实例范围和同值遮盖。对照[既有点选工具](../../../../tools/qa_cli/inspect_impact.py)核对来源计数，单测不签发屏幕回执。
