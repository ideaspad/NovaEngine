# RFOBS-01 普通游戏的托管开发会话

对应 [TEST-011-10](../../../specs/011-refactor/spec.md) 的无图形业务路径和[普通工程验收](../../../specs/011-refactor/contracts/agent.md)。从 [Circuit](../../../samples/library/Circuit/Game.cs) 的首关读取同一个 `Board` 的状态。向右两步后，两个版本的箱位均为 (5,3)，仅移动插座版匹配并胜利。撤销一次后两版都回到一步且未胜。

## 复跑

在项目根用 Python 3.11+ 和 .NET 10。`$sdk` 指向 RFBASE-01 冻结的 `windows/sdk`，`$pin` 是同级 `windows/sdk.json` 已独立记录的 SHA-256。`$dotnet` 是对应的 `dotnet.exe`。给 `$runs`、`$cli` 和 `$catalog` 选择三个未创建的仓外目录。

```powershell
python -B -X utf8 tests/refactor/session/run.py --sdk $sdk --sdk-pin $pin --dotnet $dotnet --out $runs
python -B -X utf8 tests/refactor/session/test_observe.py --runs $runs --dotnet $dotnet --out $cli
python -B -X utf8 tools/qa_cli/nova_observe.py --host "$runs/original/app/SessionGame.dll" --dotnet $dotnet --out $catalog
```

第一条命令先验证两个适配文件拒绝 `NOVA_SHIPPING` 和 `NOVA_DEV_SESSION` 混用，再建立四个独立开发副本。`report.json` 记录输入、制品、版本与用时，`commands.jsonl` 保存命令，`receipts/` 保存逐次交互。第二条命令用独立 CLI 再验一次。第三条只发现能力，默认只读。执行控制命令时，另选新输出目录，加 `--allow-control --requests <输入文件>`。每次启动 CLI 都有新会话，需要连续操作时写在同一个 UTF-8 文件中，每行一个 JSON 对象。

```jsonl
{"op":"reset","start":"level1"}
{"op":"step","input":"Right","elapsedNs":16666667}
{"op":"step","input":"Right","elapsedNs":16666667}
{"op":"query"}
{"op":"step","input":"Z","elapsedNs":16666667}
{"op":"query"}
```

| 开发副本 | 预期观察 |
| --- | --- |
| `original` | 原版两步后 `matched=0`、`won=false` |
| `moved` | 仅在 `Puzzle.cs` 应用[冻结的单处修改](../fixtures/circuit-b.json)，两步后 `matched=1`、`won=true` |
| `missing` | 项目未注册业务状态查询。`fields` 为空，动作仍能执行。`state=null`，`business=unknown` |
| `observation` | 移动到第一步时观测回调抛错一次。原命令 `execution=applied`、`observation=failed`。重发原命令返回原回执，另发查询取回第一步的状态 |

## 接入与边界

[项目入口](CircuitSession.cs) 指定名称、起点、按键映射、工厂和可选读回字段。复制时只给原 `Board` 声明添加 `partial`，游戏自己选择公开哪些值。原项目和安装版 SDK 保持原样。项目运行目录只需要构建输出和匹配的 .NET 运行时。独立判据留在外部验证进程中。

[托管适配](../../../engine/bridges/dev_session/ManagedFrame.cs) 与同版 SDK 源一起编译。一次 `step` 把一对按下和释放交给一次真实的 `Game2D.Update`。`elapsedNs` 可取 0 至 1,000,000,000。应用自行决定如何更新，查询不会推进。`reset` 重新创建整个游戏对象，递增代次，帧号与累计时间归零。

[会话入口](../../../engine/bridges/dev_session/ManagedSession.cs) 仅在显式传入 `--dev-session` 且重定向标准输入输出时启用。CLI 使用子进程管道，额外的 `--allow-control` 才允许写入。首行 `{"op":"hello","protocol":1}` 取得项目、权限、可用操作、实际 DLL 摘要和会话标识。后续请求由 CLI 补齐 `session`、`buildId`、`generation` 和递增的 `seq`。每行最多 4096 字节，换行后处理。相同会话最近 32 个已受理序号可查原结果，复用序号改参数时拒绝，过期后禁止重做。EOF 丢弃未结束的行并退出。

这里的帧号和代次只标识开发进程里的托管状态。该模式只适用于能脱离原生会话服务运行的游戏，不提供原生回调、设备输入、真实命中或显示结果。`hit` 和 `presented` 始终为 `unknown`。真实窗口追踪由 RFOBS-02 验收，断线恢复由 RFOBS-03 验收。混档编译检查只覆盖两个新增适配文件，发行包仍须单独审查。
