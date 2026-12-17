# SPEC-009 WIRE-07 证据报告：生成绑定统一消费（daScript 脚本与 RmlUi UI 共享同一稳定字段表）

2026-12-15 · `WIRE-07` · 对照 [SPEC-009 任务表](../../specs/009-industrial/work.md)、[SPEC-009 复核记录](../../specs/009-industrial/data-model.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md)、[反射证据](../../engine/reflection/evidence.md) 与 [绑定生成器说明](../../tools/binding_generator/README.md)。

- **只写范围**：严格限定在新建目录 `tests/wire07_generated_bindings/` 共 12 个文件（`CMakeLists.txt`、`wire07_schema_def.hpp`、`wire07_schema_tool.cpp`、`binding_gate.py`、`wire07_binding_host.hpp`、`wire07_binding_host.cpp`、`test_wire07_generated_bindings.cpp`、`wire07_ui_san_probe.cpp`、`verify.py`、`evidence.md`、`scripts/hud_logic.das`、`scripts/hud_dropped_hp.das`）；对 `engine/`、`tools/`、根 `CMakeLists.txt`、`docs/`、`specs/` 保持零修改。
- **隔离构建目录**：全部临时构建、生成绑定、独立 `em-cache`、日志、链接图与 `summary.json` 均输出至仓库外 `C:/AA/.temp/NovaEngine/spec009_wire07/`。

## 1. 复现命令与实测环境

在 `c:/AA/tools/GameEngine` 下执行（退出码均为 `0`）：

