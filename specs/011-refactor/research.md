# SPEC-011 目标与实现差距

[执行计划](plan.md) · [历史基线](../010-library/research.md) · [阶段验收](spec.md)

本轮依据为项目负责人已明确的产品约束、对剩余技术取舍的授权以及将设计落档的要求。2026-12-30 以 `22c2d92` 加共享工作区为观察点，包含未提交的 SDK、样例和文档。实际实施必须重新固定输入。这里区分可检查的已有行为、目标与能推翻方案的反例。

## 哪些决定继续有效

- [ADR-0033](../../docs/adr/0033-engine-library.md) 保留库式交付、应用所有权、原生独立能力和外部 Agent。Foundation、平台、RHI、2D 渲染、字体、Spine、资源身份与已有发布链按需复用。原 25 个领域、10 个排除系统和平台范围见[总纲](../../docs/architecture.md)。本轮不增加统一编辑器、游戏 AI 或玩法框架。
- [ADR-0034](../../docs/adr/0034-csharp-game-api.md) 让可选 C# 框架通过公开服务交付。C# 项目掌握对象与组件，原生使用者仍能选择 World。游戏拥有业务顺序。按熟悉的行为组织接口，保留显式失败、归属和多实例边界。
- [ADR-0035](../../docs/adr/0035-agent-native.md) 明确人和外部 Agent 都能定位、提出局部修改并取得独立判断。开发通道从发行制品剔除。库选型服从交互和表现验收。
- [ADR-0036](../../docs/adr/0036-data-assets.md) 与 [ADR-0037](../../docs/adr/0037-structured-assets.md) 确定单份数据源与严格 JSON。排除 TSX 和 C# 创作脚本前置，保留 C# 行为与动态创建。字段约束和工具说明来自同一声明。

## 从哪些现成能力开始

| 可核对的基线 | 新任务与最小反例 |
| --- | --- |
| [Game2D 和 GameObject2D](../../sdk/csharp/Nova.Game.cs) 逐帧提交绘制，[模板](../../templates/library/shared/world_objects.hpp)按绘制 ID 维护原生对象 | 05、06。让角色离开镜头再回来，组件引用与生命值仍要保留。无对象弹幕不能为每一发建立原生镜像 |
| [原生 Prefab](../../engine/scene/library/src/world_prefab.cpp) 和[提交逻辑](../../engine/scene/library/src/world_commit.cpp)提供构造与卸载对照 | 07。装入两份房间，销毁一个归属，另一个房间及跨归属常驻玩家仍可用。另验 C# 回调和异步取消 |
| [V05](../010-library/contracts/project-sample.md) 是 JSON 输入，当前[类型检查](../../tools/asset_baker/nova_baker/library_types.py)按稳定字段号，目录写入 NBL1 | 02–04。将 Halo 的字段 2 映射为可读的 opacity。拿掉预生成内容和构建器后仍要预览，再独立比较发布结果 |
| [UI 辅助类](../../sdk/csharp/Nova.UI.cs)、[VFX 池](../../sdk/csharp/Nova.Vfx.cs)与原专业模块各有实现 | 08、09。宽度变更同时影响点击区域，重复回执和第二台相机不能重复发射。只通过辅助类测试不足以切换正式实现 |
| [开发会话](../010-library/evidence/TASK-010-12.md)已有专用消费者。[审查记录](../../docs/architecture/agent-review.md)列出普通模板、覆盖旧副本和断言不足的问题 | 01、10、11、14。换普通项目测试真实位置、失败回执和截图关联。明确哪些操作不能安全自动化 |
| [iOS 工程](../../engine/modules/managed/ios/NovaIos.csproj)使用整包 AOT，[Windows 模板](../../templates/library/windows/Game.csproj)也包含业务源码 | 12、13。固定宿主后再生产新业务。既有托管探针只验原入口。技术执行、设备与实际渠道分开判定 |
| [LIB 交接](../010-library/plan.md)保留当前分端状态和旧入口退出顺序 | 15。用安装产物在新目录独立建游戏，以实际发行包确认开发控制端不可用。保留原失败用例 |

## 重新评估的条件

引擎持续需要双份可变状态、普通字段修改必须调用 Builder、单处覆盖不能限定影响、可行的业务后端超预算或渠道不允许时，附具体失败输入回到对应 ADR。性能比较采用同一内容、设备和版本。模型、桌面和发布包各自回答自己的问题。没有渠道或真机结果时不得将全平台标为已支持。
