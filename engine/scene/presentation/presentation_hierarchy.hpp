#pragma once

#include "component_slots.hpp"

namespace nova::scene {

// Explicit, stable field numbers for the presentation-only scalar overlay.
// Changes do not affect entity identity, topology, components or simulation.
enum class VisualScalar : uint32_t {
    LocalX = 1u,
    LocalY = 2u,
    Opacity = 3u,
    Red = 4u,
    Green = 5u,
    Blue = 6u,
    Basis00 = 7u,
    Basis01 = 8u,
    Basis10 = 9u,
    Basis11 = 10u
};

struct VisualScalarWrite {
    EntityRef target{};
    VisualScalar field{};
    float value = 0.0f;
};

struct PresentationNode {
    EntityHandle self{};
    EntityUUID uuid{};
    EntityHandle parent{};
    EntityHandle firstChild{};
    EntityHandle lastChild{};
    EntityHandle prevSibling{};
    EntityHandle nextSibling{};
    uint32_t siblingOrder = 0u;
    uint64_t insertionSeq = 0u;
    uint16_t depth = 0u;
    Transform2D local{};
    Transform2D worldMatrix{};
    Transform2D interpolationStartWorld{};
    bool activeSelf = true;
    bool activeInHierarchy = true;
    bool visibleSelf = true;
    bool effectiveVisible = true;
    ColorLinearRGBA localTint = ColorLinearRGBA::White();
    ColorLinearRGBA inheritedTint = ColorLinearRGBA::White();
    bool dirty = false;
    uint64_t topologyVersion = 0u;
};
static_assert(std::is_trivially_copyable_v<PresentationNode>);

struct PresentationNodeSnapshot {
    EntityRef entity{};
    EntityUUID uuid{};
    EntityRef parent{};
    uint32_t siblingOrder = 0u;
    uint16_t depth = 0u;
    Transform2D local{};
    Transform2D worldMatrix{};
    Transform2D interpolationStartWorld{};
    bool activeSelf = true;
    bool activeInHierarchy = true;
    bool visibleSelf = true;
    bool effectiveVisible = true;
    ColorLinearRGBA localTint = ColorLinearRGBA::White();
    ColorLinearRGBA inheritedTint = ColorLinearRGBA::White();
};
static_assert(std::is_trivially_copyable_v<PresentationNodeSnapshot>);

struct PresentationSnapshot {
    WorldKey world = 0u;
    uint64_t commitVersion = 0u;
    uint64_t topologyVersion = 0u;
    Array<PresentationNodeSnapshot> nodes;

    PresentationSnapshot() noexcept = default;
    explicit PresentationSnapshot(AllocatorContext allocator) noexcept : nodes(allocator) {}
    PresentationSnapshot(PresentationSnapshot&&) noexcept = default;
    PresentationSnapshot& operator=(PresentationSnapshot&&) noexcept = default;
    PresentationSnapshot(const PresentationSnapshot&) = delete;
    PresentationSnapshot& operator=(const PresentationSnapshot&) = delete;

    [[nodiscard]] const PresentationNodeSnapshot* FindByEntity(EntityRef ref) const noexcept;
    [[nodiscard]] const PresentationNodeSnapshot* FindByUuid(EntityUUID uuid) const noexcept;
};

enum class SceneCommandKind : uint8_t {
    SpawnEntity = 1,
    DestroyEntity = 2,
    SetLocal = 3,
    SetParent = 4,
    SetActive = 5,
    SetVisible = 6,
    SetTint = 7,
    AddComponent = 8,
    RemoveComponent = 9,
    SetComponentEnabled = 10,
    SetField = 11,
};

struct SceneCommand {
    SceneCommandKind kind = SceneCommandKind::SetLocal;
    EntityRef entity{};
    TempBatchKey entityTempKey = 0u;
    EntityRef parent{};
    TempBatchKey parentTempKey = 0u;
    bool parentIsRoot = false;
    bool keepWorld = false;
    bool updateSiblingOrder = false;
    uint32_t siblingOrder = 0u;
    EntityUUID uuid{};
    Transform2D local{};
    bool flag = true;
    bool visibleFlag = true;
    ColorLinearRGBA tint = ColorLinearRGBA::White();
    TypeGUID componentType = kInvalidTypeGuid;
    ComponentKey componentKey = kInvalidComponentKey;
    ComponentRef componentRef{};
    TempBatchKey componentTempKey = 0u;
    uint32_t configIndex = 0u;
    FieldId fieldId = kInvalidFieldId;
    FieldAccessDomain callerDomain = FieldAccessDomain::Authoritative;
    FieldValue fieldValue;
    Array<ComponentFieldEntry> initialFields;

