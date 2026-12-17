# SPEC-002 数据与观测

每个 World 持有自己的实体代次、输入、随机流和事件。记录外部命令三元组、模拟事实五元组、快照、首个差异字段。高位代次必须参与校验。

沿用 [数据模型](../../docs/architecture/DATA_MODEL.md) 的身份与失效规则。按 [证据模板](../../docs/templates/EVIDENCE.md) 关联任务、测试、构建、输入与原始记录。缺项说明原因，复测引用前次记录。具体交互见 [阶段契约](contracts/README.md)。
