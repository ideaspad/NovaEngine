# CORE-11 任务证据记录：容器、文本与数学边界

依据[核心验收矩阵 CORE-11](../../docs/engineering/CORE_ACCEPTANCE.md#core-11)、[任务台账](../../specs/core-work.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)与[证据模板](../../docs/templates/EVIDENCE.md)记录。本记录覆盖 Foundation 序列容器（`engine/foundation/sequence/`）、文本与 UTF-8（`engine/foundation/text/`）及数学原语（`engine/foundation/math/`）的边界验证、实测缺陷修复与双工具链回归。

## 任务与预登记

| 项目 | 记录 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 01（Foundation）；主责 `CORE-11` / `C01-01`（`TASK-009-08`）；需求 `PRD-004`、`PRD-006`；前置无；前次记录见[基础库证据](../../engine/foundation/evidence.md)、[容器加固证据](../../tests/harden_containers/evidence.md)、[字符串加固证据](../../tests/harden_strings/evidence.md)、[数学加固证据](../../tests/harden_math/evidence.md) |
| 验收范围 | 交付物：`engine/foundation/sequence/array.hpp` 缺陷修复与本证据记录 `reports/core/CORE-11.md`；测试范围：只读运行 `tests/harden_containers/`、`tests/harden_strings/`、`tests/harden_math/`、`engine/foundation/tests/` 及仓外零 STL 边界探针 `%TEMP%\nova-core-11\probe_core11.cpp`。正式消费者：引擎全模块容器、文本、组件池与场景/渲染数学基础库（模块级 L2 验收；四端正式游戏消费与真机腿留待各自平台与集成任务）。构建档：MSVC x64 Release（`/std:c++20 /O2 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0`）、Emscripten wasm32 Release（`-O2`）、Emscripten wasm32 UBSan / ASan / LSan（`-O1 -g -fno-sanitize-recover=all`）。排除范围：不修改被 `high20-lead` 持有的 `tests/harden_containers/` 及其他只读目录，不涉及 Android/iOS 原生真机执行 |
| 预期 | 1) 自引用操作与扩容：`Array` / `SmallVector` 满载 `TryPushBack(arr[0])` 拒绝且零额外析构，显式 `Reserve` 扩容后再写成功；`String::TryAppend(s.View())` / 子切片自追加触发多次重分配零 UAF，OOM 保留原值与视图；`StringInternTable` 自引用视图跨越桶与条目扩容仍有效。<br>2) 仅可移动与可失败/非 `noexcept` 元素：`Array` / `SmallVector` / `FlatHashMap` 在第 `k` 项搬迁失败时精确回滚已搬迁元素、析构数与契约一致、原元素值与堆载荷指针完好、重试成功且退出零泄漏；`Queue` 批写与 `SnapshotPublisher` 发布第 `k` 项失败逆序销毁已构造项、旧值/旧快照不变、重试成功。<br>3) 非法 UTF-8 与视图有效期：过长编码（2/3/4 字节）、UTF-16 代理项（`U+D800..U+DFFF`）、截断序列、超 `U+10FFFF` 及非法续字节均按偏移拒绝；拒收嵌入 NUL / OOM / 溢出后既有 `StringView` 与 `StringName::View()` 仍有效，随后合法写入成功。<br>4) 退化矩阵与数值边界：`Transform2D` / `Mat3` 零缩放、奇异、近奇异（`|det| <= 1e-12`）、全槽 `NaN`/`±Inf`、行列式或余子式溢出均拒收且不改 `out`；`Mat4::TryOrtho2D` 零宽/零高/零深、`NaN`/`±Inf`、跨度溢出与次正规跨度拒收且 `Ortho2D` 回退 `Identity()`；`Vec2::TryNormalize` 零/极小/`NaN`/`±Inf`/非法 `epsilon` 拒收；拒收后对同一输出变量执行下一次合法运算成功 |
| 输入 | 既有确定性套件：`tests/harden_containers/`（含 `Pcg32` 种子 `0xA11A0001`）、`tests/harden_strings/`（`--seed 0x2026121553545203 --steps 2000`）、`tests/harden_math/`、`engine/foundation/tests/`；新增仓外零 STL 边界探针：`%TEMP%\nova-core-11\probe_core11.cpp`（SHA-256：`62D852B733693CD6FF66A3CCC7B4553FBD8850CC9CD953C1FA9C5C9AD18F6D8B`）；起始基线 `bc8b5af` |

## 缺陷复现与修复

### 缺陷 DEF-CORE11-01：`detail::RollbackRelocatedElement` 丢失非 `noexcept` 仅可移动元素的源状态

