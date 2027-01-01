# Windows 本机开发档和玩家档的独立核对

[接入与迁移](../../../../specs/012-game/contracts/application.md) · [桌面前置](../../../../specs/012-game/work.md) · [入口](audit.py) · [PE 检查器](Inspector.cs)

PLRACE 与 PLROUND-01 逐个核对两项材料。一项是已安装的原始 A，另一项是同一目录启动的实机游戏进程留下的记录。核对程序只读安装物和采集原件，在仓外离线编译一个读取 PE 元数据的小程序。它不打开游戏，不接管窗口，不请求签发密钥。

## 怎样复验

在仓库根目录使用 Python 3.11+ 和 Windows x64 .NET SDK 10.0.405。用实际的独立签收摘要、已安装目录及输出目录替换参数。每份 `build.json` 旁应保留该次构建的 `work/host.inputs.json`、`work/module.inputs.json` 和 `work/game/`。这些材料供核对编译集，游戏不从其中装载代码。把 `$installed` 指向当时实际运行的展开目录，保留原文件名及每份 `capture.json` 旁的 `health.json`。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/isolation/test_audit.py
python -I -B -S -X utf8 tests/play/flow/isolation/audit.py --dotnet $dotnet --out $freshOutput --case $buildJson $buildPin $installed --live $captureJson $capturePin
~~~

每个 `--case` 传入一套应用。省略 `--live` 只验证静态材料。按星潮开发、星潮玩家、星港开发、星港玩家的顺序各传一次 `--case` 和对应的 `--live`，加 `--require-four` 后缺少任一套都会失败。同一游戏的两档应同源，两作的四档应同 SDK。四套都复核后 `report.json` 才会写入 `fourLive=true`。单项的 JSON 可复查首次业务帧回执摘要、观察到的本地库、系统和驱动组件，以及逐件 PE 信息。

## 玩家档纯库回归

默认保留历史回放口径。`report.json` 的 `playerLibrary.findings` 逐项列出玩家档的控制入口，单档报告保留 CLR 入口标记、对应方法和类型。`--require-player-library` 至少需要一套玩家档。除宿主 `Nova.Desktop` 外，玩家应用的自有托管程序集必须没有 CLR 入口。即使入口清零，保留 `Nova.Authoring.Program` 等开发控制类型也会失败。开发档可保留命令行工具。

~~~powershell
python -I -B -S -X utf8 tests/play/flow/isolation/audit.py --dotnet $dotnet --out $freshOutput --case $buildJson $buildPin $installed --candidate $candidateDir $manifestPin --require-player-library
~~~

只查 A 时省略 `--candidate`。同时查签名 B 时，按每个 `--case` 的顺序各传一次 B 候选目录和独立签收的 B `manifest.json` SHA-256。[更新工具](../../../../tools/cli/verify/round/update.py)核对签名、模块摘要和同一 A 基线。检查器只在内存中换入 B 业务程序集的 PE 信息。开发档 B 的符号可在 A 声明的业务源码目录中新增 C# 文件。B 的静态检查不证明已经装载或执行 B。

两作 A01 与 B02 四档静态对照省略 `--live` 和 `--require-four`。旧玩家档的 `SceneClient.dll` 均带有 CLR 标记 `0x06000073`，指向 `Nova.Authoring.Program::Main`。默认回放列出两项，严格模式写入失败报告并返回 2。保留原件和失败目录，用新输出目录回放原材料即可复核。换用经独立核对的新玩家整包时，`SceneClient` 应保留运行所需的 `ProjectScene`，入口标记应为零且不含 `Program`。禁止把旧 B 当作新基线的候选。该项是 PLROUND-03 的前置静态检查，不能代替正式验收。

## 正常与反例

- [静态](audit.py)核对应用标识、模块和固定宿主绑定、宿主公钥验签、受签的基线、构建及安装文件集。按 [S1 离线子集](../../first/offline.py)复算 10.0.16 的运行时清单，逐件与冻结的 183 份文件核对，检查 apphost 相对搜索和禁用滚动升级。原版微软 apphost 保留供应方 CodeView 路径。只承认原厂模板中已有的字节，项目本地路径仍应失败。
- 从程序集读取引用、项目类型摘要、两档的定义和方法、托管调用的原生函数及其实际导出。开发档嵌入的 PDB 文档应采用 `/_/` 映射，且与编译源清单一致。玩家档检查开发会话依赖、源图入口和符号。按 [PLTYPE-03](../../types/measurement/run.py) 分辨仅保留解码函数的 `PreviewLoader`，类名本身不表示可以访问源工程。
- 星潮 Final02 开发档的宿主符号压缩流含有 `73 3a 5c 8e 06`，直接按文本扫描会误认盘符。只对开发档宿主和业务程序集按 PE 调试目录定位各自唯一的嵌入 PDB。压缩块和解压结果分别限 16 MiB。检查器逐段扫描块前、解压内容和块后，仍拒绝项目绝对路径和私钥标记。越界、截断、尾随数据或声明长度不符都应失败。
- 原生依赖按实际导入表及进程快照分列。本批要求 Windows x64、D3D12 驱动与 `MSVCP140.dll`、`VCRUNTIME140.dll`、`VCRUNTIME140_1.dll`。后面三项由本机 VC++ 运行库提供。应用自带 CoreCLR。框架还声明了可选的 `NovaUiBinding`、`NovaGlyphs` 及其他平台的 `nova_web_bridge`。这些声明并不保证对应的外部功能可用。需要启用这些能力时须重新确认目标与依赖。
- [开发视口](../driver/window.py)和[玩家窗口](../player/player_window.py)自行采集进程证据。检查 PID、时序、安装根、已加载组件路径与逐件摘要。业务以验证过的字节装载，单独用同一进程的首帧健康回执核对。玩家档还检查零参数启动和采样时的四类端点计数。未在采样时发现连接不能证明整个进程生命周期都没有网络行为。
- [负控](test_audit.py)覆盖同名改档、增加调试或签发文件、丢失依赖、混入预览导出、进程换号、改用外部 CoreCLR、端点计数非零和重复 JSON 字段。拒绝后保留首次输入，改回原件，从新目录复跑。独立静态和加载检查不能替代实玩、控制端连接拒绝、后制业务更新或异机复验。
