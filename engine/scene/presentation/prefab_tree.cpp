#include "prefab_tree.hpp"
#include <math.h>
#include <string.h>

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

void WriteLe16(uint8_t* dst, uint16_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
}

void WriteLe32(uint8_t* dst, uint32_t v) noexcept {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

void WriteLe64(uint8_t* dst, uint64_t v) noexcept {
    for (uint32_t i = 0; i < 8u; ++i) {
        dst[i] = static_cast<uint8_t>((v >> (i * 8u)) & 0xFFu);
    }
}

void WriteLeF32(uint8_t* dst, float v) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    WriteLe32(dst, bits);
}

void WriteLeF64(uint8_t* dst, double v) noexcept {
    uint64_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    WriteLe64(dst, bits);
}

[[nodiscard]] uint16_t ReadLe16(const uint8_t* src) noexcept {
    return static_cast<uint16_t>(static_cast<uint16_t>(src[0]) | (static_cast<uint16_t>(src[1]) << 8u));
}

[[nodiscard]] uint32_t ReadLe32(const uint8_t* src) noexcept {
    return static_cast<uint32_t>(src[0]) | (static_cast<uint32_t>(src[1]) << 8u) |
           (static_cast<uint32_t>(src[2]) << 16u) | (static_cast<uint32_t>(src[3]) << 24u);
}

[[nodiscard]] uint64_t ReadLe64(const uint8_t* src) noexcept {
    uint64_t out = 0u;
    for (uint32_t i = 0; i < 8u; ++i) {
        out |= static_cast<uint64_t>(src[i]) << (i * 8u);
    }
    return out;
}

[[nodiscard]] float ReadLeF32(const uint8_t* src) noexcept {
    const uint32_t bits = ReadLe32(src);
    float v = 0.0f;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

[[nodiscard]] double ReadLeF64(const uint8_t* src) noexcept {
    const uint64_t bits = ReadLe64(src);
    double v = 0.0;
    memcpy(&v, &bits, sizeof(v));
    return v;
}

Error FailDiag(PrefabTreeDiagnostic* diag, ErrorCode code, AssetGUID assetGuid, StringView section, uint32_t entryIdx,
               uint64_t fieldOrKey, StringView detail) noexcept {
    if (diag) {
        *diag = {code, assetGuid, section, entryIdx, fieldOrKey, detail};
    }
    return Fail(code, detail, entryIdx == UINT32_MAX ? 0u : entryIdx);
}

[[nodiscard]] bool ChainsEqual(Span<const EntityUUID> a, Span<const EntityUUID> b) noexcept {
    if (a.Size() != b.Size()) {
        return false;
    }
    for (size_t i = 0; i < a.Size(); ++i) {
        if (!(a[i] == b[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool AppendBytes(Array<uint8_t>& dst, const void* src, size_t count) noexcept {
    if (count == 0u) {
        return true;
    }
    size_t needed = 0u;
    if (!CheckAddSize(dst.Size(), count, needed) || !GrowArrayChecked(dst, needed)) {
        return false;
    }
    const uint8_t* p = static_cast<const uint8_t*>(src);
    for (size_t i = 0; i < count; ++i) {
        (void)dst.TryPushBack(p[i]);
    }
    return true;
}

} // namespace

EntityUUID DerivePrefabNodeUuid(uint64_t uuidSalt, uint64_t instanceId, AssetGUID rootAssetGuid,
                                Span<const EntityUUID> siteChain, EntityUUID templateNodeUuid) noexcept {
    uint64_t h = UINT64_C(0x50544631);
    uint64_t l = UINT64_C(0x4e4f5641);
    auto feed = [&](uint64_t word) noexcept {
        h = Mix64(h ^ word);
        l = Mix64(l + word + h);
    };
    feed(uuidSalt);
    feed(instanceId);
    feed(rootAssetGuid);
    feed(static_cast<uint64_t>(siteChain.Size()));
    for (size_t i = 0; i < siteChain.Size(); ++i) {
        feed(siteChain[i].high);
        feed(siteChain[i].low);
    }
    feed(templateNodeUuid.high);
    feed(templateNodeUuid.low);
    return EntityUUID{h, l};
}

Span<const EntityUUID> PrefabTree::SiteChainOf(uint32_t nodeIndex) const noexcept {
    if (nodeIndex >= nodes.Size()) {
        return {};
    }
    const PrefabTreeNode& n = nodes.Data()[nodeIndex];
    if (n.chainCount == 0u || n.chainStart > siteChains.Size() || n.chainCount > siteChains.Size() - n.chainStart) {
        return {};
    }
    return Span<const EntityUUID>(siteChains.Data() + n.chainStart, n.chainCount);
}

Result<PrefabTree> PrefabTree::Clone(AllocatorContext allocator) const noexcept {
    PrefabTree out(allocator);
    out.rootAssetGuid = rootAssetGuid;
    out.bodyVersion = bodyVersion;
    if (!siteChains.IsEmpty()) {
        if (!out.siteChains.Reserve(siteChains.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone siteChains");
        }
        for (size_t i = 0; i < siteChains.Size(); ++i) {
            (void)out.siteChains.TryPushBack(siteChains.Data()[i]);
        }
    }
    if (!nodes.IsEmpty()) {
        if (!out.nodes.Reserve(nodes.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone nodes");
        }
        for (size_t i = 0; i < nodes.Size(); ++i) {
            (void)out.nodes.TryPushBack(nodes.Data()[i]);
        }
    }
    if (!components.IsEmpty()) {
        if (!out.components.Reserve(components.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone components");
        }
        for (size_t i = 0; i < components.Size(); ++i) {
            (void)out.components.TryPushBack(components.Data()[i]);
        }
    }
    if (!fields.IsEmpty()) {
        if (!out.fields.Reserve(fields.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone fields");
        }
        for (size_t i = 0; i < fields.Size(); ++i) {
            Result<FieldValue> val = fields.Data()[i].value.Clone(allocator);
            if (!val) {
                return val.GetError();
            }
            (void)out.fields.TryPushBack(PrefabTreeField(fields.Data()[i].fieldId, std::move(val.Value())));
        }
    }
    if (!refs.IsEmpty()) {
        if (!out.refs.Reserve(refs.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone refs");
        }
        for (size_t i = 0; i < refs.Size(); ++i) {
            (void)out.refs.TryPushBack(refs.Data()[i]);
        }
    }
    return out;
}

Result<void> ValidatePrefabTree(const PrefabTree& tree, const ComponentRegistry& registry,
                                PrefabTreeDiagnostic* outDiag) noexcept {
    if (outDiag) {
        *outDiag = {};
    }
    if (tree.bodyVersion != kNptrBodyVersion) {
        return FailDiag(outDiag, ErrorCode::VersionMismatch, tree.rootAssetGuid, "header", 0u, tree.bodyVersion,
                        "unsupported NPTR bodyVersion");
    }
    if (tree.nodes.IsEmpty() || tree.nodes.Size() > kMaxPrefabTreeNodes) {
        return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "nodes", 0u, tree.nodes.Size(),
                        "invalid node count");
    }

    const uint32_t nodeCount = static_cast<uint32_t>(tree.nodes.Size());
    const uint32_t siteCount = static_cast<uint32_t>(tree.siteChains.Size());
    for (uint32_t i = 0; i < nodeCount; ++i) {
        const PrefabTreeNode& n = tree.nodes.Data()[i];
        if (!n.templateUuid.Valid()) {
            return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "nodes", i, 0u, "zero node uuid");
        }
        if (n.chainCount == 0u) {
            if (n.chainStart != 0u) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "nodes", i, n.chainStart,
                                "non-zero chainStart for empty chain");
            }
        } else {
            if (n.chainStart > siteCount || n.chainCount > siteCount - n.chainStart) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "nodes", i, n.chainStart,
                                "site chain range out of bounds");
            }
            for (uint32_t s = 0; s < n.chainCount; ++s) {
                if (!tree.siteChains.Data()[n.chainStart + s].Valid()) {
                    return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "siteChains",
                                    n.chainStart + s, 0u, "zero site uuid");
                }
            }
        }
        if (i == 0u) {
            if (n.parentIndex != kNptrNoParent) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "nodes", i, n.parentIndex,
                                "root node must have parent UINT32_MAX");
            }
        } else {
            if (n.parentIndex == kNptrNoParent) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "nodes", i, n.parentIndex,
                                "multiple roots not allowed");
            }
            if (n.parentIndex >= i) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "nodes", i, n.parentIndex,
                                "forward or invalid parent index");
            }
        }
        if (!IsFiniteTransform(n.local)) {
            return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "nodes", i, 0u,
                            "non-finite node matrix");
        }
        // Check uniqueness of (siteChain, templateUuid) across nodes.
        const Span<const EntityUUID> chainI = tree.SiteChainOf(i);
        for (uint32_t j = 0; j < i; ++j) {
            if (tree.nodes.Data()[j].templateUuid == n.templateUuid && ChainsEqual(tree.SiteChainOf(j), chainI)) {
                return FailDiag(outDiag, ErrorCode::DuplicateKey, tree.rootAssetGuid, "nodes", i, 0u,
                                "duplicate (siteChain, nodeUuid)");
            }
        }
    }

    const uint32_t compCount = static_cast<uint32_t>(tree.components.Size());
    const uint32_t fieldCountTotal = static_cast<uint32_t>(tree.fields.Size());
    const uint32_t refCount = static_cast<uint32_t>(tree.refs.Size());
    for (uint32_t c = 0; c < compCount; ++c) {
        const PrefabTreeComponent& comp = tree.components.Data()[c];
        if (comp.nodeIndex >= nodeCount) {
            return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "components", c, comp.nodeIndex,
                            "component nodeIndex out of range");
        }
        if (!IsValidComponentKey(comp.componentKey)) {
            return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "components", c, comp.componentKey,
                            "zero component key");
        }
        const ComponentKindDesc* kind = registry.Find(comp.typeGuid);
        if (!kind) {
            return FailDiag(outDiag, ErrorCode::NotFound, tree.rootAssetGuid, "components", c, comp.typeGuid,
                            "unknown component TypeGUID");
        }
        if (comp.schemaVersion != kind->schemaVersion) {
            return FailDiag(outDiag, ErrorCode::VersionMismatch, tree.rootAssetGuid, "components", c, comp.schemaVersion,
                            "component schema mismatch");
        }
        if (comp.fieldStart > fieldCountTotal || comp.fieldCount > fieldCountTotal - comp.fieldStart) {
            return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "components", c, comp.fieldStart,
                            "component field range out of bounds");
        }
        // Check duplicate component key or singleton violation on same node.
        for (uint32_t prev = 0; prev < c; ++prev) {
            const PrefabTreeComponent& p = tree.components.Data()[prev];
            if (p.nodeIndex == comp.nodeIndex && p.typeGuid == comp.typeGuid) {
                if (kind->cardinality == ComponentCardinality::Singleton) {
                    return FailDiag(outDiag, ErrorCode::AlreadyExists, tree.rootAssetGuid, "components", c,
                                    comp.typeGuid, "duplicate singleton component on node");
                }
                if (p.componentKey == comp.componentKey) {
                    return FailDiag(outDiag, ErrorCode::DuplicateKey, tree.rootAssetGuid, "components", c,
                                    comp.componentKey, "duplicate component key on node");
                }
            }
        }
        // Validate fields against component schema.
        FieldId lastFieldId = 0u;
        for (uint32_t f = 0; f < comp.fieldCount; ++f) {
            const uint32_t fIdx = comp.fieldStart + f;
            const PrefabTreeField& fld = tree.fields.Data()[fIdx];
            if (!IsValidFieldId(fld.fieldId)) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "fields", fIdx, fld.fieldId,
                                "zero field id");
            }
            if (f > 0u && fld.fieldId <= lastFieldId) {
                return FailDiag(outDiag, ErrorCode::DuplicateKey, tree.rootAssetGuid, "fields", fIdx, fld.fieldId,
                                "fields must be strictly sorted by fieldId");
            }
            lastFieldId = fld.fieldId;
            const FieldSchema* schema = kind->FindField(fld.fieldId);
            if (!schema) {
                return FailDiag(outDiag, ErrorCode::NotFound, tree.rootAssetGuid, "fields", fIdx, fld.fieldId,
                                "unknown field id for component type");
            }
            if (fld.value.kind != schema->kind || !fld.value.IsValidValue()) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, tree.rootAssetGuid, "fields", fIdx, fld.fieldId,
                                "field type or value mismatch");
            }
            if (fld.value.kind == FieldValueKind::RefIndex && fld.value.refIndex >= refCount) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "fields", fIdx,
                                fld.value.refIndex, "ref index out of bounds");
            }
        }
        // Check required fields present.
        for (size_t s = 0; s < kind->fields.Size(); ++s) {
            if (!kind->fields.Data()[s].required) {
                continue;
            }
            const FieldId reqId = kind->fields.Data()[s].id;
            bool found = false;
            for (uint32_t f = 0; f < comp.fieldCount; ++f) {
                if (tree.fields.Data()[comp.fieldStart + f].fieldId == reqId) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                return FailDiag(outDiag, ErrorCode::MissingDependency, tree.rootAssetGuid, "components", c, reqId,
                                "missing required field");
            }
        }
    }

    // Validate references after all components have been scanned (supports forward component refs).
    for (uint32_t r = 0; r < refCount; ++r) {
        const PrefabTreeRef& ref = tree.refs.Data()[r];
        if (ref.targetDomain == RefTargetDomain::Internal) {
            if (ref.internalNodeIndex >= nodeCount) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "refs", r,
                                ref.internalNodeIndex, "internal ref nodeIndex out of range");
            }
            if (ref.externalUuid.Valid()) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "refs", r, 0u,
                                "internal ref must have zero externalUuid");
            }
            if (ref.componentKey != kInvalidComponentKey) {
                bool foundComp = false;
                for (uint32_t c = 0; c < compCount; ++c) {
                    const PrefabTreeComponent& comp = tree.components.Data()[c];
                    if (comp.nodeIndex == ref.internalNodeIndex && comp.componentKey == ref.componentKey) {
                        foundComp = true;
                        break;
                    }
                }
                if (!foundComp) {
                    return FailDiag(outDiag, ErrorCode::NotFound, tree.rootAssetGuid, "refs", r, ref.componentKey,
                                    "internal component ref target not found");
                }
            }
        } else if (ref.targetDomain == RefTargetDomain::ExternalScene) {
            if (ref.internalNodeIndex != UINT32_MAX || !ref.externalUuid.Valid()) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "refs", r,
                                ref.internalNodeIndex, "invalid external ref");
            }
        } else {
            return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "refs", r,
                            static_cast<uint64_t>(ref.targetDomain), "unknown ref target domain");
        }
    }
    return {};
}

