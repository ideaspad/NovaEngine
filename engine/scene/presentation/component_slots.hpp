#pragma once

#include "scene_types.hpp"

namespace nova::scene {

struct ComponentKindDesc {
    TypeGUID typeGuid = kInvalidTypeGuid;
    uint32_t schemaVersion = 1u;
    ComponentCardinality cardinality = ComponentCardinality::Singleton;
    ComponentDomain domain = ComponentDomain::Shared;
    bool nonRemovable = false;
    Array<TypeGUID> requiredTypes;
    Array<FieldSchema> fields;

    ComponentKindDesc() noexcept = default;
    explicit ComponentKindDesc(AllocatorContext allocator) noexcept
        : requiredTypes(allocator), fields(allocator) {}
    ComponentKindDesc(ComponentKindDesc&&) noexcept = default;
    ComponentKindDesc& operator=(ComponentKindDesc&&) noexcept = default;
    ComponentKindDesc(const ComponentKindDesc&) = delete;
    ComponentKindDesc& operator=(const ComponentKindDesc&) = delete;

    [[nodiscard]] Result<void> AddRequiredType(TypeGUID depType) noexcept;
    [[nodiscard]] Result<void> AddField(FieldSchema schema) noexcept;
    [[nodiscard]] const FieldSchema* FindField(FieldId id) const noexcept;
    [[nodiscard]] Result<ComponentKindDesc> Clone(AllocatorContext allocator) const noexcept;
};
static_assert(std::is_nothrow_move_constructible_v<ComponentKindDesc>);
static_assert(std::is_nothrow_move_assignable_v<ComponentKindDesc>);

class ComponentRegistry {
public:
    explicit ComponentRegistry(AllocatorContext allocator) noexcept
        : m_alloc(allocator), m_kinds(allocator), m_topoOrder(allocator) {}
    ComponentRegistry(ComponentRegistry&&) noexcept = default;
    ComponentRegistry& operator=(ComponentRegistry&&) noexcept = default;
    ComponentRegistry(const ComponentRegistry&) = delete;
    ComponentRegistry& operator=(const ComponentRegistry&) = delete;

    [[nodiscard]] Result<void> Register(ComponentKindDesc desc) noexcept;
    void Reset() noexcept;
    void Shutdown() noexcept {
        Reset();
    }
    [[nodiscard]] const ComponentKindDesc* Find(TypeGUID type) const noexcept;
    [[nodiscard]] bool IsRegistered(TypeGUID type) const noexcept {
        return Find(type) != nullptr;
    }
    [[nodiscard]] Span<const ComponentKindDesc> Kinds() const noexcept {
        return m_kinds.AsSpan();
    }
    // Dependencies appear before dependents (activation order; reverse for deactivation).
    [[nodiscard]] Span<const TypeGUID> TopologicalOrder() const noexcept {
        return m_topoOrder.AsSpan();
    }
    [[nodiscard]] uint32_t TopologicalIndex(TypeGUID type) const noexcept;
    [[nodiscard]] AllocatorContext Allocator() const noexcept {
        return m_alloc;
    }

private:
    [[nodiscard]] Result<void> RebuildTopologicalOrder() noexcept;

    AllocatorContext m_alloc;
    Array<ComponentKindDesc> m_kinds;
    Array<TypeGUID> m_topoOrder;
};

struct ComponentRuntimeInfo {
    ComponentRef ref{};
    ComponentKey localKey = kInvalidComponentKey;
    uint32_t configIndex = 0u;
    uint32_t denseIndex = kInvalidSlotIndex;
    bool enabled = true;
    bool effectiveActive = false;
    uint64_t serviceHandle = 0u;
};
static_assert(std::is_trivially_copyable_v<ComponentRuntimeInfo>);
static_assert(std::is_standard_layout_v<ComponentRuntimeInfo>);

// Generation-checked multi-component slot & dense store for a single SceneWorld.
// Per-type tables are initialized only for component families reserved in this world.
class ComponentSlotStore {
public:
    ComponentSlotStore(const EntityRegistry& entities, const ComponentRegistry& registry, AllocatorContext allocator,
                       uint32_t maxSlotGeneration = kDefaultMaxSlotGeneration) noexcept;
    ~ComponentSlotStore() = default;
    ComponentSlotStore(const ComponentSlotStore&) = delete;
    ComponentSlotStore& operator=(const ComponentSlotStore&) = delete;

