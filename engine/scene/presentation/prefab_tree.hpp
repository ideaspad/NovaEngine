#pragma once

#include "presentation_hierarchy.hpp"

namespace nova::scene {

inline constexpr uint32_t kNptrMagic = 0x5254504Eu; // "NPTR" little-endian
inline constexpr uint32_t kNbl1Magic = 0x314C424Eu; // "NBL1" little-endian
inline constexpr uint16_t kNptrBodyVersion = 1u;
inline constexpr uint16_t kNptrHeaderBytes = 64u;
inline constexpr uint32_t kNptrSiteEntryBytes = 16u;
inline constexpr uint32_t kNptrNodeEntryBytes = 64u;
inline constexpr uint32_t kNptrComponentEntryBytes = 40u;
inline constexpr uint32_t kNptrFieldEntryBytes = 24u;
inline constexpr uint32_t kNptrRefEntryBytes = 32u;
inline constexpr uint32_t kNptrNoParent = UINT32_MAX;
inline constexpr uint32_t kMaxPrefabTreeDepth = 16u;
inline constexpr uint32_t kMaxPrefabTreeNodes = 4096u;

inline constexpr uint32_t kNptrNodeFlagActive = 1u << 0;
inline constexpr uint32_t kNptrNodeFlagVisible = 1u << 1;
inline constexpr uint32_t kNptrNodeKnownFlags = kNptrNodeFlagActive | kNptrNodeFlagVisible;
inline constexpr uint32_t kNptrComponentFlagEnabled = 1u << 0;
inline constexpr uint32_t kNptrComponentKnownFlags = kNptrComponentFlagEnabled;

static_assert(kNptrBodyVersion == 1u);
static_assert(kNptrHeaderBytes == 64u);
static_assert(kNptrSiteEntryBytes == 16u);
static_assert(kNptrNodeEntryBytes == 64u);
static_assert(kNptrComponentEntryBytes == 40u);
static_assert(kNptrFieldEntryBytes == 24u);
static_assert(kNptrRefEntryBytes == 32u);
static_assert(kMaxPrefabTreeDepth > 0u && kMaxPrefabTreeDepth <= kMaxPresentationHierarchyDepth);
static_assert(kMaxPrefabTreeNodes > 0u && kMaxPrefabTreeNodes < kNptrNoParent);
static_assert(kNptrNodeKnownFlags == (kNptrNodeFlagActive | kNptrNodeFlagVisible));
static_assert(kNptrComponentKnownFlags == kNptrComponentFlagEnabled);

// Exact deterministic Mix64 v1 UUID derivation per docs/architecture/presentation/components.md.
[[nodiscard]] EntityUUID DerivePrefabNodeUuid(uint64_t uuidSalt, uint64_t instanceId, AssetGUID rootAssetGuid,
                                              Span<const EntityUUID> siteChain, EntityUUID templateNodeUuid) noexcept;

struct PrefabTreeDiagnostic {
    ErrorCode code = ErrorCode::Ok;
    AssetGUID assetGuid = kInvalidAssetGuid;
    StringView section{};
    uint32_t entryIndex = UINT32_MAX;
    uint64_t fieldOrKey = 0u;
    StringView detail{};

    [[nodiscard]] constexpr bool IsOk() const noexcept {
        return code == ErrorCode::Ok;
    }
};

struct PrefabTreeNode {
    EntityUUID templateUuid{};
    uint32_t chainStart = 0u;
    uint32_t chainCount = 0u;
    uint32_t parentIndex = kNptrNoParent;
    uint32_t siblingOrder = 0u;
    Transform2D local{};
    bool active = true;
    bool visible = true;
};
static_assert(std::is_trivially_copyable_v<PrefabTreeNode>);
static_assert(std::is_standard_layout_v<PrefabTreeNode>);

struct PrefabTreeComponent {
    uint32_t nodeIndex = 0u;
    uint32_t authorOrder = 0u;
    ComponentKey componentKey = kInvalidComponentKey;
    TypeGUID typeGuid = kInvalidTypeGuid;
    uint32_t schemaVersion = 1u;
    bool enabled = true;
    uint32_t fieldStart = 0u;
    uint32_t fieldCount = 0u;
};
static_assert(std::is_trivially_copyable_v<PrefabTreeComponent>);
static_assert(std::is_standard_layout_v<PrefabTreeComponent>);

struct PrefabTreeField {
    FieldId fieldId = kInvalidFieldId;
    FieldValue value;

