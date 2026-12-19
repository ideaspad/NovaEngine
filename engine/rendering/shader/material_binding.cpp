#include "shader/material_binding.hpp"

#include "memory/capacity.hpp"
#include "shader/sorted_index.hpp"

#include <string.h>
#include <utility>

namespace nova::shader {

namespace {

inline constexpr BlendPresetSpec kBlendPresetTable[6] = {
    {
        BlendPreset::Opaque,
        "Opaque",
        {false,
         {rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendOp::Add},
         {rhi::BlendFactor::One, rhi::BlendFactor::Zero, rhi::BlendOp::Add}},
        false,
        false,
    },
    {
        BlendPreset::Alpha,
        "Alpha",
        {true,
         {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add},
         {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add}},
        false,
        false,
    },
    {
        BlendPreset::Premul,
        "Premul",
        {true,
         {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add},
         {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add}},
        true,
        false,
    },
    {
        BlendPreset::Additive,
        "Additive",
        {true,
         {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::One, rhi::BlendOp::Add},
         {rhi::BlendFactor::One, rhi::BlendFactor::One, rhi::BlendOp::Add}},
        false,
        false,
    },
    {
        BlendPreset::Multiply,
        "Multiply",
        {true,
         {rhi::BlendFactor::DstColor, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add},
         {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add}},
        true,
        false,
    },
    {
        BlendPreset::Screen,
        "Screen",
        {true,
         {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcColor, rhi::BlendOp::Add},
         {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add}},
        true,
        false,
    },
};

template <typename T>
[[nodiscard]] bool GrowBindingArray(Array<T>& arr, size_t extra = 1u) noexcept {
    size_t needed = 0;
    if (!CheckAddSize(arr.Size(), extra, needed)) return false;
    if (needed <= arr.Capacity()) return true;
    size_t nextCap = arr.Capacity() == 0 ? 16u : arr.Capacity();
    while (nextCap < needed) {
        size_t doubled = 0;
        if (!CheckAddSize(nextCap, nextCap, doubled)) {
            nextCap = needed;
            break;
        }
        nextCap = doubled;
    }
    return arr.Reserve(nextCap);
}

void HashU32(Sha256Hasher& h, uint32_t v) noexcept {
    const uint8_t b[4] = {
        static_cast<uint8_t>(v & 0xFFu),
        static_cast<uint8_t>((v >> 8u) & 0xFFu),
        static_cast<uint8_t>((v >> 16u) & 0xFFu),
        static_cast<uint8_t>((v >> 24u) & 0xFFu),
    };
    h.Update(b, sizeof(b));
}

void HashU64(Sha256Hasher& h, uint64_t v) noexcept {
    HashU32(h, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    HashU32(h, static_cast<uint32_t>((v >> 32u) & 0xFFFFFFFFu));
}

void HashString(Sha256Hasher& h, StringView s) noexcept {
    HashU64(h, static_cast<uint64_t>(s.Size()));
    if (!s.IsEmpty()) {
        h.Update(s.Data(), s.Size());
    }
}

[[nodiscard]] Digest32 ComputeSnapshotDigest(const MaterialBindingSnapshot& snap) noexcept {
    Sha256Hasher h;
    h.Update(StringView("NVMBIND1"));
    HashU32(h, snap.deviceEpoch);
    HashU32(h, snap.lease.id);
    HashU32(h, snap.lease.generation);
    HashString(h, snap.materialId.View());
    HashString(h, snap.passId.View());
    HashU64(h, snap.pipelineLayout.value);
    HashU64(h, static_cast<uint64_t>(snap.constantBytes.Size()));
    if (!snap.constantBytes.IsEmpty()) {
        h.Update(snap.constantBytes.Data(), snap.constantBytes.Size());
    }
    HashU64(h, static_cast<uint64_t>(snap.textures.Size()));
    for (size_t i = 0; i < snap.textures.Size(); ++i) {
        const BoundTextureSlot& t = snap.textures[i];
        HashU32(h, t.group);
        HashU32(h, t.binding);
        HashU64(h, t.view.value);
        HashU64(h, t.sourceVersion);
    }
    HashU64(h, static_cast<uint64_t>(snap.samplers.Size()));
    for (size_t i = 0; i < snap.samplers.Size(); ++i) {
        const BoundSamplerSlot& s = snap.samplers[i];
        HashU32(h, s.group);
        HashU32(h, s.binding);
        HashU64(h, s.sampler.value);
    }
    return h.Finalize();
}

[[nodiscard]] bool SnapshotsContentEqual(const MaterialBindingSnapshot& a,
                                         const MaterialBindingSnapshot& b) noexcept {
    if (a.deviceEpoch != b.deviceEpoch || a.lease != b.lease || a.pipelineLayout != b.pipelineLayout ||
        a.materialId.View() != b.materialId.View() || a.passId.View() != b.passId.View() ||
        a.constantBytes.Size() != b.constantBytes.Size() ||
        a.textures.Size() != b.textures.Size() || a.samplers.Size() != b.samplers.Size()) {
        return false;
    }
    if (!a.constantBytes.IsEmpty() &&
        memcmp(a.constantBytes.Data(), b.constantBytes.Data(), a.constantBytes.Size()) != 0) {
        return false;
    }
    for (size_t i = 0; i < a.textures.Size(); ++i) {
        if (a.textures[i].group != b.textures[i].group || a.textures[i].binding != b.textures[i].binding ||
            a.textures[i].view != b.textures[i].view || a.textures[i].sourceVersion != b.textures[i].sourceVersion) {
            return false;
        }
    }
    for (size_t i = 0; i < a.samplers.Size(); ++i) {
        if (a.samplers[i].group != b.samplers[i].group || a.samplers[i].binding != b.samplers[i].binding ||
            a.samplers[i].sampler != b.samplers[i].sampler) {
            return false;
        }
    }
    return true;
}

} // namespace

const BlendPresetSpec& GetBlendPresetSpec(BlendPreset preset) noexcept {
    const size_t idx = static_cast<size_t>(preset);
    return idx < 6u ? kBlendPresetTable[idx] : kBlendPresetTable[0];
}

const char* BlendPresetName(BlendPreset preset) noexcept {
    return GetBlendPresetSpec(preset).name;
}

rhi::ColorTargetState MakeColorTargetState(rhi::Format format, BlendPreset preset, uint8_t writeMask) noexcept {
    rhi::ColorTargetState ct{};
    ct.format = format;
    ct.blend = GetBlendPresetSpec(preset).blend;
    ct.writeMask = static_cast<uint8_t>(writeMask & 0x0Fu);
    return ct;
}

// ---------------------------------------------------------------------------
// LeaseRegistry
// ---------------------------------------------------------------------------

Result<void> LeaseRegistry::Initialize(AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Shader.Lease"),
                                           StringView("invalid allocator"), 0});
    }
    Reset();
    m_allocator = allocator;
    m_slots = Array<LeaseSlot>(allocator);
    m_nextId = 1u;
    m_activeCount = 0;
    m_initialized = true;
    return Result<void>::Success();
}

