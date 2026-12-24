#include "prefab.hpp"
#include <math.h>
#include <string.h>

namespace nova::scene {
namespace {

constexpr uint32_t kNoExpandedIndex = UINT32_MAX;
constexpr size_t kNpf1HeaderSize = 20u;
constexpr size_t kNpf1FieldHeaderSize = 14u;

template <typename T>
[[nodiscard]] bool GrowArray(Array<T>& arr, size_t minNeeded) noexcept {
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

[[nodiscard]] bool IsValidNodeName(StringView name) noexcept {
    if (name.IsEmpty() || name.ContainsEmbeddedNul() || !name.CheckUtf8().IsValid()) {
        return false;
    }
    for (size_t i = 0; i < name.Size(); ++i) {
        if (name[i] == '/') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsValidUtf8Text(StringView text) noexcept {
    return !text.ContainsEmbeddedNul() && text.CheckUtf8().IsValid();
}

[[nodiscard]] bool IsValidPrefabValue(const PrefabValue& value) noexcept {
    switch (value.type) {
    case PrefabValueType::Bool:
    case PrefabValueType::Int64:
        return true;
    case PrefabValueType::Float64:
        return isfinite(value.floatValue) != 0;
    case PrefabValueType::String:
        return IsValidUtf8Text(value.stringValue.View());
    case PrefabValueType::None:
    default:
        return false;
    }
}

[[nodiscard]] uint64_t ReadLe64(const uint8_t* ptr) noexcept {
    uint64_t out = 0;
    for (unsigned i = 0; i < 8u; ++i) {
        out |= static_cast<uint64_t>(ptr[i]) << (i * 8u);
    }
    return out;
}

[[nodiscard]] uint32_t ReadLe32(const uint8_t* ptr) noexcept {
    uint32_t out = 0;
    for (unsigned i = 0; i < 4u; ++i) {
        out |= static_cast<uint32_t>(ptr[i]) << (i * 8u);
    }
    return out;
}

void WriteLe64(uint8_t* dst, uint64_t value) noexcept {
    for (unsigned i = 0; i < 8u; ++i) {
        dst[i] = static_cast<uint8_t>(value & 0xFFu);
        value >>= 8u;
    }
}

void WriteLe32(uint8_t* dst, uint32_t value) noexcept {
    for (unsigned i = 0; i < 4u; ++i) {
        dst[i] = static_cast<uint8_t>(value & 0xFFu);
        value >>= 8u;
    }
}

[[nodiscard]] EntityUUID DeriveInstanceUuid(uint64_t salt, uint64_t instanceId, uint64_t prefabId,
                                            uint32_t ordinal) noexcept {
    const uint64_t hi =
        Mix64(salt ^ Mix64(instanceId * UINT64_C(0x9E3779B97F4A7C15) ^ Mix64(prefabId + UINT64_C(1))));
    const uint64_t lo =
        Mix64((static_cast<uint64_t>(ordinal) + 1u) ^ Mix64(instanceId + UINT64_C(0xBF58476D1CE4E5B9)) ^ salt);
    return EntityUUID{hi ? hi : 1ULL, lo ? lo : 1ULL};
}

void RecordConflict(PrefabReport* report, PrefabConflictReason reason, ErrorCode code, uint32_t overrideIndex,
                    uint64_t prefabId, uint32_t nodeId, uint64_t stableFieldId, PrefabValueType expectedType,
                    PrefabValueType actualType, StringView path, StringView detail) noexcept {
    if (!report) {
        return;
    }
    if (report->error.IsOk()) {
        report->error = Fail(code, detail, overrideIndex == UINT32_MAX ? 0u : overrideIndex);
    }
    if (!GrowArray(report->conflicts, report->conflicts.Size() + 1u)) {
        return;
    }
    PrefabConflict item(report->Allocator());
    item.reason = reason;
    item.code = code;
    item.overrideIndex = overrideIndex;
    item.prefabId = prefabId;
    item.nodeId = nodeId;
    item.stableFieldId = stableFieldId;
    item.expectedType = expectedType;
    item.actualType = actualType;
    if (!path.IsEmpty()) {
        (void)item.path.TryAssign(path);
    }
    if (!detail.IsEmpty()) {
        (void)item.detail.TryAssign(detail);
    }
    (void)report->conflicts.TryPushBack(std::move(item));
}

struct StagedNode {
    String path;
    String name;
    String tag;
    uint64_t sourcePrefabId = 0;
    uint32_t localNodeId = 0;
    uint32_t parentExpandedIdx = kNoExpandedIndex;
    uint32_t targetExpandedIdx = kNoExpandedIndex;
    EntityUUID externalTarget{};
    Transform2D local{};
    int32_t score = 0;
    bool localEnabled = true;
    bool effectiveEnabled = true;
    bool isRootOfTopPrefab = false;
    Array<PrefabField> fields;
    EntityUUID assignedUuid{};
    EntityHandle spawnedHandle{};

    explicit StagedNode(AllocatorContext allocator) noexcept
        : path(allocator), name(allocator), tag(allocator), fields(allocator) {}
    StagedNode(StagedNode&&) noexcept = default;
    StagedNode& operator=(StagedNode&&) noexcept = default;
    StagedNode(const StagedNode&) = delete;
    StagedNode& operator=(const StagedNode&) = delete;
};

struct ExpandFrame {
    const PrefabAsset* asset = nullptr;
    uint64_t prefabId = 0;
    uint32_t mountParentExpandedIdx = kNoExpandedIndex;
    uint32_t depth = 0;
    size_t subStart = 0;
    size_t nextOrderIdx = 0;
    const PrefabNode* mountNode = nullptr;
    uint64_t mountOwnerPrefabId = 0;
    String pathPrefix;
    Array<uint32_t> order;
    Array<uint32_t> localToExpanded;

    explicit ExpandFrame(AllocatorContext allocator) noexcept
        : pathPrefix(allocator), order(allocator), localToExpanded(allocator) {}
    ExpandFrame(ExpandFrame&&) noexcept = default;
    ExpandFrame& operator=(ExpandFrame&&) noexcept = default;
    ExpandFrame(const ExpandFrame&) = delete;
    ExpandFrame& operator=(const ExpandFrame&) = delete;
};

[[nodiscard]] Result<void> ValidateSingleAssetLocal(const PrefabAsset& asset, PrefabReport* report) noexcept {
    if (asset.prefabId == 0u || asset.version == 0u || asset.nodes.IsEmpty() ||
        asset.nodes.Size() > kMaxPrefabNodesPerAsset) {
        RecordConflict(report, PrefabConflictReason::InvalidAsset, ErrorCode::InvalidArgument, UINT32_MAX,
                       asset.prefabId, 0u, 0u, PrefabValueType::None, PrefabValueType::None, {},
                       "invalid prefab header or node count");
        return Fail(ErrorCode::InvalidArgument, "invalid prefab asset");
    }
    const size_t n = asset.nodes.Size();
    for (size_t i = 0; i < n; ++i) {
        const PrefabNode& node = asset.nodes.Data()[i];
        if (node.nodeId == kInvalidNodeId || !IsValidNodeName(node.name.View()) ||
            !IsValidUtf8Text(node.tag.View()) || !Hierarchy::Finite(node.local)) {
            RecordConflict(report, PrefabConflictReason::InvalidAsset, ErrorCode::InvalidArgument, UINT32_MAX,
                           asset.prefabId, node.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                           node.name.View(), "invalid prefab node");
            return Fail(ErrorCode::InvalidArgument, "invalid prefab node", static_cast<uint32_t>(i));
        }
        if (node.fields.Size() > kMaxPrefabFieldsPerNode) {
            RecordConflict(report, PrefabConflictReason::CapacityExceeded, ErrorCode::OutOfCapacity, UINT32_MAX,
                           asset.prefabId, node.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                           node.name.View(), "too many fields");
            return Fail(ErrorCode::OutOfCapacity, "prefab fields", static_cast<uint32_t>(i));
        }
        for (size_t j = 0; j < i; ++j) {
            const PrefabNode& prev = asset.nodes.Data()[j];
            if (prev.nodeId == node.nodeId) {
                RecordConflict(report, PrefabConflictReason::InvalidAsset, ErrorCode::DuplicateKey, UINT32_MAX,
                               asset.prefabId, node.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               node.name.View(), "duplicate nodeId");
                return Fail(ErrorCode::DuplicateKey, "duplicate nodeId", static_cast<uint32_t>(i));
            }
            if (prev.parentNodeId == node.parentNodeId && prev.name.View() == node.name.View()) {
                RecordConflict(report, PrefabConflictReason::InvalidAsset, ErrorCode::DuplicateKey, UINT32_MAX,
                               asset.prefabId, node.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               node.name.View(), "duplicate sibling node name");
                return Fail(ErrorCode::DuplicateKey, "duplicate sibling name", static_cast<uint32_t>(i));
            }
        }
        for (size_t f = 0; f < node.fields.Size(); ++f) {
            const PrefabField& field = node.fields.Data()[f];
            if (field.stableFieldId == 0u || !IsValidPrefabValue(field.value)) {
                RecordConflict(report, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, UINT32_MAX,
                               asset.prefabId, node.nodeId, field.stableFieldId, PrefabValueType::None,
                               field.value.type, node.name.View(), "invalid field");
                return Fail(ErrorCode::InvalidArgument, "invalid prefab field", static_cast<uint32_t>(f));
            }
            for (size_t g = 0; g < f; ++g) {
                if (node.fields.Data()[g].stableFieldId == field.stableFieldId) {
                    RecordConflict(report, PrefabConflictReason::InvalidAsset, ErrorCode::DuplicateKey, UINT32_MAX,
                                   asset.prefabId, node.nodeId, field.stableFieldId, PrefabValueType::None,
                                   field.value.type, node.name.View(), "duplicate stableFieldId");
                    return Fail(ErrorCode::DuplicateKey, "duplicate field id", static_cast<uint32_t>(f));
                }
            }
        }
        if (node.parentNodeId != kInvalidNodeId) {
            if (node.parentNodeId == node.nodeId) {
                RecordConflict(report, PrefabConflictReason::CyclicNodeHierarchy, ErrorCode::CyclicDependency,
                               UINT32_MAX, asset.prefabId, node.nodeId, 0u, PrefabValueType::None,
                               PrefabValueType::None, node.name.View(), "self-parent node");
                return Fail(ErrorCode::CyclicDependency, "cyclic node hierarchy", static_cast<uint32_t>(i));
            }
            if (!asset.FindNode(node.parentNodeId)) {
                RecordConflict(report, PrefabConflictReason::InvalidAsset, ErrorCode::MissingDependency, UINT32_MAX,
                               asset.prefabId, node.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               node.name.View(), "missing parent node");
                return Fail(ErrorCode::MissingDependency, "missing parent node", static_cast<uint32_t>(i));
            }
        }
        if (node.targetNodeId != kInvalidNodeId && !asset.FindNode(node.targetNodeId)) {
            RecordConflict(report, PrefabConflictReason::MissingTargetNode, ErrorCode::MissingDependency, UINT32_MAX,
                           asset.prefabId, node.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                           node.name.View(), "missing internal targetNodeId");
            return Fail(ErrorCode::MissingDependency, "missing targetNodeId", static_cast<uint32_t>(i));
        }
    }
    // Verify acyclic parent chains (bounded walk <= n steps per node).
    for (size_t i = 0; i < n; ++i) {
        uint32_t curParent = asset.nodes.Data()[i].parentNodeId;
        size_t steps = 0;
        while (curParent != kInvalidNodeId) {
            if (++steps > n) {
                RecordConflict(report, PrefabConflictReason::CyclicNodeHierarchy, ErrorCode::CyclicDependency,
                               UINT32_MAX, asset.prefabId, asset.nodes.Data()[i].nodeId, 0u, PrefabValueType::None,
                               PrefabValueType::None, asset.nodes.Data()[i].name.View(), "node parent cycle");
                return Fail(ErrorCode::CyclicDependency, "cyclic node hierarchy", static_cast<uint32_t>(i));
            }
            const PrefabNode* parentNode = asset.FindNode(curParent);
            if (!parentNode) {
                break;
            }
            curParent = parentNode->parentNodeId;
        }
    }
    return {};
}

[[nodiscard]] size_t FindLocalNodeIndex(const PrefabAsset& asset, uint32_t nodeId) noexcept {
    for (size_t i = 0; i < asset.nodes.Size(); ++i) {
        if (asset.nodes.Data()[i].nodeId == nodeId) {
            return i;
        }
    }
    return asset.nodes.Size();
}

[[nodiscard]] uint32_t FindStagedByPath(Span<const StagedNode> nodes, size_t rangeStart, size_t rangeEnd,
                                        StringView stripPrefix, StringView queryPath) noexcept {
    for (size_t i = rangeStart; i < rangeEnd; ++i) {
        StringView full = nodes[i].path.View();
        if (!stripPrefix.IsEmpty()) {
            if (!full.StartsWith(stripPrefix)) {
                continue;
            }
            full = full.Substr(stripPrefix.Size(), full.Size() - stripPrefix.Size());
        }
        if (full == queryPath) {
            return static_cast<uint32_t>(i);
        }
    }
    return kNoExpandedIndex;
}

[[nodiscard]] Result<void> ApplyOverridesToRange(Array<StagedNode>& nodes, size_t rangeStart, size_t rangeEnd,
                                                 StringView stripPrefix, Span<const PrefabOverride> overrides,
                                                 uint64_t ownerPrefabId, PrefabReport* report,
                                                 AllocatorContext allocator) noexcept {
    Error firstError{};
    bool hasError = false;
    auto recordFirst = [&](ErrorCode code, StringView msg, uint32_t pos) noexcept {
        if (!hasError) {
            firstError = Fail(code, msg, pos);
            hasError = true;
        }
    };

    for (uint32_t i = 0; i < static_cast<uint32_t>(overrides.Size()); ++i) {
        const PrefabOverride& ov = overrides[i];
        const StringView targetPath = ov.targetPath.View();
        if (targetPath.IsEmpty() || !IsValidUtf8Text(targetPath)) {
            RecordConflict(report, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, i, ownerPrefabId,
                           0u, ov.stableFieldId, PrefabValueType::None, ov.fieldValue.type, targetPath,
                           "invalid override path");
            recordFirst(ErrorCode::InvalidArgument, "invalid override path", i);
            continue;
        }
        const uint32_t idx = FindStagedByPath(nodes.AsSpan(), rangeStart, rangeEnd, stripPrefix, targetPath);
        if (idx == kNoExpandedIndex) {
            RecordConflict(report, PrefabConflictReason::MissingNodePath, ErrorCode::NotFound, i, ownerPrefabId, 0u,
                           ov.stableFieldId, PrefabValueType::None, ov.fieldValue.type, targetPath,
                           "missing target node path");
            recordFirst(ErrorCode::NotFound, "missing target node path", i);
            continue;
        }
        StagedNode& node = nodes.Data()[idx];
        switch (ov.kind) {
        case PrefabOverrideKind::Transform:
            if (!Hierarchy::Finite(ov.transform)) {
                RecordConflict(report, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, i,
                               node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               targetPath, "non-finite transform override");
                recordFirst(ErrorCode::InvalidArgument, "non-finite transform", i);
            } else {
                node.local = ov.transform;
            }
            break;
        case PrefabOverrideKind::Score:
            node.score = ov.score;
            break;
        case PrefabOverrideKind::Name:
            if (!IsValidNodeName(ov.textValue.View())) {
                RecordConflict(report, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, i,
                               node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               targetPath, "invalid name override");
                recordFirst(ErrorCode::InvalidArgument, "invalid name override", i);
            } else if (!node.name.TryAssign(ov.textValue.View())) {
                RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, i,
                               node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               targetPath, "name override alloc");
                return Fail(ErrorCode::OutOfMemory, "override name", i);
            }
            break;
        case PrefabOverrideKind::Tag:
            if (!IsValidUtf8Text(ov.textValue.View())) {
                RecordConflict(report, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, i,
                               node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               targetPath, "invalid tag override");
                recordFirst(ErrorCode::InvalidArgument, "invalid tag override", i);
            } else if (!node.tag.TryAssign(ov.textValue.View())) {
                RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, i,
                               node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               targetPath, "tag override alloc");
                return Fail(ErrorCode::OutOfMemory, "override tag", i);
            }
            break;
        case PrefabOverrideKind::Disabled:
            node.localEnabled = !ov.disabled;
            break;
        case PrefabOverrideKind::Field: {
            if (ov.stableFieldId == 0u || !IsValidPrefabValue(ov.fieldValue)) {
                RecordConflict(report, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, i,
                               node.sourcePrefabId, node.localNodeId, ov.stableFieldId, PrefabValueType::None,
                               ov.fieldValue.type, targetPath, "invalid field override");
                recordFirst(ErrorCode::InvalidArgument, "invalid field override", i);
                break;
            }
            PrefabField* baseField = nullptr;
            for (size_t f = 0; f < node.fields.Size(); ++f) {
                if (node.fields.Data()[f].stableFieldId == ov.stableFieldId) {
                    baseField = &node.fields.Data()[f];
                    break;
                }
            }
            if (!baseField) {
                RecordConflict(report, PrefabConflictReason::RemovedField, ErrorCode::NotFound, i, node.sourcePrefabId,
                               node.localNodeId, ov.stableFieldId, PrefabValueType::None, ov.fieldValue.type,
                               targetPath, "removed");
                recordFirst(ErrorCode::NotFound, "removed field", i);
                break;
            }
            if (baseField->value.type != ov.fieldValue.type) {
                RecordConflict(report, PrefabConflictReason::TypeMismatch, ErrorCode::IncompatibleContent, i,
                               node.sourcePrefabId, node.localNodeId, ov.stableFieldId, baseField->value.type,
                               ov.fieldValue.type, targetPath, "type_changed");
                recordFirst(ErrorCode::IncompatibleContent, "field type mismatch", i);
                break;
            }
            Result<PrefabValue> cloned = ov.fieldValue.Clone(allocator);
            if (!cloned) {
                RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, i,
                               node.sourcePrefabId, node.localNodeId, ov.stableFieldId, baseField->value.type,
                               ov.fieldValue.type, targetPath, "field override alloc");
                return cloned.GetError();
            }
            baseField->value = std::move(cloned.Value());
            baseField->overridden = true;
            break;
        }
        case PrefabOverrideKind::TargetNodePath: {
            if (ov.textValue.IsEmpty()) {
                node.targetExpandedIdx = kNoExpandedIndex;
                node.externalTarget = {};
                break;
            }
            const uint32_t targetIdx =
                FindStagedByPath(nodes.AsSpan(), rangeStart, rangeEnd, stripPrefix, ov.textValue.View());
            if (targetIdx == kNoExpandedIndex) {
                RecordConflict(report, PrefabConflictReason::MissingTargetPath, ErrorCode::NotFound, i,
                               node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               ov.textValue.View(), "missing target path");
                recordFirst(ErrorCode::NotFound, "missing target path", i);
                break;
            }
            node.targetExpandedIdx = targetIdx;
            node.externalTarget = {};
            break;
        }
        default:
            RecordConflict(report, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, i,
                           node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                           targetPath, "unknown override kind");
            recordFirst(ErrorCode::InvalidArgument, "unknown override kind", i);
            break;
        }
    }
    if (hasError) {
        return firstError;
    }
    return {};
}

[[nodiscard]] Result<void> PushExpandFrame(Array<ExpandFrame>& frames, const PrefabLibrary& library, uint64_t prefabId,
                                           StringView pathPrefix, uint32_t mountParentExpandedIdx, uint32_t depth,
                                           const PrefabNode* mountNode, uint64_t mountOwnerPrefabId, size_t subStart,
                                           PrefabReport* report, AllocatorContext allocator) noexcept {
    for (size_t i = 0; i < frames.Size(); ++i) {
        if (frames.Data()[i].prefabId == prefabId) {
            RecordConflict(report, PrefabConflictReason::CyclicPrefabNesting, ErrorCode::CyclicDependency, UINT32_MAX,
                           prefabId, 0u, 0u, PrefabValueType::None, PrefabValueType::None, pathPrefix,
                           "cyclic prefab nesting");
            return Fail(ErrorCode::CyclicDependency, "cyclic prefab nesting");
        }
    }
    if (depth > kMaxPrefabNestingDepth) {
        RecordConflict(report, PrefabConflictReason::MaxNestingDepthExceeded, ErrorCode::OutOfCapacity, UINT32_MAX,
                       prefabId, 0u, 0u, PrefabValueType::None, PrefabValueType::None, pathPrefix,
                       "prefab nesting depth exceeded");
        return Fail(ErrorCode::OutOfCapacity, "prefab nesting depth");
    }
    const PrefabAsset* asset = library.Find(prefabId);
    if (!asset) {
        RecordConflict(report, PrefabConflictReason::MissingPrefab, ErrorCode::MissingDependency, UINT32_MAX, prefabId,
                       0u, 0u, PrefabValueType::None, PrefabValueType::None, pathPrefix, "missing prefab asset");
        return Fail(ErrorCode::MissingDependency, "missing prefab");
    }
    Result<void> valid = ValidateSingleAssetLocal(*asset, report);
    if (!valid) {
        return valid;
    }

    const size_t n = asset->nodes.Size();
    ExpandFrame frame(allocator);
    frame.asset = asset;
    frame.prefabId = prefabId;
    frame.mountParentExpandedIdx = mountParentExpandedIdx;
    frame.depth = depth;
    frame.subStart = subStart;
    frame.mountNode = mountNode;
    frame.mountOwnerPrefabId = mountOwnerPrefabId;
    if (!pathPrefix.IsEmpty() && !frame.pathPrefix.TryAssign(pathPrefix)) {
        RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, prefabId, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, pathPrefix, "prefab prefix");
        return Fail(ErrorCode::OutOfMemory, "prefab prefix");
    }

