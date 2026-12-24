#include "binding/binding.hpp"

#include <utility>

#include "hash/hash.hpp"
#include "memory/capacity.hpp"

namespace nova::rhi {

namespace {

void SetDiagnostic(String* out, AllocatorContext allocator, const char* text) noexcept {
#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
    (void)out;
    (void)allocator;
    (void)text;
#else
    if (out == nullptr) {
        return;
    }
    if (!out->GetAllocator().IsValid()) {
        *out = String(allocator);
    }
    (void)out->TryAssign(StringView(text));
#endif
}

[[nodiscard]] bool IsValidBindingType(BindingType type) noexcept {
    return static_cast<u8>(type) <= static_cast<u8>(BindingType::Sampler);
}

[[nodiscard]] ShaderStage VisibilityMask() noexcept {
    return ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute;
}

} // namespace

u64 HashBindGroupLayout(u32 group, Span<const BindingLayoutEntry> sortedEntries) noexcept {
    u64 hash = Hash64(&group, sizeof(group), 0x42474C41u);
    if (sortedEntries.Data() == nullptr) {
        return hash;
    }
    for (size_t i = 0; i < sortedEntries.Size(); ++i) {
        const BindingLayoutEntry& entry = sortedEntries[i];
        u64 words[3] = {static_cast<u64>(entry.binding) | (static_cast<u64>(entry.type) << 32),
                        static_cast<u64>(entry.visibility) | (static_cast<u64>(entry.count) << 32),
                        static_cast<u64>(i)};
        hash = Hash64(words, sizeof(words), hash);
    }
    return hash;
}

Result<void> ValidateAndNormalizeBindGroupLayout(const BindGroupLayoutDesc& desc, const Limits& limits,
                                                 NormalizedBindGroupLayoutDesc& out,
                                                 String* outDiagnostic) noexcept {
    if (desc.group >= limits.maxBindGroups) {
        SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "bind group index exceeds maxBindGroups");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindGroupLayout", "bind group index exceeds maxBindGroups", 1));
    }
    if (desc.entries.Size() > 0 && desc.entries.Data() == nullptr) {
        SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "bind group layout entries span has null data");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindGroupLayout", "null bind group layout entries", 2));
    }
    if (desc.entries.Size() > limits.maxBindingsPerBindGroup) {
        SetDiagnostic(outDiagnostic, out.entries.GetAllocator(),
                      "bind group layout entry count exceeds maxBindingsPerBindGroup");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindGroupLayout", "too many bind group layout entries", 2));
    }
    const ShaderStage validVisibility = VisibilityMask();
    for (size_t i = 0; i < desc.entries.Size(); ++i) {
        const BindingLayoutEntry& entry = desc.entries[i];
        if (entry.binding >= limits.maxBindingsPerBindGroup) {
            SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "binding index exceeds maxBindingsPerBindGroup");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BindGroupLayout", "binding index exceeds device limit", static_cast<u32>(i + 1)));
        }
        if (!IsValidBindingType(entry.type)) {
            SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "unknown binding type");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.BindGroupLayout", "unknown binding type", static_cast<u32>(i + 1)));
        }
        if (entry.count == 0 || entry.visibility == ShaderStage::None ||
            (static_cast<u32>(entry.visibility) & ~static_cast<u32>(validVisibility)) != 0) {
            SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "invalid binding visibility or count");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindGroupLayout", "invalid visibility or array count", static_cast<u32>(i + 1)));
        }
        if (entry.type == BindingType::UniformBuffer && limits.maxUniformBufferBindingSize == 0) {
            SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "uniform buffer bindings are unsupported by limits");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.BindGroupLayout", "uniform buffer binding unsupported", static_cast<u32>(i + 1)));
        }
        if ((entry.type == BindingType::StorageBuffer || entry.type == BindingType::ReadOnlyStorageBuffer) &&
            limits.maxStorageBufferBindingSize == 0) {
            SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "storage buffer bindings are unsupported by limits");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.BindGroupLayout", "storage buffer binding unsupported", static_cast<u32>(i + 1)));
        }
        for (size_t j = 0; j < i; ++j) {
            if (desc.entries[j].binding == entry.binding) {
                SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "duplicate binding slot");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.BindGroupLayout", "duplicate binding slot in bind group layout", static_cast<u32>(i + 1)));
            }
        }
    }
    Array<BindingLayoutEntry> sorted(out.entries.GetAllocator());
    if (!sorted.Reserve(desc.entries.Size())) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BindGroupLayout", "layout entry allocation failed", 0));
    }
    for (size_t i = 0; i < desc.entries.Size(); ++i) {
        BindingLayoutEntry entry = desc.entries[i];
        size_t pos = sorted.Size();
        if (!sorted.TryPushBack(entry)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BindGroupLayout", "layout entry allocation failed", 0));
        }
        while (pos > 0 && sorted.TryGet(pos - 1)->binding > entry.binding) {
            *sorted.TryGet(pos) = *sorted.TryGet(pos - 1);
            --pos;
        }
        *sorted.TryGet(pos) = entry;
    }
    out.group = desc.group;
    out.entries = std::move(sorted);
    out.hash = HashBindGroupLayout(out.group, out.entries.AsSpan());
    if (out.hash == 0) {
        out.hash = 1;
    }
    return Result<void>::Success();
}