void LeaseRegistry::Reset() noexcept {
    m_slots.Reset();
    m_allocator = AllocatorContext{};
    m_nextId = 1u;
    // A token from before Reset must not authorize a later mount in the same epoch.
    m_activeCount = 0;
    m_initialized = false;
}

Result<PackageLeaseToken> LeaseRegistry::AcquireLease(uint32_t deviceEpoch,
                                                      const Digest32& packageDigest) noexcept {
    if (!m_initialized || deviceEpoch == 0u) {
        return Result<PackageLeaseToken>::Failure(Error{ErrorCode::InvalidState, StringView("Shader.Lease"),
                                                        StringView("lease registry not initialized or invalid epoch"), 0});
    }
    if (m_nextId == UINT32_MAX || m_nextGeneration == UINT32_MAX) {
        return Result<PackageLeaseToken>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Shader.Lease"),
                                                        StringView("lease generation exhausted"), 1});
    }
    LeaseSlot slot{};
    slot.id = m_nextId++;
    slot.generation = m_nextGeneration++;
    slot.deviceEpoch = deviceEpoch;
    slot.packageDigest = packageDigest;
    slot.active = true;

    // Reuse an inactive slot record while preserving strict monotonic (id, generation).
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        if (!m_slots[i].active) {
            m_slots.Data()[i] = slot;
            ++m_activeCount;
            return Result<PackageLeaseToken>::Success(PackageLeaseToken{slot.id, slot.generation});
        }
    }
    if (!GrowBindingArray(m_slots) || !m_slots.TryPushBack(slot)) {
        return Result<PackageLeaseToken>::Failure(Error{ErrorCode::OutOfMemory, StringView("Shader.Lease"),
                                                        StringView("lease slot allocation failed"), 2});
    }
    ++m_activeCount;
    return Result<PackageLeaseToken>::Success(PackageLeaseToken{slot.id, slot.generation});
}

