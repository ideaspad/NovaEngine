# Reflection ClassDB & Variant 加固与性质回归验证证据（`tests/harden_reflection/`）

> 2026-12-15 离线二维范围调整。反射场景夹具改用 SpriteParameters，保留全部通用值标签的覆盖。旧 schema 摘要不适用于新夹具。下文为调整前记录，当前改动尚未重新构建。

2026-12-15 · 对应 [反射实现证据](../../engine/reflection/evidence.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。父仓库基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。仅在 `tests/harden_reflection/` 新增 5 个文件（`CMakeLists.txt`、`sanitizer_probe.cpp`、`harden_reflection_runner.cpp`、`verify.py`、`evidence.md`），零改动 `engine/reflection/` 及任何既有目录；全部构建产物、日志与汇总位于仓外 `C:/AA/.temp/NovaEngine/unit-harden-7/`（支持 `--output` 隔离目录）。

## 1. 复现命令与工具链环境

在 `c:/AA/tools/GameEngine` 下执行：

```powershell
python -B tests/harden_reflection/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-7
```

| 工具 | 实测版本 |
| --- | --- |
| MinGW C++ | `g++.EXE (GCC) 15.1.0` (`F:\w64devkit\bin\g++.exe`) |
| Emscripten C++ | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` (`F:\emsdk`) |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.1` |
| Node / Python | `Node v26.8.1` / `Python 3.11.0` |

## 2. Sanitizer 探测器自检（ASan / UBSan）

`verify.py` 先编译运行 [sanitizer_probe.cpp](sanitizer_probe.cpp)（已知缺陷样本与 `-DNOVA_CHECK_CLEAN` 干净对照），实测如下：

| 目标工具链 | 检测器 | 状态 | 缺陷样本退出码 | 对照样本退出码 | 实测诊断 / 链接器原文 |
| --- | --- | --- | ---: | ---: | --- |
| MinGW x64 (`g++ 15.1.0`) | UBSan (`-fsanitize=undefined`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lubsan: No such file or directory` |
| MinGW x64 (`g++ 15.1.0`) | ASan (`-fsanitize=address`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lasan: No such file or directory` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | UBSan (`-fsanitize=undefined`) | **LIVE** | `1` | `0` | `sanitizer_probe.cpp:8:37: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | ASan (`-fsanitize=address`) | **LIVE** | `1` | `0` | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x138007b8 ...` |

## 3. 四目标实跑与双端逐位一致性

使用确定性种子 `0x2026121552454607`、`shuffles=64`，四套配置全量执行 `harden_reflection_runner`（对 `nova_foundation`、`nova_reflection` 与 `harden_reflection_runner` 均施加相同编译与 sanitizer 选项）：

| 构建配置 | 布局冻结 | 总检查数 | 失败数 | 分配 / 释放 | 活跃块 / 活跃字节 / 非法释放 / 跨域释放 | `overall_hash` | 耗时 |
| --- | --- | ---: | ---: | ---: | --- | --- | ---: |
| `native` (MinGW x64 `-O2`) | `size=32 align=8` | 9,752 | **0** | `12,712 / 12,712` | `0 / 0 B / 0 / 0` | `1e7de7e053113a3e` | 1.14 s |
| `wasm` (Emscripten wasm32 `-O2`) | `size=32 align=8` | 9,752 | **0** | `12,712 / 12,712` | `0 / 0 B / 0 / 0` | `1e7de7e053113a3e` | 0.94 s |
| `wasm_undefined` (wasm32 UBSan) | `size=32 align=8` | 9,752 | **0** | `12,712 / 12,712` | `0 / 0 B / 0 / 0` | `1e7de7e053113a3e` | 2.25 s |
| `wasm_address` (wasm32 ASan) | `size=32 align=8` | 9,752 | **0** | `12,712 / 12,712` | `0 / 0 B / 0 / 0` | `1e7de7e053113a3e` | 4.38 s |

分项检查数与 FNV-1a64 指纹（四目标逐位一致）：

| 套件 | 检查数 | 失败数 | 指纹（FNV-1a64） |
| --- | ---: | ---: | --- |
| `SUITE_VARIANT_TAGS` | 5,246 | 0 | `2778b273a54a84da` |
| `SUITE_NUMERIC_BOUNDS` | 3,755 | 0 | `10b652d925a6f525` |
| `SUITE_ENUM_AND_CALL` | 268 | 0 | `ee9c9b202ee3b6c9` |
| `SUITE_SHUFFLED_SCHEMA` (`shuffles=64`) | 483 | 0 | `d2c5355b9abe54be`（`schema_hash=f66ffecf08a9615a`） |

`--emit-canonical-schema` 跨端校验：Native x64 与 Emscripten wasm32 输出完全一致（`11,086` 字节，`4` enums、`6` types），SHA-256 为 `b2cf4854778c671cc219b368b32075e4187800e8823fb026a10aefcd2bd68691`，通过 Python `json.loads()` 严格 RFC 8259 解析、键序排序核验、转义字符串还原核验与运行时 ID / `byteOffset` 零泄露核验。

## 4. 加固覆盖矩阵

1. **`SUITE_VARIANT_TAGS`（Variant 标签、布局冻结与 COW/OOM 完整性，5,246 checks）**：
   - 编译期与运行期冻结 `sizeof(Variant)==32`、`alignof(Variant)==8`、`EntityHandle(8)`、`EntityRef(16)`、`AssetHandle(8)`、`Vec3(12)`、`Vec4/Quat/Color(16)`、`CallableRef(24)`。
   - **全 256 标签遍历（`uint8_t 0..255`）**：校验 `IsKnownVariantType`、`IsSupportedVariantType`、`VariantTypeName`、`VariantRawLayout`；保留标签 `Array(14)` / `Dictionary(15)` 返 `UnsupportedPlatform`，未知标签 `17..255` 返 `InvalidArgument` 且 `position==rawTag`；校验 `TryCopyFrom` 失败保原活 `String` 引用计数、拷贝构造降级 `Nil`、拷贝赋值释放旧 `String` 零泄漏、源/目标双向转换拒绝保哨兵、所有 `TryGet*` 返回 `false` 且不修改输出。
   - **合法标签畸形载荷**：空指针 `String` 返 `InvalidState` 且安全重置；无效 `StringName()` 返 `InvalidArgument`；逐字段缺失 `CallableRef`（全零/`worldKey==0`/`index==0`/`generation==0`/`methodId==0`）全部拒载。
   - **15 种支持类型跨标签 Getter 隔离矩阵**、空串/含嵌入 NUL 字节/4096B 8 路 COW 共享与分离/自赋值、以及 `TrySetString` 与 `StringName -> String` 的两阶段（控制块 + 缓冲）OOM 注入回滚与零泄漏。
2. **`SUITE_NUMERIC_BOUNDS`（无损数值边界与 15×17 全转换矩阵，3,755 checks）**：
   - **全 15×17 转换矩阵**：精确验证仅允许同类型、`Bool <-> Int64/Float64`、`Int64 <-> Float64` 与 `StringName -> String`，其余全部返回 `InvalidArgument` 且哨兵未改。
   - **`Int64 <-> Bool` 与 `Float64 <-> Bool`**：仅 `0`/`1`（及 `0.0`/`-0.0`/`1.0`）通过，极值、负数、`2`、`0.5`、`1±DBL_EPSILON`、次正规数、±Inf、±qNaN、sNaN 全部拒绝。
   - **IEEE-754 `Int64 <-> Float64` 数学预言机校验**：覆盖 `±2^53 ± 16`、全 2 的幂 `±(2^k ± 1)`（`k=0..62`）、`INT64_MIN`（`-2^63` 精确）、`INT64_MIN+1024`（精确）、`INT64_MIN+1023/1025`（有损拒绝）、`2^63-1024`（`9223372036854774784` 最大精确值）、`2^63-1023..INT64_MAX`（有损拒绝）、以及 512 组 PCG32 随机 64 位整数——全部对照纯位运算 53 位有效数字预言机 `IsExactInt64InDouble` 校验，成功项往返 `Int64 -> Float64 -> Int64` 零误差，在 UBSan 下验证 `±2^63` 与 NaN/Inf 零未定义浮点转整数行为。
3. **`SUITE_ENUM_AND_CALL`（Enum 未知值拒载与 ClassDB/Call 事务守卫，268 checks）**：
   - 极值/稀疏枚举注册（含 `INT64_MIN`、负数、`0`、稀疏正数、`INT64_MAX` 与不含 `0` 的双枚举），覆盖空名、空值名、重复极值与事务状态回滚。
   - 注册期校验同时覆盖 **Method 参数与 Signal 载荷字段**：拒绝将已注册 `TypeGUID` 误当 `enumTypeGuid`、拒绝未知 `enumTypeGuid`、拒绝非 `Int64` 枚举类型、拒绝越界默认枚举值（`INT64_MIN+1`、`INT64_MAX-1`、缺 `0` 枚举传 `0`），每次失败均验证 `TypeCount`/`Generation` 零变化。
   - 运行期 `InvokeVariantCall`/`CallVariant`/`CallVariantByName` 枚举拒载：覆盖间隔值、极值邻域、跨枚举混淆值（把 Enum A 合法值传给 Enum B 参数）、多参数精确 `error.position`（`0` vs `1`）、错误 `Variant` 类型与注入标签 `222`、以及 `ClassDB` 缺失枚举返 `InvalidState`——全部在进入被调函数前拦截（`callCount` 与 `outResult` 哨兵严格不变）。
   - 16 参数上限 `VariantCall`/`PtrCall` 一致性与 17 参数 `OutOfCapacity` 拒载；`ClassDB::RegisterType` 逐分配步 OOM 回滚扫描（零泄漏、零半提交）。
4. **`SUITE_SHUFFLED_SCHEMA`（乱序注册 Schema 哈希不变性与雪崩校验，483 checks）**：
   - 构造覆盖 4 组高/低 64 位 GUID 枚举、6 个类型、全部 14 种非 `Nil` 默认值类型、JSON 转义控制字符、方法重载、枚举参数与多信号的复合 Schema。
   - 连续执行 **64 轮 PCG32 Fisher-Yates 全维度乱序**（同时打乱枚举注册序、枚举值序、类型注册序、属性序、方法序、信号序、变化非持久化 `byteOffset` 并在每 4 轮插入临时类型 + `Reset()` 扰动代次与稠密 `TypeID`）：实测 `TypeID` 相对基线发生变化，而 64 轮 `ExportApiSchemaJson()` 字节序列与 `FNV-1a64`（`f66ffecf08a9615a`）100% 逐字节一致。
   - 7 项单字段语义微扰（枚举值、属性 `stableFieldId`、`PropertyFlags`、`hasSideEffects`、极值默认值、`schemaVersion`、删信号）均触发哈希严格变化；`ExportApiSchemaJson` 逐分配步 OOM 注入全部优雅返 `OutOfMemory` 且零泄漏；空/无分配器 `ClassDB` 边界已覆盖。

## 5. 零 STL、依赖隔离与仓内回归核验

- 源码静态扫描（`verify.py` 与 `python -B scripts/check_docs.py`）：`tests/harden_reflection/` 零 STL 违规；`scripts/check_docs.py` 退出 `0`（`OK 143 documents, 7 PRDs, 14 ADRs, 8 specs, 58 requirements, 58 scenarios, 58 tasks, 13 experiments, 446 execution units`）。
- 仓内脚本单测：`python -B -m unittest discover -s scripts -p "test_*.py"` 通过（`Ran 43 tests ... OK`，退出 `0`）。
- 编译选项与符号隔离：`compile_commands.json` 核验自有单元携带 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`（Release `-O2`，Sanitizer `-O1`）；`nm -C` 确认 `libnova_reflection.a` 与 `harden_reflection_runner.cpp.obj` 零 STL 容器/字符串符号；四套 `.map` 链接图无窗口/GPU/UI/脚本/存档依赖；Native Release 仅导入 `kernel32.dll` 与 `msvcrt.dll`；WASM Release 仅导入 Emscripten 基础内存/栈/WASI fd 原语。

## 6. 缺口说明

- **Native MinGW ASan/UBSan 不可用**：本机 `w64devkit`（`g++ 15.1.0`）未附带 `libasan`/`libubsan`，同一套源码与 `nova_foundation`/`nova_reflection` 已在 Emscripten 3.1.41 + Node 下完成实活 UBSan 与 ASan 全量 9,752 项实跑（0 错误、0 泄漏）。