    // Build deterministic parent-before-child preorder traversal iteratively.
    Array<uint8_t> visited(allocator);
    struct DfsItem {
        uint32_t localIdx = 0;
        uint32_t nextChildScan = 0;
    };
    Array<DfsItem> dfs(allocator);
    if (!frame.order.Reserve(n) || !PrepareColumn(visited, static_cast<uint32_t>(n), uint8_t{0}) || !dfs.Reserve(n) ||
        !PrepareColumn(frame.localToExpanded, static_cast<uint32_t>(n), kNoExpandedIndex)) {
        RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, prefabId, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, pathPrefix, "prefab traversal");
        return Fail(ErrorCode::OutOfMemory, "prefab traversal");
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(n); ++i) {
        if (asset->nodes.Data()[i].parentNodeId != kInvalidNodeId || visited.Data()[i]) {
            continue;
        }
        visited.Data()[i] = 1u;
        (void)frame.order.TryPushBack(i);
        (void)dfs.TryPushBack(DfsItem{i, 0u});
        while (!dfs.IsEmpty()) {
            DfsItem& top = dfs.Data()[dfs.Size() - 1u];
            const uint32_t parentId = asset->nodes.Data()[top.localIdx].nodeId;
            bool pushed = false;
            while (top.nextChildScan < static_cast<uint32_t>(n)) {
                const uint32_t cand = top.nextChildScan++;
                if (!visited.Data()[cand] && asset->nodes.Data()[cand].parentNodeId == parentId) {
                    visited.Data()[cand] = 1u;
                    (void)frame.order.TryPushBack(cand);
                    (void)dfs.TryPushBack(DfsItem{cand, 0u});
                    pushed = true;
                    break;
                }
            }
            if (!pushed) {
                dfs.PopBack();
            }
        }
    }
    if (frame.order.Size() != n) {
        RecordConflict(report, PrefabConflictReason::CyclicNodeHierarchy, ErrorCode::CyclicDependency, UINT32_MAX,
                       prefabId, 0u, 0u, PrefabValueType::None, PrefabValueType::None, pathPrefix,
                       "unreachable or cyclic node hierarchy");
        return Fail(ErrorCode::CyclicDependency, "cyclic node hierarchy");
    }
    if (!GrowArray(frames, frames.Size() + 1u) || !frames.TryPushBack(std::move(frame))) {
        RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, prefabId, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, pathPrefix, "prefab frame stack");
        return Fail(ErrorCode::OutOfMemory, "prefab stack");
    }
    return {};
}

