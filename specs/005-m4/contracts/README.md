# SPEC-005 交互契约

[Probe](../../../docs/ai-probe.md) 限定本地能力，[脚本](../../../docs/scripting.md) 定义同代热更的事务交接。[本地化](../../../docs/localization.md)与[特效](../../../docs/vfx.md)各自负责提交点（存档系统已按 [ADR-0016](../../../docs/adr/0016-drop-save.md) 移出）。

**边界检查**　同代候选状态交接失败后须实际点击。无 GPU 只核能力错误。

[用例与预期](../spec.md) · [数据身份](../data-model.md) · [接口目录](../../../docs/architecture/API.md)