Result<void> BuildBackendBindingRemap(const NormalizedBindGroupLayoutDesc& layout, const Limits& limits,
                                      BackendBindingRemap& out, String* outDiagnostic) noexcept {
    if (layout.hash == 0) {
        SetDiagnostic(outDiagnostic, out.bindings.GetAllocator(), "uninitialized bind group layout");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindingRemap", "layout hash is zero", 1));
    }
    if (layout.group >= limits.maxBindGroups || layout.entries.Size() > limits.maxBindingsPerBindGroup) {
        SetDiagnostic(outDiagnostic, out.bindings.GetAllocator(), "bind group layout exceeds device limits");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BindingRemap", "layout exceeds device limits", 1));
    }
    Array<RemapBinding> remapped(out.bindings.GetAllocator());
    if (!remapped.Reserve(layout.entries.Size())) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BindingRemap", "remap allocation failed", 0));
    }
    u32 textureUnit = 0;
    u32 uniformBlock = 0;
    u32 flattened = 0;
    u32 stageTextureUse[3] = {0, 0, 0};
    u32 stageSamplerUse[3] = {0, 0, 0};
    const ShaderStage validVisibility = VisibilityMask();
    for (size_t i = 0; i < layout.entries.Size(); ++i) {
        const BindingLayoutEntry& entry = *layout.entries.TryGet(i);
        if (!IsValidBindingType(entry.type)) {
            SetDiagnostic(outDiagnostic, out.bindings.GetAllocator(), "unknown binding type in layout");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.BindingRemap", "unknown binding type", static_cast<u32>(i + 1)));
        }
        if (entry.count == 0 || entry.visibility == ShaderStage::None ||
            (static_cast<u32>(entry.visibility) & ~static_cast<u32>(validVisibility)) != 0) {
            SetDiagnostic(outDiagnostic, out.bindings.GetAllocator(), "invalid binding visibility or count");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindingRemap", "invalid visibility or array count", static_cast<u32>(i + 1)));
        }
        if (flattened == UINT32_MAX) {
            SetDiagnostic(outDiagnostic, out.bindings.GetAllocator(), "flattened slot overflow");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BindingRemap", "flattened slot overflow", static_cast<u32>(i + 1)));
        }
        RemapBinding remap;
        remap.group = layout.group;
        remap.binding = entry.binding;
        remap.type = entry.type;
        remap.visibility = entry.visibility;
        remap.count = entry.count;
        remap.flattenedSlot = flattened++;
        remap.textureUnit = 0;
        remap.uniformBlock = 0;
        remap.usesTextureUnit = false;
        if (entry.type == BindingType::UniformBuffer) {
            if (entry.count > 65535u || uniformBlock > 65535u - entry.count) {
                SetDiagnostic(outDiagnostic, out.bindings.GetAllocator(), "uniform block slot overflow");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BindingRemap", "uniform block slot overflow", static_cast<u32>(i + 1)));
            }
            remap.uniformBlock = uniformBlock;
            uniformBlock += entry.count;
        } else if (entry.type == BindingType::SampledTexture || entry.type == BindingType::StorageTexture ||
                   entry.type == BindingType::Sampler) {
            remap.usesTextureUnit = true;
            remap.textureUnit = textureUnit;
            // Remap slots identify logical resources. A sampled image and
            // its sampler occupy distinct slots but share one physical unit.
            // Validate actual combinations in ValidatePipelineProgramDesc.
            const u32 units = entry.count;
            u32* stageUse = entry.type == BindingType::Sampler ? stageSamplerUse : stageTextureUse;
            if (entry.count > 65535u || textureUnit > 65535u - units) {
                SetDiagnostic(outDiagnostic, out.bindings.GetAllocator(), "texture unit overflow");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BindingRemap", "texture unit overflow", static_cast<u32>(i + 1)));
            }
            for (u32 stage = 0; stage < 3; ++stage) {
                const ShaderStage stageBit = static_cast<ShaderStage>(1u << stage);
                if (HasStage(entry.visibility, stageBit)) {
                    if (units > limits.maxSampledTexturesPerShaderStage - stageUse[stage]) {
                        SetDiagnostic(outDiagnostic, out.bindings.GetAllocator(),
                                      "sampled texture units exceed per-stage limit");
                        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BindingRemap", "per-stage texture unit limit exceeded", static_cast<u32>(i + 1)));
                    }
                    stageUse[stage] += units;
                }
            }
            textureUnit += units;
        }
        if (!remapped.TryPushBack(remap)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BindingRemap", "remap push failed", 0));
        }
    }
    BackendBindingRemap candidate;
    candidate.layoutHash = layout.hash;
    candidate.group = layout.group;
    candidate.bindings = std::move(remapped);
    candidate.textureUnitsUsed = textureUnit;
    candidate.uniformBlocksUsed = uniformBlock;
    candidate.flattenedSlotsUsed = flattened;
    const Result<void> validation = ValidateBackendBindingRemap(candidate, layout, outDiagnostic);
    if (validation.IsErr()) {
        return validation;
    }
    out = std::move(candidate);
    return Result<void>::Success();
}