    [[nodiscard]] Result<void> ReserveType(TypeGUID type, uint32_t slotCapacity) noexcept;
    [[nodiscard]] bool IsTypeInitialized(TypeGUID type) const noexcept;
    void Reset() noexcept;
    void Shutdown() noexcept {
        Reset();
    }

    [[nodiscard]] Result<ComponentRef> Add(EntityRef owner, TypeGUID type, ComponentKey localKey, bool enabled = true,
                                           Span<const ComponentFieldEntry> initialFields = {},
                                           uint32_t configIndex = 0u) noexcept;
    [[nodiscard]] Result<void> Remove(ComponentRef ref, bool allowNonRemovable = false) noexcept;
    void RemoveAllForEntity(EntityHandle entity) noexcept;

    [[nodiscard]] Result<ComponentRuntimeInfo> Resolve(ComponentRef ref) const noexcept;
    [[nodiscard]] bool IsAlive(ComponentRef ref) const noexcept;
    [[nodiscard]] Result<ComponentRef> Find(EntityRef entity, TypeGUID type,
                                            ComponentKey localKey = kInvalidComponentKey) const noexcept;
    // Lists components for (entity, type) in author/submission order.
    // On insufficient dst capacity, leaves dst untouched, writes outRequiredCount, and returns BufferTooSmall.
    [[nodiscard]] Result<uint32_t> List(EntityRef entity, TypeGUID type, Span<ComponentRef> dst,
                                        uint32_t& outRequiredCount) const noexcept;

    [[nodiscard]] Result<FieldValueView> ReadField(ComponentRef ref, FieldId fieldId) const noexcept;
    // Atomic snapshot read: validates every entry before writing any element of dst.
    [[nodiscard]] Result<void> ReadBatch(Span<const ComponentRef> refs, Span<const FieldId> fieldIds,
                                         Span<FieldValueView> dst, BatchError* outErr = nullptr) const noexcept;

    [[nodiscard]] Result<void> SetField(ComponentRef ref, FieldId fieldId, FieldValue value,
                                        FieldAccessDomain callerDomain = FieldAccessDomain::Authoritative) noexcept;
    [[nodiscard]] Result<void> SetEnabled(ComponentRef ref, bool enabled) noexcept;
    [[nodiscard]] Result<void> SetEffectiveActive(ComponentRef ref, bool effectiveActive) noexcept;
    [[nodiscard]] Result<void> SetServiceHandle(ComponentRef ref, uint64_t serviceHandle) noexcept;
    [[nodiscard]] Result<bool> IsEnabled(ComponentRef ref) const noexcept;
    [[nodiscard]] Result<bool> IsEffectiveActive(ComponentRef ref) const noexcept;

    [[nodiscard]] Result<void> ValidateEntityDependencies(EntityHandle entity) const noexcept;
    [[nodiscard]] Result<void> CloneFields(ComponentRef ref, AllocatorContext allocator,
                                           Array<ComponentFieldEntry>& outFields) const noexcept;

