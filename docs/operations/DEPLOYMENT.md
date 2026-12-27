# 构建、交付与回退

按 [ADR-0020](../adr/0020-core-scope.md)、[ADR-0024](../adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../adr/0021-drop-native-windows.md)）与[范围与扩展边界](../architecture/EXTENSIONS.md)核对 25 个保留领域和 10 个排除系统。领域 17 自研动画、小游戏平台与鸿蒙不纳入当前范围，保留时钟和 VFX。**正式游戏交付与开发验证目标为 Windows、Android、iOS、Web（WASM + WebGL2，含桌面与移动浏览器）四平台**。原实现与新目标分开验收，LIB 按[分端矩阵](../architecture/target/platforms.md)分别复核导出、编译、安装、执行与呈现。文档与脚本检查、[本地构建和回归](../../ci/README.md)、[Testing & CI 规范](../engineering/TESTING.md)分别留证。可构建、可运行、真机验收与发行批准逐项记录。以下核对表用于[打包与发布](../packaging.md)。

## 四方职责边界与发布质量闭环

交付链路严格分离 **Diagnostics / AI Probe / Testing & CI / Packaging** 四方职责（完整定义见[总纲 §4.3](../architecture.md)与[扩展边界 §2](../architecture/EXTENSIONS.md)）：

| 参与方 | 在构建交付链路中的职责 | 严禁越界与发行约束 |
| --- | --- | --- |
| **[Packaging](../packaging.md)** | 离线烘焙整合、按 `FeatureProfile` 裁剪、Web 模板生成与 WASM 编译、Ed25519 签名与 `build-manifest.json` 制品清单生成 | 导出工具代码不进游戏 Runtime；内置 `--smoke` 仅作产物基本存活检查，不替代 Testing & CI 质量裁决 |
| **[Testing & CI](../engineering/TESTING.md)** | 对 Packaging 产出的同一制品执行 PR / Nightly / Release 三层自动验证与 15 项工业级能力门禁，做出 `Pass / Fail / Blocked / Uncertified` 判定并发现功能/性能回归 | 永不链接进游戏运行时；禁止跨 `revision` 拼接证据或将未测项记为通过 |
| **[Diagnostics](../diagnostics.md)** | 在运行期采集 CPU/GPU 耗时、分域内存归因与脱敏结构化日志，向 Testing & CI 输出不可变诊断快照 | Shipping 档编译期宏剔除 DebugDraw 与重型 Trace；不执行测试断言或打包 |
| **[AI Probe](../ai-probe.md)** | 在开发和测试档按授权提供本地观测、DOM 查询、输入控制与截帧。LIB 按[实际会话](../architecture/target/devtools.md)核验，离线回放与真实 GPU 读回分开 | **严禁编入 Shipping 发行包**；本身不构成 CI 门禁或回归裁决框架 |

## 源码与文档交付

1. 从 GameEngine 运行 [文档门禁](../engineering/TESTING.md)，保存输出和复核意见。
2. 核对源码、构建配置、入口、模板和脚本的实际文件清单与摘要，保留本批变更范围和依赖锁。获授权提交时只选定任务路径，复查暂存差异。

## 本地隔离构建与依赖锁定

1. **冻结源码快照**　按 [ADR-0023](../adr/0023-drop-remote-ci-repro.md) 使用[本地干净构建脚本](../../ci/verify_clean_build.py)将源码按脚本过滤规则复制到独立仓外空目录，逐文件比对 SHA-256。并发修改使摘要变化时，保留旧批次记录并在新目录重新冻结。
2. **隔离构建与缓存**　所有 CMake/Ninja 构建目录、`TEMP/TMP` 及 Emscripten `EM_CACHE` 必须位于本次运行的独立仓外目录。`wasm-2d` 构建从工具链只读 `cache/` 种子复制独立 `EM_CACHE`（排除 `build/` 与 `*.lock`），严禁多批次共用可变缓存。
3. **核对源码漂移**　构建与测试结束后重新扫描干净源码树，要求 `source_tree.post_run_clean == true` 且 `post_run_drift == []`，发现任何仓内写入即失败。
4. **核对工具链与上游依赖**　记录本批实际工具版本，对照[依赖锁](../../probes/common/baseline.lock.json)与[第三方许可](../../THIRD_PARTY_NOTICES.md)。升级组件须另立基线并重跑本地隔离构建。

