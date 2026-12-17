# SPEC-009 `BUD-02` 专项证据：同时间轴全进程峰值内存归因（CPU / GPU / 第三方 / 双包暂存 + 预算耗尽保旧包 + 缺项拒填零）

| 项目 | 记录 |
| --- | --- |
| 身份 | 2026-12-16；运行号 `run-v0r10zgb`；执行者 `spec009-bud02`；复核人待 `@vpool-1` 独立复核；关联 [specs/009-industrial/work.md](../../specs/009-industrial/work.md) `BUD-02`、[docs/memory.md](../../docs/memory.md)、[docs/engineering/PERFORMANCE_BUDGET.md](../../docs/engineering/PERFORMANCE_BUDGET.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)；前次基线：[tests/check03_bundle_peak/evidence.md](../check03_bundle_peak/evidence.md) |
| 预登记 | 在真实 Windows x64 + RTX 2070 Vulkan 1.3（启用 `VK_LAYER_KHRONOS_validation` 与同步验证，`errors=0 warnings=0 hazards=0 allocations=0 blocks=0`）与真实 Headless Chrome 158 WebGL2（ANGLE D3D11 RTX 2070，`--enable-precise-memory-info`，`glErrors=0 lost=false`）双硬件后端上，按同一单调时间轴在 6 个阶段（`T0_Boot` → `T1_EmptyScene` → `T2_BundleALoaded` → `T3_DualBundlePeak_AplusB` → `T4_BundleARetired` → `T5_Shutdown`）同步采集并校验：① 受管 CPU 分域实时与峰值（`MemoryAccounting`：`Core/Scene/Render/UI/Asset/BundleA/BundleB/Staging`，严格无双计、同时点峰值严格小于独立分域峰值之和，并同步对账 `MemoryTagRegistry`）；② 真实 GPU 资源与显存计量（`TrackingDeviceProxy` 实时追踪全部 RHI 纹理/缓冲字节 + Vulkan VMA 实时块/分配数 + `VK_EXT_memory_budget` 设备本地显存用量/预算/容量；WebGL2 驱动私有显存与 VMA 显式输出 `null` + `unavailable_reason`，**严禁填 `0`**）；③ 进程级真实驻留（Win32 `K32GetProcessMemoryInfo` `WorkingSetSize`/`PrivateUsage`/`PeakWorkingSetSize`；Chrome `wasmLinearMemoryBytes` 与 JS Heap，浏览器沙盒不可读 OS 项显式 `null`）；④ 诚实推导第三方/未托管差值（`PrivateUsage - ManagedCPU` 完整包含 RmlUi 6.1 内部 STL 堆、Vulkan 驱动与验证层；Web 端报告 `wasmLinearMemory - ManagedCPU`）。反例门禁：① 低预算上限下加载 Bundle B 触发 `OutOfMemory` 并干净回滚（`BundleB=0`、`Staging=0`、GPU 无泄漏），旧包 Bundle A 仍完好可步进、可点击 RmlUi HUD 且 GPU 实绘与基线 `0 px` 差，经 `MemoryPressureController` 回收闲置 512 KiB 缓存后在**同一预算上限**下重试加载 Bundle B 成功且退出零泄漏（`managedLive=0 / gpuLive=0 / leaks=0`）；② 缺项拒填零守卫自测覆盖 6 项故障注入，凡不可读指标填 `0` 或缺 `unavailable_reason` 均被拒绝。 |
| 构建 | 仅新建 [tests/bud02_memory_attribution/](CMakeLists.txt)（零修改 `engine/`、`tools/`、根 `CMakeLists.txt`、`docs/`、`specs/`，未执行 git）；真实链接 `nova_foundation`、`nova_scene`、`nova_asset`、`nova_diagnostics`、`nova_renderer_2d`、`nova_ui`（锁定 RmlUi 6.1 `rmlui-58c75153`，`RMLUI_FONT_ENGINE=none/SVG=OFF/LOTTIE=OFF`）与 `nova_rhi_{vulkan,webgl2}`；隔离工具链 `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`（MinGW GCC `15.1.0`、Emscripten `3.1.41-git 71634e03`、CMake `3.27.0-rc4`、Ninja `1.13.2`、Vulkan SDK `1.4.363.1`、VMA `3.0.1` SHA-256 `087975b663fb5e5c0fd0ff9aac7f9fd5a0fada72f8d1f65b6bd8fcfd3a388359`、Python `3.11.0`、Pillow `10.4.0`）；隔离 `EM_CACHE=C:/AA/.temp/NovaEngine/spec009_bud02/em_cache`；自有 C++ 编译开关 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。 |
| 环境 | Windows x64；GPU：NVIDIA GeForce RTX 2070，驱动 `621.24`（Vulkan 1.3 + `VK_EXT_memory_budget`）；浏览器：Headless Chrome `158.0.8127.108`，WebGL 2.0（OpenGL ES 3.0 Chromium），`ANGLE (NVIDIA, NVIDIA GeForce RTX 2070 (0x00001F02) Direct3D11 vs_5_0 ps_5_0, D3D11)`；独立 `--user-data-dir` 与 `port 0` 本地 HTTP。桌面实测仅覆盖 Windows Native 与桌面 Chrome WebGL2，**不外推**至移动/微信小游戏真机（Redmi Note 12 Turbo 整局驻留目标仍需真机另验）。 |
| 证据 | 归档目录 `C:/AA/.temp/NovaEngine/spec009_bud02/run-v0r10zgb/` 与汇总 `C:/AA/.temp/NovaEngine/spec009_bud02/summary.json`（含 `vk_report.json`、`gl_report.json`、`commands.json`、`chrome-command.json`、`browser_raw.json`、`vulkan_run.log`、`vk-{bundle_a,bundle_b,neg_a_after_oom,neg_b_after_retry}.png`、`gl-{bundle_a,bundle_b,neg_a_after_oom,neg_b_after_retry}.png` 及原始 `.rgba`）。 |
| 判定 | **通过（Windows Native RTX 2070 Vulkan 1.3 + Headless Chrome 158 WebGL2 双硬件 `BUD-02` 完整闭环）**。双端各 `114/114` 断言全过、`0` 失败；4 组 256×256 RGBA8 抓帧跨端 **`maxChannel=0, pixels=0`**；双端 RHI GPU 追踪字节在全部 6 个时间点逐字节一致（峰值 `12,127,272 B`）；Vulkan 1.3 `VK_EXT_memory_budget` 设备本地显存真实从 `4,849,664 B`（`T0`）攀升至 `18,583,552 B`（`T3`）并于 `T5` 精确回落至 `4,849,664 B`，VMA 分配数 `19 -> 22 -> 26 -> 23 -> 0` 与 RHI 活纹理+缓冲数 1:1 对齐；WebGL2 不可读驱动显存与 OS 私有内存严格输出 JSON `null` + `unavailable_reason` 且 6 项缺项填零故障注入全部被拒；低预算耗尽反例双端保护旧包可渲染可交互、回收 `524,288 B` 后同上限重试成功且退出 `managedLive=0 / gpuLive=0 / leaks=0`。 |
| 复核 | 复现命令见 §1；待 `@vpool-1` 独立复核。 |

