# TEST-001-09 基础库迁移与私有接入实验

2026-12-14，Codex 本机执行，[任务表](../../specs/001-m0/tasks.md)记录状态。独立复核待完成。对应 [FR-001-09](../../specs/001-m0/spec.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md) 和 [ADR-0013](../../docs/adr/0013-godot-foundation.md)。

## 设计和输入

- [Godot 4.5.1-stable](https://github.com/godotengine/godot/releases/tag/4.5.1-stable) 以提交 `f62fdbde15035c5576dad93e586201f4d41ef0cb` 取样。对照 [typedefs.h](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/typedefs.h#L173-L185) 的二次幂取整与 [ring_buffer.h](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/ring_buffer.h) 的掩码回绕。迁入样例见 [bounded_queue.h](bounded_queue.h) 和 [MIT 许可](LICENSE-Godot.txt)。刻意改变了溢出、容量和部分写入语义，差异见 [Foundation](../../docs/foundation.md)。
- 私有[适配文件](bridge.cpp)使用[已锁定版本](../common/baseline.lock.json)的 [RmlUi Span](https://github.com/mikke89/RmlUi/blob/58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad/Include/RmlUi/Core/Span.h)，定义 `NDEBUG`、`RMLUI_STATIC_LIB`。只在该编译单元添加供应商头路径。[桥接声明](bridge.h)与[消费者](check.cpp)均可脱离该路径编译。
- [输入清单](sources.json)锁定两个来源的提交及源文件 SHA-256。Godot 取样为 25 份头与一份许可，RmlUi 取样为 8 份头。只读取原始文件，换行转换会改变摘要。Godot 头仅做文本扫描与摘要核验。程序编译的是迁移样例和 RmlUi 私有头。

## 本机复现

Windows x64、MinGW GCC 15.1.0、Emscripten 3.1.41、Node 26.8.1、Python 3.11+。使用项目普通 C++20 头文件搜索，关闭 C++ 异常和 RTTI。项目根目录执行，输出目录必须是新路径。原始输入与运行记录在本机 `C:/AA/.temp/NovaEngine/TASK-001-09/20261214-foundation-3434863e3`。其他机器可按清单准备两个对应提交的源文件，Godot 参数指向源码根，RmlUi 参数指向含 RmlUi 子目录的 Include。

```powershell
$inputs = 'C:/AA/.temp/NovaEngine/TASK-001-09/20261214-foundation-3434863e3'
$out = Join-Path $env:TEMP ([guid]::NewGuid().ToString())
python -B probes/foundation/verify.py --output "$out/full" --godot "$inputs/upstream" --rml-include "$inputs/rml/Include"
python -B probes/foundation/verify.py --output "$out/offline"
```

[驱动](verify.py)依据独立的顺序整数流计算期望摘要。第一条命令执行上游比对、纯自有和私有桥接两档。第二条不需要外部输入，仅验证项目内样例，必须明确跳过上游比较和混合构建。均预期退出 0。记录包括每端 commands.log、编译依赖文件、链接图及程序。实测输出目录分别记为 `with-headers` 和 `offline`。

## 实测

| 检查 | 结果 |
| --- | --- |
| 上游样本 | 25 个 Godot 头、许可和 8 个 RmlUi 头摘要一致。Godot 取样头通过项目源文本检查。自有代码的禁用容器头反例被拒绝。临时副本中的 Span.h 追加一个换行后，驱动在编译前报告摘要不符 |
| 自有头与同步原语 | 两端独立编译通过。迁入队列使用类型特征，消费者使用交换与 release/acquire 原子读写。只验证单线程行为 |
| 容量与队列 | 0、1、5、2³¹ 和溢出边界的静态断言通过。容量 1、5、8 各运行 1024 轮，覆盖空读、满载、批写越界、回绕和失败重试 |
| 纯自有档 | Windows x64 与 Node wasm32 各输出 `2426784002`，与独立参考相同。去掉外部输入再次构建，两端结果相同 |
| 私有桥接档 | 两端输出同一摘要。空指针、空段、超长时返回 −1，输出不变。随后有效请求正确返回末项。两端的 bridge.d 包含 RmlUi，pure.d 与 mixed.d 不含 RmlUi |

这项实验没有链接完整 RmlUi、daScript 或 Godot，没有验证 UI 排版、真机、并发正确性和实际运行库成本。结果不能用于填报 P0-1、P0-2、P0-3、P0-4 或整包预算。

## 2026-12-15 独立复核记录（PASS）

由独立复核协作者（`Independent Reviewer M0 Bridge`，非原实现者 Codex）在只读检查仓库源码并在隔离目录 `C:/AA/.temp/NovaEngine/TASK-001-09/review-20261215/` 完成全量复测，结论：**PASS**。

- **双模式复测与逐字节比对**：`verify.py` 完整模式（传入原上游 Godot 25 份头与 RmlUi 8 份头）与离线模式均退出 0，两端纯自有与私有桥接均输出期望摘要 `2426784002`。全部 10 个产物（`native/{pure,mixed,bridge}.o`、`native/{pure,mixed}.exe`、`wasm/{pure,mixed,bridge}.o`、`wasm/{pure,mixed}.wasm`）与原批次 `with-headers`/`offline` 逐字节一致。
- **边界、格式与负例复核**：`bounded_queue.h` 与 `bridge.h` 脱离 RmlUi 包含路径在 `g++`/`em++` 独立编译 4/4 通过，`.d` 依赖文件零 `RmlUi/` 泄漏；`bridge.cpp` 私有桥接隔离所有 RmlUi 传递头；`LICENSE-Godot.txt` SHA-256 与上游一致；`clang-format` / `clang-tidy 18.1.8` 双目标 4/4 零告警；STL 注入（4 项）及篡改 Godot/RmlUi 头文件（2 项）全部在编译前被拒。
- **未覆盖范围**：仍限单线程与 RmlUi `Span.h` 头文件级借用边界，不替代 P0-1 至 P0-4 或整包预算判定。
