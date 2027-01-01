# PLLOOP 与 PLVIEW 托管安装复验

在 Windows x64 仓库根执行，使用 Python 3.11+、.NET SDK 10.0.405 和 .NET 10.0.16。独立复验时把输入改为已核对的本机路径，输出使用仓外未创建的新目录。命令在输出同卷的临时目录编译，隔离 NuGet 缓存和编译器，全部通过才公布结果。

## 从两个已签发的 SDK 构建

~~~powershell
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$desktop = 'E:/NovaPlaySdk1dc/验收 01/NovaSDK'
$desktopPin = '7e0dc8d9edd668ffe87c2da726cee5b5b077640faa290cfc813f750155cb9f83'
$project = 'E:/NovaS2-1dc/ProjectSDK3'
$projectPin = '663b784ec0b804e3fb521d6bb237da14c4b8b05d2ac5f6ba0d2b3fa799d7c095'
$inputs = @('--sdk', $desktop, '--sdk-pin', $desktopPin, '--project-sdk', $project, '--project-pin', $projectPin, '--dotnet', $net)
python -I -B -S -X utf8 tests/play/loop/install/verify.py @inputs --out 'E:/NovaS3-Recheck/两款工程'
~~~

仅制作公共包时执行 `python -I -B -S -X utf8 sdk/packaging/runtime/install.py @inputs --out E:/NovaS3-Recheck/RuntimeSDK`。双工程的选择、预期字段和测试程序均留在本测试目录。随包用法见[托管运行库手册](../../../../sdk/packaging/runtime/GUIDE.md)。

## 从旧版迁移

安装器复核 Windows SDK、语言源与项目 SDK 基线。S2 的 `project-sdk.json` 仍可作为基线。项目文件只允许场景程序集 `Nova.Scene.dll` 和预览读取记录的实现 `share/NovaAssets/SourceStore.cs` 改版。这两个文件必须都存在，允许只变一项、同时升级或与基线完全相同。包括 `PreviewLoader.cs` 在内的其他文件均逐件比对。运行 `python -I -B -S -X utf8 -m unittest discover -s tests/play/loop/install -p 'test_*.py' -v` 检查这条边界。

旧安装及其会话可按原摘要继续使用。升级时使用新的输出目录，并用新安装的 `Authoring/nova.py open` 打开原工作工程的 `project/`，保留已经编辑的资产和 C#。再从新工作副本执行 `export`，对每份会话执行 `runtime.py presentation` 和 `check`。即使某个 DLL 的字节相同，新会话仍绑定新安装。不要混用旧回执或把单个 DLL 复制回旧安装。

## 复核冻结样本

~~~powershell
$kit = 'E:/NovaS3-typefactory-check/candidate3'
$pin = '1b56593744b2e8614df142df46db39344d2356c8002552a0dc9ebc96d70f2f42'
python -I -B -S -X utf8 tests/play/loop/install/verify.py --candidate $kit --runtime-pin $pin --dotnet $net --out 'E:/NovaS3-Recheck/独立复验'
~~~

此模式先核验给定的运行库摘要，再从受信的样本目录读取四组会话和表现库回执。它会执行样本中的游戏代码。运行库摘要仅覆盖公共包，交接时另行核对各组的 `session.json` 和 `presentation.json` 摘要。两种模式都输出 `evidence.json` 及其 SHA-256。

本次修复版的 `evidence.json` 摘要为 `98794f6ab0f17a9073cd0e92fba58471c7573890eb26ee549e94bc3ac141d985`。使用 `NovaManaged-S3-candidate3.zip` 复验时，先核对 ZIP 的 SHA-256 为 `75d154778c171d7c36aa259245136c568a015349cf5832a5ff0c3bdbd7083cd6`，再解压到新目录并将 `$kit` 指向解压出的 `candidate3/`。四个会话回执中的原机路径仅记录构建位置，消费程序按解压目录查找文件。

旧版耐久对照保留在 `E:/NovaS3-typefactory/candidate2`，摘要为 `5ad950ba3d03babfce2c8819ff511aacfbd8ef32e761b7bb18e6d6e41c95d8bd`。复跑对照时同时替换目录和摘要，并使用另一处空输出。两版都以 S2 ProjectSDK3 为基线。

| 目录 | 独立消费方式 |
| --- | --- |
| `RuntimeSDK/` | 公共包，含可整体迁移的 `Authoring/` 和可选源码包。项目场景程序集在 `Authoring/ProjectSDK/` |
| `preview-Starfall/` 与 `preview-Starport/` | `client/`、创作副本 `project/` 和 `session.json`。用 `Authoring/nova.py read` 或直接启动托管场景客户端 |
| `pack-Starfall/` 与 `pack-Starport/` | `client/`、`delivery/` 和 `session.json`。发行检查使用对应的 contentRevision 与 buildId，支持脱离源码的读包 |
| `presentation/<档位>-<工程>/` | `Nova.Ui.dll`、`Nova.Effects.dll`、`Nova.Composition.dll` 和配套清单。应用同时引用同一会话六份类型库与 `SceneClient.dll`，可直接调用其中公开的 `ProjectScene.Prepare` |

## 判据

- 四组都经过实际场景客户端。星潮 16、17 两处的速度为 40，半秒位移为 20。星港两处宽度为 378，状态分别为 0、2。
- [独立消费程序](Probe.cs)只引用公布的二进制，验证表现程序集中的目录、档位和资源读取器摘要。它装入主场景，投递附加装入并等到帧末，再检查对象归属、复用缓冲与卸载。列表定位、发射器声明及空画序组合均调用公开托管接口。
- 逐一拒绝 12 组错误配对，另验两处 DLL 篡改、四项缺件、额外文件和错误安装摘要。只动临时副本，恢复后重验。首次失败即退出，保留已有工程和旧安装。

本测试仅核验托管安装与无窗口消费。原生 UI 命中、粒子模拟、字形光栅化、窗口和 GPU 绘制由对应专项另验。
