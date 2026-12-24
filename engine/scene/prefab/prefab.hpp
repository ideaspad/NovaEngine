#pragma once
#include "../world/world.hpp"
#include <stddef.h>
#include <stdint.h>
#include <type_traits>
#include <utility>

namespace nova::scene {

inline constexpr uint32_t kInvalidNodeId = 0u;
inline constexpr uint32_t kMaxPrefabNestingDepth = 16u;
inline constexpr uint32_t kMaxPrefabFieldsPerNode = 4096u;
inline constexpr uint32_t kMaxPrefabNodesPerAsset = 4096u;
inline constexpr uint32_t kMaxPrefabExpandedNodes = kWorldEntityCapacityLimit;

static_assert(kInvalidNodeId == 0u);
static_assert(kMaxPrefabNestingDepth > 0u);
static_assert(kMaxPrefabFieldsPerNode > 0u);
static_assert(kMaxPrefabNodesPerAsset > 0u && kMaxPrefabNodesPerAsset <= kMaxPrefabExpandedNodes);
static_assert(kMaxPrefabExpandedNodes > 0u && kMaxPrefabExpandedNodes <= kWorldEntityCapacityLimit);

// Aligned with tools/asset_baker/nova_baker/prefab.py (COOK-05 NPF1 tags 1..4).
enum class PrefabValueType : uint8_t {
    None = 0,
    Bool = 1,
    Int64 = 2,
    Float64 = 3,
    String = 4,
};
static_assert(sizeof(PrefabValueType) == 1u, "PrefabValueType ABI width invariant");
static_assert(static_cast<uint8_t>(PrefabValueType::None) == 0u);
static_assert(static_cast<uint8_t>(PrefabValueType::Bool) == 1u);
static_assert(static_cast<uint8_t>(PrefabValueType::Int64) == 2u);
static_assert(static_cast<uint8_t>(PrefabValueType::Float64) == 3u);
static_assert(static_cast<uint8_t>(PrefabValueType::String) == 4u);

[[nodiscard]] constexpr bool IsValidPrefabValueType(PrefabValueType type) noexcept {
    const uint8_t raw = static_cast<uint8_t>(type);
    return raw >= static_cast<uint8_t>(PrefabValueType::Bool) && raw <= static_cast<uint8_t>(PrefabValueType::String);
}
static_assert(!IsValidPrefabValueType(PrefabValueType::None));
static_assert(IsValidPrefabValueType(PrefabValueType::Bool));
static_assert(IsValidPrefabValueType(PrefabValueType::String));
static_assert(!IsValidPrefabValueType(static_cast<PrefabValueType>(5u)));

struct PrefabValue {
    PrefabValueType type = PrefabValueType::None;
    bool boolValue = false;
    int64_t intValue = 0;
    double floatValue = 0.0;
    String stringValue;

    PrefabValue() noexcept = default;
    explicit PrefabValue(AllocatorContext allocator) noexcept : stringValue(allocator) {}
    PrefabValue(PrefabValue&&) noexcept = default;
    PrefabValue& operator=(PrefabValue&&) noexcept = default;
    PrefabValue(const PrefabValue&) = delete;
    PrefabValue& operator=(const PrefabValue&) = delete;

    [[nodiscard]] constexpr bool IsNone() const noexcept {
        return type == PrefabValueType::None;
    }
    [[nodiscard]] constexpr bool HasValidType() const noexcept {
        return IsValidPrefabValueType(type);
    }

    [[nodiscard]] static PrefabValue FromBool(bool value) noexcept;
    [[nodiscard]] static PrefabValue FromInt64(int64_t value) noexcept;
    [[nodiscard]] static Result<PrefabValue> FromFloat64(double value) noexcept;
    [[nodiscard]] static Result<PrefabValue> FromString(AllocatorContext allocator, StringView value) noexcept;
    [[nodiscard]] Result<PrefabValue> Clone(AllocatorContext allocator) const noexcept;
    [[nodiscard]] bool Equals(const PrefabValue& other) const noexcept;
};
static_assert(!std::is_copy_constructible_v<PrefabValue> && !std::is_copy_assignable_v<PrefabValue>);
static_assert(std::is_nothrow_move_constructible_v<PrefabValue>);
static_assert(std::is_nothrow_move_assignable_v<PrefabValue>);
static_assert(std::is_nothrow_destructible_v<PrefabValue>);

struct PrefabField {
    uint64_t stableFieldId = 0;
    PrefabValue value;
    bool overridden = false;

