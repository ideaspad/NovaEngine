# Foundation Strings & UTF-8 加固与性质回归验证证据（`tests/harden_strings/`）

2026-12-15 · 对应 [Foundation 文本模块](../../engine/foundation/evidence.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。父仓库基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。仅在 `tests/harden_strings/` 新增 5 个文件，零改动 `engine/foundation/` 及任何目录外源码；全部构建产物、日志与汇总位于仓外 `C:/AA/.temp/NovaEngine/unit-harden-3/`。

## 1. 复现命令与工具链环境

在 `c:/AA/tools/GameEngine` 下执行（支持 `--output` 隔离目录与 `NOVA_TOOLCHAIN_ROOT` 自动探测）：

```powershell
python -B tests/harden_strings/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-3
```

| 工具 | 实测版本 |
| --- | --- |
| MinGW C++ | `g++.EXE (GCC) 15.1.0` |
| Emscripten C++ | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.1` |
| Node / Python | `Node v26.8.1` / `Python 3.11.0` |

## 2. Sanitizer 探测器自检（UBSan / ASan）

`verify.py` 先编译并运行 [sanitizer_probe.cpp](sanitizer_probe.cpp)（含确定性缺陷样本与 `-DNOVA_CHECK_CLEAN` 对照），实测如下：

| 目标工具链 | 检测器 | 状态 | 缺陷退出码 | 对照退出码 | 实测诊断 / 链接器原文 |
| --- | --- | --- | ---: | ---: | --- |
| MinGW x64 (`g++ 15.1.0`) | UBSan (`-fsanitize=undefined`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lubsan: No such file or directory` |
| MinGW x64 (`g++ 15.1.0`) | ASan (`-fsanitize=address`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lasan: No such file or directory` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | UBSan (`-fsanitize=undefined`) | **LIVE** | `1` | `0` | `sanitizer_probe.cpp:12:37: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | ASan (`-fsanitize=address`) | **LIVE** | `1` | `0` | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x138007c0 ...` |

## 3. 四目标实跑与跨端指纹一致性

确定性种子 `0x2026121553545203`、`--steps 2000`，四套目标均对 `nova_foundation` 与 [harden_strings_runner.cpp](harden_strings_runner.cpp) 施加一致编译/检测器选项：

| 构建配置 | 总检查数 | 失败数 | 泄漏数 | Foundation 分配 / 释放 | 活跃字节 / 非法释放 / 跨域释放 | `overall_hash` | 耗时 |
| --- | ---: | ---: | ---: | ---: | --- | --- | ---: |
| `native` (MinGW x64 `-O2`) | 40,089 | **0** | **0** | `962 / 962` | `0 B / 0 / 0` | `2922e00f14fbbdd4` | 1.16 s |
| `wasm` (Emscripten wasm32 `-O2`) | 40,089 | **0** | **0** | `962 / 962` | `0 B / 0 / 0` | `2922e00f14fbbdd4` | 2.47 s |
| `wasm_undefined` (wasm32 UBSan) | 40,089 | **0** | **0** | `962 / 962` | `0 B / 0 / 0` | `2922e00f14fbbdd4` | 2.38 s |
| `wasm_address` (wasm32 ASan) | 40,089 | **0** | **0** | `962 / 962` | `0 B / 0 / 0` | `2922e00f14fbbdd4` | 4.45 s |

各分项套件输出与 FNV-1a64 指纹在四目标间**逐位一致**：

| 套件 | 检查数 | 跨端一致指纹 | 核心覆盖内容 |
| --- | ---: | --- | --- |
| `SUITE_UTF8_EXHAUSTIVE` | 553 | `202f05ff4d88e214` | 全量 256 字节分类；全量 1,114,112 码位（`U+0000..U+10FFFF`）编解码往返、2,048 代理项不改输出哨兵、多字节全严格前缀截断；`> U+10FFFF` 边界；全量 256 单字节与 65,536 双字节对照独立 RFC 3629 预言机；3/4 字节关键边界矩阵、错误优先级（截断/续字节/过长代理项/超范围）、BOM 与非字符标量。 |
| `SUITE_UTF8_OFFSETS` | 20,683 | `ab1b2d8f0beca233` | `nullptr`/空长/越界 `offset`（含 `SIZE_MAX`）；7 类合法前缀（含嵌入 NUL、1/2/3/4 字节组合）× 15 类畸形尾缀（紧接无 NUL 精准堆缓冲供 ASan 捕 1 字节越界读），校验首个错误精确 `errorOffset`/`codePointCount`；2,000 次 PCG32 混合/突变/截断流对照独立预言机与重编码恒等式。 |
| `SUITE_STRING_VIEW` | 293 | `96f82901bf1f307b` | 空视图与 `nullptr`（含 `(nullptr, SIZE_MAX)`）等价类；1..12 字节无 NUL 精准堆切片供 ASan 验证零越界读；`TrySubstr`/`Substr`/`First`/`Last` 溢出护栏（`SIZE_MAX` 组合失败且不改输出哨兵）；嵌入 NUL 在 C-string 构造与 `FromBytes`/`Equals`/`StartsWith`/`EndsWith` 的区分；跨多字节 UTF-8 边界切片诊断。 |
| `SUITE_STRING_OWNING` | 155 | `2329feae98ed8f44` | 默认无效分配器边界；6 类嵌入 NUL 载荷矩阵与 `TryAssignCString`/`TryAppendCString` 零分配拒载及状态守恒、既有嵌入 NUL 上追加干净尾串后 `TryCStr()==nullptr`、`Clear`/`TryAssign("")`/`TryAssignCString`/`Release` 恢复；`SIZE_MAX` 长度溢出护栏；初始/扩容/复制 OOM 原子回滚与 `FailAll` 容内复用；`StorageGeneration` 单调性、别名自移动、跨 `HeapAllocator` 移动赋值零跨域释放。 |
| `SUITE_STRING_INTERN` | 3,091 | `86b856df6eabb00f` | 默认无效 `StringName`/`StringInternTable` 边界；`StringView()` 与 `""` 归一化为有效驻留项；8 组空串与嵌入 NUL 键在默认 FNV-1a64 与全碰撞哈希下严格区分且 `FailAll` 查重零分配；全碰撞哈希与低位分裂哈希 160 项跨多次 `GrowBuckets`/`GrowEntries` 扩容稳定；`TryIntern` 内部 3 个独立分配点（桶表/条目表/字节缓冲）逐点 OOM 注入与既有项守恒；同地址 placement-new 重建表 ABA 防护（`Table()` 与 `Index()` 相同但 `TableInstanceId()` 不同故 `!=`）；`Clear`/`Release` 幂等与复用。 |
| `SUITE_PROPERTY_FUZZ` | 15,312 | `067ef4952de9a723` | 2,000 步 PCG32 确定性影子模型性质模糊测试：混合合法 UTF-8、嵌入 NUL 与原始畸形字节驱动 `String`/`StringView`/`StringInternTable` 全套操作及周期单次 OOM 注入，每步比对字节、长度、尾零、嵌入 NUL、`TryCStr`、独立 UTF-8 预言机与驻留查找一致性，结束时活跃分配归零。 |

## 4. 零 STL、独立头编译与依赖隔离核验

- **ADR-0012 零 STL 门禁**：`verify.py` 静态扫描 [harden_strings_runner.cpp](harden_strings_runner.cpp) 与 [sanitizer_probe.cpp](sanitizer_probe.cpp) 报告 0 违规；`compile_commands.json` 确认自有编译单元均带 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`（Release `-O2`，Sanitizer `-O1`）。
- **公共头独立编译**：按 `CPP_STYLE.md §2.2 / §7` 在 `g++ 15.1.0`（x64）与 `em++ 3.1.41`（wasm32）双端独立编译 `text/utf8.hpp`、`text/string_view.hpp`、`text/string.hpp`、`text/string_name.hpp` 共 8 次全部通过（0 告警）。
- **符号与导入隔离**：`nm -C` 确认 `libnova_foundation.a` 与 `harden_strings_runner.cpp.obj` 零 STL 容器/字符串符号；四套 `.map` 链接图无窗口/GPU/UI/音频/物理/脚本库；Native Release 仅导入 `kernel32.dll` 与 `msvcrt.dll`；WASM Release 仅导入基础内存/栈/WASI fd 原语。
- **仓内脚本回归**：`python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` 均全量通过。

## 5. 边界、缺口与加固发现

- **Native MinGW ASan/UBSan 缺口**：本机 `w64devkit` (`g++ 15.1.0`) 未随附 `libasan`/`libubsan`，已诚实标注 `UNAVAILABLE`；同一份 `nova_foundation` 与测试源码已通过 Emscripten 3.1.41 + Node 的实活 UBSan 与 ASan 全量实跑（含无 NUL 精准堆缓冲越界读探测），均 0 诊断、0 泄漏。
- **`String` 别名写前置条件观测（未改动受保护源码）**：代码审查发现 [string.hpp](../../engine/foundation/text/string.hpp#L64-L85) 中 `String::TryAssign` / `TryAppend` / `TryCopyFrom` 在 `EnsureCapacity` 释放旧缓冲后直接 `memcpy(m_data, view.Data(), ...)`，若调用方传入指向 `*this` 自身内部缓冲的 `StringView`（例如 `s.TryAppend(s.View())` 或 `s.TryAssign(s.View().Substr(1, 2))` 或 `s.TryCopyFrom(s)`），扩容时会产生释放后读取、非扩容时会产生重叠 `memcpy`。当前任务严禁修改 `engine/foundation/`，故将该项记录为现行调用前置条件（调用方须先拷出非别名缓冲），供后续非冻结周期加固 `String` 别名安全。
