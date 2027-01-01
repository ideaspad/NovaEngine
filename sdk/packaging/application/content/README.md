# 一份正式游戏的内容与程序集

[PLRACE 的工程边界](../../../../specs/012-game/contracts/application.md)要求正式程序从一份安装读取一款游戏的输入。内容适配器只组合既有的 Windows 和托管场景工具。它不承担游戏逻辑、窗口、签发和发行审核。

## 与构建入口的约定

`prepare.py` 接收 `--windows`、`--windows-pin`、`--runtime`、`--runtime-pin`、`--project`、`--profile`、`--dotnet`、`--out`。前四项分别指向统一前缀下的 NovaSDK 和 RuntimeSDK 及交付的 sdk.json 与 runtime-sdk.json 摘要。构建入口先验整个安装，再传入两个子安装摘要。输入内容仍来自同一游戏根的旧纹理清单、Assets 以及 Application/Project 的声明与场景。既有工程的构建器和原作收据不变。

| 档位 | 素材 | 场景 | 宿主参数 |
| --- | --- | --- | --- |
| preview | art/ 中按原槽位次序读取的 p 组 PNG | project/ 为本次编辑的工作副本，authoring.json 按原始会话逐字节复制 | slots 给出 PNG 文件名。contentPin 与 buildId 为空值 |
| pack | art/ 中正式 shipping 的 p 组交付，按顺序核对 GUID 和资产键 | delivery/ 为同一批工厂生成的发行包 | slots 为空值。contentPin 对应场景目录摘要，buildId 对应工厂 |

使用新输出目录。成功后装入 app/ 的内容，引用 client/ 的十个 DLL，再由构建入口处理其余文件。content.json 中的 files 和 client 各自按 app/ 和 client/ 的相对路径列出摘要。session/、presentation/ 和场景读回留在构建目录。不得把构建目录整体复制给玩家。

## 同名场景读取器的去向

两档都先用已验的 RuntimeSDK 执行场景导出或打开，再用创作命令读回。会话下的 `session/client/SceneClient.dll` 保留命令入口，原始 `session.json` 和 `read.json` 留在原位。开发档的 `client/SceneClient.dll` 与该会话逐字节相同。

玩家档的 `client/SceneClient.dll` 是独立类库。构建器从同一安装取 `Authoring/SceneClient/SceneClient.csproj` 与 `ProjectScene.cs`，在临时目录中将模板限制为只编译场景接口，指定 pack 和本次已校验的六个类型与场景依赖。沿用安装内的离线编译器，保留 `NOVA_PACK_ONLY`。模板不符、依赖改变或编译失败均中止交付。命令入口 `Program.cs`、创作命令的依赖清单与启动配置不会进入玩家程序。复核时分别查看 `content.json` 和 `session.json` 中的客户端摘要。

已有应用和收据保持原件。更新构建工具需要重新[封装 SDK](../kit/README.md)，再使用新安装单独构建、签发和验证每个档位。不要在旧安装中替换同名 DLL。按[场景复核](../../../../tests/play/flow/content/README.md)的严格模式检查新玩家档。

preview 直接编辑工作副本中的 JSON 现有值及 PNG，再在宿主刷新，无需再次执行本工具。之后导出时，应先把已确认的场景和图片改动带回该游戏的工程副本，不能从未改的旧工程重建并声称交付了改动。声明或代码变化时须重新编译。换错读取档、混入另一套安装或构建中途改动输入将终止交付，恢复正确输入后重试。