    PrefabField() noexcept = default;
    PrefabField(PrefabField&&) noexcept = default;
    PrefabField& operator=(PrefabField&&) noexcept = default;
    PrefabField(const PrefabField&) = delete;
    PrefabField& operator=(const PrefabField&) = delete;

    [[nodiscard]] constexpr bool HasValidId() const noexcept {
        return stableFieldId != 0u;
    }
};
static_assert(!std::is_copy_constructible_v<PrefabField> && !std::is_copy_assignable_v<PrefabField>);
static_assert(std::is_nothrow_move_constructible_v<PrefabField>);
static_assert(std::is_nothrow_move_assignable_v<PrefabField>);
static_assert(std::is_nothrow_destructible_v<PrefabField>);

enum class PrefabOverrideKind : uint8_t {
    Transform = 1,
    Score = 2,
    Name = 3,
    Tag = 4,
    Disabled = 5,
    Field = 6,
    TargetNodePath = 7,
};
static_assert(sizeof(PrefabOverrideKind) == 1u, "PrefabOverrideKind ABI width invariant");
static_assert(static_cast<uint8_t>(PrefabOverrideKind::Transform) == 1u);
static_assert(static_cast<uint8_t>(PrefabOverrideKind::TargetNodePath) == 7u);

[[nodiscard]] constexpr bool IsValidPrefabOverrideKind(PrefabOverrideKind kind) noexcept {
    const uint8_t raw = static_cast<uint8_t>(kind);
    return raw >= static_cast<uint8_t>(PrefabOverrideKind::Transform) &&
           raw <= static_cast<uint8_t>(PrefabOverrideKind::TargetNodePath);
}
static_assert(!IsValidPrefabOverrideKind(static_cast<PrefabOverrideKind>(0u)));
static_assert(IsValidPrefabOverrideKind(PrefabOverrideKind::Transform));
static_assert(IsValidPrefabOverrideKind(PrefabOverrideKind::TargetNodePath));
static_assert(!IsValidPrefabOverrideKind(static_cast<PrefabOverrideKind>(8u)));

struct PrefabOverride {
    String targetPath;
    PrefabOverrideKind kind = PrefabOverrideKind::Field;
    uint64_t stableFieldId = 0;
    Transform2D transform{};
    int32_t score = 0;
    bool disabled = false;
    String textValue;
    PrefabValue fieldValue;

    PrefabOverride() noexcept = default;
    explicit PrefabOverride(AllocatorContext allocator) noexcept
        : targetPath(allocator), textValue(allocator), fieldValue(allocator) {}
    PrefabOverride(PrefabOverride&&) noexcept = default;
    PrefabOverride& operator=(PrefabOverride&&) noexcept = default;
    PrefabOverride(const PrefabOverride&) = delete;
    PrefabOverride& operator=(const PrefabOverride&) = delete;

    [[nodiscard]] constexpr bool HasValidKind() const noexcept {
        return IsValidPrefabOverrideKind(kind);
    }

