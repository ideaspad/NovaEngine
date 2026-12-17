# TEST-001-08 `daScript` 离线程序序列化与独立读取端实验（P0-1 第三实验线）

## 1. 身份与预登记

- **日期与运行号**：2026-12-15，`run-20261215`
- **执行者 / 复核人**：`NovaLead-Restore` / 独立复核待安排
- **追踪标识**：[TASK-001-08](../../specs/001-m0/tasks.md) · [FR-001-08](../../specs/001-m0/spec.md) · `TEST-001-08` · `P0-1` · `REST-01`..`REST-03`（[work.md](../../specs/001-m0/work.md)）
- **基线交接**：通过 [replay.py](../common/replay.py) 的 `replay.consume(..., "daScript")` 消费已复核的 `TASK-001-00` 产物目录 `C:/AA/.temp/NovaEngine/TASK-001-00/review-20261215/first`
  - `manifest.json` SHA-256：`42ff478461e763f755e49596ae2143676fedef7608b30b78b23660acb82a2bfa`
  - 共用空壳基准：`nova_m0.wasm` **578 B**（原始）/ **351 B**（Brotli `quality=11, lgwin=22`），JS 胶水 **0 B**
  - 对照参照（[TASK-001-01 证据](../script/evidence.md)）：完整 `libDaScript` 解释器 WASM 为 **20,385,293 B** 原始 / **1,556,358 B** Brotli（JS 胶水 `104,678 B / 23,608 B`，首次初始化 `208.117 ms`）；Standalone AOT + Nano 为 **84,729 B** 原始 / **27,666 B** Brotli
  - 输入日志：6 局、70 逻辑步（60 Hz 固定步长，无随机数、无墙钟），共 **4,185 项**逐返回值断言
- **锁定依赖**：`GaijinEntertainment/daScript` 提交 `886801f9d006a878deb83de86f73f02545459338`（BSD-3-Clause，**零本地补丁**，构建前后 `git status --porcelain` 为空），本地只读目录 `C:/AA/.temp/NovaEngine/deps/dascript-886801f9`
- **构建与证据目录**：`C:/AA/.temp/NovaEngine/TASK-001-08/run-20261215/`（仓库外目录；汇总清单 `manifest.json`、构建运行日志 `commands.log`、MinGW 链接审计 `native/c40_mingw_linker_audit.log`）

## 2. 构建、环境与上游解耦发现

- **主机环境**：Windows 10 (`10.0.19045-SP0`, x64)，无真机占用；测量范围覆盖本机 Windows x64 DLL 与 Node `wasm32`
- **实测工具版本**：
  - CMake `3.27.0-rc4` · Ninja `1.13.1` · Python `3.11.0` · Brotli `1.2.0`
  - Windows 原生：MinGW `g++ 15.1.0`（GNU `ld.exe`）
  - WebAssembly：Emscripten `em++ 3.1.41`（`wasm-ld`，提交 `71634e036d20209a5d81c2b2171e145b44de1e12`）· Node `v26.8.1`
- **关键编译开关**：`DAS_LLVM_DISABLED=ON`、`Release`、`-fno-rtti`、`-ffunction-sections -fdata-sections -Wl,--gc-sections`、`DAS_ENABLE_EXCEPTIONS=1`（MinGW `-fexceptions`，Emscripten `-fwasm-exceptions -msimd128 -mnontrapping-fptoint`）。**读取端（`C30`/`C40` 及变体）均不嵌入 `daslib/builtin.das`、不包含任何 `.das` 源码，并将 `das::setDasRoot("__nova_no_source_root__")` 指向不存在路径，在空工作目录运行。**

### 上游解耦实测发现（零供应商补丁，完整留痕）

