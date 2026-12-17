# RFC-0005 统一 EntityHandle / EntityRef 位布局与兼容迁移

状态：Draft

### 2026-12-15 过渡修复的影响与迁移

下文保留冲突发生时的基线和长期提案。此次仅隔离 C++ 类型名并提供可选转换，未批准统一布局或变更 C ABI。

- Scene 仍使用 `nova::EntityHandle/EntityRef`。反射的双字段传输类型改名为 `nova::ReflectionEntityHandle/ReflectionEntityRef`。反射、E02 和测试中的 C++ 使用者须改名并全量重编，旧 C++ 库不能混链。生成器的独立命名空间、C99 结构、Variant 标签与序列化字段原样保留。
- 新的 `engine/bridges/scene_reflection.hpp` 只供明确采用一基索引约定的适配层包含。按 E02 的约定，Scene 槽 i 编为 i+1，保留零哨兵。仅允许 tag=1 和有效 24 位代次。拒绝槽号加一溢出、空值、非法世界和部分哨兵，失败不改输出。反向转换必须核对目标世界和注册表存活状态。旧存档、任意来源 C 句柄不能直接按此约定解码。
- 用原始脚本和热重载头组合、首槽回环、失效复用与布局回归验证。回退须同步回退改名及消费者并重新构建，恢复原组合失败限制。后续统一值头仍按下文另行评审。

## 1. 问题、提案人、评审人、相关依据与迁移范围

- **问题**：过渡修复前，代码库在 `namespace nova` 下同时存在两套不兼容的 `EntityHandle` 与 `EntityRef` 定义：
  1. **Scene 侧**（[entity.hpp](../../engine/scene/world/entity.hpp)）：64 位打包句柄 `struct EntityHandle { uint64_t raw = 0; }`（`[8-bit typeTag | 24-bit generation | 32-bit index]`，允许 `index == 0`），以及 `struct EntityRef { WorldKey world = 0; EntityHandle local{}; }`。
  2. **Reflection 侧**（[value_types.hpp](../../engine/reflection/value/value_types.hpp)）：两字段聚合体 `struct EntityHandle { uint32_t index; uint32_t generation; }`（要求 `index != 0 && generation != 0`，无 `typeTag`），以及 `struct EntityRef { uint64_t worldKey; EntityHandle handle; }`，嵌入 32 字节定长 `Variant` 的 24 字节 `Payload` union 与 `CallableRef`，并导出为 C ABI（`NovaEntityHandle` / `NovaEntityRef`）。
  - 两套定义位于同一命名空间 `nova`，只要同一翻译单元同时包含 Scene 侧与 Reflection 侧头文件即触发 C++ ODR 重定义编译错误；跨翻译单元混用则会造成静默内存语义错位（最严重反例：Scene 首实体 `index == 0` 在 Reflection 侧被判无效，Reflection 侧 `{0, gen}` 无效哨兵若直转为 Scene 句柄会误指 0 号活槽位）。
- **提案人**：架构与运行时专项（`rfc-entity-handle`）
- **评审人**：集成负责人、Scene / Reflection / Scripting / Binding Generator 负责人、独立复核人（`verifier-3`）
- **相关 PRD / FR / ADR / 规格**：
  - 产品需求：[PRD-001 / PRD-004 / PRD-006 / PRD-007](../product/PRD.md)
  - 架构总纲：[architecture.md](../architecture.md) §4.1（代际句柄与隔离）、§5.1（共享值类型放共享头，Scene 与 Reflection 分别依赖 Foundation）
  - 决策记录：[ADR-0002](../adr/0002-scripting.md)、[ADR-0004](../adr/0004-scene.md)、[ADR-0012](../adr/0012-stl-boundary.md)、[ADR-0013](../adr/0013-godot-foundation.md)、[ADR-0014](../adr/0014-priorities.md)
  - 模块规格：[scene.md](../scene.md) §2.1 & §3.1、[scripting.md](../scripting.md) §2.1 & §4、[foundation.md](../foundation.md)
  - 关联阶段需求：M2 Reflection/Variant（`VAL-01..03`、`CALL-01..03`）、M3 Scene/Multi-World、M4 Reload

---

## 2. 原基线、复现输入、受影响接口、约束与范围外事项

### 2.1 原基线与双轨差异精确对照