Result<void> ValidateBackendBindingRemap(const BackendBindingRemap& remap,
                                         const NormalizedBindGroupLayoutDesc& layout,
                                         String* outDiagnostic) noexcept {
    if (remap.layoutHash == 0 || remap.layoutHash != layout.hash) {
        SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "immutable layout hash mismatch");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::VersionMismatch, "RHI.BindingRemap", "remap layout hash does not match layout", 1));
    }
    if (remap.group != layout.group || remap.bindings.Size() != layout.entries.Size()) {
        SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "remap does not match layout entries");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindingRemap", "remap group or entry count mismatch", 2));
    }
    const ShaderStage validVisibility = VisibilityMask();
    for (size_t i = 0; i < remap.bindings.Size(); ++i) {
        const RemapBinding* binding = remap.bindings.TryGet(i);
        if (binding->group != layout.group) {
            SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "remap binding group mismatch");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindingRemap", "remap binding group does not match layout group", static_cast<u32>(i + 1)));
        }
        if (!IsValidBindingType(binding->type) || binding->count == 0 || binding->visibility == ShaderStage::None ||
            (static_cast<u32>(binding->visibility) & ~static_cast<u32>(validVisibility)) != 0) {
            SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "invalid binding metadata in remap");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindingRemap", "invalid binding type, visibility, or count", static_cast<u32>(i + 1)));
        }
        const bool expectedUsesTextureUnit = binding->type == BindingType::SampledTexture ||
                                             binding->type == BindingType::StorageTexture ||
                                             binding->type == BindingType::Sampler;
        if (binding->usesTextureUnit != expectedUsesTextureUnit) {
            SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "binding texture-unit flag mismatch");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindingRemap", "remap usesTextureUnit disagrees with binding type", static_cast<u32>(i + 1)));
        }
        bool found = false;
        for (size_t j = 0; j < layout.entries.Size(); ++j) {
            const BindingLayoutEntry* entry = layout.entries.TryGet(j);
            if (entry->binding != binding->binding) {
                continue;
            }
            found = true;
            if (entry->type != binding->type || entry->visibility != binding->visibility ||
                entry->count != binding->count) {
                SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "binding type mismatch in remap");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindingRemap", "binding type or visibility mismatch", static_cast<u32>(i + 1)));
            }
            break;
        }
        if (!found) {
            SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "remap binding not present in layout");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.BindingRemap", "remap binding missing from layout", static_cast<u32>(i + 1)));
        }
        for (size_t j = 0; j < i; ++j) {
            const RemapBinding* previous = remap.bindings.TryGet(j);
            if (previous->binding == binding->binding) {
                SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "duplicate binding slot in remap");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.BindingRemap", "duplicate binding slot in remap", static_cast<u32>(i + 1)));
            }
            if (previous->flattenedSlot == binding->flattenedSlot) {
                SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "flattened remap slot conflict");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.BindingRemap", "flattened remap slot conflict", static_cast<u32>(i + 1)));
            }
            if (binding->usesTextureUnit && previous->usesTextureUnit && binding->type == previous->type) {
                const u64 aStart = binding->textureUnit;
                const u64 aEnd = aStart + binding->count;
                const u64 bStart = previous->textureUnit;
                const u64 bEnd = bStart + previous->count;
                if (aStart < bEnd && bStart < aEnd) {
                    SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "texture unit slot conflict");
                    return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.BindingRemap", "texture unit slot conflict", static_cast<u32>(i + 1)));
                }
            }
            if (!binding->usesTextureUnit && !previous->usesTextureUnit &&
                binding->type == BindingType::UniformBuffer && previous->type == BindingType::UniformBuffer) {
                const u64 aStart = binding->uniformBlock;
                const u64 aEnd = aStart + binding->count;
                const u64 bStart = previous->uniformBlock;
                const u64 bEnd = bStart + previous->count;
                if (aStart < bEnd && bStart < aEnd) {
                    SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "uniform block remap conflict");
                    return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.BindingRemap", "uniform block remap conflict", static_cast<u32>(i + 1)));
                }
            }
        }
    }
    return Result<void>::Success();
}

