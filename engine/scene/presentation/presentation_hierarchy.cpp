#include "presentation_hierarchy.hpp"
#include <math.h>

namespace nova::scene {
namespace {

template <typename T>
[[nodiscard]] bool GrowArrayChecked(Array<T>& arr, size_t minNeeded) noexcept {
    if (arr.Capacity() >= minNeeded) {
        return true;
    }
    size_t nextCap = arr.Capacity() == 0u ? 8u : arr.Capacity();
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

[[nodiscard]] bool IsFiniteTransform(const Transform2D& m) noexcept {
    return isfinite(m.m00) && isfinite(m.m01) && isfinite(m.m02) && isfinite(m.m10) && isfinite(m.m11) &&
           isfinite(m.m12);
}

[[nodiscard]] bool OrderBefore(uint32_t orderA, uint64_t seqA, uint32_t orderB, uint64_t seqB) noexcept {
    return orderA != orderB ? (orderA < orderB) : (seqA < seqB);
}

struct CandidateNode {
    bool alive = false;
    bool spawnedInBatch = false;
    bool pendingDestroy = false;
    bool reparented = false;
    EntityHandle existingHandle{};
    TempBatchKey tempKey = 0u;
    EntityUUID uuid{};
    uint32_t parentCand = UINT32_MAX;
    uint32_t firstChildCand = UINT32_MAX;
    uint32_t lastChildCand = UINT32_MAX;
    uint32_t prevSiblingCand = UINT32_MAX;
    uint32_t nextSiblingCand = UINT32_MAX;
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
};

struct CandidateComp {
    bool isNew = false;
    bool removed = false;
    bool enabled = true;
    bool initialEffectiveActive = false;
    bool finalEffectiveActive = false;
    ComponentRef existingRef{};
    TempBatchKey tempKey = 0u;
    uint32_t ownerCand = UINT32_MAX;
    TypeGUID type = kInvalidTypeGuid;
    ComponentKey localKey = kInvalidComponentKey;
    uint32_t configIndex = 0u;
    uint32_t addCmdIndex = UINT32_MAX;
};

struct CandidateFieldEdit {
    uint32_t compCandIdx = UINT32_MAX;
    uint32_t cmdIndex = UINT32_MAX;
};

void CandDetach(Array<CandidateNode>& nodes, uint32_t idx) noexcept {
    CandidateNode& node = nodes.Data()[idx];
    if (node.prevSiblingCand != UINT32_MAX) {
        nodes.Data()[node.prevSiblingCand].nextSiblingCand = node.nextSiblingCand;
    } else if (node.parentCand != UINT32_MAX) {
        nodes.Data()[node.parentCand].firstChildCand = node.nextSiblingCand;
    }
    if (node.nextSiblingCand != UINT32_MAX) {
        nodes.Data()[node.nextSiblingCand].prevSiblingCand = node.prevSiblingCand;
    } else if (node.parentCand != UINT32_MAX) {
        nodes.Data()[node.parentCand].lastChildCand = node.prevSiblingCand;
    }
    node.parentCand = UINT32_MAX;
    node.prevSiblingCand = UINT32_MAX;
    node.nextSiblingCand = UINT32_MAX;
}

void CandAttachOrdered(Array<CandidateNode>& nodes, uint32_t childIdx, uint32_t parentIdx) noexcept {
    CandidateNode& child = nodes.Data()[childIdx];
    child.parentCand = parentIdx;
    child.prevSiblingCand = UINT32_MAX;
    child.nextSiblingCand = UINT32_MAX;
    if (parentIdx == UINT32_MAX) {
        return;
    }
    CandidateNode& parent = nodes.Data()[parentIdx];
    uint32_t cur = parent.firstChildCand;
    while (cur != UINT32_MAX &&
           !OrderBefore(child.siblingOrder, child.insertionSeq, nodes.Data()[cur].siblingOrder,
                        nodes.Data()[cur].insertionSeq)) {
        cur = nodes.Data()[cur].nextSiblingCand;
    }
    if (cur == UINT32_MAX) {
        child.prevSiblingCand = parent.lastChildCand;
        if (parent.lastChildCand != UINT32_MAX) {
            nodes.Data()[parent.lastChildCand].nextSiblingCand = childIdx;
        } else {
            parent.firstChildCand = childIdx;
        }
        parent.lastChildCand = childIdx;
    } else {
        const uint32_t prev = nodes.Data()[cur].prevSiblingCand;
        child.prevSiblingCand = prev;
        child.nextSiblingCand = cur;
        nodes.Data()[cur].prevSiblingCand = childIdx;
        if (prev != UINT32_MAX) {
            nodes.Data()[prev].nextSiblingCand = childIdx;
        } else {
            parent.firstChildCand = childIdx;
        }
    }
}

[[nodiscard]] Result<Transform2D> ComputeWorldNow(const Array<CandidateNode>& nodes, uint32_t idx) noexcept {
    uint32_t chain[kMaxPresentationHierarchyDepth + 4u];
    uint32_t len = 0u;
    uint32_t cur = idx;
    while (cur != UINT32_MAX) {
        if (len >= kMaxPresentationHierarchyDepth + 2u) {
            return Fail(ErrorCode::OutOfCapacity, "hierarchy depth");
        }
        chain[len++] = cur;
        cur = nodes.Data()[cur].parentCand;
    }
    Transform2D acc = Transform2D::Identity();
    for (uint32_t i = len; i > 0u; --i) {
        acc = acc.Compose(nodes.Data()[chain[i - 1u]].local);
        if (!IsFiniteTransform(acc)) {
            return Fail(ErrorCode::Overflow, "world matrix overflow");
        }
    }
    return acc;
}

[[nodiscard]] bool MarkSubtreePendingDestroy(Array<CandidateNode>& nodes, uint32_t rootIdx,
                                             Array<uint32_t>& stack) noexcept {
    stack.Clear();
    if (!GrowArrayChecked(stack, 1u) || !stack.TryPushBack(rootIdx)) {
        return false;
    }
    while (!stack.IsEmpty()) {
        const uint32_t cur = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        CandidateNode& node = nodes.Data()[cur];
        if (node.pendingDestroy) {
            continue;
        }
        node.pendingDestroy = true;
        for (uint32_t c = node.firstChildCand; c != UINT32_MAX; c = nodes.Data()[c].nextSiblingCand) {
            if (!GrowArrayChecked(stack, stack.Size() + 1u) || !stack.TryPushBack(c)) {
                return false;
            }
        }
    }
    return true;
}

} // namespace

const PresentationNodeSnapshot* PresentationSnapshot::FindByEntity(EntityRef ref) const noexcept {
    for (size_t i = 0; i < nodes.Size(); ++i) {
        if (nodes.Data()[i].entity == ref) {
            return &nodes.Data()[i];
        }
    }
    return nullptr;
}

const PresentationNodeSnapshot* PresentationSnapshot::FindByUuid(EntityUUID uuid) const noexcept {
    if (!uuid.Valid()) {
        return nullptr;
    }
    for (size_t i = 0; i < nodes.Size(); ++i) {
        if (nodes.Data()[i].uuid == uuid) {
            return &nodes.Data()[i];
        }
    }
    return nullptr;
}

SceneCommand SceneCommand::MakeSpawn(AllocatorContext allocator, EntityUUID id, TempBatchKey outTempKey,
                                     Transform2D localMat, uint32_t order, bool active, bool visible,
                                     ColorLinearRGBA localTint) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SpawnEntity;
    cmd.uuid = id;
    cmd.entityTempKey = outTempKey;
    cmd.local = localMat;
    cmd.siblingOrder = order;
    cmd.flag = active;
    cmd.visibleFlag = visible;
    cmd.tint = localTint;
    return cmd;
}

SceneCommand SceneCommand::MakeDestroy(AllocatorContext allocator, EntityRef target) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::DestroyEntity;
    cmd.entity = target;
    return cmd;
}

SceneCommand SceneCommand::MakeSetLocal(AllocatorContext allocator, EntityRef target, Transform2D localMat) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetLocal;
    cmd.entity = target;
    cmd.local = localMat;
    return cmd;
}

SceneCommand SceneCommand::MakeSetLocalTemp(AllocatorContext allocator, TempBatchKey targetTemp,
                                            Transform2D localMat) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetLocal;
    cmd.entityTempKey = targetTemp;
    cmd.local = localMat;
    return cmd;
}

SceneCommand SceneCommand::MakeSetParent(AllocatorContext allocator, EntityRef child, EntityRef newParent,
                                         bool keepWorldTransform, bool reparentToRoot, bool setOrder,
                                         uint32_t order) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetParent;
    cmd.entity = child;
    cmd.parent = newParent;
    cmd.parentIsRoot = reparentToRoot;
    cmd.keepWorld = keepWorldTransform;
    cmd.updateSiblingOrder = setOrder;
    cmd.siblingOrder = order;
    return cmd;
}

