# 跨模块数据模型

以下是身份、关联和失效条件。字段布局跟随模块定义。生产格式的兼容性需用实际版本样本验证。

| 对象与关系 | 身份 / 版本 | 持久化和失效规则 |
| --- | --- | --- |
| session → 多个 World → 多个实体 | session、64 位 WorldKey、局部 EntityHandle，跨 World 用 EntityRef | [Scene §3](../scene.md) 校验世界和实体代次，场景资产用 EntityUUID 重映射，槽位可复用 |
| 实体 → 组件、脚本实例 | 类型与字段用 TypeGUID、stableFieldId，进程内可用短 ID | [ClassDB §2](../scripting.md) 分别选取序列化、观察和迁移字段，字段显示名可变 |
| World → 输入、命令、事实 | 动作按 targetTick、sourceOrder、sequence，事实用 tick、phase、producerOrder、sourceKey、ordinal | [Scene §4](../scene.md) 按世界归并，回放不用本机指针与墙钟 |
| 游戏 → Bundle → 依赖图 | gameId、格式与 ABI、必需能力、逻辑清单和平台派生清单 | [资产 §4](../asset.md) 校验入口互斥、GUID 唯一、强依赖闭包和目标摘要 |
| 资产 → 运行记录 → GPU 资源 | AssetGUID、内容哈希、加载代次、请求序号、设备代次 | [资产 §2](../asset.md) 丢弃晚到结果，退休等待围栏和读者退出 |
| 活动内容 → 版本基线 | 内容摘要、安全版本和提交代次 | [打包 §6](../packaging.md) 原子提交并校验兼容与安全下限（存档持久化已按 [ADR-0016](../adr/0016-drop-save.md) 移出） |
| Probe 会话 → 请求 → 快照或任务 | id、sessionId、WorldKey、tick、frameId、deviceEpoch | [Probe §2–3](../ai-probe.md) 64 位字段用字符串，缺失观测用 null，重置后拒绝旧请求 |

**变更检查**　先列生产者、消费者及旧样本。区分新增可选字段、必需字段和语义变化，说明默认值、拒读、迁移或重新生成策略。提交前同时测旧读者、新读者、损坏输入、迁移中断和恢复。跨目标分别比语义与布局，禁止将内存结构直接当跨端格式。
