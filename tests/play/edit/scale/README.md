# PLEDIT-03 双工程增量对照

按[资产编辑契约](../../../../specs/012-game/contracts/edit.md)末尾的增量对照执行。需要 Python 3.11+、支持 net10.0 的 dotnet 和一份附带 Python 工具的项目类型开发 SDK。在仓库根设置好 PowerShell 变量 `$sdk`、`$dotnet`、`$out`，依次指向 SDK 目录、dotnet 可执行文件和仓外新目录。

```powershell
foreach ($game in 'Starfall', 'Starport') {
    python -I -B -S -X utf8 tools/binding_generator/project_types.py `
        --project "games/authoring/$game" --sdk "$sdk" --dotnet "$dotnet" `
        --profile preview --out "$out/$game"
    if ($LASTEXITCODE -ne 0) { throw "preview failed for $game" }
}
python -I -B -S -X utf8 tests/play/edit/scale/run.py `
    --starfall "$out/Starfall" --starport "$out/Starport" --sdk "$sdk" --dotnet "$dotnet" --out "$out/scale"
```

已有两份预览产物时可直接执行最后一条命令。`--sdk` 校验两份构建的 SDK 摘要并使用该安装里的 Python 读者，开发联调时最后一条命令省略 `--sdk` 可使用仓库中的 Python 读者。默认每款添加 0、100、1,000、4,000 个无关 Prefab。追加 `--counts 0 3` 可快速验证编排。输出目录必须尚不存在。测试保留输入副本、日志和已记录的原始样本。

## 如何判读

- 每个游戏在测量前单独构建一次控制台，引用对应的六个预览 DLL。每组规模只在独立目录复制项目、声明、身份账和源 JSON，先准备夹具，再启动一次 C# 工作进程。所有改值、失败、修复与全量对照都在同一进程中完成。Python 审计钩子检查测量期发起的子进程，预期每组只有这次启动。
- Python 使用 `SourceSession.refresh`，C# 使用 `PreviewLoader.PrepareIncremental` 和换入前的 `Verify`。每次都核对完整输入摘要、放置 16 的声明身份、模板链、字段来源、运行值。另通过真实生成工厂和 `ScenePreview` 挂载组件，检查半秒逻辑步内的星潮位移或星港宽度。星港 378 → 388 仅用于独立副本的模板改值测量。单一状态拆分、窗口、触控和打包验收由相应用例覆盖。
- 首次打开后，普通改值保持字节数和最后写入时间。删除索引重验同一份输入，接着测非法值与修复、移动模板、断引用与限定名修复、移动后的第二次普通改值。非空组另测未引用模板的等长同时间戳非法值和修复。每个变更都有全量对照。失败时旧图和旧实例继续运行，要求两端错误码、路径及字节偏移相同。
- `summary.json` 汇总各步骤、过程调用和版本。`trace.jsonl.gz` 每行保留两端真实读取与解码文件序列、耗时、错误、摘要和逻辑帧。`reads` 含复核和重试，`uniqueReads` 按文件去重，`parsed` 只计结构化资产定义解码尝试。`inventory` 另计目录与元数据检查，`bytes` 也包含随对象数增长的身份账。无关定义解码为零不能推出整个操作耗时恒定。
