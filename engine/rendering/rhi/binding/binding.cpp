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
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BindGroupLayout"),
                                           StringView("bind group index exceeds maxBindGroups"), 1});
    }
    if (desc.entries.Size() > limits.maxBindingsPerBindGroup) {
        SetDiagnostic(outDiagnostic, out.entries.GetAllocator(),
                      "bind group layout entry count exceeds maxBindingsPerBindGroup");
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BindGroupLayout"),
                                           StringView("too many bind group layout entries"), 2});
    }
    const ShaderStage validVisibility = VisibilityMask();
    for (size_t i = 0; i < desc.entries.Size(); ++i) {
        const BindingLayoutEntry& entry = desc.entries[i];
        if (entry.binding >= limits.maxBindingsPerBindGroup) {
            SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "binding index exceeds maxBindingsPerBindGroup");
            return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.BindGroupLayout"),
                                               StringView("binding index exceeds device limit"),
                                               static_cast<u32>(i + 1)});
        }
        if (!IsValidBindingType(entry.type)) {
            SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "unknown binding type");
            return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.BindGroupLayout"),
                                               StringView("unknown binding type"), static_cast<u32>(i + 1)});
        }
        if (entry.count == 0 || entry.visibility == ShaderStage::None ||
            (static_cast<u32>(entry.visibility) & ~static_cast<u32>(validVisibility)) != 0) {
            SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "invalid binding visibility or count");
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BindGroupLayout"),
                                               StringView("invalid visibility or array count"),
                                               static_cast<u32>(i + 1)});
        }
        if ((entry.type == BindingType::StorageBuffer || entry.type == BindingType::ReadOnlyStorageBuffer ||
             entry.type == BindingType::StorageTexture) &&
            limits.maxStorageBufferBindingSize == 0 &&
            entry.type != BindingType::StorageTexture) {
            SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "storage buffer bindings are unsupported by limits");
            return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("RHI.BindGroupLayout"),
                                               StringView("storage buffer binding unsupported"), static_cast<u32>(i + 1)});
        }
        for (size_t j = 0; j < i; ++j) {
            if (desc.entries[j].binding == entry.binding) {
                SetDiagnostic(outDiagnostic, out.entries.GetAllocator(), "duplicate binding slot");
                return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.BindGroupLayout"),
                                                   StringView("duplicate binding slot in bind group layout"),
                                                   static_cast<u32>(i + 1)});
            }
        }
    }
    Array<BindingLayoutEntry> sorted(out.entries.GetAllocator());
    if (!sorted.Reserve(desc.entries.Size())) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BindGroupLayout"),
                                           StringView("layout entry allocation failed"), 0});
    }
    for (size_t i = 0; i < desc.entries.Size(); ++i) {
        BindingLayoutEntry entry = desc.entries[i];
        size_t pos = sorted.Size();
        if (!sorted.TryPushBack(entry)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BindGroupLayout"),
                                               StringView("layout entry allocation failed"), 0});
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
    Array<RemapBinding> remapped(out.bindings.GetAllocator());
    if (!remapped.Reserve(layout.entries.Size())) {
        return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BindingRemap"),
                                           StringView("remap allocation failed"), 0});
    }
    u32 textureUnit = 0;
    u32 uniformBlock = 0;
    u32 flattened = 0;
    u32 stageTextureUse[3] = {0, 0, 0};
    u32 stageSamplerUse[3] = {0, 0, 0};
    for (size_t i = 0; i < layout.entries.Size(); ++i) {
        const BindingLayoutEntry& entry = *layout.entries.TryGet(i);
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
            remap.uniformBlock = uniformBlock++;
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
                return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.BindingRemap"),
                                                   StringView("texture unit overflow"), static_cast<u32>(i + 1)});
            }
            for (u32 stage = 0; stage < 3; ++stage) {
                const ShaderStage stageBit = static_cast<ShaderStage>(1u << stage);
                if (HasStage(entry.visibility, stageBit)) {
                    if (units > limits.maxSampledTexturesPerShaderStage - stageUse[stage]) {
                        SetDiagnostic(outDiagnostic, out.bindings.GetAllocator(),
                                      "sampled texture units exceed per-stage limit");
                        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.BindingRemap"),
                                                           StringView("per-stage texture unit limit exceeded"),
                                                           static_cast<u32>(i + 1)});
                    }
                    stageUse[stage] += units;
                }
            }
            textureUnit += units;
        }
        if (!remapped.TryPushBack(remap)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BindingRemap"),
                                               StringView("remap push failed"), 0});
        }
    }
    out.layoutHash = layout.hash;
    out.group = layout.group;
    out.bindings = std::move(remapped);
    out.textureUnitsUsed = textureUnit;
    out.uniformBlocksUsed = uniformBlock;
    out.flattenedSlotsUsed = flattened;
    const Result<void> validation = ValidateBackendBindingRemap(out, layout, outDiagnostic);
    if (validation.IsErr()) {
        return validation;
    }
    return Result<void>::Success();
}

