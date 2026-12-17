# 2D 核心全链路长稳、连续重开、零内存增长与故障恢复压测实证

本套件位于 `tests/soak_2d_lifecycle/`，严格遵守 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL 规范，无任何引擎子系统 Mock，直接链接 14 个自有核心静态库（`nova_foundation`、`nova_platform_core`、`nova_jobs`、`nova_kernel`、`nova_scene`、`nova_rhi`、`nova_camera_2d`、`nova_input`、`nova_asset`、`nova_animation`、`nova_vfx`、`nova_save`、`nova_localization`、`nova_diagnostics`），覆盖工业级可靠性审计第四阶段的长稳确定性、连续重开零增长与设备/存档故障恢复实证。

## 验证环境与命令

- **日期**：2026-12-15
- **工具链**（`NOVA_TOOLCHAIN_ROOT=C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`）：
  - Native x64：`g++.EXE (GCC) 15.1.0`
  - Emscripten wasm32：`emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`
  - Node.js：`v26.8.1`
  - CMake / Ninja：`cmake 3.27.0-rc4`、`ninja 1.13.2`
  - Python：`3.11.0`
- **隔离输出与独立 `EM_CACHE`**：`C:/AA/.temp/NovaEngine/p0-soak-lifecycle/`（含 `summary.json`、`sanitizer_selfcheck.json`、`em_cache/` 与四档构建/运行日志）

复现命令：

