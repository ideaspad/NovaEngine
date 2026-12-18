# RFC-0015 Android Vulkan 1.1 兼容与验证

状态：Closed

2026-12-18 依据项目负责人要求采纳最低版本 1.1，见 [ADR-0028](../adr/0028-android-vulkan11.md)。本文修订 [RFC-0014](0014-native-graphics.md) 的 Android Vulkan 要求。决定覆盖开发范围，实测按 [验收矩阵](../engineering/RENDERING_ACCEPTANCE.md) 另记。

## 协商和调用

- 构建器、Android 清单和启动检查采用 Vulkan 1.1 下限 0x00401000，保留 arm64-v8a、独立 GLES3 与 Vulkan 包和原有签名约束。SPIR-V 1.3 是载荷版本，按 [Vulkan 目标环境](https://docs.vulkan.org/spec/latest/appendices/spirvenv.html) 核验 1.1 兼容性，不向低版本驱动提交依赖更高能力的模块。
- 加载器与物理设备都须达到 1.1。基础路径要求 surface、android_surface、swapchain、同族图形呈现队列及所用附件、采样、传输格式。VMA 使用实际启用的版本。不得无条件查询或装载新核心命令、扩展结构与特性。验证层与调试扩展只在验证档要求，缺项明确失败。
- 实例、物理设备与必需特性全部满足原 1.3 路径时保留动态渲染、同步 2、时间线与呈现围栏。其余支持基础路径的设备用 VkRenderPass、VkFramebuffer、vkCmdPipelineBarrier、vkQueueSubmit 和 VkFence。保持附件清除、加载、存储、深度模板、采样、负高视口、裁剪、混合、布局及队列顺序一致。提交未成功不得发布令牌或覆盖前序完成值。
- 按帧保留引用，GPU 完成后回收帧缓冲与临时对象，提交围栏跟踪有序完成值。按交换链图像分配呈现等待信号量，重新取得对应图像并等待获取信号后才复用。呈现完成与绘制完成分开判断，按 [Khronos 指南](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html) 处理旧链。常规帧禁止全设备等待。超时、过期表面、失去设备、中途失败不得提前回收或死等。

## 迁移与回退

壳、RHI、Shader 工具和设备测试共同更新。沿用 BackendType、Spirv13、NVSH v1 与同一份游戏。重建 APK、AAB 和通用安装包，记录加载器、驱动、实际能力路径、签名及库摘要。既有 1.3 包保留为历史对照。问题版本整套撤回并标注其适用设备，不把旧包拒绝 1.1 判作新需求通过。

## 验收与未决项

N01 覆盖低于 1.1、缺扩展或格式、1.1、1.2、缺增强特性的高版本和完整 1.3。分别记录可运行路径与拒绝原因。按 P0-4、E03、N04 复测真实绘制、输入、恢复、同源与生命周期。缺少的驱动、验证层或机型保留缺口，不以模拟推定设备通过。