- **定位**：[engine/foundation/sequence/array.hpp](../../engine/foundation/sequence/array.hpp#L123-L154) 中的 `nova::detail::RollbackRelocatedElement(T* source, T* candidate)`（同时被 `Array::Reserve`、`SmallVector::Reserve` 与 `FlatHashMap::Rehash` 复用）。
- **根因**：`ArrayRelocator<T>::MoveConstruct` 对仅可移动类型 `T`（即使其移动构造或移动赋值未标注 `noexcept`）执行破坏性 `T(std::move(source))`。但在第 `k` 项搬迁失败触发逆序回滚时，`RollbackRelocatedElement` 原先仅在 `kMovedByRelocator && std::is_nothrow_move_assignable_v<T>` 或 `kMovedByRelocator && std::is_nothrow_move_constructible_v<T>` 时恢复 `source`，其余情况直接落入 `else` 分支销毁 `candidate` 而未还原 `source`。导致：
  1. `Array<MoveOnlyThrowingAssign>`、`SmallVector<MoveOnlyThrowingAssign, 4>`、`Array<MoveOnlyThrowingCtorOnly>`、`SmallVector<MoveOnlyThrowingCtorOnly, 4>` 在第 `k=2..4` 项搬迁失败回滚后，前 `k-1` 个源元素被留在已移走态（`value == -1`，堆载荷 `payload == nullptr` 被提前释放），后续重试与使用全部损坏。
  2. **即使使用默认主 `ArrayRelocator<K>`**，`FlatHashMap<PrimaryMoveOnlyThrowingKey, FallibleCopyValue>` 在 rehash 阶段第 3 个值复制失败回滚时，已搬迁的前 2 个键被静默清空（`Find(100) == nullptr`、`Find(200) == nullptr`），直接破坏既有哈希表内容。
- **修复**：在 [array.hpp](../../engine/foundation/sequence/array.hpp#L143-L151) 的 `RollbackRelocatedElement` 中，位于 `nothrow` 分支之后、纯销毁 `else` 分支之前，补充 `kMovedByRelocator && std::is_move_assignable_v<T>`（移动赋值还原并销毁候选）与 `kMovedByRelocator && std::is_move_constructible_v<T>`（原地销毁源壳体、移动构造还原并销毁候选）。严格遵守 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL 规范（仅使用已允许的 `<type_traits>` 与 `std::move`），`scripts/check_docs.py` `cpp_violations` 实测 0 违规。
- **修前 vs 修后实测对照（同一探针 `probe_core11.cpp`）**：

| 场景 | 期望析构数 / 不变量 | 修前（`bc8b5af`） | 修后（本提交） |
| --- | --- | --- | --- |
| `Array<MoveOnlyNothrow>` `k=1..4` 失败回滚 + 恢复 | `dtorDelta == k-1`，`live == 4`，4 个堆载荷指针不变，重试成功 | 通过 | 通过（`dtorDelta = 0,1,2,3`，恢复 `Reserve` 析构 `4`） |
| `SmallVector<MoveOnlyNothrow, 4>` `k=1..4` 失败回滚 + 恢复 | `dtorDelta == k-1`，保持内联指针与堆载荷，重试成功 | 通过 | 通过（`dtorDelta = 0,1,2,3`） |
| `Array<MoveOnlyThrowingAssign>` `k=1..4` 失败回滚 + 恢复 | `dtorDelta == k-1`，`live == 4`，源值 `10,20,30,40` 与堆载荷保持 | **失败**：`k=2..4` 源元素变为 `value=-1`、`payload_preserved=0`，`payloadAlloc.ActiveCount` 下降，后续 `Reserve(16)` 失败 | **通过**：`k=1..4` 全部还原，`dtorDelta = 0,1,2,3`，`ActiveCount == 4`，恢复成功且退出 `live == 0` |
| `SmallVector<MoveOnlyThrowingAssign, 4>` `k=1..4` 失败回滚 + 恢复 | 同上（内联 -> 堆路径） | **失败**：同上，源内联槽被清空 | **通过**：全部还原并恢复成功 |
| `Array<MoveOnlyThrowingCtorOnly>` `k=1..4` 失败回滚 + 恢复 | `dtorDelta == 2*(k-1)`（源壳体+候选壳体），源值与堆载荷保持 | **失败**：`dtorDelta == k-1`（漏原地还原），源槽变 `-1` | **通过**：`dtorDelta = 0,2,4,6`，全部还原并恢复成功 |
| `SmallVector<MoveOnlyThrowingCtorOnly, 4>` `k=1..4` 失败回滚 + 恢复 | `dtorDelta == 2*(k-1)` | **失败**：同上 | **通过**：`dtorDelta = 0,2,4,6`，全部还原并恢复成功 |
| `FlatHashMap<PrimaryMoveOnlyThrowingKey, FallibleCopyValue>` rehash `k=3` 失败回滚 + 恢复 | 主 `ArrayRelocator` 键还原，`keyDtorDelta == 4`、`valDtorDelta == 4`（每项 1 暂存 + 1 回滚），4 个键均可查且重试成功 | **失败**：`key 100`、`key 200` 丢失，`payloadAlloc.ActiveCount != 4` | **通过**：4 个键与载荷完整保留，`keyDtorDelta == 4`、`valDtorDelta == 4`，恢复 `Reserve(16)` 与再插入成功 |
| 探针总计（MSVC x64 Release & WASM ASan+UBSan） | `978` checks，`0` failures | MSVC x64：`978` checks / **`101` failures**（exit 1）；WASM ASan+UBSan（调整前首跑）：`978` / **`103` failures**（exit 1） | MSVC x64：`978/978` PASS（exit 0）；WASM Release：`978/978` PASS（exit 0）；WASM ASan+UBSan：`978/978` PASS（exit 0） |

## 运行与复测

| 项目 | 详情 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE11-20261224-BEFORE`（修前基线 `bc8b5af`）、`CORE11-20261224-AFTER`（修复后全量复测）；执行者：`core-11`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`） |
| 构建 | 源码基线：`bc8b5af`；改动文件：`engine/foundation/sequence/array.hpp`（+9/-0 行）；工具链：MSVC `cl 19.44.35229` x64（`D:\UnityBuildTools2022`）、Emscripten `em++ 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\env.ps1`）、Node `v26.13.0`、Python `3.14.6`；编译开关：MSVC `/std:c++20 /O2 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0`，WASM Release `-std=c++20 -O2 -DNDEBUG -Wall -Wextra -Werror -fno-rtti -fno-exceptions`，WASM Sanitizer `-std=c++20 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all`；仓外目录：`%TEMP%\nova-core-11` |
| 环境 | 主机：Windows NT `10.0.19045.0` x64；离线本地执行；独立仓外构建与输出目录，不污染工作区；测量范围：无头原生 x64（MSVC）与 Node/wasm32（Release + ASan + UBSan + LSan） |
| 执行 | 见下表完整命令、退出码、原始用例计数与摘要哈希；所有失败用例之后均执行了同对象恢复写入/运算并验证通过 |
| 原始材料 | 仓外产物与日志留存于 `%TEMP%\nova-core-11\`（含 `probe_core11.cpp`、`after\harden_containers\summary.json`、`after\harden_strings\summary.json`、`after\harden_math\summary.json`、`after\foundation_tests_wasm\`、`foundation_tests_msvc\`、`standalone_msvc\`） |

### 实际命令与原始结果明细（修复后 `CORE11-20261224-AFTER`）

| 序号 | 套件 / 探针 | 实际命令 | 退出码 | 原始计数、析构/分配平衡与摘要 |
| ---: | --- | --- | ---: | --- |
| 1 | 边界探针（修前对照，MSVC x64） | `cl /nologo /std:c++20 /O2 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0 /I engine\foundation %TEMP%\nova-core-11\probe_core11.cpp engine\foundation\nova_foundation.cpp && probe_core11_msvc.exe` | 1 | `SELF_REF=90/0`, `MOVE_ONLY_ROLLBACK=506/101 FAIL`, `UTF8_VIEW_LIFETIME=240/0`, `DEGENERATE_MATH=142/0`（总计 `978` checks / `101` failures） |
| 2 | 边界探针（修后，MSVC x64 Release `/W4 /WX`） | 同上（修复 `array.hpp` 后重编运行） | 0 | `SELF_REF=90/0 (allocs=32/32)`, `MOVE_ONLY_ROLLBACK=506/0`, `UTF8_VIEW_LIFETIME=240/0`, `DEGENERATE_MATH=142/0`（总计 `978` checks / `0` failures，0 泄漏） |
| 3 | 边界探针（修后，WASM Release） | `em++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Werror -fno-rtti -fno-exceptions -I engine\foundation %TEMP%\nova-core-11\probe_core11.cpp engine\foundation\nova_foundation.cpp -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_OVERFLOW_CHECK=2 -o %TEMP%\nova-core-11\probe_core11_rel.js && node ...` | 0 | `978` checks / `0` failures，`allocs=32/32`，与 MSVC 逐节一致 |
| 4 | 边界探针（修后，WASM ASan+UBSan+LSan） | `em++ -std=c++20 -O1 -g -Wall -Wextra -Werror -fno-rtti -fno-exceptions -fsanitize=address,undefined -fno-sanitize-recover=all -I engine\foundation %TEMP%\nova-core-11\probe_core11.cpp engine\foundation\nova_foundation.cpp ... -o %TEMP%\nova-core-11\probe_core11_asan.js && node ...` | 0 | `978` checks / `0` failures，0 ASan/UBSan/LSan 报错 |
| 5 | `tests/harden_containers/`（只读，WASM Release/UBSan/ASan 三档） | `python -B tests/harden_containers/verify.py --output %TEMP%\nova-core-11\after\harden_containers` | 0 | `targets=3`（`wasm`, `wasm_undefined`, `wasm_address`），ASan/UBSan 负例自检 `LIVE`，Queue 编译期拒绝 `4/4`，`checks=5225`，`failures=0`，`leaks=0`，`allocs=4045/4045`，`containers_hash=458f94a20fb904fc`，`sparseset_hash=d539739a83c5c269`（三档一致） |
| 6 | `tests/harden_strings/`（只读，WASM Release/UBSan/ASan 三档） | `python -B tests/harden_strings/verify.py --output %TEMP%\nova-core-11\after\harden_strings` | 0 | `targets=3`，4 公共头独立编译 OK，ASan/UBSan `LIVE`，`checks=40141`，`failures=0`，`leaks=0`，`allocs=987/987`，`overall_hash=5c37d1289f0989d9`（三档一致） |
| 7 | `tests/harden_math/`（只读，WASM Release + ASan/UBSan/LSan） | `python -B tests/harden_math/verify.py --output %TEMP%\nova-core-11\after\harden_math` | 0 | 7 数学头独立编译 OK，STL 扫描与负例自检 PASS，LSan 128B 泄漏负例自检 PASS，`cases=6`，`checks=3886`，`failures=0`，`leaks=0`，`bitwise_digest=fdc58cc9be56bf28`，`transcendental_digest=4080f9298ea13ba1`，`cases_sha256=e3329726785d6b4a706461a440ad01a0d7427308f84fc24d9ca23f5ac79c4d2a`（双档逐位一致） |
| 8 | `engine/foundation/tests/`（MSVC x64 Release `/W4 /WX`） | `cl /nologo /std:c++20 /O2 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0 /I engine\foundation /I engine\foundation\tests engine\foundation\nova_foundation.cpp engine\foundation\tests\test_*.cpp && nova_foundation_tests.exe` | 0 | `cases=55`，`checks=7496`，`failures=0`，`failed_cases=0` |
| 9 | `engine/foundation/tests/`（WASM Release & WASM ASan+UBSan） | `em++` Release（`-O2`）与 Sanitizer（`-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all`）分别编译并经 `node` 执行 | 0 / 0 | 两档均为 `cases=55`，`checks=7496`，`failures=0`，`failed_cases=0`，0 Sanitizer 报错 |
| 10 | 20 头文件 MSVC 独立编译 | 对 `engine/foundation/{sequence,text,math}/*.hpp` 逐头生成空翻译单元以 MSVC `/std:c++20 /O2 /W4 /WX /GR- /EHs-c-` 编译 | 0 | `STANDALONE_MSVC_OK count=20`（0 警告） |
| 11 | 文档、零 STL 与脚本单测 | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | 0 / 0 | `check_docs.py` PASS（含 `array.hpp` 零 STL 复核）；脚本单测 `Ran 122 tests OK` |

## 分项判定与独立复核

按[完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md#15-项验收检查)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-11`、`ARR-01..07`、`TEXT-01..06`、`MATH-01..06` | `CORE11-20261224-AFTER`：`foundation_tests` `55/55`（`7496` checks）、`harden_containers` `5225`、`harden_strings` `40141`、`harden_math` `3886`、`probe_core11` `978` 全部通过 | 通过 | 无 |
| 02 边界 | 自引用扩容/子切片、容量满载、`Queue` 静态拒收、20 公共头独立编译与零 STL | `CORE11-20261224-AFTER`：`SELF_REF` `90/90`，`Queue` 编译期拒绝 `4/4`，MSVC 独立编译 `20/20`，WASM 文本 `4/4` + 数学 `7/7`，链接图与导入表干净 | 通过 | 无 |
| 03 错误 | 非法 UTF-8 偏移分类、嵌入 NUL 拒收、退化/奇异/`NaN`/`±Inf` 矩阵拒收且不改 `out` | `CORE11-20261224-AFTER`：`UTF8_VIEW_LIFETIME` `240/240`、`DEGENERATE_MATH` `142/142`、`harden_strings` 1/2 字节全穷举与 3/4 字节矩阵全过 | 通过 | 无 |
| 04 恢复 | 搬迁失败回滚精确析构数、视图在拒收后有效、退化矩阵拒收后下一次合法运算成功 | `CORE11-20261224-BEFORE` 复现 `101` 项回滚失败；修复 `array.hpp` 后 `CORE11-20261224-AFTER` `MOVE_ONLY_ROLLBACK` `506/506`、`UTF8_VIEW_LIFETIME`、`DEGENERATE_MATH` 下一次合法操作均通过 | 通过 | 无 |
| 05 生命周期 | 仅可移动对象、非 `noexcept` 移动对象、`StringName` 跨 `Clear()`/销毁防 UAF、`Snapshot` 读者分离 | `CORE11-20261224-AFTER`：全部 `live == 0`、`constructed == destroyed`，`StringName` 悬垂/ABA 回归在 ASan 下 0 报错 | 通过 | 无 |
| 06 内存 | 堆分配计数平衡、0 泄漏、ASan/UBSan/LSan 活性自检 LIVE | `CORE11-20261224-AFTER`：`harden_containers` `4045/4045`、`harden_strings` `987/987`、`probe_core11` `32/32`（及载荷全归零），ASan/UBSan/LSan 负例自检均 `LIVE` | 通过 | `CORE-12` 另行覆盖全分配点系统 OOM 注入 |
| 07 并发 | `SnapshotPublisher` 写读隔离、`StringInternTable` 并发查表锁 | 本任务仅验证单线程发布/读分离与销毁安全；多线程竞争归属 `CORE-15`/`CORE-16` 与专项并发验证 | 未测 | 负责人：核心并发验证（`CORE-15`/`CORE-16`）；复测条件：多线程竞争专项 |
| 08 性能 | 无新增热路径分配（修复仅影响失败回滚分支） | 修复分支仅在搬迁失败回滚时触发，零正常路径开销；本任务未采集独立微基准分布 | 未测 | 负责人：性能基准任务（`CORE-20`）；复测条件：固定硬件档采样 |
| 09 跨端 | MSVC x64 Release 与 Emscripten wasm32 Release/ASan/UBSan 同探针同单测一致 | `CORE11-20261224-AFTER`：MSVC x64 与 wasm32 全部计数一致；`harden_containers`/`harden_strings`/`harden_math` WASM 三档摘要逐位一致；Android/iOS 原生腿未在本任务运行 | 未测 | 负责人：多平台回归（`C26-01`）；复测条件：Android NDK / iOS Xcode 实机复跑 |
| 10 正式集成 | Foundation 为引擎共享底层库；本轮仅跑模块单测、加固套件与仓外探针 | `CORE11-20261224-AFTER` 证明模块级（L2）边界与回滚正确性；未在此运行正式导出游戏 | 未测 | 负责人：集成回归（`CORE-25`/`CORE-50`）；复测条件：Runtime2D 正式宿主与导出包回归 |
| 11 真实制品 | 源码基线、工具链版本、开关、探针 SHA-256 与日志均已冻结记录 | `CORE11-20261224-AFTER` 已完整记录本地无头/WASM 测试构建；正式游戏四端发行制品归发布阶段 | 未测 | 负责人：发布验证（`C25`/`AUD-01`）；复测条件：正式游戏四端导出制品复测 |
| 12 可观测性 | 运行号关联命令、退出码、每节检查数、析构计数与哈希摘要 | `CORE11-20261224-BEFORE` 与 `CORE11-20261224-AFTER` 完整留存修前失败明细与修后通过明细 | 通过 | 无 |
| 13 自动化回归 | 文档检查、脚本单测、Foundation 单测与三个 `harden_*` 套件 | `check_docs.py` PASS、`scripts` `122/122` OK、`foundation_tests` `55/55`（MSVC + WASM）、`harden_containers` / `harden_strings` / `harden_math` 全过 | 通过 | 无 |
| 14 兼容 | 仅扩展内部 `detail::RollbackRelocatedElement` 回退分支，无公共 ABI/签名破坏 | 修复前既有 `harden_containers` / `harden_strings` / `harden_math` 摘要哈希与修复后逐位完全一致 | 通过 | 无 |
| 15 独立复核 | 待独立复核人（`@rev-core-infra`）核查写集、零 STL、文档检查并独立复跑 | 待复核 | 未测 | 负责人：`@rev-core-infra`；复测条件：在干净工作树独立复跑 `harden_*`、`foundation_tests` 及 `probe_core11` 场景 |

### 独立复核栏

- 复核人：待填（`@rev-core-infra`）
- 日期：待填
- 复现命令与结论：待填