    [[nodiscard]] static Result<PrefabOverride> MakeTransform(AllocatorContext allocator, StringView path,
                                                              Transform2D local) noexcept;
    [[nodiscard]] static Result<PrefabOverride> MakeScore(AllocatorContext allocator, StringView path,
                                                          int32_t scoreValue) noexcept;
    [[nodiscard]] static Result<PrefabOverride> MakeName(AllocatorContext allocator, StringView path,
                                                         StringView newName) noexcept;
    [[nodiscard]] static Result<PrefabOverride> MakeTag(AllocatorContext allocator, StringView path,
                                                        StringView newTag) noexcept;
    [[nodiscard]] static Result<PrefabOverride> MakeDisabled(AllocatorContext allocator, StringView path,
                                                             bool isDisabled) noexcept;
    [[nodiscard]] static Result<PrefabOverride> MakeField(AllocatorContext allocator, StringView path,
                                                          uint64_t fieldId, PrefabValue value) noexcept;
    [[nodiscard]] static Result<PrefabOverride> MakeTargetPath(AllocatorContext allocator, StringView path,
                                                               StringView targetNodePath) noexcept;
    [[nodiscard]] Result<PrefabOverride> Clone(AllocatorContext allocator) const noexcept;
};
static_assert(!std::is_copy_constructible_v<PrefabOverride> && !std::is_copy_assignable_v<PrefabOverride>);
static_assert(std::is_nothrow_move_constructible_v<PrefabOverride>);
static_assert(std::is_nothrow_move_assignable_v<PrefabOverride>);
static_assert(std::is_nothrow_destructible_v<PrefabOverride>);

struct PrefabNode {
    uint32_t nodeId = 0;
    uint32_t parentNodeId = kInvalidNodeId;
    uint32_t targetNodeId = kInvalidNodeId;
    EntityUUID externalTarget{};
    String name;
    String tag;
    Transform2D local{};
    int32_t score = 0;
    bool enabled = true;
    uint64_t nestedPrefabId = 0;
    Array<PrefabField> fields;
    Array<PrefabOverride> nestedOverrides;

    PrefabNode() noexcept = default;
    explicit PrefabNode(AllocatorContext allocator) noexcept
        : name(allocator), tag(allocator), fields(allocator), nestedOverrides(allocator) {}
    PrefabNode(PrefabNode&&) noexcept = default;
    PrefabNode& operator=(PrefabNode&&) noexcept = default;
    PrefabNode(const PrefabNode&) = delete;
    PrefabNode& operator=(const PrefabNode&) = delete;

    [[nodiscard]] constexpr bool HasValidId() const noexcept {
        return nodeId != kInvalidNodeId;
    }
    [[nodiscard]] constexpr bool HasParent() const noexcept {
        return parentNodeId != kInvalidNodeId;
    }
    [[nodiscard]] constexpr bool HasNestedPrefab() const noexcept {
        return nestedPrefabId != 0u;
    }

    [[nodiscard]] Result<void> SetField(uint64_t stableFieldId, PrefabValue value, bool overridden = false) noexcept;
    [[nodiscard]] Result<void> AddNestedOverride(PrefabOverride item) noexcept;
    [[nodiscard]] const PrefabField* FindField(uint64_t stableFieldId) const noexcept;
    [[nodiscard]] Result<PrefabNode> Clone(AllocatorContext allocator) const noexcept;
};
static_assert(!std::is_copy_constructible_v<PrefabNode> && !std::is_copy_assignable_v<PrefabNode>);
static_assert(std::is_nothrow_move_constructible_v<PrefabNode>);
static_assert(std::is_nothrow_move_assignable_v<PrefabNode>);
static_assert(std::is_nothrow_destructible_v<PrefabNode>);

struct PrefabAsset {
    uint64_t prefabId = 0;
    uint64_t basePrefabId = 0;
    uint32_t version = 1;
    String name;
    Array<PrefabNode> nodes;

    PrefabAsset() noexcept = default;
    explicit PrefabAsset(AllocatorContext allocator, uint64_t id = 0, uint32_t ver = 1) noexcept
        : prefabId(id), version(ver), name(allocator), nodes(allocator) {}
    PrefabAsset(PrefabAsset&&) noexcept = default;
    PrefabAsset& operator=(PrefabAsset&&) noexcept = default;
    PrefabAsset(const PrefabAsset&) = delete;
    PrefabAsset& operator=(const PrefabAsset&) = delete;

    [[nodiscard]] constexpr bool HasValidHeader() const noexcept {
        return prefabId != 0u && version != 0u;
    }
    [[nodiscard]] bool IsEmpty() const noexcept {
        return nodes.IsEmpty();
    }

    [[nodiscard]] Result<void> AddNode(PrefabNode node) noexcept;
    [[nodiscard]] const PrefabNode* FindNode(uint32_t nodeId) const noexcept;
    [[nodiscard]] Result<PrefabAsset> Clone(AllocatorContext allocator) const noexcept;
};
static_assert(!std::is_copy_constructible_v<PrefabAsset> && !std::is_copy_assignable_v<PrefabAsset>);
static_assert(std::is_nothrow_move_constructible_v<PrefabAsset>);
static_assert(std::is_nothrow_move_assignable_v<PrefabAsset>);
static_assert(std::is_nothrow_destructible_v<PrefabAsset>);

// Decoded COOK-05 NPF1 binary field table.
struct CookedPrefabTable {
    uint64_t basePrefabId = 0;
    uint32_t version = 1;
    Array<PrefabField> fields;