Result<void> ValidateBackendBindingRemap(const BackendBindingRemap& remap,
                                         const NormalizedBindGroupLayoutDesc& layout,
                                         String* outDiagnostic) noexcept {
    if (remap.layoutHash == 0 || remap.layoutHash != layout.hash) {
        SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "immutable layout hash mismatch");
        return Result<void>::Failure(Error{ErrorCode::VersionMismatch, StringView("RHI.BindingRemap"),
                                           StringView("remap layout hash does not match layout"), 1});
    }
    if (remap.group != layout.group || remap.bindings.Size() != layout.entries.Size()) {
        SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "remap does not match layout entries");
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BindingRemap"),
                                           StringView("remap group or entry count mismatch"), 2});
    }
    for (size_t i = 0; i < remap.bindings.Size(); ++i) {
        const RemapBinding* binding = remap.bindings.TryGet(i);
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
                return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BindingRemap"),
                                                   StringView("binding type or visibility mismatch"),
                                                   static_cast<u32>(i + 1)});
            }
            break;
        }
        if (!found) {
            SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "remap binding not present in layout");
            return Result<void>::Failure(Error{ErrorCode::NotFound, StringView("RHI.BindingRemap"),
                                               StringView("remap binding missing from layout"),
                                               static_cast<u32>(i + 1)});
        }
        for (size_t j = 0; j < i; ++j) {
            const RemapBinding* previous = remap.bindings.TryGet(j);
            if (previous->flattenedSlot == binding->flattenedSlot) {
                SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "flattened remap slot conflict");
                return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.BindingRemap"),
                                                   StringView("flattened remap slot conflict"),
                                                   static_cast<u32>(i + 1)});
            }
            if (binding->usesTextureUnit && previous->usesTextureUnit && binding->type == previous->type) {
                const u64 aStart = binding->textureUnit;
                const u64 aEnd = aStart + (binding->count == 0 ? 1u : binding->count);
                const u64 bStart = previous->textureUnit;
                const u64 bEnd = bStart + (previous->count == 0 ? 1u : previous->count);
                if (aStart < bEnd && bStart < aEnd) {
                    SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "texture unit slot conflict");
                    return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.BindingRemap"),
                                                       StringView("texture unit slot conflict"),
                                                       static_cast<u32>(i + 1)});
                }
            }
            if (!binding->usesTextureUnit && !previous->usesTextureUnit &&
                binding->type == BindingType::UniformBuffer && previous->type == BindingType::UniformBuffer) {
                const u64 aStart = binding->uniformBlock;
                const u64 aEnd = aStart + (binding->count == 0 ? 1u : binding->count);
                const u64 bStart = previous->uniformBlock;
                const u64 bEnd = bStart + (previous->count == 0 ? 1u : previous->count);
                if (aStart < bEnd && bStart < aEnd) {
                    SetDiagnostic(outDiagnostic, remap.bindings.GetAllocator(), "uniform block remap conflict");
                    return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.BindingRemap"),
                                                       StringView("uniform block remap conflict"),
                                                       static_cast<u32>(i + 1)});
                }
            }
        }
    }
    return Result<void>::Success();
}

