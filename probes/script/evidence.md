# TEST-001-01 `daScript` 双端编译、Standalone + Nano 对照与包体增量实验

## 1. 身份与预登记

- **日期与运行号**：2026-12-15，`run-20261215`
- **执行者 / 复核人**：`NovaLead-Script` / 独立复核待安排
- **追踪标识**：[TASK-001-01](../../specs/001-m0/tasks.md) · [FR-001-01](../../specs/001-m0/spec.md) · `TEST-001-01` · `P0-1` · `DAS-01`..`DAS-05`（[work.md](../../specs/001-m0/work.md)）
- **基线交接**：通过 [replay.py](../common/replay.py) 的 `replay.consume(..., "daScript")` 消费已复核的 `TASK-001-00` 产物目录 `C:/AA/.temp/NovaEngine/TASK-001-00/review-20261215/first`
  - `manifest.json` SHA-256：`42ff478461e763f755e49596ae2143676fedef7608b30b78b23660acb82a2bfa`
  - 共用空壳基准：`nova_m0.wasm` **578 B**（原始）/ **351 B**（Brotli `quality=11, lgwin=22`），JS 胶水 **0 B**
  - 输入日志：6 局、70 逻辑步（60 Hz 固定步长，无随机数、无墙钟），含冷态/越界/重试/耗尽/重启共 **4,185 项**逐返回值断言
- **锁定依赖**：`GaijinEntertainment/daScript` 提交 `886801f9d006a878deb83de86f73f02545459338`（BSD-3-Clause，零本地补丁，构建前后 `git status --porcelain` 为空），本地只读目录 `C:/AA/.temp/NovaEngine/deps/dascript-886801f9`
- **构建与证据目录**：`C:/AA/.temp/NovaEngine/TASK-001-01/run-20261215/`（仓库外目录；最终汇总清单见该目录 `manifest.json` 与 `commands.log`）

## 2. 构建、环境与工具链发现

- **主机环境**：Windows 10 (`10.0.19045-SP0`, x64)，无真机占用；测量范围仅覆盖本机 Windows x64 DLL 与 Node `wasm32`
- **实测工具版本**：
  - CMake `3.27.0-rc4` · Ninja `1.13.1` · Python `3.11.0` · Brotli `1.2.0`
  - Windows 原生：MinGW `g++ 15.1.0`（`F:\w64devkit\bin\g++.exe`）
  - WebAssembly：Emscripten `em++ 3.1.41`（`71634e036d20209a5d81c2b2171e145b44de1e12`）· Node `v26.8.1`
- **关键编译开关**：`DAS_LLVM_DISABLED=ON`、`Release`、`-O2`、`-fno-rtti`、`-ffunction-sections -fdata-sections -Wl,--gc-sections`；完整解释器档使用 `DAS_FUSION=2`、`DAS_ENABLE_EXCEPTIONS=1`（MinGW `-fexceptions`，Emscripten `-fwasm-exceptions -msimd128 -mnontrapping-fptoint`）并嵌入同提交 `daslib/builtin.das`（99,381 B）；Standalone + Nano 档使用 `-fno-exceptions`（`DAS_ENABLE_EXCEPTIONS=0`，`setjmp`/`longjmp`）并将 `nano/include` 置于 `include/` 之前。

### 上游与工具链实测发现（不改供应商源码，完整留痕）

