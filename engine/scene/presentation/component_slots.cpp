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
    return arr.Reserve(nextCap);
}

[[nodiscard]] bool IsValidFieldValueKind(FieldValueKind kind) noexcept {
    const uint16_t raw = static_cast<uint16_t>(kind);
    return raw >= 1u && raw <= 7u;
}

} // namespace

Result<void> ComponentKindDesc::AddRequiredType(TypeGUID depType) noexcept {
    if (!IsValidTypeGuid(depType)) {
        return Fail(ErrorCode::InvalidArgument, "dependency type");
    }
    for (size_t i = 0; i < requiredTypes.Size(); ++i) {
        if (requiredTypes.Data()[i] == depType) {
            return Fail(ErrorCode::DuplicateKey, "duplicate dependency");
        }
    }
    if (!GrowArrayChecked(requiredTypes, requiredTypes.Size() + 1u) || !requiredTypes.TryPushBack(depType)) {
        return Fail(ErrorCode::OutOfMemory, "required types");
    }
    return {};
}

Result<void> ComponentKindDesc::AddField(FieldSchema schema) noexcept {
    if (!IsValidFieldId(schema.id) || !IsValidFieldValueKind(schema.kind)) {
        return Fail(ErrorCode::InvalidArgument, "field schema");
    }
    if (FindField(schema.id) != nullptr) {
        return Fail(ErrorCode::DuplicateKey, "duplicate field schema");
    }
    if (!GrowArrayChecked(fields, fields.Size() + 1u) || !fields.TryPushBack(schema)) {
        return Fail(ErrorCode::OutOfMemory, "field schemas");
    }
    return {};
}

const FieldSchema* ComponentKindDesc::FindField(FieldId id) const noexcept {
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
            (void)out.requiredTypes.TryPushBack(requiredTypes.Data()[i]);
        }
    }
    if (!fields.IsEmpty()) {
        if (!out.fields.Reserve(fields.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone fields");
        }
        for (size_t i = 0; i < fields.Size(); ++i) {
            (void)out.fields.TryPushBack(fields.Data()[i]);
        }
    }
    return out;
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
    for (uint32_t i = 0; i < static_cast<uint32_t>(m_topoOrder.Size()); ++i) {
        if (m_topoOrder.Data()[i] == type) {
            return i;
        }
    }
    return UINT32_MAX;
}