    CookedPrefabTable() noexcept = default;
    explicit CookedPrefabTable(AllocatorContext allocator) noexcept : fields(allocator) {}
    CookedPrefabTable(CookedPrefabTable&&) noexcept = default;
    CookedPrefabTable& operator=(CookedPrefabTable&&) noexcept = default;
    CookedPrefabTable(const CookedPrefabTable&) = delete;
    CookedPrefabTable& operator=(const CookedPrefabTable&) = delete;

    [[nodiscard]] constexpr bool HasValidHeader() const noexcept {
        return basePrefabId != 0u && version != 0u;
    }
    [[nodiscard]] bool IsEmpty() const noexcept {
        return fields.IsEmpty();
    }
};
static_assert(!std::is_copy_constructible_v<CookedPrefabTable> && !std::is_copy_assignable_v<CookedPrefabTable>);
static_assert(std::is_nothrow_move_constructible_v<CookedPrefabTable>);
static_assert(std::is_nothrow_move_assignable_v<CookedPrefabTable>);
static_assert(std::is_nothrow_destructible_v<CookedPrefabTable>);

[[nodiscard]] Result<CookedPrefabTable> DecodeCookedPrefabFields(Span<const uint8_t> bytes,
                                                                 AllocatorContext allocator) noexcept;
[[nodiscard]] Result<Array<uint8_t>> EncodeCookedPrefabFields(uint64_t basePrefabId, uint32_t version,
                                                              Span<const PrefabField> fields,
                                                              AllocatorContext allocator) noexcept;

enum class PrefabConflictReason : uint8_t {
    None = 0,
    MissingPrefab,
    CyclicPrefabNesting,
    MaxNestingDepthExceeded,
    InvalidAsset,
    CyclicNodeHierarchy,
    MissingNodePath,
    MissingTargetNode,
    MissingTargetPath,
    RemovedField,
    TypeMismatch,
    InvalidValue,
    CapacityExceeded,
    WorldStateInvalid,
    DuplicateUuid,
    TransformOverflow,
    OutOfMemory,
};
static_assert(sizeof(PrefabConflictReason) == 1u, "PrefabConflictReason ABI width invariant");

[[nodiscard]] constexpr bool IsValidPrefabConflictReason(PrefabConflictReason reason) noexcept {
    return static_cast<uint8_t>(reason) <= static_cast<uint8_t>(PrefabConflictReason::OutOfMemory);
}
static_assert(IsValidPrefabConflictReason(PrefabConflictReason::None));
static_assert(IsValidPrefabConflictReason(PrefabConflictReason::OutOfMemory));
static_assert(!IsValidPrefabConflictReason(
    static_cast<PrefabConflictReason>(static_cast<uint8_t>(PrefabConflictReason::OutOfMemory) + 1u)));

struct PrefabConflict {
    PrefabConflictReason reason = PrefabConflictReason::None;
    ErrorCode code = ErrorCode::Ok;
    uint32_t overrideIndex = UINT32_MAX;
    uint64_t prefabId = 0;
    uint32_t nodeId = 0;
    uint64_t stableFieldId = 0;
    PrefabValueType expectedType = PrefabValueType::None;
    PrefabValueType actualType = PrefabValueType::None;
    String path;
    String detail;

    PrefabConflict() noexcept = default;
    explicit PrefabConflict(AllocatorContext allocator) noexcept : path(allocator), detail(allocator) {}
    PrefabConflict(PrefabConflict&&) noexcept = default;
    PrefabConflict& operator=(PrefabConflict&&) noexcept = default;
    PrefabConflict(const PrefabConflict&) = delete;
    PrefabConflict& operator=(const PrefabConflict&) = delete;