Result<void> NormalizeBindGroupDesc(const BindGroupDesc& desc, const NormalizedBindGroupLayoutDesc& layout,
                                    const Limits& limits, Array<NormalizedBindGroupEntry>& outEntries,
                                    String* outDiagnostic) noexcept {
    if (!desc.layout.IsPackedValid()) {
        SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "bind group layout handle is invalid");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "RHI.BindGroup", "bind group layout handle is invalid", 1));
    }
    if (layout.hash == 0) {
        SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "bind group layout descriptor is uninitialized");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindGroup", "bind group layout descriptor is uninitialized", 1));
    }
    if (desc.entries.Size() > 0 && desc.entries.Data() == nullptr) {
        SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "bind group entries span has null data");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindGroup", "null bind group entries", 2));
    }
    if (desc.entries.Size() != layout.entries.Size()) {
        SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "bind group entry count does not match layout");
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindGroup", "missing or extra bind group entries", 2));
    }
    const u32 layoutEpoch = desc.layout.DeviceEpoch();
    Array<NormalizedBindGroupEntry> normalized(outEntries.GetAllocator());
    if (!normalized.Reserve(layout.entries.Size())) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BindGroup", "entry allocation failed", 0));
    }
    for (size_t i = 0; i < desc.entries.Size(); ++i) {
        const BindGroupEntry& entry = desc.entries[i];
        for (size_t j = 0; j < i; ++j) {
            if (desc.entries[j].binding == entry.binding) {
                SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "duplicate bind group entry binding");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::AlreadyExists, "RHI.BindGroup", "duplicate bind group entry", static_cast<u32>(i + 1)));
            }
        }
        const BindingLayoutEntry* layoutEntry = nullptr;
        for (size_t j = 0; j < layout.entries.Size(); ++j) {
            if (layout.entries.TryGet(j)->binding == entry.binding) {
                layoutEntry = layout.entries.TryGet(j);
                break;
            }
        }
        if (layoutEntry == nullptr) {
            SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "bind group entry has no layout slot");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::NotFound, "RHI.BindGroup", "bind group entry not declared by layout", static_cast<u32>(i + 1)));
        }
        bool kindMatches = false;
        switch (layoutEntry->type) {
            case BindingType::UniformBuffer:
            case BindingType::StorageBuffer:
            case BindingType::ReadOnlyStorageBuffer:
                kindMatches = entry.resource.kind == BindGroupResource::Kind::Buffer;
                break;
            case BindingType::SampledTexture:
            case BindingType::StorageTexture:
                kindMatches = entry.resource.kind == BindGroupResource::Kind::TextureView;
                break;
            case BindingType::Sampler:
                kindMatches = entry.resource.kind == BindGroupResource::Kind::Sampler;
                break;
        }
        if (!kindMatches) {
            SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "binding type mismatch");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindGroup", "binding type mismatch between resource and layout", static_cast<u32>(i + 1)));
        }
        if (!IsValidPackedHandleRaw(entry.resource.handle)) {
            SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "bind group resource handle is invalid");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidHandle, "RHI.BindGroup", "bind group resource handle is invalid", static_cast<u32>(i + 1)));
        }
        if (UnpackHandleEpoch(entry.resource.handle) != layoutEpoch) {
            SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "bind group resource belongs to another device epoch");
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::CrossContext, "RHI.BindGroup", "bind group resource cross-device epoch mismatch", static_cast<u32>(i + 1)));
        }
        if (layoutEntry->type == BindingType::UniformBuffer ||
            layoutEntry->type == BindingType::StorageBuffer ||
            layoutEntry->type == BindingType::ReadOnlyStorageBuffer) {
            const bool isUniform = layoutEntry->type == BindingType::UniformBuffer;
            const u64 maxSize = isUniform ? limits.maxUniformBufferBindingSize : limits.maxStorageBufferBindingSize;
            if (maxSize == 0) {
                SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "buffer binding unsupported by device limits");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.BindGroup", "buffer binding unsupported by device limits", static_cast<u32>(i + 1)));
            }
            if (entry.resource.size == 0) {
                SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "buffer binding size is zero");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BindGroup", "buffer binding size must be non-zero", static_cast<u32>(i + 1)));
            }
            const u32 minAlign = isUniform ? limits.minUniformBufferOffsetAlignment
                                           : limits.minStorageBufferOffsetAlignment;
            if (minAlign == 0 || (entry.resource.offset % minAlign) != 0) {
                SetDiagnostic(outDiagnostic, outEntries.GetAllocator(),
                              isUniform ? "uniform binding offset misaligned" : "storage binding offset misaligned");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(
                        ErrorCode::InvalidAlignment, "RHI.BindGroup",
                        isUniform ? "uniform buffer binding offset misaligned"
                                  : "storage buffer binding offset misaligned",
                        static_cast<u32>(i + 1)));
            }
            if (limits.maxBufferSize == 0 || entry.resource.offset >= limits.maxBufferSize ||
                (entry.resource.size != UINT64_MAX &&
                 (entry.resource.size > maxSize || entry.resource.size > limits.maxBufferSize ||
                  entry.resource.offset > limits.maxBufferSize - entry.resource.size))) {
                SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "buffer binding range exceeds limit");
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BindGroup", "buffer binding range exceeds device limit", static_cast<u32>(i + 1)));
            }
        }
        NormalizedBindGroupEntry normalizedEntry;
        normalizedEntry.binding = entry.binding;
        normalizedEntry.resource = entry.resource;
        size_t pos = normalized.Size();
        if (!normalized.TryPushBack(normalizedEntry)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BindGroup", "entry push failed", 0));
        }
        while (pos > 0 && normalized.TryGet(pos - 1)->binding > normalizedEntry.binding) {
            *normalized.TryGet(pos) = *normalized.TryGet(pos - 1);
            --pos;
        }
        *normalized.TryGet(pos) = normalizedEntry;
    }
    outEntries = std::move(normalized);
    return Result<void>::Success();
}

} // namespace nova::rhi