// Bounded iterative expansion avoids deep C++ call stacks on 64 KiB WASM/ASan stacks.
[[nodiscard]] Result<void> ExpandPrefabIterative(const PrefabLibrary& library, uint64_t rootPrefabId,
                                                 Array<StagedNode>& outNodes, PrefabReport* report,
                                                 AllocatorContext allocator) noexcept {
    Array<ExpandFrame> frames(allocator);
    Result<void> rootPush = PushExpandFrame(frames, library, rootPrefabId, {}, kNoExpandedIndex, 0u, nullptr, 0u,
                                            outNodes.Size(), report, allocator);
    if (!rootPush) {
        return rootPush;
    }

    while (!frames.IsEmpty()) {
        ExpandFrame& top = frames.Data()[frames.Size() - 1u];
        const PrefabAsset& asset = *top.asset;
        if (top.nextOrderIdx < top.order.Size()) {
            const uint32_t localIdx = top.order.Data()[top.nextOrderIdx++];
            const PrefabNode& src = asset.nodes.Data()[localIdx];
            if (outNodes.Size() >= kMaxPrefabExpandedNodes) {
                RecordConflict(report, PrefabConflictReason::CapacityExceeded, ErrorCode::OutOfCapacity, UINT32_MAX,
                               top.prefabId, src.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               src.name.View(), "expanded node limit exceeded");
                return Fail(ErrorCode::OutOfCapacity, "prefab node limit");
            }
            uint32_t parentExpanded = top.mountParentExpandedIdx;
            if (src.parentNodeId != kInvalidNodeId) {
                const size_t parentLocalIdx = FindLocalNodeIndex(asset, src.parentNodeId);
                parentExpanded = top.localToExpanded.Data()[parentLocalIdx];
            }
            String nodePath(allocator);
            if (parentExpanded == kNoExpandedIndex) {
                if (!top.pathPrefix.IsEmpty()) {
                    if (!nodePath.TryAppend(top.pathPrefix.View()) || !nodePath.TryAppend("/")) {
                        RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX,
                                       top.prefabId, src.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                                       src.name.View(), "node path");
                        return Fail(ErrorCode::OutOfMemory, "node path");
                    }
                }
                if (!nodePath.TryAppend(src.name.View())) {
                    RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX,
                                   top.prefabId, src.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                                   src.name.View(), "node path");
                    return Fail(ErrorCode::OutOfMemory, "node path");
                }
            } else {
                const StringView parentPath = outNodes.Data()[parentExpanded].path.View();
                if (!nodePath.TryAppend(parentPath) || !nodePath.TryAppend("/") || !nodePath.TryAppend(src.name.View())) {
                    RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX,
                                   top.prefabId, src.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                                   src.name.View(), "node path");
                    return Fail(ErrorCode::OutOfMemory, "node path");
                }
            }
            for (size_t existing = 0; existing < outNodes.Size(); ++existing) {
                if (outNodes.Data()[existing].path.View() == nodePath.View()) {
                    RecordConflict(report, PrefabConflictReason::InvalidAsset, ErrorCode::DuplicateKey, UINT32_MAX,
                                   top.prefabId, src.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                                   nodePath.View(), "duplicate expanded node path");
                    return Fail(ErrorCode::DuplicateKey, "duplicate node path");
                }
            }

            StagedNode staged(allocator);
            staged.path = std::move(nodePath);
            if (!staged.name.TryAssign(src.name.View()) || !staged.tag.TryAssign(src.tag.View())) {
                RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX,
                               top.prefabId, src.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               staged.path.View(), "staged node text");
                return Fail(ErrorCode::OutOfMemory, "staged node text");
            }
            staged.sourcePrefabId = top.prefabId;
            staged.localNodeId = src.nodeId;
            staged.parentExpandedIdx = parentExpanded;
            staged.externalTarget = src.externalTarget;
            staged.local = src.local;
            staged.score = src.score;
            staged.localEnabled = src.enabled;
            staged.effectiveEnabled = src.enabled;
            staged.isRootOfTopPrefab = (top.depth == 0u && src.parentNodeId == kInvalidNodeId);
            if (!src.fields.IsEmpty()) {
                if (!staged.fields.Reserve(src.fields.Size())) {
                    RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX,
                                   top.prefabId, src.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                                   staged.path.View(), "staged fields");
                    return Fail(ErrorCode::OutOfMemory, "staged fields");
                }
                for (size_t f = 0; f < src.fields.Size(); ++f) {
                    const PrefabField& srcField = src.fields.Data()[f];
                    Result<PrefabValue> clonedVal = srcField.value.Clone(allocator);
                    if (!clonedVal) {
                        RecordConflict(report, PrefabConflictReason::OutOfMemory, clonedVal.Code(), UINT32_MAX,
                                       top.prefabId, src.nodeId, srcField.stableFieldId, PrefabValueType::None,
                                       srcField.value.type, staged.path.View(), clonedVal.GetError().message);
                        return clonedVal.GetError();
                    }
                    PrefabField copiedField;
                    copiedField.stableFieldId = srcField.stableFieldId;
                    copiedField.value = std::move(clonedVal.Value());
                    copiedField.overridden = srcField.overridden;
                    (void)staged.fields.TryPushBack(std::move(copiedField));
                }
            }

            if (!GrowArray(outNodes, outNodes.Size() + 1u)) {
                RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX,
                               top.prefabId, src.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               staged.path.View(), "staged nodes");
                return Fail(ErrorCode::OutOfMemory, "staged nodes");
            }
            const uint32_t expandedIdx = static_cast<uint32_t>(outNodes.Size());
            (void)outNodes.TryPushBack(std::move(staged));
            top.localToExpanded.Data()[localIdx] = expandedIdx;

            if (src.nestedPrefabId != 0u) {
                String mountPrefix(allocator);
                if (!mountPrefix.TryAssign(outNodes.Data()[expandedIdx].path.View())) {
                    RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX,
                                   top.prefabId, src.nodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                                   outNodes.Data()[expandedIdx].path.View(), "nested prefix");
                    return Fail(ErrorCode::OutOfMemory, "nested prefix");
                }
                const uint32_t childDepth = top.depth + 1u;
                const uint64_t ownerId = top.prefabId;
                const uint64_t nestedId = src.nestedPrefabId;
                const PrefabNode* mountPtr = &src;
                // Do not touch `top` after PushExpandFrame because `frames` may grow.
                Result<void> sub = PushExpandFrame(frames, library, nestedId, mountPrefix.View(), expandedIdx,
                                                   childDepth, mountPtr, ownerId, outNodes.Size(), report, allocator);
                if (!sub) {
                    return sub;
                }
            }
            continue;
        }

        // Frame complete: wire internal targetNodeId references for this asset's expansion frame.
        const size_t n = asset.nodes.Size();
        for (size_t localIdx = 0; localIdx < n; ++localIdx) {
            const PrefabNode& src = asset.nodes.Data()[localIdx];
            if (src.targetNodeId != kInvalidNodeId) {
                const size_t targetLocalIdx = FindLocalNodeIndex(asset, src.targetNodeId);
                const uint32_t ownerExp = top.localToExpanded.Data()[localIdx];
                const uint32_t targetExp = top.localToExpanded.Data()[targetLocalIdx];
                outNodes.Data()[ownerExp].targetExpandedIdx = targetExp;
                outNodes.Data()[ownerExp].externalTarget = {};
            }
        }
        // Apply per-mount nested overrides if this frame was mounted by a parent node.
        if (top.mountNode != nullptr && !top.mountNode->nestedOverrides.IsEmpty()) {
            String stripPrefix(allocator);
            if (!stripPrefix.TryAppend(top.pathPrefix.View()) || !stripPrefix.TryAppend("/")) {
                RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX,
                               top.mountOwnerPrefabId, top.mountNode->nodeId, 0u, PrefabValueType::None,
                               PrefabValueType::None, top.pathPrefix.View(), "nested override prefix");
                return Fail(ErrorCode::OutOfMemory, "nested override prefix");
            }
            Result<void> applied = ApplyOverridesToRange(outNodes, top.subStart, outNodes.Size(), stripPrefix.View(),
                                                         top.mountNode->nestedOverrides.AsSpan(),
                                                         top.mountOwnerPrefabId, report, allocator);
            if (!applied) {
                return applied;
            }
        }
        frames.PopBack();
    }
    return {};
}

[[nodiscard]] Result<uint32_t> FinalizeStagedNodes(Array<StagedNode>& nodes, uint64_t rootPrefabId,
                                                   uint64_t instanceId, uint64_t uuidSalt,
                                                   const Optional<Transform2D>& rootTransform,
                                                   PrefabReport* report) noexcept {
    if (rootTransform.HasValue() && !Hierarchy::Finite(rootTransform.Value())) {
        RecordConflict(report, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, UINT32_MAX, rootPrefabId,
                       0u, 0u, PrefabValueType::None, PrefabValueType::None, {}, "non-finite rootTransform");
        return Fail(ErrorCode::InvalidArgument, "non-finite rootTransform");
    }
    uint32_t enabledCount = 0u;
    for (size_t i = 0; i < nodes.Size(); ++i) {
        StagedNode& node = nodes.Data()[i];
        if (node.parentExpandedIdx == kNoExpandedIndex) {
            node.effectiveEnabled = node.localEnabled;
        } else {
            node.effectiveEnabled = node.localEnabled && nodes.Data()[node.parentExpandedIdx].effectiveEnabled;
        }
        if (node.isRootOfTopPrefab && rootTransform.HasValue()) {
            const Transform2D composed = rootTransform.Value().Compose(node.local);
            if (!Hierarchy::Finite(composed)) {
                RecordConflict(report, PrefabConflictReason::TransformOverflow, ErrorCode::Overflow, UINT32_MAX,
                               node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               node.path.View(), "root transform overflow");
                return Fail(ErrorCode::Overflow, "root transform overflow");
            }
            node.local = composed;
        }
        if (node.effectiveEnabled) {
            node.assignedUuid = DeriveInstanceUuid(uuidSalt, instanceId, rootPrefabId, static_cast<uint32_t>(i));
            ++enabledCount;
        } else {
            node.assignedUuid = {};
        }
    }
    return enabledCount;
}

[[nodiscard]] EntityUUID ResolveTargetUuidForNode(Span<const StagedNode> nodes, const StagedNode& node) noexcept {
    if (node.targetExpandedIdx != kNoExpandedIndex) {
        const StagedNode& targetNode = nodes[node.targetExpandedIdx];
        return targetNode.effectiveEnabled ? targetNode.assignedUuid : EntityUUID{};
    }
    return node.externalTarget;
}

[[nodiscard]] Result<void> CommitStagedBatchToWorld(SceneWorld& world, Array<StagedNode>& nodes,
                                                    EntityHandle externalParent, Array<EntityHandle>& spawnedLog,
                                                    PrefabReport* report) noexcept {
    for (size_t i = 0; i < nodes.Size(); ++i) {
        StagedNode& node = nodes.Data()[i];
        if (!node.effectiveEnabled) {
            continue;
        }
        const EntityUUID targetUuid = ResolveTargetUuidForNode(nodes.AsSpan(), node);
        Result<EntityHandle> spawned = world.Spawn(node.assignedUuid, Attributes{node.score, targetUuid}, node.local);
        if (!spawned) {
            const PrefabConflictReason reason = spawned.Code() == ErrorCode::OutOfCapacity
                                                    ? PrefabConflictReason::CapacityExceeded
                                                    : (spawned.Code() == ErrorCode::DuplicateKey
                                                           ? PrefabConflictReason::DuplicateUuid
                                                           : PrefabConflictReason::OutOfMemory);
            RecordConflict(report, reason, spawned.Code(), UINT32_MAX, node.sourcePrefabId, node.localNodeId, 0u,
                           PrefabValueType::None, PrefabValueType::None, node.path.View(), spawned.GetError().message);
            return spawned.GetError();
        }
        node.spawnedHandle = spawned.Value();
        (void)spawnedLog.TryPushBack(node.spawnedHandle);
    }
    for (size_t i = 0; i < nodes.Size(); ++i) {
        const StagedNode& node = nodes.Data()[i];
        if (!node.effectiveEnabled) {
            continue;
        }
        const EntityHandle parentHandle = node.parentExpandedIdx == kNoExpandedIndex
                                              ? externalParent
                                              : nodes.Data()[node.parentExpandedIdx].spawnedHandle;
        if (parentHandle.IsValid()) {
            Result<void> linked = world.SetParent(node.spawnedHandle, parentHandle);
            if (!linked) {
                RecordConflict(report, PrefabConflictReason::InvalidAsset, linked.Code(), UINT32_MAX,
                               node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                               node.path.View(), linked.GetError().message);
                return linked.GetError();
            }
        }
    }
    return {};
}

} // namespace