1. **上游 `CMakeCommon.txt` 不支持 MinGW GCC**：直接用 `g++ 15.1.0` 配置上游 `CMakeLists.txt` 后构建 `libDaScriptNano` 失败（`probe-upstream-cmake/`）。根因：`CMakeCommon.txt:251` 在 `ELSEIF(WIN32)` 分支只识别非 MSVC 前端的 `Clang`，其余编译器落入 MSVC 分支，向 `g++` 传递 `/MP8 /utf-8 /Brepro /W4 /arch:AVX2 /Z7 -bigobj`，导致 `g++.exe: error: unrecognized command-line option '-bigobj'`。本次通过 [dascript_targets.cmake](dascript_targets.cmake) 直接编入同一提交未改动的上游源列表，零补丁通过双端编译。
2. **w64devkit MSVCRT 缺少 `_aligned_msize`**：`include/daScript/misc/platform.h:543` 在 `_WIN32` 下无条件调用 `_aligned_msize`，而 `w64devkit` 面向 MSVCRT（`< 0x900`），`<malloc.h>` 与 `libmsvcrt.a` 均未导出该函数。利用上游官方 `#ifndef DAS_ALIGNED_ALLOC` 扩展钩子（`platform.h:473`），通过自有 64B 对齐头封装 [mingw_aligned_alloc.hpp](mingw_aligned_alloc.hpp) 以 `-include` 注入，零补丁通过 MinGW x64 全量编译与 `nova_daslang_host.exe` 代码生成。
3. **Emscripten 3.1.41 的 `-msimd128` 与 JS `-fexceptions` 冲突**：解释器档初测使用 JS 异常（`-fexceptions`）+ `-msimd128` 时，Node 运行期在 `invoke_iii` 处抛出 `TypeError: type incompatibility when transforming from/to JS`——原因在于 `das::SimNode::eval` 返回 `vec4f`（`v128`），无法跨越 JS 异常跳板边界。改用原生 Wasm EH（`-fwasm-exceptions`）后全部 4,185 项与异常恢复通过。若目标微信基础库不支持 Wasm EH，需按 [PAL §4.1.2](../../docs/platform.md) 评估 `-D_TARGET_SIMD_SCALAR=1` 退化或 `setjmp`/`longjmp` 档位。
4. **Standalone AOT + Nano 的 C++ 模块边界（[scripting.md §6.3.1](../../docs/scripting.md)）**：检查上游 `daslib/aot_cpp.das:4679-4694` 与 `daslib/aot_standalone.das:394-413,765-767` 确认，凡脚本引用 `$` 之外的 C++ `das::Module`，生成器会自动输出 `#include "daScript/simulate/standalone_modules.h"` 与 `DECLARE_MODULE(...)`，拉入完整运行时模块注册表（不在 `nano/include` 内）。因此解释器档使用 `Module_NovaHost`（`ManagedStructureAnnotation<HostState>` + `addExtern`），Nano 档采用共享 `HostState` + POD `StepEventBatch` 宿主适配器（[host_a_nano.das](host_a_nano.das) + [standalone_bridge.cpp](standalone_bridge.cpp)），双端以 `static_assert` 锁定全部 10 个字段偏移，宿主回调 `HostBindings::onScoreEvent` 在两档均执行同一非空校验与事件派发。
5. **运行时 `daslib/builtin.das` 依赖**：提交 `886801f9` 的解释器在编译阶段要求加载 `daslib/builtin.das`（99,381 B），且 `DAS_FUSION=2` 要求宿主注册 `NEED_FUSION`；本探针在构建目录生成只读字节数组嵌入解释器产物，确保原生与 WASM 解释器零外部文件系统依赖且如实计入包体。

## 3. 复现命令

```powershell
# 完整重建 + 全量校验（默认在仓库外生成全部构建与 manifest.json）
python -B probes/script/run.py --output C:/AA/.temp/NovaEngine/TASK-001-01/run-20261215

# 复用已建产物快速复验全部 4 份二进制、头文件/链接图审计与 DAS-05 核算
python -B probes/script/run.py --skip-build --output C:/AA/.temp/NovaEngine/TASK-001-01/run-20261215

# 仓库规范、ADR-0012 STL 扫描与全部单测
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B -m unittest discover -s probes/script -p "test_*.py"
```

## 4. 逐项实测结果（DAS-01..05）

