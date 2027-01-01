# PLCASE-01 两款原工程的起点

[星潮记录](starfall.json)和[星港记录](starport.json)各自固定一份可离线复核的原作。[校验器](check.py)只读工程，使用 Python 3.11 以上标准库。在项目副本中加入脚本或产生 `bin/`、`obj/` 之前运行。正常退出 0，失败退出 2，标准输出是一条带首个分歧的 JSON。

## 从一个新目录复核一款

在仓库根用 PowerShell 执行。复验星港时把第一行改成 `$name = 'Starport'`，从新的临时目录重做。交给接收者的材料仅有一份原作、校验器和对应记录。

**从现行工程取原作。** [导出脚本](export_original.py)只排除工程根下独立维护的 `Application/`，不进入该目录。它必须是普通目录，链接和重解析点会报错。其他文件仍逐项核对原作记录。出现额外脚本、缺件、源内容变化或目标已存在时停止，修好后用新目录复验。导出后再单独运行原校验器。结果中的 `projectSha256` 仅对应原作。正式应用与随包业务 A 另按[玩法契约](../../../../specs/012-game/contracts/game.md)验收。

~~~powershell
$name = 'Starfall'
$run = Join-Path ([IO.Path]::GetTempPath()) ("原作 复核 " + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$checks = 'tests/play/acceptance/origins'
python -I -B -S -X utf8 "$checks/export_original.py" --game $name --project "games/$name" --out "$run/独立 工程"
if ($LASTEXITCODE) { throw "保留 $run 排查原件" }
Copy-Item -LiteralPath "$checks/check.py", "$checks/$($name.ToLowerInvariant()).json" -Destination $run
python -I -B -S -X utf8 "$run/check.py" --game $name --project "$run/独立 工程"
if ($LASTEXITCODE) { throw "保留 $run 排查首个差异" }
~~~

**复核已封存的原作源码包。** 将 `Starfall-Source.zip` 或 `Starport-Source.zip` 解压到新目录。跳过导出，直接将最后一条命令的 `--project` 指向解压后的 `Starfall` 或 `Starport`。原校验器仍会拒绝包含 `Application/` 的副本。核对[原版记录](../../../../specs/012-game/evidence/TASK-012-01.md)中的工程摘要，星潮应有 40 个文件，星港应有 36 个。

若有同版原作 Windows 包，在命令末尾一起传 `--package`、`--pin`、`--kit-pin`。三项分别取包根、构建方交来的 `receipt.json` SHA-256 和平台工具包的 `kit/kit.json` SHA-256。安装根的 `sdk.json` 与核心 SDK 的 `inputs.sdkSha256` 各有自己的摘要。另用正式入口完成整包校验，记录安装摘要、运行号、档位和[实际操作与画面](../../../../specs/012-game/contracts/first-run.md)。

这里把业务源的**实际字节**对到回执的 `inputs.project` 和 `inputs.sources`，复核方向标记、宿主、业务 DLL 和两套图。对照目录中的键、GUID、尺寸与切片，直接从 `startup.pack` 读回各槽的 RGBA8。由原图预先固定像素摘要，能定位同款内的主题互换。星潮只有第 6 槽天空不同，星港只有第 15 槽备用按钮不同。相同字节的文件仍逐路径核对，单靠字节无法辨认等值副本的来历。

## 版本与使用范围

- `31d5afe` 的 `samples/library/` 下分别有两款 C# 源和对应的 `StarfallArt/`、`StarportArt/`。从这次 Git 提交和迁入 `games/` 的 `1dcaa0d` 逐件比对。记录里的 `firstCommitBy` 指首次入库的提交者。历史依据按 `origin.recordsAtRevisionSha256` 中的路径在 `1dcaa0d` 读取。[工程迁移](../../../../specs/012-game/evidence/TASK-012-18.md)新增了清单和工程文件，业务代码改放在 `Scripts/`。
- 两作的 `README.md` 随后补入独立 Windows SDK 启动说明。`origin.readmeUpdate` 保留了 `PLCASE-01-03` 的旧说明、记录与工程摘要。测试回算旧记录，校验器只接受本次固定的说明。脚本、工程声明和两套主题沿用原判据。
- 固定文本和 JSON 记录时仅把 CRLF 换成 LF。源文件报告同时给出实际摘要和出现差异的文件。PNG 使用原字节。项目总摘要取所有相对路径到实际 SHA-256 的映射，路径以 `/` 分隔，键排序后用紧凑 UTF-8 JSON 编码再求 SHA-256。复验同一制品需保持检出设置一致。
- `1dcaa0d` 的 `games/README.md` 记录了两个项目的开发、构建和引擎回归用途。[工程归属](../../../../docs/architecture/target/project.md)和[资产交接](../../../../specs/012-game/data-model.md#projects)限定本次取用范围。[星潮制图源](../../../../games/Starfall/Assets/StarArt.cs)用 Arial 与 Consolas 预绘文字，副本不包含字体文件。[星港来源](../../../../reports/library-integration-r02.md)记录自有原包的 9 张图和 21 个字形切片，交互由 C# 重写。本轮从随仓原图开始，无需旧 APK，也未重新提取原包。
- `permission` 记录这些材料支持的项目内用途。缺字段、改用途或交换记录都会拒绝。外部再分发许可未核定。校验结果不授予新许可。

仓库根运行 `python -I -B -S -X utf8 -m unittest discover -s tests/play/acceptance/origins -p "test_*.py" -v`。测试直接检查原 PNG 的扫描行，另验改名星辉商店、借用另一款输入、换主题、缺许可依据、错参数和新目录恢复。请保留首次失败的输入及输出，恢复后换新目录再验。
