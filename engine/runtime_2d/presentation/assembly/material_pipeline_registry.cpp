#include "material_pipeline_registry.hpp"

#include <string.h>
#include <utility>

namespace nova::runtime2d::presentation {

namespace {

[[nodiscard]] Error MakeRegistryError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Runtime2D.MaterialPipelineRegistry"), StringView(message), position};
}

[[nodiscard]] int HexNibble(char c) noexcept {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

[[nodiscard]] bool ValidateExpectedLayout(const MaterialPipelineDesc& desc,
                                          const ExpectedMaterialLayout* expectedLayout) noexcept {
    if (expectedLayout == nullptr) {
        return true;
    }
    if (expectedLayout->vsLayoutSha256.IsZero() || expectedLayout->fsLayoutSha256.IsZero() ||
        expectedLayout->materialLayoutSha256.IsZero()) {
        return false;
    }
    if (desc.vsLayoutSha256 != expectedLayout->vsLayoutSha256 ||
        desc.fsLayoutSha256 != expectedLayout->fsLayoutSha256 ||
        desc.materialLayoutSha256 != expectedLayout->materialLayoutSha256) {
        return false;
    }
    if (expectedLayout->checkVertexLayout) {
        if (expectedLayout->vertexLayoutSha256.IsZero() ||
            desc.vertexLayoutSha256 != expectedLayout->vertexLayoutSha256) {
            return false;
        }
    }
    return true;
}

struct AppRegistryBinding {
    const void* appKey = nullptr;
    MaterialPipelineRegistry* registry = nullptr;
    AppLifecycleCallbacks callbacks{};
};

AppRegistryBinding g_appBindings[kMaxAttachedRuntimeApps]{};

} // namespace

Result<LayoutDigest32> LayoutDigest32::ParseHex64(StringView hex) noexcept {
    if (hex.Size() != 64u || hex.Data() == nullptr) {
        return Result<LayoutDigest32>::Failure(
            MakeRegistryError(ErrorCode::InvalidArgument, "layout digest must be 64 hex chars", 1u));
    }
    LayoutDigest32 out{};
    for (size_t i = 0u; i < 32u; ++i) {
        const int hi = HexNibble(hex.Data()[i * 2u]);
        const int lo = HexNibble(hex.Data()[i * 2u + 1u]);
        if (hi < 0 || lo < 0) {
            return Result<LayoutDigest32>::Failure(
                MakeRegistryError(ErrorCode::InvalidArgument, "layout digest contains non-hex char",
                                  static_cast<uint32_t>(i * 2u)));
        }
        out.bytes[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return Result<LayoutDigest32>::Success(out);
}

bool LayoutDigest32::FormatHex64(Span<char> out64) const noexcept {
    if (out64.Data() == nullptr || out64.Size() < 64u) {
        return false;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    for (size_t i = 0u; i < 32u; ++i) {
        out64.Data()[i * 2u] = kHex[(bytes[i] >> 4u) & 0x0Fu];
        out64.Data()[i * 2u + 1u] = kHex[bytes[i] & 0x0Fu];
    }
    return true;
}

Result<void> MaterialPipelineRegistry::Initialize(AllocatorContext allocator, size_t maxSlots) noexcept {
    if (!allocator.IsValid() || maxSlots == 0u || maxSlots > 4096u) {
        return Result<void>::Failure(MakeRegistryError(ErrorCode::InvalidArgument, "invalid registry config", 2u));
    }
    Array<MaterialPipelineEntry> entries(allocator);
    if (!entries.Reserve(maxSlots)) {
        return Result<void>::Failure(MakeRegistryError(ErrorCode::OutOfMemory, "registry reserve failed", 3u));
    }
    m_entries = std::move(entries);
    m_capacity = maxSlots;
    m_initialized = true;
    return Result<void>::Success();
}

void MaterialPipelineRegistry::Reset() noexcept {
    m_entries.Clear();
    m_capacity = 0u;
    m_initialized = false;
}

Result<void> MaterialPipelineRegistry::StageFrom(const MaterialPipelineRegistry& active) noexcept {
    if (this == &active || !active.m_initialized || m_initialized) {
        return MakeRegistryError(ErrorCode::InvalidState, "invalid material registry staging", 4u);
    }
    auto prepared = Initialize(active.m_entries.GetAllocator(), active.m_capacity);
    if (!prepared) return prepared;
    for (const auto& entry : active.m_entries.AsSpan()) {
        if (!m_entries.TryPushBack(entry)) {
            Reset();
            return MakeRegistryError(ErrorCode::OutOfMemory, "copy material index failed", 5u);
        }
    }
    return Result<void>::Success();
}

void MaterialPipelineRegistry::CommitStaged(MaterialPipelineRegistry&& staged) noexcept {
    m_entries = std::move(staged.m_entries);
    m_capacity = staged.m_capacity;
    m_initialized = staged.m_initialized;
    staged.Reset();
}

Result<void> MaterialPipelineRegistry::RegisterOrUpdate(const MaterialPipelineDesc& desc,
                                                        const ExpectedMaterialLayout* expectedLayout) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRegistryError(ErrorCode::InvalidState, "registry not initialized", 10u));
    }
    if (desc.materialSlotId == 0u) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::InvalidArgument, "materialSlotId 0 is reserved for built-in material", 11u));
    }
    if (!desc.pipeline.IsValid()) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::InvalidArgument, "material pipeline handle is invalid", 12u));
    }
    if (desc.materialId.IsEmpty() || desc.materialId.Size() >= kMaxMaterialIdBytes || desc.materialId.Data() == nullptr) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::InvalidArgument, "invalid materialId length", 13u));
    }
    if (desc.materialId.StartsWith(StringView("Runtime2D."))) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::IncompatibleContent, "project materialId cannot use Runtime2D. prefix", 14u));
    }
    if (desc.passId.IsEmpty() || desc.passId.Size() >= kMaxPassIdBytes || desc.passId.Data() == nullptr) {
        return Result<void>::Failure(MakeRegistryError(ErrorCode::InvalidArgument, "invalid passId length", 15u));
    }
    if (desc.vsLayoutSha256.IsZero() || desc.fsLayoutSha256.IsZero() || desc.materialLayoutSha256.IsZero()) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::IncompatibleContent, "material shader layout digest cannot be zero", 16u));
    }
    if (desc.constantBytes.Size() > 0u && desc.constantBytes.Data() == nullptr) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::InvalidArgument, "non-empty material constantBytes cannot have null data", 17u));
    }
    if (desc.constantBytes.Size() > kMaxMaterialConstantBytes) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::OutOfCapacity, "material constant bytes exceed 256B limit", 17u));
    }
    if (!ValidateExpectedLayout(desc, expectedLayout)) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::IncompatibleContent, "material shader layout digest mismatch", 18u));
    }

    MaterialPipelineEntry candidate{};
    candidate.materialSlotId = desc.materialSlotId;
    candidate.deviceGeneration = desc.deviceGeneration;
    candidate.deviceEpoch = desc.deviceEpoch;
    candidate.pipeline = desc.pipeline;
    candidate.bindGroupLayout = desc.bindGroupLayout;
    candidate.bindGroup = desc.bindGroup;
    candidate.blendMode = desc.blendMode;
    candidate.isMesh = desc.isMesh;
    candidate.stale = false;
    candidate.vsLayoutSha256 = desc.vsLayoutSha256;
    candidate.fsLayoutSha256 = desc.fsLayoutSha256;
    candidate.materialLayoutSha256 = desc.materialLayoutSha256;
    candidate.vertexLayoutSha256 = desc.vertexLayoutSha256;
    candidate.materialIdLen = static_cast<uint32_t>(desc.materialId.Size());
    memcpy(candidate.materialIdUtf8.Data(), desc.materialId.Data(), desc.materialId.Size());
    candidate.materialIdUtf8[desc.materialId.Size()] = '\0';
    candidate.passIdLen = static_cast<uint32_t>(desc.passId.Size());
    memcpy(candidate.passIdUtf8.Data(), desc.passId.Data(), desc.passId.Size());
    candidate.passIdUtf8[desc.passId.Size()] = '\0';
    candidate.constantByteCount = static_cast<uint32_t>(desc.constantBytes.Size());
    if (candidate.constantByteCount > 0u && desc.constantBytes.Data() != nullptr) {
        memcpy(candidate.constantBytes.Data(), desc.constantBytes.Data(), candidate.constantByteCount);
    }

    // Atomic in-place update if slot already exists (failed validation above never touched active entry).
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        MaterialPipelineEntry* existing = m_entries.TryGet(i);
        if (existing != nullptr && existing->materialSlotId == desc.materialSlotId) {
            *existing = candidate;
            return Result<void>::Success();
        }
    }

    if (m_entries.Size() >= m_capacity) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::OutOfCapacity, "material pipeline registry capacity exhausted", 19u));
    }
    if (!m_entries.TryPushBack(candidate)) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::OutOfMemory, "material pipeline registry push failed", 20u));
    }
    return Result<void>::Success();
}