    PrefabTreeField() noexcept = default;
    PrefabTreeField(FieldId id, FieldValue val) noexcept : fieldId(id), value(std::move(val)) {}
    PrefabTreeField(PrefabTreeField&&) noexcept = default;
    PrefabTreeField& operator=(PrefabTreeField&&) noexcept = default;
    PrefabTreeField(const PrefabTreeField&) = delete;
    PrefabTreeField& operator=(const PrefabTreeField&) = delete;
};
static_assert(std::is_nothrow_move_constructible_v<PrefabTreeField>);
static_assert(std::is_nothrow_move_assignable_v<PrefabTreeField>);

struct PrefabTreeRef {
    RefTargetDomain targetDomain = RefTargetDomain::Internal;
    uint32_t internalNodeIndex = UINT32_MAX;
    ComponentKey componentKey = kInvalidComponentKey; // 0 for entity ref, non-zero for component ref
    EntityUUID externalUuid{};
};
static_assert(std::is_trivially_copyable_v<PrefabTreeRef>);
static_assert(std::is_standard_layout_v<PrefabTreeRef>);

// Decoded / expanded immutable PrefabTree (NPTR v1).
struct PrefabTree {
    AssetGUID rootAssetGuid = kInvalidAssetGuid;
    uint16_t bodyVersion = kNptrBodyVersion;
    Array<EntityUUID> siteChains;
    Array<PrefabTreeNode> nodes;
    Array<PrefabTreeComponent> components;
    Array<PrefabTreeField> fields;
    Array<PrefabTreeRef> refs;

    PrefabTree() noexcept = default;
    explicit PrefabTree(AllocatorContext allocator) noexcept
        : siteChains(allocator), nodes(allocator), components(allocator), fields(allocator), refs(allocator) {}
    PrefabTree(PrefabTree&&) noexcept = default;
    PrefabTree& operator=(PrefabTree&&) noexcept = default;
    PrefabTree(const PrefabTree&) = delete;
    PrefabTree& operator=(const PrefabTree&) = delete;

    [[nodiscard]] Span<const EntityUUID> SiteChainOf(uint32_t nodeIndex) const noexcept;
    [[nodiscard]] Result<PrefabTree> Clone(AllocatorContext allocator) const noexcept;
};
static_assert(std::is_nothrow_move_constructible_v<PrefabTree>);
static_assert(std::is_nothrow_move_assignable_v<PrefabTree>);

// NPTR v1 binary codec (and NBL1 envelope wrapper).
[[nodiscard]] Result<Array<uint8_t>> EncodePrefabTreeNptr(const PrefabTree& tree, AllocatorContext allocator,
                                                          bool wrapNbl1 = false,
                                                          PrefabTreeDiagnostic* outDiag = nullptr) noexcept;
[[nodiscard]] Result<PrefabTree> DecodePrefabTreeNptr(Span<const uint8_t> bytes, AssetGUID assetGuid,
                                                      const ComponentRegistry& registry, AllocatorContext allocator,
                                                      bool unwrapNbl1 = false,
                                                      PrefabTreeDiagnostic* outDiag = nullptr) noexcept;
[[nodiscard]] Result<void> ValidatePrefabTree(const PrefabTree& tree, const ComponentRegistry& registry,
                                              PrefabTreeDiagnostic* outDiag = nullptr) noexcept;

// --- Source Prefab / Nested Include / Variant Override Authoring & Expansion ---

enum class PrefabOverrideAction : uint8_t {
    SetField = 1,
    ClearField = 2,
    SetNodeActive = 3,
    SetNodeVisible = 4,
    SetNodeLocal = 5,
    SetNodeOrder = 6,
    DeleteSubtree = 7,
    SetComponentEnabled = 8,
};

[[nodiscard]] constexpr bool IsValidPrefabOverrideAction(PrefabOverrideAction action) noexcept {
    const uint8_t raw = static_cast<uint8_t>(action);
    return raw >= static_cast<uint8_t>(PrefabOverrideAction::SetField) &&
           raw <= static_cast<uint8_t>(PrefabOverrideAction::SetComponentEnabled);
}

struct PrefabSourceRefTarget {
    RefTargetDomain domain = RefTargetDomain::Internal;
    Array<EntityUUID> sites;
    EntityUUID nodeUuid{};
    ComponentKey componentKey = kInvalidComponentKey;
    EntityUUID externalUuid{};

