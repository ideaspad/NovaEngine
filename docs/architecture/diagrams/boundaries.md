# 依赖与交付边界

[总纲 §3](../../architecture.md) 的图表示运行时数据流。下图只画部分直接编译依赖，箭头从消费者指向所需接口，完整清单以总纲 §5.1 为准。

```mermaid
flowchart TD
    Scene --> Kernel
    Kernel --> Foundation["Nova Foundation · 迁自 Godot Core"]
    PrivateBridge["私有接入实现"] --> Vendor["第三方依赖 · 内部允许 STL"]
    PrivateBridge --> Foundation
    PAL --> Foundation
    Asset --> PAL
    Asset --> Kernel
    Scripting --> Scene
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
    U --> H["独立玩法入口的纯模拟壳"]
    W --> E["四平台目标设备证据"]
    D --> E
    N --> E
    I --> E
    H --> T["权威轨迹"]
```

对照三次链接。离线工具只带所需基础库，纯模拟不带窗口、图形或 UI，替换图形后端复用场景与脚本目标。[扩展](../EXTENSIONS.md)隔离需检查接入与移除前后的受保护源码、链接图和同输入回放。
