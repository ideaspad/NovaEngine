# 星港正式工程

[应用清单](application.json) 指定 `Project.Game`、竖屏和 1080 × 1800 设计画面。[业务工程](Business.csproj) 一起编入 [游戏入口](Game/Game.cs)、[按钮布局](Game/Controls.cs) 和原工程 `Scripts/` 下的代码。构建使用交付 SDK 的 `build/application.py`，`--project` 指向含 [原工程清单](../nova.project.json) 的目录。开发和玩家分别选择 `preview`、`pack`。初版入口保留用于原作复验。

## 试一次升降

左键切换中英文，右键控制起降。升空后可以换语，下降途中也可反向升空。点降落后按钮会先变成 LAUNCH 或“升空”，等火箭回到地面、残余喷焰消散，再直接升空一次。每个新实例都从英文地面开始。

## 单独调整中文地面按钮

[场景](Project/Assets/port.json) 中放置号 16 是共享状态，17 是独立对照，18 是已拆分的中文地面状态。[按钮模板](Project/Assets/launch.json) 宽 378。放置号 18 单独覆盖了 `state=1` 和 `width=378`，两者分别取 [LaunchButton](Project/Types/LaunchButton.cs) 的字段 2 和 1。按 [身份账](Project/assets.ids.json) 中的放置号定位它，无需再新增放置。

在开发版可执行文件旁打开 `project/Assets/port.json`，仅把 18 号 `width` 的覆盖值改成 420，按 F5 重读。切至中文，等火箭落稳。在 1080 × 1800 画面上，右键中心保持 (810,1530)，点 (1010,1530) 应能升空，另开一局点 (1020,1530) 不应升空。英文、空中和左按钮保持原状。把同一覆盖改回 378 即可恢复。

要交付这次改值，请把确认后的 `port.json` 同步回工程的 `Application/Project/Assets/`，再导出玩家档。不要把开发版的生成文件 `types.json` 拷回工程。