SceneCommand SceneCommand::MakeSetParentTemp(AllocatorContext allocator, TempBatchKey childTemp, EntityRef newParent,
                                             TempBatchKey parentTemp, bool keepWorldTransform, bool reparentToRoot,
                                             bool setOrder, uint32_t order) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetParent;
    cmd.entityTempKey = childTemp;
    cmd.parent = newParent;
    cmd.parentTempKey = parentTemp;
    cmd.parentIsRoot = reparentToRoot;
    cmd.keepWorld = keepWorldTransform;
    cmd.updateSiblingOrder = setOrder;
    cmd.siblingOrder = order;
    return cmd;
}

SceneCommand SceneCommand::MakeSetActive(AllocatorContext allocator, EntityRef target, bool active) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetActive;
    cmd.entity = target;
    cmd.flag = active;
    return cmd;
}

SceneCommand SceneCommand::MakeSetActiveTemp(AllocatorContext allocator, TempBatchKey targetTemp,
                                             bool active) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetActive;
    cmd.entityTempKey = targetTemp;
    cmd.flag = active;
    return cmd;
}

SceneCommand SceneCommand::MakeSetVisible(AllocatorContext allocator, EntityRef target, bool visible) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetVisible;
    cmd.entity = target;
    cmd.visibleFlag = visible;
    return cmd;
}

SceneCommand SceneCommand::MakeSetTint(AllocatorContext allocator, EntityRef target,
                                       ColorLinearRGBA localTint) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetTint;
    cmd.entity = target;
    cmd.tint = localTint;
    return cmd;
}

SceneCommand SceneCommand::MakeAddComponent(AllocatorContext allocator, EntityRef owner, TypeGUID type,
                                            ComponentKey localKey, bool enabled, TempBatchKey outCompTempKey,
                                            uint32_t cfgIndex) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::AddComponent;
    cmd.entity = owner;
    cmd.componentType = type;
    cmd.componentKey = localKey;
    cmd.flag = enabled;
    cmd.componentTempKey = outCompTempKey;
    cmd.configIndex = cfgIndex;
    return cmd;
}

SceneCommand SceneCommand::MakeAddComponentTemp(AllocatorContext allocator, TempBatchKey ownerTemp, TypeGUID type,
                                                ComponentKey localKey, bool enabled, TempBatchKey outCompTempKey,
                                                uint32_t cfgIndex) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::AddComponent;
    cmd.entityTempKey = ownerTemp;
    cmd.componentType = type;
    cmd.componentKey = localKey;
    cmd.flag = enabled;
    cmd.componentTempKey = outCompTempKey;
    cmd.configIndex = cfgIndex;
    return cmd;
}

SceneCommand SceneCommand::MakeRemoveComponent(AllocatorContext allocator, ComponentRef ref) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::RemoveComponent;
    cmd.componentRef = ref;
    return cmd;
}

SceneCommand SceneCommand::MakeSetComponentEnabled(AllocatorContext allocator, ComponentRef ref,
                                                   bool enabled) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetComponentEnabled;
    cmd.componentRef = ref;
    cmd.flag = enabled;
    return cmd;
}

SceneCommand SceneCommand::MakeSetComponentEnabledTemp(AllocatorContext allocator, TempBatchKey compTemp,
                                                       bool enabled) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetComponentEnabled;
    cmd.componentTempKey = compTemp;
    cmd.flag = enabled;
    return cmd;
}

SceneCommand SceneCommand::MakeSetField(AllocatorContext allocator, ComponentRef ref, FieldId field, FieldValue value,
                                        FieldAccessDomain domain) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetField;
    cmd.componentRef = ref;
    cmd.fieldId = field;
    cmd.fieldValue = std::move(value);
    cmd.callerDomain = domain;
    return cmd;
}

SceneCommand SceneCommand::MakeSetFieldTemp(AllocatorContext allocator, TempBatchKey compTemp, FieldId field,
                                            FieldValue value, FieldAccessDomain domain) noexcept {
    SceneCommand cmd(allocator);
    cmd.kind = SceneCommandKind::SetField;
    cmd.componentTempKey = compTemp;
    cmd.fieldId = field;
    cmd.fieldValue = std::move(value);
    cmd.callerDomain = domain;
    return cmd;
}

void BatchCommitReceipt::Clear() noexcept {
    commitVersion = 0u;
    topologyVersion = 0u;
    error = {};
    entities.Clear();
    components.Clear();
    notifications.Clear();
}

EntityRef BatchCommitReceipt::FindEntity(TempBatchKey key) const noexcept {
    if (!key) {
        return {};
    }
    for (size_t i = 0; i < entities.Size(); ++i) {
        if (entities.Data()[i].tempKey == key) {
            return entities.Data()[i].entity;
        }
    }
    return {};
}

ComponentRef BatchCommitReceipt::FindComponent(TempBatchKey key) const noexcept {
    if (!key) {
        return {};
    }
    for (size_t i = 0; i < components.Size(); ++i) {
        if (components.Data()[i].tempKey == key) {
            return components.Data()[i].component;
        }
    }
    return {};
}

PresentationScene::PresentationScene(WorldKey worldKey, uint32_t entityCapacity, const ComponentRegistry& registry,
                                     AllocatorContext allocator, uint32_t maxSlotGeneration) noexcept
    : m_alloc(allocator), m_registry(registry), m_entityCapacity(entityCapacity),
      m_entities(entityCapacity <= kMaxEntities ? entityCapacity : 0u, worldKey),
      m_components(m_entities, registry, allocator, maxSlotGeneration), m_nodes(allocator),
      m_lastNotifications(allocator) {}

Result<void> PresentationScene::Initialize(uint32_t maxNotificationsPerCommit) noexcept {
    if (m_initialized) {
        return {};
    }
    if (!m_entities.Key() || !m_entityCapacity || m_entityCapacity > kMaxEntities || !maxNotificationsPerCommit) {
        return Fail(ErrorCode::InvalidArgument, "presentation scene init");
    }
    if (!PrepareColumn(m_nodes, m_entityCapacity, PresentationNode{}) ||
        !m_lastNotifications.Reserve(maxNotificationsPerCommit)) {
        m_nodes.Reset();
        m_lastNotifications.Reset();
        return Fail(ErrorCode::OutOfMemory, "presentation scene columns");
    }
    m_maxNotificationsPerCommit = maxNotificationsPerCommit;
    m_initialized = true;
    return {};
}

Result<void> PresentationScene::ReserveComponentType(TypeGUID type, uint32_t slotCapacity) noexcept {
    if (!m_initialized) {
        return Fail(ErrorCode::InvalidState, "scene not initialized");
    }
    return m_components.ReserveType(type, slotCapacity);
}

const PresentationNode* PresentationScene::GetNode(EntityRef ref) const noexcept {
    if (!m_initialized || ref.world != World() || !m_entities.IsAlive(ref.local)) {
        return nullptr;
    }
    const PresentationNode& node = m_nodes.Data()[ref.local.Index()];
    return node.self == ref.local ? &node : nullptr;
}

const PresentationNode* PresentationScene::GetNodeByHandle(EntityHandle handle) const noexcept {
    if (!m_initialized || !m_entities.IsAlive(handle)) {
        return nullptr;
    }
    const PresentationNode& node = m_nodes.Data()[handle.Index()];
    return node.self == handle ? &node : nullptr;
}

EntityRef PresentationScene::ResolveUuid(EntityUUID uuid) const noexcept {
    if (!m_initialized || !uuid.Valid()) {
        return {};
    }
    const uint32_t high = m_entities.HighWaterMark();
    for (uint32_t i = 0; i < high; ++i) {
        const EntityHandle h = m_entities.At(i);
        if (h.IsValid() && m_nodes.Data()[i].self == h && m_nodes.Data()[i].uuid == uuid) {
            return EntityRef{World(), h};
        }
    }
    return {};
}

bool PresentationScene::IsAlive(EntityRef ref) const noexcept {
    return GetNode(ref) != nullptr;
}

void PresentationScene::DetachNode(Array<PresentationNode>& nodes, uint32_t childIdx) noexcept {
    PresentationNode& node = nodes.Data()[childIdx];
    if (node.prevSibling.IsValid()) {
        nodes.Data()[node.prevSibling.Index()].nextSibling = node.nextSibling;
    } else if (node.parent.IsValid()) {
        nodes.Data()[node.parent.Index()].firstChild = node.nextSibling;
    }
    if (node.nextSibling.IsValid()) {
        nodes.Data()[node.nextSibling.Index()].prevSibling = node.prevSibling;
    } else if (node.parent.IsValid()) {
        nodes.Data()[node.parent.Index()].lastChild = node.prevSibling;
    }
    node.parent = {};
    node.prevSibling = {};
    node.nextSibling = {};
}