Result<Array<uint8_t>> EncodePrefabTreeNptr(const PrefabTree& tree, AllocatorContext allocator, bool wrapNbl1,
                                            PrefabTreeDiagnostic* outDiag) noexcept {
    if (outDiag) {
        *outDiag = {};
    }
    if (tree.bodyVersion != kNptrBodyVersion || tree.nodes.IsEmpty()) {
        return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "header", 0u, tree.bodyVersion,
                        "invalid prefab tree for encoding");
    }

    // Build value blob and per-field (offset, size) table.
    Array<uint8_t> valueBlob(allocator);
    Array<uint32_t> fieldOffsets(allocator);
    Array<uint32_t> fieldSizes(allocator);
    if (!fieldOffsets.Reserve(tree.fields.Size()) || !fieldSizes.Reserve(tree.fields.Size())) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, tree.rootAssetGuid, "fields", 0u, 0u, "field metadata");
    }

    for (uint32_t i = 0; i < static_cast<uint32_t>(tree.fields.Size()); ++i) {
        const PrefabTreeField& fld = tree.fields.Data()[i];
        if (!fld.value.IsValidValue()) {
            return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "fields", i, fld.fieldId,
                            "invalid field value");
        }
        const uint32_t startOff = static_cast<uint32_t>(valueBlob.Size());
        uint8_t buf[16]{};
        switch (fld.value.kind) {
        case FieldValueKind::Bool:
            buf[0] = fld.value.boolValue ? 1u : 0u;
            if (!AppendBytes(valueBlob, buf, 1u)) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, tree.rootAssetGuid, "values", i, fld.fieldId, "oom");
            }
            break;
        case FieldValueKind::Int64:
            WriteLe64(buf, static_cast<uint64_t>(fld.value.intValue));
            if (!AppendBytes(valueBlob, buf, 8u)) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, tree.rootAssetGuid, "values", i, fld.fieldId, "oom");
            }
            break;
        case FieldValueKind::Float64:
            WriteLeF64(buf, fld.value.floatValue);
            if (!AppendBytes(valueBlob, buf, 8u)) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, tree.rootAssetGuid, "values", i, fld.fieldId, "oom");
            }
            break;
        case FieldValueKind::Utf8String:
            if (!AppendBytes(valueBlob, fld.value.stringValue.View().Data(), fld.value.stringValue.View().Size())) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, tree.rootAssetGuid, "values", i, fld.fieldId, "oom");
            }
            break;
        case FieldValueKind::Float4:
            WriteLeF32(buf + 0, fld.value.float4Value.r);
            WriteLeF32(buf + 4, fld.value.float4Value.g);
            WriteLeF32(buf + 8, fld.value.float4Value.b);
            WriteLeF32(buf + 12, fld.value.float4Value.a);
            if (!AppendBytes(valueBlob, buf, 16u)) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, tree.rootAssetGuid, "values", i, fld.fieldId, "oom");
            }
            break;
        case FieldValueKind::RefIndex:
            WriteLe32(buf, fld.value.refIndex);
            if (!AppendBytes(valueBlob, buf, 4u)) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, tree.rootAssetGuid, "values", i, fld.fieldId, "oom");
            }
            break;
        case FieldValueKind::AssetRef:
            WriteLe64(buf + 0, fld.value.assetRef.guid);
            WriteLe32(buf + 8, fld.value.assetRef.variant);
            if (!AppendBytes(valueBlob, buf, 12u)) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, tree.rootAssetGuid, "values", i, fld.fieldId, "oom");
            }
            break;
        default:
            return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "fields", i, fld.fieldId,
                            "unknown field value kind");
        }
        if (valueBlob.Size() > UINT32_MAX) {
            return FailDiag(outDiag, ErrorCode::SizeOverflow, tree.rootAssetGuid, "values", i, fld.fieldId,
                            "value blob overflow");
        }
        (void)fieldOffsets.TryPushBack(startOff);
        (void)fieldSizes.TryPushBack(static_cast<uint32_t>(valueBlob.Size()) - startOff);
    }

    const uint32_t siteCount = static_cast<uint32_t>(tree.siteChains.Size());
    const uint32_t nodeCount = static_cast<uint32_t>(tree.nodes.Size());
    const uint32_t compCount = static_cast<uint32_t>(tree.components.Size());
    const uint32_t fieldCount = static_cast<uint32_t>(tree.fields.Size());
    const uint32_t refCount = static_cast<uint32_t>(tree.refs.Size());
    const uint32_t valBytes = static_cast<uint32_t>(valueBlob.Size());

    size_t siteBytes = 0, nodeBytes = 0, compBytes = 0, fldBytes = 0, refBytes = 0;
    if (!CheckByteSize(siteCount, kNptrSiteEntryBytes, siteBytes) ||
        !CheckByteSize(nodeCount, kNptrNodeEntryBytes, nodeBytes) ||
        !CheckByteSize(compCount, kNptrComponentEntryBytes, compBytes) ||
        !CheckByteSize(fieldCount, kNptrFieldEntryBytes, fldBytes) ||
        !CheckByteSize(refCount, kNptrRefEntryBytes, refBytes)) {
        return FailDiag(outDiag, ErrorCode::SizeOverflow, tree.rootAssetGuid, "header", 0u, 0u, "section overflow");
    }

    const size_t siteOff = kNptrHeaderBytes;
    size_t nodeOff = 0, compOff = 0, fldOff = 0, refOff = 0, valOff = 0, bodyBytes = 0;
    if (!CheckAddSize(siteOff, siteBytes, nodeOff) || !CheckAddSize(nodeOff, nodeBytes, compOff) ||
        !CheckAddSize(compOff, compBytes, fldOff) || !CheckAddSize(fldOff, fldBytes, refOff) ||
        !CheckAddSize(refOff, refBytes, valOff) || !CheckAddSize(valOff, valBytes, bodyBytes) ||
        bodyBytes > UINT32_MAX) {
        return FailDiag(outDiag, ErrorCode::SizeOverflow, tree.rootAssetGuid, "header", 0u, 0u, "body size overflow");
    }

    const size_t prefix = wrapNbl1 ? 4u : 0u;
    size_t totalOutBytes = 0u;
    if (!CheckAddSize(prefix, bodyBytes, totalOutBytes) || totalOutBytes > UINT32_MAX) {
        return FailDiag(outDiag, ErrorCode::SizeOverflow, tree.rootAssetGuid, "header", 0u, 0u, "output size overflow");
    }
    Array<uint8_t> out(allocator);
    if (!PrepareColumn(out, static_cast<uint32_t>(totalOutBytes), uint8_t{0})) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, tree.rootAssetGuid, "buffer", 0u, 0u, "output buffer");
    }

    if (wrapNbl1) {
        WriteLe32(out.Data(), kNbl1Magic);
    }
    uint8_t* body = out.Data() + prefix;

    // Header (64 B)
    WriteLe32(body + 0, kNptrMagic);
    WriteLe16(body + 4, kNptrBodyVersion);
    WriteLe16(body + 6, kNptrHeaderBytes);
    WriteLe32(body + 8, static_cast<uint32_t>(bodyBytes));
    WriteLe32(body + 12, 0u);
    WriteLe32(body + 16, static_cast<uint32_t>(siteOff));
    WriteLe32(body + 20, siteCount);
    WriteLe32(body + 24, static_cast<uint32_t>(nodeOff));
    WriteLe32(body + 28, nodeCount);
    WriteLe32(body + 32, static_cast<uint32_t>(compOff));
    WriteLe32(body + 36, compCount);
    WriteLe32(body + 40, static_cast<uint32_t>(fldOff));
    WriteLe32(body + 44, fieldCount);
    WriteLe32(body + 48, static_cast<uint32_t>(refOff));
    WriteLe32(body + 52, refCount);
    WriteLe32(body + 56, static_cast<uint32_t>(valOff));
    WriteLe32(body + 60, valBytes);

    // Site chains (16 B each)
    for (uint32_t i = 0; i < siteCount; ++i) {
        uint8_t* p = body + siteOff + static_cast<size_t>(i) * kNptrSiteEntryBytes;
        WriteLe64(p + 0, tree.siteChains.Data()[i].high);
        WriteLe64(p + 8, tree.siteChains.Data()[i].low);
    }

    // Nodes (64 B each)
    for (uint32_t i = 0; i < nodeCount; ++i) {
        const PrefabTreeNode& n = tree.nodes.Data()[i];
        uint8_t* p = body + nodeOff + static_cast<size_t>(i) * kNptrNodeEntryBytes;
        WriteLe64(p + 0, n.templateUuid.high);
        WriteLe64(p + 8, n.templateUuid.low);
        WriteLe32(p + 16, n.chainCount ? n.chainStart : 0u);
        WriteLe32(p + 20, n.chainCount);
        WriteLe32(p + 24, n.parentIndex);
        WriteLe32(p + 28, n.siblingOrder);
        WriteLeF32(p + 32, n.local.m00);
        WriteLeF32(p + 36, n.local.m01);
        WriteLeF32(p + 40, n.local.m02);
        WriteLeF32(p + 44, n.local.m10);
        WriteLeF32(p + 48, n.local.m11);
        WriteLeF32(p + 52, n.local.m12);
        const uint32_t flags = (n.active ? kNptrNodeFlagActive : 0u) | (n.visible ? kNptrNodeFlagVisible : 0u);
        WriteLe32(p + 56, flags);
        WriteLe32(p + 60, 0u);
    }

    // Components (40 B each)
    for (uint32_t i = 0; i < compCount; ++i) {
        const PrefabTreeComponent& c = tree.components.Data()[i];
        uint8_t* p = body + compOff + static_cast<size_t>(i) * kNptrComponentEntryBytes;
        WriteLe32(p + 0, c.nodeIndex);
        WriteLe32(p + 4, c.authorOrder);
        WriteLe64(p + 8, c.componentKey);
        WriteLe64(p + 16, c.typeGuid);
        WriteLe32(p + 24, c.schemaVersion);
        WriteLe32(p + 28, c.enabled ? kNptrComponentFlagEnabled : 0u);
        WriteLe32(p + 32, c.fieldStart);
        WriteLe32(p + 36, c.fieldCount);
    }

    // Fields (24 B each)
    for (uint32_t i = 0; i < fieldCount; ++i) {
        const PrefabTreeField& f = tree.fields.Data()[i];
        uint8_t* p = body + fldOff + static_cast<size_t>(i) * kNptrFieldEntryBytes;
        WriteLe64(p + 0, f.fieldId);
        WriteLe16(p + 8, static_cast<uint16_t>(f.value.kind));
        WriteLe16(p + 10, 0u);
        WriteLe32(p + 12, fieldOffsets.Data()[i]);
        WriteLe32(p + 16, fieldSizes.Data()[i]);
        WriteLe32(p + 20, 0u);
    }

    // Refs (32 B each)
    for (uint32_t i = 0; i < refCount; ++i) {
        const PrefabTreeRef& r = tree.refs.Data()[i];
        uint8_t* p = body + refOff + static_cast<size_t>(i) * kNptrRefEntryBytes;
        WriteLe32(p + 0, static_cast<uint32_t>(r.targetDomain));
        WriteLe32(p + 4, r.internalNodeIndex);
        WriteLe64(p + 8, r.componentKey);
        WriteLe64(p + 16, r.externalUuid.high);
        WriteLe64(p + 24, r.externalUuid.low);
    }

    // Value blob
    if (valBytes > 0u) {
        memcpy(body + valOff, valueBlob.Data(), valBytes);
    }
    return out;
}