| 维度 | Scene 侧（[entity.hpp](../../engine/scene/world/entity.hpp)） | Reflection 侧（[value_types.hpp](../../engine/reflection/value/value_types.hpp)） | 冲突性质 |
| :--- | :--- | :--- | :--- |
| 命名空间与类型名 | `nova::EntityHandle`（含 `using EntityHandle64 = EntityHandle`）、`nova::EntityRef` | `nova::EntityHandle`、`nova::EntityRef` | **直接 ODR 重定义** |
| `EntityHandle` 布局 | `uint64_t raw = 0;`（8B，align 8）：`[63:56] typeTag(8b) \| [55:32] generation(24b) \| [31:0] index(32b)` | `uint32_t index; uint32_t generation;`（8B，align 4，无 `typeTag`） | 位域、对齐与字段访问均不兼容 |
| `index == 0` 语义 | **合法有效槽位**（`EntityRegistry::Create` 从槽 0 开始分配，`Pack(0, 1, 1) = 0x0100000100000000`） | **判为无效**（`index != 0 && generation != 0`）；如 `e02_channels.cpp:37` 被迫写 `index + 1` | **静默逻辑错位（高危）** |
| `generation` 范围 | `[1, 0x00FFFFFFu]`（24-bit，满代次退休防 ABA） | `[1, 0xFFFFFFFFu]`（32-bit，无 24-bit 截断保护） | 超过 `0x00FFFFFFu` 时高位截断风险 |
| `typeTag` 范围 | `[1, 255]`（8-bit，0 保留非法） | 无字段 | 经 Reflection 透传会丢失 `typeTag` |
| `IsValid()` 判定 | `raw != 0`（对非 `Pack` 构造的 `raw` 未拦截 `gen==0` 或 `tag==0`） | `index != 0 && generation != 0` | 畸形句柄与零槽位行为不一致 |
| `EntityRef` 字段 | `WorldKey world = 0; EntityHandle local{};`（16B，无 `IsValid()`） | `uint64_t worldKey; EntityHandle handle;`（16B，有 `IsValid()`） | 成员名与方法集不一致 |
| 聚合构造写法 | `EntityHandle{raw}`、`EntityHandle::Pack(i, g, t)`、`EntityRef{world, local}` | `EntityHandle{7, 3}`、`EntityRef{worldKey, {7, 3}}` | 二元聚合构造在单字段结构下编译失败 |
| `Variant` / C ABI | 不直接进入 `Variant` | 进入 32B `Variant::Payload`（24B union）与 24B `CallableRef`，导出 C99 `NovaEntityHandle` / `NovaEntityRef` 与 JSON `{"index","generation"}` | 牵动反射、热更与代码生成器 |

### 2.2 最小复现输入（ODR 碰撞与语义反例）

1. **编译期 ODR 碰撞反例**：在 `engine/scripting/` 同一目录内，[scripting.hpp](../../engine/scripting/scripting.hpp)包含 `<world/world.hpp>` 进而引入 `engine/scene/world/entity.hpp`，而 [reload_types.hpp](../../engine/scripting/reload/reload_types.hpp) 与 [state_schema.hpp](../../engine/scripting/reload/state_schema.hpp)包含 `"value/value_types.hpp"`。任一翻译单元同时 `#include "scripting.hpp"` 与 `#include "reload/reload_types.hpp"` 在旧版本会报 `redefinition of 'struct nova::EntityHandle'` 与 `redefinition of 'struct nova::EntityRef'`。
2. **运行时语义反转反例**：
   - 反例 A（有效实体丢失）：`EntityRegistry::Create(1)` 首个返回值 `h = Pack(0, 1, 1)`，若拆成 `{h.Index(), h.Generation()} = {0, 1}` 交给 Reflection，旧 `EntityHandle::IsValid()` 返回 `false`，导致 `Variant::Validate()` 对 `CallableRef` 报错并拒绝对 0 号实体发起反射调用。
   - 反例 B（无效哨兵复活）：Reflection 侧 `{0, 3}` 在旧语义中属于无效句柄（`IsValid() == false`），若不经哨兵校验直接调用 `Pack(0, 3, 1)`，将变成指向 0 号槽位第 3 代的有效句柄。
   - 反例 C（高位溢出污染）：Reflection 侧 `{7, 0x02000005u}` 若直接按低 24 位截断，将把合法/越界高位静默抹除并与 `{7, 5}` 冲突。

### 2.3 受影响接口

迁移需覆盖 Scene、Reflection、Scripting、绑定生成器及 daScript，再沿调用链核对 Renderer2D、动画、存档、资产、示例和测试。先查直接引用，再查传递包含和生成头，按实际消费者重编。检查引擎对外 C 结构和内部 C++ 名称时分开记录变更。

