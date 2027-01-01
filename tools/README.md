# 游戏开发工具

开发者和 Agent 从同一份 [游戏工程](../games/README.md) 开始。使用独立 Windows SDK 时，从安装目录运行 [nova.py](cli/install/nova.py)，按[随包手册](../sdk/packaging/GUIDE.md)操作。仓库内分步检查时，在根目录用 Python 3.11+ 运行 [nova_game.py](project_builder/nova_game.py)。`--project` 指向含 `nova.project.json` 的目录，也可以是复制到仓外的整份工程。

## 先查输入，再准备构建

在 PowerShell 中只读检查《星潮》，再为《星港》准备 Android 开发档。请确保临时目录在仓库、游戏和 SDK 之外。

```powershell
python -B tools/project_builder/nova_game.py inspect --project games/Starfall
$work = Join-Path ([IO.Path]::GetTempPath()) ("NovaPort-" + [guid]::NewGuid().ToString('N'))
python -B tools/project_builder/nova_game.py prepare --project games/Starport --target android --profile development --out "$work"
```

两条命令各返回一份 JSON。先检查退出码和 `ok`，失败时按 `stage`、`error.code` 和 `error.reason` 定位。新增 C# 文件后，用 `inspect` 确认 `result.sources` 包含它。源码路径相对工程根。

`prepare` 默认使用 [sdk/csharp](../sdk/csharp/)，可用 `--language` 指定同版 SDK 的 `language/share/NovaLanguage` 目录。准备发行候选优先使用 `--kit <导出目录> --kit-pin <导出摘要>` 替代 `--language`。让 IDE、组装和打包使用同一工具包。随后把 `result.kitPin` 传回这个包的 `build --kit-pin`。成功后，`result.game` 和 `result.content` 相对新建的 `--out` 目录，分别给出组装源码和目标内容目录。`result.pins` 对应两套内容的摘要。后续请修改原工程，另选新目录重建。

## 下一步

| 任务 | 入口 |
| --- | --- |
| 编译、导出和验包 | [桌面 SDK 构建器](project_builder/build_desktop_sdk.py) 从源码构建 Windows 或 Web SDK。[平台工具](project_builder/nova_platform.py) 导出工具包，再由包内入口构建和验证玩家程序。参见[星潮 Windows 指南](../docs/engineering/LIB_GAMEPLAY.md)与[星港 Android 指南](../games/Starport/README.md) |
| 加工单项资源、生成绑定 | [资源处理](asset_baker/baker.py) · [着色器编译](shader_compiler/compile.py) · [绑定生成](binding_generator/README.md) |
| 从屏幕坐标查放置、字段与来源 | [安装匹配的 Agent](../tests/play/session/cli/VERIFY.md)，按[本地命令](../tests/play/session/cli/README.md)发现工作区、选择并预演。写入和恢复都需要独立的项目授权与批准 |
| 核对一个动作的后果 | [证据判定](../tests/play/session/outcome/README.md)按原命令序号检查命中、受理、业务事实和展示。无对应历史时不发起补操作 |
| 查询运行中实例 | 支持开发会话的项目可用[本地观察工具](qa_cli/nova_observe.py)。控制操作还需项目支持与授权 |

[独立安装指南](../docs/engineering/PLAY_SDK.md)列出打包、校验和故障复测命令，按[安装契约](../specs/012-game/contracts/install.md)分别交接两款游戏。[项目类型构建](binding_generator/project_types.py)从游戏的 C# 声明生成配套工厂与读取器。[场景创作入口](../sdk/packaging/authoring/nova.py)把查询、预演、提交、直读和导出接到同一安装。见[制包与复验](../docs/engineering/PLAY_AUTHORING.md)。

[正式游戏验收](../docs/engineering/PLAY_APPLICATION.md)从独立操作号核对[业务证据](../tests/play/session/results/README.md)。安装外的 Agent 需要独立见证，玩家安装不携带开发控制。按[封存工具](cli/verify/seal/README.md)核对四份签发 A 与实玩收据。

[玩家导出](cli/export/player.py)仅接受已核对的发行构建。[V05 工程工具](project_builder/nova_library.py)保留原有清单格式。[专项样例](../samples/README.md)列出旧命令的适用范围。仓库协作和任务看板由 [scripts](../scripts/) 维护。
