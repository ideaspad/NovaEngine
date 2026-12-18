# NovaEngine 本地工程门禁与性能回归

按 [ADR-0023](../docs/adr/0023-drop-remote-ci-repro.md)，在 GameEngine 根目录使用 Python 3.11+ 执行本地验证。构建、回归和产品放行分别留证。完整要求见[验证指南](../docs/engineering/TESTING.md)。

## 本地回归档位

[终审聚合器](../tests/final-review/verify.py)按 `--tier` 累加套件。每次执行使用新的仓外输出目录。运行清单审计时加 `--inventory-only`，实际回归时去掉该选项。

| 档位 | 核查内容 |
| --- | --- |
| `pr` | 文档、脚本、终审与本地门禁单测，WASM 30/30 CTest，Web 宿主、兼容性和着色器套件 |
| `nightly` | 增加 Runtime2D 28 套件、GPU、长稳、窗口栈三档等验证。用同批包体与资源驱逐结果按第 2 节复核全部 14 项性能指标 |
| `release` 或 `all` | 纳入完整注册表，含 Android 与设备相关套件（Windows/iOS 原生正式套件随 [ADR-0024](../docs/adr/0024-four-platform-delivery.md) 代码落地扩充）。复核所有性能指标，按第 3 节区分工程判定与产品放行 |

本地隔离构建单独执行第 1 节命令。脚本测试覆盖 [C25-01 发布中断恢复和目录重叠](../scripts/test_publish_recovery.py)。按 [ADR-0024](../docs/adr/0024-four-platform-delivery.md)，Windows、Android、iOS、Web（桌面与移动浏览器）均为正式游戏交付与开发验证目标，各平台结果独立留证、互不替代。产品放行还要求各适用目标平台的冷启与长稳证据、独立作者盲测及独立发布审批。

## 1. 本地隔离干净构建与全集成档位（[verify_clean_build.py](verify_clean_build.py)）

将源码树复制到仓外隔离目录（排除构建缓存与临时产物，冻结 SHA-256 并在运行后复核 `post_run_clean == true` 与 `post_run_drift == []`），依次执行文档与 STL 检查、`scripts` / `project_builder` / `final-review` / `ci` 全部单测、`perf_regression_gate.py --self-test`，以及 Emscripten wasm32 30/30（隔离 `EM_CACHE`）CTest 发现与 JUnit 核对。追加 `--with-runtime2d-integration` 可在同一干净隔离拷贝中直接构建并运行 [engine/runtime_2d/verify.py](../engine/runtime_2d/verify.py)（启用真实 `daScript 0.6.6` + `RmlUi 6.1` + WASM/Chrome WebGL2 集成回归），追加 `--with-android-ndk` 可选复核 Android NDK `arm64-v8a` 引擎构建：

```powershell
$env:NOVA_TOOLCHAIN_ROOT = "C:/AA/.temp/NovaEngine/TASK-008-03/toolchain"
# 离线 Emscripten WASM 30/30 核心干净构建
python -B ci/verify_clean_build.py --output "C:/AA/.temp/NovaEngine/adr21_w2_clean_build" --jobs 4

# 含真实 daScript + RmlUi + WASM/WebGL2 Runtime2D 的全集成干净构建
python -B ci/verify_clean_build.py --with-runtime2d-integration --output "C:/AA/.temp/NovaEngine/adr21_w2_clean_build_rt2d" --jobs 4
```

单测见 [test_verify_clean_build.py](test_verify_clean_build.py)。

需要复用指定 Emscripten 缓存时，设置 `NOVA_EM_CACHE_SEED` 指向与编译器匹配的缓存根目录。显式目录优先于 SDK 内置缓存，不存在时停止并报告路径错误。构建器单测、核心构建和可选的 Runtime2D 集成在输出目录分别使用独立副本。不要把不同修订的编译器与系统库拼成正式验收工具链。

## 2. 自动化性能与包体回归门禁（[perf_regression_gate.py](perf_regression_gate.py)）

基于实测独立复核基线 [perf_baseline.json](perf_baseline.json) 核对包体与资源驱逐两组共 14 项指标，任一预算超标、性能退化超容忍百分比、必需字段缺失、非有限值或 `overshoot > 0` 均返回非零退出码并输出结构化 Markdown / JSON 趋势报告：