### 2.4 强约束与范围外事项

- **强约束**：
  1. **零 STL 红线**（[ADR-0012](../adr/0012-stl-boundary.md)、[CPP_STYLE.md](../engineering/CPP_STYLE.md)）：统一句柄头、兼容桥、生成绑定与测试禁用所有受禁 STL 容器、字符串、视图、智能指针与算法，仅允许 `<stdint.h>`、`<stddef.h>`、`<type_traits>`、`<utility>`、`<limits>` 等语言支持原语。
  2. **无异常 / 无 RTTI / 双端一致**：C++20 在 Native x64（MinGW GCC 15.1.0）与 wasm32（Emscripten 3.1.41）下均以 `-fno-exceptions -fno-rtti` 通过，且 `sizeof`、`alignof`、`offsetof` 与运行结果逐位一致。
  3. **`Variant` 32B / `Payload` 24B 约束**（[variant.hpp](../../engine/reflection/value/variant.hpp)、[scripting.md](../scripting.md) §2.1）：`sizeof(EntityHandle) == 8`、`sizeof(EntityRef) == 16`、`sizeof(CallableRef) == 24`、`sizeof(Variant) == 32`、`alignof(Variant) == 8`，且全部句柄值类型必须满足 `std::is_trivially_copyable_v`、`std::is_trivially_destructible_v` 与 `std::is_standard_layout_v`。
- **范围外事项**：
  - 不修改 `WorldKey` 的 `[48-bit generation | 16-bit slot]` 位宽分配或 `EntityUUID`（128-bit 持久标识）格式。
  - 不修改 `AssetHandle`、`StringName` 或 `Variant` 的 COW `String` 内部引用计数机制。

---

## 3. 提案、维持现状与其他方案

### 3.1 推荐提案（方案 A）：Foundation 单一权威 64-bit 打包布局 + 显式无损兼容桥 + 分阶段迁移

#### 3.1.1 权威落位与统一 64-bit 位布局

遵循 [architecture.md](../architecture.md) §5.1（“句柄、数学值及稳定 ID 放共享头，Reflection 依赖这些值，Scene 与反射分别使用共享头”），唯一权威定义落位在 `engine/foundation/identity/entity_handle.hpp`（由 `engine/foundation/foundation.hpp` 统一重导出，不反向依赖 Kernel、Scene 或 Reflection）：

```text
63           56 55                     32 31                               0
+--------------+-------------------------+---------------------------------+
| typeTag (8b) |    generation (24b)     |          index (32b)            |
+--------------+-------------------------+---------------------------------+
  valid: 1..255    valid: 1..0x00FFFFFF      valid: 0..0xFFFFFFFF (含 0!)
  0 = reserved     0 = invalid; retires      0 号槽位合法有效
                   at kMaxGeneration
```

**不变量与哨兵语义**：
1. **规范空哨兵（Null Sentinel）**：`raw == 0`（`index == 0 && generation == 0 && typeTag == 0`），对应 `EntityHandle::Null()` 与默认初始化值。
2. **合法有效句柄（Valid Handle）**：`Generation() != 0 && TypeTag() != 0`（隐含 `raw != 0`）。`index == 0` 完全合法：`Pack(0, 1, 1)` 编码为 `0x0100'0001'0000'0000ULL`，与空哨兵 `0` 严格区分。
3. **畸形非零位模式（Malformed Non-Zero）**：`raw != 0 && (Generation() == 0 || TypeTag() == 0)`。例如 `raw = 0x0000'0000'0000'0007ULL`（缺代次与标签）、`0x0100'0000'0000'0000ULL`（缺代次）、`0x0000'0001'0000'0000ULL`（缺标签）。`IsValid()` 恒返回 `false`，`IsNull()` 返回 `false`，`IsMalformed()` 返回 `true`——彻底堵住旧 `scene` 仅靠 `raw != 0` 可能放行畸形位模式的漏洞，同时对所有由 `EntityRegistry::Create` / `Pack` 产出的合法句柄与原 `scene` 100% 行为等价。
4. **反 ABA 退休**：`generation` 达 `kMaxGeneration = 0x00FFFFFFu` 后由 `EntityRegistry` 标记槽位永久退休，绝不回绕到 0，也绝不截断高位。

#### 3.1.2 统一类型声明与 `Variant` 24B union 契合性