Result<void> MaterialPipelineRegistry::Unregister(uint32_t materialSlotId) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRegistryError(ErrorCode::InvalidState, "registry not initialized", 21u));
    }
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        const MaterialPipelineEntry* e = m_entries.TryGet(i);
        if (e != nullptr && e->materialSlotId == materialSlotId) {
            SwapRemoveResult removed{};
            (void)m_entries.TrySwapRemove(i, removed);
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(
        MakeRegistryError(ErrorCode::NotFound, "material pipeline slot not found", materialSlotId));
}

void MaterialPipelineRegistry::InvalidateDeviceGeneration(uint32_t oldGeneration) noexcept {
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        MaterialPipelineEntry* e = m_entries.TryGet(i);
        if (e != nullptr && (oldGeneration == 0u || e->deviceGeneration == oldGeneration)) {
            e->stale = true;
            e->pipeline = rhi::RenderPipelineHandle{};
            e->bindGroupLayout = rhi::BindGroupLayoutHandle{};
            e->bindGroup = rhi::BindGroupHandle{};
        }
    }
}

Result<void> MaterialPipelineRegistry::RebindMaterial(uint32_t materialSlotId, uint32_t newGeneration,
                                                      uint32_t newEpoch, rhi::RenderPipelineHandle newPipeline,
                                                      rhi::BindGroupLayoutHandle newBgl, rhi::BindGroupHandle newBg,
                                                      const ExpectedMaterialLayout* expectedLayout) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeRegistryError(ErrorCode::InvalidState, "registry not initialized", 30u));
    }
    if (materialSlotId == 0u || !newPipeline.IsValid()) {
        return Result<void>::Failure(
            MakeRegistryError(ErrorCode::InvalidArgument, "invalid rebind material arguments", 31u));
    }
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        MaterialPipelineEntry* e = m_entries.TryGet(i);
        if (e == nullptr || e->materialSlotId != materialSlotId) {
            continue;
        }
        if (expectedLayout != nullptr) {
            if (expectedLayout->vsLayoutSha256.IsZero() || expectedLayout->fsLayoutSha256.IsZero() ||
                expectedLayout->materialLayoutSha256.IsZero() ||
                expectedLayout->vsLayoutSha256 != e->vsLayoutSha256 ||
                expectedLayout->fsLayoutSha256 != e->fsLayoutSha256 ||
                expectedLayout->materialLayoutSha256 != e->materialLayoutSha256) {
                return Result<void>::Failure(
                    MakeRegistryError(ErrorCode::IncompatibleContent, "rebind layout digest mismatch", 32u));
            }
            if (expectedLayout->checkVertexLayout &&
                (expectedLayout->vertexLayoutSha256.IsZero() ||
                 expectedLayout->vertexLayoutSha256 != e->vertexLayoutSha256)) {
                return Result<void>::Failure(
                    MakeRegistryError(ErrorCode::IncompatibleContent, "rebind vertex layout digest mismatch", 33u));
            }
        }
        e->deviceGeneration = newGeneration;
        e->deviceEpoch = newEpoch;
        e->pipeline = newPipeline;
        e->bindGroupLayout = newBgl;
        e->bindGroup = newBg;
        e->stale = false;
        return Result<void>::Success();
    }
    return Result<void>::Failure(
        MakeRegistryError(ErrorCode::NotFound, "material slot not found for rebind", materialSlotId));
}