    SceneCommand() noexcept = default;
    explicit SceneCommand(AllocatorContext allocator) noexcept : fieldValue(allocator), initialFields(allocator) {}
    SceneCommand(SceneCommand&&) noexcept = default;
    SceneCommand& operator=(SceneCommand&&) noexcept = default;
    SceneCommand(const SceneCommand&) = delete;
    SceneCommand& operator=(const SceneCommand&) = delete;

    [[nodiscard]] static SceneCommand MakeSpawn(AllocatorContext allocator, EntityUUID id, TempBatchKey outTempKey = 0u,
                                                Transform2D localMat = {}, uint32_t order = 0u, bool active = true,
                                                bool visible = true,
                                                ColorLinearRGBA localTint = ColorLinearRGBA::White()) noexcept;
    [[nodiscard]] static SceneCommand MakeDestroy(AllocatorContext allocator, EntityRef target) noexcept;
    [[nodiscard]] static SceneCommand MakeSetLocal(AllocatorContext allocator, EntityRef target,
                                                   Transform2D localMat) noexcept;
    [[nodiscard]] static SceneCommand MakeSetLocalTemp(AllocatorContext allocator, TempBatchKey targetTemp,
                                                       Transform2D localMat) noexcept;
    [[nodiscard]] static SceneCommand MakeSetParent(AllocatorContext allocator, EntityRef child, EntityRef newParent,
                                                    bool keepWorldTransform, bool reparentToRoot = false,
                                                    bool setOrder = false, uint32_t order = 0u) noexcept;
    [[nodiscard]] static SceneCommand MakeSetParentTemp(AllocatorContext allocator, TempBatchKey childTemp,
                                                        EntityRef newParent, TempBatchKey parentTemp,
                                                        bool keepWorldTransform, bool reparentToRoot = false,
                                                        bool setOrder = false, uint32_t order = 0u) noexcept;
    [[nodiscard]] static SceneCommand MakeSetActive(AllocatorContext allocator, EntityRef target, bool active) noexcept;
    [[nodiscard]] static SceneCommand MakeSetActiveTemp(AllocatorContext allocator, TempBatchKey targetTemp,
                                                        bool active) noexcept;
    [[nodiscard]] static SceneCommand MakeSetVisible(AllocatorContext allocator, EntityRef target,
                                                     bool visible) noexcept;
    [[nodiscard]] static SceneCommand MakeSetTint(AllocatorContext allocator, EntityRef target,
                                                  ColorLinearRGBA localTint) noexcept;
    [[nodiscard]] static SceneCommand MakeAddComponent(AllocatorContext allocator, EntityRef owner, TypeGUID type,
                                                       ComponentKey localKey, bool enabled = true,
                                                       TempBatchKey outCompTempKey = 0u,
                                                       uint32_t cfgIndex = 0u) noexcept;
    [[nodiscard]] static SceneCommand MakeAddComponentTemp(AllocatorContext allocator, TempBatchKey ownerTemp,
                                                           TypeGUID type, ComponentKey localKey, bool enabled = true,
                                                           TempBatchKey outCompTempKey = 0u,
                                                           uint32_t cfgIndex = 0u) noexcept;
    [[nodiscard]] static SceneCommand MakeRemoveComponent(AllocatorContext allocator, ComponentRef ref) noexcept;
    [[nodiscard]] static SceneCommand MakeSetComponentEnabled(AllocatorContext allocator, ComponentRef ref,
                                                              bool enabled) noexcept;
    [[nodiscard]] static SceneCommand MakeSetComponentEnabledTemp(AllocatorContext allocator, TempBatchKey compTemp,
                                                                  bool enabled) noexcept;
    [[nodiscard]] static SceneCommand MakeSetField(AllocatorContext allocator, ComponentRef ref, FieldId field,
                                                   FieldValue value,
                                                   FieldAccessDomain domain = FieldAccessDomain::Authoritative) noexcept;
    [[nodiscard]] static SceneCommand MakeSetFieldTemp(AllocatorContext allocator, TempBatchKey compTemp, FieldId field,
                                                       FieldValue value,
                                                       FieldAccessDomain domain = FieldAccessDomain::Authoritative) noexcept;
};
static_assert(std::is_nothrow_move_constructible_v<SceneCommand>);

struct TempEntityBinding {
    TempBatchKey tempKey = 0u;
    EntityRef entity{};
    EntityUUID uuid{};
};
static_assert(std::is_trivially_copyable_v<TempEntityBinding>);

struct TempComponentBinding {
    TempBatchKey tempKey = 0u;
    ComponentRef component{};
};
static_assert(std::is_trivially_copyable_v<TempComponentBinding>);

struct BatchCommitReceipt {
    uint64_t commitVersion = 0u;
    uint64_t topologyVersion = 0u;
    BatchError error{};
    Array<TempEntityBinding> entities;
    Array<TempComponentBinding> components;
    Array<SceneNotification> notifications;