    [[nodiscard]] uint32_t Capacity(TypeGUID type) const noexcept;
    [[nodiscard]] uint32_t ActiveCount(TypeGUID type) const noexcept;
    [[nodiscard]] uint32_t AvailableSlots(TypeGUID type) const noexcept;
    [[nodiscard]] uint32_t RetiredSlots(TypeGUID type) const noexcept;
    [[nodiscard]] uint32_t MaxSlotGeneration() const noexcept {
        return m_maxSlotGeneration;
    }
    [[nodiscard]] uint32_t EntityComponentCount(EntityHandle entity, TypeGUID type) const noexcept;
    [[nodiscard]] uint64_t OwnerStructureVersion(EntityHandle entity, TypeGUID type) const noexcept;
    [[nodiscard]] uint64_t StructureVersion() const noexcept {
        return m_structureVersion;
    }
    [[nodiscard]] WorldKey World() const noexcept {
        return m_entities.Key();
    }
    [[nodiscard]] const ComponentRegistry& Registry() const noexcept {
        return m_registry;
    }
    [[nodiscard]] AllocatorContext Allocator() const noexcept {
        return m_alloc;
    }

private:
    struct OwnerRow {
        EntityHandle owner{};
        uint32_t firstSlot = kInvalidSlotIndex;
        uint32_t lastSlot = kInvalidSlotIndex;
        uint32_t count = 0u;
        uint64_t structVersion = 0u;
    };

    struct SlotEntry {
        uint32_t generation = 1u;
        EntityHandle owner{};
        uint32_t denseIndex = kInvalidSlotIndex;
        uint32_t prevSlot = kInvalidSlotIndex;
        uint32_t nextSlot = kInvalidSlotIndex;
        uint32_t freeNext = kInvalidSlotIndex;
        bool inUse = false;
        bool retired = false;
    };

    struct DenseRow {
        uint32_t backSlot = kInvalidSlotIndex;
        EntityHandle owner{};
        ComponentKey localKey = kInvalidComponentKey;
        uint32_t configIndex = 0u;
        bool enabled = true;
        bool effectiveActive = false;
        uint64_t serviceHandle = 0u;
        Array<ComponentFieldEntry> fields;

        DenseRow() noexcept = default;
        explicit DenseRow(AllocatorContext allocator) noexcept : fields(allocator) {}
        DenseRow(DenseRow&&) noexcept = default;
        DenseRow& operator=(DenseRow&&) noexcept = default;
        DenseRow(const DenseRow&) = delete;
        DenseRow& operator=(const DenseRow&) = delete;
    };

    struct TypeTable {
        TypeGUID type = kInvalidTypeGuid;
        uint32_t capacity = 0u;
        uint32_t freeHead = kInvalidSlotIndex;
        uint32_t freeCount = 0u;
        uint32_t retiredCount = 0u;
        Array<OwnerRow> owners;
        Array<SlotEntry> slots;
        Array<DenseRow> dense;

        TypeTable() noexcept = default;
        explicit TypeTable(AllocatorContext allocator) noexcept
            : owners(allocator), slots(allocator), dense(allocator) {}
        TypeTable(TypeTable&&) noexcept = default;
        TypeTable& operator=(TypeTable&&) noexcept = default;
        TypeTable(const TypeTable&) = delete;
        TypeTable& operator=(const TypeTable&) = delete;
    };

    [[nodiscard]] TypeTable* FindTable(TypeGUID type) noexcept;
    [[nodiscard]] const TypeTable* FindTable(TypeGUID type) const noexcept;
    [[nodiscard]] Result<DenseRow*> ResolveMutable(ComponentRef ref, TypeTable** outTable = nullptr) noexcept;
    [[nodiscard]] Result<const DenseRow*> ResolveConst(ComponentRef ref,
                                                       const TypeTable** outTable = nullptr) const noexcept;
    void EraseSlotInternal(TypeTable& table, uint32_t slotIdx) noexcept;

    const EntityRegistry& m_entities;
    const ComponentRegistry& m_registry;
    AllocatorContext m_alloc;
    uint32_t m_maxSlotGeneration = kDefaultMaxSlotGeneration;
    uint64_t m_structureVersion = 1u;
    Array<TypeTable> m_tables;
};

} // namespace nova::scene