| 子项 | 判定 | 实测证据与反例 |
| --- | --- | --- |
| **DAS-01** 对齐宿主绑定布局 | **通过** | [host_state.hpp](host_state.hpp) 定义 `alignas(8)` 混合 32/64 位结构 `HostState`（含 64 位 `worldKey`/`entityHandle`）。Windows x64（`pointerSize=8`）与 Emscripten wasm32（`pointerSize=4`）四份二进制及 x64 生成的 `host_a_nano.das.h` 均产出完全一致的布局：`sizeof=48`、`alignof=8`、10 字段偏移 `[0, 4, 8, 12, 16, 20, 24, 32, 40, 44]`。公共头独立编译（`nova_script_public_check`）经 `ninja -t deps` 核验双端均零 `daScript` 与 STL 头泄漏。反例：`worldKey` 偏移错位（+4）、截断 `structSize=44`、降低 `align=4` 均在启动校验被拒（返回 `-10`）。 |
| **DAS-02** 双端解释执行 | **通过** | [host_a.das](host_a.das)（`options gen2` + `require nova_host` + `addExtern` 显式标注 `accessExternal`/`modifyExternal`）在 `CodeOfPolicies`（`no_unsafe=true`、`no_global_variables=true`、`no_init=true`、`no_init_check=false`、`stack=64 KiB`、`max_heap_allocated=4 MiB`、`max_string_heap_allocated=512 KiB`）下于 Windows x64 与 Node wasm32 跑通全部 6 局 / 70 步 / **4,185 项**回放断言。策略负例（可变全局、 `[init]`、`unsafe` 块）在双端均返回 `-12` 拒编。注入脚本 `panic(...)` 后宿主捕获并调用 `Context::restart()` 恢复（返回 `-20`），状态未污染（仍为 `tick=2, score=30, x=408, eventCount=3`），紧接着下一次合法调用 `nova_step(3, 1)` 返回 `0` 并推进至 `score=40, x=424, eventCount=4`，`nova_shutdown()` 返回 `0`。 |
| **DAS-03** Standalone 静态路径 | **通过** | 由本机 MinGW 编出的 `nova_daslang_host.exe` 执行 `utils/aot/main.das -- -ctx host_a_nano.das standalone_gen/ -cross_platform` 生成 C++（`host_a_nano.das.h` 11,848 B / `.cpp` 25,727 B），在无编译器前端下编入 Windows x64 DLL 与 Emscripten wasm32。两目标均通过全部 **4,185 项**回放断言且与解释器逐 tick 一致；`nova_select_program(0)` 通过，`nova_select_program(99)` 拒载未知程序（返回 `-30`），随后已加载的 `host_a` 继续推进 `nova_step(2, 1)` 返回 `0`；`nova_test_policy` 在无前端静态档返回结构化不支持码 `-50`。 |
| **DAS-04** Nano 裁剪对照 | **通过** | `nova_script_nano` 链接 `libDaScriptNano`，经 `static_assert(DAS_ENABLE_EXCEPTIONS == 0)` 与 `ninja -t deps` 核验双端均选中 `nano/include/daScript/simulate/simulate.h` 与 `nano/include/daScript/das_config.h`、无完整库同名头泄漏。链接图 `.map` 审计确认：`nova_script_interp.map` 包含 `das_yyparse`/`das2_yyparse`/`compileDaScript`/`Module_BuiltIn`/`simulateProgram`，而 `nova_script_nano.map`（Native 与 WASM）中上述编译器/前端符号全部为 **0 命中**。缺少必选宿主绑定 `HostBindings::onScoreEvent` 均被拒绝（返回 `-40`，不静默降级默认值）。Nano 的 `setjmp`/`longjmp` 异常注入与后续步恢复在双端均通过。 |
| **DAS-05** 核算脚本增量 | **通过** | 按锁定参数 Brotli `quality=11, lgwin=22` 对每档 `.wasm` 与 `.js` 胶水逐文件独立压缩并对照已复核 `TASK-001-00` 空壳计算精确增量（下表）。负例：遗漏 `js` 清单键或缺失胶水文件均触发 `account_tier_deliverables` 校验失败（单测与 `run.py` 实测双验证）。 |