    [[nodiscard]] constexpr bool HasValidReason() const noexcept {
        return IsValidPrefabConflictReason(reason);
    }
};
static_assert(!std::is_copy_constructible_v<PrefabConflict> && !std::is_copy_assignable_v<PrefabConflict>);
static_assert(std::is_nothrow_move_constructible_v<PrefabConflict>);
static_assert(std::is_nothrow_move_assignable_v<PrefabConflict>);
static_assert(std::is_nothrow_destructible_v<PrefabConflict>);

struct PrefabReport {
    explicit PrefabReport(AllocatorContext allocator) noexcept : m_alloc(allocator), conflicts(allocator) {}
    PrefabReport(PrefabReport&&) noexcept = default;
    PrefabReport& operator=(PrefabReport&&) noexcept = default;
    PrefabReport(const PrefabReport&) = delete;
    PrefabReport& operator=(const PrefabReport&) = delete;

    void Clear() noexcept;
    [[nodiscard]] bool IsOk() const noexcept {
        return error.IsOk() && conflicts.IsEmpty();
    }
    [[nodiscard]] bool HasConflicts() const noexcept {
        return !conflicts.IsEmpty();
    }
    [[nodiscard]] AllocatorContext Allocator() const noexcept {
        return m_alloc;
    }

    AllocatorContext m_alloc;
    Error error{};
    Array<PrefabConflict> conflicts;
    bool rolledBack = false;
    bool oldScenePreserved = false;
    bool oldSceneCleared = false;
    uint32_t rolledBackEntities = 0;
};
static_assert(!std::is_copy_constructible_v<PrefabReport> && !std::is_copy_assignable_v<PrefabReport>);
static_assert(std::is_nothrow_move_constructible_v<PrefabReport>);
static_assert(std::is_nothrow_move_assignable_v<PrefabReport>);
static_assert(std::is_nothrow_destructible_v<PrefabReport>);

class PrefabLibrary {
public:
    explicit PrefabLibrary(AllocatorContext allocator) noexcept : m_alloc(allocator), m_assets(allocator) {}
    PrefabLibrary(PrefabLibrary&&) noexcept = default;
    PrefabLibrary& operator=(PrefabLibrary&&) noexcept = default;
    PrefabLibrary(const PrefabLibrary&) = delete;
    PrefabLibrary& operator=(const PrefabLibrary&) = delete;

    [[nodiscard]] Result<void> Register(PrefabAsset asset) noexcept;
    [[nodiscard]] Result<void> Replace(PrefabAsset asset) noexcept;
    [[nodiscard]] bool Unregister(uint64_t prefabId) noexcept;
    [[nodiscard]] const PrefabAsset* Find(uint64_t prefabId) const noexcept;
    [[nodiscard]] bool Contains(uint64_t prefabId) const noexcept {
        return Find(prefabId) != nullptr;
    }
    [[nodiscard]] bool IsEmpty() const noexcept {
        return m_assets.IsEmpty();
    }
    [[nodiscard]] uint32_t Count() const noexcept {
        const size_t n = m_assets.Size();
        return n > static_cast<size_t>(UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(n);
    }
    [[nodiscard]] AllocatorContext Allocator() const noexcept {
        return m_alloc;
    }

private:
    AllocatorContext m_alloc;
    Array<PrefabAsset> m_assets;
};
static_assert(!std::is_copy_constructible_v<PrefabLibrary> && !std::is_copy_assignable_v<PrefabLibrary>);
static_assert(std::is_nothrow_move_constructible_v<PrefabLibrary>);
static_assert(std::is_nothrow_move_assignable_v<PrefabLibrary>);
static_assert(std::is_nothrow_destructible_v<PrefabLibrary>);

struct PrefabInstantiateOptions {
    uint64_t instanceId = 1;
    uint64_t uuidSalt = 0;
    EntityHandle parentHandle{};
    Optional<Transform2D> rootTransform{};
    Span<const PrefabOverride> overrides{};

    [[nodiscard]] constexpr bool HasParent() const noexcept {
        return parentHandle.IsValid();
    }
    [[nodiscard]] constexpr bool HasOverrides() const noexcept {
        return !overrides.IsEmpty();
    }
};
static_assert(std::is_copy_constructible_v<PrefabInstantiateOptions> &&
              std::is_copy_assignable_v<PrefabInstantiateOptions>);
static_assert(std::is_nothrow_move_constructible_v<PrefabInstantiateOptions> &&
              std::is_nothrow_move_assignable_v<PrefabInstantiateOptions>);
static_assert(std::is_nothrow_destructible_v<PrefabInstantiateOptions>);

// Non-owning per-instance descriptor for transactional SpawnPrefabBatch.
struct PrefabBatchSpawnItem {
    uint64_t prefabId = 0;
    uint64_t instanceId = 0;
    uint64_t uuidSalt = 0;
    EntityHandle parentHandle{};
    Optional<Transform2D> rootTransform{};
    Span<const PrefabOverride> overrides{};

