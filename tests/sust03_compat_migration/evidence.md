# SPEC-009 SUST-03 验收证据：动态插件装卸重载、兼容矩阵与 REC-10 热更迁移中断恢复

对应规格：[specs/009-industrial/work.md](../../specs/009-industrial/work.md)（`SUST-03`）、[docs/architecture/FAILURE_RECOVERY.md](../../docs/architecture/FAILURE_RECOVERY.md)（`REC-06`、`REC-10`）、[docs/engineering/COMPATIBILITY.md](../../docs/engineering/COMPATIBILITY.md)。

## 1. 交付文件与纯度约束

全部新增交付严格位于 `tests/sust03_compat_migration/`，未修改根 `CMakeLists.txt`、`engine/extension/`、`engine/scripting/`、`engine/runtime_2d/`、`docs/`、`specs/`，零 STL 违规（ADR-0012）：

- [CMakeLists.txt](CMakeLists.txt)：独立构建配置，Windows Native 编译 6 个纯 C99 独立 `.dll`（零链接宿主 `nova_extension`）及零 STL C++20 宿主测试程序；WASM 编译静态 C99 插件归档与相同测试宿主（支持 Release / ASan / UBSan）。
- [sust03_plugins.h](sust03_plugins.h)、[plugin_v1_c99.c](plugin_v1_c99.c)、[plugin_v2_c99.c](plugin_v2_c99.c)、[plugin_bad_major_c99.c](plugin_bad_major_c99.c)、[plugin_short_struct_c99.c](plugin_short_struct_c99.c)、[plugin_partial_fail_c99.c](plugin_partial_fail_c99.c)、[plugin_rec06_ok_c99.c](plugin_rec06_ok_c99.c)：纯 C99（`-std=c99 -Wall -Wextra -Werror -pedantic`）插件实现。
- [test_sust03_main.cpp](test_sust03_main.cpp)：零 STL C++20（`-std=c++20 -fno-exceptions -fno-rtti -Wall -Wextra -Werror`）双端验证宿主。
- [verify.py](verify.py)：隔离目录（默认 `C:/AA/.temp/NovaEngine/spec009_sust03`，独立 `EM_CACHE`）一键复现脚本。

## 2. 复现命令与工具链环境

```powershell
$env:NOVA_TOOLCHAIN_ROOT = "C:/AA/.temp/NovaEngine/TASK-008-03/toolchain"
python -B tests/sust03_compat_migration/verify.py --output C:/AA/.temp/NovaEngine/spec009_sust03
```

实测工具版本：

| 工具 | 实测版本 |
| --- | --- |
| GCC / G++ | `gcc.EXE (GCC) 15.1.0` / `g++.EXE (GCC) 15.1.0`（`w64devkit`） |
| Emscripten | `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)` |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `1.13.2.git.kitware.jobserver-pipe-1` |
| Node.js / Python | `v26.8.1` / `Python 3.11.0`（AMD64） |

## 3. 实测结果总览

总检查项：**81 / 81 PASS**（`RESULT PASS`，0 失败，日志与摘要落盘于 `C:/AA/.temp/NovaEngine/spec009_sust03/verification_summary.json`）。

### 3.1 四档双端执行与逐行一致性

| 目标档位 | 插件加载模式 | 用例数 | 断言数 | 失败数 | 内存泄漏 | 结论 |
| --- | --- | ---: | ---: | ---: | ---: | --- |
| `native_x64`（Release） | `win32_dll`（`ptr=8`） | 4 | 262 | 0 | 0 | **PASS** |
| `wasm32_release` | `wasm_static`（`ptr=4`） | 4 | 262 | 0 | 0 | **PASS** |
| `wasm32_asan`（`-fsanitize=address -fno-sanitize-recover=all`） | `wasm_static`（`ptr=4`） | 4 | 262 | 0 | 0 | **PASS** |
| `wasm32_ubsan`（`-fsanitize=undefined -fno-sanitize-recover=all`） | `wasm_static`（`ptr=4`） | 4 | 262 | 0 | 0 | **PASS** |

除 `SUST03_RUNTIME plugin_mode=... ptr=...` 行外，4 档规范化输出逐行完全一致：

```text
SUST03_CASE01 v1_score=10 v2_migrated_score=35 reload_cycles=5 leaks=0
SUST03_CASE02 bad_major=REJECTED short_struct=REJECTED rec06_rollback=1 rec06_reregister=1 leaks=0
SUST03_CASE03 reflection_compat=OK script_profiles=OK asset_headers=OK leaks=0
SUST03_CASE04 rec10_type_fail=ROLLED_BACK rec10_oom_fail=ROLLED_BACK old_continue=20 publish_once=2,2,2 v2_score=40 leaks=0
NOVA_SUST03_TESTS summary cases=4 checks=262 failures=0 failed_cases=0
NOVA_SUST03_TESTS PASS
```

