# SPEC-002 交互契约

[内核](../../../docs/kernel.md) 负责装配与逆序卸载。[场景 §4](../../../docs/scene.md) 负责 First、FixedUpdate、PostUpdate 和步间提交。[脚本 §4](../../../docs/scripting.md) 提供 C99 前缀、函数查询与释放协议。

**边界检查**　装配中断须先清理当前插件已登记副作用。世界复用后过期命令不可命中新局。坏步停止发布指纹，保存可重放种子。

[用例与预期](../spec.md) · [数据身份](../data-model.md) · [接口目录](../../../docs/architecture/API.md)
