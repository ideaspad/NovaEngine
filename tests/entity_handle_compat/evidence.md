# 实验记录：RFC-0005 EntityHandle / EntityRef 统一布局与兼容桥原型

关联提案：[RFC-0005](../../docs/rfc/0005-entity-handle-unification.md) · 验证驱动：[verify.py](verify.py)

## 2026-12-15 过渡修复复测

下方 §1–4 保留修复前的原型数据。新代码用 [独立适配头](../../engine/bridges/scene_reflection.hpp) 连接 Scene 与反射传输类型。原冲突输入改为正向检查，两种头文件顺序都必须通过。驱动另生成旧双字段声明与现有场景头的负对照，要求两个类型都被编译器判为重定义。

Windows x64 工作树，MinGW GCC 15.1.0、Emscripten 3.1.41-git、Node v26.8.1。本轮由 scene 执行，待独立复核。原生反射测试 12 组 540 项，加固反射默认种子 9752 项均通过。E02 和 ASan 消费者仅做原生语法检查。实际桥接用例 [test_live_bridge.cpp](test_live_bridge.cpp) 双端各通过 17 项，含首槽、相邻槽、Variant 可调用对象、索引与代次溢出、标签丢失、世界代次错配和销毁复用。转换仅适用于同一会话内明确使用一基索引的调用方。尚未迁移旧数据或批准统一布局。

复跑兼容套件的命令如下。原生反射与加固日志分别保存在同一输出父目录的 `reflection.log` 和 `harden.log`。

```powershell
$env:NOVA_TOOLCHAIN_ROOT = "C:/AA/.temp/NovaEngine/TASK-008-03/toolchain"
python -B tests/entity_handle_compat/verify.py --output C:/AA/.temp/NovaEngine/fix1215/scene/compat
```

## 1. 身份与预登记

| 项目 | 记录 |
| :--- | :--- |
| 日期与运行号 | `2026-12-15` / `run-final`（输出目录 `C:/AA/.temp/NovaEngine/entity_handle_compat/run-final`） |
| 执行者 / 复核人 | `rfc-entity-handle` / 待 `verifier-3` 独立复核 |
| 关联依据 | [RFC-0005](../../docs/rfc/0005-entity-handle-unification.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[scene.md](../../docs/scene.md) §2.1 & §3.1、[scripting.md](../../docs/scripting.md) §2.1 & §4 |
| 写入范围 | 仅新增 `docs/rfc/0005-entity-handle-unification.md`、更新 `docs/rfc/README.md` 索引行、以及新建隔离目录 `tests/entity_handle_compat/`；**零改动** `engine/scene/world/entity.hpp`、`engine/reflection/value/value_types.hpp` |
| 预登记断言 | 1) ADR-0012 零 STL 扫描 0 违规；2) `unified_entity_handle.hpp` 双端独立语法自包含通过；3) 3 套测试（`compat_core`、`scene_interop`、`reflection_interop`）在 Native x64 与 wasm32 编译实跑均 `failures=0` 且归一化 stdout 逐字节一致；4) 32B `Variant` / 24B `Payload` union 静态布局与 `HeapAllocator` 零泄漏（`activeCount=0, activeBytes=0, invalidFree=0`）；5) Native PE 仅导入 `kernel32.dll`/`msvcrt.dll`、`nm -C` 零 STL 容器符号、WASM 仅导入 `env`/`wasi_snapshot_preview1`；6) 现行 `scripting.hpp` + `reload_types.hpp` ODR 重定义负例稳定复现 |

## 2. 构建、工具链与环境