1. **`das::simulateProgram` 人为绑定 `ast_parse.cpp`**：上游教程 `14_serialization.cpp` 调用的 `das::simulateProgram(program, ctx, logs)` 仅是 `src/ast/ast_parse.cpp:2780` 中的一行转发函数（`return program->simulate(context, logs, sharedStack);`）。`C30` 保留该官方包装入口；`C40` 直接调用 `program->simulate(*ctx, logs)`，彻底绕开对 `ast_parse.cpp` 的直接调用。
2. **Emscripten `wasm-ld` 实现零补丁完全剥离前端（`C40` 全部成功）**：在 `wasm32` 目标上，`wasm-ld --gc-sections` 先按根可达性裁剪未引用函数段再检查死段重定位。剔除全部 **44 个**词法/语法解析、类型推导、优化器、AST 反射与非必需模块源文件（`ds_parser.cpp`、`ds2_parser.cpp`、`ds_lexer.cpp`、`ds2_lexer.cpp`、`parser_impl.cpp`、`ast_parse.cpp`、`ast_infer_type*.cpp`、`ast_optimize.cpp`、`ast_compile_modules.cpp`、`module_builtin_ast*.cpp`、`network`/`uriparser`/`dasbind`/`jobque` 等）后，`nova_restore_isolated`（`C40`）、`C40-NoFusion` 与 `C40-NoFusion-Oz` 均**零补丁编译链接通过**，链接图 `.map` 审计确认前端编译器符号计数为 **0**。
3. **MinGW GNU `ld.exe` 的预 GC 死段耦合链（如实记录，不伪造）**：在 Windows x64（MinGW GNU `ld.exe`）上，链接器在执行 `--gc-sections` 之前会解析已拉入 `.obj` 中所有死代码段的重定位。因此排除 `ast_parse.cpp` 构建 `nova_restore_isolated` 时链接失败（`exit=1`，完整日志留存 `native/c40_mingw_linker_audit.log`），得到**精确最短依赖链**：
   - **主前端耦合链**：`restore_reader.cpp.obj` → `das::AstSerializer::serializeScript` (`module_builtin_ast_serialize.cpp.obj`) → [同 TU 死段，未被调用] `das::ast_module_cache_record` (`src/builtin/module_builtin_ast_serialize.cpp:4454`) → `das::extractModuleCacheRecord` (`src/ast/ast_parse.cpp:1140`)。
   - **同级死段耦合**：
     - `aot_library.cpp.obj` → `das::makeAotJitNode` (`jit_runtime.cpp.obj`) → [死段] `das::dasbind_get_library` (`module_builtin_dasbind.cpp:895`) 与 `das::jobque_teardown_or_exit_after_panic` (`module_builtin_jobque.cpp:1795`)；
     - `ast_simulate.cpp.obj` (`:3696`) → `das::spendFoldingLoopBudget` (`ast_const_folding.cpp.obj`) → [死段 `ConstFolding`] `ast_effects.cpp` / `ast_derive_alias.cpp` / `ast_generate_typed.cpp` / `ast_generate.cpp`。
   - **判断**：上述均为上游单 TU 混装死函数导致的 GNU `ld` 静态链接耦合，**不是运行时逻辑依赖**（已在 Emscripten `wasm-ld` 上由零前端编译链接并跑通 4,185 项断言直接证伪）。若后续需在 MinGW GNU `ld` 上产出无前端 `C40`，仅需切换至 LLD 或在上游做 3 处极小文件拆分（拆分 `ast_module_cache_record`、`spendFoldingLoopBudget` 与 `makeAotJitNode`）。
4. **跨位宽序列化流不可通用（[scripting.md §6.3.2](../../docs/scripting.md) 第 2 条实证）**：实测 `x64` 与 `wasm32` 生成的 `.nvprog` 载荷均为 `31,719 B`（信封 `31,783 B`），但内置模块 `Module_NovaHost::getOwnSemanticHash()` 随目标位宽不同（x64 `0x79b7b6b6a4609c51` vs wasm32 `0x8f64a705676e4840`）。严格默认加载器在进入 `AstSerializer` 前直接以 `-63`（`kTargetMismatch`）拒载跨目标包；研究模式下放开目标字长检查（`allowCrossTarget=1`）分别测试 `x64 → wasm32` 与 `wasm32 → x64`，二者均在 `AstSerializer` 内安全失败返回 `-67`（`kDeserializeFailed`），无崩溃。结论：**发布工具链必须按目标位宽（例如用本地 Node wasm32 工具生成 wasm32 包）分别产出 `.nvprog`。**

## 3. 复现命令

```powershell
# 完整重建 + 全量 REST-01..03 校验（产物与 manifest.json 均输出到仓库外目录）
python -B probes/restore/run.py --output C:/AA/.temp/NovaEngine/TASK-001-08/run-20261215

# 复用已建产物快速复验双端二进制、链接图审计与 byte accounting
python -B probes/restore/run.py --skip-build --output C:/AA/.temp/NovaEngine/TASK-001-08/run-20261215

# 仓库规范、ADR-0012 STL 扫描与全部单测
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B -m unittest discover -s probes/restore -p "test_*.py"
```

## 4. 逐项实测结果（REST-01..03）

