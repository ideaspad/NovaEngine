# 依赖与交付边界

[总纲 §3](../../architecture.md) 的图表示运行时数据流。下图只画部分直接编译依赖，箭头从消费者指向所需接口，完整清单以总纲 §5.1 为准。

```mermaid
flowchart TD
    Project["项目装配"] --> Host
    Project --> Kernel
    Project --> Game["游戏应用"]
    Project --> Adapter["语言适配器"]
    Adapter --> Public["公开接口"]
    Scene --> Foundation
    Kernel --> Foundation["Nova Foundation · 迁自 Godot Core"]
    PrivateBridge["私有接入实现"] --> Vendor["第三方依赖 · 内部允许 STL"]
    PrivateBridge --> Foundation
    PAL --> Foundation
    Asset --> PAL
    Asset --> Kernel
    Adapter --> Scene
    Bridge["UI 绘制桥"] --> Graphics2D
    Graphics2D --> RenderCore
    RenderCore --> Kernel
    RenderCore --> RHI
    RHI --> Surface["PAL 表面类型"]
```

## 从构建到执行

```mermaid
flowchart LR
    L["玩法与内容源"] --> B["本地离线工具"]
    B --> U["目标 Bundle 与派生清单"]
    B --> S["壳及可执行依赖"]
    S --> W["Web 包 · 桌面 / 移动浏览器"]
    S --> D["Windows Native · 正式交付与验证"]
    S --> N["Android Native · 正式交付与验证"]
    S --> I["iOS Native · 正式交付与验证"]
    D --> T
    N --> T
    I --> T
    U --> W
    U --> D
    U --> N
    U --> I
    U --> H["独立无头消费者"]
    W --> E["四平台目标设备证据"]
    D --> E
    N --> E
    I --> E
    H --> T["公开行为与失败回执"]
    W --> T
```

对照三次链接。离线工具只带所需接口，最小原生应用不带窗口、图形、UI 或 VM，替换图形后端复用场景和应用逻辑。[模块组合](../target/modules.md)检查扩展接入与移除前后的受保护源码、链接图与公开行为。