```cpp
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

namespace nova {

using WorldKey = uint64_t;
inline constexpr uint64_t kMaxWorldGeneration = UINT64_MAX >> 16u;

[[nodiscard]] constexpr WorldKey PackWorld(uint16_t slot, uint64_t generation) noexcept {
    return (slot != 0u && generation != 0u && generation <= kMaxWorldGeneration)
               ? ((generation << 16u) | static_cast<uint64_t>(slot))
               : 0u;
}

struct EntityHandle {
    uint64_t raw = 0;

    static constexpr uint32_t kMaxIndex = 0xFFFFFFFFu;
    static constexpr uint32_t kMaxGeneration = 0x00FFFFFFu;
    static constexpr uint8_t kDefaultTypeTag = 1u;
    static constexpr uint64_t kInvalidRaw = 0u;

    [[nodiscard]] constexpr bool IsNull() const noexcept { return raw == kInvalidRaw; }
    [[nodiscard]] constexpr uint32_t Index() const noexcept { return static_cast<uint32_t>(raw & 0xFFFFFFFFull); }
    [[nodiscard]] constexpr uint32_t Generation() const noexcept {
        return static_cast<uint32_t>((raw >> 32u) & 0x00FFFFFFull);
    }
    [[nodiscard]] constexpr uint8_t TypeTag() const noexcept { return static_cast<uint8_t>(raw >> 56u); }
    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation() != 0u && TypeTag() != 0u; }
    [[nodiscard]] constexpr bool IsMalformed() const noexcept { return raw != kInvalidRaw && !IsValid(); }

    [[nodiscard]] static constexpr EntityHandle Null() noexcept { return EntityHandle{kInvalidRaw}; }
    [[nodiscard]] static constexpr EntityHandle FromRaw(uint64_t bits) noexcept { return EntityHandle{bits}; }
    [[nodiscard]] static constexpr EntityHandle Pack(uint32_t index, uint32_t generation,
                                                     uint8_t tag = kDefaultTypeTag) noexcept {
        if (generation == 0u || generation > kMaxGeneration || tag == 0u) {
            return Null();
        }
        return EntityHandle{(static_cast<uint64_t>(tag) << 56u) | (static_cast<uint64_t>(generation) << 32u) |
                            static_cast<uint64_t>(index)};
    }

    [[nodiscard]] constexpr bool operator==(const EntityHandle&) const noexcept = default;
};
using EntityHandle64 = EntityHandle;

struct EntityRef {
    WorldKey world = 0;
    EntityHandle local{};

    [[nodiscard]] constexpr bool IsNull() const noexcept { return world == 0u && local.IsNull(); }
    [[nodiscard]] constexpr bool IsValid() const noexcept { return world != 0u && local.IsValid(); }
    [[nodiscard]] constexpr bool IsMalformed() const noexcept { return !IsNull() && !IsValid(); }
    [[nodiscard]] constexpr bool operator==(const EntityRef&) const noexcept = default;
};

static_assert(sizeof(EntityHandle) == 8 && alignof(EntityHandle) == 8);
static_assert(std::is_trivially_copyable_v<EntityHandle>);
static_assert(std::is_trivially_destructible_v<EntityHandle>);
static_assert(std::is_standard_layout_v<EntityHandle>);

static_assert(sizeof(EntityRef) == 16 && alignof(EntityRef) == 8);
static_assert(offsetof(EntityRef, world) == 0 && offsetof(EntityRef, local) == 8);
static_assert(std::is_trivially_copyable_v<EntityRef>);
static_assert(std::is_trivially_destructible_v<EntityRef>);
static_assert(std::is_standard_layout_v<EntityRef>);

} // namespace nova
```

**`Variant` 24B `Payload` union 适配关键细节（已于 GCC 15.1.0 与 Emscripten 3.1.41 实测）**：
- `EntityHandle`（8B，align 8）、`EntityRef`（16B，align 8）与 `CallableRef { EntityRef target{}; uint32_t methodId = 0; uint32_t scriptSlot = 0; }`（24B，align 8）全部满足 `is_trivially_copyable_v`、`is_trivially_destructible_v`、`is_standard_layout_v`，放入 `Variant::Payload` 后 `sizeof(Payload) == 24`、`alignof(Payload) == 8`、`sizeof(Variant) == 32`、`alignof(Variant) == 8` 在 Native x64 与 wasm32 上保持**零字节增长**。
- `raw = 0` 默认成员初始化器使 `EntityHandle` 在 union 外默认声明（如 `EntityHandle h;`、`EntityRef r;`）时自动归零，兼容现有 `scene` / `sync` / `terrain` 用法；在 `union Payload` 内虽然使隐式无参默认构造被删除，但 `Payload` 仍为 C++20 聚合体，`Variant` 既有的 `Payload m_data{};` 与 `m_data = Payload{};` 执行首成员零值聚合初始化，且 `Payload` 整体保持 `is_trivially_copyable_v<Payload> == true` 与 `is_trivially_destructible_v<Payload> == true`（24B 位拷贝零额外析构成本）。

