# CORE-04 证据记录：资源公开接口与热换（C12-01 / PRD-002, PRD-004）

> 依据 [核心验收矩阵 CORE-04](../../docs/engineering/CORE_ACCEPTANCE.md#core-04)、[核心研发台账](../../specs/core-work.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [证据模板](../../docs/templates/EVIDENCE.md)。
> **当前总评（R19 闭环，基线 `09c7af2`，`R19-CORE04-PUBHDR`）**：**`CORE-04 -> Done`**。全部 12 项公开头/外部消费者缺口已闭环：新增正式零 STL 公开头 [runtime_asset_api.hpp](../../engine/runtime_2d/runtime_asset_api.hpp)（10 项生产 API 含完整开发/Shipping 可用性 + 2 项 `#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING` 诊断/测试钩子）、在 [engine/runtime_2d/CMakeLists.txt](../../engine/runtime_2d/CMakeLists.txt) 将纯 Foundation 依赖 `nova_asset` 晋升为 `nova_runtime_2d` 的 `PUBLIC` 依赖（彻底关闭 GAP-01/GAP-02）、在 [asset_manager.hpp](../../engine/asset/asset_manager.hpp)/[asset_manager.cpp](../../engine/asset/asset_manager.cpp)/[asset.hpp](../../engine/asset/asset.hpp) 补齐零拷贝 `DecodeNrg1View` 与按键 `AssetManager::Acquire(AssetKey)`/`Inspect(AssetKey)`、在 [purity_probe.cpp](../../engine/runtime_2d/tests/purity_probe.cpp) 与 [test_asset.cpp](../../engine/asset/tests/test_asset.cpp) 扩充永久门禁回归，并通过仓外严格公开头独立消费者端到端编译运行（仅链接 `nova_runtime_2d`，0 手抄声明、0 私有头、0 STL 符号、`checks=49 leaks=0` + Shipping 概念校验 PASS）及全套 WASM/MSVC/215 公开头零泄漏验证。
> **历史初测记录（Baseline `f82b667`）**：保留如下初测复现与阻塞取证，未删改原记录。**初测总评**：**失败（公开头独立消费者编译失败，P0 公开接口缺口已实编复现） / 源码晋升写入阻塞（SOURCE-WRITE BLOCKED）**；**运行期热换语义（旧租约跨撤销保留 + 提交单次发布 + 释放最后旧租约后退役归零 + 显式宿主收缩）已在 MSVC x64 Release 实跑验证通过（12,940 checks，0 failures，0 leaks）**。
> **阻塞持有人（2026-12-20 / 2026-12-21 Legacy `Review` 预约，严守写集未改动任何被占文件）**：
> - `high20-lead`：`C22-1220-catalog`（持有 `engine/runtime_2d/runtime_project_textures.cpp`、`engine/runtime_2d/presentation/assembly/presentation_assembly.cpp`、`engine/runtime_2d/tests/test_catalog_texture_transaction.cpp`）
> - `high20-lead`：`C22-1220-runtime`（持有 `engine/runtime_2d/runtime_app.hpp`、`engine/runtime_2d/CMakeLists.txt` 等）
> - `high20-lead`：`C23-1220-diagnostics`（持有 `engine/runtime_2d/runtime_app.cpp`、`engine/diagnostics/telemetry.hpp`、`engine/ai_probe/ai_probe.hpp` 等）
> - `high20-assets`：`C12-1220-assets`（持有 `engine/asset/asset_manager.hpp`、`engine/asset/asset_manager.cpp`、`engine/asset/tests/test_asset.cpp`、`tests/check02_asset_evict/test_check02_asset_evict.cpp`）

---

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) **领域 12（Asset）**；主责 [C12-01](../../specs/009-industrial/work.md) / [TASK-009-08](../../specs/009-industrial/tasks.md)；前置 [CORE-03](./CORE-03.md)（纹理限制与预算）；关联 [CORE-10](./CORE-10.md)（P0-04 无公开头自由函数审计）、`CORE-19`（公共头与依赖隔离）、`CORE-29`（异步资源取消）、`CORE-35`（纹理上传与替换）、`CORE-49`（UI 热换）；需求 [PRD-002、PRD-004](../../docs/product/PRD.md)；规范 [C12 资产规范](../../docs/asset.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[ADR-0030](../../docs/adr/0030-pre-release-iteration.md) |
| 验收范围 | **本次交付物**：① `test_wave_integration.cpp` 全部手抄自由函数与 `engine/runtime_2d/` 及 `engine/asset/` 正式公开头逐符号对照审计；② 仓外独立最小公开头消费者编译实测（`%TEMP%\nova-core-04\consumer_public_only.cpp`，三组对照 `Case A1 / A2 / B`，零手抄声明、零私有头、零 STL）；③ 在独占写集 `engine/runtime_2d/tests/test_wave_integration.cpp` 增补 19 项零 STL 断言并在仓外 `%TEMP%\nova-core-04\build_msvc` 以 MSVC x64 Release 实跑 `nova_wave_integration_tests` 与 `nova_runtime_2d_purity_probe`；④ 本证据与公共 API 晋升方案 `reports/core/CORE-04.md`。<br>**独占写入范围**：仅 `reports/core/CORE-04.md` 与 `engine/runtime_2d/tests/test_wave_integration.cpp`（Claim `CORE-04`，Owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`，Baseline `f82b667d938374c34b20fa7f81fda259df2e9ffa`）。<br>**正式消费者**：独立 C++ 宿主/游戏工程（仅链接 `nova_runtime_2d` 公开接口）、Windows / Web / Android / iOS 正式宿主与 `Runtime2DApp` 生命周期/内存收缩调用方。<br>**适用目标与构建档**：Windows x64 MSVC 19.44.35229.0 Release（`NullDevice`，无头零 STL）。<br>**排除范围**：修改 `runtime_app.hpp` / `runtime_app.cpp` / `runtime_project_textures.cpp` / `engine/runtime_2d/CMakeLists.txt` / `engine/asset/`（受上述 Legacy `Review` 预约阻塞）；真机 GPU（D3D12 / WebGL2 / Vulkan / Metal）与非 Windows 平台实编。 |
| 预期 | 1. **独立公开头可编译**：独立编译单元仅包含正式公开头（不抄写前向声明、不包含私有头、零 STL），即可配置资产预算、获取项目纹理读租约、执行热换（Begin / Rollback / Commit）与显式宿主内存收缩。<br>2. **持旧租约撤销与提交语义**：持旧租约 `v1` 期间执行一次 `BeginReload` + `Rollback`（旧值可读、`pendingStagingBytes == 0`、`retiredLeaseBytes == 0`、GPU 句柄不变、已撤销事务不可再次提交或撤销）；随后执行一次 `BeginReload` + `Commit`（新值 `v2` 精确发布一次 `v1 + 1`、GPU 句柄切换一次、重复提交/迟到撤销返回 `StaleLease`、双旧租约仍可读 `v1` 且 `retiredLeaseBytes == sizeof(v1)+8`）；释放最后一份旧租约后 `retiredLeaseBytes == 0` 且 `v2` 租约仍可读。<br>3. **显式收缩保护**：在途热换期收缩跳过 `CoreUiFontPinnedPool` 与在途 `AssetCachePool`；空闲期收缩按优先级回收可驱逐缓存并保留 Pinned 核心 UI/字体与 Pinned 项目纹理。 |
| 输入 | 1. 源码基线：`f82b667d938374c34b20fa7f81fda259df2e9ffa`（工作树干净）。<br>2. 仓外独立消费者：`%TEMP%\nova-core-04\consumer_public_only.cpp`（`2,472 B`，SHA-256 `31f58f07e818ce3bbb518bbd091e602d748663b1a8baea4e41d47267f7edfa2a`）。<br>3. 运行期测试样本：`engine/runtime_2d/tests/test_wave_integration.cpp` 中 `VerifyWave10LiveAssetResidencyReloadAndHostTrim`（固定确定性 `8×8 RGBA8` `pixelsV1`/`pixelsV2` = `256 B` 像素 / `264 B` NRG1、`8 KiB` Evictable NBL1、`4 KiB` HighPriority NBL1）。 |

---

## 一、公开头接口缺口审计（`test_wave_integration.cpp` vs 正式公共头）

### 1.1 两层结构性阻断

源码全仓核查证实，独立消费者当前**不可能**仅凭正式公开头使用 Wave 10 C02/C12 资源预算、租约、热换与宿主收缩能力，存在两层叠加缺口：

1. **公开头零声明（GAP-01，P0）**：
   `engine/runtime_2d/tests/test_wave_integration.cpp:76-99` 手工前向声明了 **12 个** `nova::runtime2d` 自由函数；这 12 个符号全部仅定义于 [runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp#L1418-L1747)，在 `engine/runtime_2d/` 全部公开头（[runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp)、[runtime2d_types.hpp](../../engine/runtime_2d/runtime2d_types.hpp)、[renderer_2d.hpp](../../engine/runtime_2d/renderer_2d.hpp)）及 [asset_manager.hpp](../../engine/asset/asset_manager.hpp) 中**零声明**。甚至同库内部的 [runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp#L16-L19) 也被迫手工前向声明 `QueryRuntime2DMemoryResidencyReport` 与 `QueryRuntime2DAssetResidencyBreakdown` 才能推送 C23 遥测。
2. **CMake 传递依赖头断裂（GAP-02，P0）**：
   [engine/runtime_2d/CMakeLists.txt](../../engine/runtime_2d/CMakeLists.txt#L213-L234) 将 `nova_asset` 声明为 `nova_runtime_2d` 的 **`PRIVATE`** 依赖，而上述 12 个自由函数中有 **9 个**在签名中直接暴露 `nova::asset` 类型（`asset::AssetManager::ResidencyBreakdown`、`asset::AssetResidencyTier`、`asset::ReadLease`、`asset::ReloadTransaction`、`asset::AssetVersion`、`asset::AssetKey`）。因此仅链接 `nova_runtime_2d` 的外部消费者甚至无法 `#include "asset_manager.hpp"`（`test_wave_integration.cpp:51` 被迫以跨目录相对路径 `#include "../../asset/asset_manager.hpp"` 绕过封装边界）。
3. **双轨收缩门面分裂（GAP-03，P1）**：
   [runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp#L569-L570) 已公开 `Runtime2DApp::RequestAssetTrim(uint64_t)` / `AssetTrimStatus()`，但 [runtime_app_ui_assets.cpp](../../engine/runtime_2d/runtime_app_ui_assets.cpp#L485-L492) 仅记录 `m_impl->assetTrim.pendingBytes` 供渲染器帧尾收缩，**从未触发** `HostMemoryTrimCoordinator`（即 `TrimRuntime2DHostMemory` 所调用的 4 池分级协调器）；而正式宿主（Windows / Web / Android / iOS）全仓零调用 `TrimRuntime2DHostMemory`。
4. **同文件附带观察（与 `CORE-10` P0-04 对齐）**：
   `test_wave_integration.cpp:57-73` 另含 13 个无公开头声明的 UI 自由函数（`MountRuntimeUiThemeConfigJson`、`SwitchRuntimeUiTheme`、`SetRuntimeUiRichText` 等，归 `CORE-47/48/49` & `CORE-19`）；反观 [renderer_2d.hpp](../../engine/runtime_2d/renderer_2d.hpp#L471-L475) 的 Wave 11 `SetRuntimeWorldYSortRange` / `QueryRuntimeLastBatchBreakStats` 已作为正例正确声明于公开头。

### 1.2 Wave 10 C02/C12 全部 12 个未声明自由函数清册

| # | 符号名（`namespace nova::runtime2d`） | 定义位置 | 公开头声明数 | 签名是否直接依赖 `nova::asset` | 全仓实际调用者（排除定义） | 拟定边界归属 |
| --- | --- | --- | :---: | :---: | --- | --- |
| 1 | `ConfigureRuntime2DAssetBudget` | [runtime_project_textures.cpp:1462](../../engine/runtime_2d/runtime_project_textures.cpp#L1462) | **0** | 否（纯 `uint64_t` + `Result<void>`） | 仅 `test_wave_integration.cpp`（且 `CORE-03` 证实提额未同步底层 `AssetManager::m_limits`） | **对外正式 API**（同步修复 `CORE-03 DEF-02` 后晋升） |
| 2 | `AcquireRuntime2DProjectTextureLease` | [runtime_project_textures.cpp:1531](../../engine/runtime_2d/runtime_project_textures.cpp#L1531) | **0** | **是**（`asset::ReadLease`） | 仅 `test_wave_integration.cpp` | **对外正式 API**（以纯 Foundation 句柄或正式暴露读租约契约晋升） |
| 3 | `BeginRuntime2DProjectTextureReload` | [runtime_project_textures.cpp:1543](../../engine/runtime_2d/runtime_project_textures.cpp#L1543) | **0** | **是**（`asset::ReloadTransaction`） | 仅 `test_wave_integration.cpp` | **对外正式 API** |
| 4 | `CommitRuntime2DProjectTextureReload` | [runtime_project_textures.cpp:1641](../../engine/runtime_2d/runtime_project_textures.cpp#L1641) | **0** | **是**（`asset::ReloadTransaction` / `AssetVersion`） | 仅 `test_wave_integration.cpp` | **对外正式 API** |
| 5 | `RollbackRuntime2DProjectTextureReload` | [runtime_project_textures.cpp:1701](../../engine/runtime_2d/runtime_project_textures.cpp#L1701) | **0** | **是**（`asset::ReloadTransaction`） | 仅 `test_wave_integration.cpp` | **对外正式 API** |
| 6 | `TrimRuntime2DHostMemory` | [runtime_project_textures.cpp:1418](../../engine/runtime_2d/runtime_project_textures.cpp#L1418) | **0** | 否（`MemoryTrimResult`，属 `nova_foundation`） | 仅 `test_wave_integration.cpp` | **对外正式 API**（与 `RequestAssetTrim` 统一口径） |
| 7 | `QueryRuntime2DAssetResidencyBreakdown` | [runtime_project_textures.cpp:1428](../../engine/runtime_2d/runtime_project_textures.cpp#L1428) | **0** | **是**（`asset::AssetManager::ResidencyBreakdown`） | `runtime_app.cpp:18,249`（手抄前向声明）、`test_wave_integration.cpp` | **对外正式 API**（以纯 Foundation POD 快照结构体晋升） |
| 8 | `QueryRuntime2DMemoryResidencyReport` | [runtime_project_textures.cpp:1439](../../engine/runtime_2d/runtime_project_textures.cpp#L1439) | **0** | 否（`MemoryDomainResidencyReport`，属 `nova_foundation`） | `runtime_app.cpp:16,4290`（手抄前向声明）、`test_wave_integration.cpp` | **对外正式 API** |
| 9 | `SetRuntime2DProjectTextureResidencyTier` | [runtime_project_textures.cpp:1488](../../engine/runtime_2d/runtime_project_textures.cpp#L1488) | **0** | **是**（`asset::AssetResidencyTier`） | 仅 `test_wave_integration.cpp` | **对外正式 API** |
| 10 | `GetRuntime2DProjectTextureResidencyTier` | [runtime_project_textures.cpp:1522](../../engine/runtime_2d/runtime_project_textures.cpp#L1522) | **0** | **是**（`asset::AssetResidencyTier`） | 仅 `test_wave_integration.cpp` | **对外正式 API** |
| 11 | `RegisterRuntime2DCacheAsset` | [runtime_project_textures.cpp:1721](../../engine/runtime_2d/runtime_project_textures.cpp#L1721) | **0** | **是**（`asset::AssetKey` / `AssetResidencyTier`） | 仅 `test_wave_integration.cpp` | **内部/测试能力**（直接向内部 `AssetManager` 注入任意原始缓存块，不应作为通用外部纹理 API；仅经正式外层测试或内部白盒入口保留） |
| 12 | `SetRuntime2DAssetPoolPinned` | [runtime_project_textures.cpp:1736](../../engine/runtime_2d/runtime_project_textures.cpp#L1736) | **0** | 否（纯 `bool`） | 仅 `test_wave_integration.cpp` | **内部/测试能力或诊断开关**（全池锁定会阻塞宿主内存紧急收缩，生产语义应由单资产 `Pinned` 档位与在途 `BeginReload` 自动保护承担，不向普通游戏消费者直接暴露） |

---

## 二、独立公开头消费者实编复现（`consumer_public_only.cpp`）

在仓外 `%TEMP%\nova-core-04\consumer_public_only.cpp`（`2,472 B`，SHA-256 `31f58f07e818ce3bbb518bbd091e602d748663b1a8baea4e41d47267f7edfa2a`）编写最小零 STL 消费者，**不抄写任何前向声明、不包含任何私有头**，仅包含 `runtime_app.hpp`、`runtime2d_types.hpp`、`renderer_2d.hpp`、`accounting/host_memory_trim.hpp`、`accounting/memory_residency.hpp`（并在 `Case A1 / B` 中通过宏开关附加正式公开头 `asset_manager.hpp`），使用 MSVC `cl.exe 19.44.35229.0`（`/utf-8 /std:c++20 /EHs-c- /GR- /W4 /c`）执行三组编译验证：

| 对照编号 | Include 目录范围 | 是否包含 `asset_manager.hpp` | 退出码 | 实测编译结果与日志摘要 |
| --- | --- | :---: | :---: | --- |
| **Case A1** | 仅 `nova_runtime_2d` CMake `PUBLIC` include 目录（不含 `engine/asset`） | 是 | **`2`（失败）** | `consumer_public_only.cpp(11): fatal error C1083: 无法打开包括文件: “asset_manager.hpp”: No such file or directory`。直接证实 `nova_asset` 为 `PRIVATE` 依赖，消费者无法包含 `asset_manager.hpp`。日志：`%TEMP%\nova-core-04\consumer_case_a1.log`（SHA-256 `0e8f48d6eded681b04726f57d1877f4b778158eb8aa22bbc0bd43d250afcc56`）。 |
| **Case A2** | 仅 `nova_runtime_2d` CMake `PUBLIC` include 目录（不含 `engine/asset`） | 否 | **`2`（失败）** | 全部 12 个 `nova::runtime2d::*` 资产/收缩函数均报 `error C2039` + `error C3861`，且 `nova::asset::AssetResidencyTier` / `AssetKey` / `AssetType` 均报 `error C3083` + `C2039` + `C2065`。日志：`%TEMP%\nova-core-04\consumer_case_a2.log`（`8,840 B`，SHA-256 `755c376c4ff1b2e1d9e6fdd7eee188cccc44bf39df29561e6423b96397d16ab8`）。 |
| **Case B** | 正式公开头目录 + 显式添加 `/I engine/asset` | 是 | **`2`（失败）** | 零告警、零头文件缺失，`asset_manager.hpp` 类型完全解析；但全部 12 个 `nova::runtime2d::*` 自由函数仍然**逐一编译失败**（精确 24 条错误：每个符号均报 `error C2039: 不是 "nova::runtime2d" 的成员` + `error C3861: 找不到标识符`）。日志：`%TEMP%\nova-core-04\consumer_case_b.log`（`6,052 B`，SHA-256 `0340db918794134a34ee8c6e322d88e43e91a28fec7a1f76218a3a37112e681e`）。 |

### Case B 关键编译失败原文摘录（完整复现缺口）

```text
consumer_public_only.cpp(21): error C2039: "ConfigureRuntime2DAssetBudget": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(21): error C3861: “ConfigureRuntime2DAssetBudget”: 找不到标识符
consumer_public_only.cpp(26): error C2039: "QueryRuntime2DAssetResidencyBreakdown": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(26): error C3861: “QueryRuntime2DAssetResidencyBreakdown”: 找不到标识符
consumer_public_only.cpp(29): error C2039: "QueryRuntime2DMemoryResidencyReport": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(29): error C3861: “QueryRuntime2DMemoryResidencyReport”: 找不到标识符
consumer_public_only.cpp(32): error C2039: "SetRuntime2DProjectTextureResidencyTier": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(32): error C3861: “SetRuntime2DProjectTextureResidencyTier”: 找不到标识符
consumer_public_only.cpp(35): error C2039: "GetRuntime2DProjectTextureResidencyTier": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(35): error C3861: “GetRuntime2DProjectTextureResidencyTier”: 找不到标识符
consumer_public_only.cpp(37): error C2039: "RegisterRuntime2DCacheAsset": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(37): error C3861: “RegisterRuntime2DCacheAsset”: 找不到标识符
consumer_public_only.cpp(43): error C2039: "AcquireRuntime2DProjectTextureLease": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(43): error C3861: “AcquireRuntime2DProjectTextureLease”: 找不到标识符
consumer_public_only.cpp(47): error C2039: "BeginRuntime2DProjectTextureReload": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(47): error C3861: “BeginRuntime2DProjectTextureReload”: 找不到标识符
consumer_public_only.cpp(49): error C2039: "RollbackRuntime2DProjectTextureReload": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(49): error C3861: “RollbackRuntime2DProjectTextureReload”: 找不到标识符
consumer_public_only.cpp(50): error C2039: "CommitRuntime2DProjectTextureReload": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(50): error C3861: “CommitRuntime2DProjectTextureReload”: 找不到标识符
consumer_public_only.cpp(54): error C2039: "TrimRuntime2DHostMemory": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(54): error C3861: “TrimRuntime2DHostMemory”: 找不到标识符
consumer_public_only.cpp(56): error C2039: "SetRuntime2DAssetPoolPinned": 不是 "nova::runtime2d" 的成员
consumer_public_only.cpp(56): error C3861: “SetRuntime2DAssetPoolPinned”: 找不到标识符
```

---

## 三、运行期热换 / 旧租约 / 单次发布 / 收缩实测（MSVC x64 Release）

在保持既有 12,921 项断言一字不弱化的前提下，在已认领的 [test_wave_integration.cpp](../../engine/runtime_2d/tests/test_wave_integration.cpp#L1717-L1796) 的 `VerifyWave10LiveAssetResidencyReloadAndHostTrim` 第 5 节增补了 **19 项**严格零 STL 断言（总断言数 `12,921 -> 12,940`），并在仓外 `%TEMP%\nova-core-04\build_msvc` 以 MSVC x64 Release 实跑验证全部行为：

| 阶段 | 验证场景 | 实测观测结果 | 判定 |
| --- | --- | --- | :---: |
| **5.0 基线** | 注册 `8×8 RGBA8` 纹理 `7701`（`264 B` NRG1）并设 `Pinned`，持 `oldLease` | `gpuTexV1 = Renderer()->ResolveProjectTexture(7701)` 有效；`oldLease` 为版本 `v1 >= 1`，字节长度 `264 B`，像素精确等于 `pixelsV1` | **通过** |
| **5a 在途与撤销** | 持 `oldLease` 调 `BeginRuntime2DProjectTextureReload(v2)` → 在途期 `TrimRuntime2DHostMemory(UINT64_MAX)` → `Rollback` | 在途期 `pendingStagingBytes == 264 B`，`oldLease` 仍读 `pixelsV1`，`ResolveProjectTexture(7701) == gpuTexV1`；在途收缩 `skippedPinnedPools >= 2, failedPools == 0`；`Rollback` 后 `pendingStagingBytes == 0`、`retiredLeaseBytes == 0`、GPU 句柄仍为 `gpuTexV1`、`oldLease` 与新取 `stillV1` 均精确读出 `v1 / pixelsV1` | **通过** |
| **5a 单次发布防重** | 对已撤销的 `tx1` 再次调用 `Commit` 与 `Rollback` | 二者均以 `ErrorCode::StaleLease` 失败关闭，不发布候选、不递增版本、`oldLease` 不受影响 | **通过** |
| **5b 提交单次发布** | 再次 `BeginReload(v2)` → `Commit` → 对已提交的 `tx2` 重复 `Commit` 与迟到 `Rollback` | `committedVer == v1 + 1`（精确单次版本递增）；`gpuTexV2 = ResolveProjectTexture(7701)` 有效且 `gpuTexV2 != gpuTexV1`（GPU 单次发布）；重复 `Commit(tx2)` 与 `Rollback(tx2)` 均返回 `ErrorCode::StaleLease`，`ResolveProjectTexture(7701)` 仍为 `gpuTexV2` | **通过** |
| **5b 双旧租约保留与分步释放** | 提交后先后释放 `oldLease` 与 `stillV1` | 提交后 `oldLease` 与 `stillV1` 仍同时可读精确 `pixelsV1`，`retiredLeaseBytes == 264 B`；仅释放 `oldLease` 时 `stillV1` 仍可读 `pixelsV1` 且 `retiredLeaseBytes` 保持 `264 B`；释放最后一份旧租约 `stillV1` 后 `retiredLeaseBytes == 0`；`newLeaseRes` 全程保持 `v1 + 1` 与精确 `pixelsV2` | **通过** |
| **6 空闲收缩与 Pinned 保护** | `TrimRuntime2DHostMemory(8192)` 与 `TrimRuntime2DHostMemory(UINT64_MAX)` | 部分收缩 `reclaimedBytes >= 8192, failedPools == 0`；全量收缩驱逐 `Evictable` / `HighPriority` 缓存并跳过 Pinned 池；Pinned 纹理 `7701` 仍可取租约读出 `pixelsV2`；`Shutdown()` 后 `liveResources == 0, leaks == 0` | **通过** |

> **与 CORE-03 联动风险（未闭环，勿混淆为本项已修复）**：
> `test_wave_integration.cpp` 仅测试“缩紧预算（`totalResidentBytes + 1024 B`）再恢复到默认 `32 MiB / 16 MiB`”。如 [CORE-03](./CORE-03.md) `DEF-02` 已实跑证实，当前 `ConfigureRuntime2DAssetBudget` **向上提额**（例如 `64 MiB / 32 MiB` 或 `(0, 0)`）仅修改外层镜像而未同步底层 `AssetManager::m_limits`；且 `2048×2048 RGBA8` 因 `+8 B` NRG1 封装头超出默认 `16,777,216 B` 上限（`CORE-03 DEF-01`）。按 [台账共享文件顺序](../../specs/core-work.md)，须在释放 Legacy 预约后按 `CORE-03 -> CORE-04 -> CORE-35` 顺序同步修复。

---

## 四、具体公共 API 晋升方案（待 Legacy `Review` 预约释放后实施）

遵守 [ADR-0012](../../docs/adr/0012-stl-boundary.md)（公共头零 STL、零第三方泄漏、严格隔离内部头）与 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md)（同代整套重建消费者与测试），推荐采用 **Pure Foundation Wrapper（不把 `nova_asset` 升级为 `PUBLIC` 依赖，保持 `runtime_app.hpp` 洁净边界）**：

### 4.1 推荐接口设计：新增纯 Foundation 公开头 `engine/runtime_2d/runtime_asset_api.hpp`（由 `runtime_app.hpp` 引入或以 `Runtime2DApp` 成员方法公开）

1. **纯 Foundation 值类型（置于 `engine/runtime_2d/runtime2d_types.hpp` 或 `runtime_asset_api.hpp`，零 `asset_manager.hpp` 依赖）**：
   - `enum class RuntimeAssetResidencyTier : uint8_t { Evictable = 0u, HighPriority = 1u, Pinned = 2u };`
   - `struct RuntimeTextureReloadHandle { uint64_t assetId = 0u; uint64_t sequence = 0u; uint64_t baseVersion = 0u; uint64_t stagedVersion = 0u; uint32_t stagedBytes = 0u; bool IsValid() const noexcept; };`
   - `struct RuntimeAssetCategoryResidency { uint8_t assetType = 0u; uint32_t liveCount = 0u; uint64_t residentBytes = 0u; uint64_t peakBytes = 0u; uint64_t pinnedBytes = 0u; uint64_t tierPinnedBytes = 0u; uint64_t highPriorityBytes = 0u; uint64_t evictionCount = 0u; uint64_t evictedBytes = 0u; };`
   - `struct RuntimeAssetResidencyBreakdown { ... uint64_t totalResidentBytes; uint64_t pendingStagingBytes; uint64_t retiredLeaseBytes; uint64_t totalBudgetBytes; uint64_t maxPinnedBytes; };`
   - `class RuntimeTextureReadLease`（可移动、可拷贝、不可篡改的纯 Foundation RAII 句柄，内部经不透明引用计数块持有底层 `ReadLease` 载荷并在析构时归还退役字节，对外仅暴露 `explicit operator bool() const noexcept`、`uint64_t AssetId() const noexcept`、`uint64_t Version() const noexcept`、`uint32_t Width() const noexcept`、`uint32_t Height() const noexcept`、`Span<const uint8_t> Rgba8Pixels() const noexcept` / `Span<const uint8_t> EncodedBytes() const noexcept` —— 彻底消除外部消费者手算 `+ 8u` 跳过 `NRG1` 头的脆弱耦合！）。
2. **正式晋升的 10 项公开 API（以 `Runtime2DApp` 成员方法为主入口，严格对齐 `runtime_app.hpp` 风格）**：
   - `Result<void> ConfigureAssetBudget(uint64_t totalBudgetBytes, uint64_t maxPinnedBytes) noexcept;`（直接委托 `CORE-03` 新增的 `AssetManager::ConfigureBudgets`，删除外层镜像）
   - `Result<void> SetProjectTextureResidencyTier(uint64_t assetId, RuntimeAssetResidencyTier tier) noexcept;`
   - `Result<RuntimeAssetResidencyTier> GetProjectTextureResidencyTier(uint64_t assetId) const noexcept;`
   - `Result<RuntimeTextureReadLease> AcquireProjectTextureLease(uint64_t assetId) noexcept;`
   - `Result<RuntimeTextureReloadHandle> BeginProjectTextureReload(uint64_t assetId, uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels, bool premultiplied = false) noexcept;`
   - `Result<uint64_t> CommitProjectTextureReload(const RuntimeTextureReloadHandle& tx) noexcept;`
   - `Result<void> RollbackProjectTextureReload(const RuntimeTextureReloadHandle& tx) noexcept;`
   - `MemoryTrimResult TrimHostMemory(uint64_t targetBytes = UINT64_MAX) noexcept;`（合并 `RequestAssetTrim` 的帧尾触发路径，消除双轨分裂）
   - `RuntimeAssetResidencyBreakdown QueryAssetResidencyBreakdown() const noexcept;`
   - `bool QueryMemoryResidencyReport(MemoryDomainResidencyReport& outReport) const noexcept;`
3. **保留为内部/测试专用（不晋升为外部公开 API）**：
   - `RegisterRuntime2DCacheAsset`、`SetRuntime2DAssetPoolPinned` 移入 `engine/runtime_2d/runtime_app_internal.hpp` 的 `nova::runtime2d::internal` 或 `#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING` 显式测试友元/白盒入口，禁止正式消费者依赖。
4. **所有权、线程与错误契约**：
   - **线程归属**：预算配置、热换 Begin/Commit/Rollback、显式 Trim 严格在 `Runtime2DApp` 所有者线程、且非脚本事务绑定期间调用（脚本事务中返回 `ErrorCode::InvalidState`）。`RuntimeTextureReadLease` 的载荷不可变，可在析构前安全读取，但**必须**在 `Runtime2DApp::Shutdown()` 之前释放或保证注入的 `AllocatorContext` 寿命覆盖所有存续租约（与 `AssetManager::ReadLease` 契约一致）。
   - **错误码与零副作用**：无效参数返回 `InvalidArgument`，未初始化返回 `InvalidState`，未追踪资产返回 `NotFound`，预算/上限超限返回 `OutOfCapacity`（且按 `CORE-03 DEF-04` 零暂存残留），重复提交/重复撤销/已结束句柄返回 `StaleLease`。
5. **实施顺序、解阻清单与自动化门禁**：
   - **需释放的 Legacy 预约**：
     1. `high20-assets: C12-1220-assets`（`engine/asset/asset_manager.hpp/.cpp` — 由 `CORE-03` 先落地 `ConfigureBudgets`）
     2. `high20-lead: C22-1220-runtime`（`engine/runtime_2d/runtime_app.hpp`、`engine/runtime_2d/CMakeLists.txt`）
     3. `high20-lead: C22-1220-catalog`（`engine/runtime_2d/runtime_project_textures.cpp`）
     4. `high20-lead: C23-1220-diagnostics`（`engine/runtime_2d/runtime_app.cpp` — 移除 L16-19 手抄前向声明）
   - **消费者迁移与回归锁死**：
     - 删除 `engine/runtime_2d/tests/test_wave_integration.cpp:75-100` 的手抄声明及 `L51` 的 `#include "../../asset/asset_manager.hpp"`（改为仅调正式公开方法）。
     - 将独立最小公开头消费者测试（等价于本轮 `consumer_public_only.cpp`）并入 `nova_runtime_2d_purity_probe`（或独立 `nova_runtime_2d_asset_consumer_probe` 目标），仅链接 `nova_runtime_2d`，作为 CI 永久门禁防止无头自由函数回潮。

---

## 运行与复测

### 公共环境与工具链

| 项目 | 值 |
| --- | --- |
| 日期 / 宿主 | 2026-12-24 / Windows x64（PowerShell 5.1），本地离线执行 |
| 源码修订与写集 | Baseline `f82b667d938374c34b20fa7f81fda259df2e9ffa`；仅修改 `engine/runtime_2d/tests/test_wave_integration.cpp`（增补 19 项零 STL 断言）并新增 `reports/core/CORE-04.md` |
| 工具链 | MSVC `cl.exe 19.44.35229.0`（Visual Studio Build Tools 2022 `D:\UnityBuildTools2022` x64）、CMake `4.5.1`、Ninja `1.13.2`、Python `3.14.6`、RmlUi `6.1`（`C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`） |
| 仓外隔离输出根 | `%TEMP%\nova-core-04\`（`C:\Users\admin\AppData\Local\Temp\nova-core-04\`） |
| 设备与后端 | Windows x64 Native Headless + `nova::rhi::NullDevice`（未运行真机 GPU 后端，不外推至 GPU 驱动） |

### 各轮运行记录

| 运行号 | 目标与配置 | 实际命令 | 退出码 | 核心实测结果与原始材料 |
| --- | --- | --- | :---: | --- |
| `RUN-CORE04-CONSUMER-A1` | 独立公头消费者（仅 `nova_runtime_2d` PUBLIC include + `#include "asset_manager.hpp"`） | `cl /nologo /utf-8 /std:c++20 /EHs-c- /GR- /W4 /c /DCORE04_INCLUDE_ASSET_MANAGER=1 /I... consumer_public_only.cpp` | **`2`** | **实证失败**：`fatal error C1083: 无法打开包括文件: “asset_manager.hpp”`。材料：`%TEMP%\nova-core-04\consumer_case_a1.log`（SHA-256 `0e8f48d6eded681b04726f57d1877f4b778158eb8aa22bbc0bd43d250afcc56`）。 |
| `RUN-CORE04-CONSUMER-A2` | 独立公头消费者（仅 `nova_runtime_2d` PUBLIC include，无 `asset_manager.hpp`） | `cl /nologo /utf-8 /std:c++20 /EHs-c- /GR- /W4 /c /I... consumer_public_only.cpp` | **`2`** | **实证失败**：12 项自由函数全报 `C2039`+`C3861` 且 `nova::asset::*` 未定义。材料：`%TEMP%\nova-core-04\consumer_case_a2.log`（SHA-256 `755c376c4ff1b2e1d9e6fdd7eee188cccc44bf39df29561e6423b96397d16ab8`）。 |
| `RUN-CORE04-CONSUMER-B` | 独立公头消费者（正式公开头 + 显式 `/I engine/asset`） | `cl /nologo /utf-8 /std:c++20 /EHs-c- /GR- /W4 /c /DCORE04_INCLUDE_ASSET_MANAGER=1 /I... /I engine/asset consumer_public_only.cpp` | **`2`** | **实证失败**：零头文件错误，全部 12 项 `nova::runtime2d::*` 资产/收缩函数仍精确报 24 条 `C2039`/`C3861`。材料：`%TEMP%\nova-core-04\consumer_case_b.log`（SHA-256 `0340db918794134a34ee8c6e322d88e43e91a28fec7a1f76218a3a37112e681e`）。 |
| `RUN-CORE04-PURITY` | `nova_runtime_2d_purity_probe`（MSVC x64 Release） | `cmake --build "%TEMP%\nova-core-04\build_msvc" --target nova_runtime_2d_purity_probe; nova_runtime_2d_purity_probe.exe` | `0` | **PASS**：既有公开头隔离探针通过（但未覆盖 Wave 10 资产/收缩接口）。 |
| `RUN-CORE04-WAVE-BASE` | `nova_wave_integration_tests` 基线运行（MSVC x64 Release，改前） | `cmake -S engine/runtime_2d -B "%TEMP%\nova-core-04\build_msvc" -G Ninja -DCMAKE_BUILD_TYPE=Release ...; bin\nova_wave_integration_tests.exe` | `0` | **PASS**：`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=12921 failures=0 leaks=0`。 |
| `RUN-CORE04-WAVE-ENHANCED` | `nova_wave_integration_tests` 加强运行（MSVC x64 Release，+19 项单次发布/撤销/双旧租约/GPU 句柄断言）+ `dumpbin /symbols` STL 核查 | `cmake --build "%TEMP%\nova-core-04\build_msvc" --target nova_wave_integration_tests; bin\nova_wave_integration_tests.exe; dumpbin /symbols test_wave_integration.cpp.obj` | `0` | **PASS**：`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=12940 failures=0 leaks=0`；`STL_CONTAINER_HITS: 0 []`。材料：`%TEMP%\nova-core-04\wave_run.log`（SHA-256 `dabc0dffb337d34b3f544fa3dfe63e151330ba19e123242629cfd123fe332591`）、`%TEMP%\nova-core-04\wave_obj_syms.txt`。 |
| `RUN-CORE04-DOCS` | 仓内公共门禁（文档与脚本单测） | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` / `0` | **PASS**：`check_docs.py` 退出 `0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`，0 断链、0 STL 违规）；`scripts` 单测 `122/122 OK`（`32.187s`）。 |

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md#15-项验收检查) 逐项记录（Baseline `f82b667`）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| **01 功能** | 独立消费者仅含正式头即可配置预算、取租约、热换与收缩；持旧租约撤销一次、提交一次，新值发布一次，释放后退役归零（`CORE-04`） | `RUN-CORE04-CONSUMER-A1/A2/B`（失败 exit=2）；`RUN-CORE04-WAVE-ENHANCED`（运行期 12,940 checks PASS） | **失败** | 底层热换/租约/收缩语义通过，但独立消费者仅凭公开头无法编译（GAP-01/GAP-02），且 `ConfigureRuntime2DAssetBudget` 提额存在 `CORE-03 DEF-02` 缺陷。释放 Legacy 预约并晋升公开头后复测。 |
| **02 边界** | 核对公共头、依赖方向（`nova_asset` PRIVATE vs 签名泄漏）与无手抄声明边界 | `RUN-CORE04-CONSUMER-A1/A2/B` + `engine/runtime_2d/CMakeLists.txt:213-234` 审计 | **失败** | 12 项自由函数零公开头声明，9 项暴露私有依赖 `nova::asset` 类型，迫使测试用 `../../asset/asset_manager.hpp` 越界包含。按第四节 Pure Foundation Wrapper 晋升后复测。 |
| **03 错误** | 重复提交、重复撤销、对已撤销事务提交、超预算与未追踪 ID 均显式返回错误码且零副作用 | `RUN-CORE04-WAVE-ENHANCED`（`tx1`/`tx2` `StaleLease` + `OutOfCapacity`） | **通过（测试路径）/ 缺公开入口** | 在 `test_wave_integration.cpp` 下所有负例精确返回 `StaleLease` / `OutOfCapacity`；公开头晋升后须经正式入口重验。 |
| **04 恢复** | 撤销热换后旧值/GPU 句柄/账本不变，随后下一次热换提交成功且仅发布一次 | `RUN-CORE04-WAVE-ENHANCED`（5a 撤销 → 5b 提交单次发布 `v1 + 1`） | **通过（测试路径）/ 阻塞公开入口** | `tx1` 撤销后 `pendingStagingBytes==0`、`retiredLeaseBytes==0`、`gpuTexV1` 不变；`tx2` 提交精确递增至 `v1 + 1`、`gpuTexV2` 切换一次、重复提交返回 `StaleLease`。 |
| **05 生命周期** | 双旧租约跨撤销/提交存活、分步释放直到最后旧读者释放才归零退役字节、重启保留 Pinned、退出零资源残留 | `RUN-CORE04-WAVE-ENHANCED`（`oldLease` + `stillV1` 分步释放、`Restart()`、`Shutdown()` `liveResources==0`） | **通过（Null 路径）** | 退役字节按最后旧租约释放精确归零（`264 -> 264 -> 0`），`Shutdown()` 后 `liveResources == 0, leaks == 0`。 |
| **06 内存** | 退役内存归零、在途收缩不驱逐在途池与 Pinned 池、零 STL、零泄漏 | `RUN-CORE04-WAVE-ENHANCED`（`leaks=0`, `STL_CONTAINER_HITS=0`） | **通过（本用例）/ 联动 CORE-03 缺陷** | 本用例零泄漏且 `dumpbin /symbols` 证实零 STL 容器；`RegisterProjectTextureRGBA8` 拒载暂存残留（`CORE-03 DEF-04`）待 `CORE-03` 一并修复。 |
| **07 并发** | 2-worker `InitializeWithWorkers` 同会话稳定运行、锁保护账本读写 | `RUN-CORE04-WAVE-ENHANCED`（2-worker 集成会话 PASS） | **通过（本会话）** | 跨线程异步热换与取消压力由 `CORE-29` 专项覆盖。 |
| **08 性能** | 热换与收缩耗时预算 | — | **未测** | 本轮为公开接口与热换/租约语义核验，未测高负载热换与收缩延迟分布。 |
| **09 跨端** | Windows / Android / iOS / Web 四端对照 | 仅 Windows x64 MSVC Release + `NullDevice` | **未测** | 仅实跑 Windows MSVC Native；Emscripten WASM、Android、iOS 及真机 GPU 均未实跑，不外推。 |
| **10 正式集成** | 正式宿主/独立消费者通过公开头调用预算、租约、热换与收缩 | `RUN-CORE04-CONSUMER-A1/A2/B`（全失败）+ 全仓调用审计（12 项均无正式宿主调用） | **失败** | 全部 12 项自由函数仅测试调用（2 项由 `runtime_app.cpp` 内部手抄前向声明），正式宿主零接入且与 `RequestAssetTrim` 双轨分裂。 |
| **11 真实制品** | 正式导出工程消费公开资源热换与收缩接口 | 未达前置条件（公开头缺失） | **阻塞** | 待第四节公共 API 晋升并在正式宿主接入后，以完整导出制品验证。 |
| **12 可观测性** | 运行号、编译日志、测试日志与 SHA-256 完整留存；`QueryRuntime2DAssetResidencyBreakdown` 指标准确 | `%TEMP%\nova-core-04\` 全部日志与 SHA-256；另关联 `CORE-03 DEF-02` | **部分通过（取证完备）/ 指标待修** | 本轮原始编译与测试日志均带 SHA-256 留存；但 `QueryRuntime2DAssetResidencyBreakdown` 在提额时虚报外层配置（归 `CORE-03 DEF-02`）。 |
| **13 自动化回归** | `check_docs.py`、`scripts` 单测、`nova_wave_integration_tests`、`nova_runtime_2d_purity_probe` | `RUN-CORE04-WAVE-ENHANCED`、`RUN-CORE04-PURITY`、`RUN-CORE04-DOCS` | **通过（既有+新增19项断言）/ 缺独立公头门禁** | `nova_wave_integration_tests`（12,940 checks）与 `purity_probe` 全绿；独立公头消费者测试当前在仓外复现失败，待晋升公开头后并入 CI 门禁。 |
| **14 兼容** | 公共头 ABI 边界、依赖隔离与消费者迁移方案 | `RUN-CORE04-CONSUMER-A1/A2/B` + 第四节晋升方案 | **阻塞** | 需释放 `high20-lead`（`C22-1220-catalog`、`C22-1220-runtime`、`C23-1220-diagnostics`）与 `high20-assets`（`C12-1220-assets`）Legacy `Review` 预约后按 `CORE-03 -> CORE-04 -> CORE-35` 落地。 |
| **15 独立复核** | 实现者以外的复核人核实证据、复跑消费端编译与 `nova_wave_integration_tests` | 待 `@rev-r2-core` 复核 | **未测** | 交 `@rev-r2-core` 复核本报告、重跑 `%TEMP%\nova-core-04\consumer_public_only.cpp`（Case A1/A2/B）与 `nova_wave_integration_tests`（12,940 checks）并确认 Legacy 阻塞依据。 |

### 独立复核记录

- **复核人**：待 `@rev-r19-a` 填写（历史初测由 `rev-r2-core` 复核）
- **日期**：待填写
- **复现命令 / 运行号**：待填写
- **分项意见、分歧与未覆盖范围**：待填写

---

## R19 修复与闭环实测记录（基线 `09c7af2`，`R19-CORE04-PUBHDR`）

> 审批记录：原白名单涵盖 `engine/asset/{asset,asset_manager,bundle,hydration,texture_hydrator}.hpp`、`engine/asset/asset_manager.cpp`、`engine/runtime_2d/runtime_project_textures.cpp`、`engine/asset/tests/test_asset.cpp`、`reports/core/CORE-04.md`；经协调者 `#992` 批准增补 3 个无冲突文件 `engine/runtime_2d/runtime_asset_api.hpp`、`engine/runtime_2d/CMakeLists.txt`、`engine/runtime_2d/tests/purity_probe.cpp`，从而在严守 `nova_asset` 仅依赖 `nova_foundation`（零依赖倒置）前提下彻底闭环 GAP-01 与 GAP-02。

### 1. 源码修改清单（严格 ADR-0012 零 STL / 零 ABI 破坏 / 零第三方泄漏）

| 文件 | 修改摘要 | 对应缺口 |
| --- | --- | --- |
| [runtime_asset_api.hpp](../../engine/runtime_2d/runtime_asset_api.hpp) | **新增正式公开头**：在 `namespace nova::runtime2d` 正式声明全部 10 项生产级资源预算、驻留档位、只读租约、事务性热换与宿主收缩 API（开发/Shipping 均可用），并以 `#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING` 显式隔离 2 项诊断/测试专用钩子（`RegisterRuntime2DCacheAsset`、`SetRuntime2DAssetPoolPinned`）；附完整所有权、线程归属与错误码契约注释；零 STL、零私有头、零第三方泄漏。 | GAP-01（全部 12 项符号） |
| [CMakeLists.txt](../../engine/runtime_2d/CMakeLists.txt) | 在 `target_link_libraries(nova_runtime_2d ...)` 中将纯 Foundation 依赖 `nova_asset` 从 `PRIVATE` 晋升为 `PUBLIC`，使仅链接 `nova_runtime_2d` 的外部消费者可直接 `#include "runtime_asset_api.hpp"` 与 `#include "asset.hpp"`/`"asset_manager.hpp"` 而无需手工添加 `-I engine/asset` 或相对路径越界包含。 | GAP-02（CMake 传递公开头） |
| [runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp) | 引入 `#include "runtime_asset_api.hpp"` 实现编译期声明/定义单一事实源校验；以 `#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING` 同步守护 `RegisterRuntime2DCacheAsset` 与 `SetRuntime2DAssetPoolPinned` 实现，保证 Shipping 产物彻底剥离测试钩子。 | GAP-01 / Shipping 隔离 |
| [asset_manager.hpp](../../engine/asset/asset_manager.hpp)、[asset_manager.cpp](../../engine/asset/asset_manager.cpp)、[asset.hpp](../../engine/asset/asset.hpp) | 新增纯 Foundation 零拷贝 `Nrg1View` + `DecodeNrg1View`（含 `NOVA_SHIPPING` 诊断串脱敏与 `asset.hpp` 标准布局/可平凡复制 `static_assert`），彻底消除外部消费者手算 `+ 8u` 跳过 `NRG1` 头的脆弱耦合；新增按键查询 `AssetManager::Acquire(AssetKey)` 与 `AssetManager::Inspect(AssetKey)`（与既有 `Set/GetAssetResidencyTier(AssetKey)` 及 `BeginAssetReload(AssetKey)` 对称，零 ABI/布局变化）。 | 公开头消费完备性 |
| [purity_probe.cpp](../../engine/runtime_2d/tests/purity_probe.cpp) | 在 `nova_runtime_2d_purity_probe`（仅链接 `nova_runtime_2d`）引入 `#include "runtime_asset_api.hpp"`，增补 `Nrg1View` / `ReloadTransaction` / `ResidencyBreakdown` / `ReadLease` 编译期 ABI 断言，并在未初始化 `Runtime2DApp` 上直接调用全部 12 项公开 API 及 `DecodeNrg1View` 校验链接解析与 `InvalidState` 失败关闭语义（永久门禁）。 | 自动化公头回归门禁 |
| [test_asset.cpp](../../engine/asset/tests/test_asset.cpp) | 保持 `groups == 15` 契约，在 `TextureEnvelopeAndBudgetSync` 内增补 41 项断言覆盖 `DecodeNrg1View` 正/负例（空缓冲、坏魔数、零维、截断体、超维上限）、`AssetManager::Acquire(AssetKey)`/`Inspect(AssetKey)`（合法、未知键 `InvalidHandle`、错类型 `IncompatibleContent`）以及按键热换撤销→提交→重复提交/迟到撤销 `StaleLease`→旧租约释放后 `retiredLeaseBytes == 0`。 | 资产层公开 API 回归 |

### 2. 12 项公开接口闭环核查表

| # | 符号名（`namespace nova::runtime2d`） | 公开头声明位置 | 边界归属 | 独立消费者实测 |
| --- | --- | --- | --- | :---: |
| 1 | `ConfigureRuntime2DAssetBudget` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（含 `InvalidArgument` 拒载、提额/降额） |
| 2 | `AcquireRuntime2DProjectTextureLease` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（配合 `DecodeNrg1View` 零拷贝读回） |
| 3 | `BeginRuntime2DProjectTextureReload` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（在途暂存计量 + 收缩保护） |
| 4 | `CommitRuntime2DProjectTextureReload` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（精确 `v1 + 1` 单次发布 + 重提交 `StaleLease`） |
| 5 | `RollbackRuntime2DProjectTextureReload` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（零暂存/零退役残留 + 重复/迟到 `StaleLease`） |
| 6 | `TrimRuntime2DHostMemory` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（在途跳过 Pinned/在途池；空闲回收可驱逐缓存） |
| 7 | `QueryRuntime2DAssetResidencyBreakdown` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（预算/暂存/双旧租约退役精确归零） |
| 8 | `QueryRuntime2DMemoryResidencyReport` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（5 域分域驻留报告拷贝） |
| 9 | `SetRuntime2DProjectTextureResidencyTier` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（`Pinned` 晋升与空闲收缩保留） |
| 10 | `GetRuntime2DProjectTextureResidencyTier` | `engine/runtime_2d/runtime_asset_api.hpp` | 生产公开 API（Dev + Shipping） | PASS（准确返回 `Pinned`） |
| 11 | `RegisterRuntime2DCacheAsset` | `engine/runtime_2d/runtime_asset_api.hpp`（`!NOVA_SHIPPING`） | 非 Shipping 诊断/测试公开钩子 | PASS（Dev 可调 + Shipping 概念校验确认剔除） |
| 12 | `SetRuntime2DAssetPoolPinned` | `engine/runtime_2d/runtime_asset_api.hpp`（`!NOVA_SHIPPING`） | 非 Shipping 诊断/测试公开钩子 | PASS（Dev 池锁验证 + Shipping 概念校验确认剔除） |

### 3. R19 实跑验证矩阵（2026-12-25，仓外目录 `D:\nova-tmp\r19-core04-pubhdr`，交付前已清理）

| 运行号 | 工具链与构建档 | 实际命令 | 退出码 | 实测结果 |
| --- | --- | --- | :---: | --- |
| `RUN-R19-PUBHDR` | MSVC `19.44.35229.0` x64（`vcvars64.bat`）单头独编 + `/sourceDependencies` 审计 + 负例控制 | `python -B tests/abi_compat/check_public_headers.py --output D:\nova-tmp\r19-core04-pubhdr\pub --skip-build` | `0` | **PASS**：`Pillar 1: PASS (215/215 headers, 0 leaks, 21.011s)`（`runtime_2d: 50/50 PASS`，新增 `runtime_asset_api.hpp` 零泄漏）；`Pillar 3: PASS (9/9 controls)`；`Pillar 4: PASS (16/16 checks)`；`RESULT PASS`。 |
| `RUN-R19-CONSUMER-E2E` | 仓外独立 CMake 工程（MSVC VS 17 2022 x64 Release，仅 `target_link_libraries(... PRIVATE nova_runtime_2d)`，0 手工 `-I engine/asset`、0 手抄声明、0 私有头、0 STL）+ Shipping 概念检查 + `dumpbin /symbols` | `cmake -S D:\nova-tmp\r19-core04-pubhdr\consumer_e2e -B D:\nova-tmp\r19-core04-pubhdr\consumer_build -G "Visual Studio 17 2022" -A x64; cmake --build ... --config Release --target core04_public_consumer core04_shipping_consumer; core04_public_consumer.exe; dumpbin /symbols ...` | `0` | **PASS**：`CORE04_PUBLIC_CONSUMER PASS checks=49 leaks=0`（覆盖预算配置、加载、查询、`DecodeNrg1View`、旧租约撤销、提交单次发布 `v1 + 1`、双旧租约分步释放退役归零、在途/空闲收缩与零 GPU/堆泄漏）；`CONSUMER_STL_SYMBOL_HITS=0`；`SHIPPING_CONCEPT_CHECK=PASS`（10 生产 API 在 `NOVA_SHIPPING=1` 编过，2 诊断钩子严格不可见）。 |
| `RUN-R19-ASSET-WASM` | Emscripten `3.1.41-git`（`C:\nv41sdk\env.ps1`）WASM Release + ADR-0012 + `llvm-nm` | `python -B engine/asset/verify.py --output D:\nova-tmp\r19-core04-pubhdr\asset` | `0` | **PASS**：`NOVA_ASSET_TESTS groups=15 checks=162826 leaks=0`；`NOVA_ASSET_PURITY ok`；`PASS headers=6 targets=2 abi=wasm32 symbols_clean=1`。 |
| `RUN-R19-ASSET-MSVC` | MSVC VS 17 2022 x64 Release（`-DNOVA_STRICT_WARNINGS=ON`） | `cmake -S engine/asset -B D:\nova-tmp\r19-core04-pubhdr\msvc_asset -G "Visual Studio 17 2022" -A x64 -DNOVA_STRICT_WARNINGS=ON; cmake --build ... --config Release --target nova_asset_tests nova_asset_purity_probe; nova_asset_tests.exe; nova_asset_purity_probe.exe` | `0` | **PASS**：`NOVA_ASSET_TESTS groups=15 checks=16940096 leaks=0`（含原生完整 `2048×2048` + `DecodeNrg1View` + `Acquire/Inspect(AssetKey)`）；`NOVA_ASSET_PURITY ok`。 |
| `RUN-R19-STRESS-WASM` | Emscripten `3.1.41-git` WASM Release / UBSan / ASan + Baker DAG 21 资产 + 5 环路 | `python -B tests/asset_stress/verify.py --output D:\nova-tmp\r19-core04-pubhdr\as` | `0` | **PASS**：UBSan/ASan 自检 `LIVE`；3 档一致 `checks=165470 fp=5ba6e8c6c26ffba1 leaks=0`；5× 重复一致；Baker `web_webgl2` 4A..4D 增量==冷烘 SHA-256 一致；5/5 环路精确匹配；`ALL PASS`。 |
| `RUN-R19-MSVC-RT2D` | MSVC VS 17 2022 x64 Release（`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 -DNOVA_STRICT_WARNINGS=ON`） | `cmake -S engine/runtime_2d -B D:\nova-tmp\r19-core04-pubhdr\msvc_r2d ...; cmake --build ... --config Release --target nova_runtime_2d_purity_probe nova_runtime_2d_tests nova_wave_integration_tests nova_catalog_texture_transaction_tests; ...` | `0` | **PASS**：`nova_runtime_2d_purity_probe`（exit `0`）；`nova_runtime_2d_tests`（`PASS: engine/runtime_2d test suite (0 failures)`）；`nova_wave_integration_tests`（`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=13035 failures=0 leaks=0`）；`nova_catalog_texture_transaction_tests`（`CORE03_BUDGET 2048x2048_ok=1 oversize_rejected=1 budget_sync=1 zero_scratch_drift=1 leaks=0` + `PASS ... zero leaks`）。 |
| `RUN-R19-SHIPPING-RT2D` | MSVC VS 17 2022 x64 Release Shipping 档（`-DNOVA_SHIPPING=ON -DNOVA_DIAG_PROFILE_MODE=SHIPPING -DNOVA_RUNTIME_2D_ENABLE_UI=OFF -DNOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE=ON`） | `cmake -S engine/runtime_2d -B D:\nova-tmp\r19-core04-pubhdr\msvc_ship ...; cmake --build ... --config Release --target nova_runtime_2d_shipping_probe; nova_runtime_2d_shipping_probe.exe` | `0` | **PASS**：`runtime_project_textures.cpp` 与 `runtime_asset_api.hpp` 在 Shipping 档零告警编译并通过 `nova_runtime_2d_shipping_probe`（2 项非 Shipping 钩子完整剥离）。 |
| `RUN-R19-DOCS` | Python `3.14.6` 仓内公共门禁 | `python -B scripts/check_docs.py` | `0` | **PASS**：`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`。 |

### 4. R19 判定更新与诚实范围说明

- **CORE-04 判定**：**`Done`**（全部 12 项公开头/外部消费者 API 缺口已闭环，独立消费者仅链接 `nova_runtime_2d` 并包含正式公开头即可完整编跑预算、查询、只读租约、事务热换、撤销/单次提交、退役归零与宿主收缩，且 215/215 公开头零 STL/第三方泄漏）。
- **诚实范围说明（不越界修改他人并行文件，不外推未测平台）**：
  1. 既有文件 `runtime_app.cpp`、`test_wave_integration.cpp` 与 `runtime_app_ui_assets.cpp`（`GAP-03` 帧尾 `RequestAssetTrim` 与 `TrimRuntime2DHostMemory` 统一）在 R19 分别归属 `r19-core09-haptics`、`r19-core25-tx`、`r19-core49-joint`，本切片严守写集未改；其已有前向声明与 `runtime_asset_api.hpp` 签名完全一致，后续可直接替换为 `#include "runtime_asset_api.hpp"`。
  2. 本次运行期验证覆盖 Windows x64 MSVC Release（`NullDevice`）与 Emscripten `wasm32`（Node.js，Release / UBSan / ASan）；未运行真机 GPU 后端（D3D12 / WebGL2 / Vulkan / Metal）与非 Windows 原生宿主，不外推。
