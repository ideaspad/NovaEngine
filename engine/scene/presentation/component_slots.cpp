#include "component_slots.hpp"

namespace nova::scene {
namespace {

template <typename T>
[[nodiscard]] bool GrowArrayChecked(Array<T>& arr, size_t minNeeded) noexcept {
    if (arr.Capacity() >= minNeeded) {
        return true;
    }
    size_t nextCap = arr.Capacity() == 0u ? 4u : arr.Capacity();
    while (nextCap < minNeeded) {
        size_t doubled = 0;
        if (!CheckAddSize(nextCap, nextCap, doubled)) {
            nextCap = minNeeded;
            break;
        }
        nextCap = doubled;
    }
    if (arr.Reserve(nextCap)) {
        return true;
    }
    return nextCap > minNeeded && arr.Reserve(minNeeded);
}

[[nodiscard]] bool TryIncrementSize(size_t current, size_t& outNext) noexcept {
    return CheckAddSize(current, 1u, outNext);
}

} // namespace

Result<void> ComponentKindDesc::AddRequiredType(TypeGUID depType) noexcept {
    if (!IsValidTypeGuid(depType)) {
        return Fail(ErrorCode::InvalidArgument, "dependency type");
    }
    if (IsValidTypeGuid(typeGuid) && depType == typeGuid) {
        return Fail(ErrorCode::CyclicDependency, "self component dependency");
    }
    for (size_t i = 0; i < requiredTypes.Size(); ++i) {
        if (requiredTypes.Data()[i] == depType) {
            return Fail(ErrorCode::DuplicateKey, "duplicate dependency");
        }
    }
    size_t needed = 0u;
    if (!TryIncrementSize(requiredTypes.Size(), needed) || !GrowArrayChecked(requiredTypes, needed) ||
        !requiredTypes.TryPushBack(depType)) {
        return Fail(ErrorCode::OutOfMemory, "required types");
    }
    return {};
}

Result<void> ComponentKindDesc::AddField(FieldSchema schema) noexcept {
    if (!schema.IsValid()) {
        return Fail(ErrorCode::InvalidArgument, "field schema");
    }
    if (FindField(schema.id) != nullptr) {
        return Fail(ErrorCode::DuplicateKey, "duplicate field schema");
    }
    size_t needed = 0u;
    if (!TryIncrementSize(fields.Size(), needed) || !GrowArrayChecked(fields, needed) || !fields.TryPushBack(schema)) {
        return Fail(ErrorCode::OutOfMemory, "field schemas");
    }
    return {};
}

const FieldSchema* ComponentKindDesc::FindField(FieldId id) const noexcept {
    if (!IsValidFieldId(id)) {
        return nullptr;
    }
    for (size_t i = 0; i < fields.Size(); ++i) {
        if (fields.Data()[i].id == id) {
            return &fields.Data()[i];
        }
    }
    return nullptr;
}

Result<ComponentKindDesc> ComponentKindDesc::Clone(AllocatorContext allocator) const noexcept {
    ComponentKindDesc out(allocator);
    out.typeGuid = typeGuid;
    out.schemaVersion = schemaVersion;
    out.cardinality = cardinality;
    out.domain = domain;
    out.nonRemovable = nonRemovable;
    if (!requiredTypes.IsEmpty()) {
        if (!out.requiredTypes.Reserve(requiredTypes.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone required types");
        }
        for (size_t i = 0; i < requiredTypes.Size(); ++i) {
            if (!out.requiredTypes.TryPushBack(requiredTypes.Data()[i])) {
                return Fail(ErrorCode::OutOfMemory, "clone required types");
            }
        }
    }
    if (!fields.IsEmpty()) {
        if (!out.fields.Reserve(fields.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone fields");
        }
        for (size_t i = 0; i < fields.Size(); ++i) {
            if (!out.fields.TryPushBack(fields.Data()[i])) {
                return Fail(ErrorCode::OutOfMemory, "clone fields");
            }
        }
    }
    return out;
}

void ComponentRegistry::Reset() noexcept {
    m_topoOrder.Reset();
    m_kinds.Reset();
}

const ComponentKindDesc* ComponentRegistry::Find(TypeGUID type) const noexcept {
    if (!IsValidTypeGuid(type)) {
        return nullptr;
    }
    for (size_t i = 0; i < m_kinds.Size(); ++i) {
        if (m_kinds.Data()[i].typeGuid == type) {
            return &m_kinds.Data()[i];
        }
    }
    return nullptr;
}

uint32_t ComponentRegistry::TopologicalIndex(TypeGUID type) const noexcept {
    if (!IsValidTypeGuid(type)) {
        return UINT32_MAX;
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(m_topoOrder.Size()); ++i) {
        if (m_topoOrder.Data()[i] == type) {
            return i;
        }
    }
    return UINT32_MAX;
}

Result<void> ComponentRegistry::RebuildTopologicalOrder() noexcept {
    const size_t n = m_kinds.Size();
    if (n > UINT32_MAX) {
        return Fail(ErrorCode::OutOfCapacity, "component registry limit");
    }
    Array<uint32_t> indegree(m_alloc);
    Array<uint8_t> done(m_alloc);
    Array<TypeGUID> order(m_alloc);
    if (!PrepareColumn(indegree, static_cast<uint32_t>(n), 0u) ||
        !PrepareColumn(done, static_cast<uint32_t>(n), uint8_t{0}) || !order.Reserve(n)) {
        return Fail(ErrorCode::OutOfMemory, "topo sort");
    }

    // Count only registered dependencies; missing dependencies are allowed until all types are registered,
    // except cycles among registered types are immediately rejected.
    for (size_t i = 0; i < n; ++i) {
        const ComponentKindDesc& kind = m_kinds.Data()[i];
        for (size_t d = 0; d < kind.requiredTypes.Size(); ++d) {
            const TypeGUID dep = kind.requiredTypes.Data()[d];
            if (dep == kind.typeGuid) {
                return Fail(ErrorCode::CyclicDependency, "self component dependency");
            }
            for (size_t j = 0; j < n; ++j) {
                if (m_kinds.Data()[j].typeGuid == dep) {
                    ++indegree.Data()[i];
                    break;
                }
            }
        }
    }

    // Kahn's algorithm picking smallest TypeGUID among zero-indegree nodes for determinism.
    for (size_t step = 0; step < n; ++step) {
        size_t best = n;
        for (size_t i = 0; i < n; ++i) {
            if (done.Data()[i] || indegree.Data()[i] != 0u) {
                continue;
            }
            if (best == n || m_kinds.Data()[i].typeGuid < m_kinds.Data()[best].typeGuid) {
                best = i;
            }
        }
        if (best == n) {
            return Fail(ErrorCode::CyclicDependency, "component dependency cycle");
        }
        done.Data()[best] = 1u;
        const TypeGUID chosen = m_kinds.Data()[best].typeGuid;
        if (!order.TryPushBack(chosen)) {
            return Fail(ErrorCode::OutOfMemory, "topo order");
        }
        for (size_t i = 0; i < n; ++i) {
            if (done.Data()[i]) {
                continue;
            }
            const ComponentKindDesc& kind = m_kinds.Data()[i];
            for (size_t d = 0; d < kind.requiredTypes.Size(); ++d) {
                if (kind.requiredTypes.Data()[d] == chosen) {
                    --indegree.Data()[i];
                    break;
                }
            }
        }
    }

    m_topoOrder = std::move(order);
    return {};
}

Result<void> ComponentRegistry::Register(ComponentKindDesc desc) noexcept {
    if (!IsValidTypeGuid(desc.typeGuid) || desc.schemaVersion == 0u || !IsValidComponentCardinality(desc.cardinality) ||
        !IsValidComponentDomain(desc.domain)) {
        return Fail(ErrorCode::InvalidArgument, "component kind");
    }
    if (Find(desc.typeGuid) != nullptr) {
        return Fail(ErrorCode::AlreadyExists, "component kind");
    }
    for (size_t i = 0; i < desc.requiredTypes.Size(); ++i) {
        const TypeGUID dep = desc.requiredTypes.Data()[i];
        if (!IsValidTypeGuid(dep)) {
            return Fail(ErrorCode::InvalidArgument, "dependency type");
        }
        if (dep == desc.typeGuid) {
            return Fail(ErrorCode::CyclicDependency, "self component dependency");
        }
        for (size_t j = 0; j < i; ++j) {
            if (desc.requiredTypes.Data()[j] == dep) {
                return Fail(ErrorCode::DuplicateKey, "duplicate dependency");
            }
        }
    }
    for (size_t i = 0; i < desc.fields.Size(); ++i) {
        const FieldSchema& f = desc.fields.Data()[i];
        if (!f.IsValid()) {
            return Fail(ErrorCode::InvalidArgument, "field schema");
        }
        for (size_t j = 0; j < i; ++j) {
            if (desc.fields.Data()[j].id == f.id) {
                return Fail(ErrorCode::DuplicateKey, "duplicate field schema");
            }
        }
    }

    size_t needed = 0u;
    if (!TryIncrementSize(m_kinds.Size(), needed) || !GrowArrayChecked(m_kinds, needed) ||
        !m_kinds.TryPushBack(std::move(desc))) {
        return Fail(ErrorCode::OutOfMemory, "component registry");
    }
    Result<void> topo = RebuildTopologicalOrder();
    if (!topo) {
        m_kinds.PopBack();
        return topo;
    }
    return {};
}

ComponentSlotStore::ComponentSlotStore(const EntityRegistry& entities, const ComponentRegistry& registry,
                                       AllocatorContext allocator, uint32_t maxSlotGeneration) noexcept
    : m_entities(entities), m_registry(registry), m_alloc(allocator),
      m_maxSlotGeneration(maxSlotGeneration ? maxSlotGeneration : 1u), m_tables(allocator) {}

void ComponentSlotStore::Reset() noexcept {
    m_tables.Reset();
    ++m_structureVersion;
}

ComponentSlotStore::TypeTable* ComponentSlotStore::FindTable(TypeGUID type) noexcept {
    if (!IsValidTypeGuid(type)) {
        return nullptr;
    }
    for (size_t i = 0; i < m_tables.Size(); ++i) {
        if (m_tables.Data()[i].type == type) {
            return &m_tables.Data()[i];
        }
    }
    return nullptr;
}

const ComponentSlotStore::TypeTable* ComponentSlotStore::FindTable(TypeGUID type) const noexcept {
    if (!IsValidTypeGuid(type)) {
        return nullptr;
    }
    for (size_t i = 0; i < m_tables.Size(); ++i) {
        if (m_tables.Data()[i].type == type) {
            return &m_tables.Data()[i];
        }
    }
    return nullptr;
}

bool ComponentSlotStore::IsTypeInitialized(TypeGUID type) const noexcept {
    return FindTable(type) != nullptr;
}

Result<void> ComponentSlotStore::ReserveType(TypeGUID type, uint32_t slotCapacity) noexcept {
    if (!IsValidTypeGuid(type)) {
        return Fail(ErrorCode::InvalidArgument, "invalid component type");
    }
    if (!m_registry.IsRegistered(type)) {
        return Fail(ErrorCode::NotFound, "unregistered component type");
    }
    if (!slotCapacity || slotCapacity == kInvalidSlotIndex || !m_entities.Capacity() || m_entities.Key() == 0u ||
        !m_alloc.IsValid()) {
        return Fail(ErrorCode::InvalidArgument, "slot capacity");
    }
    if (FindTable(type) != nullptr) {
        return Fail(ErrorCode::AlreadyExists, "component type table");
    }
    TypeTable table(m_alloc);
    table.type = type;
    table.capacity = slotCapacity;
    if (!PrepareColumn(table.owners, m_entities.Capacity(), OwnerRow{}) ||
        !PrepareColumn(table.slots, slotCapacity, SlotEntry{}) || !table.dense.Reserve(slotCapacity)) {
        return Fail(ErrorCode::OutOfMemory, "component slot table");
    }
    for (uint32_t i = 0; i < slotCapacity; ++i) {
        SlotEntry& slot = table.slots.Data()[i];
        slot.generation = 1u;
        slot.freeNext = (i + 1u < slotCapacity) ? (i + 1u) : kInvalidSlotIndex;
    }
    table.freeHead = 0u;
    table.freeCount = slotCapacity;
    size_t needed = 0u;
    if (!TryIncrementSize(m_tables.Size(), needed) || !GrowArrayChecked(m_tables, needed) ||
        !m_tables.TryPushBack(std::move(table))) {
        return Fail(ErrorCode::OutOfMemory, "component tables");
    }
    return {};
}

Result<ComponentSlotStore::DenseRow*> ComponentSlotStore::ResolveMutable(ComponentRef ref,
                                                                         TypeTable** outTable) noexcept {
    if (m_entities.Key() == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid world key");
    }
    if (ref.entity.world == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (ref.entity.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(ref.entity.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    if (!IsValidTypeGuid(ref.type)) {
        return Fail(ErrorCode::InvalidHandle, "invalid component type");
    }
    TypeTable* table = FindTable(ref.type);
    if (!table || ref.slot >= table->slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "component slot range");
    }
    if (ref.slotGeneration == 0u || ref.slotGeneration > m_maxSlotGeneration) {
        return Fail(ErrorCode::InvalidHandle, "invalid component slot generation");
    }
    const SlotEntry& slot = table->slots.Data()[ref.slot];
    if (!slot.inUse || slot.retired || slot.generation == 0u || slot.generation != ref.slotGeneration) {
        return Fail(ErrorCode::StaleLease, "stale component slot");
    }
    if (slot.owner != ref.entity.local || slot.denseIndex >= table->dense.Size()) {
        return Fail(ErrorCode::InvalidHandle, "component owner mismatch");
    }
    if (outTable) {
        *outTable = table;
    }
    return &table->dense.Data()[slot.denseIndex];
}

Result<const ComponentSlotStore::DenseRow*> ComponentSlotStore::ResolveConst(ComponentRef ref,
                                                                             const TypeTable** outTable) const noexcept {
    if (m_entities.Key() == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid world key");
    }
    if (ref.entity.world == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (ref.entity.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(ref.entity.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    if (!IsValidTypeGuid(ref.type)) {
        return Fail(ErrorCode::InvalidHandle, "invalid component type");
    }
    const TypeTable* table = FindTable(ref.type);
    if (!table || ref.slot >= table->slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "component slot range");
    }
    if (ref.slotGeneration == 0u || ref.slotGeneration > m_maxSlotGeneration) {
        return Fail(ErrorCode::InvalidHandle, "invalid component slot generation");
    }
    const SlotEntry& slot = table->slots.Data()[ref.slot];
    if (!slot.inUse || slot.retired || slot.generation == 0u || slot.generation != ref.slotGeneration) {
        return Fail(ErrorCode::StaleLease, "stale component slot");
    }
    if (slot.owner != ref.entity.local || slot.denseIndex >= table->dense.Size()) {
        return Fail(ErrorCode::InvalidHandle, "component owner mismatch");
    }
    if (outTable) {
        *outTable = table;
    }
    return &table->dense.Data()[slot.denseIndex];
}

Result<ComponentRef> ComponentSlotStore::Add(EntityRef owner, TypeGUID type, ComponentKey localKey, bool enabled,
                                             Span<const ComponentFieldEntry> initialFields,
                                             uint32_t configIndex) noexcept {
    if (m_entities.Key() == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid world key");
    }
    if (owner.world == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (owner.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(owner.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    if (!IsValidTypeGuid(type)) {
        return Fail(ErrorCode::InvalidArgument, "invalid component type");
    }
    if (!IsValidComponentKey(localKey)) {
        return Fail(ErrorCode::InvalidArgument, "zero component key");
    }
    const ComponentKindDesc* kind = m_registry.Find(type);
    if (!kind) {
        return Fail(ErrorCode::NotFound, "unregistered component type");
    }
    TypeTable* table = FindTable(type);
    if (!table) {
        return Fail(ErrorCode::InvalidState, "component type not reserved");
    }
    if (owner.local.Index() >= table->owners.Size()) {
        return Fail(ErrorCode::InvalidHandle, "entity index out of range");
    }
    OwnerRow& ownerRow = table->owners.Data()[owner.local.Index()];
    const bool sameOwner = (ownerRow.owner == owner.local);
    const bool hasStaleOwnerSlots = (!sameOwner && ownerRow.count > 0u);
    if (sameOwner) {
        if (kind->cardinality == ComponentCardinality::Singleton && ownerRow.count > 0u) {
            return Fail(ErrorCode::AlreadyExists, "singleton component");
        }
        // Check unique localKey within (owner, type).
        for (uint32_t cur = ownerRow.firstSlot; cur != kInvalidSlotIndex; cur = table->slots.Data()[cur].nextSlot) {
            const uint32_t denseIdx = table->slots.Data()[cur].denseIndex;
            if (table->dense.Data()[denseIdx].localKey == localKey) {
                return Fail(ErrorCode::DuplicateKey, "duplicate component localKey");
            }
        }
    }
    // Validate initial fields before touching any slot or dense storage.
    for (size_t i = 0; i < initialFields.Size(); ++i) {
        const ComponentFieldEntry& entry = initialFields[i];
        if (!IsValidFieldId(entry.id)) {
            return Fail(ErrorCode::InvalidArgument, "invalid field id", static_cast<uint32_t>(i));
        }
        const FieldSchema* schema = kind->FindField(entry.id);
        if (!schema) {
            return Fail(ErrorCode::NotFound, "unknown field", static_cast<uint32_t>(i));
        }
        if (entry.value.kind != schema->kind || !entry.value.IsValidValue()) {
            return Fail(ErrorCode::IncompatibleContent, "field type or value invalid", static_cast<uint32_t>(i));
        }
        for (size_t j = 0; j < i; ++j) {
            if (initialFields[j].id == entry.id) {
                return Fail(ErrorCode::DuplicateKey, "duplicate field entry", static_cast<uint32_t>(i));
            }
        }
    }

    uint32_t reclaimableZombieSlots = 0u;
    if (hasStaleOwnerSlots) {
        for (uint32_t cur = ownerRow.firstSlot; cur != kInvalidSlotIndex; cur = table->slots.Data()[cur].nextSlot) {
            const SlotEntry& zombie = table->slots.Data()[cur];
            if (zombie.inUse && zombie.generation < m_maxSlotGeneration) {
                ++reclaimableZombieSlots;
            }
        }
    }
    if ((table->freeCount == 0u && reclaimableZombieSlots == 0u) ||
        (!hasStaleOwnerSlots && (table->freeHead == kInvalidSlotIndex || table->dense.Size() >= table->capacity))) {
        return Fail(ErrorCode::OutOfCapacity, "component slot capacity");
    }

    DenseRow row(m_alloc);
    if (!initialFields.IsEmpty()) {
        if (!row.fields.Reserve(initialFields.Size())) {
            return Fail(ErrorCode::OutOfMemory, "component fields");
        }
        for (size_t i = 0; i < initialFields.Size(); ++i) {
            Result<FieldValue> cloned = initialFields[i].value.Clone(m_alloc);
            if (!cloned) {
                return cloned.GetError();
            }
            if (!row.fields.TryPushBack(ComponentFieldEntry(initialFields[i].id, std::move(cloned.Value())))) {
                return Fail(ErrorCode::OutOfMemory, "component fields");
            }
        }
    }

    // All fallible validations and field allocations succeeded; reclaim dead previous occupant on this index.
    if (hasStaleOwnerSlots) {
        while (ownerRow.firstSlot != kInvalidSlotIndex) {
            const uint32_t zombieSlot = ownerRow.firstSlot;
            EraseSlotInternal(*table, zombieSlot);
        }
    }
    if (table->freeHead == kInvalidSlotIndex || table->freeCount == 0u || table->dense.Size() >= table->capacity) {
        return Fail(ErrorCode::OutOfCapacity, "component slot capacity");
    }

    const uint32_t slotIdx = table->freeHead;
    if (slotIdx >= table->slots.Size()) {
        return Fail(ErrorCode::InternalError, "corrupt free list");
    }
    SlotEntry& slot = table->slots.Data()[slotIdx];
    if (slot.inUse || slot.retired || slot.generation == 0u || slot.generation > m_maxSlotGeneration) {
        return Fail(ErrorCode::InternalError, "corrupt free slot");
    }
    const uint32_t prevFreeNext = slot.freeNext;
    table->freeHead = prevFreeNext;
    --table->freeCount;

    const uint32_t denseIdx = static_cast<uint32_t>(table->dense.Size());
    row.backSlot = slotIdx;
    row.owner = owner.local;
    row.localKey = localKey;
    row.configIndex = configIndex;
    row.enabled = enabled;
    row.effectiveActive = false;
    if (!table->dense.TryPushBack(std::move(row))) {
        slot.freeNext = prevFreeNext;
        table->freeHead = slotIdx;
        ++table->freeCount;
        return Fail(ErrorCode::OutOfCapacity, "component dense capacity");
    }

    if (!sameOwner) {
        ownerRow.owner = owner.local;
    }

    slot.owner = owner.local;
    slot.denseIndex = denseIdx;
    slot.prevSlot = ownerRow.lastSlot;
    slot.nextSlot = kInvalidSlotIndex;
    slot.freeNext = kInvalidSlotIndex;
    slot.inUse = true;

    if (ownerRow.lastSlot != kInvalidSlotIndex) {
        table->slots.Data()[ownerRow.lastSlot].nextSlot = slotIdx;
    } else {
        ownerRow.firstSlot = slotIdx;
    }
    ownerRow.lastSlot = slotIdx;
    ++ownerRow.count;
    ++ownerRow.structVersion;
    ++m_structureVersion;

    return ComponentRef{owner, type, slotIdx, slot.generation};
}

void ComponentSlotStore::EraseSlotInternal(TypeTable& table, uint32_t slotIdx) noexcept {
    if (slotIdx >= table.slots.Size()) {
        return;
    }
    SlotEntry& slot = table.slots.Data()[slotIdx];
    if (!slot.inUse || slot.denseIndex >= table.dense.Size() || table.dense.IsEmpty() ||
        slot.owner.Index() >= table.owners.Size()) {
        return;
    }
    OwnerRow& ownerRow = table.owners.Data()[slot.owner.Index()];
    if (slot.prevSlot != kInvalidSlotIndex) {
        table.slots.Data()[slot.prevSlot].nextSlot = slot.nextSlot;
    } else {
        ownerRow.firstSlot = slot.nextSlot;
    }
    if (slot.nextSlot != kInvalidSlotIndex) {
        table.slots.Data()[slot.nextSlot].prevSlot = slot.prevSlot;
    } else {
        ownerRow.lastSlot = slot.prevSlot;
    }
    if (ownerRow.count > 0u) {
        --ownerRow.count;
    }
    ++ownerRow.structVersion;
    ++m_structureVersion;

    const uint32_t denseIdx = slot.denseIndex;
    const uint32_t lastDense = static_cast<uint32_t>(table.dense.Size() - 1u);
    if (denseIdx != lastDense) {
        const uint32_t movedSlot = table.dense.Data()[lastDense].backSlot;
        table.dense.Data()[denseIdx] = std::move(table.dense.Data()[lastDense]);
        table.slots.Data()[movedSlot].denseIndex = denseIdx;
    }
    table.dense.PopBack();

    slot.inUse = false;
    slot.owner = {};
    slot.denseIndex = kInvalidSlotIndex;
    slot.prevSlot = kInvalidSlotIndex;
    slot.nextSlot = kInvalidSlotIndex;

    if (slot.generation >= m_maxSlotGeneration) {
        slot.retired = true;
        slot.freeNext = kInvalidSlotIndex;
        ++table.retiredCount;
    } else {
        ++slot.generation;
        slot.freeNext = table.freeHead;
        table.freeHead = slotIdx;
        ++table.freeCount;
    }
}

Result<void> ComponentSlotStore::Remove(ComponentRef ref, bool allowNonRemovable) noexcept {
    TypeTable* table = nullptr;
    Result<DenseRow*> resolved = ResolveMutable(ref, &table);
    if (!resolved) {
        return resolved.GetError();
    }
    const ComponentKindDesc* kind = m_registry.Find(ref.type);
    if (!kind) {
        return Fail(ErrorCode::InvalidHandle, "unregistered component type");
    }
    if (kind->nonRemovable && !allowNonRemovable) {
        return Fail(ErrorCode::InvalidState, "component is non-removable");
    }
    EraseSlotInternal(*table, ref.slot);
    return {};
}

void ComponentSlotStore::RemoveAllForEntity(EntityHandle entity) noexcept {
    if (!entity.IsValid()) {
        return;
    }
    const uint32_t idx = entity.Index();
    for (size_t t = 0; t < m_tables.Size(); ++t) {
        TypeTable& table = m_tables.Data()[t];
        if (idx >= table.owners.Size()) {
            continue;
        }
        OwnerRow& row = table.owners.Data()[idx];
        if (row.owner != entity) {
            continue;
        }
        while (row.firstSlot != kInvalidSlotIndex) {
            const uint32_t slotIdx = row.firstSlot;
            if (slotIdx >= table.slots.Size() || table.slots.Data()[slotIdx].owner != entity) {
                break;
            }
            EraseSlotInternal(table, slotIdx);
        }
    }
}

Result<ComponentRuntimeInfo> ComponentSlotStore::Resolve(ComponentRef ref) const noexcept {
    const TypeTable* table = nullptr;
    Result<const DenseRow*> row = ResolveConst(ref, &table);
    if (!row) {
        return row.GetError();
    }
    const SlotEntry& slot = table->slots.Data()[ref.slot];
    return ComponentRuntimeInfo{ref,
                                row.Value()->localKey,
                                row.Value()->configIndex,
                                slot.denseIndex,
                                row.Value()->enabled,
                                row.Value()->effectiveActive,
                                row.Value()->serviceHandle};
}

bool ComponentSlotStore::IsAlive(ComponentRef ref) const noexcept {
    return ResolveConst(ref).IsOk();
}

Result<ComponentRef> ComponentSlotStore::Find(EntityRef entity, TypeGUID type, ComponentKey localKey) const noexcept {
    if (m_entities.Key() == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid world key");
    }
    if (entity.world == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (entity.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(entity.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    if (!IsValidTypeGuid(type)) {
        return Fail(ErrorCode::InvalidArgument, "invalid component type");
    }
    const TypeTable* table = FindTable(type);
    if (!table || entity.local.Index() >= table->owners.Size()) {
        return Fail(ErrorCode::NotFound, "component type");
    }
    const OwnerRow& row = table->owners.Data()[entity.local.Index()];
    if (row.owner != entity.local || row.count == 0u) {
        return Fail(ErrorCode::NotFound, "component");
    }
    for (uint32_t cur = row.firstSlot; cur != kInvalidSlotIndex; cur = table->slots.Data()[cur].nextSlot) {
        const SlotEntry& slot = table->slots.Data()[cur];
        if (!slot.inUse || slot.owner != entity.local || slot.denseIndex >= table->dense.Size()) {
            continue;
        }
        const DenseRow& dense = table->dense.Data()[slot.denseIndex];
        if (localKey == kInvalidComponentKey || dense.localKey == localKey) {
            return ComponentRef{entity, type, cur, slot.generation};
        }
    }
    return Fail(ErrorCode::NotFound, "component");
}

Result<uint32_t> ComponentSlotStore::List(EntityRef entity, TypeGUID type, Span<ComponentRef> dst,
                                          uint32_t& outRequiredCount) const noexcept {
    outRequiredCount = 0u;
    if (m_entities.Key() == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid world key");
    }
    if (entity.world == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (entity.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(entity.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    if (!IsValidTypeGuid(type)) {
        return Fail(ErrorCode::InvalidArgument, "invalid component type");
    }
    const TypeTable* table = FindTable(type);
    if (!table || entity.local.Index() >= table->owners.Size()) {
        return 0u;
    }
    const OwnerRow& row = table->owners.Data()[entity.local.Index()];
    if (row.owner != entity.local || row.count == 0u) {
        return 0u;
    }
    outRequiredCount = row.count;
    if (dst.Size() < row.count) {
        return Fail(ErrorCode::BufferTooSmall, "list buffer too small", row.count);
    }
    uint32_t written = 0u;
    for (uint32_t cur = row.firstSlot; cur != kInvalidSlotIndex; cur = table->slots.Data()[cur].nextSlot) {
        const SlotEntry& slot = table->slots.Data()[cur];
        if (!slot.inUse || slot.owner != entity.local || written >= dst.Size()) {
            continue;
        }
        dst[written++] = ComponentRef{entity, type, cur, slot.generation};
    }
    return written;
}

Result<FieldValueView> ComponentSlotStore::ReadField(ComponentRef ref, FieldId fieldId) const noexcept {
    Result<const DenseRow*> row = ResolveConst(ref);
    if (!row) {
        return row.GetError();
    }
    if (!IsValidFieldId(fieldId)) {
        return Fail(ErrorCode::InvalidArgument, "invalid field id");
    }
    for (size_t i = 0; i < row.Value()->fields.Size(); ++i) {
        const ComponentFieldEntry& entry = row.Value()->fields.Data()[i];
        if (entry.id == fieldId) {
            return entry.value.View();
        }
    }
    return Fail(ErrorCode::NotFound, "field");
}

Result<void> ComponentSlotStore::ReadBatch(Span<const ComponentRef> refs, Span<const FieldId> fieldIds,
                                           Span<FieldValueView> dst, BatchError* outErr) const noexcept {
    if (outErr) {
        *outErr = {};
    }
    if (refs.Size() != fieldIds.Size() || refs.Size() > UINT32_MAX) {
        if (outErr) {
            *outErr = {ErrorCode::InvalidArgument, 0u, "refs/fields length mismatch"};
        }
        return Fail(ErrorCode::InvalidArgument, "refs/fields length mismatch", 0u);
    }
    if (dst.Size() < refs.Size()) {
        if (outErr) {
            *outErr = {ErrorCode::BufferTooSmall, 0u, "read batch output too small"};
        }
        return Fail(ErrorCode::BufferTooSmall, "read batch output too small", static_cast<uint32_t>(refs.Size()));
    }
    // Phase 1: validate every item before writing any output slot.
    for (size_t i = 0; i < refs.Size(); ++i) {
        Result<FieldValueView> val = ReadField(refs[i], fieldIds[i]);
        if (!val) {
            if (outErr) {
                *outErr = {val.Code(), static_cast<uint32_t>(i), val.GetError().message};
            }
            return Fail(val.Code(), val.GetError().message, static_cast<uint32_t>(i));
        }
    }
    // Phase 2: all entries valid, populate dst atomically.
    for (size_t i = 0; i < refs.Size(); ++i) {
        dst[i] = ReadField(refs[i], fieldIds[i]).Value();
    }
    return {};
}

Result<void> ComponentSlotStore::SetField(ComponentRef ref, FieldId fieldId, FieldValue value,
                                          FieldAccessDomain callerDomain) noexcept {
    Result<DenseRow*> row = ResolveMutable(ref);
    if (!row) {
        return row.GetError();
    }
    if (!IsValidFieldAccessDomain(callerDomain)) {
        return Fail(ErrorCode::InvalidArgument, "invalid field access domain");
    }
    if (!IsValidFieldId(fieldId)) {
        return Fail(ErrorCode::InvalidArgument, "invalid field id");
    }
    const ComponentKindDesc* kind = m_registry.Find(ref.type);
    if (!kind) {
        return Fail(ErrorCode::InvalidHandle, "unregistered component type");
    }
    const FieldSchema* schema = kind->FindField(fieldId);
    if (!schema) {
        return Fail(ErrorCode::NotFound, "unknown field");
    }
    if (callerDomain == FieldAccessDomain::Presentation && schema->writeDomain == FieldAccessDomain::Authoritative) {
        return Fail(ErrorCode::InvalidState, "presentation cannot mutate authoritative field");
    }
    if (value.kind != schema->kind || !value.IsValidValue()) {
        return Fail(ErrorCode::IncompatibleContent, "field type or value invalid");
    }
    if (value.kind == FieldValueKind::Utf8String &&
        value.stringValue.GetAllocator().instanceId != m_alloc.instanceId) {
        if (value.stringValue.IsEmpty()) {
            FieldValue empty(m_alloc);
            empty.kind = FieldValueKind::Utf8String;
            value = std::move(empty);
        } else {
            Result<FieldValue> cloned = value.Clone(m_alloc);
            if (!cloned) {
                return cloned.GetError();
            }
            value = std::move(cloned.Value());
        }
    }
    for (size_t i = 0; i < row.Value()->fields.Size(); ++i) {
        if (row.Value()->fields.Data()[i].id == fieldId) {
            row.Value()->fields.Data()[i].value = std::move(value);
            return {};
        }
    }
    size_t needed = 0u;
    if (!TryIncrementSize(row.Value()->fields.Size(), needed) || !GrowArrayChecked(row.Value()->fields, needed) ||
        !row.Value()->fields.TryPushBack(ComponentFieldEntry(fieldId, std::move(value)))) {
        return Fail(ErrorCode::OutOfMemory, "component field insert");
    }
    return {};
}

Result<void> ComponentSlotStore::SetEnabled(ComponentRef ref, bool enabled) noexcept {
    Result<DenseRow*> row = ResolveMutable(ref);
    if (!row) {
        return row.GetError();
    }
    row.Value()->enabled = enabled;
    return {};
}

Result<void> ComponentSlotStore::SetEffectiveActive(ComponentRef ref, bool effectiveActive) noexcept {
    Result<DenseRow*> row = ResolveMutable(ref);
    if (!row) {
        return row.GetError();
    }
    row.Value()->effectiveActive = effectiveActive;
    return {};
}

Result<void> ComponentSlotStore::SetServiceHandle(ComponentRef ref, uint64_t serviceHandle) noexcept {
    Result<DenseRow*> row = ResolveMutable(ref);
    if (!row) {
        return row.GetError();
    }
    row.Value()->serviceHandle = serviceHandle;
    return {};
}

Result<bool> ComponentSlotStore::IsEnabled(ComponentRef ref) const noexcept {
    Result<const DenseRow*> row = ResolveConst(ref);
    if (!row) {
        return row.GetError();
    }
    return row.Value()->enabled;
}

Result<bool> ComponentSlotStore::IsEffectiveActive(ComponentRef ref) const noexcept {
    Result<const DenseRow*> row = ResolveConst(ref);
    if (!row) {
        return row.GetError();
    }
    return row.Value()->effectiveActive;
}

Result<void> ComponentSlotStore::ValidateEntityDependencies(EntityHandle entity) const noexcept {
    if (!m_entities.IsAlive(entity)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    for (size_t t = 0; t < m_tables.Size(); ++t) {
        const TypeTable& table = m_tables.Data()[t];
        if (entity.Index() >= table.owners.Size()) {
            continue;
        }
        const OwnerRow& row = table.owners.Data()[entity.Index()];
        if (row.owner != entity || row.count == 0u) {
            continue;
        }
        const ComponentKindDesc* kind = m_registry.Find(table.type);
        if (!kind) {
            continue;
        }
        for (size_t d = 0; d < kind->requiredTypes.Size(); ++d) {
            const TypeGUID req = kind->requiredTypes.Data()[d];
            if (req == kBuiltinTransformTypeGuid) {
                continue;
            }
            if (EntityComponentCount(entity, req) == 0u) {
                return Fail(ErrorCode::MissingDependency, "missing required component dependency");
            }
        }
    }
    return {};
}

Result<void> ComponentSlotStore::CloneFields(ComponentRef ref, AllocatorContext allocator,
                                             Array<ComponentFieldEntry>& outFields) const noexcept {
    Result<const DenseRow*> row = ResolveConst(ref);
    if (!row) {
        return row.GetError();
    }
    if (row.Value()->fields.IsEmpty()) {
        outFields.Clear();
        return {};
    }
    Array<ComponentFieldEntry> staged(allocator);
    if (!staged.Reserve(row.Value()->fields.Size())) {
        return Fail(ErrorCode::OutOfMemory, "clone component fields");
    }
    for (size_t i = 0; i < row.Value()->fields.Size(); ++i) {
        const ComponentFieldEntry& src = row.Value()->fields.Data()[i];
        Result<FieldValue> cloned = src.value.Clone(allocator);
        if (!cloned) {
            return cloned.GetError();
        }
        if (!staged.TryPushBack(ComponentFieldEntry(src.id, std::move(cloned.Value())))) {
            return Fail(ErrorCode::OutOfMemory, "clone component fields");
        }
    }
    outFields = std::move(staged);
    return {};
}

uint32_t ComponentSlotStore::Capacity(TypeGUID type) const noexcept {
    const TypeTable* table = FindTable(type);
    return table ? table->capacity : 0u;
}

uint32_t ComponentSlotStore::ActiveCount(TypeGUID type) const noexcept {
    const TypeTable* table = FindTable(type);
    return table ? static_cast<uint32_t>(table->dense.Size()) : 0u;
}

uint32_t ComponentSlotStore::AvailableSlots(TypeGUID type) const noexcept {
    const TypeTable* table = FindTable(type);
    return table ? table->freeCount : 0u;
}

uint32_t ComponentSlotStore::RetiredSlots(TypeGUID type) const noexcept {
    const TypeTable* table = FindTable(type);
    return table ? table->retiredCount : 0u;
}

uint32_t ComponentSlotStore::EntityComponentCount(EntityHandle entity, TypeGUID type) const noexcept {
    if (!m_entities.IsAlive(entity)) {
        return 0u;
    }
    const TypeTable* table = FindTable(type);
    if (!table || entity.Index() >= table->owners.Size()) {
        return 0u;
    }
    const OwnerRow& row = table->owners.Data()[entity.Index()];
    return row.owner == entity ? row.count : 0u;
}

uint64_t ComponentSlotStore::OwnerStructureVersion(EntityHandle entity, TypeGUID type) const noexcept {
    if (!m_entities.IsAlive(entity)) {
        return 0u;
    }
    const TypeTable* table = FindTable(type);
    if (!table || entity.Index() >= table->owners.Size()) {
        return 0u;
    }
    const OwnerRow& row = table->owners.Data()[entity.Index()];
    return row.owner == entity ? row.structVersion : 0u;
}

} // namespace nova::scene