Result<void> LeaseRegistry::ReleaseLease(PackageLeaseToken token) noexcept {
    if (!m_initialized || !token.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Shader.Lease"),
                                           StringView("invalid lease token"), 0});
    }
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        LeaseSlot& s = m_slots.Data()[i];
        if (s.active && s.id == token.id && s.generation == token.generation) {
            s.active = false;
            --m_activeCount;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(Error{ErrorCode::NotFound, StringView("Shader.Lease"),
                                       StringView("lease already expired or unknown"), 1});
}

void LeaseRegistry::InvalidateOlderEpochs(uint32_t currentDeviceEpoch) noexcept {
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        LeaseSlot& s = m_slots.Data()[i];
        if (s.active && s.deviceEpoch != currentDeviceEpoch) {
            s.active = false;
            --m_activeCount;
        }
    }
}

bool LeaseRegistry::IsLive(PackageLeaseToken token, uint32_t currentDeviceEpoch) const noexcept {
    if (!m_initialized || !token.IsValid() || currentDeviceEpoch == 0u) {
        return false;
    }
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        const LeaseSlot& s = m_slots[i];
        if (s.active && s.id == token.id && s.generation == token.generation) {
            return s.deviceEpoch == currentDeviceEpoch;
        }
    }
    return false;
}

bool LeaseRegistry::IsLiveForPackage(PackageLeaseToken token, uint32_t currentDeviceEpoch,
                                     const Digest32& packageDigest) const noexcept {
    for (size_t i = 0; i < m_slots.Size(); ++i) {
        const LeaseSlot& slot = m_slots[i];
        if (slot.active && slot.id == token.id && slot.generation == token.generation) {
            return slot.deviceEpoch == currentDeviceEpoch && slot.packageDigest == packageDigest;
        }
    }
    return false;
}

// ---------------------------------------------------------------------------
// MaterialBindingCache
// ---------------------------------------------------------------------------

Result<void> MaterialBindingCache::Initialize(AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Shader.MaterialBinding"),
                                           StringView("invalid allocator"), 0});
    }
    Reset();
    m_allocator = allocator;
    m_entries = Array<MaterialBindingSnapshot>(allocator);
    m_nextBindingId = 1u;
    m_stats = {};
    m_initialized = true;
    return Result<void>::Success();
}

void MaterialBindingCache::Reset() noexcept {
    m_entries.Reset();
    m_allocator = AllocatorContext{};
    m_nextBindingId = 1u;
    m_stats = {};
    m_initialized = false;
}

