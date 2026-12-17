# D5 C ABI 跨小版本二进制兼容与 `nova_extension.c` 修复实验记录

参照 `docs/templates/EVIDENCE.md`、`docs/architecture/API.md`、`docs/scripting.md` §4 与 `docs/adr/0012-stl-boundary.md`。

## 1. 身份

| 字段 | 值 |
| --- | --- |
| 日期 | 2026-12-15 |
| 运行号 | `abi-compat-20261215-final` |
| 执行者 | `abi-compat`（D5 C ABI 跨小版本二进制兼容与修复专项） |
| 复核人 | 待 `@verifier` 独立复核 |
| 关联项 | D5 / `FR-002-03` / `TEST-002-03` / `ABI-01..04` / `ABI-COMPAT-01..05` |
| 写入范围 | 修复 `engine/extension/nova_extension.c`（L153-161）+ 新建 `tests/abi_compat/`（12 文件） |
| 前次记录 | `engine/reflection/evidence.md`（Wave 1 v1.0 单版 `ABI-01..04` 基线） |

## 2. 预登记

- **修复目标**：消除 `engine/extension/nova_extension.c:153` 原有整结构体赋值 `slot->table = *table;`，改为安全清零 + 按 `min(table->struct_size, sizeof(slot->table))` 字节前缀拷贝并回写 `slot->table.struct_size = (uint32_t)copy_size`，防止未来 v1.1/v1.2 宿主接收 v1.0 短表时越界读取，同时防止超长 `struct_size` 写入溢出 `slot->table`。
- **兼容性断言**：
  1. `ABI-COMPAT-01`：C99 编译期静态断言 + C++20 `static_assert` 冻结 v1.0 / v1.1 / v1.2 所有前缀字段 `offsetof` 与字节大小（x64 与 wasm32 均严格匹配）。
  2. `ABI-COMPAT-02`：v1.1 / v1.2 宿主加载未改动的 v1.0 纯 C99 插件（`engine/extension/mock_c99_lang.c` 及精确堆长 `malloc(sizeof(NovaLanguageTableV1))` 的 `plugin_v10_heap.c`），以及 v1.2 宿主加载精确堆长 v1.1 插件；验证短 `struct_size` 安全拷贝、尾字节全归零（槽位预毒化 `0xA5` 后逐字节核对）、Emscripten ASan/UBSan 0 越界读取、全生命周期（create/call/get/set/snapshot/restore/destroy/unregister）0 泄漏。
  3. `ABI-COMPAT-03`：v1.1 / v1.2 插件运行在真实 `engine/extension/nova_extension.c` v1.0 宿主（含降级 `abi_minor=0` 且传超长表以实测 `nova_extension.c` 上界截断）及 v1.2 插件运行在 v1.1 / v1.2 宿主上，经 `get_proc_address` 探测可选新能力（`nova_telemetry_mark_v1_1`、`nova_async_fence_v1_2`）并优雅降级或启用新钩子。
  4. `ABI-COMPAT-04`：真实 `nova_extension.c` 宿主上使用精确堆长 `malloc(NOVA_EXT_INIT_INFO_REQUIRED_SIZE)` 短 `InitInfo` 加载两个 v1.0 插件，验证 ASan/UBSan 0 越界与 0 泄漏。
  5. `ABI-COMPAT-05`：负例拒载矩阵，覆盖主版本不匹配（`abi_major = 0 / 2`）、精确堆长截断前缀（`4 B` 与 `required - 4 B`，ASan 验证 0 越界）、超前次版本且未声明降级（`STRICT_ENTRY` 与 `STRICT_TABLE_MINOR` 在 v1.0/v1.1 宿主拒载 `ABI_MISMATCH` 且保留既有语言）、吊销 token 后全部 v1.0/v1.1/v1.2 宿主入口与 proc 返回 `INVALID_TOKEN`。
- **检错器活体前提**：在运行主套件前，必须用独立 C99 探针 `asan_oob_probe_c99.c` 证明 Emscripten ASan 能实际捕获修复前 `*(const NovaLanguageTableV1_2*)v10_heap_table` 堆越界读（`AddressSanitizer: heap-buffer-overflow`）、放行修复后有界拷贝，且 Emscripten UBSan 能实际捕获有符号整数溢出。

## 3. 构建与变更摘要