- `wasm_budget_2d`：Nano AOT 与 `.nvprog` 档 `.wasm` 及首包 Brotli（`q=11, lgwin=22`）`<= 1,200,000 B` 硬门禁 + 零编译器符号 + `+10%` 回归拦截。
- `check02_asset_evict`：WASM 4,096 项驱逐 `scan_passes == 1`、`slot_scans <= 4,096`、暂存瞬时超调/竞抢超调/无谓分配/泄漏全为 `0` 硬门禁 + P50 耗时回归阈值。原历史 MinGW Native 的 8 个阈值目前保存在 `archived_adr0021_native_metrics` 中，待按 [ADR-0024](../docs/adr/0024-four-platform-delivery.md) 重建 Windows 原生构建门禁后单列恢复。

```powershell
# 运行门禁单元测试与基线自检
python -B -m unittest discover -s ci -p "test_*.py" -v
python -B ci/perf_regression_gate.py --self-test --baseline ci/perf_baseline.json

# 将 $batch 设为同一轮完整终审的输出目录，使用原始数据核对 14 项指标
python -B ci/perf_regression_gate.py `
  --baseline ci/perf_baseline.json `
  --wasm-budget "$batch/wasm_budget_2d/run/summary.json" `
  --check02 "$batch/check02_asset_evict/run/summary.json" `
  --require-all-suites `
  --report-md "$batch/perf_regression_report.md" `
  --report-json "$batch/perf_regression_report.json"
```

合并两组 14 项指标时，两个输入均须来自本批。单独运行两个性能专项时，在各专项退出后立即计算 SHA-256，记录在同一根目录的 `performance_inputs.json` 中，字段为 `revision`、`batch_id` 和按套件名索引的 `sha256`。两个原始文件的相对路径为 `<suite>/summary.json`。终审使用 `plan.json` 和 `<suite>/audit.json` 绑定同一修订、批次和 `summary_sha256`，原始文件位于 `<suite>/run/summary.json`。缺少批次记录的单份历史输入仅可独立诊断。`--metrics-json` 和 `--self-test` 均不能替代 `--require-all-suites` 的原始文件。

单测见 [test_perf_regression_gate.py](test_perf_regression_gate.py)。

## 3. 终审注册表、双门禁治理与全量清单归因（[tests/final-review/verify.py](../tests/final-review/verify.py)）

正式套件以终审注册表为准。终审聚合器在 `inventory.{json,md}` 中将全部未纳入入口结构化归类为 `covered_by_parent_suite` / `device_or_external_blocked` / `legacy_or_manual_probe` / `uncategorized`（强制要求 `uncategorized == 0`），并显式分离两类门禁：

- `engineering_regression_gate`（`pass` / `fail` / `not_run`）：衡量已选工程回归套件、Emscripten WASM 30/30 构建、文档与完整性检查是否全绿。
- `product_release_gate`（`approved` / `blocked` / `fail`）：工程失败时为 `fail`。仅核对清单，或工程通过但仍缺预算、真机、盲测或独立审批证据时为 `blocked`。
- `--gate-mode engineering`（默认，兼容既有自动化回归）：完整工程回归通过时返回 `0`。清单审计返回 `0` 仅表示清单完整，工程回归仍为 `not_run`。
- `--gate-mode release`（Release 阶段强制启用）：**fail-closed**——仅当 `engineering_regression_gate == pass` 且 `product_release_gate == approved` 时返回 `0`；工程失败返回 `1`，产品放行阻塞返回 `2`，杜绝未放行版本被误判为可发布。

```powershell
python -B -m unittest discover -s tests/final-review -p "test_*.py" -v
# 工程回归视角清单审计（exit 0，报告醒目标注 product_release_gate=BLOCKED，uncategorized=0）
python -B tests/final-review/verify.py --inventory-only --tier release --gate-mode engineering --output "C:/AA/.temp/NovaEngine/w4_ci/inventory"
# 产品放行门禁（fail-closed：存在未验证真机/渠道阻塞项时返回 exit 2）
python -B tests/final-review/verify.py --inventory-only --tier release --gate-mode release --output "C:/AA/.temp/NovaEngine/w4_ci/inventory_release"
```