| 项 | 实测值 |
| :--- | :--- |
| 宿主环境 | Windows x64，Python 3.11+ |
| Native x64 编译器 | `g++.EXE (GCC) 15.1.0`（MinGW w64devkit） |
| wasm32 编译器与运行宿主 | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` + `Node v26.8.1` |
| 编译选项 | `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`（wasm32 另加 `-sENVIRONMENT=node -sALLOW_MEMORY_GROWTH=1`） |
| 源码快照 SHA-256 | `unified_entity_handle.hpp`: `99e902f26258262d4d21c5b999c842cc2b6fb604d3e5edf355bd457b21df40eb`<br>`test_entity_handle_compat.cpp`: `68449a6917837af58ddb3f95bf2369540db8c2daad388da9d970c8125c651a42`<br>`test_scene_header_interop.cpp`: `c2eb630802ef3326775b0d43c43413155933b816d2ad0a0e034425250fe419a4`<br>`test_reflection_header_interop.cpp`: `64263b55d81dede1baa6f282981914c7b9e3352c76590324e70c878bd48ec58a`<br>`verify.py`: `136dc1ed9c1512d32282eb71051168cde0ffdaf5b7f3f9a9ea887147ff12f9df` |

## 3. 实测命令与逐项结果

### 3.1 原型双端验证命令

```powershell
python -B tests/entity_handle_compat/verify.py --output C:/AA/.temp/NovaEngine/entity_handle_compat/run-final
```

- 退出码：`0`
- 总结：`RESULT: PASS (32/32 checks, summary=C:\AA\.temp\NovaEngine\entity_handle_compat\run-final\summary.json)`

| 验证项 | Native x64（GCC 15.1.0） | wasm32（Emscripten 3.1.41 + Node v26.8.1） | 判定 |
| :--- | :--- | :--- | :--- |
| ADR-0012 零 STL 源码扫描 | `violations=0` | 同源 | **通过** |
| `unified_entity_handle.hpp` 独立编译 | `-fsyntax-only` clean | `-fsyntax-only` clean | **通过** |
| `compat_core`（布局/哨兵/双桥/32B `CompatVariant` 零泄漏） | `SUMMARY checks=1368 failures=0 foundation=nova-foundation-0.1`（`allocs=258`, `active=0`） | `SUMMARY checks=1368 failures=0 foundation=nova-foundation-0.1`（`allocs=258`, `active=0`） | **通过（双端逐字节一致）** |
| `scene_interop`（对接 `engine/scene/world/entity.hpp` & `EntityRegistry`） | `SCENE_INTEROP checks=22 failures=0` | `SCENE_INTEROP checks=22 failures=0` | **通过（双端逐字节一致）** |
| `reflection_interop`（对接未改动 `engine/reflection/value/variant.hpp`） | `REFLECTION_INTEROP checks=17 failures=0`（0 泄漏） | `REFLECTION_INTEROP checks=17 failures=0`（0 泄漏） | **通过（双端逐字节一致）** |
| Native PE 导入表纯度（3 产物） | 全部仅 `['kernel32.dll', 'msvcrt.dll']` | — | **通过** |
| Native STL 容器符号扫描（`nm -C`） | 3 产物全部 `hits=0` | — | **通过** |
| WASM 导入模块纯度（3 产物） | — | 仅 `['env', 'wasi_snapshot_preview1']`（count=`3 / 2 / 3`） | **通过** |
| 现行 ODR 碰撞负例复现 | `scripting.hpp` + `reload_types.hpp` 稳定报 `redefinition of 'struct nova::EntityHandle'` 与 `'struct nova::EntityRef'` | — | **通过** |

### 3.2 关键边界与反例覆盖明细

1. **哨兵三态区分**：`Null()`（`raw == 0`：`IsNull=true, IsValid=false, IsMalformed=false`）、有效 0 号槽位 `Pack(0, 1, 1)`（`raw = 0x0100000100000000`：`IsNull=false, IsValid=true, IsMalformed=false`）与 6 组畸形非零位模式（缺代次、缺标签、双零高位）均在编译期 `static_assert` 与运行期双端通过区分。
2. **无损转换与显式拒收**：
   - Unified <-> Legacy Scene 64-bit 与 Unified <-> `PackedHandleView` 在 `7 indices × 6 generations × 5 typeTags = 210` 组边界组合（含 `index = 0`、`UINT32_MAX`、`gen = 0x00FFFFFFu`、`tag = 255`）及空哨兵上 100% 逐位无损往返；
   - `scene_interop` 驱动真实 `nova::EntityRegistry` 完成 0 号槽位分配、销毁、代次递增复用及 `kMaxGeneration` 槽位退休防 ABA；
   - `reflection_interop` 驱动真实 `nova::Variant` 完成 `EntityHandle` / `CallableRef` / COW `String` 切换与零泄漏校验，同时复现旧 Reflection 拒收 `index == 0`、`FromLegacyReflection` 拒收 `{0, 3}`/`{7, 0}` 半零哨兵及 `generation > 0x00FFFFFFu` 溢出、`ToLegacyReflection` 拒收 0 号槽位静默降级。
3. **24B `Variant` union 契合与零泄漏**：`CompatVariant::Payload` 精确 `24B align 8` 且满足 `is_trivially_copyable_v` 与 `is_trivially_destructible_v`，`CompatVariant` 精确 `32B align 8`；128 轮混合切换 + 拷贝/移动/自赋值压测后 `HeapAllocator` 实测 `TotalAllocationCount == TotalDeallocationCount == 258`、`ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0`。

### 3.3 文档与脚本门禁

```powershell
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

- `python scripts/check_docs.py`：退出码 `0`（`OK 143 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units`）
- `python -B -m unittest discover -s scripts -p "test_*.py"`：退出码 `0`（`Ran 43 tests ... OK`）

## 4. 边界、缺口与复核命令

- **已知环境缺口（诚实标注 Blocked）**：本机 Windows x64 工具链无原生 `libasan`/`libubsan`（MinGW 无 sanitizer 库、VS2022 仅安装 x86 ASan 且无 Windows LLVM Clang），原生 x64 ASan/UBSan 保持 **Blocked**；本轮以 Foundation `HeapAllocator` 确定性逐块记账 + wasm32 对照执行证明零泄漏与零越界释放，后续在具备 Linux GCC 或 Windows LLVM/VS2022 x64 ASan 的环境补跑原生 sanitizer。
- **独立复核命令**：

```powershell
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B tests/entity_handle_compat/verify.py --output C:/AA/.temp/NovaEngine/entity_handle_compat/verifier-3
```