    [[nodiscard]] constexpr bool HasValidPrefabId() const noexcept {
        return prefabId != 0u;
    }
    [[nodiscard]] constexpr bool HasParent() const noexcept {
        return parentHandle.IsValid();
    }
    [[nodiscard]] constexpr bool HasOverrides() const noexcept {
        return !overrides.IsEmpty();
    }
};
static_assert(std::is_copy_constructible_v<PrefabBatchSpawnItem> && std::is_copy_assignable_v<PrefabBatchSpawnItem>);
static_assert(std::is_nothrow_move_constructible_v<PrefabBatchSpawnItem>);
static_assert(std::is_nothrow_move_assignable_v<PrefabBatchSpawnItem>);
static_assert(std::is_nothrow_destructible_v<PrefabBatchSpawnItem>);

struct InstantiatedNode {
    String path;
    String name;
    String tag;
    uint64_t sourcePrefabId = 0;
    uint32_t localNodeId = 0;
    EntityHandle handle{};
    EntityUUID uuid{};
    EntityHandle parentHandle{};
    EntityUUID parentUuid{};
    EntityHandle targetHandle{};
    EntityUUID targetUuid{};
    Transform2D localTransform{};
    int32_t score = 0;
    bool enabled = true;
    Array<PrefabField> fields;

    InstantiatedNode() noexcept = default;
    explicit InstantiatedNode(AllocatorContext allocator) noexcept
        : path(allocator), name(allocator), tag(allocator), fields(allocator) {}
    InstantiatedNode(InstantiatedNode&&) noexcept = default;
    InstantiatedNode& operator=(InstantiatedNode&&) noexcept = default;
    InstantiatedNode(const InstantiatedNode&) = delete;
    InstantiatedNode& operator=(const InstantiatedNode&) = delete;

    [[nodiscard]] constexpr bool IsSpawned() const noexcept {
        return enabled && handle.IsValid();
    }
    [[nodiscard]] const PrefabField* FindField(uint64_t stableFieldId) const noexcept;
};
static_assert(!std::is_copy_constructible_v<InstantiatedNode> && !std::is_copy_assignable_v<InstantiatedNode>);
static_assert(std::is_nothrow_move_constructible_v<InstantiatedNode>);
static_assert(std::is_nothrow_move_assignable_v<InstantiatedNode>);
static_assert(std::is_nothrow_destructible_v<InstantiatedNode>);

class PrefabInstance {
public:
    PrefabInstance() noexcept = default;
    explicit PrefabInstance(AllocatorContext allocator) noexcept : m_nodes(allocator) {}
    PrefabInstance(PrefabInstance&&) noexcept = default;
    PrefabInstance& operator=(PrefabInstance&&) noexcept = default;
    PrefabInstance(const PrefabInstance&) = delete;
    PrefabInstance& operator=(const PrefabInstance&) = delete;