### 3.2 Windows Native 真实动态插件 DLL 产物审计

6 个独立纯 C99 DLL 全部由 `objdump -p` 核验：均导出 `nova_sust03_plugin_entry`，且仅导入 `kernel32.dll` + `msvcrt.dll`（零宿主符号耦合、零 `libstdc++`）：

| 动态库 | 角色 | 字节大小 | 导出入口 | PE 导入 |
| --- | --- | ---: | --- | --- |
| `sust03_plugin_v1.dll` | v1 合法插件（`+delta`，快照 v1） | 40,483 B | `nova_sust03_plugin_entry` | `kernel32.dll`, `msvcrt.dll` |
| `sust03_plugin_v2.dll` | v2 兼容升级插件（`+2*delta` + `v2_bonus`，向下兼容恢复 v1 快照） | 40,995 B | `nova_sust03_plugin_entry` | `kernel32.dll`, `msvcrt.dll` |
| `sust03_plugin_bad_major.dll` | 不兼容 `abi_major=2` 负例 | 37,851 B | `nova_sust03_plugin_entry` | `kernel32.dll`, `msvcrt.dll` |
| `sust03_plugin_short_struct.dll` | 精确堆截断短结构体（`REQUIRED_SIZE - 4`）负例 | 36,834 B | `nova_sust03_plugin_entry` | `kernel32.dll`, `msvcrt.dll` |
| `sust03_plugin_partial_fail.dll` | `REC-06` 启动中途注册失败负例（含已注册语言与孤儿宿主分配） | 38,906 B | `nova_sust03_plugin_entry` | `kernel32.dll`, `msvcrt.dll` |
| `sust03_plugin_rec06_ok.dll` | `REC-06` 回滚后同名再注册验证插件 | 38,973 B | `nova_sust03_plugin_entry` | `kernel32.dll`, `msvcrt.dll` |

宿主可执行文件 `nova_sust03_tests.exe` 同样经 `objdump -p` 核验仅导入 `kernel32.dll` + `msvcrt.dll`。

### 3.3 分用例覆盖明细

1. **`SUST03-01`（81 checks）— 动态插件装卸重载与 5 轮高频轮换**：
   - 宿主 `LoadLibraryA("sust03_plugin_v1.dll") -> GetProcAddress -> NovaExtensionHost_InvokeEntry -> create -> add_score(10)=10 -> snapshot(33 B) -> destroy -> UnregisterLanguage -> RevokeToken`（验证吊销后旧 token 返回 `NOVA_EXT_ERR_INVALID_TOKEN`）`-> FreeLibrary`；
   - 重新签发 token 并 `LoadLibraryA("sust03_plugin_v2.dll")`，加载 v1 快照无损迁移至 v2 实例（`score=10, bonus=5, name="alpha"`），执行 v2 规则 `add_score(10)=30` 与 `v2_bonus()=35`，拒载不支持的 v3 快照版本，随后清理并 `FreeLibrary`；
   - 连续执行 5 轮 `v1 <-> v2` 动态加载/卸载循环，每轮结束验证 `registered_count == 0`、`ActiveAllocCount == 0`、`ActiveAllocBytes == 0`。
2. **`SUST03-02`（46 checks）— ABI 拒载矩阵与 `REC-06` 部分注册失败恢复**：
   - 在已加载活跃 v1 插件的前提下，依次加载 `sust03_plugin_bad_major.dll`（`NOVA_EXT_ERR_ABI_MISMATCH`）与 `sust03_plugin_short_struct.dll`（`NOVA_EXT_ERR_SHORT_STRUCT`，WASM ASan 下零越界读），以及宿主侧 `init_info` 主版不匹配与精确堆短前缀检查；
   - 加载 `sust03_plugin_partial_fail.dll`（先注册 `sust03-rec06-a` 并做 2 次宿主分配、提前释放 1 块留 1 块孤儿 192 B，随后在第二个语言注册缺少 `restore` 回调失败），验证宿主原子回滚全部部分注册并释放孤儿分配（无双重释放、无泄漏），卸载后立刻加载 `sust03_plugin_rec06_ok.dll` 同名注册 `sust03-rec06-a`、查询、执行并卸载成功；原有活跃 v1 插件全程未受污染。
