# PLTYPE-03 发行读取器裁剪与 PLEDIT-04 混源校验

[回归入口](run.py)用 [RFLOAD 双卡夹具](../../../refactor/data/card_fixture.py)生成六套发行包。[无窗探针](Probe.cs)在首次读取前关闭 System.Text.Json 的默认反射，按启动和完整两个阶段分别核对 [PackReader](../../../../engine/asset/preview/PackReader.cs) 生成的工程清单和身份记录。预期字节独立列出字段和顺序，覆盖单组、两组、重定向链、无键分配和大整数形式的本地 ID。

在 Windows x64 仓库根用 Python 3.11+、.NET SDK 10.0.405、Microsoft.NETCore.App 10.0.16 和同版 ILLink 离线包复跑。使用 [RFTYPE-03](../../../refactor/types/selection.md) 的完整声明，保留同目录的 `Nova.Types.g.cs`。下例中的工具和输入路径可换成自己的同版目录，输出目录须为新的仓外路径。

~~~powershell
$out = Join-Path ([IO.Path]::GetTempPath()) ('PLTYPE-PackTrim-' + [guid]::NewGuid().ToString('N'))
python -I -B -S -X utf8 tests/play/types/trim_writer/run.py --dotnet C:/NovaRFFlowRun/private/dotnet.exe --types E:/NovaRefSelection/run2/full/types.json --linker E:/NovaLanguageKit30/feed/Microsoft.NET.ILLink.Tasks.10.0.16.nupkg --out $out
~~~

在 `summary.json` 中核对输入摘要与两份程序集，`build.log` 和 `link.log` 记录编译及裁剪诊断。普通版和裁剪版各完成 24 次原始字节对照。保持业务 JSON 相同，只改身份重定向、PNG 或按需组根顺序，图交叉检查应双向报 `pack_graph_mismatch`，共 10 次。按需组重排尚未影响启动阶段，两个相同启动图可以互用。失败后原包须仍可核验。

本项将探针和发行读取器一起编入 `Reader.dll`，ILLink 仅以入口方法为根裁剪该程序集，警告视为错误。共享 .NET 运行时保留。两款工程的分程序集交付与实测见[专用和通用读取器对照](../measurement/run.py)。