struct PrefabWorldTransaction {
    [[nodiscard]] static uint32_t AttributesAvailable(const SceneWorld& world) noexcept {
        return world.AttributesAvailableCount();
    }
    [[nodiscard]] static SpawnRollbackMark Begin(const SceneWorld& world) noexcept {
        return world.BeginSpawnTransaction();
    }
    static void Revert(SceneWorld& world, Span<const EntityHandle> spawned, const SpawnRollbackMark& mark) noexcept {
        world.RevertSpawnedEntities(spawned, mark);
    }
};

struct PrefabInstanceBuilder {
    static void PopulateNoAlloc(PrefabInstance& instance, const SceneWorld& world, uint64_t prefabId,
                                uint64_t instanceId, WorldKey worldKey, uint32_t spawnedCount,
                                EntityHandle externalParent, EntityUUID externalParentUuid,
                                Array<StagedNode>& nodes) noexcept {
        instance.m_prefabId = prefabId;
        instance.m_instanceId = instanceId;
        instance.m_worldKey = worldKey;
        instance.m_spawnedCount = spawnedCount;
        // Resolve handles/UUIDs before moving out of nodes.
        for (size_t i = 0; i < nodes.Size(); ++i) {
            StagedNode& src = nodes.Data()[i];
            InstantiatedNode outNode;
            outNode.sourcePrefabId = src.sourcePrefabId;
            outNode.localNodeId = src.localNodeId;
            outNode.handle = src.effectiveEnabled ? src.spawnedHandle : EntityHandle{};
            outNode.uuid = src.effectiveEnabled ? src.assignedUuid : EntityUUID{};
            if (src.effectiveEnabled) {
                if (src.parentExpandedIdx == kNoExpandedIndex) {
                    outNode.parentHandle = externalParent;
                    outNode.parentUuid = externalParentUuid;
                } else {
                    outNode.parentHandle = nodes.Data()[src.parentExpandedIdx].spawnedHandle;
                    outNode.parentUuid = nodes.Data()[src.parentExpandedIdx].assignedUuid;
                }
                if (src.targetExpandedIdx != kNoExpandedIndex) {
                    const StagedNode& tgt = nodes.Data()[src.targetExpandedIdx];
                    if (tgt.effectiveEnabled) {
                        outNode.targetHandle = tgt.spawnedHandle;
                        outNode.targetUuid = tgt.assignedUuid;
                    }
                } else if (src.externalTarget.Valid()) {
                    outNode.targetUuid = src.externalTarget;
                    outNode.targetHandle = world.Resolve(src.externalTarget);
                }
            }
            outNode.localTransform = src.local;
            outNode.score = src.score;
            outNode.enabled = src.effectiveEnabled;
            outNode.path = std::move(src.path);
            outNode.name = std::move(src.name);
            outNode.tag = std::move(src.tag);
            outNode.fields = std::move(src.fields);
            (void)instance.m_nodes.TryPushBack(std::move(outNode));
        }
    }
};

// --- PrefabValue ---

PrefabValue PrefabValue::FromBool(bool value) noexcept {
    PrefabValue out;
    out.type = PrefabValueType::Bool;
    out.boolValue = value;
    return out;
}

PrefabValue PrefabValue::FromInt64(int64_t value) noexcept {
    PrefabValue out;
    out.type = PrefabValueType::Int64;
    out.intValue = value;
    return out;
}

Result<PrefabValue> PrefabValue::FromFloat64(double value) noexcept {
    if (!isfinite(value)) {
        return Fail(ErrorCode::InvalidArgument, "non-finite float64");
    }
    PrefabValue out;
    out.type = PrefabValueType::Float64;
    out.floatValue = value;
    return out;
}

Result<PrefabValue> PrefabValue::FromString(AllocatorContext allocator, StringView value) noexcept {
    if (!IsValidUtf8Text(value)) {
        return Fail(ErrorCode::InvalidArgument, "invalid utf8");
    }
    PrefabValue out(allocator);
    out.type = PrefabValueType::String;
    if (!out.stringValue.TryAssign(value)) {
        return Fail(ErrorCode::OutOfMemory, "prefab string");
    }
    return out;
}

Result<PrefabValue> PrefabValue::Clone(AllocatorContext allocator) const noexcept {
    switch (type) {
    case PrefabValueType::Bool:
        return FromBool(boolValue);
    case PrefabValueType::Int64:
        return FromInt64(intValue);
    case PrefabValueType::Float64:
        return FromFloat64(floatValue);
    case PrefabValueType::String:
        return FromString(allocator, stringValue.View());
    case PrefabValueType::None:
    default:
        return PrefabValue(allocator);
    }
}

bool PrefabValue::Equals(const PrefabValue& other) const noexcept {
    if (type != other.type) {
        return false;
    }
    switch (type) {
    case PrefabValueType::None:
        return true;
    case PrefabValueType::Bool:
        return boolValue == other.boolValue;
    case PrefabValueType::Int64:
        return intValue == other.intValue;
    case PrefabValueType::Float64:
        return floatValue == other.floatValue;
    case PrefabValueType::String:
        return stringValue.View() == other.stringValue.View();
    default:
        return false;
    }
}

// --- PrefabOverride ---

Result<PrefabOverride> PrefabOverride::MakeTransform(AllocatorContext allocator, StringView path,
                                                     Transform2D local) noexcept {
    PrefabOverride ov(allocator);
    ov.kind = PrefabOverrideKind::Transform;
    ov.transform = local;
    if (!ov.targetPath.TryAssign(path)) {
        return Fail(ErrorCode::OutOfMemory, "override path");
    }
    return ov;
}

Result<PrefabOverride> PrefabOverride::MakeScore(AllocatorContext allocator, StringView path,
                                                 int32_t scoreValue) noexcept {
    PrefabOverride ov(allocator);
    ov.kind = PrefabOverrideKind::Score;
    ov.score = scoreValue;
    if (!ov.targetPath.TryAssign(path)) {
        return Fail(ErrorCode::OutOfMemory, "override path");
    }
    return ov;
}

Result<PrefabOverride> PrefabOverride::MakeName(AllocatorContext allocator, StringView path,
                                                StringView newName) noexcept {
    PrefabOverride ov(allocator);
    ov.kind = PrefabOverrideKind::Name;
    if (!ov.targetPath.TryAssign(path) || !ov.textValue.TryAssign(newName)) {
        return Fail(ErrorCode::OutOfMemory, "override name");
    }
    return ov;
}

Result<PrefabOverride> PrefabOverride::MakeTag(AllocatorContext allocator, StringView path,
                                               StringView newTag) noexcept {
    PrefabOverride ov(allocator);
    ov.kind = PrefabOverrideKind::Tag;
    if (!ov.targetPath.TryAssign(path) || !ov.textValue.TryAssign(newTag)) {
        return Fail(ErrorCode::OutOfMemory, "override tag");
    }
    return ov;
}

Result<PrefabOverride> PrefabOverride::MakeDisabled(AllocatorContext allocator, StringView path,
                                                    bool isDisabled) noexcept {
    PrefabOverride ov(allocator);
    ov.kind = PrefabOverrideKind::Disabled;
    ov.disabled = isDisabled;
    if (!ov.targetPath.TryAssign(path)) {
        return Fail(ErrorCode::OutOfMemory, "override disabled");
    }
    return ov;
}

Result<PrefabOverride> PrefabOverride::MakeField(AllocatorContext allocator, StringView path, uint64_t fieldId,
                                                 PrefabValue value) noexcept {
    PrefabOverride ov(allocator);
    ov.kind = PrefabOverrideKind::Field;
    ov.stableFieldId = fieldId;
    ov.fieldValue = std::move(value);
    if (!ov.targetPath.TryAssign(path)) {
        return Fail(ErrorCode::OutOfMemory, "override field");
    }
    return ov;
}

Result<PrefabOverride> PrefabOverride::MakeTargetPath(AllocatorContext allocator, StringView path,
                                                      StringView targetNodePath) noexcept {
    PrefabOverride ov(allocator);
    ov.kind = PrefabOverrideKind::TargetNodePath;
    if (!ov.targetPath.TryAssign(path) || !ov.textValue.TryAssign(targetNodePath)) {
        return Fail(ErrorCode::OutOfMemory, "override target");
    }
    return ov;
}

Result<PrefabOverride> PrefabOverride::Clone(AllocatorContext allocator) const noexcept {
    PrefabOverride out(allocator);
    out.kind = kind;
    out.stableFieldId = stableFieldId;
    out.transform = transform;
    out.score = score;
    out.disabled = disabled;
    if (!out.targetPath.TryAssign(targetPath.View()) || !out.textValue.TryAssign(textValue.View())) {
        return Fail(ErrorCode::OutOfMemory, "clone override");
    }
    Result<PrefabValue> clonedVal = fieldValue.Clone(allocator);
    if (!clonedVal) {
        return clonedVal.GetError();
    }
    out.fieldValue = std::move(clonedVal.Value());
    return out;
}

// --- PrefabNode ---

Result<void> PrefabNode::SetField(uint64_t stableFieldId, PrefabValue value, bool overridden) noexcept {
    if (stableFieldId == 0u || !IsValidPrefabValue(value)) {
        return Fail(ErrorCode::InvalidArgument, "prefab field");
    }
    for (size_t i = 0; i < fields.Size(); ++i) {
        if (fields.Data()[i].stableFieldId == stableFieldId) {
            fields.Data()[i].value = std::move(value);
            fields.Data()[i].overridden = overridden;
            return {};
        }
    }
    if (fields.Size() >= kMaxPrefabFieldsPerNode) {
        return Fail(ErrorCode::OutOfCapacity, "prefab fields");
    }
    if (!GrowArray(fields, fields.Size() + 1u)) {
        return Fail(ErrorCode::OutOfMemory, "prefab fields");
    }
    PrefabField entry;
    entry.stableFieldId = stableFieldId;
    entry.value = std::move(value);
    entry.overridden = overridden;
    (void)fields.TryPushBack(std::move(entry));
    return {};
}

Result<void> PrefabNode::AddNestedOverride(PrefabOverride item) noexcept {
    if (!GrowArray(nestedOverrides, nestedOverrides.Size() + 1u)) {
        return Fail(ErrorCode::OutOfMemory, "nested overrides");
    }
    (void)nestedOverrides.TryPushBack(std::move(item));
    return {};
}

const PrefabField* PrefabNode::FindField(uint64_t stableFieldId) const noexcept {
    for (size_t i = 0; i < fields.Size(); ++i) {
        if (fields.Data()[i].stableFieldId == stableFieldId) {
            return &fields.Data()[i];
        }
    }
    return nullptr;
}