Result<void> NormalizeBindGroupDesc(const BindGroupDesc& desc, const NormalizedBindGroupLayoutDesc& layout,
                                    const Limits& limits, Array<NormalizedBindGroupEntry>& outEntries,
                                    String* outDiagnostic) noexcept {
    if (desc.layout.value == 0) {
        return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("RHI.BindGroup"),
                                           StringView("bind group layout handle is invalid"), 1});
    }
    if (desc.entries.Size() != layout.entries.Size()) {
        SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "bind group entry count does not match layout");
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BindGroup"),
                                           StringView("missing or extra bind group entries"), 2});
    }
    Array<NormalizedBindGroupEntry> normalized(outEntries.GetAllocator());
    if (!normalized.Reserve(layout.entries.Size())) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("RHI.BindGroup"), StringView("entry allocation failed"), 0});
    }
    for (size_t i = 0; i < desc.entries.Size(); ++i) {
        const BindGroupEntry& entry = desc.entries[i];
        for (size_t j = 0; j < i; ++j) {
            if (desc.entries[j].binding == entry.binding) {
                SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "duplicate bind group entry binding");
                return Result<void>::Failure(Error{ErrorCode::AlreadyExists, StringView("RHI.BindGroup"),
                                                   StringView("duplicate bind group entry"),
                                                   static_cast<u32>(i + 1)});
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
            return Result<void>::Failure(Error{ErrorCode::NotFound, StringView("RHI.BindGroup"),
                                               StringView("bind group entry not declared by layout"),
                                               static_cast<u32>(i + 1)});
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
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("RHI.BindGroup"),
                                               StringView("binding type mismatch between resource and layout"),
                                               static_cast<u32>(i + 1)});
        }
        if (entry.resource.handle == 0) {
            SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "bind group resource handle is invalid");
            return Result<void>::Failure(Error{ErrorCode::InvalidHandle, StringView("RHI.BindGroup"),
                                               StringView("bind group resource handle is invalid"),
                                               static_cast<u32>(i + 1)});
        }
        if (layoutEntry->type == BindingType::UniformBuffer ||
            layoutEntry->type == BindingType::StorageBuffer ||
            layoutEntry->type == BindingType::ReadOnlyStorageBuffer) {
            const u64 maxSize = layoutEntry->type == BindingType::UniformBuffer ? limits.maxUniformBufferBindingSize
                                                                               : limits.maxStorageBufferBindingSize;
            if (entry.resource.offset > maxSize ||
                (entry.resource.size != UINT64_MAX &&
                 (entry.resource.size > maxSize || entry.resource.offset > maxSize - entry.resource.size))) {
                SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "buffer binding range exceeds limit");
                return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("RHI.BindGroup"),
                                                   StringView("buffer binding range exceeds device limit"),
                                                   static_cast<u32>(i + 1)});
            }
            if (layoutEntry->type == BindingType::UniformBuffer &&
                (limits.minUniformBufferOffsetAlignment == 0 ||
                 (entry.resource.offset % limits.minUniformBufferOffsetAlignment) != 0)) {
                SetDiagnostic(outDiagnostic, outEntries.GetAllocator(), "uniform binding offset misaligned");
                return Result<void>::Failure(Error{ErrorCode::InvalidAlignment, StringView("RHI.BindGroup"),
                                                   StringView("uniform buffer binding offset misaligned"),
                                                   static_cast<u32>(i + 1)});
            }
        }
        NormalizedBindGroupEntry normalizedEntry;
        normalizedEntry.binding = entry.binding;
        normalizedEntry.resource = entry.resource;
        if (!normalized.TryPushBack(normalizedEntry)) {
            return Result<void>::Failure(Error{ErrorCode::OutOfMemory, StringView("RHI.BindGroup"),
                                               StringView("entry push failed"), 0});
        }
    }
    outEntries = std::move(normalized);
    return Result<void>::Success();
}

} // namespace nova::rhi