### 3.1 仓库文件变更

- 修改：`engine/extension/nova_extension.c`（SHA-256 `5ec28f4d99135d331e65c6a3726046bf20a24c258f64f654e2b190320f35f0f0`）
  - L153-161 将 `slot->table = *table;` 替换为：
    ```c
    {
        size_t copy_size = (size_t)table->struct_size;
        if (copy_size > sizeof(slot->table)) {
            copy_size = sizeof(slot->table);
        }
        memset(&slot->table, 0, sizeof(slot->table));
        memcpy(&slot->table, table, copy_size);
        slot->table.struct_size = (uint32_t)copy_size;
    }
    ```
- 新增 `tests/abi_compat/`（12 文件，自有 C++ 严格零 STL，纯 C 单元严格 `-std=c99 -Wall -Wextra -Werror -pedantic`）：
  - `abi_v1_versions.h`、`layout_freeze_c99.c`、`plugin_v10_heap.c`（仅 `-I engine/extension` 编译）、`plugin_v11_c99.c`、`plugin_v12_c99.c`、`host_v1x_c99.h`、`host_v1x_c99.c`、`asan_oob_probe_c99.c`、`test_abi_compat_main.cpp`、`CMakeLists.txt`、`verify.py`、`evidence.md`。

### 3.2 实际执行命令

```powershell
# 1. 既有 reflection + extension 零回归复跑（输出至隔离临时目录）
python -B engine/reflection/verify.py --output C:/AA/.temp/NovaEngine/abi_compat/reflection_regression

# 2. D5 跨小版本二进制兼容双端 + Emscripten ASan/UBSan 全量验证
python -B tests/abi_compat/verify.py
```

## 4. 环境

- 宿主 OS：Windows x64
- 原生工具链：`gcc.EXE (GCC) 15.1.0` / `g++.EXE (GCC) 15.1.0`（w64devkit MinGW x64）
- WASM 工具链：`emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` + `Node v26.8.1`
- 构建工具：`cmake 3.27.0-rc4`、`ninja 1.13.1`、`Python 3.11.0`
- 临时产物与日志目录：`C:/AA/.temp/NovaEngine/abi_compat/`（机器可读摘要 `verification_summary.json`，日志位于 `logs/`；回归日志位于 `reflection_regression/logs/`）

## 5. 实测证据

### 5.1 既有测试零回归（`engine/reflection/verify.py`）

| 套件 | Native MinGW x64 | Emscripten wasm32 / Node | 结果 |
| --- | --- | --- | --- |
| `nova_reflection_tests` | 12 cases / 528 checks / 0 failures | 12 cases / 528 checks / 0 failures | 通过（逐行一致） |
| `nova_extension_tests` | 4 cases / 201 checks / 0 failures | 4 cases / 201 checks / 0 failures | 通过（除位宽布局行外一致） |
| 严格 C99 独立编译（`gcc` + `emcc`） | 3/3 exit 0 | 3/3 exit 0 | 通过 |
| `tools/binding_generator` 单测 | 9/9 OK | 同左 | 通过 |

### 5.2 Emscripten ASan / UBSan 活体自检（`asan_oob_probe_c99.c`）