    [[nodiscard]] uint64_t PrefabId() const noexcept {
        return m_prefabId;
    }
    [[nodiscard]] uint64_t InstanceId() const noexcept {
        return m_instanceId;
    }
    [[nodiscard]] WorldKey World() const noexcept {
        return m_worldKey;
    }
    [[nodiscard]] uint32_t SpawnedCount() const noexcept {
        return m_spawnedCount;
    }
    [[nodiscard]] bool IsEmpty() const noexcept {
        return m_nodes.IsEmpty();
    }
    [[nodiscard]] uint32_t NodeCount() const noexcept {
        const size_t n = m_nodes.Size();
        return n > static_cast<size_t>(UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(n);
    }
    [[nodiscard]] EntityHandle RootHandle() const noexcept;
    [[nodiscard]] EntityUUID RootUuid() const noexcept;
    [[nodiscard]] Span<const InstantiatedNode> Nodes() const noexcept {
        return m_nodes.AsSpan();
    }
    [[nodiscard]] const InstantiatedNode* FindByPath(StringView path) const noexcept;
    [[nodiscard]] const InstantiatedNode* FindByHandle(EntityHandle handle) const noexcept;
    [[nodiscard]] const InstantiatedNode* FindByUuid(EntityUUID uuid) const noexcept;

private:
    friend Result<PrefabInstance> InstantiatePrefab(SceneWorld& world, const PrefabLibrary& library, uint64_t prefabId,
                                                    const PrefabInstantiateOptions& options,
                                                    PrefabReport* outReport) noexcept;
    friend Result<Array<PrefabInstance>> SpawnPrefabBatch(SceneWorld& world, const PrefabLibrary& library,
                                                          Span<const PrefabBatchSpawnItem> items,
                                                          PrefabReport* outReport) noexcept;
    friend Result<class SceneInstance> SwitchScene(SceneWorld& world, const PrefabLibrary& library,
                                                   const struct SceneAsset& nextScene,
                                                   PrefabReport* outReport) noexcept;
    friend struct PrefabInstanceBuilder;

    uint64_t m_prefabId = 0;
    uint64_t m_instanceId = 0;
    WorldKey m_worldKey = 0;
    uint32_t m_spawnedCount = 0;
    Array<InstantiatedNode> m_nodes;
};
static_assert(!std::is_copy_constructible_v<PrefabInstance> && !std::is_copy_assignable_v<PrefabInstance>);
static_assert(std::is_nothrow_move_constructible_v<PrefabInstance>);
static_assert(std::is_nothrow_move_assignable_v<PrefabInstance>);
static_assert(std::is_nothrow_destructible_v<PrefabInstance>);

struct ScenePrefabEntry {
    uint64_t prefabId = 0;
    uint64_t instanceId = 0;
    uint64_t uuidSalt = 0;
    Optional<Transform2D> rootTransform{};
    Array<PrefabOverride> overrides;

    ScenePrefabEntry() noexcept = default;
    explicit ScenePrefabEntry(AllocatorContext allocator) noexcept : overrides(allocator) {}
    ScenePrefabEntry(ScenePrefabEntry&&) noexcept = default;
    ScenePrefabEntry& operator=(ScenePrefabEntry&&) noexcept = default;
    ScenePrefabEntry(const ScenePrefabEntry&) = delete;
    ScenePrefabEntry& operator=(const ScenePrefabEntry&) = delete;

    [[nodiscard]] constexpr bool HasValidPrefabId() const noexcept {
        return prefabId != 0u;
    }

    [[nodiscard]] Result<void> AddOverride(PrefabOverride item) noexcept;
};
static_assert(!std::is_copy_constructible_v<ScenePrefabEntry> && !std::is_copy_assignable_v<ScenePrefabEntry>);
static_assert(std::is_nothrow_move_constructible_v<ScenePrefabEntry>);
static_assert(std::is_nothrow_move_assignable_v<ScenePrefabEntry>);
static_assert(std::is_nothrow_destructible_v<ScenePrefabEntry>);

struct SceneAsset {
    uint64_t sceneId = 0;
    String name;
    Array<ScenePrefabEntry> entries;

    SceneAsset() noexcept = default;
    explicit SceneAsset(AllocatorContext allocator, uint64_t id = 0) noexcept
        : sceneId(id), name(allocator), entries(allocator) {}
    SceneAsset(SceneAsset&&) noexcept = default;
    SceneAsset& operator=(SceneAsset&&) noexcept = default;
    SceneAsset(const SceneAsset&) = delete;
    SceneAsset& operator=(const SceneAsset&) = delete;

    [[nodiscard]] bool IsEmpty() const noexcept {
        return entries.IsEmpty();
    }

    [[nodiscard]] Result<void> AddEntry(ScenePrefabEntry entry) noexcept;
};
static_assert(!std::is_copy_constructible_v<SceneAsset> && !std::is_copy_assignable_v<SceneAsset>);
static_assert(std::is_nothrow_move_constructible_v<SceneAsset>);
static_assert(std::is_nothrow_move_assignable_v<SceneAsset>);
static_assert(std::is_nothrow_destructible_v<SceneAsset>);

class SceneInstance {
public:
    SceneInstance() noexcept = default;
    explicit SceneInstance(AllocatorContext allocator) noexcept : m_instances(allocator) {}
    SceneInstance(SceneInstance&&) noexcept = default;
    SceneInstance& operator=(SceneInstance&&) noexcept = default;
    SceneInstance(const SceneInstance&) = delete;
    SceneInstance& operator=(const SceneInstance&) = delete;

