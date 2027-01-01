# 星潮与星港双游戏重构契约

[实施计划](../plan.md) · [验收场景](../spec.md) · [19 个工作包](../tasks.md) · [75 个执行子项](../work.md) · [交证方式](../data-model.md) · [双游戏架构](../../../docs/architecture/second-game.md)

日常接手先找[游戏工程](../../../games/README.md)。要修改或构建项目，先读双工程契约。要拆模块或移动目录，先确认迁移批次和旧调用者。当前工程事实与后续目标分开记录，交付状态以工作表为准。

| 入口 | 要交付的可观察结果 | 对应任务组 |
| --- | --- | --- |
| [目录迁移与交接](layout.md) | 确认源码归属和新旧入口，按批移动，并能复测、回退 | PLTREE、PLPAIR、PLLAYOUT |
| [正式应用入口](application.md) | 一份 SDK 独立接入两款游戏，核对已安装的四套随包 A | PLRACE、PLTRACE、PLROUND |
| [双游戏工程契约](dual-project.md) | 两个 C# 工程各自可搬迁，开发机工具准备、复建和对照 | PLPAIR |
| [双游戏原玩法与后续变更](game.md) | 星潮八波收集、星港起降与切换语言，由独立输入得到实际结果 | PLCASE、PLRACE |
| [安装、声明和导出](install.md) | 同版 SDK 可单独搬迁，自有类型可构建，原生应用可单独消费 | PLKIT、PLTYPE |
| [第一位接收者的操作卡](first-run.md) | 两款既有工程从干净安装到业务断点、增量改版、脱源运行 | PLFIRST |
| [机库与中文按钮](edit.md) | 只改一架飞船或一个按钮，重排、撤销或恢复继承，普通值免构建 | PLEDIT |
| [帧、转场与直接批次](loop.md) | 旧局结果隔离，原生和托管的时钟、批次和实例寿命可核对 | PLLOOP、PLRACE |
| [画面、命中和特效](view.md) | 星港持续喷焰、双语命中，星潮一次反馈，旧重叠反例保留 | PLVIEW、PLRACE |
| [开发者与 Agent 共用会话](session.md) | 按玩家看到的原帧定位、授权和验证，证据缺失时能拒绝误报 | PLTRACE、PLHAND |
| [重启生效与状态恢复](recovery.md) | 宿主执行后制业务，星潮至多到账一次，星港只在本局解锁 | PLSTATE、PLRISK、PLROUND |
| [四端复验与切换](targets.md) | 两款分别交同源制品，固定宿主先排险，逐端核验离线、恢复与发行剔除 | PLRISK、PLPORT、PLSHIP |
| [公开接手与独立评测](pilot.md) | 分开记录已公开双案、仓外原创、陌生题、成熟方案和长期成本 | PLHAND、PLVALUE |

## 冲突如何处理

沿用 [LIB 原生与平台契约](../../010-library/contracts/README.md) 和 [REF 框架契约](../../011-refactor/contracts/README.md)。玩法由项目定义，验收者独立保管预期，宿主、设备和渠道按原契约。发生分歧时保留原始输入与运行号，指出第一次可观察差异及其恢复结果。若需改变公开行为或已有决定，先说明影响与替代路径，再更新决策和验收。