Result<rhi::RenderPipelineHandle> MaterialPipelineRegistry::ResolvePipeline(uint32_t materialSlotId,
                                                                            uint32_t currentDeviceGeneration,
                                                                            bool isMesh) const noexcept {
    if (!m_initialized) {
        return Result<rhi::RenderPipelineHandle>::Failure(
            MakeRegistryError(ErrorCode::InvalidState, "registry not initialized", 40u));
    }
    if (materialSlotId == 0u) {
        return Result<rhi::RenderPipelineHandle>::Failure(
            MakeRegistryError(ErrorCode::InvalidArgument, "slot 0 uses built-in pipeline", 41u));
    }
    const MaterialPipelineEntry* e = Find(materialSlotId);
    if (e == nullptr) {
        return Result<rhi::RenderPipelineHandle>::Failure(
            MakeRegistryError(ErrorCode::NotFound, "unregistered material slot", materialSlotId));
    }
    if (e->stale || e->deviceGeneration != currentDeviceGeneration || !e->pipeline.IsValid()) {
        return Result<rhi::RenderPipelineHandle>::Failure(
            MakeRegistryError(ErrorCode::StaleLease, "material pipeline stale for current device generation",
                              materialSlotId));
    }
    if (e->isMesh != isMesh) {
        return Result<rhi::RenderPipelineHandle>::Failure(
            MakeRegistryError(ErrorCode::IncompatibleContent, "material pipeline geometry kind mismatch",
                              materialSlotId));
    }
    return Result<rhi::RenderPipelineHandle>::Success(e->pipeline);
}