| 探针 | 编译开关 | 退出码 | 实测诊断 | 判定 |
| --- | --- | ---: | --- | --- |
| 修复前整结构体越界读（`NOVA_PROBE_OLD_BUG`） | `-std=c99 -O1 -g -fsanitize=address -fno-sanitize-recover=all` | 1 | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x13801740 ...` | **LIVE（成功捕获）** |
| 修复后有界前缀拷贝（`NOVA_PROBE_FIXED_COPY`） | 同上 | 0 | `FIXED_COPY_PASS struct_size=64`（尾字节全 0） | **PASS** |
| 有符号溢出对照（`NOVA_PROBE_UBSAN`） | `-std=c99 -O1 -g -fsanitize=undefined -fno-sanitize-recover=all` | 1 | `asan_oob_probe_c99.c:25:19: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` | **LIVE（成功捕获）** |

### 5.3 严格 C99 独立编译（`-std=c99 -O2 -Wall -Wextra -Werror -pedantic`）

- 仅含 `-I engine/extension`（v1.0 纯头隔离）：`nova_extension.c`、`mock_c99_lang.c`、`plugin_v10_heap.c` — `gcc` 3/3 exit 0，`emcc` 3/3 exit 0。
- 含 `-I tests/abi_compat -I engine/extension`：`layout_freeze_c99.c`、`host_v1x_c99.c`、`plugin_v11_c99.c`、`plugin_v12_c99.c` — `gcc` 4/4 exit 0，`emcc` 4/4 exit 0。

### 5.4 `nova_abi_compat_tests` 四目标实测矩阵

| 目标配置 | 退出码 | 用例/断言 | 失败 | 实测冻结布局行 |
| --- | ---: | --- | ---: | --- |
| `native_x64`（MinGW GCC 15.1.0 Release） | 0 | 5 cases / 303 checks | 0 | `ptr=8 init_req=32 init_v10=40 init_v11=48 init_v12=64 table_req=112 table_v10=112 table_v11=128 table_v12=144` |
| `wasm32_release`（Emscripten 3.1.41 + Node） | 0 | 5 cases / 303 checks | 0 | `ptr=4 init_req=20 init_v10=28 init_v11=36 init_v12=56 table_req=64 table_v10=64 table_v11=76 table_v12=96` |
| `wasm32_asan`（`-fsanitize=address -fno-sanitize-recover=all`） | 0 | 5 cases / 303 checks | 0 | 同 `wasm32_release`（0 OOB、0 泄漏） |
| `wasm32_ubsan`（`-fsanitize=undefined -fno-sanitize-recover=all`） | 0 | 5 cases / 303 checks | 0 | 同 `wasm32_release`（0 UB） |

逐用例断言分布（4 目标完全一致）：
- `ABI-COMPAT-01`（前缀 `offsetof` 与字节大小冻结）：13 checks PASS
- `ABI-COMPAT-02`（v1.1/v1.2 宿主加载未改动 v1.0 插件 + v1.1 插件，0 OOB / 尾归零 / 0 泄漏）：91 checks PASS
- `ABI-COMPAT-03`（v1.1/v1.2 插件在真实 v1.0 宿主与 v1.1/v1.2 宿主经 `get_proc_address` 探测并降级/启用）：119 checks PASS
- `ABI-COMPAT-04`（真实 `nova_extension.c` 宿主精确堆长短 `InitInfo` 前缀）：32 checks PASS
- `ABI-COMPAT-05`（负例拒载矩阵：主版本不匹配、截断前缀、超前次版本未降级、吊销 token）：48 checks PASS

> **UBSan 实测检出与修复记录**：首轮运行 `wasm32_ubsan` 时，UBSan 在 `test_abi_compat_main.cpp` 中精准捕获了通过 `NovaExtensionInitInfo*` / `NovaLanguageTableV1*` 指针直接写小于结构体全长的堆缓冲 `struct_size` 字段导致的 `object-size` UB（`runtime error: member access within address ... with insufficient space for an object of type 'NovaExtensionInitInfo'`）。随后已改为通过 `memcpy` 写入 4 字节 `struct_size` 前缀，重跑 `wasm32_ubsan` 5 cases / 303 checks 全部 0 错通过。

### 5.5 仓库文档、STL 边界与单测门禁

- `python -B scripts/check_docs.py`：exit 0 — `OK 142 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units`（零 ADR-0012 STL 违规）。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：exit 0（`Ran 43 tests ... OK`）。

## 6. 判定与边界

- **判定**：**通过**（`RESULT PASS`）。
- **明确边界（不外推）**：
  - ASan 与 UBSan 实测运行于 Emscripten wasm32（Node）目标；本机 MinGW x64 缺少 `-lasan`/`-lubsan` 运行库，未在原生 x64 启用 sanitizer（不将 wasm32 sanitizer 结果外推为原生 x64 sanitizer）。
  - 本套件验证静态链接 C99 独立编译单元及跨小版本二进制布局/协商协议，不覆盖操作系统动态库加载（`LoadLibrary`/`dlopen`）路径。

## 7. 复核

独立复核命令（使用独立 `--output` 目录避免覆盖现有日志）：

```powershell
python -B engine/reflection/verify.py --output C:/AA/.temp/NovaEngine/abi_compat_review/reflection
python -B tests/abi_compat/verify.py --output C:/AA/.temp/NovaEngine/abi_compat_review/compat
```