## 5. 两档性能、符号与包体对照表

### 5.1 WASM 包体与增量（对比 `TASK-001-00` 空壳：578 B 原始 / 351 B Brotli）

| 产物档位 | `.wasm` 原始 | `.wasm` Brotli | `.js` 胶水原始 | `.js` 胶水 Brotli | 合计原始（`.wasm+.js`） | 合计 Brotli（`.wasm+.js`） | 仅 `.wasm` 相对空壳增量（原始 / Brotli） | 含胶水相对空壳增量（原始 / Brotli） | 对照 1.2 MB 参考线（仅 `.wasm` Brotli） |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| 共用空壳（`TASK-001-00`） | 578 B | 351 B | 0 B | 0 B | 578 B | 351 B | 0 B / 0 B | 0 B / 0 B | 基线 |
| **完整 `libDaScript` 解释器 WASM** | 20,385,293 B | 1,556,358 B | 104,678 B | 23,608 B | 20,489,971 B | 1,579,966 B | +20,384,715 B / +1,556,007 B | +20,489,393 B / +1,579,615 B | **超限**（+356,358 B，尚未计入核心与 RmlUi） |
| **Standalone AOT + `libDaScriptNano` WASM** | 84,729 B | 27,666 B | 16,522 B | 4,206 B | 101,251 B | 31,872 B | +84,151 B / +27,315 B | +100,673 B / +31,521 B | **满足**（仅占 1.2 MB 参考线的 2.3%） |

> **关键包体观察**：在 `-O2`、`DAS_FUSION=2`、全内置模块与嵌入 `daslib/builtin.das`（99,381 B）配置下，完整解释器单模块 `.wasm` Brotli 为 **1,556,358 B**（约 1.56 MB），已超过 [roadmap.md §4.1.1](../../docs/roadmap.md) 的 1,200,000 B 同壳参考目标。后续在 `TASK-001-07`（COST）和 `TASK-001-08`（REST）需专项量化 `-Oz`、关闭/降级 `DAS_FUSION`、裁剪非必需内置模块（`ast_serialize`/`network`/`uriparser`/`debugger`/`jobque`/`dasbind`）及独立反序列化读取端的实际削减幅度。而 `Standalone + Nano` 仅 **27,666 B** Brotli（原始 84,729 B），体积开销极低。

### 5.2 初始化耗时与符号面对照

| 产物 | 平台 | 二进制大小（原始） | 实例化 / 加载耗时 | 首次 `nova_reset` 耗时 | 总初始化耗时 | 全量 4,185 项回放耗时 | WASM Imports / Exports |
| --- | --- | ---: | ---: | ---: | ---: | ---: | --- |
| `nova_script_interp.dll` | Windows x64 (MinGW) | 177,320,311 B | 1.412 ms | 16.328 ms | 17.740 ms | 18.887 ms | N/A (PE DLL) |
| `nova_script_nano.dll` | Windows x64 (MinGW) | 991,626 B | 0.436 ms | 0.054 ms | 0.490 ms | 2.332 ms | N/A (PE DLL) |
| `nova_script_interp.wasm` | Emscripten wasm32 (Node) | 20,385,293 B | 58.657 ms | 149.461 ms | 208.117 ms | 154.106 ms | 34 imports / 63 exports |
| `nova_script_nano.wasm` | Emscripten wasm32 (Node) | 84,729 B | 2.562 ms | 0.571 ms | 3.134 ms | 4.019 ms | 9 imports / 30 exports |