| 组件 | 锁定基线 / 约束 | 用途与离线要求 |
| --- | --- | --- |
| Python + Brotli | Python 3.11+，`Brotli==1.2.0` | 文档门禁、脚本单测、导出器与终审归档校验 |
| CMake / CTest / Ninja | CMake & CTest 3.22+，Ninja 1.11+ | 根工程与 WASM 测试配置、构建及 JUnit 采集 |
| Emscripten + Node | Emscripten 3.1.41 + Node 18+ | `wasm-2d` 核心 CTest 与 Web 模板编译（隔离 `EM_CACHE`） |
| `daScript` | `886801f9d006a878deb83de86f73f02545459338`（BSD-3-Clause，`DAS_LLVM_DISABLED=ON`） | 脚本可选模块与 AOT/热重载专项验收 |
| `RmlUi` | `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（MIT，`RMLUI_FONT_ENGINE=none`） | UI 可选模块与组合壳验收 |

在本机设置工具链根目录后运行以下命令。

```powershell
$env:NOVA_TOOLCHAIN_ROOT = "<toolchain-root>"
$out = Join-Path $env:TEMP ("nova-clean-build-" + [guid]::NewGuid())
python -B ci/verify_clean_build.py --output "$out" --jobs 4
```

本地运行须保留 `clean_build_report.json`、[CTest 发现检查](../../ci/check_ctest.py)记录、JUnit 及步骤日志。使用 `--with-runtime2d-integration` 另验 28 套 Runtime2D 测试、daScript、RmlUi 与 GPU / Null 路径。交付侧保留 `project_builder`、`export` 和 `web_host` 验证及 [C25-01 原子恢复与目录重叠测试](../../scripts/test_publish_recovery.py)。签发私钥只从受控凭据存储读取，禁止写入仓库或日志。

## 工程回归与产品放行

[终审脚本](../../tests/final-review/verify.py)的 `--tier` 选择本地累计执行范围，PR 4 套、Nightly 35 套、Release 41 套。全量批次另含 1 个构建档和 4 项门禁，按 `plan.json` 和逐项日志核对。`--inventory-only` 仅检查清单，成功时 `engineering_regression_gate=not_run`，在 `--gate-mode release` 下仍返回 2。缺少同版实测、独立复核或审批时禁止放行。

| 完整运行的判定 | `--gate-mode engineering` | `--gate-mode release` | 处理 |
| --- | --- | --- | --- |
| 工程失败 | 1 | 1 | 留存首个失败与日志，停止晋级 |
| 工程通过，产品被阻塞 | 0 | 2 | 查 `budget_audit.json` 中的 `gates.release_blockers`，保留阻塞并禁止发布 |
| 目标条件，工程通过且产品获批 | 0 | 0 | 再核对性能报告与对应目标的渠道授权 |

Release 必须使用 `--tier release --gate-mode release`，同时核对 `engineering_regression_gate=pass` 和 `product_release_gate=approved`。当前本地终审只生成未复核台账，不能导入独立批准。按[发布检查](../engineering/PRODUCTION_VALIDATION.md#发布检查)逐目标交证，产品保持阻塞。退出码 2 时继续收集性能对比，保留发布阻塞结果。

[桌面性能基线](../../ci/perf_baseline.json)保留 WASM 体积与 CHECK-02 资源淘汰两套共 14 个生效阈值。终审的 `perf_gate` 执行比较器单测。Nightly 与 Release 本地批次另用[性能比较器](../../ci/perf_regression_gate.py)的 `--require-all-suites` 核对本批两份实测报告。保留基线摘要、机器与驱动、构建档、原始样本、超限指标和结果。历史趋势与目标设备预算须分别复核。

按[技术债](../engineering/TECH_DEBT.md)与[二维产品验收](../../reports/m5/audit.md)核对 WASM ASan 与 UBSan、Windows/Android/iOS/Web 四平台真机与目标机交付记录及独立作者盲测（BLIND-03）。对[工业化审计](../engineering/AUDIT_20261216.md)的 REC-01 至 REC-05 保留历史输入，按当前制品重验失败后的下一次真实操作。缺证项保留待复核。

## 终审归档与回读

保留同批 `inputs.json`、`plan.json`、`budget_audit.json`、`budget_audit.md`、各项 `audit.json`、日志、原始报告及全部受检文件。特别保留 `rhi/artifacts/diff_report.json`、`fuzz04/wasm/recovery.log`、`rhi_gles3` 与 `vulkan_android` 探针及 `wasm-2d` 四份 `.a`。归档后用 `python -B tests/final-review/verify.py --verify-archive <dir>` 复核。回读缺件或摘要不符时保留失败，不可用另一批次的文件补齐。历史 M0/M1 样本在预算审计中逐项记录实际状态，按 `historical_only` 处理。

## 制品追溯与审计链

每次可交付构建与回归必须能从产出物反向追踪到源码摘要、工具链版本与原始验证记录：

1. **源码基线**：记录 `clean_build_report.json` 中的 `source_tree.file_count`、`source_tree.combined_sha256`、`source_tree.post_run_clean`（或终审 `inputs.json` 的 `revision`）。
2. **工具链与测试证据**：关联同一批次的 `toolchain.tools.*.version`、WASM JUnit 报告及其  `junit_sha256`、子步骤日志 `log_sha256` 与耗时。
3. **交付制品绑定**　核对 `build-manifest.json` 的 `buildId`、`delivery`、`artifacts[].sha256` 与签名。GAME-01 与 GAME-02 记录同一 Web 目录下 HTML、胶水、WASM、脚本和内容摘要。桌面与移动浏览器在同一制品上分别执行输入、故障、恢复和预算测试，核对原始记录。
4. **拒收条件**：任一环节缺失 SHA-256、出现 `post_run_drift`、跨批次拼接不同 `revision`、JUnit 缺项/跳过/失败、或清单摘要与实际可执行文件不一致时，该批次不得晋级或签发。

## 引擎交付检查点

| 环节 | 输入与操作 | 拒绝条件 |
| --- | --- | --- |
| 定义目标 | 固定平台、Profile、脚本档、依赖锁、源码摘要、工具链与能力闭包 | 未知版本、必需能力缺失或运行库混入工具依赖 |
| 构建和清点 | 按打包 §3 生成目标代码、绑定、Shader、内容与清单，保存链接图、大小、哈希、SBOM 和许可清单 | 发行包含开发 Probe、测试键、未声明可执行物或丢失必需资源 |
| 验收 | 同一制品跑冒烟、负例、恢复和相应设备矩阵 | 目标不匹配或缺少必要原始证据 |
| 发行审核 | 记录渠道、产品、地区、核验日期、依据、许可内容类型、签名和回退条件 | 仅有本地新题证据时不开启远程逻辑能力 |
| 候选与激活 | 隔离准备程序和内容包，健康检查后重验 revision，切换前保护仍有效的同代活动集合 | 候选失败、摘要漂移、签名或兼容错误 |

按 [ADR-0030](../adr/0030-pre-release-iteration.md)，跨代从源重建，无需保存前版程序。只有同代活动集合仍通过安全下限、吊销、程序与内容身份检查时才继续使用，并复测首次操作。否则停止激活并按[操作手册](RUNBOOK.md)修复。玩家进度持久化已按 ADR-0016 移出范围。
