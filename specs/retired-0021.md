# ADR-0021 任务与验证范围迁移规划（历史归档，已由 ADR-0024 取代）

[ADR-0024 现行四平台决定](../docs/adr/0024-four-platform-delivery.md) · [ADR-0021 历史决定（Superseded）](../docs/adr/0021-drop-native-windows.md) · [RFC-0010 历史迁移计划](../docs/rfc/0010-drop-native-windows.md) · [前序 ADR-0020 映射](retired-0020.md) · [旧看板索引](../docs/TASKS.md)

> **已取代声明（2026-12-17）**：[ADR-0021](../docs/adr/0021-drop-native-windows.md) 已由 [ADR-0024](../docs/adr/0024-four-platform-delivery.md) 取代，**Windows、Android、iOS、Web（WASM + WebGL2）均已确立为正式游戏交付与开发验证目标**（当前不支持鸿蒙）。以下保留 2026-12-16 ADR-0021 Wave 1–5 历史清理档案，用于盘点待重建的 Windows 运行壳、字形桥、原生 CTest/Sanitizer 与导出路径。

本文件承接 [specs/retired-0020.md](retired-0020.md)，记录 [ADR-0021](../docs/adr/0021-drop-native-windows.md) 彻底移出全部 Native Windows 运行与验证目标后的任务与验收解释规则。**ADR-0021 Wave 1–5 代码、壳、CI、测试与文档清理已于 2026-12-16 全部实施并收口（`Implemented & Verified`）；本仓库同步按 [ADR-0022](../docs/adr/0022-showcase-regression.md) 定位为“纯核心引擎仓库 + Web 交付 + Android Native”。** 历史任务表保留原有编号，不恢复已删除目录。

## 退出当前范围的 Native Windows 专属项

| 原始任务 / 套件 | 退场内容 | 替代验证与保留边界 |
| --- | --- | --- |
| [M3 主机与交互](004-m3/work.md)（`WIN-*` / `shells/windows_vulkan/`） | Win32 窗口壳、Win32 Vulkan Surface、桌面 Vulkan 恢复壳验证 | 图形恢复与交付验收统一以 Web（WASM + WebGL2，含 `WIRE-04`）为主线；原生端开发验证由 `shells/android/`（Redmi K20 Pro `4be26c9c`）承担 |
| [M3 UI 字形](004-m3/work.md)（`engine/ui/win32_glyph.cpp`） | Win32 GDI 系统字形光栅化适配器与 `nova_ui_win32_tests` | Web 端统一由宿主 Canvas 2D 测量/光栅化承载；无头与跨端单测保留确定性字形桩；Android 端走平台字体桥 |
| [SUST-01 容器迁移与检测](009-industrial/work.md) / `tests/asan_native/`（W3 已删） | Native Windows x64 ASan / UBSan 运行库门禁与 MSVC x86 ASan 补充信号 | 已切换至 **Emscripten WASM ASan / UBSan / LSan**（无 MinGW 下 7 项 LIVE 负例探针与 `788/788` 零泄漏通过，`blockers=[]`），保留原有容器 7 处修复与失败回滚断言；Android NDK 原生复核另记 |
| [CI 根构建与终审](006-m5/work.md)（`build-native-2d` / `novaengine-native`） | Windows x64 MinGW 根工程 30/30 CTest 门禁与桌面 Win32 Vulkan 对照项 | 根工程 CTest 门禁统一由 **Emscripten WASM 30/30**（`unit=19, purity=11`）承担；原生端由 Android NDK（`shells/android/` + `vulkan_android`）独立留证 |

## 共享任务的验收口径调整（Wave 1–5 实施后已生效）

| 任务组 / 验收项 | ADR-0021 调整后的验收口径 | 保留的硬约束 |
| --- | --- | --- |
| **M0–M5 核心单测与纯度探针** | 以 Emscripten WASM `30/30` CTest（Node 运行器）为主门禁，配合 Android NDK 构建验证原生编译与链接 | 不删减任何单元测试或 ADR-0012 纯度探针；不降低覆盖率 |
| **WIRE-04（导出端设备恢复）** | 历史复核 #708 仅对应当时制品。专项已退役，当前缺证 | 首帧画面、设备丢失期输入隔离与特效完整度仍需独立验证 |
| **BUD-01（包体与冷启）** | 原桌面 40 进程采样仅作历史记录，冷启和移动专项已退役 | 保留 1.2 MB Brotli 上限和最慢样本。桌面记录不能代替移动真机 |
| **BUD-02 / BUD-03（内存归因与 50K 合批）** | 保留内存归因，50K 合批专项已退役 | 保留稳态零分配目标，回读耗时不替代实际呈现 |
| **SUST-01（容器与内存消毒）** | 已删除 `tests/asan_native/` 并移出 Native Windows x64 ASan 阻塞项；`tests/sust01_container_san` 已在无 MinGW 下通过 Emscripten WASM Release/ASan/UBSan/LSan 7 项 LIVE 负例探针与 `788/788` 零泄漏校验（`blockers=[]`），`specs/009-industrial/work.md` 已同步更新 | 必须保留活性自检（故意越界/泄漏必非零退出）与第 k 项失败保留全部旧值反例；W3 独立复核与 Android NDK 容器复核单独归档 |
| **视觉与交互回归** | [相关示例与专项已退役](../docs/adr/0022-showcase-regression.md) | 原始验收条件和反例仍需追踪，删除入口不表示通过 |

## 历史证据归档原则

在 ADR-0021 代码清理前已产出的 Windows/Vulkan 对比 `evidence.md`（如既有 M0–M5 仍保留的专项复核记录）作为历史修订的实测档案予以保留，不得冒充 ADR-0021 新矩阵下的复跑结论，亦不得因平台退场自动将 `Planned`/`Blocked` 任务折算为 `Done` 或将领域等级上调至 L4/L5。