---

## 1. 复现命令

在 `C:/AA/tools/GameEngine` 下使用 PowerShell 执行（全部临时构建、隔离 `EM_CACHE`、Chrome profile 与日志均位于 `C:/AA/.temp/NovaEngine/spec009_bud02/`）：

```powershell
$env:PATH = (($env:PATH -split ';' | Where-Object { $_ -notmatch '^F:' }) -join ';')
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:PYTHONDONTWRITEBYTECODE = '1'
python -B tests/bud02_memory_attribution/verify.py --output C:/AA/.temp/NovaEngine/spec009_bud02
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

---

## 2. 构建产物与 ADR-0012 纯度审计

- 自有 C++ 源码（`bud02_alloc_ledger.hpp`、`bud02_suite.hpp`、`bud02_vulkan_main.cpp`、`bud02_webgl2_main.cpp`）：静态扫描 `0` 处 `std::` 或 STL 容器头文件；双端 `-H -fsyntax-only` 验证 `bud02_suite.hpp` 零泄漏 Win32/Vulkan/VMA/Emscripten/RmlUi 头文件；`nm -C` / `llvm-nm -C` 验证自有目标文件零 STL 容器符号。
- 链接产物与真实引擎归档（`libnova_scene.a`、`libnova_asset.a`、`libnova_diagnostics.a`、`libnova_renderer_2d.a`、`libnova_ui.a`、`librmlui.a`、`libnova_rhi.a`、`libnova_rhi_{vulkan,webgl2}.a`）：
  - Windows Native `bud02_memory_attribution.exe`：`5,234,018 B`，SHA-256 `87e8e46816fd513020767173e9e24e66516e0c177ea9c90804c6b791ac2e83b4`，`bud02.map` SHA-256 `1a372f2153ad1df8...`。
  - Emscripten WebGL2 `bud02_memory_attribution.wasm`：`1,520,652 B`，SHA-256 `259977adb50f268b0a50fb12952cee7a0a58a1bf6848a4d7895f3217587a5dd0`，`bud02.map` SHA-256 `1a597f1a511425df...`。

---

## 3. 同时间轴 6 阶段全进程内存归因实测

### 3.1 Windows Native x64 — RTX 2070 Vulkan 1.3（`--validation`，`checks=114, failures=0`）

| 阶段 | 时间戳 Δ (`ms`) | 受管 CPU 总活 (`B`) | Core / Scene / Render / UI (`B`) | Asset (`A / B / Staging`) (`B`) | RHI GPU 追踪 (`B`) | VMA 分配 / 块 | 设备本地 VRAM 用量 (`B`) | Win32 `PrivateUsage` (`B`) | 第三方/未托管 (`Private - Managed`) (`B`) | WASM / JS Heap / VMA 对齐字节 |
| --- | ---: | ---: | --- | --- | ---: | --- | ---: | ---: | ---: | --- |
| `T0_Boot` | `0.0` | `0` | `0 / 0 / 0 / 0` | `0 (0 / 0 / 0)` | `0` | `null` | `4,849,664` | `21,086,208` | `21,086,208` | `null` |
| `T1_EmptyScene` | `302.2` | `12,789,656` | `4,126,736 / 78,848 / 4,637,776 / 3,946,296` | `0 (0 / 0 / 0)` | `2,689,456` | `19 / 19` | `9,015,296` | `85,549,056` | `72,759,400` | `null` |
| `T2_BundleALoaded` | `790.3` | `14,139,552` | `4,126,736 / 78,848 / 4,638,096 / 3,948,528` | `1,347,344 (1,347,344 / 0 / 0)` | `5,835,812` | `22 / 22` | `12,226,560` | `93,839,360` | `79,699,808` | `null` |
| `T3_DualBundlePeak_AplusB` | `1,149.5` | `16,730,320` | `4,126,736 / 78,848 / 4,638,096 / 3,948,528` | `3,938,112 (1,347,632 / 2,492,176 / 98,304)` | `12,127,272` | `26 / 26` | `18,583,552` | `104,968,192` | `88,237,872` | `null` |
| `T4_BundleARetired` | `1,483.6` | `15,284,384` | `4,126,736 / 78,848 / 4,638,096 / 3,948,528` | `2,492,176 (0 / 2,492,176 / 0)` | `8,981,436` | `23 / 23` | `15,372,288` | `103,387,136` | `88,102,752` | `null` |
| `T5_Shutdown` | `7,408.6` | `0` | `0 / 0 / 0 / 0` | `0 (0 / 0 / 0)` | `0` | `0 / 0` | `4,849,664` | `61,984,768` | `61,984,768` | `null` |

- 全程同时点峰值（非分域峰值相加）：受管 CPU 全局同时点峰值 `18,906,560 B`；`Asset` 同时点峰值 **`6,035,264 B` < 独立子域峰值之和 `6,193,152 B`**（差额 `157,888 B`，与独立 `SimultaneousPeakOracle` 逐字节相等）。
- 硬件显存预算与容量（`VK_EXT_memory_budget`）：`device_local_vram_budget_bytes = 7,809,138,688 B`、`device_local_vram_capacity_bytes = 8,619,294,720 B`；`T5_Shutdown` 回落至与 `T0_Boot` 完全一致的 `4,849,664 B`。
- Win32 `WorkingSetSize`：`28,921,856 B`（`T0`）→ `92,471,296 B`（`T3`，`PeakWorkingSetSize = 96,534,528 B`）→ `64,290,816 B`（`T5`）。
- Vulkan 验证层诊断（两轮会话均洁净）：
  - `session=0`: `adapter=NVIDIA GeForce RTX 2070 errors=0 warnings=0 hazards=0 allocations=0 blocks=0 pipelines=2 barriers=39`
  - `session=1`: `adapter=NVIDIA GeForce RTX 2070 errors=0 warnings=0 hazards=0 allocations=0 blocks=0 pipelines=2 barriers=31`

### 3.2 Headless Chrome 158 — WebGL2（ANGLE D3D11 RTX 2070，`checks=114, failures=0`）

| 阶段 | 时间戳 Δ (`ms`) | 受管 CPU 总活 (`B`) | Core / Scene / Render / UI (`B`) | Asset (`A / B / Staging`) (`B`) | RHI GPU 追踪 (`B`) | 驱动 VRAM / VMA | WASM 线性内存 (`B`) | WASM 未托管 (`WASM - Managed`) (`B`) | Chrome JS Heap Used (`B`) | OS `WorkingSet` / `PrivateUsage` |
| --- | ---: | ---: | --- | --- | ---: | --- | ---: | ---: | ---: | --- |
| `T0_Boot` | `0.0` | `0` | `0 / 0 / 0 / 0` | `0 (0 / 0 / 0)` | `0` | `null` | `67,108,864` | `67,108,864` | `1,766,309` | `null` |
| `T1_EmptyScene` | `659.9` | `12,609,976` | `4,126,736 / 78,848 / 4,563,376 / 3,841,016` | `0 (0 / 0 / 0)` | `2,689,456` | `null` | `67,108,864` | `54,498,888` | `2,204,007` | `null` |
| `T2_BundleALoaded` | `723.4` | `13,957,512` | `4,126,736 / 78,848 / 4,563,696 / 3,843,248` | `1,344,984 (1,344,984 / 0 / 0)` | `5,835,812` | `null` | `67,108,864` | `53,151,352` | `2,242,459` | `null` |
| `T3_DualBundlePeak_AplusB` | `754.3` | `16,545,896` | `4,126,736 / 78,848 / 4,563,696 / 3,843,248` | `3,933,368 (1,345,248 / 2,489,816 / 98,304)` | `12,127,272` | `null` | `67,108,864` | `50,562,968` | `2,256,315` | `null` |
| `T4_BundleARetired` | `767.5` | `15,102,344` | `4,126,736 / 78,848 / 4,563,696 / 3,843,248` | `2,489,816 (0 / 2,489,816 / 0)` | `8,981,436` | `null` | `67,108,864` | `52,006,520` | `2,264,263` | `null` |
| `T5_Shutdown` | `774.1` | `0` | `0 / 0 / 0 / 0` | `0 (0 / 0 / 0)` | `0` | `null` | `67,108,864` | `67,108,864` | `2,285,115` | `null` |

- 全程同时点峰值：受管 CPU 全局峰值 `22,916,440 B`；`Asset` 同时点峰值 **`6,030,520 B` < 独立子域峰值之和 `6,188,432 B`**（差额 `157,912 B`）。
- 浏览器与 WebGL2 硬件实测遥测：`texImage2DCalls=49`、`bufferDataCalls=57`、`drawCalls=24`、`glError=0`、`lost=false`；6 个采样点 `rhi_tracked_total_bytes` 与 Vulkan 1.3 逐字节完全一致。

---

## 4. 反例验证结果

### 4.1 反例一：低预算耗尽保护旧包 Bundle A 可玩（可渲染 + 可交互）与同上限重试恢复

| 指标 | Windows Vulkan 1.3 | Chrome 158 WebGL2 |
| --- | ---: | ---: |
| 固定 `Asset` 预算上限 (`fixed_budget_cap_bytes`) | `4,102,240 B` | `4,097,488 B` |
| OOM 前 Bundle A 占域（含 512 KiB 闲置缓存） | `1,872,208 B` | `1,869,816 B` |
| OOM 前 Bundle A GPU 追踪字节 | `3,735,636 B` | `3,735,636 B` |
| 首次加载 Bundle B 结果 | 拒载 `OutOfMemory (19)`，`budgetFailures=1`，`failureRecords=1` | 拒载 `OutOfMemory (19)`，`budgetFailures=1`，`failureRecords=1` |
| 回滚后 `BundleB` / `Staging` / GPU 活跃字节 | `0 B` / `0 B` / `3,735,636 B`（零候选泄漏） | `0 B` / `0 B` / `3,735,636 B`（零候选泄漏） |
| 旧包 Bundle A 可玩性验证 | 仍活跃（`game.alpha`）、`SceneWorld` 步进通过、RmlUi `#btn_step` 点击命中、GPU 实绘与正常 `bundle_a` **`0 px` 差** | 仍活跃（`game.alpha`）、`SceneWorld` 步进通过、RmlUi `#btn_step` 点击命中、GPU 实绘与正常 `bundle_a` **`0 px` 差** |
| `MemoryPressureController` 回收 | `Hard (2) -> Normal (0)`，`reclaimed_now_bytes = 524,288 B`，Bundle A 降至 `1,347,664 B` | `Hard (2) -> Normal (0)`，`reclaimed_now_bytes = 524,288 B`，Bundle A 降至 `1,345,304 B` |
| 同预算上限重试 Bundle B | 成功（`retry_peak_asset = 4,017,232 B <= 4,102,240 B`），GPU 实绘与正常 `bundle_b` **`0 px` 差** | 成功（`retry_peak_asset = 4,012,512 B <= 4,097,488 B`），GPU 实绘与正常 `bundle_b` **`0 px` 差** |
| 退出清理 | `managedLive=0`、`gpuLive=0`、`leaks=0`、`tagsBalanced=true`、`deviceClean=true` | `managedLive=0`、`gpuLive=0`、`leaks=0`、`tagsBalanced=true`、`deviceClean=true` |

