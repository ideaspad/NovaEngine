# 星潮正式工程

打开游戏根目录的 `Application/`。这里的 [应用清单](application.json) 指定 `Project.Game` 和 960 × 540 画面。[业务工程](Business.csproj) 一起编译 [游戏入口](Game/StarfallGame.cs)、[徽章界面](Badge/BadgePanel.cs) 和原工程 `Scripts/` 下的代码。[八波战斗](../Scripts/Simulation.cs) 与初版共用。构建使用交付 SDK 的 `build/application.py`，`--project` 指向含 [原工程清单](../nova.project.json) 的目录。开发和玩家分别选择 `preview`、`pack`。初版入口保留用于原作复验。

## 先飞一局

机库里有三架飞船。按 LAUNCH 进入战斗，点左右半屏换道，右上角暂停。坚持 25 秒并收集至少 6 颗水晶即可获胜。胜利后按 CLAIM 领取活动徽章。OWNED 表示本地已领，CHECK 用于查询已有请求。该活动使用本地模拟账本，同一资格只记一次。PLAY AGAIN 开启新战斗，底部返回键回到机库。

## 只改三号机

[创作声明](Project/nova.project.json) 指向 [机库](Project/Assets/hangar.json)。放置号 16、17、18 共享 [飞船模板](Project/Assets/ship.json)，初始速度均为 40。序号来自 [身份账](Project/assets.ids.json)，不会因排序而变化。[Thruster](Project/Types/Thruster.cs) 的 `speed` 是字段 1，单位为每秒设计像素。

在开发版可执行文件旁打开 `project/Assets/hangar.json`，选择放置号 18，给它的 `overrides` 数组增加以下一项。已有覆盖时按节点、组件和字段查找后替换对应值，保留其他字段。

~~~json
{"placements": [], "node": "9", "component": "11", "field": "speed", "value": 80}
~~~

回到机库并按 F5 重读。前半秒内，按放置号比较的位移应为 20、20、40。将 18 号移到第一行，仍应只有它移动 40。去掉该覆盖即可恢复继承。局内速度和水晶判定独立于机库预览。

要交付这次改值，请把确认后的 `hangar.json` 同步回工程的 `Application/Project/Assets/`，再导出玩家档。不要把开发版的生成文件 `types.json` 拷回工程。