    explicit BatchCommitReceipt(AllocatorContext allocator) noexcept
        : entities(allocator), components(allocator), notifications(allocator) {}
    BatchCommitReceipt(BatchCommitReceipt&&) noexcept = default;
    BatchCommitReceipt& operator=(BatchCommitReceipt&&) noexcept = default;
    BatchCommitReceipt(const BatchCommitReceipt&) = delete;
    BatchCommitReceipt& operator=(const BatchCommitReceipt&) = delete;

    void Clear() noexcept;
    [[nodiscard]] EntityRef FindEntity(TempBatchKey key) const noexcept;
    [[nodiscard]] ComponentRef FindComponent(TempBatchKey key) const noexcept;
};

using PostUpdateValidatorFn = Result<void> (*)(void* userData, uint64_t candidateCommitVersion,
                                               Span<const SceneNotification> pendingNotifications) noexcept;

// P04 Presentation Scene managing a single World's entity registry, extended hierarchy
// (active/visible/tint/siblingOrder/keepWorld candidate overlay), multi-component slots,
// deterministic activation notifications, and read-only snapshots.
class PresentationScene {
public:
    PresentationScene(WorldKey worldKey, uint32_t entityCapacity, const ComponentRegistry& registry,
                      AllocatorContext allocator, uint32_t maxSlotGeneration = kDefaultMaxSlotGeneration) noexcept;
    ~PresentationScene() = default;
    PresentationScene(const PresentationScene&) = delete;
    PresentationScene& operator=(const PresentationScene&) = delete;

    [[nodiscard]] Result<void> Initialize(uint32_t maxNotificationsPerCommit = 1024u) noexcept;
    [[nodiscard]] Result<void> ReserveComponentType(TypeGUID type, uint32_t slotCapacity) noexcept;

    [[nodiscard]] WorldKey World() const noexcept {
        return m_entities.Key();
    }
    [[nodiscard]] const EntityRegistry& Entities() const noexcept {
        return m_entities;
    }
    [[nodiscard]] const ComponentSlotStore& Components() const noexcept {
        return m_components;
    }
    [[nodiscard]] ComponentSlotStore& ComponentsMutable() noexcept {
        return m_components;
    }
    [[nodiscard]] const ComponentRegistry& Registry() const noexcept {
        return m_registry;
    }
    [[nodiscard]] AllocatorContext Allocator() const noexcept {
        return m_alloc;
    }
    [[nodiscard]] uint64_t CommitVersion() const noexcept {
        return m_commitVersion;
    }
    [[nodiscard]] uint64_t TopologyVersion() const noexcept {
        return m_topologyVersion;
    }
    [[nodiscard]] uint64_t NextInstanceSequence() const noexcept {
        return m_nextInstanceSeq;
    }
    void SetNextInstanceSequence(uint64_t seq) noexcept {
        m_nextInstanceSeq = seq;
    }
    [[nodiscard]] uint64_t ConsumeInstanceSequence() noexcept {
        return m_nextInstanceSeq++;
    }