#### 3.1.3 双向无损兼容桥设计（过渡期零静默损耗）

为兼容过渡期中仍存在的两种旧视图，定义显式、带状态码（禁止静默截断）的兼容桥：

1. **Unified <-> Legacy Scene (`{uint64_t raw}`) 桥**：
   - 合法句柄与空哨兵（`raw == 0`）执行**零成本逐位恒等映射**（`out.raw == in.raw`），100% 保留 `index == 0`、`generation` 与 `typeTag`。
   - 遇到畸形非零输入（`raw != 0 && (gen == 0 || tag == 0)`）显式返回 `CompatStatus::MalformedHandle`，绝不静默清洗为合法句柄。
2. **Unified <-> Legacy Reflection (`{uint32_t index; uint32_t generation;}`) 桥（分两档契约）**：
   - **档位 1：Packed-Meta 64-bit Wire 视图（`PackedHandleView { uint32_t index; uint32_t packedMeta; }`）**——用于需要**100% 无损保留 `index == 0` 与 `typeTag`** 的 C ABI / 序列化 / 跨边界缓冲：
     - `index = h.Index()`（低 32 位）
     - `packedMeta = (uint32_t{h.TypeTag()} << 24u) | h.Generation()`（高 32 位）
     - 空哨兵 `{0, 0}` 与 `raw == 0` 严格一一对应；任何合法句柄经 `ToPackedView -> FromPackedView` 逐位无损往返，畸形 `{idx, 0}` 或 `{idx, gen_with_zero_tag}` 或 `{idx, tag_with_zero_gen}` 显式拒收。
   - **档位 2：Legacy Reflection 语义视图（`LegacyReflectionHandle { uint32_t index; uint32_t generation; }`）**——仅用于过渡期适配未迁移的旧反射测试与旧 `api_schema.json v1` 数据：
     - `FromLegacyReflection(legacy, typeTag = 1)`：
       - `{0, 0}` -> `EntityHandle::Null()`（`CompatStatus::Ok`）；
       - `{0, gen!=0}` 或 `{idx!=0, 0}`（旧语义中的半零无效哨兵）-> **显式拒收 `CompatStatus::LegacyHalfZeroSentinel`**，防止无效旧句柄复活为 0 号活槽位；
       - `generation > kMaxGeneration (0x00FFFFFFu)` -> **显式拒收 `CompatStatus::GenerationOverflow`**，禁止高位截断；
       - `typeTag == 0` -> **显式拒收 `CompatStatus::InvalidTypeTag`**；
       - 其余 `index != 0 && 1 <= generation <= 0x00FFFFFFu` -> `EntityHandle::Pack(index, generation, typeTag)`（`CompatStatus::Ok`）。
     - `ToLegacyReflection(unified, outLegacy, outTypeTag)`：
       - `unified.IsNull()` -> `outLegacy = {0, 0}`、`outTypeTag = 0`（`CompatStatus::Ok`）；
       - `unified.IsMalformed()` -> 拒收 `CompatStatus::MalformedHandle`；
       - `unified.Index() == 0` -> **显式拒收 `CompatStatus::ZeroIndexIncompatible`**（旧 Reflection `IsValid()` 会误杀 0 号槽位，禁止静默降级；需透传 0 号槽位时必须走档位 1 Packed-Meta 视图）；
       - 其余合法句柄 -> 无损输出 `{unified.Index(), unified.Generation()}` 并通过独立参数回传 `outTypeTag = unified.TypeTag()`（若调用方要求默认标签校验，可按需核对 `outTypeTag`）。
   - **EntityRef 桥**：同步校验 `WorldKey`（空引用 `{0, Null}` 返回 `Ok`；半空引用 `{world!=0, Null}` 或 `{0, valid}` 显式拒收 `CompatStatus::PartialEntityRef`）。

#### 3.1.4 分阶段迁移路径

