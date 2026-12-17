# Foundation 基础库与 Godot Core 迁移

[架构](architecture.md) · [决策 ADR-0013](adr/0013-godot-foundation.md) · [类型契约](kernel.md) · [内存](memory.md) · [并行执行](job-system.md) · [第三方边界](third-party.md)

**已确定从 Godot 迁移基础库。** 迁入的实现由 Nova 维护，遵守自有代码禁用 STL 的约束。下表是迁移设计。实测范围分别见[独立实验](../probes/foundation/evidence.md)和[基础库双端记录](../engine/foundation/evidence.md)。基础库面向运行时、离线工具和无头测试，不引入 Object、场景树、渲染器、脚本虚拟机或平台壳。

## 1. 来源与适用范围

本次选用 [Godot 4.5.1-stable](https://github.com/godotengine/godot/releases/tag/4.5.1-stable) 作为可复核样本，提交 [`f62fdbde15035c5576dad93e586201f4d41ef0cb`](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core)。这一版本用于固定对照，后续组件可在保留前后差异的前提下采用其他明确提交。源文件与 SHA-256 见[样例来源清单](../probes/foundation/sources.json)。

按源文件保留版权、[上游 MIT 文本](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/LICENSE.txt)和修改说明，随迁入代码分发[本地许可副本](../probes/foundation/LICENSE-Godot.txt)。来自 Godot 的外部库另查自身许可、署名和构建边界，不能套用 Core 的记录。每个迁入单元应能追溯原路径、上游提交、文件摘要、本地变换和等价性用例。

## 2. 迁移映射和有意差异

[Godot CowData](https://github.com/godotengine/godot/blob/4.5-stable/core/templates/cowdata.h#L119-L170) 把共享与可写访问联系起来。Nova 的 [Array](../engine/foundation/sequence/array.hpp) 对失败搬迁提供恢复路径。保留已有分配器和容器，分别比较容量内追加、内联溢出、搬迁失败的分配次数与元素生存期。

| Godot 依据 | Nova 接口或实现 | 保留的行为与需要调整的部分 |
| --- | --- | --- |
| [typedefs.h](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/typedefs.h#L173-L185) | 容量取整、位运算 | 保留向上取二次幂与零值。32 位请求超过 2³¹ 时显式失败，输出不变。成功后再验字节乘法与地址空间 |
| [LocalVector](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/local_vector.h) | `Array<T>`、内联存储的 `SmallVector<T,N>` | 保留连续存储和尾项交换删除选项。分离预留与写入，重分配才可换地址。交换删除返回受影响索引，由组件池同步反向表。内联优化属于本地扩展 |
| [Vector](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/vector.h) 与 [CowData](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/cowdata.h) | 可变数组和只读快照分离 | 原型有写时复制。热路径不触发隐式分离，快照发布后不可改。可变所有者显式复制并报告分配失败。Godot 动态 Variant 数组不进入这里 |
| [Span](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/span.h) | `FixedArray<T,N>`、`Span<T>` | 固定存储与借用分开。空段允许空指针，不解引用或对空指针做偏移。切片先验起点，再比较剩余长度 |
| [RingBuffer](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/ring_buffer.h) | 有界 `Queue<T>` | 保留掩码回绕。上游通过预留一格区分空满，批写允许部分接收。迁入版本显式计数，实际槽数向上取整，逻辑容量独立。超限整批拒绝。此队列限单所有者 |
| [HashMap](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/hash_map.h#L41-L52) | `FlatHashMap` 与稳定遍历视图 | 迁移 Robin Hood 探测和后移删除思想。原型另有插入顺序链表。密集表不承诺节点地址或遍历顺序，稳定输出显式按持久键排序。查找不插入 |
| [String](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/string/ustring.h) 与 [StringName](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/string/string_name.h) | UTF-8 `String`、`StringView` 与驻留名称 | 上游 String 以 32 位码元为基础。Nova 对外使用 UTF-8 字节和长度，转换时验证编码并报告错误位置。驻留表由实例持有，哈希相同仍比对字节。仅在同一表和寿命内比较索引 |
| [RID_Owner](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/rid_owner.h) 与 [PagedAllocator](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/paged_allocator.h) | 分页槽、代际句柄和对象池 | 借鉴槽复用检测，保留 Nova 的完整 WorldKey 与局部代次。释放使旧票据失效，代次将回绕时隔离该槽。外部禁止保存池内裸地址 |
| [Memory](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/os/memory.h) 与 [SafeRefCount](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/safe_refcount.h) | 可注入分配器、独占与显式共享 | 解除全局内存入口耦合。允许在封装内部使用标准原子操作。共享计数仅描述 CPU 所有权，GPU 围栏和在途回调各自持有独立凭证 |
| [Vector2](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/math/vector2.h)、[Rect2](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/math/rect2.h)、[RandomPCG](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/math/random_pcg.h) | 向量、矩形、可回放随机流 | 几何运算按 Nova 坐标和单位验算。随机算法带版本，固定种子、流标识、状态和采样顺序。PCG 核心的外部来源独立登记。严格同步不能直接采用浮点几何结果 |

## 3. 迁入代码的依赖与错误模型

- **基础值与算法**依赖必要的基础头、语言支持和已验证的编译器内建。保留 [LocalVector 中的类型特征与移动语义](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/local_vector.h#L56-L87)、初始化列表和 [SafeRefCount 底层的原子操作](https://github.com/godotengine/godot/blob/f62fdbde15035c5576dad93e586201f4d41ef0cb/core/templates/safe_refcount.h#L39-L76)。按 [Nova 规范](engineering/CPP_STYLE.md)区分语言辅助和受禁容器。单纯换命名空间会漏掉头文件和隐式分配。公开头逐个脱离供应商包含路径编译。
- **内存与存储**由调用者传入分配上下文，分配钩子不依赖 Kernel 或 PAL。所有者显式管理移动、构造、析构。满足平凡可复制条件的元素使用 `memcpy` 整块搬移。按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 优先消除自嵌套赋值 UAF、表内右值 rehash 破坏旧表等正确性缺陷并瘦身 `Result<T>`/`Unique`/`Array`/`SharedCount`；**保留现有 `ArrayRelocator` 及 `test_hash.cpp:743-760` 混合类型搬迁失败恢复用例**，待实测 WASM 链接图后再评估是否另开 ADR 收敛搬迁契约。
- **错误**用固定错误码、位置与可选静态诊断标识返回。`Result<T>` 将错误与值存储收敛为 `union` 避免冗余清零。内存耗尽时不得为了拼接错误文字再次申请堆。容器与智能指针赋值须防自嵌套赋值 UAF（先保留/构造新值再销毁旧值），并遵守 `std::launder` 与 Debug 运行期边界断言。
- **原子与线程**通过基础层标准原子、编译器内建或独立平台实现提供，不从 Foundation 反向包含 PAL。发布使用 release，读取已发布数据使用 acquire（跨写读同步如 `SnapshotPublisher` 须补齐 `seq_cst` 防止 ARM64 StoreLoad 重排）。引用计数不能从零复活且防 `UINT32_MAX` 溢出，`SharedCount` 移除常驻测试计数字段并回归单指令 `fetch_sub`。
- **持久身份**遵循[数据模型](architecture/DATA_MODEL.md)。本地哈希表种子、地址、容器布局、驻留索引和回收槽号不写入持久格式。转换到 C ABI 时按[接口契约](architecture/API.md)显式编码。

## 4. 等价性与差异测试

| 输入 | 应观察到的结果 |
| --- | --- |
| 请求 0、1、5、2³¹、2³¹+1、UINT32_MAX | 0、1、8、2³¹、失败、失败。取整与实际可分配字节数分别判定 |
| 逻辑容量 5，实际槽数 8，队列已有 4 项，再交 2 项 | 拒绝后仍按原顺序读出 4 项。释放空间后同批重试仅出现一次。空读不覆盖输出 |
| 数组扩容在分配、构造第 k 项或发布前失败 | 原数组值与有效借用不变，候选资源无泄漏。成功换存储后旧借用失效 |
| 哈希冲突、删除探测链中段、复插、以不同插入顺序构造 | 所有存活键可查，已删键不可查。规范序列化字节一致，不比较原始桶 |
| 文本含中文、非 BMP 字符、嵌入零与截断 UTF-8 | 合法输入按字节轮转一致，非法输入报偏移。要求零结尾的外部接口拒绝含嵌入零的请求 |
| World 被替换后旧句柄回调到达，旧槽已复用 | 只释放旧请求资源，不写新世界。两个实例的相同驻留索引不能直接相等 |

独立实验覆盖前两行的容量和单所有者队列算法。迁移对照需要区分上游原义、刻意变更和未覆盖行为。性能比较须列元素类型、负载、峰值、重定位次数与代码体积。

## 5. 领域 01 工业级验收

**现状**　[早期容器与组件池回归](../tests/harden_containers/evidence.md)以拷贝构造候选。后续 [SUST-01](../tests/sust01_container_san/verify.py) 已覆盖移动回滚及分配归属，[序列单测](../engine/foundation/tests/test_sequence.cpp)另有仅支持移动构造的第 3 项失败反例。沿用[领域表](engineering/PRODUCTION_READINESS.md)的 L2 判定，WASM 检测和正式消费者验收分别留证。

### 01 实施决定

沿用 [M1 任务](../specs/002-m1/work.md)的类型和接口。下表固定现有布局及使用条件，后续改造限定在实现和调用点。复杂度按单个元素构造、移动和定长键比较为常数计，n 为有效项数，C 为物理槽数，b 为输入字节数。

| 任务与源码 | 选型、成本及失效条件 |
| --- | --- |
| ARR-01–05 [Array](../engine/foundation/sequence/array.hpp)、[SmallVector](../engine/foundation/sequence/small_vector.hpp) | 固定上限用 FixedArray，借用用 Span。批数据由 Array 独占连续区，只有高频小集合才用 SmallVector，每实例常驻 N 个内联槽。显式 Reserve 后容量内追加、交换删除均 O(1)，满载拒绝。扩容搬迁 O(n)，峰值含新旧两块及内联区。换址后重取全部借用，交换删除后重查被删项和原尾项。 |
| ARR-06–07 [SnapshotPublisher](../engine/foundation/sequence/snapshot.hpp)、[Queue](../engine/foundation/sequence/queue.hpp) | 单写者将控制块与元素合并分配，复制 O(n)，成功才交换快照。读者持有引用，末次释放走原分配器。发布还要等待正在取得引用的操作退出，峰值计入所有仍被持有的旧版本。单所有者队列以逻辑上限判满，物理槽向上取二次幂，掩码回绕，批写 k 项 O(k)，全部构造后才增加计数。 |
| HASH-01–04 [FlatHashMap](../engine/foundation/hash/flat_hash_map.hpp) | 最少 8 槽，装载率超过 3/4 前扩至足够的二次幂；外部契约保持 Robin Hood 探测、后移删除、均摊 O(1) 查找与插入、混合搬迁失败恢复及冲突链最坏 O(C)，不锁定内部 AoS 槽字段（按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 去除冗余存储 `distance`）。插删即可能移动槽，即使重建代次未变也重取指针。表内自引用右值插入须在确认扩容成功后再移动源槽。 |
| TEXT-01–04 [String](../engine/foundation/text/string.hpp)、[StringInternTable](../engine/foundation/text/string_name.hpp) | String 独占字节区并额外留一字节终止符，StringView 借用至内容变更或释放。UTF-8 校验 O(b)，追加按倍增扩容，保留自引用偏移及重叠复制处理。驻留表按实例持有桶头、连续条目和各名称字节，索引加一串联冲突链。先比哈希和长度再比原字节，均匀散列下查找期望 O(b+1)，同哈希同长最坏 O(n·b+1)。驻留句柄限表实例和代次内使用。 |

**实施顺序与拒收条件**　沿用 [SUST-01](../specs/009-industrial/work.md) 留证。以下是待实施或复核的步骤，每一步保留失败输入和同实例重试结果。

1. **先验容量和迁移。** 在 [capacity.hpp](../engine/foundation/memory/capacity.hpp) 统一核对取整、乘法和头部相加。Queue 现有取整失败分支返回 1 槽，改为编译期拒绝不能表示的逻辑容量，保留 §4 的 5 槽回绕用例。Array 和 SmallVector 共用已有的 `RollbackRelocatedElement`。可失败类型优先复制，破坏性搬迁须能用自定义回滚、无失败移动赋值或原位移动构造逆序还原。对首项、中项、末项注入失败，旧值、地址、容量、代次、分配归属均须不变，重试后每个资源只释放一次。
2. **再验散列与驻留。** 重建当前靠可复制键回查原槽。对于会移动键且后续可失败的路径，在动源表前分配随候选槽交换的原槽索引，失败按原槽恢复键值，临时开销计入 C 个索引。以全碰撞、跨尾后移、键构造失败和桶扩容后字节分配失败为反例，核对原键值、旧名称和输出句柄。驻留表允许保留已扩的空闲容量，失败不得发布条目。对自追加、重叠赋值及嵌入零沿用 [文本测试](../engine/foundation/tests/test_text.cpp)。
3. **最后验确定性和消费者。** `ExportSorted` 当前插入排序最坏 O(C+n²)，改用原地堆排序将上界收至 O(C+n log n)，额外空间 O(1)。保留相邻等价持久键拒绝和缓冲不足回报所需数量。用正序、逆序、不同删除历史逐字节比对，失败不得消费部分输出。复测[组件池](../engine/scene/components/component_pool.hpp)交换删除反向索引和 [PNG 解码](../engine/runtime_2d/png_decoder_2d.cpp)逐次分配失败后的像素摘要。容量内追加及查找须零堆分配，冷启动、预热、峰值和尾延迟分列。按 [ADR-0024](adr/0024-four-platform-delivery.md) 分别记录 Windows、Android、iOS 与 Web（桌面与移动浏览器）四平台的检测、构建与同制品结果（当前尚未重建/落地的原生检测腿诚实标为待补）。