Result<PrefabNode> PrefabNode::Clone(AllocatorContext allocator) const noexcept {
    PrefabNode out(allocator);
    out.nodeId = nodeId;
    out.parentNodeId = parentNodeId;
    out.targetNodeId = targetNodeId;
    out.externalTarget = externalTarget;
    out.local = local;
    out.score = score;
    out.enabled = enabled;
    out.nestedPrefabId = nestedPrefabId;
    if (!out.name.TryAssign(name.View()) || !out.tag.TryAssign(tag.View())) {
        return Fail(ErrorCode::OutOfMemory, "clone node");
    }
    if (!fields.IsEmpty()) {
        if (!out.fields.Reserve(fields.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone fields");
        }
        for (size_t i = 0; i < fields.Size(); ++i) {
            Result<PrefabValue> val = fields.Data()[i].value.Clone(allocator);
            if (!val) {
                return val.GetError();
            }
            PrefabField f;
            f.stableFieldId = fields.Data()[i].stableFieldId;
            f.value = std::move(val.Value());
            f.overridden = fields.Data()[i].overridden;
            (void)out.fields.TryPushBack(std::move(f));
        }
    }
    if (!nestedOverrides.IsEmpty()) {
        if (!out.nestedOverrides.Reserve(nestedOverrides.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone nested overrides");
        }
        for (size_t i = 0; i < nestedOverrides.Size(); ++i) {
            Result<PrefabOverride> ov = nestedOverrides.Data()[i].Clone(allocator);
            if (!ov) {
                return ov.GetError();
            }
            (void)out.nestedOverrides.TryPushBack(std::move(ov.Value()));
        }
    }
    return out;
}

// --- PrefabAsset ---

Result<void> PrefabAsset::AddNode(PrefabNode node) noexcept {
    if (nodes.Size() >= kMaxPrefabNodesPerAsset) {
        return Fail(ErrorCode::OutOfCapacity, "prefab nodes");
    }
    if (!GrowArray(nodes, nodes.Size() + 1u)) {
        return Fail(ErrorCode::OutOfMemory, "prefab nodes");
    }
    (void)nodes.TryPushBack(std::move(node));
    return {};
}

const PrefabNode* PrefabAsset::FindNode(uint32_t nodeId) const noexcept {
    for (size_t i = 0; i < nodes.Size(); ++i) {
        if (nodes.Data()[i].nodeId == nodeId) {
            return &nodes.Data()[i];
        }
    }
    return nullptr;
}

Result<PrefabAsset> PrefabAsset::Clone(AllocatorContext allocator) const noexcept {
    PrefabAsset out(allocator, prefabId, version);
    out.basePrefabId = basePrefabId;
    if (!out.name.TryAssign(name.View())) {
        return Fail(ErrorCode::OutOfMemory, "clone prefab name");
    }
    if (!nodes.IsEmpty()) {
        if (!out.nodes.Reserve(nodes.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone prefab nodes");
        }
        for (size_t i = 0; i < nodes.Size(); ++i) {
            Result<PrefabNode> cloned = nodes.Data()[i].Clone(allocator);
            if (!cloned) {
                return cloned.GetError();
            }
            (void)out.nodes.TryPushBack(std::move(cloned.Value()));
        }
    }
    return out;
}

// --- COOK-05 NPF1 Binary Codec ---

Result<CookedPrefabTable> DecodeCookedPrefabFields(Span<const uint8_t> bytes, AllocatorContext allocator) noexcept {
    if (bytes.Size() < kNpf1HeaderSize) {
        return Fail(ErrorCode::InvalidEncoding, "npf1 header");
    }
    if (bytes[0] != 'N' || bytes[1] != 'P' || bytes[2] != 'F' || bytes[3] != '1') {
        return Fail(ErrorCode::InvalidEncoding, "npf1 magic");
    }
    const uint64_t baseId = ReadLe64(bytes.Data() + 4u);
    const uint32_t version = ReadLe32(bytes.Data() + 12u);
    const uint32_t count = ReadLe32(bytes.Data() + 16u);
    if (version == 0u || count > kMaxPrefabFieldsPerNode) {
        return Fail(ErrorCode::InvalidEncoding, "npf1 header fields");
    }
    CookedPrefabTable table(allocator);
    table.basePrefabId = baseId;
    table.version = version;
    if (count > 0u && !table.fields.Reserve(count)) {
        return Fail(ErrorCode::OutOfMemory, "npf1 fields");
    }
    size_t pos = kNpf1HeaderSize;
    uint64_t prevKey = 0u;
    for (uint32_t i = 0; i < count; ++i) {
        if (bytes.Size() - pos < kNpf1FieldHeaderSize) {
            return Fail(ErrorCode::InvalidEncoding, "npf1 field header", i);
        }
        const uint64_t key = ReadLe64(bytes.Data() + pos);
        const uint8_t tag = bytes[pos + 8u];
        const uint8_t patched = bytes[pos + 9u];
        const uint32_t size = ReadLe32(bytes.Data() + pos + 10u);
        pos += kNpf1FieldHeaderSize;
        if (key == 0u || (i > 0u && key <= prevKey) || patched > 1u || size > bytes.Size() - pos) {
            return Fail(ErrorCode::InvalidEncoding, "npf1 field metadata", i);
        }
        prevKey = key;
        const uint8_t* payload = bytes.Data() + pos;
        pos += size;

        PrefabField field;
        field.stableFieldId = key;
        field.overridden = (patched != 0u);
        switch (static_cast<PrefabValueType>(tag)) {
        case PrefabValueType::Bool:
            if (size != 1u || payload[0] > 1u) {
                return Fail(ErrorCode::InvalidEncoding, "npf1 bool", i);
            }
            field.value = PrefabValue::FromBool(payload[0] != 0u);
            break;
        case PrefabValueType::Int64: {
            if (size != 8u) {
                return Fail(ErrorCode::InvalidEncoding, "npf1 int64", i);
            }
            const uint64_t raw = ReadLe64(payload);
            int64_t signedVal = 0;
            memcpy(&signedVal, &raw, sizeof(signedVal));
            field.value = PrefabValue::FromInt64(signedVal);
            break;
        }
        case PrefabValueType::Float64: {
            if (size != 8u) {
                return Fail(ErrorCode::InvalidEncoding, "npf1 float64", i);
            }
            const uint64_t raw = ReadLe64(payload);
            double dbl = 0.0;
            memcpy(&dbl, &raw, sizeof(dbl));
            Result<PrefabValue> val = PrefabValue::FromFloat64(dbl);
            if (!val) {
                return Fail(ErrorCode::InvalidEncoding, "npf1 non-finite float64", i);
            }
            field.value = std::move(val.Value());
            break;
        }
        case PrefabValueType::String: {
            StringView view(reinterpret_cast<const char*>(payload), size);
            Result<PrefabValue> val = PrefabValue::FromString(allocator, view);
            if (!val) {
                return val.Code() == ErrorCode::OutOfMemory ? val.GetError()
                                                            : Fail(ErrorCode::InvalidEncoding, "npf1 utf8", i);
            }
            field.value = std::move(val.Value());
            break;
        }
        default:
            return Fail(ErrorCode::InvalidEncoding, "npf1 tag", i);
        }
        (void)table.fields.TryPushBack(std::move(field));
    }
    if (pos != bytes.Size()) {
        return Fail(ErrorCode::InvalidEncoding, "npf1 trailing bytes");
    }
    return table;
}

Result<Array<uint8_t>> EncodeCookedPrefabFields(uint64_t basePrefabId, uint32_t version,
                                                Span<const PrefabField> fields, AllocatorContext allocator) noexcept {
    if (version == 0u || fields.Size() > kMaxPrefabFieldsPerNode) {
        return Fail(ErrorCode::InvalidArgument, "npf1 encode header");
    }
    // Sort field indices ascending by stableFieldId (aligned with COOK-05).
    Array<uint32_t> sortedIdx(allocator);
    if (!fields.IsEmpty() && !sortedIdx.Reserve(fields.Size())) {
        return Fail(ErrorCode::OutOfMemory, "npf1 sort");
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(fields.Size()); ++i) {
        if (fields[i].stableFieldId == 0u || !IsValidPrefabValue(fields[i].value)) {
            return Fail(ErrorCode::InvalidArgument, "npf1 field", i);
        }
        // Insertion into sortedIdx checking for duplicate keys.
        size_t pos = sortedIdx.Size();
        while (pos > 0u && fields[sortedIdx.Data()[pos - 1u]].stableFieldId > fields[i].stableFieldId) {
            --pos;
        }
        if (pos > 0u && fields[sortedIdx.Data()[pos - 1u]].stableFieldId == fields[i].stableFieldId) {
            return Fail(ErrorCode::DuplicateKey, "npf1 duplicate field", i);
        }
        (void)sortedIdx.TryPushBack(0u);
        for (size_t k = sortedIdx.Size() - 1u; k > pos; --k) {
            sortedIdx.Data()[k] = sortedIdx.Data()[k - 1u];
        }
        sortedIdx.Data()[pos] = i;
    }

    size_t totalBytes = kNpf1HeaderSize;
    for (size_t i = 0; i < sortedIdx.Size(); ++i) {
        const PrefabField& f = fields[sortedIdx.Data()[i]];
        size_t payloadSize = 0u;
        switch (f.value.type) {
        case PrefabValueType::Bool:
            payloadSize = 1u;
            break;
        case PrefabValueType::Int64:
        case PrefabValueType::Float64:
            payloadSize = 8u;
            break;
        case PrefabValueType::String:
            if (f.value.stringValue.Size() > UINT32_MAX) {
                return Fail(ErrorCode::Overflow, "npf1 string length");
            }
            payloadSize = f.value.stringValue.Size();
            break;
        default:
            return Fail(ErrorCode::InvalidArgument, "npf1 field type");
        }
        if (!CheckAddSize(totalBytes, kNpf1FieldHeaderSize, totalBytes) ||
            !CheckAddSize(totalBytes, payloadSize, totalBytes)) {
            return Fail(ErrorCode::Overflow, "npf1 size");
        }
    }

    if (totalBytes > UINT32_MAX) {
        return Fail(ErrorCode::Overflow, "npf1 size");
    }
    Array<uint8_t> out(allocator);
    if (!PrepareColumn(out, static_cast<uint32_t>(totalBytes), uint8_t{0})) {
        return Fail(ErrorCode::OutOfMemory, "npf1 buffer");
    }
    uint8_t* buf = out.Data();
    buf[0] = 'N';
    buf[1] = 'P';
    buf[2] = 'F';
    buf[3] = '1';
    WriteLe64(buf + 4u, basePrefabId);
    WriteLe32(buf + 12u, version);
    WriteLe32(buf + 16u, static_cast<uint32_t>(sortedIdx.Size()));
    size_t pos = kNpf1HeaderSize;
    for (size_t i = 0; i < sortedIdx.Size(); ++i) {
        const PrefabField& f = fields[sortedIdx.Data()[i]];
        WriteLe64(buf + pos, f.stableFieldId);
        buf[pos + 8u] = static_cast<uint8_t>(f.value.type);
        buf[pos + 9u] = f.overridden ? 1u : 0u;
        switch (f.value.type) {
        case PrefabValueType::Bool:
            WriteLe32(buf + pos + 10u, 1u);
            pos += kNpf1FieldHeaderSize;
            buf[pos++] = f.value.boolValue ? 1u : 0u;
            break;
        case PrefabValueType::Int64: {
            WriteLe32(buf + pos + 10u, 8u);
            pos += kNpf1FieldHeaderSize;
            uint64_t raw = 0;
            memcpy(&raw, &f.value.intValue, sizeof(raw));
            WriteLe64(buf + pos, raw);
            pos += 8u;
            break;
        }
        case PrefabValueType::Float64: {
            WriteLe32(buf + pos + 10u, 8u);
            pos += kNpf1FieldHeaderSize;
            uint64_t raw = 0;
            memcpy(&raw, &f.value.floatValue, sizeof(raw));
            WriteLe64(buf + pos, raw);
            pos += 8u;
            break;
        }
        case PrefabValueType::String: {
            const uint32_t len = static_cast<uint32_t>(f.value.stringValue.Size());
            WriteLe32(buf + pos + 10u, len);
            pos += kNpf1FieldHeaderSize;
            if (len > 0u) {
                memcpy(buf + pos, f.value.stringValue.Data(), len);
                pos += len;
            }
            break;
        }
        default:
            return Fail(ErrorCode::InvalidArgument, "npf1 encode type");
        }
    }
    return out;
}

// --- PrefabReport ---

void PrefabReport::Clear() noexcept {
    error = {};
    conflicts.Clear();
    rolledBack = false;
    oldScenePreserved = false;
    oldSceneCleared = false;
    rolledBackEntities = 0u;
}

// --- PrefabLibrary ---

Result<void> PrefabLibrary::Register(PrefabAsset asset) noexcept {
    Result<void> valid = ValidateSingleAssetLocal(asset, nullptr);
    if (!valid) {
        return valid;
    }
    if (Find(asset.prefabId) != nullptr) {
        return Fail(ErrorCode::AlreadyExists, "prefab id");
    }
    if (!GrowArray(m_assets, m_assets.Size() + 1u)) {
        return Fail(ErrorCode::OutOfMemory, "prefab library");
    }
    (void)m_assets.TryPushBack(std::move(asset));
    return {};
}

Result<void> PrefabLibrary::Replace(PrefabAsset asset) noexcept {
    Result<void> valid = ValidateSingleAssetLocal(asset, nullptr);
    if (!valid) {
        return valid;
    }
    for (size_t i = 0; i < m_assets.Size(); ++i) {
        if (m_assets.Data()[i].prefabId == asset.prefabId) {
            m_assets.Data()[i] = std::move(asset);
            return {};
        }
    }
    if (!GrowArray(m_assets, m_assets.Size() + 1u)) {
        return Fail(ErrorCode::OutOfMemory, "prefab library");
    }
    (void)m_assets.TryPushBack(std::move(asset));
    return {};
}

bool PrefabLibrary::Unregister(uint64_t prefabId) noexcept {
    for (size_t i = 0; i < m_assets.Size(); ++i) {
        if (m_assets.Data()[i].prefabId == prefabId) {
            SwapRemoveResult info;
            return m_assets.TrySwapRemove(i, info);
        }
    }
    return false;
}

const PrefabAsset* PrefabLibrary::Find(uint64_t prefabId) const noexcept {
    if (prefabId == 0u) {
        return nullptr;
    }
    for (size_t i = 0; i < m_assets.Size(); ++i) {
        if (m_assets.Data()[i].prefabId == prefabId) {
            return &m_assets.Data()[i];
        }
    }
    return nullptr;
}

// --- InstantiatedNode / PrefabInstance / SceneAsset / SceneInstance ---

const PrefabField* InstantiatedNode::FindField(uint64_t stableFieldId) const noexcept {
    for (size_t i = 0; i < fields.Size(); ++i) {
        if (fields.Data()[i].stableFieldId == stableFieldId) {
            return &fields.Data()[i];
        }
    }
    return nullptr;
}

EntityHandle PrefabInstance::RootHandle() const noexcept {
    for (size_t i = 0; i < m_nodes.Size(); ++i) {
        if (m_nodes.Data()[i].enabled && m_nodes.Data()[i].handle.IsValid()) {
            return m_nodes.Data()[i].handle;
        }
    }
    return {};
}

EntityUUID PrefabInstance::RootUuid() const noexcept {
    for (size_t i = 0; i < m_nodes.Size(); ++i) {
        if (m_nodes.Data()[i].enabled && m_nodes.Data()[i].uuid.Valid()) {
            return m_nodes.Data()[i].uuid;
        }
    }
    return {};
}

const InstantiatedNode* PrefabInstance::FindByPath(StringView path) const noexcept {
    for (size_t i = 0; i < m_nodes.Size(); ++i) {
        if (m_nodes.Data()[i].path.View() == path) {
            return &m_nodes.Data()[i];
        }
    }
    return nullptr;
}

const InstantiatedNode* PrefabInstance::FindByHandle(EntityHandle handle) const noexcept {
    if (!handle.IsValid()) {
        return nullptr;
    }
    for (size_t i = 0; i < m_nodes.Size(); ++i) {
        if (m_nodes.Data()[i].handle == handle) {
            return &m_nodes.Data()[i];
        }
    }
    return nullptr;
}

const InstantiatedNode* PrefabInstance::FindByUuid(EntityUUID uuid) const noexcept {
    if (!uuid.Valid()) {
        return nullptr;
    }
    for (size_t i = 0; i < m_nodes.Size(); ++i) {
        if (m_nodes.Data()[i].uuid == uuid) {
            return &m_nodes.Data()[i];
        }
    }
    return nullptr;
}

Result<void> ScenePrefabEntry::AddOverride(PrefabOverride item) noexcept {
    if (!GrowArray(overrides, overrides.Size() + 1u)) {
        return Fail(ErrorCode::OutOfMemory, "scene entry overrides");
    }
    (void)overrides.TryPushBack(std::move(item));
    return {};
}

Result<void> SceneAsset::AddEntry(ScenePrefabEntry entry) noexcept {
    if (!GrowArray(entries, entries.Size() + 1u)) {
        return Fail(ErrorCode::OutOfMemory, "scene entries");
    }
    (void)entries.TryPushBack(std::move(entry));
    return {};
}

const PrefabInstance* SceneInstance::FindInstance(uint64_t instanceId) const noexcept {
    for (size_t i = 0; i < m_instances.Size(); ++i) {
        if (m_instances.Data()[i].InstanceId() == instanceId) {
            return &m_instances.Data()[i];
        }
    }
    return nullptr;
}

// --- Public Runtime Operations ---

Result<void> ValidatePrefab(const PrefabLibrary& library, uint64_t prefabId, Span<const PrefabOverride> overrides,
                            PrefabReport* outReport) noexcept {
    if (outReport) {
        outReport->Clear();
    }
    const AllocatorContext alloc = library.Allocator();
    Array<StagedNode> staged(alloc);
    Result<void> expanded = ExpandPrefabIterative(library, prefabId, staged, outReport, alloc);
    if (!expanded) {
        return expanded;
    }
    if (!overrides.IsEmpty()) {
        Result<void> applied =
            ApplyOverridesToRange(staged, 0u, staged.Size(), {}, overrides, prefabId, outReport, alloc);
        if (!applied) {
            return applied;
        }
    }
    return {};
}

Result<PrefabInstance> InstantiatePrefab(SceneWorld& world, const PrefabLibrary& library, uint64_t prefabId,
                                         const PrefabInstantiateOptions& options, PrefabReport* outReport) noexcept {
    if (outReport) {
        outReport->Clear();
    }
    const AllocatorContext alloc = world.Allocator();
    if (!world.CanReplace() || !world.Pending().IsEmpty() || !world.Entities().Capacity()) {
        RecordConflict(outReport, PrefabConflictReason::WorldStateInvalid, ErrorCode::InvalidState, UINT32_MAX,
                       prefabId, 0u, 0u, PrefabValueType::None, PrefabValueType::None, {},
                       "world not at structural boundary");
        return Fail(ErrorCode::InvalidState, "world not at structural boundary");
    }
    if (options.instanceId == 0u) {
        RecordConflict(outReport, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, UINT32_MAX, prefabId,
                       0u, 0u, PrefabValueType::None, PrefabValueType::None, {}, "instanceId must be non-zero");
        return Fail(ErrorCode::InvalidArgument, "instanceId");
    }
    if (options.parentHandle.IsValid() && !world.Entities().IsAlive(options.parentHandle)) {
        RecordConflict(outReport, PrefabConflictReason::InvalidValue, ErrorCode::InvalidHandle, UINT32_MAX, prefabId,
                       0u, 0u, PrefabValueType::None, PrefabValueType::None, {}, "invalid parentHandle");
        return Fail(ErrorCode::InvalidHandle, "parentHandle");
    }

    // 1. Expand, validate, and apply overrides fully in staging BEFORE touching SceneWorld.
    Array<StagedNode> staged(alloc);
    Result<void> expanded = ExpandPrefabIterative(library, prefabId, staged, outReport, alloc);
    if (!expanded) {
        return expanded.GetError();
    }
    if (!options.overrides.IsEmpty()) {
        Result<void> applied =
            ApplyOverridesToRange(staged, 0u, staged.Size(), {}, options.overrides, prefabId, outReport, alloc);
        if (!applied) {
            return applied.GetError();
        }
    }
    Result<uint32_t> finalized =
        FinalizeStagedNodes(staged, prefabId, options.instanceId, options.uuidSalt, options.rootTransform, outReport);
    if (!finalized) {
        return finalized.GetError();
    }
    const uint32_t enabledCount = finalized.Value();

    // 2. Pre-check world capacity (accounting for retired slots and attributes pool) and UUID uniqueness before mutating SceneWorld.
    const uint32_t availableEntities = world.Entities().AvailableCount();
    const uint32_t availableAttributes = PrefabWorldTransaction::AttributesAvailable(world);
    const uint32_t availableSlots = availableEntities < availableAttributes ? availableEntities : availableAttributes;
    if (enabledCount > availableSlots) {
        RecordConflict(outReport, PrefabConflictReason::CapacityExceeded, ErrorCode::OutOfCapacity, UINT32_MAX,
                       prefabId, 0u, 0u, PrefabValueType::None, PrefabValueType::None, {}, "world entity capacity");
        return Fail(ErrorCode::OutOfCapacity, "world capacity");
    }
    for (size_t i = 0; i < staged.Size(); ++i) {
        const StagedNode& node = staged.Data()[i];
        if (!node.effectiveEnabled) {
            continue;
        }
        if (world.Resolve(node.assignedUuid).IsValid()) {
            RecordConflict(outReport, PrefabConflictReason::DuplicateUuid, ErrorCode::DuplicateKey, UINT32_MAX,
                           node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None, PrefabValueType::None,
                           node.path.View(), "instance uuid already exists in world");
            return Fail(ErrorCode::DuplicateKey, "duplicate instance uuid");
        }
    }

    // 3. Pre-reserve output and rollback tracking before spawning so post-spawn publication cannot OOM.
    PrefabInstance result(alloc);
    Array<EntityHandle> spawnedLog(alloc);
    if ((!staged.IsEmpty() && !result.m_nodes.Reserve(staged.Size())) ||
        (enabledCount > 0u && !spawnedLog.Reserve(enabledCount))) {
        RecordConflict(outReport, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, prefabId, 0u,
                       0u, PrefabValueType::None, PrefabValueType::None, {}, "prefab instance output reserve");
        return Fail(ErrorCode::OutOfMemory, "prefab instance");
    }

    // 4. Commit to SceneWorld with exact atomic rollback (no mutated generations or leaked slots).
    const SpawnRollbackMark rollbackMark = PrefabWorldTransaction::Begin(world);
    Result<void> committed = CommitStagedBatchToWorld(world, staged, options.parentHandle, spawnedLog, outReport);
    if (!committed) {
        const uint32_t rolled = static_cast<uint32_t>(spawnedLog.Size());
        PrefabWorldTransaction::Revert(world, spawnedLog.AsSpan(), rollbackMark);
        if (outReport) {
            outReport->rolledBack = true;
            outReport->rolledBackEntities = rolled;
        }
        return committed.GetError();
    }
    Result<unsigned> refreshed = world.Refresh();
    if (!refreshed) {
        const uint32_t rolled = static_cast<uint32_t>(spawnedLog.Size());
        RecordConflict(outReport, PrefabConflictReason::TransformOverflow, refreshed.Code(), UINT32_MAX, prefabId, 0u,
                       0u, PrefabValueType::None, PrefabValueType::None, {}, refreshed.GetError().message);
        PrefabWorldTransaction::Revert(world, spawnedLog.AsSpan(), rollbackMark);
        if (outReport) {
            outReport->rolledBack = true;
            outReport->rolledBackEntities = rolled;
        }
        return refreshed.GetError();
    }

    const EntityUUID externalParentUuid = options.parentHandle.IsValid() ? world.Id(options.parentHandle) : EntityUUID{};
    PrefabInstanceBuilder::PopulateNoAlloc(result, world, prefabId, options.instanceId, world.Key(), enabledCount,
                                           options.parentHandle, externalParentUuid, staged);
    return result;
}

Result<Array<PrefabInstance>> SpawnPrefabBatch(SceneWorld& world, const PrefabLibrary& library,
                                               Span<const PrefabBatchSpawnItem> items,
                                               PrefabReport* outReport) noexcept {
    if (outReport) {
        outReport->Clear();
    }
    const AllocatorContext alloc = world.Allocator();
    if (!world.CanReplace() || !world.Pending().IsEmpty() || !world.Entities().Capacity()) {
        RecordConflict(outReport, PrefabConflictReason::WorldStateInvalid, ErrorCode::InvalidState, UINT32_MAX, 0u, 0u,
                       0u, PrefabValueType::None, PrefabValueType::None, {}, "world not at structural boundary");
        return Fail(ErrorCode::InvalidState, "world not at structural boundary");
    }
    if (items.IsEmpty()) {
        return Array<PrefabInstance>(alloc);
    }

    struct StagedBatchEntry {
        uint64_t prefabId = 0u;
        uint64_t instanceId = 0u;
        EntityHandle parentHandle{};
        uint32_t enabledCount = 0u;
        Array<StagedNode> nodes;
        explicit StagedBatchEntry(AllocatorContext a) noexcept : nodes(a) {}
        StagedBatchEntry(StagedBatchEntry&&) noexcept = default;
        StagedBatchEntry& operator=(StagedBatchEntry&&) noexcept = default;
        StagedBatchEntry(const StagedBatchEntry&) = delete;
        StagedBatchEntry& operator=(const StagedBatchEntry&) = delete;
    };

    const size_t itemCount = items.Size();
    Array<StagedBatchEntry> stagedItems(alloc);
    if (!stagedItems.Reserve(itemCount)) {
        RecordConflict(outReport, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, 0u, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, {}, "prefab batch staging");
        return Fail(ErrorCode::OutOfMemory, "prefab batch staging");
    }

    const uint32_t availableEntities = world.Entities().AvailableCount();
    const uint32_t availableAttributes = PrefabWorldTransaction::AttributesAvailable(world);
    const uint32_t availableSlots = availableEntities < availableAttributes ? availableEntities : availableAttributes;
    uint32_t totalEnabled = 0u;

    // 1. Validate, expand, apply overrides, and pre-check capacity for EVERY batch item before touching SceneWorld.
    for (size_t idx = 0u; idx < itemCount; ++idx) {
        const PrefabBatchSpawnItem& item = items[idx];
        const uint32_t itemPos = static_cast<uint32_t>(idx);
        if (item.prefabId == 0u) {
            RecordConflict(outReport, PrefabConflictReason::InvalidAsset, ErrorCode::InvalidArgument, itemPos, 0u, 0u,
                           0u, PrefabValueType::None, PrefabValueType::None, {}, "batch prefabId must be non-zero");
            return Fail(ErrorCode::InvalidArgument, "batch prefabId", itemPos);
        }
        if (item.instanceId == 0u) {
            RecordConflict(outReport, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument, itemPos,
                           item.prefabId, 0u, 0u, PrefabValueType::None, PrefabValueType::None, {},
                           "batch instanceId must be non-zero");
            return Fail(ErrorCode::InvalidArgument, "batch instanceId", itemPos);
        }
        if (item.parentHandle.IsValid() && !world.Entities().IsAlive(item.parentHandle)) {
            RecordConflict(outReport, PrefabConflictReason::InvalidValue, ErrorCode::InvalidHandle, itemPos,
                           item.prefabId, 0u, 0u, PrefabValueType::None, PrefabValueType::None, {},
                           "invalid batch parentHandle");
            return Fail(ErrorCode::InvalidHandle, "batch parentHandle", itemPos);
        }

        StagedBatchEntry entry(alloc);
        entry.prefabId = item.prefabId;
        entry.instanceId = item.instanceId;
        entry.parentHandle = item.parentHandle;

        Result<void> expanded = ExpandPrefabIterative(library, item.prefabId, entry.nodes, outReport, alloc);
        if (!expanded) {
            return expanded.GetError();
        }
        if (!item.overrides.IsEmpty()) {
            Result<void> applied = ApplyOverridesToRange(entry.nodes, 0u, entry.nodes.Size(), {}, item.overrides,
                                                         item.prefabId, outReport, alloc);
            if (!applied) {
                return applied.GetError();
            }
        }
        Result<uint32_t> finalized = FinalizeStagedNodes(entry.nodes, item.prefabId, item.instanceId, item.uuidSalt,
                                                         item.rootTransform, outReport);
        if (!finalized) {
            return finalized.GetError();
        }
        entry.enabledCount = finalized.Value();
        if (entry.enabledCount > availableSlots || totalEnabled > availableSlots - entry.enabledCount) {
            RecordConflict(outReport, PrefabConflictReason::CapacityExceeded, ErrorCode::OutOfCapacity, itemPos,
                           item.prefabId, 0u, 0u, PrefabValueType::None, PrefabValueType::None, {},
                           "world entity capacity exceeded by prefab batch");
            return Fail(ErrorCode::OutOfCapacity, "prefab batch capacity", itemPos);
        }
        totalEnabled += entry.enabledCount;
        (void)stagedItems.TryPushBack(std::move(entry));
    }

    // 2. Verify UUID uniqueness against both live SceneWorld entities and across all staged batch items.
    if (totalEnabled > 0u) {
        uint32_t bucketCount = 8u;
        const uint32_t targetBuckets = totalEnabled * 2u;
        while (bucketCount < targetBuckets) {
            bucketCount <<= 1u;
        }
        constexpr uint32_t kEmptyBucket = UINT32_MAX;
        Array<uint32_t> seenBuckets(alloc);
        Array<EntityUUID> seenUuids(alloc);
        if (!PrepareColumn(seenBuckets, bucketCount, kEmptyBucket) || !seenUuids.Reserve(totalEnabled)) {
            RecordConflict(outReport, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, 0u, 0u, 0u,
                           PrefabValueType::None, PrefabValueType::None, {}, "prefab batch uuid index");
            return Fail(ErrorCode::OutOfMemory, "prefab batch uuid index");
        }
        const uint32_t mask = bucketCount - 1u;
        for (size_t idx = 0u; idx < itemCount; ++idx) {
            const StagedBatchEntry& entry = stagedItems.Data()[idx];
            const uint32_t itemPos = static_cast<uint32_t>(idx);
            for (size_t n = 0u; n < entry.nodes.Size(); ++n) {
                const StagedNode& node = entry.nodes.Data()[n];
                if (!node.effectiveEnabled) {
                    continue;
                }
                if (world.Resolve(node.assignedUuid).IsValid()) {
                    RecordConflict(outReport, PrefabConflictReason::DuplicateUuid, ErrorCode::DuplicateKey, itemPos,
                                   node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None,
                                   PrefabValueType::None, node.path.View(), "instance uuid already exists in world");
                    return Fail(ErrorCode::DuplicateKey, "duplicate instance uuid", itemPos);
                }
                uint32_t bucket = static_cast<uint32_t>(HashKey(node.assignedUuid)) & mask;
                while (seenBuckets.Data()[bucket] != kEmptyBucket) {
                    const uint32_t existing = seenBuckets.Data()[bucket];
                    if (seenUuids.Data()[existing] == node.assignedUuid) {
                        RecordConflict(outReport, PrefabConflictReason::DuplicateUuid, ErrorCode::DuplicateKey, itemPos,
                                       node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None,
                                       PrefabValueType::None, node.path.View(), "duplicate instance uuid within batch");
                        return Fail(ErrorCode::DuplicateKey, "duplicate batch uuid", itemPos);
                    }
                    bucket = (bucket + 1u) & mask;
                }
                const uint32_t seenIdx = static_cast<uint32_t>(seenUuids.Size());
                (void)seenUuids.TryPushBack(node.assignedUuid);
                seenBuckets.Data()[bucket] = seenIdx;
            }
        }
    }

    // 3. Pre-reserve ALL output PrefabInstances and rollback tracking BEFORE mutating SceneWorld.
    Array<PrefabInstance> results(alloc);
    Array<EntityHandle> spawnedLog(alloc);
    if (!results.Reserve(itemCount) || (totalEnabled > 0u && !spawnedLog.Reserve(totalEnabled))) {
        RecordConflict(outReport, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, 0u, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, {}, "prefab batch output reserve");
        return Fail(ErrorCode::OutOfMemory, "prefab batch output");
    }
    for (size_t idx = 0u; idx < itemCount; ++idx) {
        PrefabInstance inst(alloc);
        if (!stagedItems.Data()[idx].nodes.IsEmpty() && !inst.m_nodes.Reserve(stagedItems.Data()[idx].nodes.Size())) {
            RecordConflict(outReport, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory,
                           static_cast<uint32_t>(idx), stagedItems.Data()[idx].prefabId, 0u, 0u, PrefabValueType::None,
                           PrefabValueType::None, {}, "prefab batch instance reserve");
            return Fail(ErrorCode::OutOfMemory, "prefab batch instance");
        }
        (void)results.TryPushBack(std::move(inst));
    }

    // 4. Transactional commit: any spawn/hierarchy/Refresh() error rolls back to exact prior world state.
    const SpawnRollbackMark rollbackMark = PrefabWorldTransaction::Begin(world);
    for (size_t idx = 0u; idx < itemCount; ++idx) {
        StagedBatchEntry& entry = stagedItems.Data()[idx];
        Result<void> committed =
            CommitStagedBatchToWorld(world, entry.nodes, entry.parentHandle, spawnedLog, outReport);
        if (!committed) {
            const uint32_t rolled = static_cast<uint32_t>(spawnedLog.Size());
            PrefabWorldTransaction::Revert(world, spawnedLog.AsSpan(), rollbackMark);
            if (outReport) {
                outReport->rolledBack = true;
                outReport->rolledBackEntities = rolled;
            }
            return committed.GetError();
        }
    }
    Result<unsigned> refreshed = world.Refresh();
    if (!refreshed) {
        const uint32_t rolled = static_cast<uint32_t>(spawnedLog.Size());
        RecordConflict(outReport, PrefabConflictReason::TransformOverflow, refreshed.Code(), UINT32_MAX, 0u, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, {}, refreshed.GetError().message);
        PrefabWorldTransaction::Revert(world, spawnedLog.AsSpan(), rollbackMark);
        if (outReport) {
            outReport->rolledBack = true;
            outReport->rolledBackEntities = rolled;
        }
        return refreshed.GetError();
    }

    for (size_t idx = 0u; idx < itemCount; ++idx) {
        StagedBatchEntry& entry = stagedItems.Data()[idx];
        const EntityUUID externalParentUuid = entry.parentHandle.IsValid() ? world.Id(entry.parentHandle) : EntityUUID{};
        PrefabInstanceBuilder::PopulateNoAlloc(results.Data()[idx], world, entry.prefabId, entry.instanceId,
                                               world.Key(), entry.enabledCount, entry.parentHandle, externalParentUuid,
                                               entry.nodes);
    }
    return results;
}

Result<void> UnloadSceneWorld(SceneWorld& world) noexcept {
    if (!world.CanReplace() || !world.Pending().IsEmpty() || !world.Entities().Capacity()) {
        return Fail(ErrorCode::InvalidState, "scene unload barrier");
    }
    const WorldKey key = world.Key();
    while (world.Entities().AliveCount() > 0u || !world.Pending().IsEmpty()) {
        if (!world.Pending().IsEmpty()) {
            Result<void> committed = world.Commit();
            if (!committed) {
                return committed;
            }
            continue;
        }
        uint32_t queued = 0u;
        const uint32_t high = world.Entities().HighWaterMark();
        // Destroy roots first so cascade removes entire subtrees with minimal queue slots.
        for (uint32_t i = 0u; i < high; ++i) {
            const EntityHandle h = world.Entities().At(i);
            if (!h.IsValid() || world.Entities().Pending(h)) {
                continue;
            }
            const HierarchyComponent* node = world.Tree().Get(h);
            if (node && node->parent.IsValid()) {
                continue;
            }
            Result<void> res = world.Destroy({key, h});
            if (!res) {
                if (res.Code() == ErrorCode::OutOfCapacity && queued > 0u) {
                    break;
                }
                return res;
            }
            ++queued;
        }
        if (queued == 0u) {
            for (uint32_t i = 0u; i < high; ++i) {
                const EntityHandle h = world.Entities().At(i);
                if (!h.IsValid() || world.Entities().Pending(h)) {
                    continue;
                }
                Result<void> res = world.Destroy({key, h});
                if (!res) {
                    if (res.Code() == ErrorCode::OutOfCapacity && queued > 0u) {
                        break;
                    }
                    return res;
                }
                ++queued;
            }
        }
        if (queued == 0u) {
            return Fail(ErrorCode::InvalidState, "scene unload stalled");
        }
        Result<void> committed = world.Commit();
        if (!committed) {
            return committed;
        }
    }
    Result<unsigned> refreshed = world.Refresh();
    if (!refreshed) {
        return refreshed.GetError();
    }
    return {};
}

Result<SceneInstance> SwitchScene(SceneWorld& world, const PrefabLibrary& library, const SceneAsset& nextScene,
                                  PrefabReport* outReport) noexcept {
    if (outReport) {
        outReport->Clear();
    }
    const AllocatorContext alloc = world.Allocator();
    if (!world.CanReplace() || !world.Pending().IsEmpty() || !world.Entities().Capacity()) {
        RecordConflict(outReport, PrefabConflictReason::WorldStateInvalid, ErrorCode::InvalidState, UINT32_MAX, 0u, 0u,
                       0u, PrefabValueType::None, PrefabValueType::None, {}, "world not at structural boundary");
        if (outReport) {
            outReport->oldScenePreserved = true;
        }
        return Fail(ErrorCode::InvalidState, "scene switch barrier");
    }
    if (nextScene.sceneId == 0u) {
        RecordConflict(outReport, PrefabConflictReason::InvalidAsset, ErrorCode::InvalidArgument, UINT32_MAX, 0u, 0u,
                       0u, PrefabValueType::None, PrefabValueType::None, nextScene.name.View(),
                       "sceneId must be non-zero");
        if (outReport) {
            outReport->oldScenePreserved = true;
        }
        return Fail(ErrorCode::InvalidArgument, "sceneId");
    }

    // 1. Validate & stage ALL entries in nextScene BEFORE unloading the current scene.
    struct StagedEntry {
        uint64_t prefabId = 0;
        uint64_t instanceId = 0;
        uint32_t enabledCount = 0;
        Array<StagedNode> nodes;
        explicit StagedEntry(AllocatorContext a) noexcept : nodes(a) {}
        StagedEntry(StagedEntry&&) noexcept = default;
        StagedEntry& operator=(StagedEntry&&) noexcept = default;
        StagedEntry(const StagedEntry&) = delete;
        StagedEntry& operator=(const StagedEntry&) = delete;
    };

    const size_t entryCount = nextScene.entries.Size();
    Array<StagedEntry> stagedEntries(alloc);
    if (entryCount > 0u && !stagedEntries.Reserve(entryCount)) {
        RecordConflict(outReport, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, 0u, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, nextScene.name.View(), "scene switch stage");
        if (outReport) {
            outReport->oldScenePreserved = true;
        }
        return Fail(ErrorCode::OutOfMemory, "scene switch stage");
    }

    // Account for live entities at kMaxGeneration that will permanently retire upon UnloadSceneWorld.
    uint32_t willRetireOnUnload = 0u;
    const uint32_t preHigh = world.Entities().HighWaterMark();
    for (uint32_t i = 0u; i < preHigh; ++i) {
        const EntityHandle h = world.Entities().At(i);
        if (h.IsValid() && world.Entities().WillRetireOnDestroy(h)) {
            ++willRetireOnUnload;
        }
    }
    const uint32_t postUnloadEntitiesCap =
        world.Entities().Capacity() - world.Entities().RetiredCount() - willRetireOnUnload;
    const uint32_t postUnloadAttributesCap =
        PrefabWorldTransaction::AttributesAvailable(world) + world.Entities().AliveCount();
    const uint32_t postUnloadCap =
        postUnloadEntitiesCap < postUnloadAttributesCap ? postUnloadEntitiesCap : postUnloadAttributesCap;

    uint32_t totalEnabled = 0u;
    for (size_t e = 0; e < entryCount; ++e) {
        const ScenePrefabEntry& entry = nextScene.entries.Data()[e];
        if (entry.instanceId == 0u) {
            RecordConflict(outReport, PrefabConflictReason::InvalidValue, ErrorCode::InvalidArgument,
                           static_cast<uint32_t>(e), entry.prefabId, 0u, 0u, PrefabValueType::None,
                           PrefabValueType::None, {}, "scene entry instanceId must be non-zero");
            if (outReport) {
                outReport->oldScenePreserved = true;
            }
            return Fail(ErrorCode::InvalidArgument, "scene entry instanceId", static_cast<uint32_t>(e));
        }
        for (size_t prev = 0; prev < e; ++prev) {
            if (nextScene.entries.Data()[prev].instanceId == entry.instanceId) {
                RecordConflict(outReport, PrefabConflictReason::InvalidAsset, ErrorCode::DuplicateKey,
                               static_cast<uint32_t>(e), entry.prefabId, 0u, 0u, PrefabValueType::None,
                               PrefabValueType::None, {}, "duplicate scene entry instanceId");
                if (outReport) {
                    outReport->oldScenePreserved = true;
                }
                return Fail(ErrorCode::DuplicateKey, "duplicate scene instanceId", static_cast<uint32_t>(e));
            }
        }
        StagedEntry staged(alloc);
        staged.prefabId = entry.prefabId;
        staged.instanceId = entry.instanceId;
        Result<void> expanded = ExpandPrefabIterative(library, entry.prefabId, staged.nodes, outReport, alloc);
        if (!expanded) {
            if (outReport) {
                outReport->oldScenePreserved = true;
            }
            return expanded.GetError();
        }
        if (!entry.overrides.IsEmpty()) {
            Result<void> applied = ApplyOverridesToRange(staged.nodes, 0u, staged.nodes.Size(), {},
                                                         entry.overrides.AsSpan(), entry.prefabId, outReport, alloc);
            if (!applied) {
                if (outReport) {
                    outReport->oldScenePreserved = true;
                }
                return applied.GetError();
            }
        }
        const uint64_t effectiveSalt = entry.uuidSalt ^ Mix64(nextScene.sceneId + UINT64_C(0x517CC1B727220A95));
        Result<uint32_t> finalized = FinalizeStagedNodes(staged.nodes, entry.prefabId, entry.instanceId, effectiveSalt,
                                                         entry.rootTransform, outReport);
        if (!finalized) {
            if (outReport) {
                outReport->oldScenePreserved = true;
            }
            return finalized.GetError();
        }
        staged.enabledCount = finalized.Value();
        if (staged.enabledCount > postUnloadCap || totalEnabled > postUnloadCap - staged.enabledCount) {
            RecordConflict(outReport, PrefabConflictReason::CapacityExceeded, ErrorCode::OutOfCapacity,
                           static_cast<uint32_t>(e), entry.prefabId, 0u, 0u, PrefabValueType::None,
                           PrefabValueType::None, {}, "next scene exceeds world capacity");
            if (outReport) {
                outReport->oldScenePreserved = true;
            }
            return Fail(ErrorCode::OutOfCapacity, "next scene capacity", static_cast<uint32_t>(e));
        }
        totalEnabled += staged.enabledCount;
        (void)stagedEntries.TryPushBack(std::move(staged));
    }

    // 1b. Verify derived UUID uniqueness across all staged entries BEFORE unloading the old scene.
    if (totalEnabled > 0u) {
        uint32_t bucketCount = 8u;
        const uint32_t targetBuckets = totalEnabled * 2u;
        while (bucketCount < targetBuckets) {
            bucketCount <<= 1u;
        }
        constexpr uint32_t kEmptyBucket = UINT32_MAX;
        Array<uint32_t> seenBuckets(alloc);
        Array<EntityUUID> seenUuids(alloc);
        if (!PrepareColumn(seenBuckets, bucketCount, kEmptyBucket) || !seenUuids.Reserve(totalEnabled)) {
            RecordConflict(outReport, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, 0u, 0u, 0u,
                           PrefabValueType::None, PrefabValueType::None, nextScene.name.View(),
                           "scene switch uuid index");
            if (outReport) {
                outReport->oldScenePreserved = true;
            }
            return Fail(ErrorCode::OutOfMemory, "scene switch uuid index");
        }
        const uint32_t mask = bucketCount - 1u;
        for (size_t e = 0u; e < entryCount; ++e) {
            const StagedEntry& staged = stagedEntries.Data()[e];
            const uint32_t entryPos = static_cast<uint32_t>(e);
            for (size_t n = 0u; n < staged.nodes.Size(); ++n) {
                const StagedNode& node = staged.nodes.Data()[n];
                if (!node.effectiveEnabled) {
                    continue;
                }
                uint32_t bucket = static_cast<uint32_t>(HashKey(node.assignedUuid)) & mask;
                while (seenBuckets.Data()[bucket] != kEmptyBucket) {
                    const uint32_t existing = seenBuckets.Data()[bucket];
                    if (seenUuids.Data()[existing] == node.assignedUuid) {
                        RecordConflict(outReport, PrefabConflictReason::DuplicateUuid, ErrorCode::DuplicateKey,
                                       entryPos, node.sourcePrefabId, node.localNodeId, 0u, PrefabValueType::None,
                                       PrefabValueType::None, node.path.View(),
                                       "duplicate derived uuid within next scene");
                        if (outReport) {
                            outReport->oldScenePreserved = true;
                        }
                        return Fail(ErrorCode::DuplicateKey, "duplicate scene uuid", entryPos);
                    }
                    bucket = (bucket + 1u) & mask;
                }
                const uint32_t seenIdx = static_cast<uint32_t>(seenUuids.Size());
                (void)seenUuids.TryPushBack(node.assignedUuid);
                seenBuckets.Data()[bucket] = seenIdx;
            }
        }
    }

    // 2. Pre-reserve output SceneInstance and rollback log before unloading Scene A.
    SceneInstance result(alloc);
    result.m_sceneId = nextScene.sceneId;
    result.m_worldKey = world.Key();
    result.m_totalSpawned = totalEnabled;
    Array<EntityHandle> allSpawned(alloc);
    if ((entryCount > 0u && !result.m_instances.Reserve(entryCount)) ||
        (totalEnabled > 0u && !allSpawned.Reserve(totalEnabled))) {
        RecordConflict(outReport, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, UINT32_MAX, 0u, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, nextScene.name.View(), "scene instance reserve");
        if (outReport) {
            outReport->oldScenePreserved = true;
        }
        return Fail(ErrorCode::OutOfMemory, "scene instance reserve");
    }
    for (size_t e = 0; e < entryCount; ++e) {
        PrefabInstance inst(alloc);
        if (!stagedEntries.Data()[e].nodes.IsEmpty() && !inst.m_nodes.Reserve(stagedEntries.Data()[e].nodes.Size())) {
            RecordConflict(outReport, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory,
                           static_cast<uint32_t>(e), stagedEntries.Data()[e].prefabId, 0u, 0u, PrefabValueType::None,
                           PrefabValueType::None, nextScene.name.View(), "scene prefab reserve");
            if (outReport) {
                outReport->oldScenePreserved = true;
            }
            return Fail(ErrorCode::OutOfMemory, "scene prefab reserve");
        }
        (void)result.m_instances.TryPushBack(std::move(inst));
    }

    // 3. Cleanly unload all entities of the old scene (bumping every slot's generation).
    Result<void> unloaded = UnloadSceneWorld(world);
    if (!unloaded) {
        RecordConflict(outReport, PrefabConflictReason::WorldStateInvalid, unloaded.Code(), UINT32_MAX, 0u, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, nextScene.name.View(), unloaded.GetError().message);
        if (outReport) {
            outReport->oldScenePreserved = (world.Entities().AliveCount() > 0u);
        }
        return unloaded.GetError();
    }
    if (outReport) {
        outReport->oldScenePreserved = false;
        outReport->oldSceneCleared = true;
    }

    // 4. Commit all staged entries of nextScene into world; roll back cleanly on any failure.
    const SpawnRollbackMark switchRollbackMark = PrefabWorldTransaction::Begin(world);
    for (size_t e = 0; e < entryCount; ++e) {
        Result<void> committed =
            CommitStagedBatchToWorld(world, stagedEntries.Data()[e].nodes, {}, allSpawned, outReport);
        if (!committed) {
            const uint32_t rolled = static_cast<uint32_t>(allSpawned.Size());
            PrefabWorldTransaction::Revert(world, allSpawned.AsSpan(), switchRollbackMark);
            if (outReport) {
                outReport->rolledBack = true;
                outReport->rolledBackEntities = rolled;
            }
            return committed.GetError();
        }
    }
    Result<unsigned> refreshed = world.Refresh();
    if (!refreshed) {
        const uint32_t rolled = static_cast<uint32_t>(allSpawned.Size());
        RecordConflict(outReport, PrefabConflictReason::TransformOverflow, refreshed.Code(), UINT32_MAX, 0u, 0u, 0u,
                       PrefabValueType::None, PrefabValueType::None, nextScene.name.View(),
                       refreshed.GetError().message);
        PrefabWorldTransaction::Revert(world, allSpawned.AsSpan(), switchRollbackMark);
        if (outReport) {
            outReport->rolledBack = true;
            outReport->rolledBackEntities = rolled;
        }
        return refreshed.GetError();
    }

    for (size_t e = 0; e < entryCount; ++e) {
        StagedEntry& se = stagedEntries.Data()[e];
        PrefabInstanceBuilder::PopulateNoAlloc(result.m_instances.Data()[e], world, se.prefabId, se.instanceId,
                                               world.Key(), se.enabledCount, {}, {}, se.nodes);
    }
    return result;
}

} // namespace nova::scene