    PrefabSourceRefTarget() noexcept = default;
    explicit PrefabSourceRefTarget(AllocatorContext allocator) noexcept : sites(allocator) {}
    PrefabSourceRefTarget(PrefabSourceRefTarget&&) noexcept = default;
    PrefabSourceRefTarget& operator=(PrefabSourceRefTarget&&) noexcept = default;
    PrefabSourceRefTarget(const PrefabSourceRefTarget&) = delete;
    PrefabSourceRefTarget& operator=(const PrefabSourceRefTarget&) = delete;

    [[nodiscard]] Result<PrefabSourceRefTarget> Clone(AllocatorContext allocator) const noexcept;
};

struct PrefabSourceField {
    FieldId fieldId = kInvalidFieldId;
    FieldValue value;
    bool hasRefTarget = false;
    PrefabSourceRefTarget refTarget;

    PrefabSourceField() noexcept = default;
    explicit PrefabSourceField(AllocatorContext allocator) noexcept : value(allocator), refTarget(allocator) {}
    PrefabSourceField(PrefabSourceField&&) noexcept = default;
    PrefabSourceField& operator=(PrefabSourceField&&) noexcept = default;
    PrefabSourceField(const PrefabSourceField&) = delete;
    PrefabSourceField& operator=(const PrefabSourceField&) = delete;

    [[nodiscard]] Result<PrefabSourceField> Clone(AllocatorContext allocator) const noexcept;
};

struct PrefabSourceComponent {
    ComponentKey key = kInvalidComponentKey;
    TypeGUID typeGuid = kInvalidTypeGuid;
    uint32_t schemaVersion = 1u;
    bool enabled = true;
    Array<PrefabSourceField> fields;

    PrefabSourceComponent() noexcept = default;
    explicit PrefabSourceComponent(AllocatorContext allocator) noexcept : fields(allocator) {}
    PrefabSourceComponent(PrefabSourceComponent&&) noexcept = default;
    PrefabSourceComponent& operator=(PrefabSourceComponent&&) noexcept = default;
    PrefabSourceComponent(const PrefabSourceComponent&) = delete;
    PrefabSourceComponent& operator=(const PrefabSourceComponent&) = delete;

    [[nodiscard]] Result<PrefabSourceComponent> Clone(AllocatorContext allocator) const noexcept;
};

struct PrefabSourceNode {
    EntityUUID id{};
    EntityUUID parentId{};
    uint32_t siblingOrder = 0u;
    Transform2D local{};
    bool active = true;
    bool visible = true;
    Array<PrefabSourceComponent> components;

    PrefabSourceNode() noexcept = default;
    explicit PrefabSourceNode(AllocatorContext allocator) noexcept : components(allocator) {}
    PrefabSourceNode(PrefabSourceNode&&) noexcept = default;
    PrefabSourceNode& operator=(PrefabSourceNode&&) noexcept = default;
    PrefabSourceNode(const PrefabSourceNode&) = delete;
    PrefabSourceNode& operator=(const PrefabSourceNode&) = delete;