const MaterialPipelineEntry* MaterialPipelineRegistry::Find(uint32_t materialSlotId) const noexcept {
    if (!m_initialized || materialSlotId == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        const MaterialPipelineEntry* e = m_entries.TryGet(i);
        if (e != nullptr && e->materialSlotId == materialSlotId) {
            return e;
        }
    }
    return nullptr;
}

size_t MaterialPipelineRegistry::ActiveCount() const noexcept {
    size_t count = 0u;
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        const MaterialPipelineEntry* e = m_entries.TryGet(i);
        if (e != nullptr && !e->stale && e->pipeline.IsValid()) {
            ++count;
        }
    }
    return count;
}

size_t MaterialPipelineRegistry::StaleCount() const noexcept {
    size_t count = 0u;
    for (size_t i = 0u; i < m_entries.Size(); ++i) {
        const MaterialPipelineEntry* e = m_entries.TryGet(i);
        if (e != nullptr && (e->stale || !e->pipeline.IsValid())) {
            ++count;
        }
    }
    return count;
}

Result<void> BindAppMaterialRegistry(const void* appKey, MaterialPipelineRegistry* registry) noexcept {
    if (appKey == nullptr) {
        return Result<void>::Failure(MakeRegistryError(ErrorCode::InvalidArgument, "null appKey", 50u));
    }
    for (size_t i = 0u; i < kMaxAttachedRuntimeApps; ++i) {
        if (g_appBindings[i].appKey == appKey) {
            g_appBindings[i].registry = registry;
            return Result<void>::Success();
        }
    }
    if (registry == nullptr) {
        return Result<void>::Success();
    }
    for (size_t i = 0u; i < kMaxAttachedRuntimeApps; ++i) {
        if (g_appBindings[i].appKey == nullptr) {
            g_appBindings[i].appKey = appKey;
            g_appBindings[i].registry = registry;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeRegistryError(ErrorCode::OutOfCapacity, "app registry binding table full", 51u));
}

Result<void> BindAppMaterialRegistryPair(const void* appKey, const void* rendererKey,
                                        MaterialPipelineRegistry& registry) noexcept {
    if (!appKey || !rendererKey || appKey == rendererKey || !registry.IsInitialized()) {
        return MakeRegistryError(ErrorCode::InvalidArgument, "invalid registry binding pair", 54u);
    }
    AppRegistryBinding* app = nullptr;
    AppRegistryBinding* renderer = nullptr;
    AppRegistryBinding* available[2]{};
    size_t count = 0;
    for (size_t i = 0; i < kMaxAttachedRuntimeApps; ++i) {
        auto& slot = g_appBindings[i];
        if (slot.appKey == appKey) app = &slot;
        if (slot.appKey == rendererKey) renderer = &slot;
        if (!slot.appKey && count < 2u) available[count++] = &slot;
    }
    if (!app && count) app = available[--count];
    if (!renderer && count) renderer = available[--count];
    if (!app || !renderer) {
        return MakeRegistryError(ErrorCode::OutOfCapacity, "app registry binding pair unavailable", 55u);
    }
    app->appKey = appKey;
    renderer->appKey = rendererKey;
    app->registry = renderer->registry = &registry;
    return Result<void>::Success();
}

Result<void> SetAppLifecycleCallbacks(const void* appKey, const AppLifecycleCallbacks& callbacks) noexcept {
    if (appKey == nullptr) {
        return Result<void>::Failure(MakeRegistryError(ErrorCode::InvalidArgument, "null appKey", 52u));
    }
    for (size_t i = 0u; i < kMaxAttachedRuntimeApps; ++i) {
        if (g_appBindings[i].appKey == appKey) {
            g_appBindings[i].callbacks = callbacks;
            return Result<void>::Success();
        }
    }
    for (size_t i = 0u; i < kMaxAttachedRuntimeApps; ++i) {
        if (g_appBindings[i].appKey == nullptr) {
            g_appBindings[i].appKey = appKey;
            g_appBindings[i].registry = nullptr;
            g_appBindings[i].callbacks = callbacks;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeRegistryError(ErrorCode::OutOfCapacity, "app registry binding table full", 53u));
}

void UnbindAppMaterialRegistry(const void* appKey) noexcept {
    if (appKey == nullptr) {
        return;
    }
    for (size_t i = 0u; i < kMaxAttachedRuntimeApps; ++i) {
        if (g_appBindings[i].appKey == appKey) {
            const AppLifecycleCallbacks cb = g_appBindings[i].callbacks;
            g_appBindings[i].appKey = nullptr;
            g_appBindings[i].registry = nullptr;
            g_appBindings[i].callbacks = AppLifecycleCallbacks{};
            if (cb.onShutdown != nullptr) {
                cb.onShutdown(cb.userData);
            }
            return;
        }
    }
}

const MaterialPipelineRegistry* LookupAppMaterialRegistry(const void* appKey) noexcept {
    if (appKey == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxAttachedRuntimeApps; ++i) {
        if (g_appBindings[i].appKey == appKey) {
            return g_appBindings[i].registry;
        }
    }
    return nullptr;
}

void InvalidateAppMaterialRegistryGeneration(const void* appKey, uint32_t oldGeneration) noexcept {
    if (appKey == nullptr) {
        return;
    }
    for (size_t i = 0u; i < kMaxAttachedRuntimeApps; ++i) {
        if (g_appBindings[i].appKey == appKey) {
            if (g_appBindings[i].registry != nullptr) {
                g_appBindings[i].registry->InvalidateDeviceGeneration(oldGeneration);
            }
            if (g_appBindings[i].callbacks.onDeviceLost != nullptr) {
                g_appBindings[i].callbacks.onDeviceLost(g_appBindings[i].callbacks.userData, oldGeneration);
            }
            return;
        }
    }
}

void NotifyAppDeviceRebound(const void* appKey, uint32_t newGeneration, rhi::IDevice* activeDevice) noexcept {
    if (appKey == nullptr) {
        return;
    }
    for (size_t i = 0u; i < kMaxAttachedRuntimeApps; ++i) {
        if (g_appBindings[i].appKey == appKey) {
            if (g_appBindings[i].callbacks.onDeviceRebound != nullptr) {
                g_appBindings[i].callbacks.onDeviceRebound(g_appBindings[i].callbacks.userData, newGeneration,
                                                           activeDevice);
            }
            return;
        }
    }
}

} // namespace nova::runtime2d::presentation