```powershell
python -B tests/wire07_generated_bindings/verify.py --output C:/AA/.temp/NovaEngine/spec009_wire07
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

| 组件 / 依赖 | 实测版本 / 锁定信息 |
| --- | --- |
| 工具链根目录 | `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`（`NOVA_TOOLCHAIN_ROOT`） |
| Native x64 编译器 | `g++.exe (GCC) 15.1.0`（静态链接 libgcc/libstdc++） |
| Emscripten wasm32 编译器 | `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)` + Node `v26.8.1` + 独立 `EM_CACHE` |
| 真实 daScript 解释器 | `0.6.6`（锁定提交 `886801f9d006a878deb83de86f73f02545459338`，双端静态库 `libnova_das_full.a` / `libnova_das_uriparser.a` SHA-256 核验通过） |
| 真实 RmlUi 运行时 | `6.1`（锁定提交 `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`，0 补丁，`RMLUI_FONT_ENGINE=none`、`RMLUI_SVG_PLUGIN=OFF`、`RMLUI_LOTTIE_PLUGIN=OFF`、`RMLUI_THIRDPARTY_CONTAINERS=OFF`、`BUILD_SHARED_LIBS=OFF`） |

## 2. 单一真相源架构与统一消费闭环

1. **单一真相源自动生成**：
   - [wire07_schema_def.hpp](wire07_schema_def.hpp) 唯一注册枚举 `ActionMode`（`Penalty=-1`、`Normal=1`、`Boost=2`）与类型 `PlayerHudState`（`TypeGUID=0x4E56573037001001`、6 个属性含 64 位 `stableFieldId=4294967303` 的 `bonus` 及带 `Save|Observe|Export` 标志的必需持久化字段 `score(1001)`/`hp(1002)`/`combo(1003)`/`alive(1004)`/`bonus(4294967303)`、2 个方法 `ApplyAction` 与 `ComputeRating`、1 个信号 `OnHudChanged`）。
   - Stage 1 分别编译并运行 Native x64 与 Emscripten wasm32 的 `nova_wire07_schema_tool --emit-schema`，经 [export_schema.py](../../tools/binding_generator/export_schema.py) 规范化后双端 `api_schema.json` **逐字节 100% 一致**（`SHA-256 = d0c5d6ac40bf166ff972129601dfa8f76de25e207211d27dd9478ba97f4077bf`）。
   - 经 [binding_gate.py](binding_gate.py) 调用真实 [generate.py](../../tools/binding_generator/generate.py) 生成 `engine_c_api.h`、`das_bindings.hpp`、`DAS_GAME_API.md`，二次重复生成逐字节完全一致，并通过 [verify_generated.py](../../tools/binding_generator/verify_generated.py)（`gcc`/`emcc` 严格 C99、`g++`/`em++` C++20 `-fno-exceptions -fno-rtti`、零 STL/私有头泄漏与注入负例检测）及生成器单测 **9/9 OK**。
2. **脚本与 UI 共享同一生成稳定字段表**：
   - **daScript 0.6.6 消费端**：[wire07_binding_host.cpp](wire07_binding_host.cpp) 直接遍历生成的 `nova::generated::das_bindings::kTypes[0].properties` 与 `kEnums` 生成 `499 B` daScript 字段 ID / 枚举常量前置声明并拼接 [hud_logic.das](scripts/hud_logic.das)（脚本正文零硬编码数字字段 ID），由真实 `DaScriptReloadFactory` + `ReloadSession` 编译运行；同时完整实现生成的 `engine_c_api.h` C ABI 函数（`nova_player_hud_state_{get,set}_*`、`apply_action`、`compute_rating`）路由至 `ClassDB::CallVariantByName` / `InvokePtrCall` 与真实 daScript 虚拟机。
   - **RmlUi 6.1 UI 消费端**：[test_wire07_generated_bindings.cpp](test_wire07_generated_bindings.cpp) 直接遍历**同一份** `nova::generated::das_bindings::kTypes[0].properties` 与 `methods` 向真实 `UiSystem` DataModel（`data-model="hud"`）注册全部 6 个字段与 `ApplyAction` 回调；每次脚本或 C API 变更状态后，按同一生成表的 `stable_field_id` 读取字段并同步至中文 HUD RML（`得分：{{ score }}`、`生命：{{ hp }}`、`连击：x{{ combo }}`、`加成：+{{ bonus }}`、`护盾已激活`、`角色已阵亡`、按钮 `执行脚本动作`），核验 `UiDomSnapshot` 文本、条件显隐、`layoutVersion` 递增与 `Graphics2D` 绘制提交。
3. **反例与不破坏旧绑定**：
   - 构建期删除必需持久化字段 `hp`（`stableFieldId=1002`）后：Native 与 WASM 的 `nova_wire07_schema_tool --gate-compat-drop-required` 经 `ClassDB::CheckCompatibilityWith` 均明确拒绝（退出码 `2`，`baseline property stableFieldId removed`）；`binding_gate.py --baseline` 明确拒绝（退出码 `2`，指明 `PlayerHudState.hp` / `1002`）且**保持旧生成文件 SHA-256 100% 不变**；直接删除必需 `defaultValue` 传入 `generate.py` 亦明确退出 `1`。
   - 运行期 [WIRE07-03] 同时验证 `ClassDB::CheckCompatibilityWith` 拒绝删除 `hp`/`score`、剥离 `Save` 标志及变更字段类型，且 `CompatGatedFactory` 拒绝遗漏必需 `Save` 字段 `hp(1002)` 的真实 daScript 候选脚本 [hud_dropped_hp.das](scripts/hud_dropped_hp.das)；拒绝后已加载旧生成绑定继续执行（`score: 103 -> 125 -> 338`，`rating=272`，中文 DOM 与布局持续正确更新，0 崩溃 0 泄漏）。

## 3. 实测数据总览

### 3.1 Stage 1 & Stage 2 生成产物与门禁核验

| 核验项 | 实测结果 |
| --- | --- |
| 规范化 `api_schema.json` SHA-256（Native == WASM） | `d0c5d6ac40bf166ff972129601dfa8f76de25e207211d27dd9478ba97f4077bf`（`schemaNativeWasmIdentical=true`） |
| 生成 `engine_c_api.h` SHA-256 | `adef06aba905e9d03f2df99b703045fb221342e3e5966304d8bf1969c802ae9a` |
| 生成 `das_bindings.hpp` SHA-256 | `82b1f8711d785017c0ed4eb1d8d16b5c0e58a8271ea74fe704dbb0ac0d168710` |
| 生成 `DAS_GAME_API.md` SHA-256 | `c202694c49ad11d3e3ea1017369486308c7526b8044509f4ff1187c35b03272d` |
| `ClassDB::CheckCompatibilityWith` 删 `hp(1002)` 门禁退出码 | Native=`2` / WASM=`2`（非零拒绝，`GATE_REJECTED`） |
| `binding_gate.py` 删 `hp(1002)` 门禁退出码 & 旧产物保护 | 退出码=`2`（`oldBindingsUnchangedAfterRejection=true`） |
| `generate.py` 删必需 `defaultValue` 负例退出码 | 退出码=`1`（非零拒绝） |
| `tools/binding_generator/tests` 单测 | `9/9 OK` |

### 3.2 Native x64 vs Emscripten wasm32 双端运行态 100% 逐位一致

| 目标 | 编译器 / 宿主 | 总检查数 | 失败 | Foundation 泄漏 | 全局 FNV-1a64 指纹 | 产物大小 / SHA-256 | 链接图大小 |
| --- | --- | ---: | ---: | ---: | --- | --- | ---: |
| `native` (Windows x64) | `g++.exe (GCC) 15.1.0` | `303` | `0` | `0`（`active=0 bytes=0`） | `bf3de493089fedc7` | `180,605,875 B`<br>`973125442545f4d0dc4aa65ab122c196da4bfb1f943fa5434be8ab0a8e5d5369` | `239,198,571 B` |
| `wasm` (Emscripten wasm32) | `emcc 3.1.41-git` / Node `v26.8.1` | `303` | `0` | `0`（`active=0 bytes=0`） | `bf3de493089fedc7` | `27,885,419 B`<br>`373e006ab0ce19728687697ffbad4a524e577055271642be6b23eed07a3f9c8f` | `68,652,017 B` |

双端规范化标准输出 6 行**逐字节 100% 一致**：

- `WIRE07-01`: `schema_hash=a3b2fd41b2b603fb props=6 methods=2 prologue_bytes=499 draws=9 layout_ver=1`
- `WIRE07-02`: `normal_score=15 boost_score=113 penalty_score=103 rating_ptr=70 rating_def=55 layout_ver=4`
- `WIRE07-03`: `compat_drop_hp_rej=1 compat_drop_score_rej=1 compat_save_rej=1 compat_retype_rej=1 script_drop_rej=1 old_binding_score=125 old_binding_rating=272`
- `WIRE07-04`: `rounds=6 final_score=338 final_combo=10`
- `WIRE07-LEAK`: `active=0 bytes=0`
- `NOVA_WIRE07_GENERATED_BINDINGS`: `checks=303 failures=0 leaks=0 clean=1 overall_hash=bf3de493089fedc7`

### 3.3 Emscripten ASan / UBSan 实测与诚实边界记录

| Sanitizer 模式 | `nova_wire07_schema_tool`（反射 + 兼容门禁） | `nova_wire07_ui_san_probe`（RmlUi 6.1 + `UiSystem` DataModel + `das_bindings.hpp`） | 说明 |
| --- | --- | --- | --- |
| Emscripten ASan (`-fsanitize=address -fno-sanitize-recover=all`) | **PASS**（`failures=0 leaks=0`，门禁退出 `2`） | **PASS**（`WIRE07_UI_SAN_PROBE checks=28 failures=0 leaks=0`） | ASan + LSan 零越界、零泄漏通过 |
| Emscripten UBSan (`-fsanitize=undefined -fno-sanitize-recover=all`) | **PASS**（`failures=0 leaks=0`，门禁退出 `2`） | **RmlUi `-fno-rtti` vptr 冲突（如实保留）** | `rmlui-58c75153/Source/Core/Core.cpp:160:18` 命中 `member call on address ... object has invalid vptr`（因自有 `nova_ui` 强制 `-fno-rtti` 而 UBSan 默认开启 `vptr` 检查所致） |

## 4. ADR-0012 零 STL、依赖审计与仓级门禁

- **源码静态审计**：`tests/wire07_generated_bindings/` 全部 6 个自有 C++/H 文件通过 `scripts/check_docs.py::cpp_violations`（0 违规），0 处 `std::`、0 处 `daScript/` 或 `RmlUi/` 泄漏；`wire07_binding_host.hpp`（含生成头 `das_bindings.hpp`、`engine_c_api.h`）双端 `-H -fsyntax-only` 独立编译零供应商/STL 泄漏。
- **编译与符号隔离**：`compile_commands.json` 核验自有测试翻译单元全部携带 `-fno-exceptions -fno-rtti` 且零供应商头路径；`nm -C` / `llvm-nm -C` 核验自有目标零 `das::`、`Rml::` 及 STL 容器符号；双端链接图均确证链接真实 `libnova_das_full.a`、`compileDaScript`、`bridge.o`、`libnova_script_reload.a`、`libnova_reflection.a`、`libnova_ui.a` 与 `librmlui`，且零命中 FreeType / LunaSVG / rlottie；Native PE 零 `libstdc++` 动态依赖。
- **仓级门禁**：`python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"`（54/54 OK）全部退出 `0`，仓内零残余 `__pycache__`/`*.pyc`。

## 5. 边界声明

- 本套件使用 `rhi::NullDevice` + `render::Graphics2D` Headless 渲染与 Node wasm32 宿主，覆盖单一真相源生成、daScript 0.6.6 与 RmlUi 6.1 DataModel 同表驱动、中文 HUD DOM/布局更新、反例构建/运行态拒绝与旧绑定续跑；不替代真机 GPU 像素回读测试。
- 全量目标因链接预编译非 ASan 的 `libnova_das_full.a` 归档，故 Emscripten ASan/UBSan 在源码自建的 `nova_wire07_schema_tool` 与 `nova_wire07_ui_san_probe` 上实测（ASan 双目标 100% PASS，UBSan 在 `schema_tool` 100% PASS、RmlUi 侧如实记录 `-fno-rtti` `vptr` 冲突）。