Result<uint64_t> MaterialBindingCache::AcquireSnapshot(const MaterialBindingSnapshotDesc& desc,
                                                       uint32_t currentDeviceEpoch,
                                                       const LeaseRegistry* leases) noexcept {
    return AcquireInternal(desc, currentDeviceEpoch, nullptr, leases);
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
Result<uint64_t> MaterialBindingCache::AcquireSnapshotWithDigestForTest(
        const MaterialBindingSnapshotDesc& desc,
        uint32_t currentDeviceEpoch,
        const Digest32& forcedDigest,
        const LeaseRegistry* leases) noexcept {
    return AcquireInternal(desc, currentDeviceEpoch, &forcedDigest, leases);
}
#endif

Result<uint64_t> MaterialBindingCache::AcquireInternal(const MaterialBindingSnapshotDesc& desc,
                                                       uint32_t currentDeviceEpoch,
                                                       const Digest32* forcedDigest,
                                                       const LeaseRegistry* leases) noexcept {
    if (!m_initialized) {
        return Result<uint64_t>::Failure(Error{ErrorCode::InvalidState, StringView("Shader.MaterialBinding"),
                                               StringView("material binding cache not initialized"), 0});
    }
    if (currentDeviceEpoch == 0u || desc.deviceEpoch != currentDeviceEpoch) {
        ++m_stats.epochRejections;
        return Result<uint64_t>::Failure(Error{ErrorCode::CrossContext, StringView("Shader.MaterialBinding"),
                                               StringView("binding snapshot device epoch mismatch"), 1});
    }
    if (desc.materialId.IsEmpty() || desc.passId.IsEmpty()) {
        return Result<uint64_t>::Failure(Error{ErrorCode::InvalidArgument, StringView("Shader.MaterialBinding"),
                                               StringView("materialId and passId are required"), 2});
    }
    if (leases ? !leases->IsLive(desc.lease, currentDeviceEpoch) : desc.lease != PackageLeaseToken{}) {
        ++m_stats.leaseRejections;
        return Result<uint64_t>::Failure(Error{ErrorCode::InvalidState, StringView("Shader.MaterialBinding"),
                                               StringView("package lease expired or invalid"), 3});
    }
    if (desc.pipelineLayout.IsValid() && desc.pipelineLayout.DeviceEpoch() != currentDeviceEpoch) {
        ++m_stats.epochRejections;
        return Result<uint64_t>::Failure(Error{ErrorCode::CrossContext, StringView("Shader.MaterialBinding"),
                                               StringView("pipeline layout handle from obsolete device epoch"), 4});
    }

    MaterialBindingSnapshot candidate{};
    candidate.deviceEpoch = desc.deviceEpoch;
    candidate.lease = desc.lease;
    candidate.pipelineLayout = desc.pipelineLayout;
    candidate.materialId = String(m_allocator);
    candidate.passId = String(m_allocator);
    candidate.constantBytes = Array<uint8_t>(m_allocator);
    candidate.textures = Array<BoundTextureSlot>(m_allocator);
    candidate.samplers = Array<BoundSamplerSlot>(m_allocator);

    if (!candidate.materialId.TryAssign(desc.materialId) || !candidate.passId.TryAssign(desc.passId)) {
        return Result<uint64_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Shader.MaterialBinding"),
                                               StringView("snapshot string allocation failed"), 5});
    }
    if (!desc.constantBytes.IsEmpty()) {
        if (!candidate.constantBytes.Reserve(desc.constantBytes.Size())) {
            return Result<uint64_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Shader.MaterialBinding"),
                                                   StringView("constant byte buffer allocation failed"), 6});
        }
        for (size_t i = 0; i < desc.constantBytes.Size(); ++i) {
            (void)candidate.constantBytes.TryPushBack(desc.constantBytes[i]);
        }
    }
    if (!desc.textures.IsEmpty()) {
        if (!candidate.textures.Reserve(desc.textures.Size())) {
            return Result<uint64_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Shader.MaterialBinding"),
                                                   StringView("texture slot array allocation failed"), 7});
        }
        for (size_t i = 0; i < desc.textures.Size(); ++i) {
            const BoundTextureSlot& t = desc.textures[i];
            if (t.view.IsValid() && t.view.DeviceEpoch() != currentDeviceEpoch) {
                ++m_stats.epochRejections;
                return Result<uint64_t>::Failure(Error{ErrorCode::CrossContext, StringView("Shader.MaterialBinding"),
                                                       StringView("texture view from obsolete device epoch"), 8});
            }
            (void)candidate.textures.TryPushBack(t);
        }
        detail::SortIndex(candidate.textures, [](const BoundTextureSlot& a, const BoundTextureSlot& b) noexcept {
            return a.group != b.group ? (a.group < b.group) : (a.binding < b.binding);
        });
        for (size_t i = 1u; i < candidate.textures.Size(); ++i) {
            if (candidate.textures[i - 1u].group == candidate.textures[i].group &&
                candidate.textures[i - 1u].binding == candidate.textures[i].binding) {
                return Result<uint64_t>::Failure(Error{ErrorCode::DuplicateKey, StringView("Shader.MaterialBinding"),
                                                       StringView("duplicate texture binding slot in snapshot"), 9});
            }
        }
    }
    if (!desc.samplers.IsEmpty()) {
        if (!candidate.samplers.Reserve(desc.samplers.Size())) {
            return Result<uint64_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Shader.MaterialBinding"),
                                                   StringView("sampler slot array allocation failed"), 10});
        }
        for (size_t i = 0; i < desc.samplers.Size(); ++i) {
            const BoundSamplerSlot& s = desc.samplers[i];
            if (s.sampler.IsValid() && s.sampler.DeviceEpoch() != currentDeviceEpoch) {
                ++m_stats.epochRejections;
                return Result<uint64_t>::Failure(Error{ErrorCode::CrossContext, StringView("Shader.MaterialBinding"),
                                                       StringView("sampler from obsolete device epoch"), 11});
            }
            (void)candidate.samplers.TryPushBack(s);
        }
        detail::SortIndex(candidate.samplers, [](const BoundSamplerSlot& a, const BoundSamplerSlot& b) noexcept {
            return a.group != b.group ? (a.group < b.group) : (a.binding < b.binding);
        });
        for (size_t i = 1u; i < candidate.samplers.Size(); ++i) {
            if (candidate.samplers[i - 1u].group == candidate.samplers[i].group &&
                candidate.samplers[i - 1u].binding == candidate.samplers[i].binding) {
                return Result<uint64_t>::Failure(Error{ErrorCode::DuplicateKey, StringView("Shader.MaterialBinding"),
                                                       StringView("duplicate sampler binding slot in snapshot"), 12});
            }
        }
    }

    candidate.contentDigest = forcedDigest != nullptr ? *forcedDigest : ComputeSnapshotDigest(candidate);

    // Search active entries: digest match MUST pass full content comparison (never hash-only!).
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        MaterialBindingSnapshot& existing = m_entries.Data()[i];
        if (existing.contentDigest == candidate.contentDigest) {
            if (SnapshotsContentEqual(existing, candidate)) {
                ++existing.refCount;
                ++m_stats.dedupHits;
                return Result<uint64_t>::Success(existing.materialBindingId);
            }
            ++m_stats.digestCollisions;
        }
    }

    if (m_nextBindingId == UINT64_MAX) {
        return Result<uint64_t>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Shader.MaterialBinding"),
                                               StringView("materialBindingId space exhausted"), 13});
    }
    candidate.materialBindingId = m_nextBindingId++;
    candidate.refCount = 1u;
    const uint64_t assignedId = candidate.materialBindingId;

    if (!GrowBindingArray(m_entries) || !m_entries.TryPushBack(std::move(candidate))) {
        return Result<uint64_t>::Failure(Error{ErrorCode::OutOfMemory, StringView("Shader.MaterialBinding"),
                                               StringView("snapshot cache insertion failed"), 14});
    }
    ++m_stats.misses;
    m_stats.activeSnapshots = m_entries.Size();
    return Result<uint64_t>::Success(assignedId);
}

