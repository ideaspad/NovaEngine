# 脚本与反射的旧实现和迁移入口（Scripting & Reflection）

> **[ADR-0033](adr/0033-engine-library.md) 后续开发**　[语言接入](architecture/target/language.md)定义目标契约。下文 daScript、Nano、脚本状态块、热更迁移及旧 ABI 用于回归。首接 C# 与 CoreCLR，逻辑更新由语言运行时和游戏决定。公开面以[类型与 SDK](architecture/target/metadata.md)为准。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **实体底座**：[scene.md](./scene.md)<br>
> **职责边界**：建立引擎无关的反射中心与 Godot 式多语言插件架构，并将 `GaijinEntertainment/daScript` (`daslang`) 深度集成为高性能主脚本运行时候选。

按 [ADR-0030](adr/0030-pre-release-iteration.md)，正式发布前可以直接替换公开绑定、插件 ABI 和状态布局。修改契约时更新相应版本或摘要，从同一声明重新生成绑定，同步重编宿主、受影响的插件和静态脚本，重新导出工程。下文区分引擎契约迭代与同代运行时替换。后者仍须验证活动实例迁移、失败恢复和借用有效期。

---

## 1. 设计目标与双轨调用架构

Godot 最值得借鉴的不是 GDScript 语法，而是将脚本语言抽象为可替换模块的解耦架构；`daScript` 最核心的优势在于静态类型、零装箱 C++ 内存布局互操作与 AOT 原生编译。二者融合形成 **双轨调用架构**：

```text
Fast Path（60fps 高频热路径 — 零 Variant 装箱、零堆分配、原生布局）：
  daScript (.das) ──> 静态 Module Binding / PtrCall / ScriptLifecycleThunks ──> SceneWorld & ComponentPool

Dynamic Path（低频反射、跨语言、RmlUi DataModel、序列化、热重载、AI Probe）：
  任意脚本语言 / RmlUi / CLI / AI Probe ──> IScriptInstance / Variant(32B) / ClassDB(VariantCall) ──> SceneWorld
```

### 五条硬性隔离红线
1. `engine/foundation`、`engine/kernel`、`engine/scene`、`engine/scripting` 公共头文件**严禁 `#include "daScript/daScript.h"`**。
2. 脚本实例绑定 `WorldKey` 与资源管理器，内部只持有该作用域的 64-bit `EntityHandle` / `AssetHandle`，越界传递须补全所属域，**绝不把 `Entity* / Component* / Texture*` 裸指针长期交给脚本**。
3. **严禁每帧按字符串查方法**；实例化与热重载时缓存类型化 `ScriptLifecycleThunks`，未实现对应钩子的实例不入队调度。
4. 全部持久状态采用 **Host-Owned State**（宿主分配托管 `ScriptStateBlock`），通过 `CodeOfPolicies` 禁止玩法脚本定义隐式全局变量。
5. 接入 N 门语言全部围绕统一 `ClassDB / IScriptInstance` 中心交互，绝不维护 $N \times N$ 两两语言绑定。

---

## 2. 统一反射中心 `ClassDB` 与 `Variant`（32B）