void PresentationScene::InsertChildOrdered(Array<PresentationNode>& nodes, uint32_t childIdx,
                                           uint32_t parentIdx) noexcept {
    PresentationNode& child = nodes.Data()[childIdx];
    PresentationNode& parent = nodes.Data()[parentIdx];
    child.parent = parent.self;
    child.prevSibling = {};
    child.nextSibling = {};

    EntityHandle cur = parent.firstChild;
    while (cur.IsValid()) {
        const PresentationNode& curNode = nodes.Data()[cur.Index()];
        if (OrderBefore(child.siblingOrder, child.insertionSeq, curNode.siblingOrder, curNode.insertionSeq)) {
            break;
        }
        cur = curNode.nextSibling;
    }
    if (!cur.IsValid()) {
        child.prevSibling = parent.lastChild;
        if (parent.lastChild.IsValid()) {
            nodes.Data()[parent.lastChild.Index()].nextSibling = child.self;
        } else {
            parent.firstChild = child.self;
        }
        parent.lastChild = child.self;
    } else {
        PresentationNode& curNode = nodes.Data()[cur.Index()];
        const EntityHandle prev = curNode.prevSibling;
        child.prevSibling = prev;
        child.nextSibling = cur;
        curNode.prevSibling = child.self;
        if (prev.IsValid()) {
            nodes.Data()[prev.Index()].nextSibling = child.self;
        } else {
            parent.firstChild = child.self;
        }
    }
}

namespace {

template <typename T>
auto VisualChannel(T& n, VisualScalar field) noexcept -> decltype(&n.local.m02) {
    switch (field) {
        case VisualScalar::LocalX: return &n.local.m02;
        case VisualScalar::LocalY: return &n.local.m12;
        case VisualScalar::Opacity: return &n.localTint.a;
        case VisualScalar::Red: return &n.localTint.r;
        case VisualScalar::Green: return &n.localTint.g;
        case VisualScalar::Blue: return &n.localTint.b;
        case VisualScalar::Basis00: return &n.local.m00;
        case VisualScalar::Basis01: return &n.local.m01;
        case VisualScalar::Basis10: return &n.local.m10;
        case VisualScalar::Basis11: return &n.local.m11;
    }
    return nullptr;
}

} // namespace

ErrorCode PresentationScene::ReadVisualScalar(EntityRef target, VisualScalar field, float& out) const noexcept {
    const auto* node = GetNode(target);
    if (!node) return ErrorCode::StaleLease;
    const float* channel = VisualChannel(*node, field);
    if (!channel) return ErrorCode::InvalidArgument;
    out = *channel;
    return ErrorCode::Ok;
}

ErrorCode PresentationScene::ApplyVisualScalars(Span<VisualScalarWrite> writes) noexcept {
    if (writes.IsEmpty()) return ErrorCode::Ok;
    if (!m_initialized || m_commitVersion == UINT64_MAX) return ErrorCode::InvalidState;
    for (const auto& w : writes) {
        const auto* node = GetNode(w.target);
        if (!node) return ErrorCode::StaleLease;
        if (!isfinite(w.value) || !VisualChannel(*node, w.field)) return ErrorCode::InvalidArgument;
    }
    // No callbacks or allocation while the candidate is visible to this single writer.
    // Use caller-owned scratch as an undo log. Reverse order also handles repeated fields.
    const auto exchange = [this](VisualScalarWrite& w) noexcept {
        auto& node = m_nodes.Data()[w.target.local.Index()];
        float* dst = VisualChannel(node, w.field);
        const float previous = *dst;
        *dst = w.value;
        w.value = previous;
    };
    for (auto& w : writes) exchange(w);
    if (!RefreshCommittedTree()) {
        for (size_t i = writes.Size(); i > 0u; --i) exchange(writes.Data()[i - 1u]);
        (void)RefreshCommittedTree();
        return ErrorCode::InvalidArgument;
    }
    ++m_commitVersion;
    m_lastNotifications.Clear();
    return ErrorCode::Ok;
}

bool PresentationScene::RefreshCommittedTree() noexcept {
    for (uint32_t i = 0; i < m_entityCapacity; ++i) {
        const auto& root = m_nodes.Data()[i];
        if (!root.self.IsValid() || root.parent.IsValid()) continue;
        // Topology was validated by CommitBatch. Follow its sibling links and backtrack
        // through parents so the number of siblings is independent of the depth limit.
        EntityHandle cursor = root.self;
        while (cursor.IsValid()) {
            PresentationNode& n = m_nodes.Data()[cursor.Index()];
            if (n.parent.IsValid()) {
                const PresentationNode& p = m_nodes.Data()[n.parent.Index()];
                n.worldMatrix = p.worldMatrix.Compose(n.local);
                n.inheritedTint = p.inheritedTint.Multiply(n.localTint);
                if (!IsFiniteTransform(n.worldMatrix) || !n.inheritedTint.IsFinite()) return false;
            } else {
                n.worldMatrix = n.local;
                n.inheritedTint = n.localTint;
            }
            if (n.firstChild.IsValid()) {
                cursor = n.firstChild;
                continue;
            }
            while (cursor.IsValid() && !m_nodes.Data()[cursor.Index()].nextSibling.IsValid()) {
                cursor = m_nodes.Data()[cursor.Index()].parent;
            }
            if (cursor.IsValid()) cursor = m_nodes.Data()[cursor.Index()].nextSibling;
        }
    }
    return true;
}