    [[nodiscard]] uint64_t SceneId() const noexcept {
        return m_sceneId;
    }
    [[nodiscard]] WorldKey World() const noexcept {
        return m_worldKey;
    }
    [[nodiscard]] uint32_t TotalSpawned() const noexcept {
        return m_totalSpawned;
    }
    [[nodiscard]] bool IsEmpty() const noexcept {
        return m_instances.IsEmpty();
    }
    [[nodiscard]] uint32_t InstanceCount() const noexcept {
        const size_t n = m_instances.Size();
        return n > static_cast<size_t>(UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(n);
    }
    [[nodiscard]] Span<const PrefabInstance> Instances() const noexcept {
        return m_instances.AsSpan();
    }
    [[nodiscard]] const PrefabInstance* FindInstance(uint64_t instanceId) const noexcept;

private:
    friend Result<SceneInstance> SwitchScene(SceneWorld& world, const PrefabLibrary& library,
                                             const SceneAsset& nextScene, PrefabReport* outReport) noexcept;

    uint64_t m_sceneId = 0;
    WorldKey m_worldKey = 0;
    uint32_t m_totalSpawned = 0;
    Array<PrefabInstance> m_instances;
};
static_assert(!std::is_copy_constructible_v<SceneInstance> && !std::is_copy_assignable_v<SceneInstance>);
static_assert(std::is_nothrow_move_constructible_v<SceneInstance>);
static_assert(std::is_nothrow_move_assignable_v<SceneInstance>);
static_assert(std::is_nothrow_destructible_v<SceneInstance>);

// Offline validation of a PrefabAsset graph (nested prefabs, cycles, node paths, and overrides).
[[nodiscard]] Result<void> ValidatePrefab(const PrefabLibrary& library, uint64_t prefabId,
                                          Span<const PrefabOverride> overrides = {},
                                          PrefabReport* outReport = nullptr) noexcept;

// Instantiates a Prefab (including nested prefabs, overrides, and internal reference remapping)
// into a live SceneWorld with atomic rollback (zero leaked slots or mutated generations) on any error.
[[nodiscard]] Result<PrefabInstance> InstantiatePrefab(SceneWorld& world, const PrefabLibrary& library,
                                                       uint64_t prefabId,
                                                       const PrefabInstantiateOptions& options = {},
                                                       PrefabReport* outReport = nullptr) noexcept;

// Transactionally spawns N prefab instances into a live SceneWorld with optional per-instance
// parent, transform, and override descriptors. Pre-validates every prefab, override, UUID uniqueness
// (against existing world entities and across the batch), registry AvailableCount(), and component
// pool capacity before mutating SceneWorld. Any mid-commit or Refresh() failure rolls back atomically
// to the exact prior entity/generation/free-slot/high-water/hierarchy state (zero leaked slots,
// zero mutated generations, zero onDestroy callbacks).
[[nodiscard]] Result<Array<PrefabInstance>> SpawnPrefabBatch(SceneWorld& world, const PrefabLibrary& library,
                                                             Span<const PrefabBatchSpawnItem> items,
                                                             PrefabReport* outReport = nullptr) noexcept;

// Cleanly destroys all live entities in SceneWorld in bounded deferred batches, bumping every slot's generation.
[[nodiscard]] Result<void> UnloadSceneWorld(SceneWorld& world) noexcept;

// Atomically validates nextScene, unloads all old entities in world, and instantiates nextScene.
// Validation failure preserves the old scene untouched (report->oldScenePreserved == true).
// Mid-instantiation failure rolls back all newly spawned entities leaving world empty and recoverable
// (report->oldSceneCleared == true, report->rolledBack == true).
[[nodiscard]] Result<SceneInstance> SwitchScene(SceneWorld& world, const PrefabLibrary& library,
                                                const SceneAsset& nextScene,
                                                PrefabReport* outReport = nullptr) noexcept;

} // namespace nova::scene