1. 先在 [兼容测试](../../tests/entity_handle_compat/evidence.md) 比较旧布局、过渡桥和候选统一布局。保留旧冲突作为负例，当前头组合必须编译通过。
2. 方案获批后，在 Foundation 引入单一值类型头。Scene 与 Reflection 同步引用，避免迁移中间态出现同名结构。验证各自及组合头独立编译，重跑首槽、失效代次、跨世界、标签及序列化反例。
3. 若批准变更 C ABI，同步更新绑定生成器和 daScript 消费者。旧插件必须得到明确版本错误。
4. 全量重编 Native 和 WASM 消费者，回放同一二维场景并检查存档迁移。确认旧数据及插件的兼容窗口后，才能移除过渡桥。回退时恢复上版类型、绑定及配套二进制。

#### 3.1.5 ABI、序列化与跨端影响矩阵

| 边界 | 现状（v1） | 统一后（v2） | 兼容性判定与迁移要求 |
| :--- | :--- | :--- | :--- |
| C++ 内部布局（Native x64 / wasm32） | Scene `8B align 8` vs Reflection `8B align 4` | 统一 `8B align 8`；`EntityRef` 仍 `16B align 8`；`CallableRef` 仍 `24B align 8`；`Variant` 仍 `32B align 8` | Reflection 侧 `EntityHandle` 对齐由 4 升至 8，属于 C++ 内部 ABI 变更，同仓重编即可 |
| C99 生成头 `engine_c_api.h` | `struct NovaEntityHandle { uint32_t index; uint32_t generation; };`、`NOVA_GEN_API_MAJOR = 1` | `struct NovaEntityHandle { uint64_t raw; };` + C99 `static inline` 解包/打包辅助函数，`struct NovaEntityRef { uint64_t world; NovaEntityHandle local; };`；**升 `NOVA_GEN_API_MAJOR = 2`** | **主版本不兼容变更**：按 [scripting.md](../scripting.md) §4 版本协商协议，v1 原生插件加载时将被主版本检查显式拒绝，不会发生静默内存错读 |
| `das_bindings.hpp` | `struct EntityHandle { uint32_t index; uint32_t generation; };` | `struct EntityHandle { uint64_t raw; };`（`static_assert(sizeof == 8 && alignof == 8)`），与 `nova::EntityHandle` 逐位一致 | daScript Fast Path 与 Dynamic Path 首次实现真正零转换同布局 |
| `api_schema.json`（`schema_export.cpp` / `export_schema.py`） | `schemaVersion = 1`，默认值 `{"index": u32, "generation": u32}` | `schemaVersion = 2`，默认值统一写 `{"raw": "uint64_decimal_string"}`（或结构化 `{"index": u32, "generation": u32, "typeTag": u8}`）；按 [scripting.md](../scripting.md) §2.1，任何 64 位整数在 JSON 中均用十进制字符串，禁止经 JS Number 中转 | 生成器显式校验 `schemaVersion`，拒绝把 v1 无 `typeTag` 默认值静默解释为 v2 |
| 场景存档 / 网络复制 / 回放 | 持久层使用 `EntityUUID`（128-bit）与 `NetEntityId`，不持久化运行期 `EntityHandle` | **无影响**（维持 [architecture.md](../architecture.md) §4.1 铁律） | 零破坏，存档与回放兼容基线不变 |

### 3.2 方案横向比较（同一判据）

