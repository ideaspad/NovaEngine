#include "material_slots2d.hpp"

#include <cstring>

#include "hash/hash.hpp"

namespace nova::render {

namespace {

[[nodiscard]] Error MakeMaterialSlotError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.MaterialSlotTable2D"), StringView(message), position};
}

[[nodiscard]] uint64_t HashCustomMaterialDesc(const CustomMaterialDesc2D& desc) noexcept {
    const uint64_t header[6] = {
        desc.deviceEpoch,
        desc.pipeline.value,
        desc.layout.value,
        desc.bindGroup.value,
        (static_cast<uint64_t>(desc.bindGroupSlot) << 32u) | (static_cast<uint64_t>(desc.fixedTextureCount) << 8u) |
            static_cast<uint64_t>(desc.blendMode),
        desc.constantBytes.Size(),
    };
    uint64_t h = Hash64(header, sizeof(header), UINT64_C(0x4D415432));
    for (uint32_t i = 0; i < desc.fixedTextureCount; ++i) {
        const CustomMaterialTextureBinding2D& t = desc.fixedTextures[i];
        const uint64_t texWords[5] = {
            t.texture.value,
            t.view.value,
            t.sampler.value,
            t.resourceGeneration,
            t.binding,
        };
        h = Hash64(texWords, sizeof(texWords), h);
    }
    if (!desc.constantBytes.IsEmpty()) {
        h = Hash64(desc.constantBytes.Data(), desc.constantBytes.Size(), h);
    }
    return h;
}

} // namespace

bool MaterialSlotEntry2D::Matches(const CustomMaterialDesc2D& desc) const noexcept {
    if (deviceEpoch != desc.deviceEpoch || pipeline != desc.pipeline || layout != desc.layout ||
        bindGroup != desc.bindGroup || bindGroupSlot != desc.bindGroupSlot || blendMode != desc.blendMode ||
        fixedTextureCount != desc.fixedTextureCount || constantByteCount != desc.constantBytes.Size()) {
        return false;
    }
    for (uint32_t i = 0; i < fixedTextureCount; ++i) {
        if (fixedTextures[i] != desc.fixedTextures[i]) {
            return false;
        }
    }
    if (constantByteCount > 0u &&
        std::memcmp(constantBytes.Data(), desc.constantBytes.Data(), constantByteCount) != 0) {
        return false;
    }
    return true;
}

Result<void> MaterialSlotTable2D::Initialize(AllocatorContext allocator, size_t maxSlots) noexcept {
    if (!allocator.IsValid() || maxSlots == 0u) {
        return MakeMaterialSlotError(ErrorCode::InvalidArgument, "valid allocator and positive maxSlots required", 1u);
    }
    m_entries = Array<MaterialSlotEntry2D>(allocator);
    if (!m_entries.Reserve(maxSlots)) {
        return MakeMaterialSlotError(ErrorCode::OutOfMemory, "MaterialSlotTable2D reserve failed", 2u);
    }
    m_capacity = maxSlots;
    m_nextId = 1u;
    m_initialized = true;
    return Result<void>::Success();
}

void MaterialSlotTable2D::Reset() noexcept { m_entries.Clear(); }

void MaterialSlotTable2D::InvalidateEpoch(uint32_t deviceEpoch) noexcept {
    for (size_t i = m_entries.Size(); i > 0u; --i) {
        if (m_entries.TryGet(i - 1u)->deviceEpoch == deviceEpoch) {
            SwapRemoveResult moved{};
            (void)m_entries.TrySwapRemove(i - 1u, moved);
        }
    }
}