Result<void> PresentationScene::CommitBatch(Span<const SceneCommand> commands, BatchCommitReceipt* outReceipt,
                                            PostUpdateValidatorFn postUpdateHook, void* postUpdateUserData) noexcept {
    if (outReceipt) {
        outReceipt->Clear();
    }
    if (!m_initialized) {
        return Fail(ErrorCode::InvalidState, "scene not initialized");
    }

    auto failBatch = [&](ErrorCode code, uint32_t cmdIdx, StringView detail) noexcept -> Result<void> {
        if (outReceipt) {
            outReceipt->error = {code, cmdIdx, detail};
        }
        return Fail(code, detail, cmdIdx);
    };

    const uint32_t baseCap = m_entityCapacity;
    Array<CandidateNode> candNodes(m_alloc);
    if (!PrepareColumn(candNodes, baseCap, CandidateNode{})) {
        return failBatch(ErrorCode::OutOfMemory, 0u, "candidate nodes");
    }

    // Copy committed live hierarchy into candidate overlay.
    for (uint32_t i = 0; i < baseCap; ++i) {
        const EntityHandle h = m_entities.At(i);
        if (!h.IsValid() || m_nodes.Data()[i].self != h) {
            continue;
        }
        const PresentationNode& src = m_nodes.Data()[i];
        CandidateNode& dst = candNodes.Data()[i];
        dst.alive = true;
        dst.existingHandle = h;
        dst.uuid = src.uuid;
        dst.parentCand = src.parent.IsValid() ? src.parent.Index() : kInvalidIdx;
        dst.firstChildCand = src.firstChild.IsValid() ? src.firstChild.Index() : kInvalidIdx;
        dst.lastChildCand = src.lastChild.IsValid() ? src.lastChild.Index() : kInvalidIdx;
        dst.prevSiblingCand = src.prevSibling.IsValid() ? src.prevSibling.Index() : kInvalidIdx;
        dst.nextSiblingCand = src.nextSibling.IsValid() ? src.nextSibling.Index() : kInvalidIdx;
        dst.siblingOrder = src.siblingOrder;
        dst.insertionSeq = src.insertionSeq;
        dst.depth = src.depth;
        dst.local = src.local;
        dst.worldMatrix = src.worldMatrix;
        dst.interpolationStartWorld = src.interpolationStartWorld;
        dst.activeSelf = src.activeSelf;
        dst.activeInHierarchy = src.activeInHierarchy;
        dst.visibleSelf = src.visibleSelf;
        dst.effectiveVisible = src.effectiveVisible;
        dst.localTint = src.localTint;
        dst.inheritedTint = src.inheritedTint;
    }

    // Snapshot all existing live components into candidate component list.
    Array<CandidateComp> candComps(m_alloc);
    Array<CandidateFieldEdit> fieldEdits(m_alloc);
    {
        const Span<const TypeGUID> topo = m_registry.TopologicalOrder();
        Array<ComponentRef> tmpRefs(m_alloc);
        for (size_t t = 0; t < topo.Size(); ++t) {
            const TypeGUID type = topo[t];
            if (!m_components.IsTypeInitialized(type)) {
                continue;
            }
            for (uint32_t i = 0; i < baseCap; ++i) {
                if (!candNodes.Data()[i].alive) {
                    continue;
                }
                const EntityRef eRef{World(), candNodes.Data()[i].existingHandle};
                const uint32_t cnt = m_components.EntityComponentCount(eRef.local, type);
                if (cnt == 0u) {
                    continue;
                }
                if (!GrowArrayChecked(tmpRefs, cnt)) {
                    return failBatch(ErrorCode::OutOfMemory, 0u, "component list scratch");
                }
                tmpRefs.Clear();
                for (uint32_t k = 0; k < cnt; ++k) {
                    (void)tmpRefs.TryPushBack(ComponentRef{});
                }
                uint32_t req = 0u;
                Result<uint32_t> listed = m_components.List(eRef, type, tmpRefs.AsSpan(), req);
                if (!listed) {
                    return failBatch(listed.Code(), 0u, listed.GetError().message);
                }
                for (uint32_t k = 0; k < listed.Value(); ++k) {
                    Result<ComponentRuntimeInfo> info = m_components.Resolve(tmpRefs.Data()[k]);
                    if (!info) {
                        return failBatch(info.Code(), 0u, info.GetError().message);
                    }
                    CandidateComp cc{};
                    cc.isNew = false;
                    cc.removed = false;
                    cc.enabled = info.Value().enabled;
                    cc.initialEffectiveActive = info.Value().effectiveActive;
                    cc.finalEffectiveActive = info.Value().effectiveActive;
                    cc.existingRef = tmpRefs.Data()[k];
                    cc.ownerCand = i;
                    cc.type = type;
                    cc.localKey = info.Value().localKey;
                    cc.configIndex = info.Value().configIndex;
                    if (!GrowArrayChecked(candComps, candComps.Size() + 1u) || !candComps.TryPushBack(cc)) {
                        return failBatch(ErrorCode::OutOfMemory, 0u, "candidate components");
                    }
                }
            }
        }
    }

    auto resolveEntityCand = [&](EntityRef ref, TempBatchKey tempKey, uint32_t cmdIdx,
                                 uint32_t& outIdx) noexcept -> Result<void> {
        if (tempKey != 0u) {
            for (uint32_t i = baseCap; i < static_cast<uint32_t>(candNodes.Size()); ++i) {
                if (candNodes.Data()[i].tempKey == tempKey) {
                    if (candNodes.Data()[i].pendingDestroy) {
                        return failBatch(ErrorCode::InvalidState, cmdIdx, "entity pending destroy");
                    }
                    outIdx = i;
                    return {};
                }
            }
            return failBatch(ErrorCode::InvalidHandle, cmdIdx, "unknown temp entity key");
        }
        if (ref.world != World()) {
            return failBatch(ErrorCode::CrossContext, cmdIdx, "world mismatch");
        }
        if (!m_entities.IsAlive(ref.local) || !candNodes.Data()[ref.local.Index()].alive ||
            candNodes.Data()[ref.local.Index()].existingHandle != ref.local) {
            return failBatch(ErrorCode::InvalidHandle, cmdIdx, "invalid entity handle");
        }
        if (candNodes.Data()[ref.local.Index()].pendingDestroy) {
            return failBatch(ErrorCode::InvalidState, cmdIdx, "entity pending destroy");
        }
        outIdx = ref.local.Index();
        return {};
    };

    auto resolveCompCand = [&](ComponentRef ref, TempBatchKey tempKey, uint32_t cmdIdx,
                               uint32_t& outCompIdx) noexcept -> Result<void> {
        if (tempKey != 0u) {
            for (uint32_t i = 0; i < static_cast<uint32_t>(candComps.Size()); ++i) {
                if (candComps.Data()[i].isNew && candComps.Data()[i].tempKey == tempKey) {
                    if (candComps.Data()[i].removed ||
                        candNodes.Data()[candComps.Data()[i].ownerCand].pendingDestroy) {
                        return failBatch(ErrorCode::StaleLease, cmdIdx, "component removed or owner destroyed");
                    }
                    outCompIdx = i;
                    return {};
                }
            }
            return failBatch(ErrorCode::InvalidHandle, cmdIdx, "unknown temp component key");
        }
        if (ref.entity.world != World()) {
            return failBatch(ErrorCode::CrossContext, cmdIdx, "component world mismatch");
        }
        if (!m_components.IsAlive(ref)) {
            return failBatch(ErrorCode::StaleLease, cmdIdx, "stale component ref");
        }
        for (uint32_t i = 0; i < static_cast<uint32_t>(candComps.Size()); ++i) {
            if (!candComps.Data()[i].isNew && candComps.Data()[i].existingRef == ref) {
                if (candComps.Data()[i].removed || candNodes.Data()[candComps.Data()[i].ownerCand].pendingDestroy) {
                    return failBatch(ErrorCode::StaleLease, cmdIdx, "component removed in batch");
                }
                outCompIdx = i;
                return {};
            }
        }
        return failBatch(ErrorCode::InvalidHandle, cmdIdx, "component not found");
    };

    Array<uint32_t> scratchStack(m_alloc);
    uint64_t nextCandSeq = m_nextInsertionSeq;
    uint32_t spawnedCount = 0u;
    bool topologyChanged = false;

    // Phase 1: Sequentially evaluate every command in the candidate overlay.
    for (uint32_t cmdIdx = 0; cmdIdx < static_cast<uint32_t>(commands.Size()); ++cmdIdx) {
        const SceneCommand& cmd = commands[cmdIdx];
        switch (cmd.kind) {
        case SceneCommandKind::SpawnEntity: {
            if (!cmd.uuid.Valid() || !IsFiniteTransform(cmd.local) || !cmd.tint.IsFinite()) {
                return failBatch(ErrorCode::InvalidArgument, cmdIdx, "invalid spawn args");
            }
            if (cmd.entityTempKey != 0u) {
                for (uint32_t i = baseCap; i < static_cast<uint32_t>(candNodes.Size()); ++i) {
                    if (candNodes.Data()[i].tempKey == cmd.entityTempKey) {
                        return failBatch(ErrorCode::DuplicateKey, cmdIdx, "duplicate temp entity key");
                    }
                }
            }
            for (uint32_t i = 0; i < static_cast<uint32_t>(candNodes.Size()); ++i) {
                if (candNodes.Data()[i].alive && !candNodes.Data()[i].pendingDestroy &&
                    candNodes.Data()[i].uuid == cmd.uuid) {
                    return failBatch(ErrorCode::DuplicateKey, cmdIdx, "duplicate entity uuid");
                }
            }
            if (spawnedCount >= m_entities.AvailableCount()) {
                return failBatch(ErrorCode::OutOfCapacity, cmdIdx, "entity capacity");
            }
            CandidateNode node{};
            node.alive = true;
            node.spawnedInBatch = true;
            node.tempKey = cmd.entityTempKey;
            node.uuid = cmd.uuid;
            node.siblingOrder = cmd.siblingOrder;
            node.insertionSeq = nextCandSeq++;
            node.local = cmd.local;
            node.worldMatrix = cmd.local;
            node.interpolationStartWorld = cmd.local;
            node.activeSelf = cmd.flag;
            node.activeInHierarchy = cmd.flag;
            node.visibleSelf = cmd.visibleFlag;
            node.effectiveVisible = cmd.flag && cmd.visibleFlag;
            node.localTint = cmd.tint;
            node.inheritedTint = cmd.tint;
            if (!GrowArrayChecked(candNodes, candNodes.Size() + 1u) || !candNodes.TryPushBack(node)) {
                return failBatch(ErrorCode::OutOfMemory, cmdIdx, "spawn candidate");
            }
            ++spawnedCount;
            topologyChanged = true;
            break;
        }
        case SceneCommandKind::DestroyEntity: {
            if (cmd.entity.world != World()) {
                return failBatch(ErrorCode::CrossContext, cmdIdx, "destroy world mismatch");
            }
            if (!m_entities.IsAlive(cmd.entity.local)) {
                return failBatch(ErrorCode::InvalidHandle, cmdIdx, "destroy invalid handle");
            }
            const uint32_t idx = cmd.entity.local.Index();
            if (!candNodes.Data()[idx].pendingDestroy) {
                if (!MarkSubtreePendingDestroy(candNodes, idx, scratchStack)) {
                    return failBatch(ErrorCode::OutOfMemory, cmdIdx, "destroy subtree stack");
                }
                topologyChanged = true;
            }
            break;
        }
        case SceneCommandKind::SetLocal: {
            if (!IsFiniteTransform(cmd.local)) {
                return failBatch(ErrorCode::InvalidArgument, cmdIdx, "non-finite local matrix");
            }
            uint32_t idx = kInvalidIdx;
            Result<void> r = resolveEntityCand(cmd.entity, cmd.entityTempKey, cmdIdx, idx);
            if (!r) {
                return r;
            }
            candNodes.Data()[idx].local = cmd.local;
            break;
        }
        case SceneCommandKind::SetParent: {
            uint32_t childIdx = kInvalidIdx;
            Result<void> rc = resolveEntityCand(cmd.entity, cmd.entityTempKey, cmdIdx, childIdx);
            if (!rc) {
                return rc;
            }
            uint32_t parentIdx = kInvalidIdx;
            if (!cmd.parentIsRoot) {
                Result<void> rp = resolveEntityCand(cmd.parent, cmd.parentTempKey, cmdIdx, parentIdx);
                if (!rp) {
                    return rp;
                }
            }
            // Cycle & depth & pending-destroy walk along candidate parent chain.
            uint16_t parentDepth = 0u;
            for (uint32_t p = parentIdx; p != kInvalidIdx; p = candNodes.Data()[p].parentCand) {
                if (p == childIdx) {
                    return failBatch(ErrorCode::CyclicDependency, cmdIdx, "hierarchy cycle");
                }
                if (candNodes.Data()[p].pendingDestroy) {
                    return failBatch(ErrorCode::InvalidState, cmdIdx, "parent pending destroy");
                }
                ++parentDepth;
                if (parentDepth > kMaxPresentationHierarchyDepth) {
                    return failBatch(ErrorCode::OutOfCapacity, cmdIdx, "hierarchy depth exceeded");
                }
            }
            Transform2D newLocal = candNodes.Data()[childIdx].local;
            Transform2D preservedWorld{};
            if (cmd.keepWorld) {
                Result<Transform2D> oldWorld = ComputeWorldNow(candNodes, childIdx);
                if (!oldWorld) {
                    return failBatch(oldWorld.Code(), cmdIdx, oldWorld.GetError().message);
                }
                preservedWorld = oldWorld.Value();
                Transform2D parentWorld = Transform2D::Identity();
                if (parentIdx != kInvalidIdx) {
                    Result<Transform2D> pw = ComputeWorldNow(candNodes, parentIdx);
                    if (!pw) {
                        return failBatch(pw.Code(), cmdIdx, pw.GetError().message);
                    }
                    parentWorld = pw.Value();
                }
                Transform2D invParent{};
                if (!parentWorld.TryInverse(invParent)) {
                    return failBatch(ErrorCode::SingularMatrix, cmdIdx, "singular parent matrix");
                }
                newLocal = invParent.Compose(oldWorld.Value());
                if (!IsFiniteTransform(newLocal)) {
                    return failBatch(ErrorCode::Overflow, cmdIdx, "keepWorld local overflow");
                }
            }
            CandDetach(candNodes, childIdx);
            if (cmd.updateSiblingOrder) {
                candNodes.Data()[childIdx].siblingOrder = cmd.siblingOrder;
            }
            candNodes.Data()[childIdx].local = newLocal;
            candNodes.Data()[childIdx].reparented = true;
            if (cmd.keepWorld) {
                candNodes.Data()[childIdx].interpolationStartWorld = preservedWorld;
            }
            CandAttachOrdered(candNodes, childIdx, parentIdx);
            topologyChanged = true;
            break;
        }
        case SceneCommandKind::SetActive: {
            uint32_t idx = kInvalidIdx;
            Result<void> r = resolveEntityCand(cmd.entity, cmd.entityTempKey, cmdIdx, idx);
            if (!r) {
                return r;
            }
            candNodes.Data()[idx].activeSelf = cmd.flag;
            break;
        }
        case SceneCommandKind::SetVisible: {
            uint32_t idx = kInvalidIdx;
            Result<void> r = resolveEntityCand(cmd.entity, cmd.entityTempKey, cmdIdx, idx);
            if (!r) {
                return r;
            }
            candNodes.Data()[idx].visibleSelf = cmd.visibleFlag;
            break;
        }
        case SceneCommandKind::SetTint: {
            if (!cmd.tint.IsFinite()) {
                return failBatch(ErrorCode::InvalidArgument, cmdIdx, "non-finite tint");
            }
            uint32_t idx = kInvalidIdx;
            Result<void> r = resolveEntityCand(cmd.entity, cmd.entityTempKey, cmdIdx, idx);
            if (!r) {
                return r;
            }
            candNodes.Data()[idx].localTint = cmd.tint;
            break;
        }
        case SceneCommandKind::AddComponent: {
            uint32_t ownerIdx = kInvalidIdx;
            Result<void> r = resolveEntityCand(cmd.entity, cmd.entityTempKey, cmdIdx, ownerIdx);
            if (!r) {
                return r;
            }
            if (!IsValidComponentKey(cmd.componentKey)) {
                return failBatch(ErrorCode::InvalidArgument, cmdIdx, "zero component key");
            }
            const ComponentKindDesc* kind = m_registry.Find(cmd.componentType);
            if (!kind) {
                return failBatch(ErrorCode::NotFound, cmdIdx, "unregistered component type");
            }
            if (!m_components.IsTypeInitialized(cmd.componentType)) {
                return failBatch(ErrorCode::InvalidState, cmdIdx, "component type not reserved");
            }
            if (cmd.componentTempKey != 0u) {
                for (size_t i = 0; i < candComps.Size(); ++i) {
                    if (candComps.Data()[i].isNew && candComps.Data()[i].tempKey == cmd.componentTempKey) {
                        return failBatch(ErrorCode::DuplicateKey, cmdIdx, "duplicate temp component key");
                    }
                }
            }
            // Check singleton cardinality & localKey uniqueness in candidate state.
            for (size_t i = 0; i < candComps.Size(); ++i) {
                const CandidateComp& cc = candComps.Data()[i];
                if (cc.removed || cc.ownerCand != ownerIdx || cc.type != cmd.componentType) {
                    continue;
                }
                if (kind->cardinality == ComponentCardinality::Singleton) {
                    return failBatch(ErrorCode::AlreadyExists, cmdIdx, "singleton component exists");
                }
                if (cc.localKey == cmd.componentKey) {
                    return failBatch(ErrorCode::DuplicateKey, cmdIdx, "duplicate component localKey");
                }
            }
            // Validate initial fields against schema.
            for (size_t f = 0; f < cmd.initialFields.Size(); ++f) {
                const ComponentFieldEntry& fe = cmd.initialFields.Data()[f];
                const FieldSchema* schema = kind->FindField(fe.id);
                if (!schema) {
                    return failBatch(ErrorCode::NotFound, cmdIdx, "unknown field");
                }
                if (fe.value.kind != schema->kind || !fe.value.IsValidValue()) {
                    return failBatch(ErrorCode::IncompatibleContent, cmdIdx, "invalid initial field value");
                }
            }
            CandidateComp cc{};
            cc.isNew = true;
            cc.removed = false;
            cc.enabled = cmd.flag;
            cc.initialEffectiveActive = false;
            cc.finalEffectiveActive = false;
            cc.tempKey = cmd.componentTempKey;
            cc.ownerCand = ownerIdx;
            cc.type = cmd.componentType;
            cc.localKey = cmd.componentKey;
            cc.configIndex = cmd.configIndex;
            cc.addCmdIndex = cmdIdx;
            if (!GrowArrayChecked(candComps, candComps.Size() + 1u) || !candComps.TryPushBack(cc)) {
                return failBatch(ErrorCode::OutOfMemory, cmdIdx, "candidate component");
            }
            break;
        }
        case SceneCommandKind::RemoveComponent: {
            uint32_t compIdx = kInvalidIdx;
            Result<void> r = resolveCompCand(cmd.componentRef, 0u, cmdIdx, compIdx);
            if (!r) {
                return r;
            }
            const ComponentKindDesc* kind = m_registry.Find(candComps.Data()[compIdx].type);
            if (kind && kind->nonRemovable) {
                return failBatch(ErrorCode::InvalidState, cmdIdx, "non-removable component");
            }
            candComps.Data()[compIdx].removed = true;
            break;
        }
        case SceneCommandKind::SetComponentEnabled: {
            uint32_t compIdx = kInvalidIdx;
            Result<void> r = resolveCompCand(cmd.componentRef, cmd.componentTempKey, cmdIdx, compIdx);
            if (!r) {
                return r;
            }
            candComps.Data()[compIdx].enabled = cmd.flag;
            break;
        }
        case SceneCommandKind::SetField: {
            uint32_t compIdx = kInvalidIdx;
            Result<void> r = resolveCompCand(cmd.componentRef, cmd.componentTempKey, cmdIdx, compIdx);
            if (!r) {
                return r;
            }
            const ComponentKindDesc* kind = m_registry.Find(candComps.Data()[compIdx].type);
            const FieldSchema* schema = kind ? kind->FindField(cmd.fieldId) : nullptr;
            if (!schema) {
                return failBatch(ErrorCode::NotFound, cmdIdx, "unknown field");
            }
            if (cmd.callerDomain == FieldAccessDomain::Presentation &&
                schema->writeDomain == FieldAccessDomain::Authoritative) {
                return failBatch(ErrorCode::InvalidState, cmdIdx, "presentation write to authoritative field");
            }
            if (cmd.fieldValue.kind != schema->kind || !cmd.fieldValue.IsValidValue()) {
                return failBatch(ErrorCode::IncompatibleContent, cmdIdx, "invalid field value");
            }
            if (!GrowArrayChecked(fieldEdits, fieldEdits.Size() + 1u) ||
                !fieldEdits.TryPushBack(CandidateFieldEdit{compIdx, cmdIdx})) {
                return failBatch(ErrorCode::OutOfMemory, cmdIdx, "field edit log");
            }
            break;
        }
        default:
            return failBatch(ErrorCode::InvalidArgument, cmdIdx, "unknown scene command");
        }
    }

    // Mark components of pending-destroy entities as removed in candidate.
    for (size_t i = 0; i < candComps.Size(); ++i) {
        if (candNodes.Data()[candComps.Data()[i].ownerCand].pendingDestroy) {
            candComps.Data()[i].removed = true;
        }
    }

    // Validate net component slot capacity per type (removing first frees slots only if not retiring,
    // so conservatively require: net new adds <= availableSlots + nonRetiringRemovals? Actually in Phase 2
    // we remove old components before adding new ones, so check available + freed slots, or even simpler:
    // check per-type active count <= capacity AND free slots sufficient accounting for removals).
    {
        const Span<const TypeGUID> topo = m_registry.TopologicalOrder();
        for (size_t t = 0; t < topo.Size(); ++t) {
            const TypeGUID type = topo[t];
            if (!m_components.IsTypeInitialized(type)) {
                continue;
            }
            uint32_t adds = 0u;
            uint32_t removes = 0u;
            for (size_t i = 0; i < candComps.Size(); ++i) {
                const CandidateComp& cc = candComps.Data()[i];
                if (cc.type != type) {
                    continue;
                }
                if (cc.isNew && !cc.removed) {
                    ++adds;
                } else if (!cc.isNew && cc.removed) {
                    ++removes;
                }
            }
            // Note: removals that hit maxSlotGeneration retire instead of returning to free list.
            // Conservatively require adds <= AvailableSlots(type) + removes if no slot is at maxGen,
            // or exact check by checking each removed slot's generation.
            if (adds > 0u) {
                uint32_t reusableFromRemoves = 0u;
                const uint32_t maxGen = m_components.MaxSlotGeneration();
                for (size_t i = 0; i < candComps.Size(); ++i) {
                    const CandidateComp& cc = candComps.Data()[i];
                    if (!cc.isNew && cc.removed && cc.type == type) {
                        if (cc.existingRef.slotGeneration < maxGen) {
                            ++reusableFromRemoves;
                        }
                    }
                }
                // Wait: store might have custom m_maxSlotGeneration < kDefaultMaxSlotGeneration.
                // Safest exact check: if AvailableSlots(type) >= adds, always ok; if removes == 0, fail immediately.
                const uint32_t avail = m_components.AvailableSlots(type);
                if (adds > avail + reusableFromRemoves) {
                    return failBatch(ErrorCode::OutOfCapacity, 0u, "component slot capacity");
                }
                if (removes == 0u && adds > avail) {
                    return failBatch(ErrorCode::OutOfCapacity, 0u, "component slot capacity");
                }
            }
        }
    }

    // Validate required component dependencies on every surviving candidate entity.
    for (size_t i = 0; i < candComps.Size(); ++i) {
        const CandidateComp& cc = candComps.Data()[i];
        if (cc.removed) {
            continue;
        }
        const ComponentKindDesc* kind = m_registry.Find(cc.type);
        if (!kind) {
            continue;
        }
        for (size_t d = 0; d < kind->requiredTypes.Size(); ++d) {
            const TypeGUID req = kind->requiredTypes.Data()[d];
            if (req == kBuiltinTransformTypeGuid) {
                continue;
            }
            bool found = false;
            for (size_t j = 0; j < candComps.Size(); ++j) {
                if (!candComps.Data()[j].removed && candComps.Data()[j].ownerCand == cc.ownerCand &&
                    candComps.Data()[j].type == req) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return failBatch(ErrorCode::MissingDependency, cc.isNew ? cc.addCmdIndex : 0u,
                                 "missing required component dependency");
            }
        }
    }

    // Refresh all surviving candidate subtrees top-down (parent before children, ordered by siblingOrder)
    // and collect preorder / postorder lists for deterministic notification ordering.
    Array<uint32_t> preorderAlive(m_alloc);
    Array<uint32_t> preorderAll(m_alloc);
    Array<uint32_t> roots(m_alloc);
    for (uint32_t i = 0; i < static_cast<uint32_t>(candNodes.Size()); ++i) {
        if (candNodes.Data()[i].alive && candNodes.Data()[i].parentCand == kInvalidIdx) {
            if (!GrowArrayChecked(roots, roots.Size() + 1u) || !roots.TryPushBack(i)) {
                return failBatch(ErrorCode::OutOfMemory, 0u, "candidate roots");
            }
        }
    }
    // Sort roots deterministically by (siblingOrder, insertionSeq).
    for (size_t i = 1; i < roots.Size(); ++i) {
        const uint32_t key = roots.Data()[i];
        size_t j = i;
        while (j > 0u && OrderBefore(candNodes.Data()[key].siblingOrder, candNodes.Data()[key].insertionSeq,
                                     candNodes.Data()[roots.Data()[j - 1u]].siblingOrder,
                                     candNodes.Data()[roots.Data()[j - 1u]].insertionSeq)) {
            roots.Data()[j] = roots.Data()[j - 1u];
            --j;
        }
        roots.Data()[j] = key;
    }

    for (size_t r = 0; r < roots.Size(); ++r) {
        scratchStack.Clear();
        if (!GrowArrayChecked(scratchStack, 1u) || !scratchStack.TryPushBack(roots.Data()[r])) {
            return failBatch(ErrorCode::OutOfMemory, 0u, "traversal stack");
        }
        while (!scratchStack.IsEmpty()) {
            const uint32_t cur = scratchStack.Data()[scratchStack.Size() - 1u];
            scratchStack.PopBack();
            CandidateNode& node = candNodes.Data()[cur];
            if (!GrowArrayChecked(preorderAll, preorderAll.Size() + 1u) || !preorderAll.TryPushBack(cur)) {
                return failBatch(ErrorCode::OutOfMemory, 0u, "preorderAll");
            }
            if (!node.pendingDestroy) {
                if (node.parentCand == kInvalidIdx) {
                    node.depth = 0u;
                    node.worldMatrix = node.local;
                    node.activeInHierarchy = node.activeSelf;
                    node.effectiveVisible = node.activeInHierarchy && node.visibleSelf;
                    node.inheritedTint = node.localTint;
                } else {
                    const CandidateNode& parent = candNodes.Data()[node.parentCand];
                    if (parent.depth >= kMaxPresentationHierarchyDepth) {
                        return failBatch(ErrorCode::OutOfCapacity, 0u, "hierarchy depth exceeded");
                    }
                    node.depth = static_cast<uint16_t>(parent.depth + 1u);
                    node.worldMatrix = parent.worldMatrix.Compose(node.local);
                    if (!IsFiniteTransform(node.worldMatrix)) {
                        return failBatch(ErrorCode::Overflow, 0u, "world matrix overflow");
                    }
                    node.activeInHierarchy = parent.activeInHierarchy && node.activeSelf;
                    node.effectiveVisible = node.activeInHierarchy && parent.effectiveVisible && node.visibleSelf;
                    node.inheritedTint = parent.inheritedTint.Multiply(node.localTint);
                    if (!node.inheritedTint.IsFinite()) {
                        return failBatch(ErrorCode::Overflow, 0u, "inherited tint overflow");
                    }
                }
                if (node.reparented) {
                    node.interpolationStartWorld = node.worldMatrix;
                }
                if (!GrowArrayChecked(preorderAlive, preorderAlive.Size() + 1u) || !preorderAlive.TryPushBack(cur)) {
                    return failBatch(ErrorCode::OutOfMemory, 0u, "preorderAlive");
                }
            }
            for (uint32_t c = node.lastChildCand; c != kInvalidIdx; c = candNodes.Data()[c].prevSiblingCand) {
                if (!GrowArrayChecked(scratchStack, scratchStack.Size() + 1u) || !scratchStack.TryPushBack(c)) {
                    return failBatch(ErrorCode::OutOfMemory, 0u, "traversal push");
                }
            }
        }
    }

    // Compute final effectiveActive for every candidate component.
    for (size_t i = 0; i < candComps.Size(); ++i) {
        CandidateComp& cc = candComps.Data()[i];
        const CandidateNode& owner = candNodes.Data()[cc.ownerCand];
        cc.finalEffectiveActive = (!cc.removed && !owner.pendingDestroy && owner.activeInHierarchy && cc.enabled);
    }

    // Build deterministic notification list:
    // 1. Deactivations: child-before-parent (reverse preorderAll), reverse component dependency topo order.
    // 2. Activations: parent-before-child (preorderAlive), forward component dependency topo order.
    const uint64_t nextCommitVersion = m_commitVersion + 1u;
    Array<SceneNotification> pendingNotifications(m_alloc);
    if (!pendingNotifications.Reserve(m_maxNotificationsPerCommit)) {
        return failBatch(ErrorCode::OutOfMemory, 0u, "pending notifications");
    }

    const Span<const TypeGUID> topo = m_registry.TopologicalOrder();
    auto pushNotif = [&](SceneNotification notif) noexcept -> Result<void> {
        if (pendingNotifications.Size() >= m_maxNotificationsPerCommit) {
            return failBatch(ErrorCode::OutOfCapacity, 0u, "notification capacity");
        }
        notif.commitVersion = nextCommitVersion;
        notif.ordinal = static_cast<uint32_t>(pendingNotifications.Size());
        (void)pendingNotifications.TryPushBack(notif);
        return {};
    };

    // Deactivations (child-before-parent, reverse topo).
    for (size_t ni = preorderAll.Size(); ni > 0u; --ni) {
        const uint32_t nodeIdx = preorderAll.Data()[ni - 1u];
        const CandidateNode& node = candNodes.Data()[nodeIdx];
        for (size_t ti = topo.Size(); ti > 0u; --ti) {
            const TypeGUID type = topo[ti - 1u];
            for (size_t ci = candComps.Size(); ci > 0u; --ci) {
                const CandidateComp& cc = candComps.Data()[ci - 1u];
                if (cc.ownerCand == nodeIdx && cc.type == type && cc.initialEffectiveActive &&
                    !cc.finalEffectiveActive) {
                    SceneNotification n{};
                    n.kind = SceneNotificationKind::ComponentDeactivated;
                    n.entity = EntityRef{World(), node.existingHandle};
                    n.component = cc.existingRef;
                    n.type = cc.type;
                    n.localKey = cc.localKey;
                    n.uuid = node.uuid;
                    Result<void> pr = pushNotif(n);
                    if (!pr) {
                        return pr;
                    }
                }
            }
        }
    }

    // Activations (parent-before-child, forward topo).
    // Note: for newly spawned entities/components, handles will be backfilled after Phase 2 allocation.
    struct PendingNotifSource {
        uint32_t notifIndex = 0u;
        uint32_t candNodeIdx = kInvalidIdx;
        uint32_t candCompIdx = kInvalidIdx;
    };
    Array<PendingNotifSource> notifBackfill(m_alloc);

    for (size_t ni = 0; ni < preorderAlive.Size(); ++ni) {
        const uint32_t nodeIdx = preorderAlive.Data()[ni];
        const CandidateNode& node = candNodes.Data()[nodeIdx];
        for (size_t ti = 0; ti < topo.Size(); ++ti) {
            const TypeGUID type = topo[ti];
            for (size_t ci = 0; ci < candComps.Size(); ++ci) {
                const CandidateComp& cc = candComps.Data()[ci];
                if (cc.ownerCand == nodeIdx && cc.type == type && !cc.initialEffectiveActive &&
                    cc.finalEffectiveActive) {
                    SceneNotification n{};
                    n.kind = SceneNotificationKind::ComponentActivated;
                    n.entity = node.spawnedInBatch ? EntityRef{World(), {}} : EntityRef{World(), node.existingHandle};
                    n.component = cc.isNew ? ComponentRef{} : cc.existingRef;
                    n.type = cc.type;
                    n.localKey = cc.localKey;
                    n.uuid = node.uuid;
                    const uint32_t notifIdx = static_cast<uint32_t>(pendingNotifications.Size());
                    Result<void> pr = pushNotif(n);
                    if (!pr) {
                        return pr;
                    }
                    if (node.spawnedInBatch || cc.isNew) {
                        if (!GrowArrayChecked(notifBackfill, notifBackfill.Size() + 1u) ||
                            !notifBackfill.TryPushBack(
                                PendingNotifSource{notifIdx, nodeIdx, static_cast<uint32_t>(ci)})) {
                            return failBatch(ErrorCode::OutOfMemory, 0u, "notification backfill");
                        }
                    }
                }
            }
        }
    }

    // Run optional PostUpdate validator hook BEFORE mutating any committed state.
    if (postUpdateHook != nullptr) {
        Result<void> hookRes = postUpdateHook(postUpdateUserData, nextCommitVersion, pendingNotifications.AsSpan());
        if (!hookRes) {
            return failBatch(hookRes.Code(), hookRes.GetError().position, hookRes.GetError().message);
        }
    }

    // Phase 2: Atomic Publish (all validations, capacities, and PostUpdate succeeded).
    // 2a. Remove components marked removed (and those on destroyed entities) FIRST so freed slots are available.
    for (size_t i = 0; i < candComps.Size(); ++i) {
        const CandidateComp& cc = candComps.Data()[i];
        if (!cc.isNew && cc.removed) {
            (void)m_components.Remove(cc.existingRef, true);
        }
    }

    // 2b. Destroy pending-destroy existing entities in child-before-parent order.
    for (size_t ni = preorderAll.Size(); ni > 0u; --ni) {
        const uint32_t idx = preorderAll.Data()[ni - 1u];
        const CandidateNode& cn = candNodes.Data()[idx];
        if (!cn.spawnedInBatch && cn.pendingDestroy && cn.existingHandle.IsValid()) {
            DetachNode(m_nodes, idx);
            m_components.RemoveAllForEntity(cn.existingHandle);
            (void)m_entities.MarkPendingDestroy(cn.existingHandle);
            (void)m_entities.CommitDestroyImmediate(cn.existingHandle);
            m_nodes.Data()[idx] = {};
        }
    }

    // 2c. Create newly spawned entities and record candIndex -> live EntityHandle mapping.
    Array<EntityHandle> candToLiveHandle(m_alloc);
    if (!PrepareColumn(candToLiveHandle, static_cast<uint32_t>(candNodes.Size()), EntityHandle{})) {
        return failBatch(ErrorCode::OutOfMemory, 0u, "handle map");
    }
    for (uint32_t i = 0; i < baseCap; ++i) {
        if (candNodes.Data()[i].alive && !candNodes.Data()[i].pendingDestroy) {
            candToLiveHandle.Data()[i] = candNodes.Data()[i].existingHandle;
        }
    }
    for (uint32_t i = baseCap; i < static_cast<uint32_t>(candNodes.Size()); ++i) {
        const CandidateNode& cn = candNodes.Data()[i];
        if (cn.pendingDestroy) {
            continue;
        }
        Result<EntityHandle> created = m_entities.Create();
        if (!created) {
            return failBatch(created.Code(), 0u, created.GetError().message);
        }
        candToLiveHandle.Data()[i] = created.Value();
        if (outReceipt && cn.tempKey != 0u) {
            if (GrowArrayChecked(outReceipt->entities, outReceipt->entities.Size() + 1u)) {
                (void)outReceipt->entities.TryPushBack(
                    TempEntityBinding{cn.tempKey, EntityRef{World(), created.Value()}, cn.uuid});
            }
        }
    }

    // 2d. Rebuild committed hierarchy nodes from candidate overlay.
    for (uint32_t i = 0; i < baseCap; ++i) {
        m_nodes.Data()[i] = {};
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(candNodes.Size()); ++i) {
        const CandidateNode& cn = candNodes.Data()[i];
        if (!cn.alive || cn.pendingDestroy) {
            continue;
        }
        const EntityHandle live = candToLiveHandle.Data()[i];
        PresentationNode& dst = m_nodes.Data()[live.Index()];
        dst.self = live;
        dst.uuid = cn.uuid;
        dst.siblingOrder = cn.siblingOrder;
        dst.insertionSeq = cn.insertionSeq;
        dst.depth = cn.depth;
        dst.local = cn.local;
        dst.worldMatrix = cn.worldMatrix;
        dst.interpolationStartWorld = cn.interpolationStartWorld;
        dst.activeSelf = cn.activeSelf;
        dst.activeInHierarchy = cn.activeInHierarchy;
        dst.visibleSelf = cn.visibleSelf;
        dst.effectiveVisible = cn.effectiveVisible;
        dst.localTint = cn.localTint;
        dst.inheritedTint = cn.inheritedTint;
        dst.dirty = false;
        dst.topologyVersion = topologyChanged ? (m_topologyVersion + 1u) : m_topologyVersion;
    }
    // Re-attach parent-child links in siblingOrder.
    for (uint32_t i = 0; i < static_cast<uint32_t>(candNodes.Size()); ++i) {
        const CandidateNode& cn = candNodes.Data()[i];
        if (!cn.alive || cn.pendingDestroy || cn.parentCand == kInvalidIdx) {
            continue;
        }
        const EntityHandle childLive = candToLiveHandle.Data()[i];
        const EntityHandle parentLive = candToLiveHandle.Data()[cn.parentCand];
        InsertChildOrdered(m_nodes, childLive.Index(), parentLive.Index());
    }

    // 2e. Add new components, update enabled/effectiveActive flags, and apply field edits.
    Array<ComponentRef> candCompLiveRef(m_alloc);
    if (!PrepareColumn(candCompLiveRef, static_cast<uint32_t>(candComps.Size()), ComponentRef{})) {
        return failBatch(ErrorCode::OutOfMemory, 0u, "component ref map");
    }
    for (size_t i = 0; i < candComps.Size(); ++i) {
        const CandidateComp& cc = candComps.Data()[i];
        if (cc.removed) {
            continue;
        }
        if (cc.isNew) {
            const EntityRef ownerRef{World(), candToLiveHandle.Data()[cc.ownerCand]};
            const Span<const ComponentFieldEntry> initFields =
                cc.addCmdIndex != UINT32_MAX ? commands[cc.addCmdIndex].initialFields.AsSpan()
                                             : Span<const ComponentFieldEntry>{};
            Result<ComponentRef> added =
                m_components.Add(ownerRef, cc.type, cc.localKey, cc.enabled, initFields, cc.configIndex);
            if (!added) {
                return failBatch(added.Code(), cc.addCmdIndex, added.GetError().message);
            }
            candCompLiveRef.Data()[i] = added.Value();
            (void)m_components.SetEffectiveActive(added.Value(), cc.finalEffectiveActive);
            if (outReceipt && cc.tempKey != 0u) {
                if (GrowArrayChecked(outReceipt->components, outReceipt->components.Size() + 1u)) {
                    (void)outReceipt->components.TryPushBack(TempComponentBinding{cc.tempKey, added.Value()});
                }
            }
        } else {
            candCompLiveRef.Data()[i] = cc.existingRef;
            (void)m_components.SetEnabled(cc.existingRef, cc.enabled);
            (void)m_components.SetEffectiveActive(cc.existingRef, cc.finalEffectiveActive);
        }
    }
    for (size_t i = 0; i < fieldEdits.Size(); ++i) {
        const CandidateFieldEdit& edit = fieldEdits.Data()[i];
        const ComponentRef targetRef = candCompLiveRef.Data()[edit.compCandIdx];
        if (!targetRef.IsValid()) {
            continue;
        }
        const SceneCommand& cmd = commands[edit.cmdIndex];
        Result<FieldValue> cloned = cmd.fieldValue.Clone(m_alloc);
        if (cloned) {
            (void)m_components.SetField(targetRef, cmd.fieldId, std::move(cloned.Value()), cmd.callerDomain);
        }
    }

    // Backfill live handles into activation notifications for newly created entities/components.
    for (size_t i = 0; i < notifBackfill.Size(); ++i) {
        const PendingNotifSource& src = notifBackfill.Data()[i];
        SceneNotification& n = pendingNotifications.Data()[src.notifIndex];
        n.entity = EntityRef{World(), candToLiveHandle.Data()[src.candNodeIdx]};
        n.component = candCompLiveRef.Data()[src.candCompIdx];
    }

    m_nextInsertionSeq = nextCandSeq;
    m_commitVersion = nextCommitVersion;
    if (topologyChanged) {
        ++m_topologyVersion;
    }

    m_lastNotifications.Clear();
    for (size_t i = 0; i < pendingNotifications.Size(); ++i) {
        (void)m_lastNotifications.TryPushBack(pendingNotifications.Data()[i]);
    }
    if (outReceipt) {
        outReceipt->commitVersion = m_commitVersion;
        outReceipt->topologyVersion = m_topologyVersion;
        if (!pendingNotifications.IsEmpty() && outReceipt->notifications.Reserve(pendingNotifications.Size())) {
            for (size_t i = 0; i < pendingNotifications.Size(); ++i) {
                (void)outReceipt->notifications.TryPushBack(pendingNotifications.Data()[i]);
            }
        }
    }
    return {};
}