- **`wasm_nano` 仅 9 个导入符号**：`env._emscripten_throw_longjmp`、`env.abort`、`env.emscripten_memcpy_big`、`env.emscripten_resize_heap`、`env.exit`、`env.invoke_iii`、`env.invoke_iiiiii`、`env.invoke_vjjiiii`、`wasi_snapshot_preview1.fd_write`；无 `dlopen`、无 POSIX 文件系统 syscall、无时钟/网络/环境导入。
- **`wasm_interp` 34 个导入符号**：包含 `dlopen`/`__dlsym`、POSIX 文件系统 syscall（`__syscall_openat`/`stat64`/`getcwd` 等）、时间与 `wasi_snapshot_preview1`（`environ_*`/`fd_*`/`proc_exit`）。完整导入导出清单见 `C:/AA/.temp/NovaEngine/TASK-001-01/run-20261215/manifest.json`。

### 5.3 制品摘要与规范检查

- `nova_script_interp.dll` SHA-256：`a9f5de7d66e52d417f00f4564272e52509519d7e4f3b8d621e56c1b2da59cf9d`
- `nova_script_nano.dll` SHA-256：`5c768051d59643d9cbb7d233a670f6e47fa1b8e98820211992ba069ae156c1c8`
- `nova_script_interp.wasm` SHA-256：`48a67307562121c4b5593af5233241c5a5e70eea62b439e042d6543ebc88e57a`
- `nova_script_interp.js` SHA-256：`7dc9f5fe9e02e6652b6f662e1b32a354dc6d0604b68fe627e8d474b4f0e8a44c`
- `nova_script_nano.wasm` SHA-256：`6f8e2cd8901fe68e57a660be07c7952bdd5da550e7d163534cdc538bae256470`
- `nova_script_nano.js` SHA-256：`3fdedb385879ff98554dc134e44ed2ac860959ddfd0e821f7c2609f228c2c65f`
- `python scripts/check_docs.py`：通过（`probes/script/` 零 ADR-0012 STL 违规）。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：43/43 通过。
- `python -B -m unittest discover -s probes/script -p "test_*.py"`：5/5 通过。

## 6. 适用边界与明确未覆盖范围

- **未覆盖项**：真实浏览器（WebGL2）、微信小游戏真机及基础库（含真机对 Wasm EH `-fwasm-exceptions`、内存驻留与冷启动的实际支持）、与 RmlUi 的同壳合编（`TASK-001-05`）、封存后动态换题 A→B→A（`TASK-001-06`）、离线序列化 Program 与独立读取端（`TASK-001-08`），以及 ASan/UBSan（留待独立内存安全专项）。
- **结论边界**：本批数据证明 `DAS-01`..`DAS-05` 在本机 Windows x64（MinGW GCC 15.1.0）与 Node `wasm32`（Emscripten 3.1.41）上全部实测通过；同时提前暴露了完整解释器档在 `-O2 + DAS_FUSION=2` 下单模块 Brotli 已达 `1.56 MB`、超过 `1.2 MB` 参考目标的客观事实，不得将其外推为微信真机或最终动态壳预算已达标。
- **下一步**：提交独立复核人复跑 `probes/script/run.py` 与 `probes/script/test_script_probe.py`；后续在 `TASK-001-07`/`TASK-001-08` 评估解释器体积裁剪与独立反序列化路径。

## 7. 2026-12-15 独立复核签收（PASS）

由集成负责人（独立于实现子智能体 `NovaLead-Script`）独立复跑 `probes/script/test_script_probe.py`（5/5 通过）、`probes/script/run.py --skip-build --output C:/AA/.temp/NovaEngine/TASK-001-01/run-20261215`（4 份双端二进制共 4 × 4,185 项回放与负例全通）及 `scripts/check_docs.py`（零 ADR-0012 违规），确认上游 `daScript 886801f9` 零补丁、完整解释器 WASM Brotli `1,556,358 B`（超 1.2 MB 红线如实记录）与 Standalone+Nano WASM Brotli `27,666 B` 数据真实可复现，准予签收 `TASK-001-01`（`DAS-01..05`）为 **Done**，随即解锁 `TASK-001-08`（`REST-01..03`）。
