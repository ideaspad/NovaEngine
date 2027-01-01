# ADR-0022 随引擎分发示例工程和专项回归的决定已撤销

状态：Superseded

决定依据：2026-12-16 项目负责人明确决定将本仓库定位为**纯核心引擎仓库**（配合 [ADR-0021](0021-drop-native-windows.md) 的 Web 交付与 Android Native 验证目标），要求删除仓内 `examples/` 与整批 Showcase/演示工程及对应迁移的性能、图形与工程交付专项，保留核心引擎模块、离线工具链与其他引擎和工具测试。原 ADR-0022 编号永久保留，不回收。

**后续范围。** 2026-12-31 起按 [ADR-0039](0039-repository-layout.md) 在 `games/` 随仓维护《星潮》《星港》。原 Showcase 套件不恢复，通用 SDK 和宿主无需携带具体游戏。下文按原决定日期理解。

## 影响

[原迁移方案](../rfc/0011-showcase-regression.md)停止执行。构建模板继续从调用方指定的工程读取内容，各平台宿主（现行 Windows、Android、iOS、Web 四平台正式交付与开发验证目标见 [ADR-0024](0024-four-platform-delivery.md)）保持纯核心引擎仓库定位，不在仓内随附演示游戏工程。仅保留其他引擎测试仍需要的[纹理和许可](../../tests/fixtures/pixijs/UPSTREAM.json)。

旧套件不再注册。已有问题、预算和需求编号仍保留。历史结果不代表当前覆盖，缺少同一制品的交付、恢复或性能证据时不得据此放行。当前入口见[验证指南](../engineering/TESTING.md)和[终审注册表](../../tests/final-review/verify.py)。