| 子项 | 判定 | 实测证据与反例 |
| --- | --- | --- |
| **REST-01** 封存序列化程序 | **通过** | [restore_writer.cpp](restore_writer.cpp) 编译 `host_a.das`（同 `TASK-001-01` `CodeOfPolicies`）、首次 `simulateProgram`，经 `das::AstSerializer::serializeScript` 序列化并封装为固定 64 B 小端信封 [restore_envelope.hpp](restore_envelope.hpp)（`magic="NVPROG01"`、`envelopeVersion=1`、`dasSerializerVersion=332`、`targetPointerSize`、`layoutDigest=0x908fea618d0a75b7`、`bindingDigest=0x342bc76297ed293f`、`payloadFnv64`、`payloadSize=31719`）。x64 与 wasm32 均产出 `31,783 B` 原始 / `31,650 B` Brotli 自包含二进制包。反例（全部 5 份读取二进制均实测）：坏魔数返回 `-60`、截断头返回 `-66`、截断载荷返回 `-66`、翻转载荷字节（校验和失配）返回 `-66`、重算信封校验和后破坏内部 `AstSerializer` 流返回 `-67`（异常在 daScript 内部收束，零崩溃），随后重试原有效包恢复成功（`0`）。 |
| **REST-02** 隔离读取端 | **通过（WASM 完整零前端；MinGW 精确留存 GNU ld 死段阻塞链）** | 1) **公共头隔离**：`nova_restore_public_check` 经 `ninja -t deps` 核验双端零 `daScript` 与 STL 头泄漏；2) **`C30` 完整库恢复壳**：Windows x64（`nova_restore_full.dll`）与 Node wasm32（`nova_restore_full.wasm`）均在空工作目录、零 `.das` 源码读取下完成恢复与执行，`compilerEntryCount=0`、`sourceReadCount=0`。WASM `C30` 经 `wasm-ld --gc-sections` 仅留 `simulateProgram` 包装（0 个词法/解析/类型推导符号），体积降至 **1,045,947 B** Brotli（对比完整解释器省 **510,411 B**）；3) **`C40` 独立读取壳**：WASM 端彻底不编译 44 个前端与可选模块 TU，零补丁通过链接与执行，`.map` 含 **0** 个前端符号与 `0` 个 `simulateProgram`，`DAS_FUSION=2/-O2` 为 **1,043,214 B** Brotli；单因素关闭融合（`C40-NoFusion`, `DAS_FUSION=0, -O2`）降至 **677,407 B** Brotli；单因素改 `-Oz`（`C40-NoFusion-Oz`, `DAS_FUSION=0, -Oz`）降至 **548,744 B** Brotli（**较完整解释器缩减 64.7%，含 `.nvprog` 后仅 580,394 B，距 1.2 MB 红线留出 619 KB+ 空间**）；MinGW x64 端如实捕获 GNU `ld` 预 GC 死段依赖链（见 §2 第 3 条）。 |
| **REST-03** 复核恢复后首步 | **通过** | 5 份恢复壳（Native `C30` + WASM `C30`/`C40`/`C40-NoFusion`/`C40-NoFusion-Oz`）恢复后首步 `nova_step(1, 1)` 均精确触发宿主绑定 `nova_host_validate_entity` + `nova_host_emit_score_event` → `HostBindings::onScoreEvent`，输出与 `TASK-001-01` 完整解释器逐位一致：`tick=1, score=10, x=376, y=640, actionSeq=1, events=1, eventCount=1, lastEventTick=1, lastEventScore=10, lastEventX=376, worldKey=0x0000000100000001, entityHandle=0x000000020000002a`。全量 `TASK-001-00` 输入回放 **5 × 4,185 = 20,925 项**断言 100% 一致；恢复后 `trigger_panic` 异常恢复（`-20` → 状态未污染 → 下一步返回 `0`）全部通过。反例：注入错误 `bindingDigest`（`-65`）、错误 `layoutDigest`（`-64`）、错误序列化版本（`-62`）、篡改内部 `Module_NovaHost` 语义摘要（`-67`，不进入 `simulate`）、严格跨目标包（`-63`）、缺宿主回调（`-40`）全部拒载；在运行态注入错摘要拒载（`-65`）后，已载入程序继续 `nova_step(2, 1)` 返回 `0`（`score=20, x=392`），冷态拒载后重试原件返回 `0`。 |

## 5. 动态壳成本矩阵与性能对照（WASM Brotli `quality=11, lgwin=22`）

### 5.1 包体对照（单因素递进，含 `.nvprog` 增量核算）