| 判据 | 方案 A（推荐）：Foundation 统一 64-bit 打包布局 + 兼容桥 | 方案 B：维持现状（Scene 与 Reflection 永久分立） | 方案 C：统一为 Reflection `{uint32_t index; uint32_t generation;}`（去 `typeTag`） | 方案 D：扩为 128-bit `{uint32_t index; uint32_t generation; uint8_t typeTag; ...}` |
| :--- | :--- | :--- | :--- | :--- |
| **正确性** | 彻底消除 ODR 冲突；保留 `index == 0`、`24-bit gen`、`8-bit typeTag`；收紧畸形句柄校验 | 过渡改名已消除同名重定义，`index == 0` 与 `{0, gen}` 持续产生静默语义坑 | 破坏 [scene.md](../scene.md) §3.1 契约，丢失 `typeTag`，且仍需修正 `index == 0` 语义 | 语义完整，但 `EntityRef` 膨胀至 24B，`CallableRef` 膨胀至 32B，**击穿 24B `Variant::Payload` 预算** |
| **性能与内存** | 8B 单寄存器传参，`Variant` 维持 32B、`ComponentPool` 密集数组无膨胀 | 跨层需反复手工转换且无统一校验 | 8B，但丢失类型标签需额外查表，热路径退化 | `Variant` 被迫扩至 40B/48B，`ComponentPool` 句柄数组内存翻倍，违反 [scripting.md](../scripting.md) §2.1 |
| **安全与防误用** | `IsNull()` / `IsValid()` / `IsMalformed()` 三态分离；兼容桥拒收半零哨兵与 24-bit 溢出 | 绕过过渡桥时，跨边界误把 `{0, gen}` 当 0 号实体或丢弃 0 号实体 | 无法静态区分畸形 tag；需重写全仓 70+ Scene/Physics/Editor 文件 | 内存开销超标，不满足轻量化与小游戏包体/内存约束 |
| **升级与 ABI** | C ABI / `api_schema.json` 明确升至 v2，主版本协商拒绝旧插件；仅改约 15 核心文件即可完成主体统一 | 维持现有 C ABI，跨模块引用须显式转换 | 需改写全部 70+ Scene/Physics/Editor/Tests 文件，需重跑二维场景测试 | 破坏 `Variant` 32B 与 `CallableRef` 24B 全套静态断言和 C ABI |
| **撤回成本** | 按阶段恢复匹配的头、绑定及二进制 | 无撤回动作（债务持续累积） | 波及 70+ 文件，撤回成本极高 | 波及全反射与全场景，不可接受 |
| **长期维护** | 单一真相源（Foundation），符合 [architecture.md](../architecture.md) §5.1 依赖方向 | 永久维护两套同名异构结构，新人与 AI Probe 极易误用 | 与权威架构规格 [scene.md](../scene.md) 持续背离 | 违背定长 32B `Variant` 架构设计 |

---

## 4. 计划实验、反例、测试环境、数据归属与缺测处理

- **隔离原型与验证套件**：位于 [tests/entity_handle_compat/verify.py](../../tests/entity_handle_compat/verify.py) 与实测记录 [tests/entity_handle_compat/evidence.md](../../tests/entity_handle_compat/evidence.md)（临时构建隔离输出至 `C:/AA/.temp/NovaEngine/entity_handle_compat/`，不污染仓库）。
- **验证项（Native x64 + wasm32 双端，零 STL C++20）**：
  1. **静态布局与类型特征断言**：`sizeof`/`alignof`/`offsetof` 覆盖 `EntityHandle`(8B)、`EntityRef`(16B)、`CallableRef`(24B)、`VariantCompat`(32B，24B `Payload` union)，并断言 `is_trivially_copyable_v`、`is_trivially_destructible_v`、`is_standard_layout_v`。
  2. **无损转换正例**：覆盖 `index == 0` 首槽位、`index == UINT32_MAX` 最大槽位、`generation == 1` 与 `kMaxGeneration (0x00FFFFFFu)`、`typeTag == 1..255` 全边界在 Unified <-> Legacy Scene 与 Unified <-> Packed-Meta View 间 100% 逐位往返；覆盖 `index != 0` 句柄在 Unified <-> Legacy Reflection Semantic View 间无损往返并保留 `typeTag`。
  3. **哨兵值区分与必保反例**：
     - `Null()`（`raw == 0`）vs `Pack(0, 1, 1)`（有效 0 号槽位，`raw = 0x0100000100000000`）；
     - 畸形非零位模式（`raw = 0x7`、`gen = 0 & tag = 1`、`gen = 1 & tag = 0`）均返回 `IsNull() == false`、`IsValid() == false`、`IsMalformed() == true`，且转换桥返回 `MalformedHandle`；
     - Legacy Reflection 半零无效哨兵 `{0, 3}`、`{7, 0}` 被 `FromLegacyReflection` 显式拒收（`LegacyHalfZeroSentinel`），不复活为有效实体；
     - Legacy Reflection 溢出代次 `{7, 0x01000000u}`、`{7, UINT32_MAX}` 被显式拒收（`GenerationOverflow`）；
     - `Pack(0, 1, 1)` 转向 Legacy Reflection Semantic View 时被显式拒收（`ZeroIndexIncompatible`），必须走 Packed-Meta 视图；
     - `EntityRef` 半空组合（`{world!=0, Null}`、`{0, valid}`、`{world!=0, malformed}`）均返回 `IsMalformed() == true` 并被桥拒收（`PartialEntityRef`）。
  4. **24B `Variant` 契合与零泄漏**：在 32B `VariantCompat` 内反复在 `EntityHandle`（含 `index == 0`）、`CallableRef`（24B）、COW `String`（接入 Foundation `TrackedAllocator` 记账）与 `Nil` 间切换、拷贝、移动、自赋值与销毁，断言 `liveAllocations == 0 && liveBytes == 0` 零泄漏。
  5. **编译与双端一致性**：ADR-0012 源文本零 STL 扫描、公共头独立编译（`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`）、Native PE 导入表与 WASM 导入表纯净核验、Native/WASM 归一化 stdout 逐字节一致。
