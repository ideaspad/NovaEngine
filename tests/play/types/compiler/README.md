# PLTYPE-02、03 · 从声明构建场景读取库

[安装契约](../../../../specs/012-game/contracts/install.md) · [构建命令](../../../../tools/binding_generator/project_types.py) · [SDK 安装和内容交付](../../../../tools/binding_generator/project_sdk.py) · [隔离回归](run.py)

## 用已安装的工具重建一款工程

准备 Python 3.11+、.NET SDK 10.0.405、带工具的项目类型 SDK 和安装方交付的 `project-sdk.json` SHA-256。下面的 PowerShell 在仓库根运行。`$sdk`、`$sdkPin` 和 `$dotnet` 分别指向安装根、该安装的外部摘要和 dotnet 可执行文件。`$out` 是仓库、工程和 SDK 之外尚不存在的新目录。输入可选[星潮](../../../../games/authoring/Starfall/nova.project.json)或[星港](../../../../games/authoring/Starport/nova.project.json)所在目录。

~~~powershell
$tool = Join-Path $sdk 'tools/binding_generator/project_types.py'
$project = 'games/authoring/Starfall'
$result = python -I -B -S -X utf8 $tool --project $project --sdk $sdk --sdk-pin $sdkPin --dotnet $dotnet --profile preview --out $out | ConvertFrom-Json
if ($LASTEXITCODE -ne 0) { throw $result.error.reason }
python -I -B -S -X utf8 $tool --verify $out --pin $result.pin
~~~

命令从 `Types/**/*.cs` 读公开声明，以同一组文件建立类型表、默认值和组件工厂。提取与类型程序集编译都只使用源中显式定义的条件符号。默认两步用同一 .NET 10 SDK。指定 `--extractor` 可单独选用 .NET 11 提取。构建期间不加载项目程序集、不运行游戏或项目的 MSBuild 文件。

- `project/` 保留源工程的相对布局，补上 `types.json` 及 `nova.project.json` 中的 `declarations`。用此副本继续改代码时，保留两者。构建会核对上次声明摘要和字段历史，阻止编号重分配。改已有 JSON 值时，在另一个工作副本上走直接读取和预览重载。
- `generated/` 保存声明表、绑定和 `ProjectFactory.g.cs`。`bin/` 只放两份基础库、`Game.Types.dll`、`Game.Factory.dll`、`Nova.Assets.dll` 与 `Nova.SceneAssets.dll`。根目录的 `types.json` 和工程中的类型表逐字节相同。
- `build.json` 记录两步 SDK 版本、安装摘要、源及制品清单。成功返回退出码 0 和 JSON，`digest` 指向声明表，`pin` 指向回执。保留构建时得到的 `pin` 供下次校验。仅检查目录内部一致性时可省略 `--pin`。失败返回退出码 2 和 `error.code`、`error.reason`，修复后可在新目录重建，旧目录保持可用。
- 改用 `--profile pack` 和另一个新目录生成发行读取库。此目录仍含开发输入。向内容消费者交付时，使用已安装的 `project_sdk.py --delivery`、构建摘要和 SDK 摘要封装内容。玩家打包与实机验收另计。

## 重放失败和恢复

~~~powershell
python -I -B -S -X utf8 -W error -m unittest discover -s tests/play/types/compiler -p test_project_types.py -v
python -I -B -S -X utf8 -W error tests/play/types/compiler/run.py --sdk $sdk --sdk-pin $sdkPin --dotnet $dotnet --out $testOut
~~~

`$testOut` 另选仓外新目录。可在第二行附加 `--extractor $dotnet11` 比较两种提取器。真实编译用例包含嵌套同名源、中文与特殊字符路径、父目录 MSBuild 注入、项目初始化器、条件编译、编译途中改源、历史字段重编号及摘要失配。恢复后逐文件比对。预览和发行两档的六个程序集只能有两个读取库不同。命令、诊断和结果保留在 `commands.jsonl` 及 `result.json`。