Result<PrefabTree> DecodePrefabTreeNptr(Span<const uint8_t> bytes, AssetGUID assetGuid,
                                        const ComponentRegistry& registry, AllocatorContext allocator, bool unwrapNbl1,
                                        PrefabTreeDiagnostic* outDiag) noexcept {
    if (outDiag) {
        *outDiag = {};
    }
    if (!IsValidAssetGuid(assetGuid)) {
        return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "header", 0u, 0u, "zero asset guid");
    }
    Span<const uint8_t> body = bytes;
    if (unwrapNbl1) {
        if (bytes.Size() < 4u || ReadLe32(bytes.Data()) != kNbl1Magic) {
            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "envelope", 0u, 0u, "bad NBL1 magic");
        }
        body = bytes.Subspan(4u, bytes.Size() - 4u);
    }
    if (body.Size() < kNptrHeaderBytes) {
        return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "header", 0u, body.Size(),
                        "truncated NPTR header");
    }

    const uint8_t* ptr = body.Data();
    if (ReadLe32(ptr + 0) != kNptrMagic) {
        return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "header", 0u, 0u, "bad NPTR magic");
    }
    const uint16_t version = ReadLe16(ptr + 4);
    const uint16_t headerBytes = ReadLe16(ptr + 6);
    const uint32_t totalBytes = ReadLe32(ptr + 8);
    const uint32_t reserved = ReadLe32(ptr + 12);
    if (version != kNptrBodyVersion) {
        return FailDiag(outDiag, ErrorCode::VersionMismatch, assetGuid, "header", 0u, version, "bad NPTR version");
    }
    if (headerBytes != kNptrHeaderBytes || reserved != 0u || totalBytes != body.Size()) {
        return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "header", 0u, totalBytes,
                        "invalid header size, reserved, or trailing bytes");
    }

    constexpr uint32_t kStrides[6] = {
        kNptrSiteEntryBytes, kNptrNodeEntryBytes, kNptrComponentEntryBytes,
        kNptrFieldEntryBytes, kNptrRefEntryBytes, 1u,
    };
    uint32_t secOff[6]{};
    uint32_t secCnt[6]{};
    uint32_t cursor = kNptrHeaderBytes;
    for (uint32_t s = 0; s < 6u; ++s) {
        secOff[s] = ReadLe32(ptr + 16u + s * 8u);
        secCnt[s] = ReadLe32(ptr + 20u + s * 8u);
        if (secOff[s] != cursor || secOff[s] > totalBytes) {
            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "header", s, secOff[s],
                            "section offset mismatch or overlap");
        }
        const uint32_t remaining = totalBytes - secOff[s];
        if (secCnt[s] > remaining / kStrides[s]) {
            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "header", s, secCnt[s],
                            "section count exceeds remaining bytes");
        }
        cursor = secOff[s] + secCnt[s] * kStrides[s];
    }
    if (cursor != totalBytes) {
        return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "header", 5u, cursor,
                        "trailing bytes after value blob");
    }

    PrefabTree tree(allocator);
    tree.rootAssetGuid = assetGuid;
    tree.bodyVersion = version;
    if (!tree.siteChains.Reserve(secCnt[0]) || !tree.nodes.Reserve(secCnt[1]) || !tree.components.Reserve(secCnt[2]) ||
        !tree.fields.Reserve(secCnt[3]) || !tree.refs.Reserve(secCnt[4])) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "tables", 0u, 0u, "oom");
    }

    for (uint32_t i = 0; i < secCnt[0]; ++i) {
        const uint8_t* p = ptr + secOff[0] + static_cast<size_t>(i) * kNptrSiteEntryBytes;
        (void)tree.siteChains.TryPushBack(EntityUUID{ReadLe64(p + 0), ReadLe64(p + 8)});
    }

    for (uint32_t i = 0; i < secCnt[1]; ++i) {
        const uint8_t* p = ptr + secOff[1] + static_cast<size_t>(i) * kNptrNodeEntryBytes;
        const uint32_t flags = ReadLe32(p + 56);
        const uint32_t nodeReserved = ReadLe32(p + 60);
        if ((flags & ~kNptrNodeKnownFlags) != 0u || nodeReserved != 0u) {
            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "nodes", i, flags,
                            "unknown node flags or non-zero reserved");
        }
        PrefabTreeNode n{};
        n.templateUuid = {ReadLe64(p + 0), ReadLe64(p + 8)};
        n.chainStart = ReadLe32(p + 16);
        n.chainCount = ReadLe32(p + 20);
        n.parentIndex = ReadLe32(p + 24);
        n.siblingOrder = ReadLe32(p + 28);
        n.local = Transform2D(ReadLeF32(p + 32), ReadLeF32(p + 36), ReadLeF32(p + 40), ReadLeF32(p + 44),
                              ReadLeF32(p + 48), ReadLeF32(p + 52));
        n.active = (flags & kNptrNodeFlagActive) != 0u;
        n.visible = (flags & kNptrNodeFlagVisible) != 0u;
        (void)tree.nodes.TryPushBack(n);
    }

    for (uint32_t i = 0; i < secCnt[2]; ++i) {
        const uint8_t* p = ptr + secOff[2] + static_cast<size_t>(i) * kNptrComponentEntryBytes;
        const uint32_t flags = ReadLe32(p + 28);
        if ((flags & ~kNptrComponentKnownFlags) != 0u) {
            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "components", i, flags,
                            "unknown component flags");
        }
        PrefabTreeComponent c{};
        c.nodeIndex = ReadLe32(p + 0);
        c.authorOrder = ReadLe32(p + 4);
        c.componentKey = ReadLe64(p + 8);
        c.typeGuid = ReadLe64(p + 16);
        c.schemaVersion = ReadLe32(p + 24);
        c.enabled = (flags & kNptrComponentFlagEnabled) != 0u;
        c.fieldStart = ReadLe32(p + 32);
        c.fieldCount = ReadLe32(p + 36);
        (void)tree.components.TryPushBack(c);
    }

    const uint8_t* valBase = ptr + secOff[5];
    const uint32_t valTotal = secCnt[5];
    for (uint32_t i = 0; i < secCnt[3]; ++i) {
        const uint8_t* p = ptr + secOff[3] + static_cast<size_t>(i) * kNptrFieldEntryBytes;
        const FieldId fieldId = ReadLe64(p + 0);
        const uint16_t rawKind = ReadLe16(p + 8);
        const uint16_t fRes1 = ReadLe16(p + 10);
        const uint32_t valOff = ReadLe32(p + 12);
        const uint32_t valBytes = ReadLe32(p + 16);
        const uint32_t fRes2 = ReadLe32(p + 20);
        if (fRes1 != 0u || fRes2 != 0u) {
            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                            "non-zero field reserved bits");
        }
        if (valOff > valTotal || valBytes > valTotal - valOff) {
            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                            "field value slice out of bounds");
        }
        const uint8_t* vp = valBase + valOff;
        FieldValue val(allocator);
        switch (static_cast<FieldValueKind>(rawKind)) {
        case FieldValueKind::Bool:
            if (valBytes != 1u || (vp[0] != 0u && vp[0] != 1u)) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                                "invalid bool value");
            }
            val = FieldValue::FromBool(vp[0] == 1u);
            break;
        case FieldValueKind::Int64:
            if (valBytes != 8u) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                                "invalid int64 length");
            }
            val = FieldValue::FromInt64(static_cast<int64_t>(ReadLe64(vp)));
            break;
        case FieldValueKind::Float64: {
            if (valBytes != 8u) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                                "invalid float64 length");
            }
            Result<FieldValue> fv = FieldValue::FromFloat64(ReadLeF64(vp));
            if (!fv) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                                "non-finite float64");
            }
            val = std::move(fv.Value());
            break;
        }
        case FieldValueKind::Utf8String: {
            const StringView sv(reinterpret_cast<const char*>(vp), valBytes);
            Result<FieldValue> fv = FieldValue::FromString(allocator, sv);
            if (!fv) {
                return FailDiag(outDiag, fv.Code(), assetGuid, "fields", i, fieldId, fv.GetError().message);
            }
            val = std::move(fv.Value());
            break;
        }
        case FieldValueKind::Float4: {
            if (valBytes != 16u) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                                "invalid float4 length");
            }
            const ColorLinearRGBA rgba{ReadLeF32(vp + 0), ReadLeF32(vp + 4), ReadLeF32(vp + 8), ReadLeF32(vp + 12)};
            Result<FieldValue> fv = FieldValue::FromFloat4(rgba);
            if (!fv) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                                "non-finite float4");
            }
            val = std::move(fv.Value());
            break;
        }
        case FieldValueKind::RefIndex:
            if (valBytes != 4u) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                                "invalid ref index length");
            }
            val = FieldValue::FromRefIndex(ReadLe32(vp));
            break;
        case FieldValueKind::AssetRef: {
            if (valBytes != 12u) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                                "invalid asset ref length");
            }
            Result<FieldValue> fv = FieldValue::FromAssetRef(AssetVariantRef{ReadLe64(vp + 0), ReadLe32(vp + 8)});
            if (!fv) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                                "zero asset ref guid");
            }
            val = std::move(fv.Value());
            break;
        }
        default:
            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields", i, fieldId,
                            "unknown field value kind");
        }
        (void)tree.fields.TryPushBack(PrefabTreeField(fieldId, std::move(val)));
    }

    for (uint32_t i = 0; i < secCnt[4]; ++i) {
        const uint8_t* p = ptr + secOff[4] + static_cast<size_t>(i) * kNptrRefEntryBytes;
        PrefabTreeRef r{};
        r.targetDomain = static_cast<RefTargetDomain>(ReadLe32(p + 0));
        r.internalNodeIndex = ReadLe32(p + 4);
        r.componentKey = ReadLe64(p + 8);
        r.externalUuid = {ReadLe64(p + 16), ReadLe64(p + 24)};
        (void)tree.refs.TryPushBack(r);
    }

    Result<void> valid = ValidatePrefabTree(tree, registry, outDiag);
    if (!valid) {
        return valid.GetError();
    }
    return tree;
}

// --- Source Prefab Clone helpers ---