- **测试环境与缺测声明**：
  - 本机实测环境：Windows x64、MinGW GCC 15.1.0（Native x64）、Emscripten 3.1.41 + Node v26.8.1（wasm32）。
  - **缺测透明声明**：按侦察记录（Board #10 §2），本机 Windows x64 缺少原生 `libasan`/`libubsan`（MinGW 无 sanitizer 库、VS2022 仅安装 x86 ASan 且无 Windows LLVM Clang），故原型阶段原生 x64 ASan/UBSan 保持 **Blocked**，以 Foundation `TrackedAllocator` 确定性分配记账 + wasm32 对照执行提供内存零泄漏证据；后续在具备 Linux GCC 或 Windows LLVM/VS2022 x64 ASan 环境后补跑原生 sanitizer 回归。

---

## 5. 分歧、各方意见、未决项及下一次评审触发条件

| 编号 | 议题 / 分歧点 | 候选选项 | 建议倾向与影响 |
| :--- | :--- | :--- | :--- |
| **Q1** | `EntityHandle` 是否保留 `uint64_t raw = 0;` 默认成员初始化器？ | (1) 保留 `= 0`（默认声明即安全归零，C++20 union 需用 `Payload{}` 聚合零初始化）；(2) 去掉 `= 0` 以同时满足 `std::is_trivial_v`（但 `EntityHandle h;` 会留下未初始化垃圾值） | 建议选 **(1)**：已有原型实测 GCC 15.1.0 + Emscripten 3.1.41 在 `Variant::Payload` 中完全兼容 `= 0`，且避免现有 `EntityHandle h;` 出现未初始化 UB |
| **Q2** | `EntityRef` 成员名统一采用 Scene 口径还是保留别名访问器？ | (1) 成员名定为 `world` / `local`（与 [scene.md](../scene.md) 及 70+ 文件一致），过渡期可选提供只读 `WorldKeyValue()` / `LocalHandle()`；(2) 改名为 `worldKey` / `handle` | 建议选 **(1)**：修改量仅集中在 Reflection 6 个文件，避免波及 70+ Scene/Physics/Editor 文件 |
| **Q3** | `api_schema.json v2` 中 `EntityHandle` 默认值编码格式 | (1) 结构化对象 `{"index": u32, "generation": u32, "typeTag": u8}`；(2) 单字符串 `{"raw": "decimal_u64_string"}` | 建议选 **(1)** 可读性更强且规避 JS 53-bit Number 精度陷阱，由 `export_schema.py` 校验范围并拒绝 `generation > 0x00FFFFFFu` 或 `typeTag > 255` |

- **下一次评审触发条件**：
  1. 独立复核人（`verifier-3`）完成本 RFC 与 `tests/entity_handle_compat/` 原型的独立复核并确认无阻塞缺陷；
  2. 集成负责人确认 Q1–Q3 决议并排定迁移时间。

---

## 6. 结论、出处、受影响文档与后续工作

- **当前结论**　方案仍为 Draft。保留已落地的过渡修复，统一布局和 ABI 升版待决。
- **日期**：2026-12-15
- **出处与关联文档**：
  - 提案目录与模板：[docs/rfc/README.md](README.md)、[docs/rfc/TEMPLATE.md](TEMPLATE.md)
  - 架构与模块契约：[docs/architecture.md](../architecture.md)、[docs/scene.md](../scene.md)、[docs/scripting.md](../scripting.md)、[docs/foundation.md](../foundation.md)、[docs/roadmap.md](../roadmap.md)
  - 工程规范与验证：[docs/engineering/CPP_STYLE.md](../engineering/CPP_STYLE.md)、[docs/engineering/TESTING.md](../engineering/TESTING.md)
  - 决策登记册：[docs/adr/README.md](../adr/README.md)
  - 隔离原型与证据：[tests/entity_handle_compat/verify.py](../../tests/entity_handle_compat/verify.py)、[tests/entity_handle_compat/evidence.md](../../tests/entity_handle_compat/evidence.md)
- **审批通过后的后续 ADR 与任务**：
  - 登记新决策 `ADR-0015`（记录批准的统一 64-bit 位布局、C ABI v2 升级）；
  - 按 §3.1.4 分阶段安排共享值类型、绑定和消费者验证。
