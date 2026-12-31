# 星辉商店的独立 C# 开发工程

[游戏团队入门](GUIDE.md) · [同一游戏的试玩包](../portable/README.md) · [实测记录](../../../../specs/011-refactor/evidence/TASK-011-14.md#让游戏团队只带-c-工程继续开发)

**交给游戏团队的是 StarlightCode.zip。** 解压到新目录。在 Counter.csproj 旁打开终端，Windows x64、.NET SDK 10 x64、D3D12、微软雅黑 UI 环境中执行 `dotnet run -c Release`。首次启动由本地 SDK 编译 C#。关闭游戏后按包内 README.md 改两行，再次运行就能试“先左后右”。只想调资产时，保持窗口打开，编辑 project/assets 的 JSON，用 F5 或 F6。等效的试玩界面见[逐帧对照](../reopen/README.md)。

**窗口暂时无法显示时**，请等窗口恢复后再操作。新版按 Esc 或关闭窗口可直接退出。遮挡期间的操作不会排队到之后的新局。详见[普通启动的实测和限制](../wake/README.md)。

## 交接边界

| 游戏团队拿到的文件 | 用途 |
| --- | --- |
| [Counter.csproj](../game/Counter.csproj) 与明确列出的 14 件 C# 文件 | 游戏控制、场景接入、输入、动作响应、绘制和开发回放。保留原始文件内容 |
| sdk/ 的 8 个托管 DLL 与 5 个原生 DLL | 供这个 Windows 开发样例使用。普通游戏团队不需要重新编译引擎。原生库按[显式清单](files/Directory.Build.targets.in)复制到输出 |
| project/ 的 11 件原始数据 | 类型声明、场景、模板、UI、特效、贴图和元数据。运行时直接读取 |
| README.md 与 5 件工程配置 | 离线还原、指定 SDK 主版本、设置引用和启动参数。保持配置与项目同版 |

发行工程、玩家热更新与开发样例分开验证。包内没有 Counter.dll、.NET 运行时或编译器。已有游戏的业务变动只需要重新编译该 C# 工程。改变公开类型、资源格式或运行时版本时需另行更新对应产物。当前样例只演示指定结构的双卡工程。

## 从已验安装制作

引擎团队在仓库根执行。用可信来源给的同一开发安装的 build.json 完整摘要，不自行从待验目录补签。该构建必须包含 F6；历史 F5 构建仍可使用[原试玩包](../portable/README.md)。以下均用新仓外目录，复跑须换路径。构建所在机器或搬迁副本要保留 build.json 和完整 play/。Python 脚本只用于制作和复验，游戏团队无需安装 Python。

```powershell
$kit = 'tests/refactor/consumer/sourcekit'
$build = 'C:/NovaFlowWake-d39060c2/rev03/b03'
$buildPin = 'e21732e8f1ed0466dfa93b54d51d507791fca832c437659864c7ee593e13c69a'
$dest = 'C:/NovaCodeExample/Sources'
python -B -X utf8 "$kit/export.py" --build $build --pin $buildPin --out $dest
python -B -X utf8 "$kit/test_export.py" --build $build --pin $buildPin --out C:/NovaCodeExample/checks
python -B -X utf8 tests/refactor/check.py --group code-guards --out C:/NovaCodeExample/local
```

导出后有未编译的 StarlightCode/、同名 ZIP 和 summary.json。ZIP 解压后带 StarlightCode 顶层。传递 ZIP 时同时给出来自独立清单的文件摘要。导出器按构建图核源码和安装件，核对配置、游戏项目和初始工程的完整清单，制作前后检查输入。相同输入在此环境导出相同字节，独立原生重建可能有不同时间戳和语言库构建身份。

## 实测游戏规则

先按[协作约定](../../../../docs/engineering/COLLABORATION.md)预约 Windows-CoreCLR、Windows-Host、Windows-D3D12 及同一 GPU。使用专有的 SDK 副本，目录中有可执行的 dotnet.exe。下面的 `$kitPin` 是本次已签收的 summary.json 摘要。若独立重建产生不同制品，由采集与复核方先另行确认完整输入及新摘要。记录目录和同级带 `-work` 后缀的工作目录都须为空闲的新路径。

```powershell
$kitPin = '89289eae992e26e3f2d7ddbdd766e9d1b1beddec07fd4e10706d75fce725f988'
python -B -X utf8 "$kit/replay.py" capture --kit $dest --pin $kitPin --dotnet $isolatedDotnet --out C:/NovaCodeExample/run
```

采集器从压缩包展开，只在新工作副本编译。四次 Release 构建、五次独立隐藏窗口启动，共 76 条定向输入与 58 帧读回，原始开发件不变。任一步失败都保留现场。各次启动分别有 inputs.json、process.json、应用和项目快照、实际画面和 play.json。

| 录制 | 操作 | 判定 |
| --- | --- | --- |
| play | 新工程原样编译，直接点右卡 | 禁用不发请求，普通失败不发奖，成功后有十二粒星光 |
| play-b | 只换 scene.json 的右侧 0.5 覆盖，直接启动已有程序 | 编译文件的内容和修改时间不变。右剑和宝石变淡，其他像素不变 |
| gated | 还原 JSON，应用[入门](GUIDE.md)中的两行修改，再编译 | 用户先按右卡时收到“请先领取左卡”，不发奖、不发射。普通失败的提示不变 |
| sequence | 同一修改，另一个独立副本仅在回放中追加左、右、重复右的定向输入和取帧 | 本局三次请求、两次成功，重复点击不会再尝试领取 |
| restored | 将 gated 工作副本的两处 C# 还原并重编 | 二进制和十份原始画面恢复。第一次按右卡就能领取 |

[练习生成器](lesson.py)只复制未编译的全新原工程，额外输入不会写入交付的代码包。采集时先核 ZIP 及其所有文件。单用练习生成器时由使用方先核对已解压的 SDK 来源。所有采集仅运行本项目已确认来源的样例。

## 离线复查

用[集成入口](../../../../specs/011-refactor/plan.md#独立-c-工程的业务复验)检查 `--replay code`。单独检查会重读编译输出、输入清单、[业务与计时](states.py)、[实际画面](pixels.py)及控制用例。与 kit 和 flow 同时给出时还要核验开发安装身份、13 个依赖、11 件资产和原开发版 20 份读回。单独的 `verify` 命令只读原录档，另写一份结果，不启动游戏。

```powershell
python -B -X utf8 "$kit/replay.py" verify --record C:/NovaCodeExample/run --pin $recordPin --out C:/NovaCodeExample/check
```

这里的“独立”指游戏只需包内依赖和 .NET SDK 即可编译启动。验证端仍需要与录制时相同的检查程序。隐藏窗口数据用于复核实际绘制和业务结果，不能衡量真人操作延迟。