    [[nodiscard]] Result<PrefabSourceNode> Clone(AllocatorContext allocator) const noexcept;
};

struct PrefabSourceInclude {
    EntityUUID siteId{};
    EntityUUID parentId{};
    uint32_t siblingOrder = 0u;
    AssetGUID assetGuid = kInvalidAssetGuid;
};
static_assert(std::is_trivially_copyable_v<PrefabSourceInclude>);
static_assert(std::is_standard_layout_v<PrefabSourceInclude>);

struct PrefabTreeOverride {
    PrefabOverrideAction action = PrefabOverrideAction::SetField;
    Array<EntityUUID> sites;
    EntityUUID nodeUuid{};
    ComponentKey componentKey = kInvalidComponentKey;
    TypeGUID typeGuid = kInvalidTypeGuid;
    FieldId fieldId = kInvalidFieldId;
    FieldValue fieldValue;
    bool hasRefTarget = false;
    PrefabSourceRefTarget refTarget;
    bool boolFlag = true;
    uint32_t orderValue = 0u;
    Transform2D localValue{};

    PrefabTreeOverride() noexcept = default;
    explicit PrefabTreeOverride(AllocatorContext allocator) noexcept
        : sites(allocator), fieldValue(allocator), refTarget(allocator) {}
    PrefabTreeOverride(PrefabTreeOverride&&) noexcept = default;
    PrefabTreeOverride& operator=(PrefabTreeOverride&&) noexcept = default;
    PrefabTreeOverride(const PrefabTreeOverride&) = delete;
    PrefabTreeOverride& operator=(const PrefabTreeOverride&) = delete;

    [[nodiscard]] Result<PrefabTreeOverride> Clone(AllocatorContext allocator) const noexcept;
};

struct PrefabSourceAsset {
    AssetGUID assetGuid = kInvalidAssetGuid;
    uint32_t schema = 1u;
    AssetGUID baseAssetGuid = kInvalidAssetGuid;
    Array<PrefabSourceNode> nodes;
    Array<PrefabSourceInclude> includes;
    Array<PrefabTreeOverride> overrides;

    PrefabSourceAsset() noexcept = default;
    explicit PrefabSourceAsset(AllocatorContext allocator, AssetGUID guid = kInvalidAssetGuid) noexcept
        : assetGuid(guid), nodes(allocator), includes(allocator), overrides(allocator) {}
    PrefabSourceAsset(PrefabSourceAsset&&) noexcept = default;
    PrefabSourceAsset& operator=(PrefabSourceAsset&&) noexcept = default;
    PrefabSourceAsset(const PrefabSourceAsset&) = delete;
    PrefabSourceAsset& operator=(const PrefabSourceAsset&) = delete;
};

class PrefabSourceLibrary {
public:
    explicit PrefabSourceLibrary(AllocatorContext allocator) noexcept : m_alloc(allocator), m_assets(allocator) {}
    PrefabSourceLibrary(PrefabSourceLibrary&&) noexcept = default;
    PrefabSourceLibrary& operator=(PrefabSourceLibrary&&) noexcept = default;
    PrefabSourceLibrary(const PrefabSourceLibrary&) = delete;
    PrefabSourceLibrary& operator=(const PrefabSourceLibrary&) = delete;

    [[nodiscard]] Result<void> Register(PrefabSourceAsset asset) noexcept;
    [[nodiscard]] Result<void> Replace(PrefabSourceAsset asset) noexcept;
    [[nodiscard]] const PrefabSourceAsset* Find(AssetGUID assetGuid) const noexcept;