Result<PrefabSourceRefTarget> PrefabSourceRefTarget::Clone(AllocatorContext allocator) const noexcept {
    PrefabSourceRefTarget out(allocator);
    out.domain = domain;
    out.nodeUuid = nodeUuid;
    out.componentKey = componentKey;
    out.externalUuid = externalUuid;
    if (!sites.IsEmpty()) {
        if (!out.sites.Reserve(sites.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone ref sites");
        }
        for (size_t i = 0; i < sites.Size(); ++i) {
            (void)out.sites.TryPushBack(sites.Data()[i]);
        }
    }
    return out;
}

Result<PrefabSourceField> PrefabSourceField::Clone(AllocatorContext allocator) const noexcept {
    PrefabSourceField out(allocator);
    out.fieldId = fieldId;
    Result<FieldValue> v = value.Clone(allocator);
    if (!v) {
        return v.GetError();
    }
    out.value = std::move(v.Value());
    out.hasRefTarget = hasRefTarget;
    if (hasRefTarget) {
        Result<PrefabSourceRefTarget> rt = refTarget.Clone(allocator);
        if (!rt) {
            return rt.GetError();
        }
        out.refTarget = std::move(rt.Value());
    }
    return out;
}

Result<PrefabSourceComponent> PrefabSourceComponent::Clone(AllocatorContext allocator) const noexcept {
    PrefabSourceComponent out(allocator);
    out.key = key;
    out.typeGuid = typeGuid;
    out.schemaVersion = schemaVersion;
    out.enabled = enabled;
    if (!fields.IsEmpty()) {
        if (!out.fields.Reserve(fields.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone source comp fields");
        }
        for (size_t i = 0; i < fields.Size(); ++i) {
            Result<PrefabSourceField> f = fields.Data()[i].Clone(allocator);
            if (!f) {
                return f.GetError();
            }
            (void)out.fields.TryPushBack(std::move(f.Value()));
        }
    }
    return out;
}

Result<PrefabSourceNode> PrefabSourceNode::Clone(AllocatorContext allocator) const noexcept {
    PrefabSourceNode out(allocator);
    out.id = id;
    out.parentId = parentId;
    out.siblingOrder = siblingOrder;
    out.local = local;
    out.active = active;
    out.visible = visible;
    if (!components.IsEmpty()) {
        if (!out.components.Reserve(components.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone source node comps");
        }
        for (size_t i = 0; i < components.Size(); ++i) {
            Result<PrefabSourceComponent> c = components.Data()[i].Clone(allocator);
            if (!c) {
                return c.GetError();
            }
            (void)out.components.TryPushBack(std::move(c.Value()));
        }
    }
    return out;
}

Result<PrefabTreeOverride> PrefabTreeOverride::Clone(AllocatorContext allocator) const noexcept {
    PrefabTreeOverride out(allocator);
    out.action = action;
    out.nodeUuid = nodeUuid;
    out.componentKey = componentKey;
    out.typeGuid = typeGuid;
    out.fieldId = fieldId;
    out.hasRefTarget = hasRefTarget;
    out.boolFlag = boolFlag;
    out.orderValue = orderValue;
    out.localValue = localValue;
    if (!sites.IsEmpty()) {
        if (!out.sites.Reserve(sites.Size())) {
            return Fail(ErrorCode::OutOfMemory, "clone override sites");
        }
        for (size_t i = 0; i < sites.Size(); ++i) {
            (void)out.sites.TryPushBack(sites.Data()[i]);
        }
    }
    Result<FieldValue> v = fieldValue.Clone(allocator);
    if (!v) {
        return v.GetError();
    }
    out.fieldValue = std::move(v.Value());
    if (hasRefTarget) {
        Result<PrefabSourceRefTarget> rt = refTarget.Clone(allocator);
        if (!rt) {
            return rt.GetError();
        }
        out.refTarget = std::move(rt.Value());
    }
    return out;
}

// --- PrefabSourceLibrary & Expansion ---

Result<void> PrefabSourceLibrary::Register(PrefabSourceAsset asset) noexcept {
    if (!IsValidAssetGuid(asset.assetGuid) || asset.schema == 0u) {
        return Fail(ErrorCode::InvalidArgument, "invalid source prefab asset");
    }
    if (Find(asset.assetGuid) != nullptr) {
        return Fail(ErrorCode::AlreadyExists, "duplicate source prefab asset");
    }
    if (!GrowArrayChecked(m_assets, m_assets.Size() + 1u) || !m_assets.TryPushBack(std::move(asset))) {
        return Fail(ErrorCode::OutOfMemory, "source prefab library");
    }
    return {};
}

Result<void> PrefabSourceLibrary::Replace(PrefabSourceAsset asset) noexcept {
    if (!IsValidAssetGuid(asset.assetGuid) || asset.schema == 0u) {
        return Fail(ErrorCode::InvalidArgument, "invalid source prefab asset");
    }
    for (size_t i = 0; i < m_assets.Size(); ++i) {
        if (m_assets.Data()[i].assetGuid == asset.assetGuid) {
            m_assets.Data()[i] = std::move(asset);
            return {};
        }
    }
    return Register(std::move(asset));
}

const PrefabSourceAsset* PrefabSourceLibrary::Find(AssetGUID assetGuid) const noexcept {
    if (!IsValidAssetGuid(assetGuid)) {
        return nullptr;
    }
    for (size_t i = 0; i < m_assets.Size(); ++i) {
        if (m_assets.Data()[i].assetGuid == assetGuid) {
            return &m_assets.Data()[i];
        }
    }
    return nullptr;
}

namespace {

struct ExpandedField {
    FieldId id = kInvalidFieldId;
    FieldValue current;
    FieldValue prevLayer; // Restored by ClearField!
    bool hasPrevLayer = false;
    bool hasRefTarget = false;
    PrefabSourceRefTarget refTarget;
    bool prevHasRefTarget = false;
    PrefabSourceRefTarget prevRefTarget;

    explicit ExpandedField(AllocatorContext alloc) noexcept
        : current(alloc), prevLayer(alloc), refTarget(alloc), prevRefTarget(alloc) {}
    ExpandedField(ExpandedField&&) noexcept = default;
    ExpandedField& operator=(ExpandedField&&) noexcept = default;
    ExpandedField(const ExpandedField&) = delete;
    ExpandedField& operator=(const ExpandedField&) = delete;
};

struct ExpandedComp {
    ComponentKey key = kInvalidComponentKey;
    TypeGUID typeGuid = kInvalidTypeGuid;
    uint32_t schemaVersion = 1u;
    bool enabled = true;
    Array<ExpandedField> fields;

    explicit ExpandedComp(AllocatorContext alloc) noexcept : fields(alloc) {}
    ExpandedComp(ExpandedComp&&) noexcept = default;
    ExpandedComp& operator=(ExpandedComp&&) noexcept = default;
    ExpandedComp(const ExpandedComp&) = delete;
    ExpandedComp& operator=(const ExpandedComp&) = delete;
};

struct ExpandedNode {
    Array<EntityUUID> sites;
    EntityUUID templateUuid{};
    uint32_t parentIdx = kNptrNoParent;
    uint32_t siblingOrder = 0u;
    uint32_t declOrder = 0u;
    Transform2D local{};
    bool active = true;
    bool visible = true;
    bool deleted = false;
    Array<ExpandedComp> components;

    explicit ExpandedNode(AllocatorContext alloc) noexcept : sites(alloc), components(alloc) {}
    ExpandedNode(ExpandedNode&&) noexcept = default;
    ExpandedNode& operator=(ExpandedNode&&) noexcept = default;
    ExpandedNode(const ExpandedNode&) = delete;
    ExpandedNode& operator=(const ExpandedNode&) = delete;
};

[[nodiscard]] Result<void> ExpandSourceRecursive(const PrefabSourceLibrary& lib, AssetGUID assetGuid,
                                                 Span<const EntityUUID> sitePrefix, uint32_t mountParentIdx,
                                                 uint32_t mountOrder, bool hasMountOrder, uint32_t depth,
                                                 Array<AssetGUID>& activeStack, Array<ExpandedNode>& outNodes,
                                                 const ComponentRegistry& registry, AllocatorContext alloc,
                                                 PrefabTreeDiagnostic* outDiag) noexcept {
    if (depth > kMaxPrefabTreeDepth) {
        return FailDiag(outDiag, ErrorCode::OutOfCapacity, assetGuid, "includes", 0u, depth,
                        "prefab nesting depth exceeded");
    }
    for (size_t i = 0; i < activeStack.Size(); ++i) {
        if (activeStack.Data()[i] == assetGuid) {
            return FailDiag(outDiag, ErrorCode::CyclicDependency, assetGuid, "includes", 0u, assetGuid,
                            "cyclic prefab include dependency");
        }
    }
    const PrefabSourceAsset* asset = lib.Find(assetGuid);
    if (!asset) {
        return FailDiag(outDiag, ErrorCode::MissingDependency, assetGuid, "asset", 0u, assetGuid,
                        "missing prefab source asset");
    }
    if (asset->nodes.IsEmpty()) {
        return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "nodes", 0u, 0u, "source asset has no nodes");
    }

    if (!GrowArrayChecked(activeStack, activeStack.Size() + 1u) || !activeStack.TryPushBack(assetGuid)) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "stack", 0u, 0u, "oom");
    }

    // Validate unique local node IDs and unique include site IDs within this asset.
    const size_t localNodeCount = asset->nodes.Size();
    for (size_t i = 0; i < localNodeCount; ++i) {
        const PrefabSourceNode& n = asset->nodes.Data()[i];
        if (!n.id.Valid() || !IsFiniteTransform(n.local)) {
            activeStack.PopBack();
            return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "nodes", static_cast<uint32_t>(i), 0u,
                            "invalid source node");
        }
        for (size_t j = 0; j < i; ++j) {
            if (asset->nodes.Data()[j].id == n.id) {
                activeStack.PopBack();
                return FailDiag(outDiag, ErrorCode::DuplicateKey, assetGuid, "nodes", static_cast<uint32_t>(i), 0u,
                                "duplicate node id in asset");
            }
        }
    }
    for (size_t i = 0; i < asset->includes.Size(); ++i) {
        const PrefabSourceInclude& inc = asset->includes.Data()[i];
        if (!inc.siteId.Valid() || !IsValidAssetGuid(inc.assetGuid) || !inc.parentId.Valid()) {
            activeStack.PopBack();
            return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "includes", static_cast<uint32_t>(i), 0u,
                            "invalid include entry");
        }
        for (size_t j = 0; j < i; ++j) {
            if (asset->includes.Data()[j].siteId == inc.siteId) {
                activeStack.PopBack();
                return FailDiag(outDiag, ErrorCode::DuplicateKey, assetGuid, "includes", static_cast<uint32_t>(i), 0u,
                                "duplicate include site id");
            }
        }
    }

    // Map local node index -> expanded node index.
    Array<uint32_t> localToExpanded(alloc);
    if (!PrepareColumn(localToExpanded, static_cast<uint32_t>(localNodeCount), UINT32_MAX)) {
        activeStack.PopBack();
        return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "nodes", 0u, 0u, "oom");
    }

    uint32_t localRootCount = 0u;
    for (size_t i = 0; i < localNodeCount; ++i) {
        if (!asset->nodes.Data()[i].parentId.Valid()) {
            ++localRootCount;
        }
    }
    if (localRootCount != 1u) {
        activeStack.PopBack();
        return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "nodes", 0u, localRootCount,
                        "prefab asset must have exactly one root node");
    }

    // Add local nodes in topological order (parents before children).
    uint32_t placed = 0u;
    while (placed < static_cast<uint32_t>(localNodeCount)) {
        bool progressed = false;
        for (size_t i = 0; i < localNodeCount; ++i) {
            if (localToExpanded.Data()[i] != UINT32_MAX) {
                continue;
            }
            const PrefabSourceNode& src = asset->nodes.Data()[i];
            uint32_t parentExp = kNptrNoParent;
            if (!src.parentId.Valid()) {
                parentExp = mountParentIdx;
            } else {
                bool foundParent = false;
                for (size_t p = 0; p < localNodeCount; ++p) {
                    if (asset->nodes.Data()[p].id == src.parentId) {
                        foundParent = true;
                        parentExp = localToExpanded.Data()[p];
                        break;
                    }
                }
                if (!foundParent) {
                    activeStack.PopBack();
                    return FailDiag(outDiag, ErrorCode::MissingDependency, assetGuid, "nodes",
                                    static_cast<uint32_t>(i), 0u, "missing parent node");
                }
                if (parentExp == UINT32_MAX) {
                    continue;
                }
            }
            if (outNodes.Size() >= kMaxPrefabTreeNodes) {
                activeStack.PopBack();
                return FailDiag(outDiag, ErrorCode::OutOfCapacity, assetGuid, "nodes", static_cast<uint32_t>(i), 0u,
                                "expanded node limit exceeded");
            }

            ExpandedNode en(alloc);
            if (!sitePrefix.IsEmpty()) {
                if (!en.sites.Reserve(sitePrefix.Size())) {
                    activeStack.PopBack();
                    return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "sites", 0u, 0u, "oom");
                }
                for (size_t s = 0; s < sitePrefix.Size(); ++s) {
                    (void)en.sites.TryPushBack(sitePrefix[s]);
                }
            }
            en.templateUuid = src.id;
            en.parentIdx = parentExp;
            en.siblingOrder = (!src.parentId.Valid() && hasMountOrder) ? mountOrder : src.siblingOrder;
            en.declOrder = static_cast<uint32_t>(outNodes.Size());
            en.local = src.local;
            en.active = src.active;
            en.visible = src.visible;

            // Clone components & prefix internal ref targets with sitePrefix.
            if (!src.components.IsEmpty() && !en.components.Reserve(src.components.Size())) {
                activeStack.PopBack();
                return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "components", 0u, 0u, "oom");
            }
            for (size_t c = 0; c < src.components.Size(); ++c) {
                const PrefabSourceComponent& sc = src.components.Data()[c];
                const ComponentKindDesc* kind = registry.Find(sc.typeGuid);
                if (!kind || kind->schemaVersion != sc.schemaVersion) {
                    activeStack.PopBack();
                    return FailDiag(outDiag, kind ? ErrorCode::VersionMismatch : ErrorCode::NotFound, assetGuid,
                                    "components", static_cast<uint32_t>(c), sc.typeGuid,
                                    "component type or schema mismatch");
                }
                ExpandedComp ec(alloc);
                ec.key = sc.key;
                ec.typeGuid = sc.typeGuid;
                ec.schemaVersion = sc.schemaVersion;
                ec.enabled = sc.enabled;
                if (!sc.fields.IsEmpty() && !ec.fields.Reserve(sc.fields.Size())) {
                    activeStack.PopBack();
                    return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "fields", 0u, 0u, "oom");
                }
                for (size_t f = 0; f < sc.fields.Size(); ++f) {
                    const PrefabSourceField& sf = sc.fields.Data()[f];
                    const FieldSchema* fs = kind->FindField(sf.fieldId);
                    if (!fs) {
                        activeStack.PopBack();
                        return FailDiag(outDiag, ErrorCode::NotFound, assetGuid, "fields", static_cast<uint32_t>(f),
                                        sf.fieldId, "unknown field");
                    }
                    ExpandedField ef(alloc);
                    ef.id = sf.fieldId;
                    if (sf.hasRefTarget) {
                        if (fs->kind != FieldValueKind::RefIndex) {
                            activeStack.PopBack();
                            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields",
                                            static_cast<uint32_t>(f), sf.fieldId, "ref target on non-ref field");
                        }
                        ef.current = FieldValue::FromRefIndex(0u);
                        ef.hasRefTarget = true;
                        ef.refTarget.domain = sf.refTarget.domain;
                        ef.refTarget.nodeUuid = sf.refTarget.nodeUuid;
                        ef.refTarget.componentKey = sf.refTarget.componentKey;
                        ef.refTarget.externalUuid = sf.refTarget.externalUuid;
                        if (sf.refTarget.domain == RefTargetDomain::Internal) {
                            // Prefix with current sitePrefix so nested internal refs stay scoped to their mount site.
                            const size_t totalSites = sitePrefix.Size() + sf.refTarget.sites.Size();
                            if (totalSites > 0u && !ef.refTarget.sites.Reserve(totalSites)) {
                                activeStack.PopBack();
                                return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "refs", 0u, 0u, "oom");
                            }
                            for (size_t s = 0; s < sitePrefix.Size(); ++s) {
                                (void)ef.refTarget.sites.TryPushBack(sitePrefix[s]);
                            }
                            for (size_t s = 0; s < sf.refTarget.sites.Size(); ++s) {
                                (void)ef.refTarget.sites.TryPushBack(sf.refTarget.sites.Data()[s]);
                            }
                        }
                    } else {
                        if (sf.value.kind != fs->kind || !sf.value.IsValidValue()) {
                            activeStack.PopBack();
                            return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "fields",
                                            static_cast<uint32_t>(f), sf.fieldId, "field type or value mismatch");
                        }
                        Result<FieldValue> cloned = sf.value.Clone(alloc);
                        if (!cloned) {
                            activeStack.PopBack();
                            return FailDiag(outDiag, cloned.Code(), assetGuid, "fields", static_cast<uint32_t>(f),
                                            sf.fieldId, cloned.GetError().message);
                        }
                        ef.current = std::move(cloned.Value());
                    }
                    (void)ec.fields.TryPushBack(std::move(ef));
                }
                (void)en.components.TryPushBack(std::move(ec));
            }

            const uint32_t expIdx = static_cast<uint32_t>(outNodes.Size());
            if (!GrowArrayChecked(outNodes, outNodes.Size() + 1u) || !outNodes.TryPushBack(std::move(en))) {
                activeStack.PopBack();
                return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "nodes", 0u, 0u, "oom");
            }
            localToExpanded.Data()[i] = expIdx;
            ++placed;
            progressed = true;
        }
        if (!progressed) {
            activeStack.PopBack();
            return FailDiag(outDiag, ErrorCode::CyclicDependency, assetGuid, "nodes", 0u, 0u,
                            "cyclic local node hierarchy");
        }
    }

    // Expand nested includes attached to local nodes.
    for (size_t i = 0; i < asset->includes.Size(); ++i) {
        const PrefabSourceInclude& inc = asset->includes.Data()[i];
        uint32_t mountParent = UINT32_MAX;
        for (size_t n = 0; n < localNodeCount; ++n) {
            if (asset->nodes.Data()[n].id == inc.parentId) {
                mountParent = localToExpanded.Data()[n];
                break;
            }
        }
        if (mountParent == UINT32_MAX) {
            activeStack.PopBack();
            return FailDiag(outDiag, ErrorCode::MissingDependency, assetGuid, "includes", static_cast<uint32_t>(i), 0u,
                            "include parent node missing");
        }
        Array<EntityUUID> childSites(alloc);
        if (!childSites.Reserve(sitePrefix.Size() + 1u)) {
            activeStack.PopBack();
            return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "sites", 0u, 0u, "oom");
        }
        for (size_t s = 0; s < sitePrefix.Size(); ++s) {
            (void)childSites.TryPushBack(sitePrefix[s]);
        }
        (void)childSites.TryPushBack(inc.siteId);
        Result<void> sub = ExpandSourceRecursive(lib, inc.assetGuid, childSites.AsSpan(), mountParent, inc.siblingOrder,
                                                 true, depth + 1u, activeStack, outNodes, registry, alloc, outDiag);
        if (!sub) {
            activeStack.PopBack();
            return sub;
        }
    }

    activeStack.PopBack();
    return {};
}