Result<uint32_t> MaterialSlotTable2D::RegisterOrFind(const CustomMaterialDesc2D& desc) noexcept {
    if (!m_initialized) {
        return MakeMaterialSlotError(ErrorCode::InvalidState, "MaterialSlotTable2D not initialized", 1u);
    }
    if (!desc.pipeline.IsValid() || !IsValidBlendMode2D(static_cast<uint8_t>(desc.blendMode))) {
        return MakeMaterialSlotError(ErrorCode::InvalidArgument, "invalid custom material pipeline or blend mode", 2u);
    }
    if (desc.fixedTextureCount > kMaxCustomMaterialTextures) {
        return MakeMaterialSlotError(ErrorCode::InvalidArgument, "fixedTextureCount exceeds kMaxCustomMaterialTextures",
                                     3u);
    }
    if (desc.constantBytes.Size() > kMaxCustomMaterialConstantBytes ||
        (!desc.constantBytes.IsEmpty() && desc.constantBytes.Data() == nullptr)) {
        return MakeMaterialSlotError(ErrorCode::InvalidArgument, "invalid custom material constant byte range", 4u);
    }
    const uint32_t effectiveEpoch = desc.deviceEpoch != 0u ? desc.deviceEpoch : desc.pipeline.DeviceEpoch();
    CustomMaterialDesc2D normalized = desc;
    normalized.deviceEpoch = effectiveEpoch;
    if (effectiveEpoch != 0u) {
        if (normalized.pipeline.DeviceEpoch() != 0u && normalized.pipeline.DeviceEpoch() != effectiveEpoch) {
            return MakeMaterialSlotError(ErrorCode::CrossContext, "custom material pipeline epoch mismatch", 5u);
        }
        if (normalized.bindGroup.IsValid() && normalized.bindGroup.DeviceEpoch() != effectiveEpoch) {
            return MakeMaterialSlotError(ErrorCode::CrossContext, "custom material bindGroup epoch mismatch", 6u);
        }
        for (uint32_t i = 0; i < normalized.fixedTextureCount; ++i) {
            const CustomMaterialTextureBinding2D& t = normalized.fixedTextures[i];
            if ((t.texture.IsValid() && t.texture.DeviceEpoch() != effectiveEpoch) ||
                (t.view.IsValid() && t.view.DeviceEpoch() != effectiveEpoch) ||
                (t.sampler.IsValid() && t.sampler.DeviceEpoch() != effectiveEpoch)) {
                return MakeMaterialSlotError(ErrorCode::CrossContext, "custom material texture binding epoch mismatch",
                                             7u + i);
            }
        }
    }

    const uint64_t hash = HashCustomMaterialDesc(normalized);
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const MaterialSlotEntry2D& existing = *m_entries.TryGet(i);
        // Hash accelerates rejection; full structural equality decides identity.
        if (existing.contentHash == hash && existing.Matches(normalized)) {
            return existing.materialBindingId;
        }
    }

    if (m_entries.Size() >= m_capacity) {
        return MakeMaterialSlotError(ErrorCode::OutOfCapacity, "MaterialSlotTable2D capacity exhausted", 20u);
    }
    if (m_nextId == 0u) {
        return MakeMaterialSlotError(ErrorCode::OutOfCapacity, "MaterialSlotTable2D ID space exhausted", 21u);
    }

    MaterialSlotEntry2D entry{};
    entry.materialBindingId = m_nextId++;
    entry.deviceEpoch = normalized.deviceEpoch;
    entry.pipeline = normalized.pipeline;
    entry.layout = normalized.layout;
    entry.bindGroup = normalized.bindGroup;
    entry.bindGroupSlot = normalized.bindGroupSlot;
    entry.fixedTextureCount = normalized.fixedTextureCount;
    for (uint32_t i = 0; i < normalized.fixedTextureCount; ++i) {
        entry.fixedTextures[i] = normalized.fixedTextures[i];
    }
    entry.constantByteCount = static_cast<uint32_t>(normalized.constantBytes.Size());
    if (entry.constantByteCount > 0u) {
        std::memcpy(entry.constantBytes.Data(), normalized.constantBytes.Data(), entry.constantByteCount);
    }
    entry.blendMode = normalized.blendMode;
    entry.contentHash = hash;
    (void)m_entries.TryPushBack(entry);
    return entry.materialBindingId;
}

Result<void> MaterialSlotTable2D::Unregister(uint32_t materialBindingId) noexcept {
    if (!m_initialized) {
        return MakeMaterialSlotError(ErrorCode::InvalidState, "MaterialSlotTable2D not initialized", 1u);
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        if (m_entries.TryGet(i)->materialBindingId == materialBindingId) {
            SwapRemoveResult moved{};
            (void)m_entries.TrySwapRemove(i, moved);
            return Result<void>::Success();
        }
    }
    return MakeMaterialSlotError(ErrorCode::NotFound, "material binding ID not found", materialBindingId);
}

const MaterialSlotEntry2D* MaterialSlotTable2D::Find(uint32_t materialBindingId,
                                                     uint32_t expectedEpoch) const noexcept {
    if (!m_initialized || materialBindingId == 0u) {
        return nullptr;
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const MaterialSlotEntry2D* e = m_entries.TryGet(i);
        if (e->materialBindingId == materialBindingId) {
            if (expectedEpoch != 0u && e->deviceEpoch != 0u && e->deviceEpoch != expectedEpoch) {
                return nullptr;
            }
            return e;
        }
    }
    return nullptr;
}

uint32_t MaterialSlotTable2D::ReservedMaterialTexturesFor(uint32_t materialBindingId) const noexcept {
    const MaterialSlotEntry2D* entry = Find(materialBindingId);
    return entry != nullptr ? entry->fixedTextureCount : 0u;
}

uint32_t MaterialSlotTable2D::MaxReservedMaterialTextures() const noexcept {
    uint32_t maxCount = 0u;
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const uint32_t n = m_entries.TryGet(i)->fixedTextureCount;
        if (n > maxCount) {
            maxCount = n;
        }
    }
    return maxCount;
}

} // namespace nova::render