## 4. 根工程 30/30 WASM CTest 契约核对（[check_ctest.py](check_ctest.py)）

根工程默认配置有 11 个单元测试和 5 个纯度探针（共 16 项，用 `--default` 核对）。完整构建档显式保留 `SCRIPT_CAPACITY` 并开启六组扩展（`ASSET`、`INPUT`、`AI_PROBE`、`DIAGNOSTICS`、`PACKAGING`、`VFX`；存档系统已按 ADR-0016 移出，自研动画已按 ADR-0020 移出）。Emscripten wasm32 完整档预期 **30 项**（19 单元测试 + 11 纯度探针）。

```powershell
$buildDir = Join-Path $env:TEMP ("nova-wasm-" + [guid]::NewGuid())
$emRoot = Split-Path -Parent (Get-Command em++).Source
$nodeExe = (Get-Command node).Source
$modules = 'SCRIPT_CAPACITY','ASSET','INPUT','AI_PROBE','DIAGNOSTICS','PACKAGING','VFX'
$options = $modules | ForEach-Object { "-DNOVA_BUILD_${_}_TESTS=ON" }
cmake -S . -B "$buildDir" -G Ninja -DCMAKE_BUILD_TYPE=Release `
  "-DCMAKE_TOOLCHAIN_FILE=$((Join-Path $emRoot 'cmake/Modules/Platform/Emscripten.cmake').Replace('\','/'))" `
  "-DCMAKE_CROSSCOMPILING_EMULATOR=$($nodeExe.Replace('\','/'))" `
  -DNOVA_BUILD_HEADLESS=ON -DNOVA_BUILD_RENDERING=ON -DBUILD_TESTING=ON @options
cmake --build "$buildDir" --parallel 4
python -B ci/check_ctest.py "$buildDir"
ctest --test-dir "$buildDir" --output-on-failure --no-tests=error --output-junit "$buildDir/nova-wasm.xml"
python -B ci/check_ctest.py "$buildDir" --junit "$buildDir/nova-wasm.xml"
```

`ci/check_ctest.py` 默认校验 `wasm32-emscripten`，兼容显式 `--wasm`。按照 [ADR-0024](../docs/adr/0024-four-platform-delivery.md)，Windows 默认档用 `python -B ci/check_ctest.py "$buildDir" --target windows --backend D3D12 --default --junit "$buildDir/tests.xml"` 核对 16 项测试、`windows-x64-msvc` 标签和构建目录中的 x64 PE 程序。旧 `--native` 和 `windows-x64-mingw` 仍拒载。Android、iOS 需要设备执行器，主机 CTest 不接受移动端标签。修改固定构建档位时须同步复核 [check_ctest.py](check_ctest.py)、[NovaTests.cmake](../cmake/NovaTests.cmake) 与[反例测试](../scripts/test_ctest_discovery.py)。

## 5. N00 后端静态库独立构建

[verify_clean_build.py](verify_clean_build.py) 传入 `--target` 后只在干净副本中编译指定后端，记录 CMake 配置、构建命令、归档摘要和源码一致性。报告范围为 `backend-archive-only`，不计入完整 Web 工程门禁、图形运行、真机或产品放行。以下命令分别在对应工具链的环境中执行，每次使用新的仓外输出目录。

```powershell
python -B ci/verify_clean_build.py --target web --backend WebGL2
# x64 MSVC 开发环境
python -B ci/verify_clean_build.py --target windows --backend D3D12
python -B ci/verify_clean_build.py --target android --backend GLES3 --android-ndk "$env:ANDROID_NDK_HOME"
python -B ci/verify_clean_build.py --target android --backend Vulkan --android-ndk "$env:ANDROID_NDK_HOME" --vma-include "$env:NOVA_VMA_INCLUDE"
# macOS、Xcode 和 iPhoneOS 真机 SDK
python -B ci/verify_clean_build.py --target ios --backend Metal
```

目标和后端区分大小写。Android 必须指定后端，Vulkan 还需要包含 `vk_mem_alloc.h` 的目录。显式工具链、NDK 或缓存种子路径无效时直接报错。省略 `--target` 保留完整 Web 校验及可选 `--with-android-ndk`，该模式可单独用 `--android-ndk` 指定 NDK 路径。