[[nodiscard]] uint32_t FindExpandedNode(const Array<ExpandedNode>& nodes, Span<const EntityUUID> sites,
                                        EntityUUID nodeUuid) noexcept {
    for (uint32_t i = 0; i < static_cast<uint32_t>(nodes.Size()); ++i) {
        if (nodes.Data()[i].templateUuid == nodeUuid && ChainsEqual(nodes.Data()[i].sites.AsSpan(), sites)) {
            return i;
        }
    }
    return UINT32_MAX;
}

void MarkExpandedSubtreeDeleted(Array<ExpandedNode>& nodes, uint32_t rootIdx) noexcept {
    nodes.Data()[rootIdx].deleted = true;
    bool changed = true;
    while (changed) {
        changed = false;
        for (uint32_t i = 0; i < static_cast<uint32_t>(nodes.Size()); ++i) {
            if (!nodes.Data()[i].deleted && nodes.Data()[i].parentIdx != kNptrNoParent &&
                nodes.Data()[nodes.Data()[i].parentIdx].deleted) {
                nodes.Data()[i].deleted = true;
                changed = true;
            }
        }
    }
}

[[nodiscard]] Result<void> ApplyOverrideLayer(Array<ExpandedNode>& nodes, Span<const PrefabTreeOverride> layer,
                                              AssetGUID assetGuid, const ComponentRegistry& registry,
                                              AllocatorContext alloc, PrefabTreeDiagnostic* outDiag) noexcept {
    // Check duplicate targets within the same layer.
    for (uint32_t i = 0; i < static_cast<uint32_t>(layer.Size()); ++i) {
        const PrefabTreeOverride& a = layer[i];
        for (uint32_t j = 0; j < i; ++j) {
            const PrefabTreeOverride& b = layer[j];
            const bool sameFieldGroup =
                (a.action == PrefabOverrideAction::SetField || a.action == PrefabOverrideAction::ClearField) &&
                (b.action == PrefabOverrideAction::SetField || b.action == PrefabOverrideAction::ClearField);
            if ((a.action == b.action || sameFieldGroup) && a.nodeUuid == b.nodeUuid &&
                ChainsEqual(a.sites.AsSpan(), b.sites.AsSpan()) && a.componentKey == b.componentKey &&
                a.typeGuid == b.typeGuid && a.fieldId == b.fieldId) {
                return FailDiag(outDiag, ErrorCode::DuplicateKey, assetGuid, "overrides", i, a.fieldId,
                                "duplicate override target in same layer");
            }
        }
    }

    // Pass 1: DeleteSubtree actions in this layer first.
    for (uint32_t i = 0; i < static_cast<uint32_t>(layer.Size()); ++i) {
        const PrefabTreeOverride& ov = layer[i];
        if (ov.action != PrefabOverrideAction::DeleteSubtree) {
            continue;
        }
        const uint32_t idx = FindExpandedNode(nodes, ov.sites.AsSpan(), ov.nodeUuid);
        if (idx == UINT32_MAX || nodes.Data()[idx].deleted) {
            return FailDiag(outDiag, ErrorCode::NotFound, assetGuid, "overrides", i, 0u,
                            "delete target node missing or already deleted");
        }
        if (nodes.Data()[idx].parentIdx == kNptrNoParent) {
            return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "overrides", i, 0u,
                            "cannot delete prefab root node");
        }
        MarkExpandedSubtreeDeleted(nodes, idx);
    }

    // Pass 2: Field / node / component overrides.
    for (uint32_t i = 0; i < static_cast<uint32_t>(layer.Size()); ++i) {
        const PrefabTreeOverride& ov = layer[i];
        if (ov.action == PrefabOverrideAction::DeleteSubtree) {
            continue;
        }
        const uint32_t idx = FindExpandedNode(nodes, ov.sites.AsSpan(), ov.nodeUuid);
        if (idx == UINT32_MAX || nodes.Data()[idx].deleted) {
            return FailDiag(outDiag, ErrorCode::NotFound, assetGuid, "overrides", i, ov.fieldId,
                            "override target node missing or deleted");
        }
        ExpandedNode& node = nodes.Data()[idx];
        switch (ov.action) {
        case PrefabOverrideAction::SetNodeActive:
            node.active = ov.boolFlag;
            break;
        case PrefabOverrideAction::SetNodeVisible:
            node.visible = ov.boolFlag;
            break;
        case PrefabOverrideAction::SetNodeLocal:
            if (!IsFiniteTransform(ov.localValue)) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "overrides", i, 0u,
                                "non-finite local transform override");
            }
            node.local = ov.localValue;
            break;
        case PrefabOverrideAction::SetNodeOrder:
            node.siblingOrder = ov.orderValue;
            break;
        case PrefabOverrideAction::SetComponentEnabled: {
            ExpandedComp* comp = nullptr;
            for (size_t c = 0; c < node.components.Size(); ++c) {
                if (node.components.Data()[c].key == ov.componentKey &&
                    node.components.Data()[c].typeGuid == ov.typeGuid) {
                    comp = &node.components.Data()[c];
                    break;
                }
            }
            if (!comp) {
                return FailDiag(outDiag, ErrorCode::NotFound, assetGuid, "overrides", i, ov.componentKey,
                                "override target component not found");
            }
            comp->enabled = ov.boolFlag;
            break;
        }
        case PrefabOverrideAction::SetField:
        case PrefabOverrideAction::ClearField: {
            ExpandedComp* comp = nullptr;
            for (size_t c = 0; c < node.components.Size(); ++c) {
                if (node.components.Data()[c].key == ov.componentKey &&
                    node.components.Data()[c].typeGuid == ov.typeGuid) {
                    comp = &node.components.Data()[c];
                    break;
                }
            }
            if (!comp) {
                return FailDiag(outDiag, ErrorCode::NotFound, assetGuid, "overrides", i, ov.componentKey,
                                "override target component not found");
            }
            const ComponentKindDesc* kind = registry.Find(comp->typeGuid);
            const FieldSchema* schema = kind ? kind->FindField(ov.fieldId) : nullptr;
            if (!schema) {
                return FailDiag(outDiag, ErrorCode::NotFound, assetGuid, "overrides", i, ov.fieldId,
                                "override field unknown");
            }
            if (!schema->overridable) {
                return FailDiag(outDiag, ErrorCode::InvalidState, assetGuid, "overrides", i, ov.fieldId,
                                "field is not overridable");
            }
            ExpandedField* field = nullptr;
            for (size_t f = 0; f < comp->fields.Size(); ++f) {
                if (comp->fields.Data()[f].id == ov.fieldId) {
                    field = &comp->fields.Data()[f];
                    break;
                }
            }
            if (ov.action == PrefabOverrideAction::ClearField) {
                if (!field) {
                    return FailDiag(outDiag, ErrorCode::NotFound, assetGuid, "overrides", i, ov.fieldId,
                                    "clear override target field missing");
                }
                if (field->hasPrevLayer) {
                    Result<FieldValue> restored = field->prevLayer.Clone(alloc);
                    if (!restored) {
                        return FailDiag(outDiag, restored.Code(), assetGuid, "overrides", i, ov.fieldId,
                                        restored.GetError().message);
                    }
                    field->current = std::move(restored.Value());
                    field->hasRefTarget = field->prevHasRefTarget;
                    if (field->prevHasRefTarget) {
                        Result<PrefabSourceRefTarget> rt = field->prevRefTarget.Clone(alloc);
                        if (!rt) {
                            return FailDiag(outDiag, rt.Code(), assetGuid, "overrides", i, ov.fieldId,
                                            rt.GetError().message);
                        }
                        field->refTarget = std::move(rt.Value());
                    }
                    field->hasPrevLayer = false;
                }
                break;
            }
            // SetField
            if (ov.hasRefTarget) {
                if (schema->kind != FieldValueKind::RefIndex) {
                    return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "overrides", i, ov.fieldId,
                                    "ref override on non-ref field");
                }
            } else {
                if (ov.fieldValue.kind != schema->kind || !ov.fieldValue.IsValidValue()) {
                    return FailDiag(outDiag, ErrorCode::IncompatibleContent, assetGuid, "overrides", i, ov.fieldId,
                                    "override field type or value mismatch");
                }
            }
            if (field) {
                // Save previous layer value so a subsequent ClearField restores it.
                Result<FieldValue> saved = field->current.Clone(alloc);
                if (!saved) {
                    return FailDiag(outDiag, saved.Code(), assetGuid, "overrides", i, ov.fieldId,
                                    saved.GetError().message);
                }
                field->prevLayer = std::move(saved.Value());
                field->prevHasRefTarget = field->hasRefTarget;
                if (field->hasRefTarget) {
                    Result<PrefabSourceRefTarget> rt = field->refTarget.Clone(alloc);
                    if (!rt) {
                        return FailDiag(outDiag, rt.Code(), assetGuid, "overrides", i, ov.fieldId,
                                        rt.GetError().message);
                    }
                    field->prevRefTarget = std::move(rt.Value());
                }
                field->hasPrevLayer = true;

                if (ov.hasRefTarget) {
                    field->current = FieldValue::FromRefIndex(0u);
                    field->hasRefTarget = true;
                    Result<PrefabSourceRefTarget> rt = ov.refTarget.Clone(alloc);
                    if (!rt) {
                        return FailDiag(outDiag, rt.Code(), assetGuid, "overrides", i, ov.fieldId,
                                        rt.GetError().message);
                    }
                    field->refTarget = std::move(rt.Value());
                } else {
                    Result<FieldValue> cloned = ov.fieldValue.Clone(alloc);
                    if (!cloned) {
                        return FailDiag(outDiag, cloned.Code(), assetGuid, "overrides", i, ov.fieldId,
                                        cloned.GetError().message);
                    }
                    field->current = std::move(cloned.Value());
                    field->hasRefTarget = false;
                }
            } else {
                ExpandedField nf(alloc);
                nf.id = ov.fieldId;
                if (ov.hasRefTarget) {
                    nf.current = FieldValue::FromRefIndex(0u);
                    nf.hasRefTarget = true;
                    Result<PrefabSourceRefTarget> rt = ov.refTarget.Clone(alloc);
                    if (!rt) {
                        return FailDiag(outDiag, rt.Code(), assetGuid, "overrides", i, ov.fieldId,
                                        rt.GetError().message);
                    }
                    nf.refTarget = std::move(rt.Value());
                } else {
                    Result<FieldValue> cloned = ov.fieldValue.Clone(alloc);
                    if (!cloned) {
                        return FailDiag(outDiag, cloned.Code(), assetGuid, "overrides", i, ov.fieldId,
                                        cloned.GetError().message);
                    }
                    nf.current = std::move(cloned.Value());
                }
                if (!GrowArrayChecked(comp->fields, comp->fields.Size() + 1u) ||
                    !comp->fields.TryPushBack(std::move(nf))) {
                    return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "overrides", i, ov.fieldId, "oom");
                }
            }
            break;
        }
        default:
            return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "overrides", i, 0u,
                            "unknown override action");
        }
    }
    return {};
}

} // namespace