    // Expands base/variant chain + nested includes + layered overrides into a canonical NPTR PrefabTree.
    [[nodiscard]] Result<PrefabTree> Expand(AssetGUID assetGuid, const ComponentRegistry& registry,
                                            Span<const PrefabTreeOverride> sceneOverrides = {},
                                            Span<const PrefabTreeOverride> callerOverrides = {},
                                            PrefabTreeDiagnostic* outDiag = nullptr) const noexcept;

private:
    AllocatorContext m_alloc;
    Array<PrefabSourceAsset> m_assets;
};

// --- Runtime Instantiation & Reference Remapping ---

struct PrefabTreeInstantiateOptions {
    AssetGUID rootAssetGuid = kInvalidAssetGuid; // Defaults to tree.rootAssetGuid when 0
    uint64_t uuidSalt = 0u;
    bool useExplicitInstanceId = false;
    uint64_t explicitInstanceId = 1u;
    EntityRef parent{};
    bool parentIsRoot = true;
    Optional<Transform2D> rootLocalOverride{};
    Span<const PrefabTreeOverride> callerOverrides{};
    PostUpdateValidatorFn postUpdateHook = nullptr;
    void* postUpdateUserData = nullptr;
};

struct InstantiatedTreeNode {
    uint32_t treeNodeIndex = 0u;
    EntityUUID templateUuid{};
    EntityRef entity{};
    EntityUUID instanceUuid{};
};
static_assert(std::is_trivially_copyable_v<InstantiatedTreeNode>);
static_assert(std::is_standard_layout_v<InstantiatedTreeNode>);

struct InstantiatedTreeComponent {
    uint32_t treeComponentIndex = 0u;
    uint32_t treeNodeIndex = 0u;
    TypeGUID typeGuid = kInvalidTypeGuid;
    ComponentKey componentKey = kInvalidComponentKey;
    ComponentRef ref{};
};
static_assert(std::is_trivially_copyable_v<InstantiatedTreeComponent>);
static_assert(std::is_standard_layout_v<InstantiatedTreeComponent>);

struct PrefabTreeInstance {
    AssetGUID rootAssetGuid = kInvalidAssetGuid;
    WorldKey world = 0u;
    uint64_t instanceId = 0u;
    uint64_t commitVersion = 0u;
    Array<InstantiatedTreeNode> nodes;
    Array<InstantiatedTreeComponent> components;

    PrefabTreeInstance() noexcept = default;
    explicit PrefabTreeInstance(AllocatorContext allocator) noexcept : nodes(allocator), components(allocator) {}
    PrefabTreeInstance(PrefabTreeInstance&&) noexcept = default;
    PrefabTreeInstance& operator=(PrefabTreeInstance&&) noexcept = default;
    PrefabTreeInstance(const PrefabTreeInstance&) = delete;
    PrefabTreeInstance& operator=(const PrefabTreeInstance&) = delete;

    [[nodiscard]] EntityRef RootEntity() const noexcept;
    [[nodiscard]] EntityUUID RootUuid() const noexcept;
    [[nodiscard]] const InstantiatedTreeNode* NodeAt(uint32_t idx) const noexcept;
    [[nodiscard]] const InstantiatedTreeComponent* FindComponent(uint32_t nodeIdx, TypeGUID type,
                                                                 ComponentKey key) const noexcept;
};

// Atomically instantiates a PrefabTree into scene (deriving UUIDs, checking capacity, remapping
// internal entity & component refs, validating external same-world refs).
[[nodiscard]] Result<PrefabTreeInstance> InstantiatePrefabTree(PresentationScene& scene, const PrefabTree& tree,
                                                               const PrefabTreeInstantiateOptions& options,
                                                               AllocatorContext allocator,
                                                               PrefabTreeDiagnostic* outDiag = nullptr) noexcept;

// Atomically instantiates `count` copies of a PrefabTree; fails with zero side effects and
// unchanged NextInstanceSequence if capacity or validation fails for ANY instance in the batch.
[[nodiscard]] Result<Array<PrefabTreeInstance>>
InstantiatePrefabTreeBatch(PresentationScene& scene, const PrefabTree& tree, uint32_t count,
                           const PrefabTreeInstantiateOptions& options, AllocatorContext allocator,
                           PrefabTreeDiagnostic* outDiag = nullptr) noexcept;

} // namespace nova::scene