Result<void> ComponentRegistry::RebuildTopologicalOrder() noexcept {
    const size_t n = m_kinds.Size();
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
        (void)order.TryPushBack(chosen);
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
    if (!IsValidTypeGuid(desc.typeGuid) || desc.schemaVersion == 0u) {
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
        if (!IsValidFieldId(f.id) || !IsValidFieldValueKind(f.kind)) {
            return Fail(ErrorCode::InvalidArgument, "field schema");
        }
        for (size_t j = 0; j < i; ++j) {
            if (desc.fields.Data()[j].id == f.id) {
                return Fail(ErrorCode::DuplicateKey, "duplicate field schema");
            }
        }
    }

    if (!GrowArrayChecked(m_kinds, m_kinds.Size() + 1u) || !m_kinds.TryPushBack(std::move(desc))) {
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

ComponentSlotStore::TypeTable* ComponentSlotStore::FindTable(TypeGUID type) noexcept {
    for (size_t i = 0; i < m_tables.Size(); ++i) {
        if (m_tables.Data()[i].type == type) {
            return &m_tables.Data()[i];
        }
    }
    return nullptr;
}

const ComponentSlotStore::TypeTable* ComponentSlotStore::FindTable(TypeGUID type) const noexcept {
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
    if (!m_registry.IsRegistered(type)) {
        return Fail(ErrorCode::NotFound, "unregistered component type");
    }
    if (!slotCapacity || !m_entities.Capacity()) {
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
    if (!GrowArrayChecked(m_tables, m_tables.Size() + 1u) || !m_tables.TryPushBack(std::move(table))) {
        return Fail(ErrorCode::OutOfMemory, "component tables");
    }
    return {};
}

Result<ComponentSlotStore::DenseRow*> ComponentSlotStore::ResolveMutable(ComponentRef ref,
                                                                         TypeTable** outTable) noexcept {
    if (ref.entity.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(ref.entity.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    TypeTable* table = FindTable(ref.type);
    if (!table || ref.slot >= table->slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "component slot range");
    }
    const SlotEntry& slot = table->slots.Data()[ref.slot];
    if (!slot.inUse || slot.retired || slot.generation != ref.slotGeneration) {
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
    if (ref.entity.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(ref.entity.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    const TypeTable* table = FindTable(ref.type);
    if (!table || ref.slot >= table->slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "component slot range");
    }
    const SlotEntry& slot = table->slots.Data()[ref.slot];
    if (!slot.inUse || slot.retired || slot.generation != ref.slotGeneration) {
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
    if (owner.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(owner.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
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
    OwnerRow& ownerRow = table->owners.Data()[owner.local.Index()];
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
    // Validate initial fields before touching any slot or dense storage.
    for (size_t i = 0; i < initialFields.Size(); ++i) {
        const ComponentFieldEntry& entry = initialFields[i];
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
    if (table->freeHead == kInvalidSlotIndex || table->dense.Size() >= table->capacity) {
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
            (void)row.fields.TryPushBack(ComponentFieldEntry(initialFields[i].id, std::move(cloned.Value())));
        }
    }

    const uint32_t slotIdx = table->freeHead;
    SlotEntry& slot = table->slots.Data()[slotIdx];
    table->freeHead = slot.freeNext;
    --table->freeCount;

    const uint32_t denseIdx = static_cast<uint32_t>(table->dense.Size());
    row.backSlot = slotIdx;
    row.owner = owner.local;
    row.localKey = localKey;
    row.configIndex = configIndex;
    row.enabled = enabled;
    row.effectiveActive = false;
    (void)table->dense.TryPushBack(std::move(row));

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
    SlotEntry& slot = table.slots.Data()[slotIdx];
    if (!slot.inUse) {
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
    --ownerRow.count;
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
    const ComponentKindDesc* kind = m_registry.Find(ref.type);
    if (!kind) {
        return Fail(ErrorCode::InvalidHandle, "unregistered component type");
    }
    TypeTable* table = nullptr;
    Result<DenseRow*> resolved = ResolveMutable(ref, &table);
    if (!resolved) {
        return resolved.GetError();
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
        while (row.firstSlot != kInvalidSlotIndex) {
            const uint32_t slotIdx = row.firstSlot;
            if (table.slots.Data()[slotIdx].owner != entity) {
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
    if (entity.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(entity.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    const TypeTable* table = FindTable(type);
    if (!table) {
        return Fail(ErrorCode::NotFound, "component type");
    }
    const OwnerRow& row = table->owners.Data()[entity.local.Index()];
    for (uint32_t cur = row.firstSlot; cur != kInvalidSlotIndex; cur = table->slots.Data()[cur].nextSlot) {
        const SlotEntry& slot = table->slots.Data()[cur];
        if (slot.owner != entity.local) {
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
    if (entity.world != m_entities.Key()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!m_entities.IsAlive(entity.local)) {
        return Fail(ErrorCode::InvalidHandle, "dead entity");
    }
    const TypeTable* table = FindTable(type);
    if (!table) {
        return 0u;
    }
    const OwnerRow& row = table->owners.Data()[entity.local.Index()];
    outRequiredCount = row.count;
    if (dst.Size() < row.count) {
        return Fail(ErrorCode::BufferTooSmall, "list buffer too small", row.count);
    }
    uint32_t written = 0u;
    for (uint32_t cur = row.firstSlot; cur != kInvalidSlotIndex; cur = table->slots.Data()[cur].nextSlot) {
        const SlotEntry& slot = table->slots.Data()[cur];
        dst[written++] = ComponentRef{entity, type, cur, slot.generation};
    }
    return written;
}

Result<FieldValueView> ComponentSlotStore::ReadField(ComponentRef ref, FieldId fieldId) const noexcept {
    Result<const DenseRow*> row = ResolveConst(ref);
    if (!row) {
        return row.GetError();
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
    if (refs.Size() != fieldIds.Size()) {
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
    Result<DenseRow*> row = ResolveMutable(ref);
    if (!row) {
        return row.GetError();
    }
    for (size_t i = 0; i < row.Value()->fields.Size(); ++i) {
        if (row.Value()->fields.Data()[i].id == fieldId) {
            row.Value()->fields.Data()[i].value = std::move(value);
            return {};
        }
    }
    if (!GrowArrayChecked(row.Value()->fields, row.Value()->fields.Size() + 1u) ||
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
        if (table.owners.Data()[entity.Index()].count == 0u) {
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
    outFields.Clear();
    if (row.Value()->fields.IsEmpty()) {
        return {};
    }
    if (!outFields.Reserve(row.Value()->fields.Size())) {
        return Fail(ErrorCode::OutOfMemory, "clone component fields");
    }
    for (size_t i = 0; i < row.Value()->fields.Size(); ++i) {
        const ComponentFieldEntry& src = row.Value()->fields.Data()[i];
        Result<FieldValue> cloned = src.value.Clone(allocator);
        if (!cloned) {
            return cloned.GetError();
        }
        (void)outFields.TryPushBack(ComponentFieldEntry(src.id, std::move(cloned.Value())));
    }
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
    return table->owners.Data()[entity.Index()].count;
}

uint64_t ComponentSlotStore::OwnerStructureVersion(EntityHandle entity, TypeGUID type) const noexcept {
    if (!m_entities.IsAlive(entity)) {
        return 0u;
    }
    const TypeTable* table = FindTable(type);
    if (!table || entity.Index() >= table->owners.Size()) {
        return 0u;
    }
    return table->owners.Data()[entity.Index()].structVersion;
}

} // namespace nova::scene