    [[nodiscard]] const PresentationNode* GetNode(EntityRef ref) const noexcept;
    [[nodiscard]] const PresentationNode* GetNodeByHandle(EntityHandle handle) const noexcept;
    [[nodiscard]] EntityRef ResolveUuid(EntityUUID uuid) const noexcept;
    [[nodiscard]] bool IsAlive(EntityRef ref) const noexcept;

    [[nodiscard]] ErrorCode ReadVisualScalar(EntityRef target, VisualScalar field, float& out) const noexcept;
    // On success, each scratch value contains the prior channel value. A failed
    // write restores all inputs and leaves both versions and notifications intact.
    [[nodiscard]] ErrorCode ApplyVisualScalars(Span<VisualScalarWrite> writes) noexcept;

    // Transactional batch commit evaluated in a candidate overlay before publishing.
    // On any command failure or PostUpdate failure, all committed state and notifications remain untouched.
    [[nodiscard]] Result<void> CommitBatch(Span<const SceneCommand> commands, BatchCommitReceipt* outReceipt = nullptr,
                                           PostUpdateValidatorFn postUpdateHook = nullptr,
                                           void* postUpdateUserData = nullptr) noexcept;

    // Convenience single-operation wrappers built on CommitBatch.
    [[nodiscard]] Result<EntityRef> SpawnEntity(EntityUUID uuid, Transform2D local = {}, uint32_t siblingOrder = 0u,
                                                bool activeSelf = true, bool visibleSelf = true,
                                                ColorLinearRGBA localTint = ColorLinearRGBA::White()) noexcept;

    // Depth-first queries ordered root-first, then children in ascending siblingOrder.
    [[nodiscard]] Result<uint32_t> FindEntitiesInChildren(EntityRef root, bool includeInactive, Span<EntityRef> dst,
                                                          uint32_t& outRequiredCount) const noexcept;
    [[nodiscard]] Result<uint32_t> FindComponentsInChildren(EntityRef root, TypeGUID type, bool includeInactive,
                                                            Span<ComponentRef> dst,
                                                            uint32_t& outRequiredCount) const noexcept;

    [[nodiscard]] Result<PresentationSnapshot> CaptureSnapshot(AllocatorContext allocator) const noexcept;
    [[nodiscard]] Span<const SceneNotification> LastCommitNotifications() const noexcept {
        return m_lastNotifications.AsSpan();
    }

private:
    static constexpr uint32_t kInvalidIdx = UINT32_MAX;

    [[nodiscard]] bool IsInitialized() const noexcept {
        return m_initialized;
    }
    void InsertChildOrdered(Array<PresentationNode>& nodes, uint32_t childIdx, uint32_t parentIdx) noexcept;
    void DetachNode(Array<PresentationNode>& nodes, uint32_t childIdx) noexcept;
    [[nodiscard]] bool RefreshCommittedTree() noexcept;

    AllocatorContext m_alloc;
    const ComponentRegistry& m_registry;
    uint32_t m_entityCapacity = 0u;
    uint32_t m_maxNotificationsPerCommit = 1024u;
    EntityRegistry m_entities;
    ComponentSlotStore m_components;
    Array<PresentationNode> m_nodes;
    Array<SceneNotification> m_lastNotifications;
    uint64_t m_commitVersion = 0u;
    uint64_t m_topologyVersion = 0u;
    uint64_t m_nextInsertionSeq = 1u;
    uint64_t m_nextInstanceSeq = 1u;
    bool m_initialized = false;
};

} // namespace nova::scene