Result<PrefabTree> PrefabSourceLibrary::Expand(AssetGUID assetGuid, const ComponentRegistry& registry,
                                               Span<const PrefabTreeOverride> sceneOverrides,
                                               Span<const PrefabTreeOverride> callerOverrides,
                                               PrefabTreeDiagnostic* outDiag) const noexcept {
    if (outDiag) {
        *outDiag = {};
    }
    if (!IsValidAssetGuid(assetGuid)) {
        return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "header", 0u, 0u, "zero asset guid");
    }
    // Resolve variant base chain (derived -> ... -> rootBase).
    Array<AssetGUID> variantChain(m_alloc);
    AssetGUID cur = assetGuid;
    while (IsValidAssetGuid(cur)) {
        for (size_t i = 0; i < variantChain.Size(); ++i) {
            if (variantChain.Data()[i] == cur) {
                return FailDiag(outDiag, ErrorCode::CyclicDependency, assetGuid, "base", 0u, cur,
                                "cyclic variant base inheritance");
            }
        }
        if (variantChain.Size() > kMaxPrefabTreeDepth) {
            return FailDiag(outDiag, ErrorCode::OutOfCapacity, assetGuid, "base", 0u, variantChain.Size(),
                            "variant inheritance depth exceeded");
        }
        const PrefabSourceAsset* a = Find(cur);
        if (!a) {
            return FailDiag(outDiag, ErrorCode::MissingDependency, assetGuid, "base", 0u, cur,
                            "missing base prefab asset");
        }
        if (!GrowArrayChecked(variantChain, variantChain.Size() + 1u) || !variantChain.TryPushBack(cur)) {
            return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "base", 0u, 0u, "oom");
        }
        cur = a->baseAssetGuid;
    }

    const AssetGUID rootBaseGuid = variantChain.Data()[variantChain.Size() - 1u];
    Array<AssetGUID> includeStack(m_alloc);
    Array<ExpandedNode> expanded(m_alloc);
    Result<void> expRes = ExpandSourceRecursive(*this, rootBaseGuid, {}, kNptrNoParent, 0u, false, 0u, includeStack,
                                                expanded, registry, m_alloc, outDiag);
    if (!expRes) {
        return expRes.GetError();
    }

    // Apply overrides from base-most variant to most-derived variant.
    for (size_t i = variantChain.Size(); i > 0u; --i) {
        const PrefabSourceAsset* layerAsset = Find(variantChain.Data()[i - 1u]);
        if (layerAsset && !layerAsset->overrides.IsEmpty()) {
            Result<void> ar =
                ApplyOverrideLayer(expanded, layerAsset->overrides.AsSpan(), assetGuid, registry, m_alloc, outDiag);
            if (!ar) {
                return ar.GetError();
            }
        }
    }
    if (!sceneOverrides.IsEmpty()) {
        Result<void> ar = ApplyOverrideLayer(expanded, sceneOverrides, assetGuid, registry, m_alloc, outDiag);
        if (!ar) {
            return ar.GetError();
        }
    }
    if (!callerOverrides.IsEmpty()) {
        Result<void> ar = ApplyOverrideLayer(expanded, callerOverrides, assetGuid, registry, m_alloc, outDiag);
        if (!ar) {
            return ar.GetError();
        }
    }

    // Build canonical DFS ordering (parent before child, siblings sorted by siblingOrder then declOrder).
    uint32_t rootExpandedIdx = UINT32_MAX;
    for (uint32_t i = 0; i < static_cast<uint32_t>(expanded.Size()); ++i) {
        if (!expanded.Data()[i].deleted && expanded.Data()[i].parentIdx == kNptrNoParent) {
            if (rootExpandedIdx != UINT32_MAX) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "nodes", i, 0u,
                                "multiple roots after expansion");
            }
            rootExpandedIdx = i;
        }
    }
    if (rootExpandedIdx == UINT32_MAX) {
        return FailDiag(outDiag, ErrorCode::InvalidArgument, assetGuid, "nodes", 0u, 0u, "no surviving root node");
    }

    Array<uint32_t> dfsOrder(m_alloc);
    Array<uint32_t> stack(m_alloc);
    Array<uint32_t> children(m_alloc);
    if (!GrowArrayChecked(stack, 16u) || !stack.TryPushBack(rootExpandedIdx)) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "dfs", 0u, 0u, "oom");
    }
    while (!stack.IsEmpty()) {
        const uint32_t u = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        if (!GrowArrayChecked(dfsOrder, dfsOrder.Size() + 1u) || !dfsOrder.TryPushBack(u)) {
            return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "dfs", 0u, 0u, "oom");
        }
        children.Clear();
        for (uint32_t v = 0; v < static_cast<uint32_t>(expanded.Size()); ++v) {
            if (!expanded.Data()[v].deleted && expanded.Data()[v].parentIdx == u) {
                if (!GrowArrayChecked(children, children.Size() + 1u) || !children.TryPushBack(v)) {
                    return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "dfs", 0u, 0u, "oom");
                }
            }
        }
        // Insertion sort children by (siblingOrder, declOrder).
        for (size_t i = 1; i < children.Size(); ++i) {
            const uint32_t key = children.Data()[i];
            size_t j = i;
            while (j > 0u) {
                const ExpandedNode& prev = expanded.Data()[children.Data()[j - 1u]];
                const ExpandedNode& curN = expanded.Data()[key];
                const bool before = curN.siblingOrder != prev.siblingOrder ? (curN.siblingOrder < prev.siblingOrder)
                                                                           : (curN.declOrder < prev.declOrder);
                if (!before) {
                    break;
                }
                children.Data()[j] = children.Data()[j - 1u];
                --j;
            }
            children.Data()[j] = key;
        }
        // Push in reverse so smallest siblingOrder is popped first.
        for (size_t i = children.Size(); i > 0u; --i) {
            if (!GrowArrayChecked(stack, stack.Size() + 1u) || !stack.TryPushBack(children.Data()[i - 1u])) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "dfs", 0u, 0u, "oom");
            }
        }
    }

    Array<uint32_t> expandedToCanonical(m_alloc);
    if (!PrepareColumn(expandedToCanonical, static_cast<uint32_t>(expanded.Size()), UINT32_MAX)) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "dfs", 0u, 0u, "oom");
    }
    for (uint32_t i = 0; i < static_cast<uint32_t>(dfsOrder.Size()); ++i) {
        expandedToCanonical.Data()[dfsOrder.Data()[i]] = i;
    }

    PrefabTree tree(m_alloc);
    tree.rootAssetGuid = assetGuid;
    tree.bodyVersion = kNptrBodyVersion;
    if (!tree.nodes.Reserve(dfsOrder.Size())) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "nodes", 0u, 0u, "oom");
    }

    // Emit siteChains & nodes.
    for (uint32_t canonicalIdx = 0; canonicalIdx < static_cast<uint32_t>(dfsOrder.Size()); ++canonicalIdx) {
        const ExpandedNode& en = expanded.Data()[dfsOrder.Data()[canonicalIdx]];
        PrefabTreeNode tn{};
        tn.templateUuid = en.templateUuid;
        if (!en.sites.IsEmpty()) {
            tn.chainStart = static_cast<uint32_t>(tree.siteChains.Size());
            tn.chainCount = static_cast<uint32_t>(en.sites.Size());
            for (size_t s = 0; s < en.sites.Size(); ++s) {
                if (!GrowArrayChecked(tree.siteChains, tree.siteChains.Size() + 1u) ||
                    !tree.siteChains.TryPushBack(en.sites.Data()[s])) {
                    return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "siteChains", canonicalIdx, 0u, "oom");
                }
            }
        } else {
            tn.chainStart = 0u;
            tn.chainCount = 0u;
        }
        tn.parentIndex = en.parentIdx == kNptrNoParent ? kNptrNoParent : expandedToCanonical.Data()[en.parentIdx];
        tn.siblingOrder = canonicalIdx == 0u ? 0u : en.siblingOrder;
        tn.local = en.local;
        tn.active = en.active;
        tn.visible = en.visible;
        (void)tree.nodes.TryPushBack(tn);
    }

    // Emit components, fields (sorted ascending by fieldId), and refs.
    for (uint32_t canonicalIdx = 0; canonicalIdx < static_cast<uint32_t>(dfsOrder.Size()); ++canonicalIdx) {
        const ExpandedNode& en = expanded.Data()[dfsOrder.Data()[canonicalIdx]];
        for (uint32_t c = 0; c < static_cast<uint32_t>(en.components.Size()); ++c) {
            const ExpandedComp& ec = en.components.Data()[c];
            PrefabTreeComponent tc{};
            tc.nodeIndex = canonicalIdx;
            tc.authorOrder = c;
            tc.componentKey = ec.key;
            tc.typeGuid = ec.typeGuid;
            tc.schemaVersion = ec.schemaVersion;
            tc.enabled = ec.enabled;
            tc.fieldStart = static_cast<uint32_t>(tree.fields.Size());
            tc.fieldCount = static_cast<uint32_t>(ec.fields.Size());

            // Build sorted order of field indices by numeric fieldId.
            Array<uint32_t> fOrder(m_alloc);
            if (!fOrder.Reserve(ec.fields.Size())) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "fields", c, 0u, "oom");
            }
            for (uint32_t f = 0; f < static_cast<uint32_t>(ec.fields.Size()); ++f) {
                (void)fOrder.TryPushBack(f);
            }
            for (size_t i = 1; i < fOrder.Size(); ++i) {
                const uint32_t keyIdx = fOrder.Data()[i];
                size_t j = i;
                while (j > 0u && ec.fields.Data()[keyIdx].id < ec.fields.Data()[fOrder.Data()[j - 1u]].id) {
                    fOrder.Data()[j] = fOrder.Data()[j - 1u];
                    --j;
                }
                fOrder.Data()[j] = keyIdx;
            }

            for (size_t fi = 0; fi < fOrder.Size(); ++fi) {
                const ExpandedField& ef = ec.fields.Data()[fOrder.Data()[fi]];
                if (ef.hasRefTarget) {
                    PrefabTreeRef tr{};
                    tr.targetDomain = ef.refTarget.domain;
                    tr.componentKey = ef.refTarget.componentKey;
                    if (ef.refTarget.domain == RefTargetDomain::Internal) {
                        const uint32_t targetExp =
                            FindExpandedNode(expanded, ef.refTarget.sites.AsSpan(), ef.refTarget.nodeUuid);
                        if (targetExp == UINT32_MAX || expanded.Data()[targetExp].deleted ||
                            expandedToCanonical.Data()[targetExp] == UINT32_MAX) {
                            return FailDiag(outDiag, ErrorCode::MissingDependency, assetGuid, "refs", canonicalIdx,
                                            ef.id, "internal reference target missing or deleted");
                        }
                        tr.internalNodeIndex = expandedToCanonical.Data()[targetExp];
                        tr.externalUuid = {};
                    } else {
                        tr.internalNodeIndex = UINT32_MAX;
                        tr.externalUuid = ef.refTarget.externalUuid;
                    }
                    const uint32_t refIdx = static_cast<uint32_t>(tree.refs.Size());
                    if (!GrowArrayChecked(tree.refs, tree.refs.Size() + 1u) || !tree.refs.TryPushBack(tr)) {
                        return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "refs", canonicalIdx, ef.id, "oom");
                    }
                    if (!GrowArrayChecked(tree.fields, tree.fields.Size() + 1u) ||
                        !tree.fields.TryPushBack(PrefabTreeField(ef.id, FieldValue::FromRefIndex(refIdx)))) {
                        return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "fields", canonicalIdx, ef.id,
                                        "oom");
                    }
                } else {
                    Result<FieldValue> cloned = ef.current.Clone(m_alloc);
                    if (!cloned) {
                        return FailDiag(outDiag, cloned.Code(), assetGuid, "fields", canonicalIdx, ef.id,
                                        cloned.GetError().message);
                    }
                    if (!GrowArrayChecked(tree.fields, tree.fields.Size() + 1u) ||
                        !tree.fields.TryPushBack(PrefabTreeField(ef.id, std::move(cloned.Value())))) {
                        return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "fields", canonicalIdx, ef.id,
                                        "oom");
                    }
                }
            }
            if (!GrowArrayChecked(tree.components, tree.components.Size() + 1u) || !tree.components.TryPushBack(tc)) {
                return FailDiag(outDiag, ErrorCode::OutOfMemory, assetGuid, "components", canonicalIdx, ec.key, "oom");
            }
        }
    }

    Result<void> valid = ValidatePrefabTree(tree, registry, outDiag);
    if (!valid) {
        return valid.GetError();
    }
    return tree;
}

