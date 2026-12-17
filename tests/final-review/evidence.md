# TASK-006-03 · 二维引擎最终回归与预算复核

本目录维护 REG-01、REG-02 的本地回归入口。验收范围见[验证标准](../../docs/roadmap.md)、[ADR-0020](../../docs/adr/0020-core-scope.md) 和 [ADR-0021](../../docs/adr/0021-drop-native-windows.md)。根构建使用 `wasm-2d`。注册、执行和发布审批分别记录。

## 套件与验证对象

[聚合器](verify.py)注册 41 项，包含 CORE 8 项、PLATFORM 8 项、SPECIAL 6 项和 INDUSTRIAL 19 项。下表给出调度范围，不代表实际执行结果。

| 档位 | 本档新增 | 累计 | 主要对象 |
|---|---:|---:|---|
| PR | 4 | 4 | [Web 宿主](../web_host/verify.py)的生命周期、输入和退出，实体句柄兼容、ABI 兼容与着色器运行时 |
| Nightly | 31 | 35 | 引擎、工具、UI、GPU、脚本、内存与运行时回归 |
| Release / All | 6 | 41 | [C41 换包](../c41_swap/verify.py)、[Android 开发壳](../android/verify.py)、GLES3、Android Vulkan、[设备](../device/verify.py)与[设备终审](../final-device/verify.py) |

文档、脚本、聚合器及性能门禁四项检查和根构建档位单独计数。当前没有另外注册的独立取证脚本。清除测试入口后，独立工程交付、固定步一致性、图形回归仍须提供同一 Web 制品的实测证据。预算和浏览器矩阵也继续检查冷启动、上下文恢复、帧呈现与长稳。通用宿主和本地工程结果不能抵消这些发布缺口。

## C26-01 校准范围

按 [ADR-0023](../../docs/adr/0023-drop-remote-ci-repro.md)，从本地验证器、构建档和检查入口核对 PR、Nightly、Release 分母。每层终审计划含四项检查和一个 WASM 构建，累计 9、40、46 项。清单只核对输入，工程结果保留 `not_run`，产品保留 `blocked`。

- 原窗口栈聚合器要求四档。真实三档报告会报 `ui_window_stack 4-target parity failed`，补空 `native` 却能通过。当前逐档核对 WASM Release、ASan、UBSan 的九组输出、分配释放、指纹与总日志，任一缺项或混入旧档均拒绝。
- [图形聚合](gpu_metrics.py)核对 WebGL2 捕获、恢复、等价性和负例。[工业套件聚合](industrial_metrics.py)核对各自的实际构建档与检测器。Runtime2D 与[干净构建](../../ci/verify_clean_build.py)复用同一判据，按生产者当前的 28 组 Node 测试和独立 Chrome 检查统计。
- GLES3 和 Vulkan Android 的原始入口仍包含 Windows 编译与 PE 检查。终审保留原始注册名及来源，由 [NDK 入口](android_ndk.py)执行 Android 头检查和双 ABI 构建、ELF 及符号审计，每项 14 个检查。真机运行与移动浏览器证据另计。
- 实跑批次用 `plan.json` 的 `revision`、`batch_id` 和预期名称逐一核对，回读各项日志、报告和性能摘要。C26-02 独立复核人应在 C22-05 就绪后使用新目录执行同版工程回归，另列未测项目和产品缺证。

## 复核方法

在 GameEngine 下用 Python 3.11+ 执行。每次指定新的输出目录。前三条命令只运行[聚合器单元测试](test_final_review.py)或清点入口，第四条会启动完整构建和设备测试，最后一条只读回查该批归档。

```powershell
python -B -m unittest discover -s tests/final-review -p "test_*.py" -v
python -B tests/final-review/verify.py --inventory-only --tier all --gate-mode engineering --output C:/AA/.temp/NovaEngine/TASK-006-03/inventory-2d
python -B tests/final-review/verify.py --inventory-only --tier release --gate-mode release --output C:/AA/.temp/NovaEngine/TASK-006-03/inventory-release
python -B tests/final-review/verify.py --tier release --gate-mode release --output C:/AA/.temp/NovaEngine/TASK-006-03/regression-2d
python -B tests/final-review/verify.py --verify-archive C:/AA/.temp/NovaEngine/TASK-006-03/regression-2d
```

- 清单模式输出 `inventory.json` 和 `inventory.md`。工程模式检查当前目录的脚本与分类。清单齐备时退出码为 0，工程回归仍记为 `not_run`。发布模式仅清点时保持 `blocked`，退出码为 2。清单有缺项时工程模式退出 1，发布模式仍退出 2。
- 完整模式在 `inputs.json` 固定源码与路径重定位，在 `plan.json` 记录分母。逐项核对命令、退出码、日志、结构化产物和证据摘要。根构建使用 [CTest 校验器](../../ci/check_ctest.py)。汇总见 `budget_audit.json` 与 `budget_audit.md`。
- 工程回归失败时退出码为 1。工程回归通过后，工程模式返回 0，发布模式还须核实预算、终端及渠道证据。缺少必要证据时发布模式返回 2。

## P1-02 归档与回读

保留整批输出。以 `budget_audit.json` 所在目录为根，`evidence_files` 将相对路径映射到 SHA-256。清单包含 `inputs.json`、`plan.json`、各项 `audit.json`、日志、结构化报告及构建输出。尤其要保留 `rhi/artifacts/diff_report.json`、`fuzz04/wasm/recovery.log`、两个 Android 套件各自双 ABI 的探针、`wasm-2d` 的四份静态库、CMake 缓存与 JUnit。整目录搬迁时保持内部结构。

回读按原档位重建预期集合，通过 `batch_gate` 逐项调用 `verify_evidence`，比对修订、批次、指标和实际读取文件的摘要。成功返回 0，缺件、摘要漂移、混批或旧归档缺少清单返回 1。回读不编译、不改写原档案，也不授予产品批准。14 项性能指标按[本地性能门禁](../../ci/README.md)另行复核。

## 历史证据边界

[组合实验](../../probes/cost/evidence.md)与 [C41](../c41_swap/evidence.md)记录封存环境的包体与 Chrome 启动样本。完整回归给四个独立模块和组合壳标记 `scope=historical_only`，分别保留实际核验状态与失败原因。仓外历史材料不参与本批工程判定，当前 C41 实测和仓内证据仍须通过。历史设备成绩只适用于当时的构建，当前 [Android 开发壳](../android/evidence.md)需单独取得真机证据。桌面浏览器、软件渲染、Node/WASM 和离线 APK 审计均不能据此确认移动浏览器性能或产品放行。
