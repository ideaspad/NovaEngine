# ADR-0020 聚焦离线二维核心与 Web 交付

> [ADR-0033](0033-engine-library.md) 对下列范围作出更新。保留 25 个领域及排除范围，领域 19–22 按新职责解释。下文保留原评审记录。

状态：Accepted

决定依据：2026-12-16 项目负责人明确移出全部小游戏平台、Windows 发行包和自研动画系统，要求彻底清理实现、模板和依赖并迁移样例与测试。方案见 [RFC-0009](../rfc/0009-core-scope.md)。**Wave A（W1–W5 源码/模板/测试清理与 Android Native 真机实测）及 Wave B（CI 30/30、终审矩阵、零断链文档收口）已于 2026-12-16 实施并完成独立复核。**

> **表现范围修订（2026-12-18）**　[ADR-0029](0029-presentation.md) 允许可选接入官方 Spine、属性补间及特效曲线。下文暂不引入替代库及相关曲线限制保留为原决定记录。自研动画退出、旧字段拒载和领域 17 空位不变。

> **平台范围修订声明（2026-12-17）**：本决定中“25 个保留领域、移出小游戏平台、移出领域 17 自研动画”继续有效；**平台交付与验证目标边界已由 [ADR-0024](0024-four-platform-delivery.md) 修订为 Windows、Android、iOS、Web（WASM + WebGL2）四平台均为正式游戏交付与开发验证目标**（当前不支持鸿蒙）。下表保留 2026-12-16 原记录供追溯。

## 决定与边界

沿用 [ADR-0015](0015-offline-2d.md) 的离线二维定位和 [ADR-0016](0016-drop-save.md) 的存档边界。将有限的开发精力用于稳定的核心、可复用的游戏工程和同一制品上的真实验证。自研动画领域 17 退出，原编号保留空位，VFX 仍为 18，Testing & CI 仍为 26。现有 25 个核心领域和 10 个排除系统见[扩展边界](../architecture/EXTENSIONS.md)。发布平台另列，移除两个平台类别不减去 PAL、RHI 或 Packaging。

| 范围 | 当前方案 | 后续实施边界 |
| --- | --- | --- |
| Web | 以 WASM + WebGL2 为本轮核心交付主线，桌面和移动浏览器按同一份 Web 制品分开验证 | 保留触控、中文输入、旋转、安全区、失焦和恢复、资源替换、上下文重建、性能与长稳约束 |
| 小游戏 | 全部退出，包括微信、抖音的专用宿主、发布及验收 | 清理专属代码、模板、分包和渠道配置。将来优先复用移动 Web 的核心、资产和渲染，通过 PAL、运行壳和导出器适配宿主 |
| Android Native | 2026-12-16 补充，项目负责人确认可用 Android 验证 Native 核心。计划优先用真机验证移动端行为 | 使用开发测试壳验证输入、生命周期、图形恢复与资源占用。开发 APK 只用于验证，不增加 Android 发行、上架或渠道要求。移动 Web 仍独立验收 |
| Windows | 退出游戏发行包和面向玩家的 Windows 交付 | 保留本机调试、Vulkan 对照、Headless、构建工具和内存检测。其他原生平台原有边界不变 |
| 自研动画 | 退出自研曲线、动画片段、骨骼、混合、状态图与动画标记系统 | 保留通用时钟、渲染插值、UI 交互、VFX 和玩法事件。项目规则直接绑定到模拟步。暂不引入替代动画库 |

## 影响、实施状态与复审

- **已实施并独立复核（2026-12-16 Wave A + Wave B）**：
  - 已彻底删除 `shells/minigame_wx/`、`templates/minigame_wx/`、`templates/minigame_tt/`、`probes/wx/`、`templates/windows/`、`engine/animation/`、`tests/animation/`、`tests/anim_blend/`、`tests/export/verify_host.py` 及 原第三游戏夹具中的 `data/anim_*.json`；
  - `tools/project_builder`、`tools/qa_cli` 与 `engine/packaging` 均显式拒载已退场目标/配置/旧 `animJson` 字段并保留上一可用目录；
  - 根工程双端 CTest 收敛为 Native x64 **30/30** 与 Emscripten wasm32 **30/30**（`unit=19, purity=11`），并通过仓外干净构建复现；
  - Android Native 开发测试壳已在物理真机 Redmi K20 Pro（`4be26c9c`，Android 11，Adreno 640）完成双 ABI APK、真机触控、前后台、旋转与零泄漏退出独立复核（见 [Android 证据](../../tests/android/evidence.md)），不代替移动浏览器 WebGL2 或产品放行；
  - 机器读取的历史任务表保留原有编号与历史状态（`specs/retired-0020.md` 标明退场映射），全仓文档检查保持 **0 断链**。
- **诚实保留的开放阻塞**：Web-First 真实导出包测试（`WIRE-04`、`BUD-01`、`BUD-03`）及模块边界回归（`T02`、`T09`）共暴露 **7 项引擎待修缺陷**（详见[当前交接](../HANDOFF.md)与[25 领域交付总表](../engineering/PRODUCTION_READINESS.md)），`product_release_gate` 维持 `BLOCKED`，当前未批准任何产品放行。

小游戏和移动 Web 可以共享跨平台核心。宿主的 WASM 装载、文件系统、图形上下文、帧驱动、输入、字体与内存限制需要独立适配。以后有明确项目需求再评审该平台的适配成本和实机证据，不预建专用桥接或空目标。恢复 Windows 包或动画能力也需单独评审、重跑无扩展的 Web 核心基线。