### 4.2 反例二：缺项拒填零守卫与跨端像素一致性

- **缺项拒填零守卫（6 项故障注入全拦截）**：
  - 真实双端 JSON 报告全部不可采集项（WebGL2 的 `device_local_vram_*`、`vma_*`、`working_set_bytes`、`private_usage_bytes`、`peak_working_set_bytes`、`third_party_unmanaged_os_private_*`；Vulkan 的 `wasm_linear_memory_bytes`、`js_heap_*`、`vma_internal_aligned_bytes` 及 `T0_Boot` 未初始化 VMA 计数）均严格输出 JSON `null` 并附非空 `*_unavailable_reason`。
  - 合成注入测试将 `webgl2.device_local_vram_usage_bytes`、`webgl2.private_usage_bytes`、`webgl2.vma_allocation_count`、`vulkan.wasm_linear_memory_bytes`、`vulkan.vma_internal_aligned_bytes` 篡改为 `0`，以及清空 `unavailable_reason` 共 6 项，均被 `validate_missing_counter_never_zero_rules` 严格拒绝。
- **跨端像素一致性（4 组 256×256 RGBA8 回读）**：
  - `vk_vs_gl_bundle_a`：`maxChannel=0, pixels=0`
  - `vk_vs_gl_bundle_b`：`maxChannel=0, pixels=0`
  - `vk_vs_gl_neg_a_after_oom`：`maxChannel=0, pixels=0`（且 `vk_a_vs_neg_a` 为 `0 px`）
  - `vk_vs_gl_neg_b_after_retry`：`maxChannel=0, pixels=0`（且 `vk_b_vs_neg_b` 为 `0 px`）
  - `vk_bundle_a_vs_bundle_b`：`maxChannel=231, pixels=14,696`（确认两包渲染画面显著可区分）。

---

## 5. 仓级门禁与缺口说明

- `python -B scripts/check_docs.py`：`OK 147 documents, 7 PRDs, 19 ADRs, 7 specs, 42 requirements, 42 scenarios, 42 tasks, 12 experiments, 435 execution units`。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：**`54/54 OK`**。
- **诚实缺口**：
  1. `VulkanDiagnostics` 当前公开 VMA 活分配数（`allocations`）与内存块数（`memoryBlocks`），未直接暴露 `VmaTotalStatistics::allocationBytes`（含驱动对齐填充）；本套件遵循不改 `engine/` 与缺项拒填零原则，在 `vma_internal_aligned_bytes` 诚实标注 `null` + 原因，并同时提供精确的 `rhi_tracked_total_bytes` 与真实硬件驱动级 `VK_EXT_memory_budget`（`device_local_vram_usage_bytes` / `budget_bytes`）。
  2. 浏览器沙盒下的 WebGL2 无法直接读取 OS 级 `PrivateUsage` 与驱动私有显存，报告诚实标注 `null` + 原因；移动真机（Redmi Note 12 Turbo 8 GB / 微信小游戏）整局空场景 `< 40 MB` 与峰值 `< 220 MB` 验收仍需在真机实测闭环，不得由桌面数据外推。
