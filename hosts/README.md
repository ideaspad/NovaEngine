# 平台宿主

[目录地图](../docs/architecture/repository.md) · [宿主边界](../docs/architecture/host-layout.md)

[Windows 游戏入口](windows/application/README.md)由独立项目与同一 SDK 组合。窗口管理、业务装载、开发会话和图形后端只在对应档位装配。业务代码和游戏资产留在项目中。既有 [Shell 清单](../docs/architecture/host-layout.md#inputs)仍用于原目标，不因新增宿主退出。