Result<const MaterialBindingSnapshot*> MaterialBindingCache::ResolveSnapshot(
        uint64_t materialBindingId,
        uint32_t currentDeviceEpoch,
        const LeaseRegistry* leases) noexcept {
    if (!m_initialized || materialBindingId == 0u) {
        return Result<const MaterialBindingSnapshot*>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Shader.MaterialBinding"),
                      StringView("invalid materialBindingId"), 0});
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        const MaterialBindingSnapshot& entry = m_entries[i];
        if (entry.materialBindingId == materialBindingId) {
            if (entry.deviceEpoch != currentDeviceEpoch) {
                ++m_stats.epochRejections;
                return Result<const MaterialBindingSnapshot*>::Failure(
                        Error{ErrorCode::CrossContext, StringView("Shader.MaterialBinding"),
                              StringView("binding snapshot device epoch expired"), 1});
            }
            if (leases ? !leases->IsLive(entry.lease, currentDeviceEpoch) : entry.lease != PackageLeaseToken{}) {
                ++m_stats.leaseRejections;
                return Result<const MaterialBindingSnapshot*>::Failure(
                        Error{ErrorCode::InvalidState, StringView("Shader.MaterialBinding"),
                              StringView("binding snapshot lease expired"), 2});
            }
            return Result<const MaterialBindingSnapshot*>::Success(&entry);
        }
    }
    return Result<const MaterialBindingSnapshot*>::Failure(
            Error{ErrorCode::NotFound, StringView("Shader.MaterialBinding"),
                  StringView("material binding snapshot not found"), 3});
}

Result<void> MaterialBindingCache::ReleaseSnapshot(uint64_t materialBindingId) noexcept {
    if (!m_initialized || materialBindingId == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Shader.MaterialBinding"),
                                           StringView("invalid materialBindingId"), 0});
    }
    for (size_t i = 0; i < m_entries.Size(); ++i) {
        MaterialBindingSnapshot& entry = m_entries.Data()[i];
        if (entry.materialBindingId == materialBindingId) {
            if (entry.refCount > 1u) {
                --entry.refCount;
                return Result<void>::Success();
            }
            SwapRemoveResult removed{};
            (void)m_entries.TrySwapRemove(i, removed);
            m_stats.activeSnapshots = m_entries.Size();
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(Error{ErrorCode::NotFound, StringView("Shader.MaterialBinding"),
                                       StringView("material binding snapshot not found"), 1});
}

size_t MaterialBindingCache::PurgeExpired(uint32_t currentDeviceEpoch, const LeaseRegistry* leases) noexcept {
    size_t purged = 0;
    size_t i = 0;
    while (i < m_entries.Size()) {
        const MaterialBindingSnapshot& entry = m_entries[i];
        const bool staleEpoch = (entry.deviceEpoch != currentDeviceEpoch);
        const bool staleLease = (leases != nullptr && !leases->IsLive(entry.lease, currentDeviceEpoch));
        if (staleEpoch || staleLease) {
            SwapRemoveResult removed{};
            (void)m_entries.TrySwapRemove(i, removed);
            ++purged;
        } else {
            ++i;
        }
    }
    m_stats.activeSnapshots = m_entries.Size();
    return purged;
}

} // namespace nova::shader