Result<EntityRef> PresentationScene::SpawnEntity(EntityUUID uuid, Transform2D local, uint32_t siblingOrder,
                                                 bool activeSelf, bool visibleSelf,
                                                 ColorLinearRGBA localTint) noexcept {
    SceneCommand cmd = SceneCommand::MakeSpawn(m_alloc, uuid, 1u, local, siblingOrder, activeSelf, visibleSelf, localTint);
    BatchCommitReceipt receipt(m_alloc);
    Result<void> res = CommitBatch(Span<const SceneCommand>(&cmd, 1u), &receipt);
    if (!res) {
        return res.GetError();
    }
    return receipt.FindEntity(1u);
}

Result<uint32_t> PresentationScene::FindEntitiesInChildren(EntityRef root, bool includeInactive, Span<EntityRef> dst,
                                                           uint32_t& outRequiredCount) const noexcept {
    outRequiredCount = 0u;
    if (!m_initialized) {
        return Fail(ErrorCode::InvalidState, "scene not initialized");
    }
    if (root.world != World()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    const PresentationNode* rootNode = GetNode(root);
    if (!rootNode) {
        return Fail(ErrorCode::InvalidHandle, "invalid root entity");
    }

    // Two-pass iterative DFS (root first, children in ascending siblingOrder).
    // Hidden (effectiveVisible == false) is NOT inactive.
    Array<EntityHandle> order(m_alloc);
    Array<EntityHandle> stack(m_alloc);
    if (!GrowArrayChecked(stack, 16u) || !stack.TryPushBack(root.local)) {
        return Fail(ErrorCode::OutOfMemory, "find children stack");
    }
    while (!stack.IsEmpty()) {
        const EntityHandle cur = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        const PresentationNode& node = m_nodes.Data()[cur.Index()];
        if (!includeInactive && !node.activeInHierarchy) {
            continue;
        }
        if (!GrowArrayChecked(order, order.Size() + 1u) || !order.TryPushBack(cur)) {
            return Fail(ErrorCode::OutOfMemory, "find children result");
        }
        for (EntityHandle c = node.lastChild; c.IsValid(); c = m_nodes.Data()[c.Index()].prevSibling) {
            if (!GrowArrayChecked(stack, stack.Size() + 1u) || !stack.TryPushBack(c)) {
                return Fail(ErrorCode::OutOfMemory, "find children push");
            }
        }
    }

    outRequiredCount = static_cast<uint32_t>(order.Size());
    if (dst.Size() < order.Size()) {
        return Fail(ErrorCode::BufferTooSmall, "find children buffer too small", outRequiredCount);
    }
    for (size_t i = 0; i < order.Size(); ++i) {
        dst[i] = EntityRef{World(), order.Data()[i]};
    }
    return outRequiredCount;
}

Result<uint32_t> PresentationScene::FindComponentsInChildren(EntityRef root, TypeGUID type, bool includeInactive,
                                                             Span<ComponentRef> dst,
                                                             uint32_t& outRequiredCount) const noexcept {
    outRequiredCount = 0u;
    if (!m_initialized) {
        return Fail(ErrorCode::InvalidState, "scene not initialized");
    }
    if (root.world != World()) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (!GetNode(root)) {
        return Fail(ErrorCode::InvalidHandle, "invalid root entity");
    }
    uint32_t entityCount = 0u;
    Array<EntityRef> entities(m_alloc);
    (void)FindEntitiesInChildren(root, includeInactive, {}, entityCount);
    if (entityCount == 0u) {
        return 0u;
    }
    if (!PrepareColumn(entities, entityCount, EntityRef{})) {
        return Fail(ErrorCode::OutOfMemory, "find components entities");
    }
    Result<uint32_t> listedEntities = FindEntitiesInChildren(root, includeInactive, entities.AsSpan(), entityCount);
    if (!listedEntities) {
        return listedEntities.GetError();
    }

    Array<ComponentRef> collected(m_alloc);
    Array<ComponentRef> perEntity(m_alloc);
    for (uint32_t i = 0; i < entityCount; ++i) {
        const EntityRef eRef = entities.Data()[i];
        const uint32_t cnt = m_components.EntityComponentCount(eRef.local, type);
        if (cnt == 0u) {
            continue;
        }
        if (!GrowArrayChecked(perEntity, cnt)) {
            return Fail(ErrorCode::OutOfMemory, "find components scratch");
        }
        perEntity.Clear();
        for (uint32_t k = 0; k < cnt; ++k) {
            (void)perEntity.TryPushBack(ComponentRef{});
        }
        uint32_t req = 0u;
        Result<uint32_t> listed = m_components.List(eRef, type, perEntity.AsSpan(), req);
        if (!listed) {
            return listed.GetError();
        }
        for (uint32_t k = 0; k < listed.Value(); ++k) {
            if (!GrowArrayChecked(collected, collected.Size() + 1u) || !collected.TryPushBack(perEntity.Data()[k])) {
                return Fail(ErrorCode::OutOfMemory, "find components collect");
            }
        }
    }

    outRequiredCount = static_cast<uint32_t>(collected.Size());
    if (dst.Size() < collected.Size()) {
        return Fail(ErrorCode::BufferTooSmall, "find components buffer too small", outRequiredCount);
    }
    for (size_t i = 0; i < collected.Size(); ++i) {
        dst[i] = collected.Data()[i];
    }
    return outRequiredCount;
}

Result<PresentationSnapshot> PresentationScene::CaptureSnapshot(AllocatorContext allocator) const noexcept {
    if (!m_initialized) {
        return Fail(ErrorCode::InvalidState, "scene not initialized");
    }
    PresentationSnapshot snap(allocator);
    snap.world = World();
    snap.commitVersion = m_commitVersion;
    snap.topologyVersion = m_topologyVersion;
    if (!snap.nodes.Reserve(m_entities.AliveCount())) {
        return Fail(ErrorCode::OutOfMemory, "snapshot nodes");
    }
    const uint32_t high = m_entities.HighWaterMark();
    for (uint32_t i = 0; i < high; ++i) {
        const EntityHandle h = m_entities.At(i);
        if (!h.IsValid() || m_nodes.Data()[i].self != h) {
            continue;
        }
        const PresentationNode& n = m_nodes.Data()[i];
        PresentationNodeSnapshot row{};
        row.entity = EntityRef{World(), h};
        row.uuid = n.uuid;
        row.parent = n.parent.IsValid() ? EntityRef{World(), n.parent} : EntityRef{};
        row.siblingOrder = n.siblingOrder;
        row.depth = n.depth;
        row.local = n.local;
        row.worldMatrix = n.worldMatrix;
        row.interpolationStartWorld = n.interpolationStartWorld;
        row.activeSelf = n.activeSelf;
        row.activeInHierarchy = n.activeInHierarchy;
        row.visibleSelf = n.visibleSelf;
        row.effectiveVisible = n.effectiveVisible;
        row.localTint = n.localTint;
        row.inheritedTint = n.inheritedTint;
        (void)snap.nodes.TryPushBack(row);
    }
    return snap;
}

} // namespace nova::scene