// --- Runtime Instantiation & Reference Remapping ---

EntityRef PrefabTreeInstance::RootEntity() const noexcept {
    return nodes.IsEmpty() ? EntityRef{} : nodes.Data()[0].entity;
}

EntityUUID PrefabTreeInstance::RootUuid() const noexcept {
    return nodes.IsEmpty() ? EntityUUID{} : nodes.Data()[0].instanceUuid;
}

const InstantiatedTreeNode* PrefabTreeInstance::NodeAt(uint32_t idx) const noexcept {
    return idx < nodes.Size() ? &nodes.Data()[idx] : nullptr;
}

const InstantiatedTreeComponent* PrefabTreeInstance::FindComponent(uint32_t nodeIdx, TypeGUID type,
                                                                   ComponentKey key) const noexcept {
    for (size_t i = 0; i < components.Size(); ++i) {
        const InstantiatedTreeComponent& c = components.Data()[i];
        if (c.treeNodeIndex == nodeIdx && c.typeGuid == type && c.componentKey == key) {
            return &c;
        }
    }
    return nullptr;
}

namespace {

[[nodiscard]] Result<void> ApplyCallerOverridesToTree(PrefabTree& tree, Span<const PrefabTreeOverride> overrides,
                                                      const ComponentRegistry& registry, AllocatorContext alloc,
                                                      PrefabTreeDiagnostic* outDiag) noexcept {
    for (uint32_t i = 0; i < static_cast<uint32_t>(overrides.Size()); ++i) {
        const PrefabTreeOverride& ov = overrides[i];
        // Check duplicate in caller layer.
        for (uint32_t j = 0; j < i; ++j) {
            const PrefabTreeOverride& prev = overrides[j];
            if (prev.action == ov.action && prev.nodeUuid == ov.nodeUuid &&
                ChainsEqual(prev.sites.AsSpan(), ov.sites.AsSpan()) && prev.componentKey == ov.componentKey &&
                prev.typeGuid == ov.typeGuid && prev.fieldId == ov.fieldId) {
                return FailDiag(outDiag, ErrorCode::DuplicateKey, tree.rootAssetGuid, "callerOverrides", i, ov.fieldId,
                                "duplicate caller override");
            }
        }
        uint32_t targetNode = UINT32_MAX;
        for (uint32_t n = 0; n < static_cast<uint32_t>(tree.nodes.Size()); ++n) {
            if (tree.nodes.Data()[n].templateUuid == ov.nodeUuid &&
                ChainsEqual(tree.SiteChainOf(n), ov.sites.AsSpan())) {
                targetNode = n;
                break;
            }
        }
        if (targetNode == UINT32_MAX) {
            return FailDiag(outDiag, ErrorCode::NotFound, tree.rootAssetGuid, "callerOverrides", i, ov.fieldId,
                            "caller override target node not found");
        }
        switch (ov.action) {
        case PrefabOverrideAction::SetNodeActive:
            tree.nodes.Data()[targetNode].active = ov.boolFlag;
            break;
        case PrefabOverrideAction::SetNodeVisible:
            tree.nodes.Data()[targetNode].visible = ov.boolFlag;
            break;
        case PrefabOverrideAction::SetNodeLocal:
            if (!IsFiniteTransform(ov.localValue)) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "callerOverrides", i, 0u,
                                "non-finite caller local override");
            }
            tree.nodes.Data()[targetNode].local = ov.localValue;
            break;
        case PrefabOverrideAction::SetNodeOrder:
            tree.nodes.Data()[targetNode].siblingOrder = ov.orderValue;
            break;
        case PrefabOverrideAction::SetComponentEnabled:
        case PrefabOverrideAction::SetField: {
            uint32_t compIdx = UINT32_MAX;
            for (uint32_t c = 0; c < static_cast<uint32_t>(tree.components.Size()); ++c) {
                if (tree.components.Data()[c].nodeIndex == targetNode &&
                    tree.components.Data()[c].componentKey == ov.componentKey &&
                    tree.components.Data()[c].typeGuid == ov.typeGuid) {
                    compIdx = c;
                    break;
                }
            }
            if (compIdx == UINT32_MAX) {
                return FailDiag(outDiag, ErrorCode::NotFound, tree.rootAssetGuid, "callerOverrides", i, ov.componentKey,
                                "caller override component not found");
            }
            if (ov.action == PrefabOverrideAction::SetComponentEnabled) {
                tree.components.Data()[compIdx].enabled = ov.boolFlag;
                break;
            }
            const ComponentKindDesc* kind = registry.Find(ov.typeGuid);
            const FieldSchema* schema = kind ? kind->FindField(ov.fieldId) : nullptr;
            if (!schema || !schema->overridable) {
                return FailDiag(outDiag, ErrorCode::InvalidState, tree.rootAssetGuid, "callerOverrides", i, ov.fieldId,
                                "field unknown or not overridable");
            }
            if (ov.hasRefTarget) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "callerOverrides", i,
                                ov.fieldId, "refTarget override not supported on compiled tree");
            }
            if (ov.fieldValue.kind != schema->kind || !ov.fieldValue.IsValidValue()) {
                return FailDiag(outDiag, ErrorCode::IncompatibleContent, tree.rootAssetGuid, "callerOverrides", i,
                                ov.fieldId, "caller override field type mismatch");
            }
            if (ov.fieldValue.kind == FieldValueKind::RefIndex && ov.fieldValue.refIndex >= tree.refs.Size()) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "callerOverrides", i,
                                ov.fieldValue.refIndex, "caller override ref index out of bounds");
            }
            const PrefabTreeComponent& comp = tree.components.Data()[compIdx];
            bool updated = false;
            for (uint32_t f = 0; f < comp.fieldCount; ++f) {
                PrefabTreeField& pf = tree.fields.Data()[comp.fieldStart + f];
                if (pf.fieldId == ov.fieldId) {
                    Result<FieldValue> cloned = ov.fieldValue.Clone(alloc);
                    if (!cloned) {
                        return FailDiag(outDiag, cloned.Code(), tree.rootAssetGuid, "callerOverrides", i, ov.fieldId,
                                        cloned.GetError().message);
                    }
                    pf.value = std::move(cloned.Value());
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                return FailDiag(outDiag, ErrorCode::NotFound, tree.rootAssetGuid, "callerOverrides", i, ov.fieldId,
                                "field missing in compiled tree");
            }
            break;
        }
        default:
            return FailDiag(outDiag, ErrorCode::InvalidArgument, tree.rootAssetGuid, "callerOverrides", i, 0u,
                            "unsupported runtime caller override action");
        }
    }
    return {};
}

} // namespace