[Godot ClassDB](https://github.com/godotengine/godot/blob/4.5-stable/core/object/class_db.cpp#L1726-L1815) 集中注册声明。建议以同一份类型和稳定字段声明约束字段 ID、类型、默认值及兼容行为。[源码桥](../engine/runtime_2d/script_bridge_das.cpp)可保留手写的通用访问器，但要核对其字段解释与生成绑定、UI 消费方一致。只在专项宿主中使用生成结果不能证明正式路径已采用该声明。

### 19 实施决定

**类型与字段登记**　沿用 [REF、VAL、CALL、GEN](../specs/002-m1/work.md) 和 [WIRE-07](../specs/009-industrial/work.md)。下列顺序用于实现和复核。§2.1、§2.2 的代码说明概念，编译以[实际类型声明](../engine/reflection/registry/type_info.hpp)和 [ClassDB](../engine/reflection/registry/class_db.hpp) 为准。

1. **装配并冻结。** 装配方在独立的 [ClassDB](../engine/reflection/registry/class_db.cpp) 中先登记枚举和被引用类型，再登记消费者。注册表持有驻留名称、连续类型表与枚举表，按 GUID 和名称各建哈希索引。注册时校验非零身份、重名、重复字段、精确类型、默认值和方法签名，深复制描述并预留空间，最后追加记录和两项索引。任一步失败销毁候选表。按同代声明完成[基线检查](../engine/reflection/registry/schema_export.cpp#L759)后 `Freeze`，只向同代消费者借出只读描述。重建时用所属表和 `Resolve` 复核代次、索引、地址，旧借用排空才释放旧表。
2. **生成并核对。** [导出器](../engine/reflection/registry/schema_export.cpp)按持久类型、稳定字段和签名排序，参数保留声明次序。由[规范化工具](../tools/binding_generator/export_schema.py)对规范 UTF-8 文本取 SHA-256，独立记录 API、项目配置和目标布局摘要。`ComputeSchemaHash` 的 64 位 FNV-1a 仅作快速对照。[生成器](../tools/binding_generator/generate.py)从该份 `api_schema.json` 生成 `engine_c_api.h`、`das_bindings.hpp` 和 `DAS_GAME_API.md`。在[构建器](../tools/project_builder/nova_builder/pipeline.py)的候选目录比对清单、生成物摘要和必需签名，全部通过才替换输出。
3. **接入脚本和 UI。** 两档脚本适配器及 [UI](ui.md) 在装配时用同一描述表解析 `(TypeGUID, stableFieldId)`、精确类型、默认值和访问权限，缓存本代访问入口。Runtime2D 的字段数组仅存字段 ID 和值，由所属程序限定状态类型。同一数组若会混入两个类型下同号字段，构建时拒绝。通用读写函数可手写，字段解释不得另抄。脚本只写授权字段，UI 按 Observe 绑定已提交值，业务映射由调用方提供。§6.2 同代热重载只允许增删显式可迁移字段，仍须核对当前宿主的必需签名和绑定。

**成本与复测**　现有注册对同类型 F 个字段逐对查重，最坏 O(F²)。GUID 哈希查找平均 O(1)，稳定字段查找最坏 O(F)，集中在装配期。逐步调用走已解析的类型化入口，不逐项查名称或构造动态参数。记录装配时间、注册表与候选峰值、逐步调用和分配次数。将[专项](../tests/wire07_generated_bindings/evidence.md)的乱序注册、删必需字段、同 ID 换型和旧生成头混入用在调用方工程，依次核对摘要不变或激活前拒绝、旧脚本可写、旧 UI 仍能显示和响应。专项宿主与正式导出包分列。

### 2.1 定长 `Variant` 内存布局

```cpp
namespace nova {

enum class VariantType : uint8_t {
    Nil = 0, Bool, Int64, Float64,
    Vec2, Vec3, Vec4, Quat, Color, Rect2,
    EntityHandle, AssetHandle, StringName,
    String, Array, Dictionary, Callable // 引用计数 / COW 指针，仍内联在 32B 内
};

// 跨语言 Callable 仅保存稳定句柄与方法 ID，绝不存裸函数指针
struct CallableRef { EntityRef target{}; uint32_t methodId = 0; uint32_t scriptSlot = 0; };

struct alignas(8) Variant {
    VariantType type = VariantType::Nil;
    uint8_t     reserved[7]{};
    union {
        bool        b;
        int64_t     i64;
        double      f64;
        float       vec4[4];       // 覆盖 Vec2/Vec3/Vec4/Quat/Rect2/Color (16B)
        uint64_t    handle64;      // 同一资产域的 AssetHandle 或同会话 StringName
        EntityRef   entity;        // 16B，包含世界代次
        CallableRef callable;      // 24B，scriptSlot 是带代次的实例槽标识
        void*       refCountedPtr; // COW String / Array / Dictionary
    } data{};
};
static_assert(sizeof(CallableRef) == 24);
static_assert(sizeof(Variant) == 32 && alignof(Variant) == 8);

} // namespace nova
```

这是宿主内部存储布局。生产实现按 tag 构造、复制、移动、销毁活动成员，引用类型复制时 retain、销毁时 release，移动源置 Nil，写时分离。拒绝容器引用环和超深嵌套。ABI 只借用不透明值，跨进程、存档、WASM 与 JS 边界按字段编码，禁止传递指针字节。64 位标识在 JSON 中统一用字符串，禁止经 JS Number 中转。

### 2.2 `ClassDB`：唯一元数据真相源 + 双 ID + 双通道

```cpp
namespace nova {

using TypeID     = uint32_t; // 运行期密集索引（高频查表、ComponentPool 索引）
using TypeGUID   = uint64_t; // 持久化稳定哈希（场景/Prefab 序列化、热重载、跨语言 ABI）
using PropertyID = uint32_t;
using MethodID   = uint32_t;
using SignalID   = uint32_t;

using VariantCallFn = Result<Variant>(*)(void* instance, Span<const Variant> args);
using PtrCallFn     = void(*)(void* instance, const void* const* rawArgs, void* rawRet);

enum class PropertyFlags : uint32_t {
    None = 0, Readable = 1u<<0, Writable = 1u<<1,
    Export = 1u<<2, Observe = 1u<<3, Transient = 1u<<4,
    Save = 1u<<5, Animatable = 1u<<7
};

struct PropertyHint { float minVal = 0, maxVal = 0, step = 0; StringName group; String tooltip; };

struct PropertyInfo {
    PropertyID    id = 0;
    uint64_t      stableFieldId = 0; // 持久字段标识（热重载与序列化用，严禁使用内存偏移！）
    StringName    name;
    VariantType   variantType = VariantType::Nil;
    TypeID        exactTypeId = 0;
    uint32_t      byteOffset  = UINT32_MAX; // 仅 C++ POD Fast Path
    PropertyFlags flags       = PropertyFlags::None;
    Variant       defaultValue;
    PropertyHint  hint;
    Result<Variant>(*getter)(const void*) = nullptr;
    Result<void>(*setter)(void*, const Variant&) = nullptr;
};

struct ParameterInfo { StringName name; VariantType variantType; TypeID exactTypeId; bool isMutableRef = false; };

struct MethodInfo {
    MethodID                   id = 0;
    StringName                 name;
    VariantType                returnType = VariantType::Nil;
    TypeID                     returnTypeId = 0;
    Array<ParameterInfo> parameters;
    bool                       hasSideEffects = true; // 供 daScript 准确标注 SideEffects
    VariantCallFn              variantCall = nullptr;
    PtrCallFn                  ptrCall     = nullptr;
};

struct SignalInfo { SignalID id = 0; StringName name; Array<ParameterInfo> payloadFields; };

struct TypeInfo {
    TypeID                    typeId = 0;
    TypeGUID                  typeGuid = 0;
    uint32_t                  schemaVersion = 1;
    StringName                name;
    uint32_t                  size = 0, alignment = 0;
    bool                      isTriviallyRelocatable = false;
    Array<PropertyInfo> properties;
    Array<MethodInfo>   methods;
    Array<SignalInfo>   signals;
};

class ClassDB {
public:
    Result<TypeID>      RegisterType(TypeInfo info);
    const TypeInfo*     FindById(TypeID id) const noexcept;
    const TypeInfo*     FindByGuid(TypeGUID guid) const noexcept;
    const TypeInfo*     FindByName(StringName name) const noexcept;
    Result<String> ExportApiSchemaJson() const; // 唯一真相源 -> 生成各语言绑定与 AI 文档
};

} // namespace nova
```

**一次注册，多端生成（`tools/binding_generator/`）**：采用显式 C++ 注册生成 `generated/api_schema.json`，再经轻量脚本自动产出 `bindings/das/`、`bindings/c/engine_c_api.h`、`docs/DAS_GAME_API.md`（可按需扩 Clang LibTooling 与 `bindings/csharp/`、`bindings/lua/`）。

---

### 2.3 字段身份与独立用途

`TypeGUID` 与类型内非零 64 位 `stableFieldId` 组成字段身份。声明清单连同删除记录入版本管理。同代改名保留 ID，删除留墓碑，类型或字段 ID 冲突时拒绝生成。破坏性迭代可以重排字段和重建清单，须同时更新所有引用并使旧生成物、缓存和快照失效。反射索引、字段偏移和显示名不得出现在持久键里。跨端生成物用持久类型标识描述精确类型，运行时才映射为 TypeID。

| 属性 | 消费者和限制 |
| --- | --- |
| Export、Observe | 命令行工具和 UI/Probe 分别读取授权字段。只读观察不授予持久化或修改权限 |
| Save、Transient | 序列化与热重载白名单属性（`Transient` 与 `Save` 互斥声明时报错）；现阶段玩家存档系统已按 [ADR-0016](./adr/0016-drop-save.md) 移出，仅保留热重载与回滚状态集校验 |
| Animatable | [动画](./animation.md)绑定需同时可写并声明时钟域和混合规则。不能把表现值写进权威字段 |

例如得分标 Observe 可供界面与诊断观察。仅修改字段的展示提示不改变状态布局摘要。生成器分别校验各消费模块的字段白名单和拒绝样例。

## 3. Godot 式多语言脚本架构与四概念严格分离

| 运行时概念 | 精确职责 | 严禁混淆 |
| :--- | :--- | :--- |
| **`ScriptAsset`** | 脚本代码资产（`AssetGUID`、`res://` 路径、源码/元数据） | 不持有运行状态或 Context |
| **`ScriptProgram`** | 源码编译、静态查表或程序恢复得到的不可变版本（`ProgramVersion`、`ScriptStateLayout`、函数签名） | 不可在旧版本运行中覆写 |
| **`IScriptInstance`** | 挂载于单个 `EntityHandle` 的实例，指向宿主 `ScriptStateBlock` | 不独占 `das::Context` |
| **`ScriptContext`** | 执行某 `ProgramVersion` 的运行环境。解释器绑定栈、临时堆与函数，静态档持有宿主适配状态 | 解释器的 `SimFunction*` 仅在对应 Context 和版本内有效，静态档不依赖该指针 |

```cpp
namespace nova::scripting {

using LanguageID     = uint16_t;
using ProgramVersion = uint64_t;

// 三种不可互换的已校验输入，由包加载器构造。载荷由候选程序持有至解析完成。
struct StaticProgramRef { ProgramId programId; Digest programHash; };
using ScriptProgramInput = Choice<ScriptSource, StaticProgramRef, VerifiedProgramBlob>;

struct LanguageCapabilities {
    bool compileSource = false, resolveStatic = false, restoreProgram = false;
    bool staticTyping = false, hotReload = false, stateMigration = false;
    bool nativeAOT = false, standaloneAOT = false, debugging = false, multithreaded = false;
};

struct ScriptDiagnostic {
    enum class Severity : uint8_t { Info, Warning, Error };
    Severity severity = Severity::Error;
    String file, code, message;
    uint32_t line = 0, column = 0;
};

struct CompileResult {
    bool success = false;
    Shared<ScriptProgram> program;
    Array<ScriptDiagnostic> diagnostics;
    double compileTimeMs = 0.0;
};

enum LifecycleBits : uint32_t {
    LC_None = 0, LC_Awake = 1u<<0, LC_Start = 1u<<1, LC_FixedUpdate = 1u<<2,
    LC_Update = 1u<<3, LC_CollisionEnter = 1u<<4, LC_Destroy = 1u<<5,
    LC_BeforeReload = 1u<<6, LC_AfterReload = 1u<<7
};

struct ScriptLifecycleThunks {
    uint32_t mask = LC_None;
    void (*onAwake)(void* state, void* ctx, EntityHandle owner) = nullptr;
    void (*onStart)(void* state, void* ctx, EntityHandle owner) = nullptr;
    void (*onFixedUpdate)(void* state, void* ctx, EntityHandle owner, float dt) = nullptr;
    void (*onUpdate)(void* state, void* ctx, EntityHandle owner, float dt) = nullptr;
    void (*onCollisionEnter)(void* state, void* ctx, EntityHandle owner, EntityHandle other) = nullptr;
    void (*onDestroy)(void* state, void* ctx, EntityHandle owner) = nullptr;
    void (*onBeforeReload)(void* state, void* ctx, EntityHandle owner) = nullptr;
    void (*onAfterReload)(void* state, void* ctx, EntityHandle owner) = nullptr;
};

class IScriptLanguage {
public:
    virtual ~IScriptLanguage() = default;
    virtual LanguageID           Id() const = 0;
    virtual StringView     Name() const = 0;
    virtual StringView     Extension() const = 0;
    virtual LanguageCapabilities Capabilities() const = 0;
    virtual Result<void>         Initialize(ScriptHostServices& services) = 0;
    virtual void                 Shutdown() = 0;
    virtual Result<Shared<ScriptProgram>> LoadProgram(
        const ScriptProgramInput& input, const ProgramLoadOptions& opts) = 0;
    virtual CompileResult        Compile(const ScriptSource& src, const CompileOptions& opts) = 0;
    virtual Array<ScriptDiagnostic> CompileCheck(const ScriptSource& src) = 0;
    virtual Result<Unique<IScriptInstance>> Instantiate(
        Shared<ScriptProgram> program, EntityHandle owner, WorldKey worldKey) = 0;
};

class IScriptInstance {
public:
    virtual ~IScriptInstance() = default;
    virtual EntityHandle                   Owner() const = 0;
    virtual Shared<ScriptProgram> Program() const = 0;
    virtual const ScriptLifecycleThunks&   Thunks() const = 0;
    virtual void*                          StateMemory() noexcept = 0;
    virtual void*                          ExecutionContext() noexcept = 0;
    virtual Result<Variant> GetProperty(PropertyID id) const = 0;
    virtual Result<void>    SetProperty(PropertyID id, const Variant& val) = 0;
    virtual Result<Variant> CallMethod(MethodID id, Span<const Variant> args) = 0;
    virtual Result<void>    SnapshotState(StateWriter& writer) const = 0;
    virtual Result<void>    RestoreState(StateReader& reader) = 0;
};

class ScriptServer {
public:
    Result<void>     RegisterLanguage(Unique<IScriptLanguage> lang);
    IScriptLanguage* FindByExtension(StringView ext) const noexcept;
    Result<Shared<ScriptProgram>> LoadAsset(const ScriptAsset& asset, const ProgramLoadOptions& opts);
    CompileResult    CompileAsset(const ScriptAsset& asset, const CompileOptions& opts);
    Result<void>     RequestHotReload(AssetHandle<ScriptAsset> asset, String newSource);
    Result<void>     CommitPendingReloadsAtTickBoundary(SceneWorld& world);
};

} // namespace nova::scripting
```

**入口分派。** `ScriptServer::LoadAsset` 按[清单](./asset.md)判定唯一输入。先核对目标、来源、API 摘要和能力，再由 `LoadProgram` 分派。源码分支调用 Compile，静态分支只查壳内表，序列化分支接受已验证的目标程序。每条路径成功后都交给同一个 Instantiate。能力集合可支持多种表示，单次请求只能采用一种。命中未知程序、错误格式或不支持入口必须返回原因，不能猜文件格式后重试别的入口。

`staticTyping` 表示语言类型系统，`nativeAOT` 表示执行方式，都不授权接收新程序。Compile、CompileCheck 和源码热更在无编译能力时返回结构化 Unsupported 诊断，空诊断不能代表未执行。声明可装入新程序，也不自动取得活动实例迁移能力。L1/L2 的准备阶段必须同时检查更新能力和状态迁移协议。


### 20 实施决定

**脚本宿主与快照**　[FIX-02](../specs/009-industrial/work.md) 由调用方持有 [IScriptHost2D](../engine/runtime_2d/runtime2d_types.hpp) 实现，[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 从装配到停止派发期间借用它。宿主持有程序、执行环境和字段。每步只借用输入及候选输出，界面只能观察已提交快照。按以下次序改造正式路径，§6.2 定义多程序事务的完整边界。

| 落点 | 操作与失败边界 |
| --- | --- |
| [Web 装配](../templates/web/runtime2d_main.cpp.tmpl) | 核对声明、程序、绑定和实际执行档。解释档由[源码桥](../engine/runtime_2d/script_bridge_das.cpp)编译、模拟并缓存必需的 `on_step` 与可选的 `on_reset`，入口随 Context 退休。静态档由[离线工具](../tools/project_builder/nova_builder/web_runtime.py)生成并链接 Nano，按壳内程序身份调用。`LoadSource` 在静态桥仅确认初始化，不能据此认定新源码已生效。动态重载返回 `UnsupportedPlatform`，不切换到解释器。 |
| 字段读写 | 宿主及快照各存至多 16 个 `ScriptFieldKV`，每项为 64 位 ID 和有符号 64 位值。读写线性扫描有效前缀，缺项读取默认值，先覆盖已有键，再判断能否追加。源码桥在候选上记录溢出，[静态模块](../templates/web/runtime2d_nano_aot_module.das)以计数 17 标记失败，[静态桥](../templates/web/runtime2d_nano_aot_host.cpp.tmpl)在复制前拦截。禁止以 17 作访问长度。导入先检查计数、重复键与布局，超限返回 `OutOfCapacity`，不得截断。 |
| 固定步与重置 | 步进复制已发布字段，重置从空候选执行。先取得可恢复的旧快照，依次检查脚本执行、字段导出、玩法、场景及该操作要求的 UI 绑定。全部通过才发布字段、玩法状态、时钟和事件并消费输入。脚本失败丢弃输出。下游拒绝时用 `RestoreFixedStepState` 或重置前备份恢复宿主及世界，保留原始诊断。备份或导出失败即中止，恢复失败停止派发并报告两处错误，禁止以新旧混合状态继续。 |
| 解释档热重载 | [ReloadSession](../engine/scripting/reload/reload_session.hpp)按依赖闭包准备候选，按稳定键迁移、校验签名并重绑事件和 UI。N 步结束后复核 WorldKey、原版本与在途借用，全部通过才一次发布，N+1 首次执行。失败释放候选，继续旧程序。当前 Web 入口直接调用 `TryReload`，`CompileAndSwap` 成功即替换 Context，接入时须在隔离宿主准备候选，保留旧程序至联合提交。静态档按整包替换单验。 |

**成本与反例**　每次读写至多比较 16 项，每份字段有效载荷上限 256 B，计数、输出、世界快照和 Context 另计。步进不扩容，记录双版本峰值、迁移停顿和首个失败步。两档分别填满再覆盖末项，随后在同一步改旧值、请求换关、写第 17 个新键。另测重置超限、导入 17 项、末项导出失败、玩法或场景拒绝。失败须保留旧字段、关卡、分数、时钟及待消费输入，纠正后恰好推进一次。解释档再测最后一个实例迁移失败和合法重载，静态档核对拒绝后原程序下一步可用。

---

## 4. 类 GDExtension 纯 C ABI 扩展层（`engine/extension/`）

[扩展宿主](../engine/extension/nova_extension.c)签发新令牌会替换活动令牌。撤销候选登记无法恢复被替换的令牌。同一 ABI 下替换活动实例须先隔离候选，核对失败后原实例仍能调用和销毁。参考 [Godot 扩展生命周期](https://github.com/godotengine/godot/blob/4.5-stable/core/extension/gdextension.cpp#L692-L709)。

```c
#include <stdint.h>
// 纯 C99 接口，屏蔽 C++ 编译器 ABI 差异，同时支持桌面动态加载与移动/小游戏静态注册
#define NOVA_EXT_ABI_MAJOR 1
#define NOVA_EXT_ABI_MINOR 0

typedef void (*NovaProcFn)(void);
typedef NovaProcFn (*NovaGetProcAddressFn)(const char* proc_name);

typedef struct NovaExtensionInitInfo {
    uint32_t             struct_size;
    uint32_t             abi_major;
    uint32_t             abi_minor;
    NovaGetProcAddressFn get_proc_address;
    void*                library_token;
} NovaExtensionInitInfo;

typedef int32_t (*NovaExtensionEntryFn)(const NovaExtensionInitInfo* init_info);
```
- **现行版本协商**　先检查 `struct_size` 覆盖所需前缀、主版本相同、宿主次版本不低于插件所需。逐项查询函数，必需项缺失则拒载，可选项返回能力缺失。每个函数名有唯一 C 原型，按原型还原后调用，尤其要在 wasm32 验证签名。入口导出使用 C linkage 和约定的目标调用约定。
- **最小函数表**：`nova_language_register_v1` 提交带长度的静态表（create / destroy / call / get / set / snapshot / restore），`nova_value_clone_v1`、`nova_value_release_v1` 管理不透明值，`nova_report_error_v1` 复制诊断。语言对象由创建方释放，UTF-8 以指针和字节数借用至返回。状态码用 `int32_t`，禁跨界传 STL、异常、C++ bool 或所有权不明的内存。卸载须先撤销实例、任务、函数表与作用域。
- **E02**：独立 C99 Mock 仅包含生成头，实际注册、挂实例、调用、属性往返、快照、销毁和卸载。拒绝短结构、不同主版本、缺函数和已失效的库令牌。静态注册与动态加载都使用同一套协商规则。
- **桌面端动态加载**：`ExtensionManager` 动态加载 `.dll / .so / .dylib`；
- **iOS / 微信小游戏 / 鸿蒙**：通过编译期宏 `NOVA_REGISTER_STATIC_EXTENSION(entry_fn)` 静态注册，复用静态入口协议，逐目标验证调用约定；
- **语言与扩展入口**。daScript (`.das`) 采用内建适配，Native Extension 使用 C ABI。Lua、C#、TypeScript 与沙盒 WASM 均通过统一语言接口接入。

### 21 实施决定

**版本和令牌有效期表**　[PRD-004](product/PRD.md) 的插件边界沿用 [C99 v1.0 头](../engine/extension/nova_extension_api.h)。§5 的 daScript 私有桥独立于 C 扩展，解释档、Nano 和静态/动态 C 插件分别验证。按 [SUST-03](../specs/009-industrial/work.md)、[ADR-0024](adr/0024-four-platform-delivery.md) 和[兼容矩阵](engineering/COMPATIBILITY.md)记录 Windows、Android、iOS、Web 四平台实际版本组合（Web 与 iOS 使用静态注册，Windows/Android 分别验证适用链接/加载形态）。本章其余非四平台或扩展语言描述保留协议设计。

| 对象 | 所有者、布局与有效期 |
| --- | --- |
| 初始化和语言表 | 按目标头的两个 `REQUIRED_SIZE` 检查前缀，初始化覆盖至 `library_token`，语言表覆盖至 `restore`。同主版且宿主次版满足要求，逐项验证七个必需回调。宿主仅复制双方都认识的前缀、名称和扩展名。函数地址和 `user_data` 借自对应库，必须活到最后一次销毁返回。 |
| 值和分配 | UTF-8 按长度借至调用返回。现有 `nova_value_clone_v1` 浅复制描述，`release` 清空描述，字符串跨调用留存须在借用期内复制字节。实例由原创建方销毁，分配由原宿主和所属域归还。只在对应代持有表指针，跨线程任务和回调须先排空。 |
| 宿主和令牌 | 每个宿主只有一个活动令牌。校验宿主、令牌身份、活动地址和代次。对同一宿主再次 `IssueToken` 当场替换旧令牌。令牌存放在独立稳定地址，撤销后等所有借用退出才回收，禁止旧引用尚存时复用地址。 |

**同一 ABI 内替换宿主实例**　以下代次属于活动宿主和令牌。若改动必需前缀或函数原型，更新可在调用前核验的 ABI 身份，重编并验证整套产物。主次版本和表长相同也可能有字段重排，装配时还须核对目标布局和签名摘要。新宿主拒绝不匹配的插件，无需同时支持两套表。

1. 同代登记沿用 [InvokeEntry](../engine/extension/nova_extension.c) 的登记序号和分配槽快照。入口失败撤销本次新增记录，保留首错。此机制无法恢复被替换的令牌或已释放的旧对象，候选不得修改旧实例、归还旧分配或撤销旧登记。
2. 替换宿主实例时先建独立候选宿主和令牌，完成协商、登记、创建及恢复。不得在活动宿主签发候选令牌，禁止按字节复制宿主，表中指针指向各自的名称缓冲区。失败按反序销毁候选、归还分配、撤销登记和令牌。旧宿主、令牌、对象和分配保持原状。
3. 成功时停止旧代新派发，排空在途调用，复核基线并在步间一次交换活动宿主引用。旧代只准清理，使用原表和仍有效的原令牌销毁实例、归还分配，撤销登记后再撤销令牌，最后释放库和宿主。任何清理未完成都须保留所需资源并报错，不得重复发布。

**成本与反例**　每宿主固定 8 个语言槽、64 个分配槽。登记和释放分别线性扫描对应表，入口快照和失败清理有界，另计候选共存的实例、分配字节和排空时间。按[扩展测试](../engine/extension/tests/test_extension_main.cpp)分别注入短前缀、错主版、缺回调、登记并分配后拒绝、末实例恢复失败和容量耗尽。失败后实际调用并销毁旧实例，核对旧域余额。另起一轮成功换代，验证只切换一次、旧令牌被拒、跨域释放不扣账、正常卸载后余额归零。

---

## 5. `daScript` (`daslang`) 深度集成规范

[Daslang AOT](https://daslang.io/doc/reference/tutorials/integration_c_09_aot.html) 区分生成、链接与实际执行。[源码桥](../engine/runtime_2d/script_bridge_das.cpp)与[静态档](../templates/web/runtime2d_nano_aot_module.das)共同遵守 16 个字段上限，须区分覆盖已有项和写入第 17 个新项。静态档不承诺动态重载。 两档对超限和下游拒绝都须保留旧状态。检查实际执行方式与已提交的快照，不能仅按导出配置判断。

### 5.1 锁定版本与官方 CMake / C++ 嵌入主干

[ADR-0012](adr/0012-stl-boundary.md) 允许 daScript 内部使用 STL。Nova 生成的宿主绑定保持自有类型，供应商编译器生成的运行时内部代码留在私有目标。接口只暴露函数表、受控借用和不透明句柄。宿主按错误码判断能否提交，异常在依赖一侧收束。工具链、解释器、Nano 和恢复壳分别记录实际依赖与体积。
- P0-1 的候选基线为 [daScript 0.6.6 提交 `886801f9d006a878deb83de86f73f02545459338`](https://github.com/GaijinEntertainment/daScript/blob/886801f9d006a878deb83de86f73f02545459338/CMakeLists.txt)。[双端专项](../tests/dascript_aot/evidence.md)已构建解释器与 Standalone AOT，交付验收见 §7。工具、头文件、生成物和运行库必须来自同一提交及补丁集，记录 CMake 缓存、编译命令和链接图。
- 显式设 `-DDAS_LLVM_DISABLED=ON`。关闭 Flex/Bison 重新生成只改变构建步骤，已生成的解析器也可能被链接。证明去掉源码前端要查最终链接依赖和运行时调用，不能只看 `DAS_FLEX_BISON_DISABLED`。
- 示例以 **`options gen2`** 和花括号语法为候选，在锁定版本实编示例后生成 SDK；
- 利用官方 `FunctionAnnotation` / `StructureAnnotation` 在不修改语言编译器的前提下实现 `[behaviour]`、`[export]`、`[observe]`、`[range]`、`[group]`、`[start]`、`[fixed_update]`、`[update]`、`[on_collision]`、`[on_destroy]`、`[signal]`。

### 5.2 Host-Owned State（宿主拥有持久状态）与 `Context` 池化

```cpp
struct StateFieldSchema {
    uint64_t    stableFieldId = 0;
    StringName  name;
    VariantType variantType;
    TypeGUID    exactTypeGuid = 0;
    uint64_t    valueSchemaHash = 0; // 值的规范类型描述，含嵌套字段
    uint32_t    offset = 0, size = 0, alignment = 1;
    bool        isExport = false, isObserve = false;
    Variant     defaultValue;
};

struct ScriptStateLayout {
    TypeGUID                      typeGuid = 0;
    uint64_t                      schemaHash = 0; // 逻辑字段集
    uint64_t                      targetLayoutHash = 0; // 目标 ABI 与内存布局
    uint32_t                      size = 0, alignment = 8;
    Array<StateFieldSchema> fields;
    void (*constructDefault)(void* dst) = nullptr;
    void (*destruct)(void* dst) = nullptr;
};

struct ScriptStateBlock { const ScriptStateLayout* layout = nullptr; void* memory = nullptr; EntityHandle owner{}; };
```
**迁移先核对逻辑类型，再按两端各自布局读写。** 生成器按 §2.3 导出字段身份和类型描述，记录整数宽度与符号、向量形状、枚举或资产类型、嵌套值字段及默认值。逻辑摘要按稳定键排序，布局摘要另计目标 ABI、总大小、对齐、偏移和存储宽度。摘要用于快速筛查，迁移时仍逐项比较。对每个布局验证对齐为非零二次幂、区间对齐、无重叠、`offset ≤ totalSize` 且 `size ≤ totalSize − offset`。由两端生成代码核对实际大小与偏移。

例如得分的 ID 为 7，类型为 i32。V2 在它之前加入默认值为 1 的乘数后，得分从偏移 0 移至 4。V1 得分 37，V2 必须得到乘数 1、得分 37。将得分改为 u32 时即使 Variant 类别与字段字节数相同，L2 也必须拒绝。跨目标只传规范字段值，实体与资产引用按所属域重映射。运行中的 HostState、回放和存档各自选取字段集。

- **POD 状态边界**：持久状态只允许标量、数学结构、`EntityHandle`、`AssetHandle` 与已验证 POD；**严禁对含脚本字符串/动态数组的非平凡类型直接 `memcpy`**（非平凡类型须提供显式构造、深拷贝和析构协议）；
- **`Context` 分配策略**：单线程按 **`World + ProgramVersion` 共享一个 `das::Context`**（单线程极简、兼容 Web/小游戏）；多线程采用 **`WorldKey + ProgramVersion + WorkerThread` 独占 Context**，严禁“每实体一 Context”。

### 5.3 原生绑定与 `das::CodeOfPolicies` 护栏
- **绑定铁律**：数学值类型按原生值传递、`Transform2D` 短借用直写、批量扫描使用带查询条件的分段借用；所有修改外部状态/发事件/读输入的 `addExtern` 函数必须如实标注 `SideEffects::modifyExternal / accessExternal`，严禁错标 `SideEffects::none`；
- **候选策略值（按锁定版本字段及单位验证）**：`no_unsafe = true`、`no_global_variables = true`、`no_init = true`、`stack = 64 KiB`、`max_heap_allocated = 4 MiB`、`max_string_heap_allocated = 512 KiB`（声明：这是开发与 AI 护栏，非 OS 级恶意代码沙箱）。

按[候选版本策略声明](https://github.com/GaijinEntertainment/daScript/blob/886801f9d006a878deb83de86f73f02545459338/include/daScript/simulate/code_of_policies.h)区分 `no_init` 与 `no_init_check`。前者禁止脚本初始化器，后者跳过模块初始化检查，保持 false。用含可变全局、依赖模块内初始化器、违规借用和超限分配的最小输入逐一核对编译期及运行期行为，另测 `no_global_variables_at_all` 对依赖和常量的影响。默认值和字段存在性不能证明限制生效。超限若终止进程，记为隔离失败。静态路径在生成前执行同一套检查，宿主侧的权限、生命周期与配额检查仍保留。

### 5.4 Behaviour 与批量处理示意（拟议的引擎注解与绑定，尚未编译）

```das
options gen2
require nova_core
require nova_scene
require nova_input

[behaviour]
struct PlayerController {
    [export, range(50.0, 1000.0)] speed : float = 300.0
    [observe]                     score : int = 0
}

[start]
def on_start(var self : PlayerController; entity : EntityHandle) {
    set_position_2d(entity, float2(360.0, 1100.0))
}

[fixed_update]
def on_fixed_update(var self : PlayerController; entity : EntityHandle; dt : float) {
    var tr = get_transform_2d(entity)
    if (tr != null) {
        tr.localPosition.x += input_axis("horizontal") * self.speed * dt
        mark_dirty(entity, DirtyFlag.TransformDirty)
    }
}

[on_collision]
def on_collision_enter(var self : PlayerController; entity : EntityHandle; other : EntityHandle) {
    if (entity_has_tag(other, "enemy")) {
        world_destroy_deferred(other)
        self.score += 10
        emit_signal_score_changed(entity, self.score)
    }
}

// E02 单体组在每个目标上挂此行为。下方批量组使用同一目标集合。
[behaviour]
struct SingleRotator { [export] omega : float = 1.5 }

[fixed_update]
def on_fixed_update(var self : SingleRotator; entity : EntityHandle; dt : float) {
    rotate_swarm_member(entity, self.omega * dt)
}

// 批量组只挂一个驱动，循环和数值更新在脚本内执行
[behaviour]
struct SwarmRotator { [export] omega : float = 1.5 }

[fixed_update]
def on_fixed_update(var self : SwarmRotator; entity : EntityHandle; dt : float) {
    let da = self.omega * dt
    for chunk in borrow_swarm_chunks() {
        for tr in chunk {
            tr.localRotation += da
        }
    }
    // 写借用结束后按同一规则标记 TransformDirty
}
```

---

### 5.5 E02 如何拆开调用开销与数据访问开销

**分别做两组实验。** 单体与批量改变调度和访问方式，静态直调、PtrCall 与 VariantCall 改变宿主入口。不应把两种收益都归到脚本语言上。

1. **调度与遍历。** 每步只更新带 Swarm 标记且有 Transform2D 的目标。按相同稳定顺序选 N 个对象，固定初值、速度和 dt。上例先隔离旋转，正式吞吐对照须加入相同的移动公式、边界规则与脏传播。单体组有 N 个实例、N 次脚本回调。批量组有一个驱动、一次脚本入口和按实际连续区间计数的分段借用。借用只活到本段结束，期间禁止结构变更和重入。逐项确认循环中的算术在指定路径执行。C++ System 同题。
2. **宿主入口。** 在单体与批量调度下各做三格。脚本对每个目标恰好调用一次相同的类型化更新操作，分别经静态绑定、PtrCall、VariantCall 到达同一实现，输入、返回值、校验和脏标记相同。这里批量组仍有 N 次脚本到宿主的调用。另测空操作与参数封送。保留原始耗时，不用两次测量的差值代替真实端到端数据。
3. **辨别假加速。** 每种运行档在 1K、10K、20K、50K 统计双方向调用数、借用段数、遍历数、临时分配、每步耗时与每秒吞吐。插入无标记对象、删除重插、空查询与最后一段不足整块的样本。对齐逐实体状态、脏集合与可见数后再比时间。若批量 API 暗中每项回调脚本，归入逐项回调组。无法支持某通道时标出缺失组合和原因。

## 6. 类型化 Signal、事务式热重载与发布管线

### 6.1 类型化 Signal
`SignalConnection { EntityHandle sender; EntityHandle receiver; SignalID signalId; MethodID methodId; uint32_t scriptSlot; uint32_t slotGeneration; }` —— 绝不存裸函数指针，实体销毁自动解绑，同 World 内派发。热更按拥有者类型、稳定方法名与参数/返回类型签名重新解析，禁止按旧运行时索引重绑。实例槽带代次，移除重挂不得复用旧连接。

### 6.2 事务式热重载（Transactional Hot Reload）
解释档开发壳的热重载以同代宿主和绑定为前提。下表 V1、V2 是同一 World 中的活动程序与候选程序。事务覆盖依赖闭包中的程序、所有相关实例、信号、数据模型与补丁文件。跨世界共享的不可变程序按版本留存，不能覆盖其他世界。L1 覆盖单程序逻辑变更，L2 覆盖多文件及字段迁移。

| 阶段 | 操作 | 失败处理 |
| --- | --- | --- |
| 准备 | 锁定基线版本与 WorldKey，补丁写入内存覆盖层，独立编译受影响脚本、解析 RML/RCSS、检查配置白名单与依赖 | 编译错误返回文件、位置和原因，运行态及磁盘无变化 |
| 快照 | 在 [tick 间隙](./scene.md) 重新检查基线与借用计数。复制全部持久字段、连接、输入焦点等必要状态，V1 保持可恢复 | 基线已变、作用域过期或新旧版本并存超预算则放弃 |
| 构造候选 | V2 按默认值构造，逐个匹配 `(TypeGUID, stableFieldId, exactType)`。同类型字段复制，新增取默认，删除记明细。另建 Context、Thunks、DataModel 和连接表，验证所有必需引用 | ID 冲突、同 ID 换类型、缺方法、DOM 绑定失效或第 k 个实例迁移失败均销毁整批候选 |
| 发布 | 全部成功后一次替换 World 的版本根，记录 N+1 生效和内容哈希。旧引用归零后按旧布局析构，旧 GPU 资源按提交令牌退休 | 发布只允许无失败指针交换。发布后运行故障独立报错，不伪称已回滚 |

`on_before_reload` 只能读 V1 快照，`on_after_reload` 在候选态运行且只可写候选状态。两者均禁止改世界、发信号、写文件、访问 SDK 或执行嵌套热更。绑定层拦截违规并使事务失败。字段 ID 以 §2.3 的清单为准。首次登记可用名称哈希提议新 ID，写入后不得随改名重算。删除保留墓碑，禁止复用。L1 要求逻辑字段不变，L2 允许明确的增删。识别为改名时保留原 ID，按 L3 验证，不静默丢弃旧值。

**换版本时还有待派发的事件。** 在 N 的指纹发布后，预检已经归并的事件、尚未执行的结构命令、信号接收者和已排队的玩法动作。保留原目标步、顺序、值载荷、接收槽及代次，按稳定签名解析到候选版本。不得保留旧 Context 地址，也不得重做 UI 命中或按新订阅表广播旧事件。存活目标缺兼容签名则拒绝整个迁移。已销毁目标照 [Scene §4](./scene.md) 处理。来自旧程序的异步回调另按版本和作用域失效，不能冒充已入队的模拟事实。

**边界用例。** N 结束时得分 10，有一个待派发的计分事件。V1 每次加 10，V2 加 20。成功迁移后 N+1 得 30，拒绝迁移则得 20。两次都应只派发一次，N 的指纹不变。再测同帧连跑两步、两步之间隔多个零步帧和录制后回放。整世界换包会更换 WorldKey，旧局事件不得迁入。

**回滚测试**在最后一个实例、信号重绑和 UI 重绑处分别注入错误，比较版本号、完整权威指纹、事件序列、订阅数和旧 UI 的下一次点击。连续成功/失败交替后检查 Context 与活动分配回到预期值。
- **分级**：开发档覆盖 **L1（逻辑改动）+ L2（字段增删 + 回滚）**。**L3（字段改名 `[field_id]` / 显式类型转换）**需要显式迁移协议。**L5（保留运行中协程栈）明确不承诺**。

### 6.3 脚本发布路径与能力验证

把“接收新程序”“设备编译源码”“复用旧实例状态”“静态原生执行”分开测试。它们可在不同构建中组合，任意一项通过都不能推出其他项。

| 路径 | 设备收到的入口 | 验证内容 | 不能据此推出的结论 |
| --- | --- | --- | --- |
| 源码解释器 | `.das` 和依赖 | P0-1 及 E09 主路径。用允许的宿主 API 编译构建后才编写的 B | 无需目标端前端 |
| Hybrid AOT | 已编译函数与可编译源码 | 检查逐函数实际执行模式、改变上游函数后的调用链和旧函数失效 | 全部调用都走 AOT 或可移除解释器 |
| Standalone AOT + Nano | 壳内静态函数表 | P0-1 独立主项。测真实绑定、布局、体积和启动时间 | 可以加载任意新增脚本 |
| 序列化 Program（研究项） | 随目标工具链生成的程序数据 | 测能否保持 E09 语义，量化恢复、绑定与 simulate 的成本 | Nano 能读该格式、可以移除前端、可跨版本或跨位宽通用 |

**Standalone 验证边界。** 按 [Nano 上游说明](https://github.com/GaijinEntertainment/daScript/blob/886801f9d006a878deb83de86f73f02545459338/nano/README.md) 使用宿主工具 `daslang utils/aot/main.das -- -ctx my_script.das generated/` 生成 C++，再用目标工具链编译生成物和 Nano。上游包含需要完整运行时的反例。绑定验证用真实宿主绑定、结构体、状态读写和回调编译同一个小玩法，分别检查链接图与逐步输出。只跑纯数学样例无法证明实体 API 可用。

[Nano 构建说明](https://github.com/GaijinEntertainment/daScript/blob/886801f9d006a878deb83de86f73f02545459338/nano/ARCHITECTURE.md)要求 `nano/include` 在普通 `include` 前。宿主编译器、完整库壳和 Nano 壳各自使用独立构建目标与对象目录。用头文件包含跟踪确认实际选中的 Context 定义，核对链接图和导出符号。加入误用完整库头或引入不支持模块的反例，确认构建检查能识别污染。

Nano 不提供 Program 序列化器。它走生成的静态函数表与 HostState 适配器，不假设存在编译器、模块注册、`das::Context` 或 `SimFunction*`。清单绑定 `programId + apiSchemaHash + programHash`，仅可选择壳中已链接的程序。源码编译、源码热更与任意脚本 Bundle 在此档返回不支持。若宿主绑定必须依赖完整库，分别记录“完整库 Standalone”和“Nano 失败”，不得混报。

#### 6.3.1 静态与动态路径共用绑定

以同一份 `api_schema.json` 生成运行时注册、静态可链接的宿主入口及目标布局断言。动态注册走编译期类型检查和运行时解析，静态生成物直接调用同一组宿主操作。HostState 内不存 Context 或虚表地址。对照同一个“读轴 → 更新 Transform → 发事件 → 修改得分”样例，保留调用参数、字段前后值与事件序列。

若 Nano 链接失败，先定位第一个必须引入完整运行库的符号。分别检查生成代码的头文件、注解辅助函数、模块初始化、字符串和容器依赖。可尝试将**编译期元数据生成**留在宿主工具，将运行时必要的类型化操作生成显式入口。重测时必须恢复原来的实体访问、回调和字段集，删掉失败绑定的最小程序仅用于定位。

#### 6.3.2 离线程序序列化实验

**完整库与独立读取端的能力边界。** [在线教程](https://daslang.io/doc/reference/tutorials/integration_cpp_14_serialization.html)使用 `program->serialize`。[候选提交的 C++ 示例](https://github.com/GaijinEntertainment/daScript/blob/886801f9d006a878deb83de86f73f02545459338/tutorials/integration/cpp/14_serialization.cpp)使用 `AstSerializer::serializeScript` 和 `simulateProgram`，并注册默认模块。[实现中的包装入口](https://github.com/GaijinEntertainment/daScript/blob/886801f9d006a878deb83de86f73f02545459338/src/builtin/module_builtin_ast_serialize.cpp#L3810-L3839)仍会调用 `Program::serialize`，并将捕获的异常转成失败结果。建议按该提交的包装入口实编，检查返回值、读取状态和错误列表，失败即丢弃本次流与候选。示例在同一进程演示，尚不能证明跨进程、跨目标或移除前端后可用。程序恢复和 §6.2 的活跃实例迁移分开。

| 构建目标 | 保留内容与工作 | 要查出的依赖 |
| --- | --- | --- |
| 构建机写入端 | 编译、策略与注解校验、首次 simulate、导出程序和清单 | 程序入口、依赖闭包、API 摘要、目标布局、格式版本和构建标识 |
| 完整库读取端 | 新进程只挂载程序与声明的资源，重建模块、反序列化、simulate 并解析入口 | 是否读源文件、重编主模块或依赖编译侧驻留状态 |
| 独立读取端 | 从读取、必要类型和宿主操作向下保留依赖，移除写入器、解析器和仅编译期注册 | 哪些反序列化、类型恢复或执行节点仍需前端。保存首个反向依赖及引入路径 |

按[验证标准 §2.2](./roadmap.md)比较两份读取端与源码壳。若读写实现共用对象文件，先试函数与数据分段、链接垃圾回收和显式模块表。确需拆分上游源文件时，记录最小补丁、维护范围和下一版本重放成本，再按原绑定集复验。不能把尚未链接成功的读取端计为节省。

1. **先验证同目标。** 锁定上游提交、依赖、策略、注解与注册模块。工具侧完成源码编译与首次 simulate，导出程序和依赖清单。销毁编译进程，在只挂载可信测试包的独立运行壳恢复，记录所有模块、源码和文件访问，再做 simulate 和真实宿主调用。在[编译缓存路径](https://github.com/GaijinEntertainment/daScript/blob/886801f9d006a878deb83de86f73f02545459338/src/ast/ast_parse.cpp#L2715-L2728)对照 `serialize_main_module` 的 true 和 false，后者用于触发重编主模块。直接恢复完整 Program 另用拒绝源文件读取与编译入口计数核验。缓存命中不能证明直接恢复可用。
2. **再验证目标差异。** 分别测试 x64→x64、wasm32→wasm32、x64→wasm32。可在本地用目标位宽的 WASM 工具生成 wasm32 对照包。记录目标字长、对齐、向量布局、编译选项与序列化格式。跨目标实验只在受限测试进程中使用已知输入。即使碰巧可读，也要验证宿主参数、字段偏移、遍历结果与事件。发布载入器拒绝未经验证的目标组合。
3. **检验壳独立性。** 构建并封存壳 A 后才创建程序 B。B 应包含新函数和新的分支，且仅使用既有公开绑定。运行时移除测试包内源码，检查是否仍需重新编译主模块、执行宏、补读依赖或重新链接。记录冷启动分段用时，以及壳、程序包、恢复临时区和状态迁移峰值。
4. **检验收益。** 与同负载解释器分别比较加载时间和最终链接符号。若只是跳过解析而仍链接完整前端，则只按实测判断有无启动收益。若省下的壳体积小于新增程序数据，必须报告总包增量。只有同一产物同时满足功能和预算，才能作出综合判断。
5. **检验失败隔离。** 旧格式、目标不符、绑定摘要不符或内容校验失败须在进入反序列化前拒绝。用隔离样例改变一个[内建模块的注册摘要](https://github.com/GaijinEntertainment/daScript/blob/886801f9d006a878deb83de86f73f02545459338/src/builtin/module_builtin_ast_serialize.cpp#L3699-L3714)，检验读取失败不会继续 simulate。再按 [PAL §4.1.2](./platform.md) 对照异常选项和后续 A 的交互。仅允许来自受控构建并通过来源验证的制品。进程内恢复错误不发布候选版本。若第三方失败会直接终止宿主，记录隔离性失败，不能声称已完成事务回滚。

#### 6.3.3 两个独立的通过条件

- **同壳换包**要求同一运行实例中 A→B→A，每次重建世界，B 的分支在壳构建时不存在。用它判定 E09。退出后分别冷启动 A、B 只能提供加载样本。
- **运行中更新**要求同一 World 内保留已有得分和引用，新增字段按默认值生效，迁移失败后原规则继续执行。用它判定 E08 的同代热重载部分。重新开局不能替代此项。

### 6.4 脚本 IDE（LSP / DAP / VS Code）
脚本编辑复用 `daScript` 官方 VS Code LSP / Tree-sitter 扩展，并向其输出 `sdk/das/*.das` 声明文件，提供完整自动补全、跳转定义、错误诊断与路径提示。

### 6.5 必须避免的 12 项脚本反模式
1. 照搬 Godot 重量级 `Object -> Node` 继承树；2. 全量热路径过 `Variant`；3. 每实体一 `Context`；4. 暴露裸指针给脚本；5. 允许脚本全局变量；6. 未测单体对照就宣称批量更快，或把逐实体回调标成批量执行；7. 永久缓存 `SimFunction*`；8. 手写两套分裂绑定；9. 对非平凡类型直接 `memcpy` 迁移；10. 错标 `SideEffects::none`；11. 不同语言绕开统一的宿主权限与生命周期检查；12. 引入 LLVM JIT 或 fork `daScript` 编译器。

## 7. 离线二维交付验收

### 19 反射与绑定生成

[GEN-01..03](../engine/reflection/evidence.md) 已验证样例 ClassDB 导出与双端生成头编译。交付时由实际游戏注册表导出唯一的 `api_schema.json`，[生成器](../tools/binding_generator/README.md)据此生成 C 接口、daScript 描述表与作者文档。构建清单单列 API 摘要，与项目配置摘要分开。用同一游戏在 Native 和 WASM 调用生成的绑定，逐字段对照返回值和事件。改变注册顺序应保持摘要一致，改变签名后混入旧绑定必须在实例化前拒载，诊断指出首个不兼容项。

### 20 脚本生命周期与恢复

[多程序迁移](../tests/reload_dascript/evidence.md) 验证了独立 ReloadSession。[Runtime2D 脚本桥](../engine/runtime_2d/script_bridge_das.cpp) 的候选字段只覆盖部分状态。正式游戏从装载、实例化、步进、重置到热更均需在提交前验证玩法、脚本、场景与 UI 的候选状态。失败时保留旧版本、时钟、随机序列和待消费输入，重试只产生一次事件。卸载前停止派发、排空借用，核对旧回调失效和分配归零。

**[REC-02](architecture/FAILURE_RECOVERY.md)** 保留[运行时](../engine/runtime_2d/runtime_app.cpp)曾忽略脚本 Reset 错误的回归。旧局有得分时让 `on_reset` 写字段后触发 panic，分别通过 UI 重开和 LoadLevel 触发。两条路径都应报告失败，旧局指纹不变，下一次命中仍按旧规则计分。恢复合法脚本再重开，核对初始字段和 HUD。

依[验证标准](roadmap.md)预登记每步调用量、指令和内存上限。E02 分测单体与批量耗时，E08 记录双版本共存峰值和切换停顿。逐项测恰好满载与超限，超限撤销候选并留存首个失败步。墙钟只用于采样。

### 21 daScript 与 C ABI

按 §5.1 锁定工具链，升级时重建生成物。对同源交付游戏复跑[解释器与 Nano 四路对照](../tests/dascript_aot/evidence.md)，核对逐步状态、关键帧像素、最终链接图及源码加载能力，分别报告体积与冷启动。

[D5](../tests/abi_compat/evidence.md) 已验证静态 C99 协商。声明动态扩展的宿主还须用同代头独立编译共享库，实测加载、调用、排空、卸载和重载。构造主版本错误、所需次版本过高、前缀截断、缺回调和令牌失效的候选，逐项验证拒载及活动实例下一次调用。静态宿主单列支持范围。历史协商样本不构成跨版本插件加载承诺。
