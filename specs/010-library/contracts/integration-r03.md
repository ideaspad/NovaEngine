# R03 通用工程审查与迁移

依据 [ADR-0033](../../../docs/adr/0033-engine-library.md) 和 [R02](integration-r02.md)。2026-12-30，22c2d92 加已交接的 565 个工作区差异。主责 lead-R03。保留既有工作包编号与验收。

- LBCOOK、LBASSET、LBSHIP 验证只提供一套启动资源的独立工程。允许省略备用版本和按需包，已显式提供的双版本仍须兼容、内容不同、逐件验证。构建器、清单、模板、平台归档与验证端同版重建，不能要求作者制作占位图或预览。旧工程命令和失败用例继续实测。
- LBWORLD、LBRES、LBLANG 审查资源、绘制、托管生命期和输入。允许新增源码层可选的视口、动画、层级和输入辅助 API，不改现有帧协议。应用掌握规则和对象，保持显式容量、无跨帧借用与失败可观察。共享 SDK、工具和游戏需配套重建。
- LBAUDIT 检查样本依赖、开发与发行隔离和独立新游戏回归。主机、设备、不同语言及发布结论逐项记证。任何额外 ABI、核心依赖或预算调整须先补充影响与迁移记录。

## 集成落点

[当前帧校验](world-frame-r03.md) 新增 ValidateFrame(RuntimeToken, FrameToken) 静态链接符号。Runtime、World、工具包和消费者须同版重建。资源 Store 共用运行时范围内的序号，旧票据不可复用。帧协议 v2 的布局不变。GameHost.Bind 新增可选的 Action<GameFailure> 故障回调。

Windows 和 Web 沿用空格 0。左右上下为 1 至 4，Z、R、Enter 为 5 至 7，W、A、S、D 为 8 至 11。原有只识别空格的逻辑应检查键码。参见 [Circuit](../../../samples/library/Circuit/README.md)、[能力审查](../../../reports/library-capabilities-r03.md)和[本轮回归](../../../reports/library-integration-r03.md)。