Result<Array<PrefabTreeInstance>> InstantiatePrefabTreeBatch(PresentationScene& scene, const PrefabTree& inputTree,
                                                             uint32_t count, const PrefabTreeInstantiateOptions& options,
                                                             AllocatorContext allocator,
                                                             PrefabTreeDiagnostic* outDiag) noexcept {
    if (outDiag) {
        *outDiag = {};
    }
    if (count == 0u) {
        return FailDiag(outDiag, ErrorCode::InvalidArgument, inputTree.rootAssetGuid, "batch", 0u, 0u,
                        "zero batch count");
    }
    const AssetGUID rootGuid =
        IsValidAssetGuid(options.rootAssetGuid) ? options.rootAssetGuid : inputTree.rootAssetGuid;
    if (!IsValidAssetGuid(rootGuid)) {
        return FailDiag(outDiag, ErrorCode::InvalidArgument, rootGuid, "header", 0u, 0u, "zero rootAssetGuid");
    }
    if (!options.parentIsRoot) {
        if (options.parent.world != scene.World()) {
            return FailDiag(outDiag, ErrorCode::CrossContext, rootGuid, "parent", 0u, 0u,
                            "parent belongs to another world");
        }
        if (!scene.IsAlive(options.parent)) {
            return FailDiag(outDiag, ErrorCode::InvalidHandle, rootGuid, "parent", 0u, 0u, "invalid parent entity");
        }
    }
    if (options.rootLocalOverride.HasValue() && !IsFiniteTransform(options.rootLocalOverride.Value())) {
        return FailDiag(outDiag, ErrorCode::InvalidArgument, rootGuid, "root", 0u, 0u, "non-finite rootLocalOverride");
    }

    Result<PrefabTree> clonedTree = inputTree.Clone(allocator);
    if (!clonedTree) {
        return FailDiag(outDiag, clonedTree.Code(), rootGuid, "tree", 0u, 0u, clonedTree.GetError().message);
    }
    PrefabTree& tree = clonedTree.Value();
    tree.rootAssetGuid = rootGuid;

    Result<void> valid = ValidatePrefabTree(tree, scene.Registry(), outDiag);
    if (!valid) {
        return valid.GetError();
    }
    if (!options.callerOverrides.IsEmpty()) {
        Result<void> ov = ApplyCallerOverridesToTree(tree, options.callerOverrides, scene.Registry(), allocator, outDiag);
        if (!ov) {
            return ov.GetError();
        }
    }

    const uint32_t nodesPerInst = static_cast<uint32_t>(tree.nodes.Size());
    const uint32_t compsPerInst = static_cast<uint32_t>(tree.components.Size());

    // Pre-check total entity and component batch counts (also bounds TempBatchKey 1..total).
    size_t totalNodes = 0u;
    if (!CheckByteSize(count, nodesPerInst, totalNodes) || totalNodes >= UINT32_MAX ||
        totalNodes > scene.Entities().AvailableCount()) {
        return FailDiag(outDiag, ErrorCode::OutOfCapacity, rootGuid, "capacity", 0u, totalNodes,
                        "insufficient entity capacity");
    }
    size_t totalComps = 0u;
    if (!CheckByteSize(count, compsPerInst, totalComps) || totalComps >= UINT32_MAX) {
        return FailDiag(outDiag, ErrorCode::Overflow, rootGuid, "components", 0u, totalComps,
                        "component batch count overflow");
    }

    // Pre-check per-type component slot capacity.
    const Span<const TypeGUID> topo = scene.Registry().TopologicalOrder();
    for (size_t t = 0; t < topo.Size(); ++t) {
        const TypeGUID type = topo[t];
        uint32_t neededPerInst = 0u;
        for (uint32_t c = 0; c < compsPerInst; ++c) {
            if (tree.components.Data()[c].typeGuid == type) {
                ++neededPerInst;
            }
        }
        if (neededPerInst == 0u) {
            continue;
        }
        if (!scene.Components().IsTypeInitialized(type)) {
            return FailDiag(outDiag, ErrorCode::InvalidState, rootGuid, "components", 0u, type,
                            "component type pool not reserved in world");
        }
        size_t totalNeeded = 0u;
        if (!CheckByteSize(count, neededPerInst, totalNeeded) ||
            totalNeeded > scene.Components().AvailableSlots(type)) {
            return FailDiag(outDiag, ErrorCode::OutOfCapacity, rootGuid, "components", 0u, type,
                            "insufficient component slot capacity");
        }
    }

    // Pre-validate external scene references exist in this same World.
    Array<ResolvedRefValue> resolvedExternalRefs(allocator);
    if (!PrepareColumn(resolvedExternalRefs, static_cast<uint32_t>(tree.refs.Size()), ResolvedRefValue{})) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, rootGuid, "refs", 0u, 0u, "oom");
    }
    for (uint32_t r = 0; r < static_cast<uint32_t>(tree.refs.Size()); ++r) {
        const PrefabTreeRef& ref = tree.refs.Data()[r];
        if (ref.targetDomain != RefTargetDomain::ExternalScene) {
            continue;
        }
        const EntityRef targetEntity = scene.ResolveUuid(ref.externalUuid);
        if (!scene.IsAlive(targetEntity)) {
            return FailDiag(outDiag, ErrorCode::NotFound, rootGuid, "refs", r, ref.componentKey,
                            "external scene reference not found in world");
        }
        ResolvedRefValue rv{};
        rv.entity = targetEntity;
        rv.uuid = ref.externalUuid;
        if (ref.componentKey != kInvalidComponentKey) {
            rv.isComponent = true;
            bool found = false;
            for (size_t t = 0; t < topo.Size(); ++t) {
                Result<ComponentRef> cr = scene.Components().Find(targetEntity, topo[t], ref.componentKey);
                if (cr) {
                    rv.component = cr.Value();
                    found = true;
                    break;
                }
            }
            if (!found) {
                return FailDiag(outDiag, ErrorCode::NotFound, rootGuid, "refs", r, ref.componentKey,
                                "external component reference not found");
            }
        }
        resolvedExternalRefs.Data()[r] = rv;
    }

    // Pre-derive ALL node UUIDs across all `count` instances and verify zero collisions.
    const uint64_t baseInstanceId =
        options.useExplicitInstanceId ? options.explicitInstanceId : scene.NextInstanceSequence();
    if (static_cast<uint64_t>(count) > UINT64_MAX - baseInstanceId) {
        return FailDiag(outDiag, ErrorCode::Overflow, rootGuid, "batch", 0u, baseInstanceId,
                        "instance id sequence overflow");
    }
    Array<EntityUUID> derivedUuids(allocator);
    if (!derivedUuids.Reserve(totalNodes)) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, rootGuid, "uuid", 0u, 0u, "oom");
    }
    for (uint32_t inst = 0; inst < count; ++inst) {
        const uint64_t instId = baseInstanceId + inst;
        for (uint32_t n = 0; n < nodesPerInst; ++n) {
            const EntityUUID id = DerivePrefabNodeUuid(options.uuidSalt, instId, rootGuid, tree.SiteChainOf(n),
                                                       tree.nodes.Data()[n].templateUuid);
            if (!id.Valid()) {
                return FailDiag(outDiag, ErrorCode::InvalidArgument, rootGuid, "uuid", n, instId,
                                "derived zero entity uuid");
            }
            if (scene.ResolveUuid(id).local.IsValid()) {
                return FailDiag(outDiag, ErrorCode::DuplicateKey, rootGuid, "uuid", n, instId,
                                "derived uuid collides with live world entity");
            }
            for (size_t prev = 0; prev < derivedUuids.Size(); ++prev) {
                if (derivedUuids.Data()[prev] == id) {
                    return FailDiag(outDiag, ErrorCode::DuplicateKey, rootGuid, "uuid", n, instId,
                                    "derived uuid collides within batch");
                }
            }
            (void)derivedUuids.TryPushBack(id);
        }
    }

    // Build one unified atomic SceneCommand batch for all `count` instances.
    const size_t setParentPerInst = (nodesPerInst > 0u ? static_cast<size_t>(nodesPerInst - 1u) : 0u) +
                                    (options.parentIsRoot ? 0u : 1u);
    size_t cmdsPerInst = 0u;
    size_t totalCmds = 0u;
    if (!CheckAddSize(nodesPerInst, setParentPerInst, cmdsPerInst) ||
        !CheckAddSize(cmdsPerInst, compsPerInst, cmdsPerInst) || !CheckByteSize(count, cmdsPerInst, totalCmds)) {
        return FailDiag(outDiag, ErrorCode::SizeOverflow, rootGuid, "commands", 0u, 0u, "command count overflow");
    }
    Array<SceneCommand> cmds(allocator);
    if (totalCmds > 0u && !cmds.Reserve(totalCmds)) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, rootGuid, "commands", 0u, 0u, "oom");
    }
    for (uint32_t inst = 0; inst < count; ++inst) {
        const uint32_t nodeKeyBase = inst * nodesPerInst + 1u;
        const uint32_t compKeyBase = inst * compsPerInst + 1u;
        for (uint32_t n = 0; n < nodesPerInst; ++n) {
            const PrefabTreeNode& tn = tree.nodes.Data()[n];
            Transform2D localMat = tn.local;
            if (n == 0u && options.rootLocalOverride.HasValue()) {
                localMat = options.rootLocalOverride.Value();
            }
            const EntityUUID uuid = derivedUuids.Data()[static_cast<size_t>(inst) * nodesPerInst + n];
            SceneCommand spawn = SceneCommand::MakeSpawn(allocator, uuid, nodeKeyBase + n, localMat, tn.siblingOrder,
                                                         tn.active, tn.visible, ColorLinearRGBA::White());
            (void)cmds.TryPushBack(std::move(spawn));
            if (n == 0u) {
                if (!options.parentIsRoot) {
                    SceneCommand setP = SceneCommand::MakeSetParentTemp(allocator, nodeKeyBase + n, options.parent, 0u,
                                                                        false, false, true, tn.siblingOrder);
                    (void)cmds.TryPushBack(std::move(setP));
                }
            } else {
                SceneCommand setP = SceneCommand::MakeSetParentTemp(
                    allocator, nodeKeyBase + n, EntityRef{}, nodeKeyBase + tn.parentIndex, false, false, true,
                    tn.siblingOrder);
                (void)cmds.TryPushBack(std::move(setP));
            }
        }
        for (uint32_t c = 0; c < compsPerInst; ++c) {
            const PrefabTreeComponent& tc = tree.components.Data()[c];
            SceneCommand addC = SceneCommand::MakeAddComponentTemp(allocator, nodeKeyBase + tc.nodeIndex, tc.typeGuid,
                                                                   tc.componentKey, tc.enabled, compKeyBase + c, 0u);
            if (tc.fieldCount > 0u) {
                if (!addC.initialFields.Reserve(tc.fieldCount)) {
                    return FailDiag(outDiag, ErrorCode::OutOfMemory, rootGuid, "fields", c, 0u, "oom");
                }
                for (uint32_t f = 0; f < tc.fieldCount; ++f) {
                    const PrefabTreeField& pf = tree.fields.Data()[tc.fieldStart + f];
                    Result<FieldValue> cloned = pf.value.Clone(allocator);
                    if (!cloned) {
                        return FailDiag(outDiag, cloned.Code(), rootGuid, "fields", c, pf.fieldId,
                                        cloned.GetError().message);
                    }
                    (void)addC.initialFields.TryPushBack(ComponentFieldEntry(pf.fieldId, std::move(cloned.Value())));
                }
            }
            (void)cmds.TryPushBack(std::move(addC));
        }
    }

    // Pre-reserve ALL output storage & BatchCommitReceipt BEFORE CommitBatch so that once CommitBatch
    // publishes entities/components, output population and ref remapping perform zero fallible allocations.
    Array<PrefabTreeInstance> instances(allocator);
    if (!instances.Reserve(count)) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, rootGuid, "instances", 0u, 0u, "oom");
    }
    for (uint32_t inst = 0; inst < count; ++inst) {
        PrefabTreeInstance outInst(allocator);
        outInst.rootAssetGuid = rootGuid;
        outInst.world = scene.World();
        outInst.instanceId = baseInstanceId + inst;
        if ((nodesPerInst > 0u && !outInst.nodes.Reserve(nodesPerInst)) ||
            (compsPerInst > 0u && !outInst.components.Reserve(compsPerInst))) {
            return FailDiag(outDiag, ErrorCode::OutOfMemory, rootGuid, "instances", inst, 0u, "oom");
        }
        (void)instances.TryPushBack(std::move(outInst));
    }

    BatchCommitReceipt receipt(allocator);
    if ((totalNodes > 0u && !receipt.entities.Reserve(totalNodes)) ||
        (totalComps > 0u && !receipt.components.Reserve(totalComps)) ||
        (totalComps > 0u && !receipt.notifications.Reserve(totalComps))) {
        return FailDiag(outDiag, ErrorCode::OutOfMemory, rootGuid, "receipt", 0u, 0u, "oom");
    }

    Result<void> commitRes =
        scene.CommitBatch(cmds.AsSpan(), &receipt, options.postUpdateHook, options.postUpdateUserData);
    if (!commitRes) {
        return FailDiag(outDiag, commitRes.Code(), rootGuid, "commit", receipt.error.firstErrorIndex, 0u,
                        commitRes.GetError().message);
    }

    // Infallible post-commit publish: populate pre-reserved instances & remap every RefIndex field in-place.
    for (uint32_t inst = 0; inst < count; ++inst) {
        const uint32_t nodeKeyBase = inst * nodesPerInst + 1u;
        const uint32_t compKeyBase = inst * compsPerInst + 1u;

        PrefabTreeInstance& outInst = instances.Data()[inst];
        outInst.commitVersion = receipt.commitVersion;

        for (uint32_t n = 0; n < nodesPerInst; ++n) {
            const EntityRef eRef = receipt.FindEntity(nodeKeyBase + n);
            const EntityUUID uuid = derivedUuids.Data()[static_cast<size_t>(inst) * nodesPerInst + n];
            (void)outInst.nodes.TryPushBack(InstantiatedTreeNode{n, tree.nodes.Data()[n].templateUuid, eRef, uuid});
        }
        for (uint32_t c = 0; c < compsPerInst; ++c) {
            const PrefabTreeComponent& tc = tree.components.Data()[c];
            const ComponentRef cRef = receipt.FindComponent(compKeyBase + c);
            (void)outInst.components.TryPushBack(
                InstantiatedTreeComponent{c, tc.nodeIndex, tc.typeGuid, tc.componentKey, cRef});
        }

        // Remap all RefIndex fields on this instance's components (field already exists from initialFields -> 0 allocs).
        for (uint32_t c = 0; c < compsPerInst; ++c) {
            const PrefabTreeComponent& tc = tree.components.Data()[c];
            const ComponentRef cRef = outInst.components.Data()[c].ref;
            for (uint32_t f = 0; f < tc.fieldCount; ++f) {
                const PrefabTreeField& pf = tree.fields.Data()[tc.fieldStart + f];
                if (pf.value.kind != FieldValueKind::RefIndex) {
                    continue;
                }
                const PrefabTreeRef& ref = tree.refs.Data()[pf.value.refIndex];
                FieldValue patched = FieldValue::FromRefIndex(pf.value.refIndex);
                if (ref.targetDomain == RefTargetDomain::Internal) {
                    const InstantiatedTreeNode& targetNode = outInst.nodes.Data()[ref.internalNodeIndex];
                    patched.resolvedRef.entity = targetNode.entity;
                    patched.resolvedRef.uuid = targetNode.instanceUuid;
                    if (ref.componentKey != kInvalidComponentKey) {
                        patched.resolvedRef.isComponent = true;
                        for (uint32_t tcIdx = 0; tcIdx < compsPerInst; ++tcIdx) {
                            const InstantiatedTreeComponent& cand = outInst.components.Data()[tcIdx];
                            if (cand.treeNodeIndex == ref.internalNodeIndex && cand.componentKey == ref.componentKey) {
                                patched.resolvedRef.component = cand.ref;
                                break;
                            }
                        }
                    }
                } else {
                    patched.resolvedRef = resolvedExternalRefs.Data()[pf.value.refIndex];
                }
                (void)scene.ComponentsMutable().SetField(cRef, pf.fieldId, std::move(patched),
                                                         FieldAccessDomain::Authoritative);
            }
        }
    }

    if (!options.useExplicitInstanceId) {
        scene.SetNextInstanceSequence(baseInstanceId + count);
    }
    return instances;
}

Result<PrefabTreeInstance> InstantiatePrefabTree(PresentationScene& scene, const PrefabTree& tree,
                                                 const PrefabTreeInstantiateOptions& options,
                                                 AllocatorContext allocator, PrefabTreeDiagnostic* outDiag) noexcept {
    Result<Array<PrefabTreeInstance>> batch = InstantiatePrefabTreeBatch(scene, tree, 1u, options, allocator, outDiag);
    if (!batch) {
        return batch.GetError();
    }
    PrefabTreeInstance first = std::move(batch.Value().Data()[0]);
    return first;
}

} // namespace nova::scene