3. **`SUST03-03`（55 checks）— `COMPATIBILITY.md` 跨模块兼容矩阵**：
   - **Reflection Schema（`nova_reflection`）**：`ClassDB::CheckCompatibilityWith` 放行合法演化（`schemaVersion 1->2`、保留 `stableFieldId` 改名、新增持久化字段/枚举项/默认尾参），拒绝 `schemaVersion` 降级（`VersionMismatch`）、删除/改型/去 `Save` 标记的 `stableFieldId`、枚举重编号、破坏方法签名（`IncompatibleContent`）；`ValidateReflectionAbi` 覆盖主/次/Schema 版本越界拒载。
   - **脚本档（`nova_packaging`）**：以真实 RFC 8032 Ed25519 签名清单覆盖 `Release2DMinigameStatic`（AOT 静态档，仅放行 `DataOnly`，拒载远程脚本 `RemoteLogicDisallowed`/`UnsupportedRepresentation` 及伪装数据扩展的 `.das` 源码 `SpoofedExecutableExtension`）、`Release2DMinigameSource`（Interpreter 源码档，在 `MinigameWx`/`DevDesktop Windows` 放行，在 `IOS` 强制 `UnsupportedRepresentation`），并校验 `SecurityVersionDowngrade`、`SchemaHashMismatch`、`EngineAbiMismatch`。
   - **资源二进制版本头（`nova_cook_reader`）**：验证有效 `schema:1` 清单与 `NRG1` 纹理、`NAT1` 图集、`NPF1` 预制体二进制校验；拒载 `NRG2`/`NAT2`/`NPF2` 魔数、未支持的 `schema:2` 清单、0 版本预制体、截断载荷与跨档像素格式失配，并确认既有活动 `CookedBundle` 保持完好。
4. **`SUST03-04`（80 checks）— `REC-10` 多程序热更迁移中断与重试只发布一次**：
   - 首先建立无故障 E08 对照（旧分 `10` -> 热更 v2 -> 命中得 `30`）；
   - 构建 3 程序依赖闭包（`100 -> 200 -> 300`）与活跃回调订阅，v1 运行 1 步（`score=10, signal_count=1`）；
   - **中断注入 1（中途类型冲突）**：程序 `100`/`200` 已完成准备、绑定与状态迁移，程序 `300` 字段 `kScoreField` 由 `Int64` 改为 `String` 触发 `ReloadPhase::Migration` 失败 -> 整批回滚、3 个候选程序全部析构、线上版本仍为 `1,1,1`、线上状态零污染；
   - **中断注入 2（中途 OOM）**：通过 `FaultInjectingAllocator` 在第 1 个实例迁移暂存完成后注入分配失败 -> `ErrorCode::OutOfMemory` 于 `ReloadPhase::Migration` 整批回滚、零泄漏、线上状态零污染；
   - **旧局继续正常运行**：在两次失败后继续以 v1 规则推进 Tick 2（`score 10 -> 20`，`signal_count 1 -> 2`）；
   - **修正后重试只发布一次**：修复候选脚本后验证在途调用（`CallLease`）阻止提前提交，排空并在 Tick 边界提交成功（版本 `2,2,2`、数据精确保留 `score=20, signal_count=2, combo=1`、旧回调撤销、v2 推进 Tick 4 得 `40` 且旧程序 0 幽灵调用）；**立即重复调用 `CommitPrepared` 返回 `ErrorCode::NotFound`**（版本号严格保持 `2,2,2`，绝不重复发布）；销毁会话后自定义追踪分配器报告 `ActiveCount == 0, ActiveBytes == 0, InvalidDeallocs == 0`。

### 3.4 回归与仓级门禁

| 门禁 | 实测命令 | 结果 |
| --- | --- | --- |
| C ABI 兼容回归 | `python -B tests/abi_compat/verify.py --output C:/AA/.temp/NovaEngine/spec009_sust03/abi_compat_regression` | **PASS**（4 档 `5 cases / 303 checks / 0 failures` + Emscripten ASan/UBSan LIVE 自检通过） |
| 文档与 ADR-0012 STL 门禁 | `python -B scripts/check_docs.py` | **exit 0**（`OK 147 documents, 7 PRDs, 19 ADRs, 7 specs, 42 requirements, 42 scenarios, 42 tasks, 12 experiments, 435 execution units`） |
| 脚本单测 | `python -B -m unittest discover -s scripts -p "test_*.py"` | **exit 0**（**54/54 OK**） |

## 4. 已知边界与缺口说明

- Windows Native 使用的 `w64devkit` MinGW GCC 15.1.0 不自带 `libasan`/`libubsan`，因此 ASan/UBSan 运行时内存与未定义行为检测覆盖位于 Emscripten `wasm32_asan` / `wasm32_ubsan` 两档（在初次运行 `wasm32_asan` 时实际检出并修复了一处测试栈计数器析构顺序 `stack-use-after-scope` 问题）。
- 桌面动态库装卸重载在 Windows x64 使用真实 PE `.dll`（`LoadLibraryA`/`GetProcAddress`/`FreeLibrary`）实测；WASM 端不具备原生 OS 动态库语义，采用同源 C99 静态扩展入口保持跨端行为一致性。