| 档位（[roadmap.md §2.2](../../docs/roadmap.md)） | 编译配置 | `.wasm` 原始 | `.wasm` Brotli | `.js` 胶水原始 / Brotli | `.nvprog` 原始 / Brotli | 含 `.nvprog` 合计（`.wasm+.nvprog` Brotli） | 相对 `C10` 解释器净节省（含 `.nvprog` Brotli） | 对照 1,200,000 B 参考线 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `C00` 空壳（`TASK-001-00`） | 无脚本 | 578 B | 351 B | 0 / 0 B | 0 / 0 B | 351 B | — | 基线 |
| `C20` Standalone+Nano（`TASK-001-01`） | 静态 AOT，`-O2` | 84,729 B | 27,666 B | 16,522 / 4,206 B | 0 / 0 B | 27,666 B | —（静态档） | **满足**（2.3%） |
| `C10` 完整解释器（`TASK-001-01`） | `-O2, FUSION=2`, 含 `builtin.das` | 20,385,293 B | **1,556,358 B** | 104,678 / 23,608 B | 0 / 0 B | 1,556,358 B | 0 B（参照） | **超限**（+356,358 B） |
| **`C30` 完整库恢复壳** | `-O2, FUSION=2`, 无 `.das`, `--gc-sections` | 17,622,979 B | **1,045,947 B** | 106,246 / 23,645 B | 31,783 / 31,650 B | **1,077,597 B** | **-478,761 B (-30.8%)** | **满足**（-122,403 B） |
| **`C40` 独立读取壳** | `-O2, FUSION=2`, 剥离 44 前端 TU | 17,622,519 B | **1,043,214 B** | 106,286 / 23,672 B | 31,783 / 31,650 B | **1,074,864 B** | **-481,494 B (-30.9%)** | **满足**（-125,136 B） |
| **`C40-NoFusion`**（单因素：关融合） | `-O2, FUSION=0`, 剥离 44 前端 + 23 融合 TU | 7,516,425 B | **677,407 B** | 106,367 / 23,686 B | 31,783 / 31,650 B | **709,057 B** | **-847,301 B (-54.4%)** | **满足**（-490,943 B） |
| **`C40-NoFusion-Oz`**（单因素：`-Oz`） | **`-Oz, FUSION=0`**, 剥离 44 前端 + 23 融合 TU | **4,588,847 B** | **548,744 B** | 97,923 / 22,956 B | 31,783 / 31,650 B | **580,394 B** | **-975,964 B (-62.7%)** | **满足**（-619,606 B，仅占 48.4%） |

> **关键建筑学结论**：`TASK-001-01` 完整解释器超限 1.2 MB（`1.56 MB`）的两个主因已通过单因素实验完全定位：① **源码编译前端 + 嵌入 `builtin.das`** 占 **~513 KB Brotli**（`1,556 KB → 1,043 KB`）；② **`DAS_FUSION=2` 指令融合模板表** 占 **~366 KB Brotli**（原始体积更是占 **10.1 MB**，`17.62 MB → 7.52 MB`）；③ **`-Oz` 体积优化** 再省 **~129 KB Brotli**（`677 KB → 549 KB`）。最终 **`C40-NoFusion-Oz`** 以 **548,744 B Brotli**（含 `.nvprog` 与 `.js` 全包仅 **603,350 B**）实现了**无源码前端、零供应商补丁的动态程序恢复壳**，为同壳合编 `RmlUi`（`TASK-001-02`）与引擎核心留出了超过 **600 KB** 的 Brotli 余量。

### 5.2 初始化分段耗时、链接图与符号面对照

| 产物 | 平台 | 原始大小 | 实例化 / 加载 | 首次恢复加载（校验 + 反序列化 + simulate） | 总冷启耗时 | 4,185 项回放 | `.map` 保留前端符号 | 运行期编译/读源码计数 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `nova_restore_full.dll` (`C30`) | Windows x64 | 177,220,911 B | 10.403 ms | 6.797 ms (`27 + 6011 + 724 us`) | 17.200 ms | 2.709 ms | 7（GNU ld 保留 `ast_parse`） | `0 / 0` |
| `nova_restore_isolated.dll` (`C40`) | Windows x64 | 未链接（见 §2#3） | — | — | — | — | 阻塞于 `extractModuleCacheRecord` | — |
| `nova_restore_full.wasm` (`C30`) | Node wasm32 | 17,622,979 B | 60.209 ms | 47.267 ms (`36 + 22820 + 24346 us`) | 107.475 ms | 3.183 ms | **0**（仅含 `simulateProgram`） | `0 / 0` |
| `nova_restore_isolated.wasm` (`C40`) | Node wasm32 | 17,622,519 B | 67.003 ms | 48.341 ms (`34 + 22160 + 26089 us`) | 115.344 ms | 2.906 ms | **0** | `0 / 0` |
| `nova_restore_isolated_nofusion.wasm` | Node wasm32 | 7,516,425 B | 30.932 ms | 39.808 ms (`36 + 20258 + 19461 us`) | 70.739 ms | 2.906 ms | **0** | `0 / 0` |
| `nova_restore_isolated_oz.wasm` | Node wasm32 | 4,588,847 B | **20.537 ms** | **44.848 ms** (`1559 + 24832 + 18417 us`) | **65.385 ms** | 3.074 ms | **0** | `0 / 0` |

