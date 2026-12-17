# SPEC-003 交互契约

[RHI](../../../docs/rhi.md) 根据各 Pass 声明的资源读写关系处理同步。[二维渲染](../../../docs/renderer-2d.md) 按组排序、相邻合批。[相机](../../../docs/camera.md) 定义视口转换。

**边界检查**　关闭首个清屏 Pass 后的非法读取须报错。设备重建后丢弃旧代句柄，保留首次错误的命令及图像。

[用例与预期](../spec.md) · [数据身份](../data-model.md) · [接口目录](../../../docs/architecture/API.md)
