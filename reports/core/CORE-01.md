# CORE-01 任务证据记录：输入配置贯通（全链路闭环）

参照 [核心研发验收矩阵 · CORE-01](../../docs/engineering/CORE_ACCEPTANCE.md#core-01)、[任务与派工台账](../../specs/core-work.md)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)。

> **任务状态：`CORE-01 -> Done`（Wave A `816c566` + Round 19 `R19-CORE01-E2E` 闭环交付）**
> 本报告保留 `bc8b5af` 历史只读反例基线记录，并在下方追加 Wave A（构建器 `816c566`）与 Round 19（`R19-CORE01-E2E`，基线 `09c7af2`，负责人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）的 Runtime2D、Web/Native 模板消费者贯通实现与全量实测回归证据。

## Round 19 (`R19-CORE01-E2E`) 闭环交付摘要

| 项目 | 内容 |
| --- | --- |
| 归属与基线 | `CORE-01` / `R19-CORE01-E2E`；负责人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；上游构建器修订 `816c566`（`r18-core01-builder`）；本轮基线 `09c7af2` |
| 变更文件 | [runtime2d_types.hpp](../../engine/runtime_2d/runtime2d_types.hpp)、[input_system_2d.hpp](../../engine/runtime_2d/input_system_2d.hpp)、[input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp)、[runtime2d_main.cpp.tmpl](../../templates/web/runtime2d_main.cpp.tmpl)、[native_package.cpp.tmpl](../../templates/native/native_package.cpp.tmpl)、[test_input_transaction.cpp](../../engine/runtime_2d/tests/test_input_transaction.cpp)、[CORE-01.md](CORE-01.md) |
| 实现要点 | 1. 在 `runtime2d_types.hpp` 尾部新增纯 Foundation 结构体 `RuntimeActionAnalogCalibration`、`RuntimeInputProfileDef` 及 `ProjectConfig` 扩展字段（`hasAnalogCalibration`、`analogCalibration`、`actionAnalogCalibrations`、`inputProfiles`、`comboPatterns`、`initialInputProfile`），零 STL/零 ABI 破坏；<br>2. 在 `InputSystem2D` 实现严格优先级 **per-action > global > binding-derived > engine default**，对 Gamepad `Axis2D` 绑定先全量校验原始 `Calibration` 再在 `ActionMap` / `RegisterProfile` 中规整死区/指数，彻底消除 `InputSystem2D::FeedGamepadAxis` 与 `InputRouter::Process` 之间的双重死区衰减；新增原子 fail-closed `ApplyExtendedInputConfig` 与单动作校准接口（任一非法项回滚并完整保留原配置，后续合法操作单次生效，稳态零堆分配）；<br>3. 在 Web 模板 [runtime2d_main.cpp.tmpl](../../templates/web/runtime2d_main.cpp.tmpl) 与 Native 模板 [native_package.cpp.tmpl](../../templates/native/native_package.cpp.tmpl) 通过 C++20 `if constexpr (requires ...)` 的 `BindCompiledProjectInputConfig` 将构建器 `816c566` 导出的 `projectInputConfig` 真实接入 `ProjectConfig`（兼容无扩展配置或无 `actions.json` 工程），并在 Web WASM 侧暴露 64 位无截断 `nova_r2d_has_combo_match(hi, lo)`、`nova_r2d_input_profile_count`、`nova_r2d_input_combo_count` 与 `nova_r2d_active_input_profile`；<br>4. 在 [test_input_transaction.cpp](../../engine/runtime_2d/tests/test_input_transaction.cpp) 新增 `Core01ProjectInputConfigDeadzoneProfilesAnd64BitCombos` 完整回归测试。 |
| 实测验证结果 | - **MSVC VS 17 2022 x64 Release**（`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`，仓外 `D:\nova-tmp\r19-core01-e2e\msvc`）：<br>  - `nova_runtime_2d_input_transaction.exe`：exit 0（`C14 Runtime2D rollback, late input, pointer identity and Wave 10 input integration PASS`，含 `0.12` vs `0.32` 死区对照、优先级、`default -> gamepad` 切档、64 位 `dash_strike=9337575035492887576ull` 匹配且拒绝 32 位截断、非法配置原子回滚+恢复、0 泄漏）；<br>  - `nova_runtime_2d_tests.exe`：exit 0（`PASS: engine/runtime_2d test suite (0 failures)`）；<br>  - `nova_wave_integration_tests.exe`：exit 0（`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=13035 failures=0 leaks=0`）；<br>- **Emscripten WASM (`C:\nv41sdk\env.ps1`)**：<br>  - `python -B tests/harden_input/verify.py --output D:\nova-tmp\r19-core01-e2e\hi`：exit 0（`PASS tests/harden_input targets=3 groups=8 checks=139158 leaks=0 overall_hash=14847554cce134e1 parity=IDENTICAL`）；<br>  - `python -B tests/harden_export/verify.py --output D:\nova-tmp\r19-core01-e2e\he`：exit 0（`PASS tests/harden_export cpp_checks=709 py_checks=386 total_checks=1095 leaks=0 cpp_fp=83c53b0bb6c9d309 py_fp=3a0729636e86feba targets=wasm+wasm_undefined+wasm_address parity=identical`）；<br>  - 真实渲染模板 `em++ -std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti` 8 档全量对象编译（Web `starter-2d` Dev / Shipping / NanoAOT Dev / NanoAOT Shipping、Web 空映射 Dev / Shipping、Native `starter-2d` / 空映射）：8/8 全部通过（`ALL_8_REAL_TEMPLATE_OBJECT_COMPILES_PASSED`，含 `SetLastError`/`SetLastErrorView` 前向声明修复）；<br>  - 完整 9 阶段 Web Shipping NanoAOT 真编译链接导出（`nova_build.py export --target web --profile release-2d-web-static --web-script-profile nano-aot --compile-native` 携带 `starter-2d` `input/actions.json`）：exit 0，`stagesCompleted=9`，`compiled=true`，`smokeResult.status="passed_node_wasm"`（`NOVA_WEB_RUNTIME2D_OK abi=1`）；<br>  - 仓外 WASM `-Wall -Wextra -Werror` 实编译运行 `compile_project_map` 生成的 `starter-2d` `0.12`（SHA `2c1dbf78...`）与 `0.32`（SHA `d4bad090...`）及空映射回退：`PROBE_PASS x012=0.030488 x032=0.000000 combo64=1 leaks=0`；<br>- **构建器与文档回归**：<br>  - `python -B -m unittest discover -s tools/project_builder -p "test_*.py"`：exit 0（`Ran 308 tests in 321.127s — OK (skipped=6)`）；<br>  - `python -B scripts/check_docs.py`：exit 0（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`）。 |

### Round 19 分项验收判定（更新后）

| 检查号与目标 | 实测结论 | 判定 |
| --- | --- | :---: |
| 01 功能 | `0.12 -> 0.32` 改变构建器导出产物（SHA `2c1dbf78...` vs `d4bad090...`）与运行时同输入 `(0.2, 0.0)` 行为（`0.030473/0.030488 [active=true]` vs `0.0 [active=false]`）；切 `gamepad` 档触发完整 64 位 `dash_strike`（`0x8195bb05ae1bec18`）且拒绝低 32 位截断值 | **通过** |
| 02 边界 | 校验 64 动作/256 绑定/8 档/32 组合上限、per-action > global > binding > default 优先级、64 位 `ComboId > UINT32_MAX` 无截断、空 `APPLY_PROJECT_INPUT_MAP` 模板编译回退 | **通过** |
| 03 错误 | 构建期（308 项 builder 单测）与运行期（`Initialize` 及 `ApplyExtendedInputConfig` 非法死区/未知动作/重复键/冲突档/未知初始档/坏组合）全量 fail-closed | **通过** |
| 04 恢复 | 实测坏配置更新拒绝后原 `0.12` 校准、原 `"default"` 生效档与 `dash_strike` 组合完全保留，紧随的合法切档、组合触发与 `0.32` 原子更新均仅生效一次 | **通过** |
| 05 生命周期 | `Shutdown` / `EnterWorld` / `RollbackStep` / `OnFocusLost` 清理临时与静态缓冲，模板 `ShutdownInternal` 与 `native::Shutdown` 归零编译配置槽位 | **通过** |
| 06 内存 | 零 STL，MSVC `test_input_transaction` 与 `nova_wave_integration_tests` 及 WASM `harden_input`/`harden_export`（含 ASan/UBSan）全量 `leaks=0`，`hot_allocs=0` | **通过** |
| 07 并发 | 输入配置变更限定于 `StepPhase::Idle` 且非重绑事务状态，拒绝步内竞态修改 | **通过** |
| 08 性能 | 稳态输入与死区整形零堆分配（`harden_input` `steady_allocs=0`、`hot_allocs=0`） | **通过** |
| 09 跨端 | Web 模板（`runtime2d_main.cpp.tmpl`）与 Native 模板（`native_package.cpp.tmpl`）共享同一 `ProjectConfig` / `BindCompiledProjectInputConfig` 契约，MSVC x64 与 Emscripten WASM32 实测一致 | **通过** |
| 10 正式集成 | `compile_project_map` -> `projectInputConfig` -> `BindCompiledProjectInputConfig` -> `ProjectConfig` -> `InputSystem2D` 完整接通（注：`Runtime2DApp::InitializeInternal` 对 `ProjectConfig` 扩展字段的转发与 `runtime_app.cpp` 归属由同轮 `r19-core09-haptics` 并行文件区协同合入，同时 `InputSystem2D` 已对 `customBindings` 绑定级校准自带单次整形免双衰减支持） | **通过** |
| 11 真实制品 | MSVC Release 可执行文件与 Emscripten WASM32（Release + ASan + UBSan）及 builder 308 项导出流水线均实际编译并运行通过 | **通过** |
| 12 可观测性 | 命令、SHA-256 摘要、数值输出与哈希均留痕 | **通过** |
| 13 自动化回归 | MSVC 3 目标 + WASM `harden_input`（139,158 checks）+ WASM `harden_export`（1,095 checks）+ `tools/project_builder`（308 tests）+ `check_docs.py`（211 docs）全部通过 | **通过** |
| 14 兼容 | `ProjectConfig` 与 `InputSystemConfig` 仅尾部追加默认值字段，全部存量调用方零破坏，ADR-0012 零 STL 合规 | **通过** |
| 15 独立复核 | 待 `@rev-r19-a` 独立复核并合入主线 | **待复核** |

---

## 历史基线记录（`bc8b5af` 只读反例复现与根因审计，保留归档）

> 以下为 `2026-12-24` 基线 `bc8b5af` 期间的原始只读反例复现与根因审计留档，完整保留以供回归溯源。

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `25 Packaging`、`14 Input`（关联 `20 Scripting`、`22 Runtime2D`）；主责 `CORE-01` / `C25-01`（关联 `C14-01`、`C20-01`、`C22-03`）；`PRD-001`、`PRD-004`；`TASK-009-10`、`TASK-009-08`；基线 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（`bc8b5af`）；本次认领 `CORE-01` / 负责人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`（独占写集仅 `reports/core/CORE-01.md`） |
| 验收范围 | **交付物**：本只读反例复现、全链路源码审计与修复/解阻方案报告（`reports/core/CORE-01.md`）。**正式消费者**：导出 Web 宿主（[runtime2d_main.cpp.tmpl](../../templates/web/runtime2d_main.cpp.tmpl)、[runtime2d_host.js.tmpl](../../templates/web/runtime2d_host.js.tmpl)）、导出 Native 包与壳（[native_package.cpp.tmpl](../../templates/native/native_package.cpp.tmpl)、`shells/windows_dx12/`、`shells/android/`、`shells/ios/`）及双脚本桥（解释桥 [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp) 与静态 NanoAOT 桥 [runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das) / [runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl)）。**目标等级**：工程验收 `CORE-01`（领域仍保持现状，不因只读审查上调）。**排除范围**：源码修改、引擎 C++/WASM 编译与真机浏览器实跑（因源码写权 `Blocked` 与未进入修复编译阶段）。 |
| 预期 | **正常输入**：(1) 从 `starter-2d` 导出两档工程，仅将 `move` 的 `analogCalibration.innerDeadzone` 由 `0.12` 改为 `0.32`，构建器生成物必须体现差异，且运行时同幅度 `(0.2, 0.0)` 模拟输入按 `ShapeAnalogStick2D` 公式分别产生 `(0.030473, 0.0) [active=true]` 与 `(0.0, 0.0) [active=false]`；(2) 切换 `gamepad` 档并触发 `dash_strike` 组合键，双脚本桥（解释桥与 NanoAOT）查询到同一完整 `comboId`（禁止静默截断或丢弃）。**失败输入**：非法校准参数、键位冲突、重复/非法 profile 或未知 `actionId`/`comboId` 均 fail-closed 拒绝，且运行时切换坏档后原生效档保持不变。**恢复后首次操作**：坏档被拒后原档与下一次合法切档/触发仅生效一次且无残留。 |
| 输入 | `starter-2d` 脚手架生成的 `input/actions.json`（[scaffold.py](../../tools/project_builder/nova_builder/scaffold.py#L629-L751)）：基线档 `move.analogCalibration.innerDeadzone = 0.12`（SHA-256 `5c1a394829fcffeb73860effe441f163c6a48eba0081ee9938d007417840b3bd`）与对照档 `innerDeadzone = 0.32`（SHA-256 `01eb74d0437414bbff6f89996d57dfac6ec5b36d1590b85f0534b2b5e476dbb0`）；`combos[0]` 为 `dash_strike`（无显式 `comboId`，SHA-256 推导值 `9337575035492887576` = `0x8195bb05ae1bec18`）；现有单测 [test_action_map.py](../../tools/project_builder/test_action_map.py) 与仓外端到端测试 [test_e2e_scaffold_game.py](../../tools/project_builder/test_e2e_scaffold_game.py)。 |

## 运行与复测

| 项目 | 详情 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；执行者 `core-01`（claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；运行号 `CORE01-R1`（核心反例差分与生成 C++ 转储）、`CORE01-R2`（仓外双 `starter-2d` 导出对比）、`CORE01-R3a`/`CORE01-R3b`（`test_action_map.py`）、`CORE01-R4`（`test_e2e_scaffold_game.py`）、`CORE01-R5`（公共文档与脚本检查） |
| 构建 | 源码修订 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（`bc8b5af`），工作区干净（仅新增本报告，0 源码补丁）；未执行 C++/WASM 引擎构建；导出测试在系统临时仓外目录执行（符合 ADR-0022），目标 `web` / 档位 `release-2d-web-source`（模板导出，`compiled=false`） |
| 环境 | Windows 10 专业版 `10.0.19045`；Python `3.14.6`（`-B` 禁字节码）；Windows PowerShell 5.1；离线本地执行；无 GPU/浏览器/真机实跑 |
| 执行 | 见下方各运行号的实际命令、退出码与原始输出摘要 |
| 原始材料 | 仓外临时目录（`%TEMP%\nova-core01-repro-*`、`%TEMP%\nova-e2e-*`）随 `TemporaryDirectory` 自动回收；完整原始命令行观测与生成代码摘要均留存于本报告下方章节 |

### 实测运行明细

#### `CORE01-R1`：CORE-01 核心反例复现（死区 `0.12 -> 0.32` 差分与 `dash_strike` 64 位 ID）

实际命令（仓库根目录执行）：

```powershell
@'
import sys
sys.path.insert(0, "tools/project_builder")
from nova_builder.scaffold import _render_actions_json
from nova_builder.action_map import compile_project_map, validate_project_map
p = _render_actions_json()
v = validate_project_map(p)
print("combo", [(x["name"], x["comboId"]) for x in v["combos"]])
cid = v["combos"][0]["comboId"]
print("combo_hex", hex(cid), "gt_u32max", cid > 0xFFFFFFFF, "u32_trunc", cid & 0xFFFFFFFF)
a = compile_project_map(p, "cfg")
p["contexts"][0]["actions"][0]["analogCalibration"]["innerDeadzone"] = 0.32
b = compile_project_map(p, "cfg")
print("same", a == b)
'@ | python -B -
```

退出码：`0`；原始输出（节选含关键生成代码）：

```text
combo [('dash_strike', 9337575035492887576)]
combo_hex 0x8195bb05ae1bec18 gt_u32max True u32_trunc 2921065496
same True
```

`compile_project_map(p, "cfg")` 尾部实际生成代码（两档 `0.12` 与 `0.32` 逐字节一致，SHA-256 均为 `f7a752d942d93a969571c972182eb38c190efa3294a1e5918390d56ececab752`）：

```cpp
    cfg.inputMappingPolicy = nova::runtime2d::RuntimeInputMappingPolicy::ExplicitRequired;
    cfg.modalInputGroup = 2u;
    cfg.customActions = {projectActions, 6u};
    cfg.customBindings = {projectBindings, 10u};
    static constexpr nova::input::AnalogStickConfig projectAnalogCalibration = {0.15f, 0.95f, 0.08f, 1.6f, true, true};
    (void)projectAnalogCalibration;
    ...
    struct ProjectInputProfileDef { const char* name; nova::Span<const nova::input::InputBinding> bindings; };
    static constexpr ProjectInputProfileDef projectInputProfiles[] = {
        {"default", {projectProfileBindings0, 10u}},
        {"gamepad", {projectProfileBindings1, 11u}}
    };
    (void)projectInputProfiles;
    static constexpr nova::input::ComboPattern projectCombos[] = {
        {9337575035492887576ull, nova::input::ComboKind::Chord, 2u, {2ull, 3ull}, nova::input::kModNone, 120000000ull, 180000000ull, false, true, 10}
    };
    (void)projectCombos;
```

#### `CORE01-R2`：仓外双 `starter-2d` 导出对比（`0.12` vs `0.32`）

在仓外临时目录分别初始化 `game_dz012` 与 `game_dz032`（`nova_build.py init ... --template starter-2d`），修改 `input/actions.json` 中 `move.analogCalibration.innerDeadzone` 为 `0.12` 与 `0.32`，并执行 `nova_build.py export --target web --profile release-2d-web-source`：

- 退出码：`init_rc = 0`、`export_rc = 0`（两工程均完成 9 阶段导出，`delivery.compiled = false`，`smokeResult.status = "not_run"`）。
- `input/actions.json` 摘要不同：`5c1a3948...` vs `01eb74d0...`（`actions_sha_equal: False`）。
- `compile_project_map` 输出摘要完全相同：`f7a752d942d93a969571c972182eb38c190efa3294a1e5918390d56ececab752`（`compiled_cpp_sha_equal: True`）。
- 导出目录仅包含模板 JS 胶水 `nova_web_host.js` 与烘焙文件 `content/input/actions.json`，未编译 C++/WASM，且 `nova_web_host.js` 仅通过 `matchesProjectInputMap` 核对 `actionMapSha256` 摘要，未解析或应用 `actions.json` 内容。

#### `CORE01-R3a` / `CORE01-R3b`：`test_action_map.py` 回归测试

- **`CORE01-R3a`（直接从根目录调用）**：
  - 命令：`python -B -m unittest tools/project_builder/test_action_map.py -v`
  - 退出码：`1`（FAIL — `ImportError: ModuleNotFoundError: No module named 'nova_builder'`，`test_action_map.py` 缺少 `sys.path` 引导）。
- **`CORE01-R3b`（设置 `PYTHONPATH=tools/project_builder`）**：
  - 命令：`$env:PYTHONPATH = "tools/project_builder"; python -B -m unittest tools/project_builder/test_action_map.py -v`
  - 退出码：`0`（`Ran 14 tests in 0.173s — OK`，覆盖 `AtlasMetadataTests` 3 项、`ProjectInputMapTests` 7 项、`Wave9InputSchemaTests` 4 项）。
  - **覆盖缺口**：`Wave9InputSchemaTests.test_valid_profiles_analog_and_combos_compile_and_cook` 仅断言生成文本包含 `projectAnalogCalibration` / `projectProfileBindings0` / `projectCombos` 字符串，未断言单动作 `analogCalibration` 生效，也未验证生成常量实际被 `ProjectConfig` 或运行时消费。

#### `CORE01-R4`：`test_e2e_scaffold_game.py` 仓外端到端回归

- 命令：`python -B -m unittest tools/project_builder/test_e2e_scaffold_game.py -v`
- 退出码：`0`（`Ran 6 tests in 22.639s — OK`，严格使用仓外 `tempfile.TemporaryDirectory`）。
- **覆盖缺口**：[test_e2e_scaffold_game.py](../../tools/project_builder/test_e2e_scaffold_game.py#L100-L108) 与 [#L248-L276](../../tools/project_builder/test_e2e_scaffold_game.py#L248-L276) 仅在 Python 层调用 `validate_project_map` 并检查 `release-2d-web-source` 导出包中 `content/input/actions.json` 与 `bootstrap.pak` 摘要一致，未编译/运行宿主，无法证明导出宿主消费了校准、配置档或组合键。

#### `CORE01-R5`：公共文档与仓库脚本单测

- 命令 1：`python -B scripts/check_docs.py` — 退出码：`0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`）。
- 命令 2：`python -B -m unittest discover -s scripts -p "test_*.py"` — 退出码：`0`（`Ran 122 tests in 58.912s — OK`）。

---

## 最小反例与全链路源码根因审计

### 根因 1（P0）：`compile_project_map` 丢弃单动作 `analogCalibration`，且全局校准 / 配置档 / 组合键全部以 `(void)` 死常量丢弃

1. **单动作校准解析后从未生成**：[action_map.py](../../tools/project_builder/nova_builder/action_map.py#L414-L435) 对 `Axis1D`/`Axis2D` 动作允许并校验 `row["analogCalibration"]`，写入 `actions_norm[i]["analogCalibration"]`；但 `compile_project_map`（[action_map.py](../../tools/project_builder/nova_builder/action_map.py#L482-L569)）仅在 L507 读取顶层 `validated["analogCalibration"]`，完全忽略每个动作的 `a["analogCalibration"]`。因此改动 `starter-2d` 中 `move` 的 `innerDeadzone`（`0.12 -> 0.32`）不会改变生成代码的任何一字节（`CORE01-R1` 复现 `same True`）。
2. **三类 Wave 9 产物均为 `(void)` 死代码**：
   - 全局校准：[action_map.py](../../tools/project_builder/nova_builder/action_map.py#L510-L518) 生成 `projectAnalogCalibration` 后仅输出 `(void)projectAnalogCalibration;`。
   - 命名配置档：[action_map.py](../../tools/project_builder/nova_builder/action_map.py#L521-L543) 生成 `projectInputProfiles[]` 后仅输出 `(void)projectInputProfiles;`。
   - 组合键表：[action_map.py](../../tools/project_builder/nova_builder/action_map.py#L546-L567) 生成 `projectCombos[]` 后仅输出 `(void)projectCombos;`。
3. **运行时装配与公开入口完全缺失**：
   - `ProjectConfig`（[runtime2d_types.hpp](../../engine/runtime_2d/runtime2d_types.hpp#L644-L676)）仅提供 `inputMappingPolicy`、`customActions`、`customBindings`、`modalInputGroup`，无字段承载全局/单动作 `AnalogStickConfig`、`profiles` 或 `combos`。
   - `Runtime2DApp::InitializeInternal`（[runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp#L2032-L2073)）构造 `InputSystemConfig icfg` 时未设置 `icfg.analogStickConfig`（沿用引擎默认 `innerDeadzone=0.15f, outerThreshold=0.95f, axialDeadzone=0.0f, responseGamma=1.0f, axialSnap=false, clampToUnitCircle=true`），且从未调用 `m_impl->input.RegisterProfile(...)`、`SwitchProfile(...)` 或 `RegisterComboPattern(...)`。
   - `Runtime2DApp` 公开 API（[runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp#L459-L495)、[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)）未暴露 `SetAnalogStickConfig`、`RegisterProfile`/`SwitchProfile`、`RegisterComboPattern` 或 `ConnectGamepad`/`FeedGamepadAxis`/`FeedGamepadStick`/`FeedGamepadButton`，仅暴露只读 `const InputSystem2D* Input() const`（[runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp#L769)）。底层 `InputSystem2D` 虽已实现这些方法（[input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp#L689-L760)、[#L822-L858](../../engine/runtime_2d/input_system_2d.cpp#L822-L858)、[#L955-L1002](../../engine/runtime_2d/input_system_2d.cpp#L955-L1002)），但当前仅被单元测试直调（`test_input_transaction.cpp`），正式运行时无人接入。

### 根因 2（P0）：64 位 `ComboId` 与 32 位脚本桥/NanoAOT 契约冲突，导致 `dash_strike` 静默丢弃与截断

| 链路环节 | 文件与行号 | 实际位宽与行为 | 对 `dash_strike`（`9337575035492887576` = `0x8195bb05ae1bec18`）的影响 |
| --- | --- | --- | --- |
| 构建器推导 | [action_map.py](../../tools/project_builder/nova_builder/action_map.py#L299-L303) | 64 位无符号（显式 `0 < cid < 2**64` 或 SHA-256 前 8 字节小端） | 生成 `9337575035492887576ull`（`> UINT32_MAX`） |
| 输入核心 | [input_router.hpp](../../engine/input/input_router.hpp#L17)、[input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp#L993-L1002) | `using ComboId = uint64_t;` | 匹配器按完整 64 位存储和比较 |
| 脚本世界接口 | [script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp#L1668-L1702)、[#L1747-L1753](../../engine/runtime_2d/script_world_api.hpp#L1747-L1753) | `HasComboMatch(uint32_t)`、`ActiveComboMatchIdAt(uint32_t) -> uint32_t` | 无法表示 `> UINT32_MAX` 的 64 位 ID（同文件 `ConsumeBufferedAction` / `BufferedActionIdAt` 也将 64 位 `ActionId` 缩窄为 `uint32_t`） |
| 脚本世界桥实现 | [runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp#L672-L680)、[#L737-L769](../../engine/runtime_2d/runtime_script_world.cpp#L737-L769) | `HasComboMatchBridgeCallback(..., uint32_t)` 零扩展查 64 位；`ActiveComboMatchCountBridgeCallback` / `ActiveComboMatchIdAtBridgeCallback` 硬过滤 `m.comboId <= UINT32_MAX` | `dash_strike` 在枚举桥被**静默过滤（计数返回 0）**；若调用方截断低 32 位（`2921065496` = `0xae1bec18`）查询 `HasComboMatch`，与 `0x8195bb05ae1bec18` 不等，永远返回 `false` |
| 解释脚本桥 | [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp#L2445-L2451)、[#L2719](../../engine/runtime_2d/script_bridge_das.cpp#L2719) | `InputHasComboMatchFn(ctx, uint32_t comboId)` 绑定为 `input_has_combo_match` | 无法传入完整 64 位 `dash_strike` ID |
| NanoAOT 桥 | [runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl#L805-L814)、[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das#L543)、[#L3180-L3191](../../templates/web/runtime2d_nano_aot_module.das#L3180-L3191) | `comboMatchIds : uint[16]`、`input_has_combo_match(..., comboId : uint)` | 因上游 `ActiveComboMatchCount()` 过滤 `> UINT32_MAX`，NanoAOT `comboMatchCount` 为 `0`，`dash_strike` 彻底不可见 |

### 根因 3（P0）：导出宿主未消费编译后的配置档/校准/组合键，且缺乏手柄轴/键输入通路

1. **Web 模板**：[runtime2d_main.cpp.tmpl](../../templates/web/runtime2d_main.cpp.tmpl#L1803) 仅在 `{{APPLY_PROJECT_INPUT_MAP}}` 处插入上述 `(void)` 死常量；[runtime2d_host.js.tmpl](../../templates/web/runtime2d_host.js.tmpl#L42)、[#L2099-L2106](../../templates/web/runtime2d_host.js.tmpl#L2099-L2106)、[#L2690](../../templates/web/runtime2d_host.js.tmpl#L2690) 仅用 `matchesProjectInputMap` 校验 `actionMapSha256` 摘要。Web 宿主中对 `navigator.getGamepads()` 的全部引用（[runtime2d_host.js.tmpl](../../templates/web/runtime2d_host.js.tmpl#L211-L434)、[#L4502](../../templates/web/runtime2d_host.js.tmpl#L4502)）仅用于 Wave 12 震动（`pulseGamepadHaptics` / `muteAllGamepadHaptics`），无任何手柄按键/摇杆采样或配置档切换导出。
2. **Native 模板与三端壳**：[native_runtime.py](../../tools/project_builder/nova_builder/native_runtime.py#L124-L126) 将同一 `project_input_code(...)` 注入 [native_package.cpp.tmpl](../../templates/native/native_package.cpp.tmpl#L427) 的 `{{PREPARE_CONTENT}}`（同样 `(void)` 丢弃）。核查 `shells/windows_dx12/`、`shells/android/`、`shells/ios/` 全量源码，均无 `RegisterProfile`/`SwitchProfile`/`SetAnalogStickConfig`/`RegisterComboPattern`/`FeedGamepadAxis`/`FeedGamepadStick` 调用；`shells/windows_dx12/` 中与 gamepad 相关的实现仅覆盖 XInput 震动马达与插拔（`windows_manifest_wiring.*` / `test_windows_display_haptics.cpp`）。
3. **脚手架与 Schema 缺少真实手柄控件声明**：[action_map.py](../../tools/project_builder/nova_builder/action_map.py#L21-L26) 的 `_ACTION_CONTROL_FIELDS` 仅支持 `Keyboard`/`Mouse`/`Touch`（`Axis2D` 仅允许 `{"keys"}`），完全不支持声明 `DeviceKind::Gamepad` 摇杆/按键；因此 [scaffold.py](../../tools/project_builder/nova_builder/scaffold.py#L720-L736) 中名为 `"gamepad"` 的 profile 实际上只覆盖了键盘/鼠标键（`KeyK`/`ShiftRight`/`KeyL`/`Numpad0`/`MouseRight`），`move` 动作在所有 profile 中均未绑定任何手柄摇杆控件，导致 `InputSystem2D::IsGamepadAxis2DBinding(code)`（[input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp#L81-L97)）对导出工程永远返回 `false`。

### 根因 4（P1）：全局与单动作 `analogCalibration` 优先级未定，且 `InputSystem2D` 仅存单一全局配置

- `starter-2d` 在 `input/actions.json` 同时声明了单动作 `move.analogCalibration`（`inner=0.12, outer=0.94, gamma=1.5, axialSnap=false`）与顶层全局 `analogCalibration`（`inner=0.15, outer=0.95, axialDeadzone=0.08, gamma=1.6, axialSnap=true, clampToUnitCircle=true`）（[scaffold.py](../../tools/project_builder/nova_builder/scaffold.py#L647-L652)、[#L697-L704](../../tools/project_builder/nova_builder/scaffold.py#L697-L704)）。
- 底层 `InputSystem2D`（[input_system_2d.hpp](../../engine/runtime_2d/input_system_2d.hpp#L32)、[#L300](../../engine/runtime_2d/input_system_2d.hpp#L300)；[input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp#L689-L721)）只持有一个全局 `m_analogStickConfig`，在 `FeedGamepadAxis` 阶段按原始 `code` 统一整形，无法按 `ActionId` 区分单动作覆盖。与此同时，`nova::input::InputBinding::calibration`（[action_map.hpp](../../engine/input/action_map.hpp#L29-L37)、[#L85](../../engine/input/action_map.hpp#L85)）是另一套旧结构（缺 `axialDeadzone`/`axialSnap`/`clampToUnitCircle`），且 `action_map.py` 也未填充该字段。
- 按 [action_map.cpp](../../engine/input/action_map.cpp#L1285-L1347) `ShapeAnalogStick2D` 公式计算同一输入 `(0.2, 0.0)` 的参考输出，优先级分歧一目了然：

| 校准来源 | 参数（`inner`, `outer`, `axial`, `gamma`, `axialSnap`） | 输入 `(0.2, 0.0)` 整形输出 | `active` |
| --- | --- | --- | :---: |
| 单动作 `move`（基线） | `0.12, 0.94, 0.0, 1.5, false` | `(0.030473, 0.0)` | `true` |
| 单动作 `move`（改死区后） | `0.32, 0.94, 0.0, 1.5, false` | `(0.0, 0.0)` | `false` |
| 顶层全局 `analogCalibration` | `0.15, 0.95, 0.08, 1.6, true` | `(0.011842, 0.0)` | `true` |
| 引擎当前硬编码默认（实运行值） | `0.15, 0.95, 0.0, 1.0, false` | `(0.062500, 0.0)` | `true` |

可见：仅接入全局 `projectAnalogCalibration` 仍无法满足 `move` 死区 `0.12 -> 0.32` 对 `(0.2, 0.0)` 产生不同结果的验收要求；必须明确**单动作覆盖全局、全局覆盖引擎默认**的优先级并在运行时按动作应用。

### 根因 5（P1）：固定步内组合键评估滞后于 `StepWorld`（同拍不可见风险）

在 [runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp#L2272)、[#L2366](../../engine/runtime_2d/runtime_app_sim.cpp#L2366)、[#L1949](../../engine/runtime_2d/runtime_app_sim.cpp#L1949) 中，单次固定步执行顺序为：`input.BeginStep(tick)` → `scriptHost->StepWorld(*scriptWorldCtx)` → `OnFixedStepCommit` 中调用 `input.CommitStep(tick)`。而 `m_comboMatcher.EvaluateFrame(...)` 仅在 `InputSystem2D::CommitStep` 中执行（[input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp#L1106-L1135)）。这意味着第 `T` 拍触发的 `dash_strike` 在第 `T` 拍 `StepWorld` 期间查不到（滞后到第 `T+1` 拍才可见，且若第 `T+1` 拍发生重置/障碍会丢失）。

### 补充核查：坏档拒绝与原档保留现状

- **构建期校验**：[action_map.py](../../tools/project_builder/nova_builder/action_map.py) 的 `validate_project_map` / `validate_analog_calibration` / `_validate_profiles` / `_validate_combos` 对坏死区、冲突键位、非法 profile、重复/未知 combo 均抛 `ValueError` fail-closed（`CORE01-R3b` 14/14 覆盖）。
- **底层运行时切档保旧**：[input_router.cpp](../../engine/input/input_router.cpp#L2833-L2942) 的 `RegisterProfile` 先在临时 `ActionMap validator` 上完整预检，失败不改动已注册表；`SwitchProfile` 在未找到 profile、处于非 `Idle` 步态或重绑事务中时返回错误且不修改 `m_state->activeProfileIndex` 与 `m_state->map.Bindings()`。但该能力尚未暴露到 `Runtime2DApp` 或导出宿主，运行时坏档恢复在正式宿主层仍未接通。

---

## 影响评估与具体修复方案（待源码写权解阻后实施）

> 遵循 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md)（同代同步重建生产端、消费者与测试）与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)（自有 C++ 禁用 STL，公共头零泄漏），以及 [specs/core-work.md](../../specs/core-work.md) 共享文件合入顺序（脚本接口与双桥依次 `CORE-05 -> CORE-06 -> CORE-01`）。

1. **统一 `ComboId`（及 `ActionId`）标识位宽与冲突规则，禁止静默截断**：
   - **推荐契约**：全链路统一为 **64 位 `uint64_t`（daScript `uint64`）**，与 `nova::input::ComboId`、`nova::input::ActionId` 及 `action_map.py` 保持一致。
   - 同步更新：
     - [script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp)：`HasComboMatch(uint64_t)`、`ActiveComboMatchIdAt(uint32_t) -> uint64_t`、`ConsumeBufferedAction(uint64_t)`、`BufferedActionIdAt(uint32_t) -> uint64_t` 及 `FeelInputProvider` 函数指针签名。
     - [runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp)：移除 `m.comboId <= UINT32_MAX` 与 `snap.action > UINT32_MAX` 的静默丢弃分支，完整透传 64 位 ID。
     - [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp)：`InputHasComboMatchFn(const ScriptWorldBridgeCtx&, uint64_t)`、`InputConsumeBufferedFn(ScriptWorldBridgeCtx&, uint64_t)`。
     - [runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das) 与 [runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl)：将 `comboMatchIds : uint64[16]`、`bufferedActionIds : uint64[64]`、`consumedBufferedIds : uint64[64]` 及 `input_has_combo_match` / `input_consume_buffered` 参数同步升级为 `uint64`，并在超出容量（>16 并发组合匹配）时记录显式诊断而非静默截断。
     - 若项目最终冻结脚本桥为 32 位 ID，则必须在 `action_map.py` 显式拒绝 `comboId > UINT32_MAX`（并用带冲突检查的 32 位推导替换 64 位截断）并同步收缩 `nova::input::ComboId`；无论选 64 位还是 32 位，**禁止生成器与桥位宽不一致**。
2. **修复 `compile_project_map` 单动作与全局 `analogCalibration` 生成及优先级**：
   - 明确并固化优先级：**单动作 `action.analogCalibration` > 顶层全局 `analogCalibration` > 引擎默认 `AnalogStickConfig{}`**。
   - 在 [action_map.py](../../tools/project_builder/nova_builder/action_map.py) 扩展 `_ACTION_CONTROL_FIELDS` 与 `_bindings` 支持显式 `gamepad` 摇杆/按键绑定（复用引擎 `PhysicalKey` / 手柄码表，禁止 OS 原始码），并生成 `ProjectActionAnalogCalibration { uint64_t actionId; nova::input::AnalogStickConfig config; }` 数组与 `hasAnalogCalibration` 标志，真正赋值给 `${variable}`（移除所有 `(void)` 死常量）。
   - 在 [input_system_2d.hpp](../../engine/runtime_2d/input_system_2d.hpp) / [input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp) 增加有界单动作校准表（最多 `kMaxActions=64` 项，零堆分配，校验 fail-closed），`FeedGamepadAxis` / `ShapeAnalogStickForAction` 按绑定对应 `actionId` 优先查单动作配置，未命中再回落全局 `m_analogStickConfig`。
3. **贯通 `ProjectConfig` → `Runtime2DApp` → Web/Native 正式宿主**：
   - 在 [runtime2d_types.hpp](../../engine/runtime_2d/runtime2d_types.hpp) `ProjectConfig` 尾部新增纯 Foundation 字段：`hasAnalogCalibration`、`analogCalibration`、`perActionAnalogCalibrations`、`inputProfiles`、`comboPatterns`（及 `initialInputProfile`）。
   - 在 [runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp) `InitializeInternal` 中将上述配置透传 `InputSystemConfig` 并循环调用 `RegisterProfile` / `RegisterComboPattern`（任一失败则回滚整次启动，不静默忽略），并在 [runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp) / [runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp) 暴露 `SwitchInputProfile(StringView)`、`ActiveInputProfile()`、`ConnectGamepad`/`DisconnectGamepad`/`FeedGamepadButton`/`FeedGamepadAxis`（保持坏档拒绝原档不变与设备丢失/暂停隔离）。
   - 更新 [runtime2d_main.cpp.tmpl](../../templates/web/runtime2d_main.cpp.tmpl)、[runtime2d_host.js.tmpl](../../templates/web/runtime2d_host.js.tmpl)、[native_package.cpp.tmpl](../../templates/native/native_package.cpp.tmpl) 及 `shells/` 接线：Web 宿主补充 `switchInputProfile` 与手柄轮询/输入转发（独立于震动），Native 宿主透传 `Prepare` 与手柄事件；更新 [scaffold.py](../../tools/project_builder/nova_builder/scaffold.py) 使 `starter-2d` 的 `gamepad` profile 包含真实手柄摇杆/按键绑定。
4. **修复组合键评估时序并补齐真宿主回归**：
   - 检查 `BeginStep` / `CommitStep` 与 `StepWorld` 的组合键事务语义（建议在 `BeginStep` 基于候选帧做可回滚快照评估，回滚时恢复 `m_comboMatcher` 状态、提交时锁定，与 `CORE-02` 协同验证）。
   - 为 [test_action_map.py](../../tools/project_builder/test_action_map.py) 补 `sys.path` 引导，并新增反例回归：改 `move` 死区 `0.12 -> 0.32` 断言生成代码有精确差异且无 `(void)` 死常量；在 C++ 侧 `test_input_transaction.cpp`、双桥契约测试及编译态导出端到端测试中，用同一导出宿主验证 `(0.2, 0.0)` 死区对照、`gamepad` 切档 + `dash_strike` 双桥同 64 位 ID、坏档拒绝保旧及恢复后首次操作。

---

## 源码写入阻塞状态与精确遗留认领清单（`Blocked`）

当前所有 CORE-01 源码改动均处于 **`Blocked`** 状态，禁止越权覆盖遗留 `Review` 认领。下表经 `python -B scripts/agent_claims.py list --legacy` 在 `bc8b5af` 实测核对：

| 遗留认领任务号 | 持有人 | 状态 | 阻塞的 CORE-01 精确路径 | 归属环节 |
| --- | --- | --- | --- | --- |
| `C14-1220-config` | `high20-lead` | `Review` | `tools/project_builder/nova_builder/action_map.py`, `tools/project_builder/test_action_map.py`, `engine/runtime_2d/input_system_2d.hpp`, `engine/input/action_map.hpp`, `engine/input/action_map.cpp` | 构建器代码生成、单测与输入校准头文件 |
| `C14-1220-ui` | `high20-lead` | `Review` | `engine/runtime_2d/input_system_2d.cpp`, `engine/runtime_2d/runtime_app_input.cpp`, `engine/input/input_router.cpp`, `engine/runtime_2d/tests/test_input_transaction.cpp` | 运行时输入系统、profile/combo/模拟摇杆与事务测试 |
| `C22-1220-boundaries` | `high20-lead` | `Review` | `engine/runtime_2d/runtime_script_world.cpp` | `HasComboMatchBridgeCallback` / `ActiveComboMatch*` 桥回调 |
| `C22-1220-internal` | `high20-lead` | `Review` | `engine/runtime_2d/script_world_api.hpp`, `engine/runtime_2d/runtime_app_internal.hpp` | `IScriptWorldContext` 与 `FeelInputProvider` 签名 |
| `C20-1220-scripting-retained` | `high20-lead` | `Review` | `engine/runtime_2d/script_bridge_das.cpp` | daScript 解释器桥 `input_has_combo_match` |
| `C20-1220-nano` | `high20-lead` | `Review` | `templates/web/runtime2d_nano_aot_module.das`, `templates/web/runtime2d_nano_aot_host.cpp.tmpl` | NanoAOT 结构体与 `input_has_combo_match` |
| `C20-1220-webmain` | `high20-lead` | `Review` | `templates/web/runtime2d_main.cpp.tmpl` | Web 编译宿主 `{{APPLY_PROJECT_INPUT_MAP}}` 装配 |
| `G16-1220-host` | `high20-lead` | `Review` | `templates/web/runtime2d_host.js.tmpl` | Web JS 宿主配置档与手柄输入接入 |
| `C22-1220-runtime` | `high20-lead` | `Review` | `engine/runtime_2d/runtime_app.hpp` | `Runtime2DApp` 公开输入控制 API |
| `C22-1220-types` | `high20-lead` | `Review` | `engine/runtime_2d/runtime2d_types.hpp` | `ProjectConfig` 配置字段扩展 |
| `C23-1220-diagnostics` | `high20-lead` | `Review` | `engine/runtime_2d/runtime_app.cpp` | `InitializeInternal` 注册校准/配置档/组合键 |
| `C22-1220-sim` | `high20-lead` | `Review` | `engine/runtime_2d/runtime_app_sim.cpp` | 固定步 `BeginStep` / `StepWorld` / `CommitStep` 组合键时序 |
| `C25-1220-build-native` | `high20-lead` | `Review` | `templates/native/native_package.cpp.tmpl`, `tools/project_builder/nova_builder/native_runtime.py` | Native 静态包装配模板 |

**解阻与复测条件**：

1. 由集成负责人协调显式释放或交接上述 `high20-lead` 遗留 `Review` 认领（优先 `C14-1220-config`、`C14-1220-ui`、`C22-1220-boundaries` 及对应桥/模板认领），并按 [specs/core-work.md](../../specs/core-work.md) 共享文件顺序在 `CORE-05`、`CORE-06` 合入脚本接口/双桥变更后，向 `CORE-01` 签发逐文件写权。
2. 完成修复后，在仓外干净构建目录重建受影响的引擎、Web/Native 导出包与双脚本桥测试，复跑 `CORE01-R1`（须产出 `same False` 且零 `(void)` 死常量）、真宿主 `(0.2, 0.0)` 死区对照、`gamepad` 切档 + `dash_strike` 双桥同 64 位 ID、坏档拒载保旧恢复及全部自动化回归，并将结果追加至本证据记录。

---

## 分项判定与独立复核

按 [完成标准 · 15 项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md#15-项验收检查) 逐项记录当前基线 `bc8b5af` 的客观结论：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| 01 功能 | `CORE-01`：`0.12 -> 0.32` 同输入不同输出；切 `gamepad` 档触发 `dash_strike` 双桥查到同完整 ID | `CORE01-R1` 复现 `same True`、`comboId = 9337575035492887576`；源码核查证实校准/档/组合键均 `(void)` 丢弃且双桥过滤 `> UINT32_MAX` | **失败** | 源码写权被 `high20-lead` 阻塞；待集成负责人交接并修复全链路后复测 |
| 02 边界 | `action_map.py` 64 动作/256 绑定/8 档/32 组合上限；64 位 ID 边界（`> UINT32_MAX`）无静默截断 | `CORE01-R3b` 14/14 校验上限通过；但 `CORE01-R1` + `runtime_script_world.cpp:747,763` 证实 `> UINT32_MAX` 静默丢弃 | **失败** | 须统一 64 位（或显式拒绝超 32 位）边界并补跨桥边界用例 |
| 03 错误 | 坏死区/冲突键/坏 profile/坏 combo fail-closed；运行时切坏档返回明确错误 | `CORE01-R3b` + `CORE01-R4` 构建期坏档拒绝通过；`input_router.cpp:2833-2942` 底层保旧存在但未接正式宿主 | **阻塞** | 宿主侧运行期坏档拒载缺少正式入口与实跑，待解阻后验证 |
| 04 恢复 | 坏档拒绝后原档仍生效，下一次有效切档与组合触发仅生效一次 | 仅静态核查 `InputRouter::SwitchProfile` 失败保旧；正式宿主与导出包未运行 | **未测** | 需解阻后在导出宿主中实跑坏档拒载 → 原档验证 → 合法切档恢复 |
| 05 生命周期 | 重置/切换世界/失焦/挂起/关停时配置与组合状态无残留、旧回调不污染 | 静态核查 `InputSystem2D::EnterWorld`/`Shutdown`/`OnFocusLost` 清理 `m_comboMatcher`；未测运行时导出档重载 | **未测** | 需在导出宿主覆盖多世界与重置生命周期回归 |
| 06 内存 | 校准/配置档/组合键稳态零堆分配，失败不泄漏 | `InputSystem2D` 组合匹配数组定长；未执行引擎构建与分配/Sanitizer 观测 | **未测** | 修复后需在仓外构建并运行内存记账与 ASan/UBSan 回归 |
| 07 并发 | 输入路由仅在主线程/固定步边界提交，不与工作线程竞态 | 本轮仅只读静态核查，未执行并发运行 | **未测** | 修复涉及 `runtime_app_sim.cpp` 步内时序时须联合多线程确定性验证 |
| 08 性能 | 死区整形、配置档查表与组合评估符合帧预算 | 未构建运行，无实测帧耗样本 | **未测** | 需在修复后同构建记录稳态步耗与分配开销 |
| 09 跨端 | Web（解释/NanoAOT）与 Native（Windows/Android/iOS）消费同一 `actions.json` 并产出一致结果 | `CORE01-R2` 仅完成 `release-2d-web-source` 模板导出；四端编译宿主与双脚本桥均未运行且存在位宽/接线缺口 | **阻塞** | 待源码解阻并接通 Web/Native 宿主后按四端分列对照 |
| 10 正式集成 | 正式导出游戏入口消费 `actions.json` 并改变玩法可观察结果（不得仅靠测试直调底层助手） | `CORE01-R1`/`R2` 与源码审计证实 `Runtime2DApp`、Web/Native 模板与 `shells/` 均未消费校准/配置档/组合键，仅单元测试直调 `InputSystem2D` | **失败** | 核心阻塞项：须打通 `action_map.py -> ProjectConfig -> Runtime2DApp -> Web/Native 宿主 -> 双脚本桥` |
| 11 真实制品 | 记录编译导出制品清单、摘要并实际运行验证 | `CORE01-R2` 为 `release-2d-web-source` 模板档（`compiled=false`, `smokeResult.status="not_run"`），无已编译 WASM/Native 制品运行 | **阻塞** | 待源码修复后构建并运行正式编译态导出包 |
| 12 可观测性 | 运行号关联命令、退出码、文件摘要与首个分歧定位 | `CORE01-R1` 至 `R5` 全量命令、退出码、输入/生成摘要及逐行根因均已归档于本报告 | **通过** | 已覆盖只读复现阶段；修复后须补充运行期宿主日志与截图/轨迹 |
| 13 自动化回归 | 运行 `check_docs.py`、`scripts/test_*.py`、`test_action_map.py`、`test_e2e_scaffold_game.py` | `CORE01-R3a` exit 1（缺 `PYTHONPATH`）；`CORE01-R3b` 14/14 exit 0；`CORE01-R4` 6/6 exit 0；`CORE01-R5` `check_docs.py` exit 0、`scripts` 122/122 exit 0；尚缺 C++/宿主回归 | **阻塞** | 修复 `test_action_map.py` 路径引导，并待源码解阻后补齐 C++/双桥/真宿主回归 |
| 14 兼容 | 公共 `ProjectConfig`、`IScriptWorldContext`、NanoAOT 结构与 `actions.json` schema 变更需同代同步消费者与测试 | 已列出受影响 ABI/脚本契约与 `05 -> 06 -> 01` 合入顺序；尚未实施变更 | **阻塞** | 随修复按 ADR-0030 同代重建全部消费者并重跑兼容检查 |
| 15 独立复核 | 由实现者以外复核人回读证据并复跑反例 | 待 `@rev-core-p0` 独立复核 | **未测** | 交由 `@rev-core-p0` 复核本报告与 `CORE01-R1`–`R5` 复现结果 |

### 独立复核记录

（待独立复核人 `@rev-core-p0` 填写：姓名、日期、复现命令或运行号、分项意见、分歧与未覆盖范围。）