- 对比 `TASK-001-01` 完整解释器 WASM（`totalInit = 208.117 ms`）：`C40-NoFusion-Oz` 将 WASM 冷启动总耗时从 **208.1 ms 压低至 65.4 ms（提速 3.18×）**。
- `wasm` 导入/导出面：`C30`、`C40`、`C40-NoFusion` 均为 29 imports / 75 exports（较完整解释器减少 5 个导入）；`C40-NoFusion-Oz` 启用 Emscripten `-Oz` 压缩符号名后为 28 imports / 32 exports。

### 5.3 制品 SHA-256 摘要与规范检查

- `host_a_x64.nvprog`：`9dcb86160701c5862220792a94d034a0ad47994c89dbebd31345da1ae8eb5ec5`
- `host_a_wasm32.nvprog`：`b74baa5889e04d5508ddb0cdf6af33a203ac469acb6fb6f531f49a07422041a1`
- `nova_restore_full.dll`：`b16f1df7a4d5de20475dcecf7df3e27890f8dc5da372597efeb3428260e98d63`
- `nova_restore_full.wasm`：`e3149ee0a34977be50d18b36794182bd7a406b1aacd4f254d648f03a78757f04`
- `nova_restore_isolated.wasm`：`77e86acb58b643c337c000644e4144d7227d5f94a9ba2dc016939d29b16a94ef`
- `nova_restore_isolated_nofusion.wasm`：`a57a9a961e790c16fb5178dfee94baa1badf39ffc9868e43fb51fdd70895e234`
- `nova_restore_isolated_oz.wasm`：`3b28d1283adbf6e4590c28eefc268c4a419a1566601680c8ef5a4220a33cba0b`
- `python scripts/check_docs.py`：通过（`probes/restore/` 零 ADR-0012 STL 违规）。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：43/43 通过。
- `python -B -m unittest discover -s probes/restore -p "test_*.py"`：7/7 通过。

## 6. 适用边界、未覆盖范围与建议

- **未覆盖范围**：
  1. 封存壳后独立编写新玩法 B 的同壳换包 `A → B → A` 仍属 `TASK-001-06`（`SWAP-01..04`），本轮仅以同题 `host_a` 验证无源码序列化恢复、宿主绑定首步与包体/冷启收益；
  2. 微信真机实际基础库对 Wasm EH（`-fwasm-exceptions`）与内存驻留的实测仍属 `TASK-001-03` / `TASK-001-07`；
  3. 与 `RmlUi` 的同壳合编交互量（`C31` / `C41`）留待 `TASK-001-05` / `TASK-001-07` 实测；
  4. `C40-NoFusion` 相比 `DAS_FUSION=2` 在高密度循环（E02 20K/50K 吞吐）下的每步 CPU 差异未在 M0 微型样例体现，须在 E02 专项评测。
- **状态建议**：`REST-01` **Done（待复核）**、`REST-02` **Done（待复核，WASM 端零前端完全达成且达标 549 KB Brotli，MinGW GNU ld 死段耦合链已完整归档）**、`REST-03` **Done（待复核）**。建议独立复核人复跑 `probes/restore/run.py --skip-build` 与 `probes/restore/test_restore_probe.py` 后签收 `TASK-001-08`。

## 7. 2026-12-15 独立复核签收（PASS）

由集成负责人（独立于实现子智能体 `NovaLead-Restore`）独立复跑 `probes/restore/test_restore_probe.py`（7/7 通过）、`probes/restore/run.py --skip-build --output C:/AA/.temp/NovaEngine/TASK-001-08/run-20261215`（5 份恢复产物共 `5 × 4,185 = 20,925` 项回放与全部反例通过，Brotli q=11 复压核对 `C40-NoFusion-Oz = 548,744 B`、`blob = 31,650 B`）及 `scripts/check_docs.py`（零 ADR-0012 违规），确认上游 `daScript 886801f9` 零补丁、WASM 端零编译器前端符号、MinGW GNU ld 死段耦合链与跨位宽不互通事实如实记录，准予签收 `TASK-001-08`（`REST-01..03`）为 **Done**。
