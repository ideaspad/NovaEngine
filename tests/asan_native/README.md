# N02 Windows x64 原生核心测试与容器内存检测

本目录提供 Windows x64 MSVC C++20（`/W4 /WX /GR- /EHs-c-`，严格遵守 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL）原生核心测试与 Sanitizer 活性验证入口，落位 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 四平台验证补建，不改动根 `CMakeLists.txt`、`CMakePresets.json`、`ci/check_ctest.py` 或 `tests/final-review/` 登记表。

## 1. 独立 CMake + 5 维度原生核心与 Sanitizer 入口（`run_native_tests.py`）

包含独立工程 `CMakeLists.txt`、5 维度零 STL 探针 `native_san_probe.cpp` 与驱动脚本 `run_native_tests.py`：

- **Release + Debug 原生 x64 CTest**：编译并运行 Foundation / Memory / Handle / Container Rollback / Scene / VFX（`nova_native_foundation_tests`、`nova_native_handle_tests`、`nova_native_container_san_tests`、`nova_native_scene_tests`、`nova_native_vfx_data_tests`、`nova_native_vfx_purity_probe`、`nova_native_san_probe`）并校对 PE32+ x64 与 JUnit 报告。
- **5 维度实测**：Normal、Boundary、Failure（`oob_heap` / `oob_stack` / `uaf_heap` / `uaf_nova` / `invalid_handle` / `leak_nova` / Debug CRT `leak_raw`）、Recovery（OOM/提交回滚后恢复分配与执行）、Real Perf（QPC 高精度原生计时 + 0 泄漏）。
- **诚实 MSVC `/fsanitize=address` 探测**：若选定工具集含 `clang_rt.asan_dynamic-x86_64.dll` 等 x64 ASan 运行库，则全量构建 ASan Release CTest（13/13）并实跑 LIVE 负例探针（必须非零退出且产出对应 ASan 诊断）；若宿主缺少 x64 ASan 运行库，则诚实记录 `BLOCKED` 与真实编译/链接报错，绝不伪造 `LIVE`。

```powershell
# 1) 使用默认 vcvars64.bat（若工具集缺 x64 ASan 运行库则诚实报告 BLOCKED）
python -B tests/asan_native/run_native_tests.py --output "F:/NovaChecks/swarm-70e1620/n02-win-native-ctest/run-default"

# 2) 指定匹配版本 MSVC x64 ASan 运行库目录运行全量 LIVE ASan 校验（加 --require-asan 强制阻断缺库）
python -B tests/asan_native/run_native_tests.py --output "F:/NovaChecks/swarm-70e1620/n02-win-native-ctest/run-live-asan" --asan-root "<msvc-14.44-asan-root>" --require-asan

# 3) Python 契约单测（覆盖 verify.py 与 run_native_tests.py）
python -B -m unittest discover -s tests/asan_native -p "test_*.py" -v
```

## 2. 既有 SUST-01 MSVC ASan 入口（`verify.py`）

在 x64 MSVC 开发者命令行中从仓库根目录运行。需要 C++20、Windows SDK 和匹配工具集版本的 x64 AddressSanitizer 运行库、导入库与符号解析器。输出目录必须在仓外且为空。

```powershell
python -B tests/asan_native/verify.py --output "$env:TEMP/nova-n02-asan-$([guid]::NewGuid())"
python -B -m unittest discover -s tests/asan_native -p "test_*.py"
```

默认从 `VCToolsInstallDir` 读取 ASan。使用独立解压的同版 MSVC 组件时，通过 `--asan-root` 或 `NOVA_MSVC_ASAN_ROOT` 指向含有 `lib/x64` 和 `bin/Hostx64/x64` 的工具集版本目录。指定路径无效、运行库缺失或使用 x86 环境时将失败。

入口复用 [SUST01](../sust01_container_san/verify.py) 源码。先运行干净样例，再分别触发堆越界写、普通堆释放后使用和 Nova 分配器释放后使用。每个故障进程都须以指定退出码 86 结束，并在日志中给出对应的 ASan 错误类型、样例源码位置和完整摘要。随后对比 Release 和 ASan 两档的八组容器用例、检查计数、分配账本和指纹。输出包含 `summary.json`、编译与运行日志、二进制及调试符号。

通过范围限于上述 Windows CPU 样例。游戏包运行、图形设备、调试层、GBV、DRED 和 Web ASan、UBSan、LSan 各自独立验收。