```powershell
python -B tests/soak_2d_lifecycle/verify.py --output C:/AA/.temp/NovaEngine/p0-soak-lifecycle
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 静态合规与消毒器活性自检

- **ADR-0012 零 STL 静态审计**：3 个自有 C++20 文件（`soak_harness.hpp`、`soak_driver.cpp`、`sanitizer_probe.cpp`）0 违规，含负例自检通过。
- **公共头独立编译**：`soak_harness.hpp` 在 `g++` 与 `em++`（`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`）下均独立编译通过。
- **二进制与链接边界**：
  - 4 档 `.map` 零禁止依赖（无窗口/图形驱动/音频/脚本/UI/第三方物理库泄漏）；
  - `native_release`：`nm -C soak_driver.cpp.obj` 0 禁用 STL 符号，PE 导入严格仅 `kernel32.dll` + `msvcrt.dll`；
  - `wasm32_release`：WebAssembly 模块导入仅包含 8 个最小 WASI/Emscripten 运行时原语。
- **消毒器活性自检**（`sanitizer_probe.cpp`）：
  - `emscripten_wasm32` UBSan：`LIVE`（有符号溢出探针 `exit=1`，干净探针 `exit=0`）；
  - `emscripten_wasm32` ASan：`LIVE`（堆越界探针 `exit=1`，干净探针 `exit=0`）；
  - `emscripten_wasm32` LSan：`LIVE`（128 B 刻意泄漏探针 `exit=1`，`LeakSanitizer: detected memory leaks`）；
  - `mingw_x64` ASan/UBSan：`UNAVAILABLE`（Windows MinGW w64devkit 无 `-lasan`/`-lubsan`，如实记录）。

## 四档全量实测汇总

全部 4 档（Native Release、WASM Release、WASM UBSan、WASM ASan+LSan）均退出 0，**336,638 项断言 0 失败、0 泄漏、0 消毒器诊断**，跨端世界状态 SHA-256 逐位一致：

| 构建档位 | 编译耗时 (s) | 运行耗时 (s) | S1 峰值 (B) | S2 稳态 R20→R100 (B) | S2 增长 Δ (B / blocks) | S3 峰值 (B) | 总体 SHA-256 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `native_release` | 87.641 | 0.906 | 1,430,240 | 1,416,464 → 1,416,464 | `0 / 0` | 671,504 | `28617268cbf2b2b6...` |
| `wasm32_release` | 151.641 | 1.343 | 1,353,496 | 1,354,632 → 1,354,632 | `0 / 0` | 643,224 | `28617268cbf2b2b6...` |
| `wasm32_ubsan` | 165.906 | 1.328 | 1,353,496 | 1,354,632 → 1,354,632 | `0 / 0` | 643,224 | `28617268cbf2b2b6...` |
| `wasm32_asan` | 168.469 | 11.921 | 1,353,496 | 1,354,632 → 1,354,632 | `0 / 0` | 643,224 | `28617268cbf2b2b6...` |

完整跨端逐位一致摘要：

- **Overall SHA-256**：`28617268cbf2b2b6ac8e6a97d4614ab505b39ba6fba3d6a0f55d7fcec21e0a49`
- **S1 SHA-256**：`4cf80ef1ba50cfabbad9a1bdde7c353937f534384471eaaa86ae593287b3d082`
- **S2 SHA-256**：`d8d3ea0bc20c6786e97584f7980601e57f5e94ab51c3f576aeef80d576da5ac4`
- **S3 SHA-256**：`a16b6acc3259283fc6e69f9585737fdb8b9ecb5094e99d2e7ca56f3bdb7935f4`

## 场景实证详情

### S1 — 长局确定性运行（10,000 Fixed Ticks）

由真实 `EngineApp` + `pal::HeadlessHost` + `IPlugin` 连续推进 10,000 个 60 Hz 固定步，联动 `SceneWorld`/`Timeline`、`InputRouter`、`AnimationSystem`/`ClockBank`/`TweenScheduler`/`PropertyMixer`、`VfxSystem`、`AssetManager`/`Hydration`/`NullDevice`、`SaveManager`、`LocalizationServer` 与 `DiagnosticsServer`/`CpuProfiler`：

- 固定步：`ticks=10,000`
- 实体生命周期：`spawns=2,526`、`destroys=2,495`、`final_alive=33`
- 动画标记确认：`markers=500`
- 输入边沿与焦点丢失复位：`input_edges=21`
- 粒子发射/提取/回收：`vfx_extracted=8,592`、`vfx_recycles=50`
- 周期异步存档快照与校验：`snapshots=20`
- 纹理重载与水合更新：`tex_reloads=10`
- 退出泄漏：`live=0 B`、`active_blocks=0`、4 档 SHA-256 完全一致。

### S2 — 100 轮连续重开、暂停/恢复、切场景与零内存增长

连续执行 100 轮完整生命周期（启动 → 运行 100 步 → 暂停/抗追帧恢复 → `BundleRuntime` 切场景 A→B + 局部纹理重载 + `LocalizationServer` 双语切换/事务回滚/坏表拒载 → 持久化 A/B 存档检查点 → 完整销毁重开），累计 `total_ticks=10,100`、`scene_switches=100`、`locale_switches=200`、`locale_rollbacks=100`。

每 10 轮采样 `MemoryAccounting` 全 9 域活跃字节与槽位（Native x64 稳态曲线，WASM32 结构完全同形，稳态恒定 `1,354,632 B / 180 blocks`、后端 `4,752 B / 6 blocks`）：

| 轮次 | 轮内总字节 (B) | 活跃块数 | 销毁后残余 (B, 仅持久后端) | Scene | Asset | Anim | VFX | Save | Backend | Loc | Input | RHI |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| R10 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |
| R20 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |
| R30 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |
| R40 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |
| R50 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |
| R60 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |
| R70 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |
| R80 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |
| R90 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |
| R100 | 1,416,464 | 180 | 5,392 | 34,632 | 121,624 | 8,320 | 8,368 | 20,592 | 5,392 | 202,704 | 862,640 | 152,192 |

- **零增长断言**：第 20 轮至第 100 轮全 9 域 `delta_steady_bytes == 0`、`delta_steady_blocks == 0`，退出释放持久后端后 `exit_live_bytes == 0`。

### S3 — 设备重建、存档 v1→v2 迁移与损坏档拒载

- **资产水合设备重建（S3-A）**：运行中注入 2 次 `Hydration::Rebuild`（第 1 次伴随 `NullDevice::SimulateDeviceLost` + `GpuTimestampCorrelator::OnDeviceLost`，第 2 次活设备重建 `dev2→dev3` 并校验 `dev2` 归零），拦截 1 张跨代旧 GPU `UploadTicket`，重建后继续运行至 200 步与无故障对照组玩法/动画/VFX 摘要逐位一致（`rebuild_parity=1`）。
- **存档 v1→v2 迁移（S3-B）**：Desktop A/B 与 Browser IndexedDB 双后端冷重启后执行 `v1→v2` 确定性迁移与 v2 校验均通过（`desktop_v1_v2=1`、`browser_v1_v2=1`），注入失败迁移器隔离返回 `MigrationFailed` 不污染活态与存储（`failed_mig_isolated=1`）。
- **损坏档拒载与崩溃恢复（S3-C）**：5 类恶意/损坏包（坏魔数、载荷位翻转、截断头、未来版本 `v99`、超限包）全部拒载（`corrupt_rejected=5`）；单槽损坏触发 A/B 备份回退（`backup_fallback=1`）；双槽全损拒载且活世界状态零污染（`unrecoverable_live_intact=1`）；Desktop + Browser 4 处写/提交崩溃故障点冷重启原子恢复（`crash_faults_recovered=4`）；退出 `exit_live_bytes=0`。

## 仓级文档与脚本门禁

- `python -B scripts/check_docs.py`：`OK 125 documents, 7 PRDs, 15 ADRs, 6 specs, 36 requirements, 36 scenarios, 36 tasks, 12 experiments, 410 execution units`（exit 0）。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：`Ran 48 tests in 23.488s — OK`（48/48，exit 0）。
- 未发现越界引擎缺陷；本轮严格仅新增 `tests/soak_2d_lifecycle/` 目录下文件。
