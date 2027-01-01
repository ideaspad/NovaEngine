# 《星港》中文地面按钮的绘制和操作回放

用 [PLEDIT-02、04](../../../../specs/012-game/contracts/edit.md) 的编辑事务和[五档视口](../../../../specs/012-game/contracts/view.md)验证一次改值是否同时影响绘制和命中。仅测试 Windows 上的托管 CPU 命令和输入。提交、展示失败由测试宿主注入回执，实际窗口、GPU 像素、设备和真人操作另验。

## 运行

在项目根使用 Python 3.11+、.NET SDK 10.0.405。按[项目类型 SDK 指南](../../types/sdk/README.md)准备同一份完整的项目 SDK 和独立核对的安装摘要。选择仓外、支持 NTFS USN 和事务写入的输出卷。以下示例使用该卷上的新目录，项目模板、原作和 SDK 保持原样。

~~~powershell
$sdk = (Resolve-Path -LiteralPath '../项目 SDK').Path
$pin = (Read-Host 'project-sdk.json SHA-256').Trim().ToLowerInvariant()
$net = (Get-Command dotnet.exe).Source
$tool = Join-Path $sdk 'tools/binding_generator/project_types.py'
$work = Join-Path ([IO.Path]::GetTempPath()) ('PortPlay-' + [guid]::NewGuid().ToString('N'))
foreach ($profile in 'preview', 'pack') {
    python -I -B -S -X utf8 $tool --project games/authoring/Starport --sdk $sdk --sdk-pin $pin --dotnet $net --profile $profile --out "$work/$profile"
    if ($LASTEXITCODE) { throw "无法构建 $profile" }
}
python -I -B -S -X utf8 tests/play/edit/portplay/run.py --dotnet $net --preview "$work/preview" --pack "$work/pack" --out "$work/replay"
if ($LASTEXITCODE) { throw '检查 replay 目录中的日志和录制' }
python -I -B -S -X utf8 tests/play/edit/portplay/challenge.py "$work/replay"
~~~

已有同源两套生成结果时可直接从 [run.py](run.py) 开始。每次更换回放目录。该脚本只运行可信本地构建，先核对两档的读库、SDK 摘要、声明和[创作工程](../../../../games/authoring/Starport/nova.project.json)的全部输入。确认两份试制游戏源一致之后，再开始编辑。普通值变动和结构拆分阶段都不调用构建器。直读通过后才独立制作五份内容包。移开源快照，在 `detached/` 只放托管测试宿主、依赖库和各自的 `delivery/` 内容。包内文件名按 GUID 生成，复核端按版本和摘要从 `sources.json` 还原来源，与编辑读集逐项比对。

交付包的 `buildId` 取自 `Game.Factory.dll` 的 SHA-256。每次读包前由宿主核对实际工厂文件，读包器再核对内容版本与目录。回放另外传入一次错误的 `build.json` 摘要，要求宿主在第一帧前拒绝，并在 `wrong-build-id.json` 留下 `factory_build_mismatch`。生成结果的回执摘要独立保存在 `result.json` 的 `builds` 项中。

## 复验已安装的创作工具

沿用上面的项目 SDK、摘要和本地生成结果。[创作工具包](../../../../sdk/packaging/authoring/GUIDE.md)提供场景加载器和编辑命令。下列命令直接链接安装目录中的 `ProjectScene.cs`，核对它与仓内模板的字节摘要。只在新建的测试副本上预演并批准固定请求。

~~~powershell
$kit = Join-Path $work 'NovaAuthoring'
$raw = python -I -B -S -X utf8 sdk/packaging/authoring/package.py --sdk $sdk --sdk-pin $pin --out $kit
if ($LASTEXITCODE) { throw $raw }
$kitPin = ($raw | ConvertFrom-Json).installPin
python -I -B -S -X utf8 tests/play/edit/portplay/run.py --dotnet $net --preview "$work/preview" --pack "$work/pack" --scene-client "$kit/SceneClient/ProjectScene.cs" --out "$work/kit-replay"
if ($LASTEXITCODE) { throw '复验安装版场景加载器失败' }
python -I -B -S -X utf8 tests/play/edit/portplay/challenge.py "$work/kit-replay"
if ($LASTEXITCODE) { throw '反例未被正确识别' }
python -I -B -S -X utf8 tests/play/edit/portplay/installed.py --recording "$work/kit-replay" --editor "$kit/nova.py" --install-pin $kitPin --dotnet $net --out "$work/kit-editor"
~~~

[安装版回放](installed.py)复用本次生成的可信宿主。用命令返回的撤销请求恢复调宽前的状态，并与基准回放里“恢复继承”的结果逐字节比对。五份源快照、所有按钮来源、点击和绘制均须一致。单独验证[编辑工具](../installation/README.md)时，最后一条命令也可用该包的 `nova_edit.py` 和对应的 `edit-sdk.json` 摘要。安装摘要与项目 SDK、构建回执的摘要分别核对。

## 审查边界

- [原作](../../../../games/Starport/Scripts/Game.cs)仍用左键宽度。脚本只在仓外副本增加 partial、把右键布局接到组件，并在绘制前按新状态重算。三处锚点必须各匹配一次。保留原有输入处理、切语言、升降、喷焰、贴图和绘制顺序。
- [组件映射](Buttons.cs)从 [ProjectScene.Load](../../../../sdk/packaging/authoring/SceneClient/ProjectScene.cs) 取得工厂实际创建的 [LaunchButton](../../../../games/authoring/Starport/Types/LaunchButton.cs)。回放工程直接引用这份场景加载器，按状态选取通用、中文地面或独立按钮，同一状态出现两次即失败。每次打开都完整验证新 World，再保存不可变值。旧布局只在收到接受回执后替换。
- [测试宿主](Playback.cs)只为内部 GameFrame 构造器使用 UnsafeAccessor，输入来自 [独立操作表](cases.py)。绘制来自 GameFrame.Draw，点击来自 UiContext 的边沿回执。检查每帧标签、飞船高度、粒子、按钮中心和边界。失焦通过宿主丢失指针捕获模拟，换绑时指针仍在，重开使用新的 Port。
- 共享状态拒绝局部写入，再用[状态编辑器](../port/operate.py)拆分、调宽、恢复继承。1080 × 1800 的横向范围从 `[621, 999)` 变为 `[600, 1020)`，撤销后恢复原范围。新增区域点 (1010, 1530) 只在加宽后的中文地面触发一次。另把目标移到首位并改宽至 400，验证 1009 命中和 1010 拒绝。
- `result.json` 总结两档回放，`events.json` 保留输入，`preview.json` 与 `pack.json` 保留原始命令。预览版本按编辑读集独立复算，包版本来自封包回执。失败保留各步输出和 `.stderr`。[反例](challenge.py)只修改内存中的录制副本，要求错误来源、提前点击、迟到释放、错位绘制和失败后生效等情况逐一被检出。
