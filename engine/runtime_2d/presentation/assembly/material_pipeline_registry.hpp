#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/handles.hpp"
#include "draw_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::rhi {
class IDevice;
} // namespace nova::rhi

namespace nova::runtime2d::presentation {

inline constexpr size_t kMaxMaterialIdBytes = 64u;
inline constexpr size_t kMaxPassIdBytes = 32u;
inline constexpr size_t kMaxMaterialConstantBytes = 256u;
inline constexpr size_t kDefaultMaterialPipelineSlots = 128u;
inline constexpr size_t kMaxAttachedRuntimeApps = 32u;

// Raw 32-byte SHA-256 digest (zero STL, ADR-0012).
struct LayoutDigest32 {
    FixedArray<uint8_t, 32> bytes{};

    [[nodiscard]] bool IsZero() const noexcept {
        uint8_t acc = 0u;
        for (size_t i = 0u; i < 32u; ++i) {
            acc |= bytes[i];
        }
        return acc == 0u;
    }

    [[nodiscard]] bool operator==(const LayoutDigest32& other) const noexcept {
        for (size_t i = 0u; i < 32u; ++i) {
            if (bytes[i] != other.bytes[i]) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool operator!=(const LayoutDigest32& other) const noexcept { return !(*this == other); }

    [[nodiscard]] static Result<LayoutDigest32> ParseHex64(StringView hex) noexcept;
    [[nodiscard]] bool FormatHex64(Span<char> out64) const noexcept;
};

// Expected shader layout digests checked before activating a project material pipeline (TD-019).
struct ExpectedMaterialLayout {
    LayoutDigest32 vsLayoutSha256{};
    LayoutDigest32 fsLayoutSha256{};
    LayoutDigest32 materialLayoutSha256{};
    LayoutDigest32 vertexLayoutSha256{};
    bool checkVertexLayout = false;
};

// Registration descriptor for a custom project material pipeline slot (TD-019).
struct MaterialPipelineDesc {
    uint32_t materialSlotId = 0u; // Non-zero; 0 is reserved for built-in 2D default material.
    uint32_t deviceGeneration = 0u;
    uint32_t deviceEpoch = 0u;
    rhi::RenderPipelineHandle pipeline{};
    rhi::BindGroupLayoutHandle bindGroupLayout{};
    rhi::BindGroupHandle bindGroup{};
    render::BlendMode2D blendMode = render::BlendMode2D::Alpha;
    bool isMesh = false;
    LayoutDigest32 vsLayoutSha256{};
    LayoutDigest32 fsLayoutSha256{};
    LayoutDigest32 materialLayoutSha256{};
    LayoutDigest32 vertexLayoutSha256{};
    StringView materialId{};
    StringView passId{};
    Span<const uint8_t> constantBytes{};
};

struct MaterialPipelineEntry {
    uint32_t materialSlotId = 0u;
    uint32_t deviceGeneration = 0u;
    uint32_t deviceEpoch = 0u;
    rhi::RenderPipelineHandle pipeline{};
    rhi::BindGroupLayoutHandle bindGroupLayout{};
    rhi::BindGroupHandle bindGroup{};
    render::BlendMode2D blendMode = render::BlendMode2D::Alpha;
    bool isMesh = false;
    bool stale = false;
    LayoutDigest32 vsLayoutSha256{};
    LayoutDigest32 fsLayoutSha256{};
    LayoutDigest32 materialLayoutSha256{};
    LayoutDigest32 vertexLayoutSha256{};
    FixedArray<char, kMaxMaterialIdBytes> materialIdUtf8{};
    uint32_t materialIdLen = 0u;
    FixedArray<char, kMaxPassIdBytes> passIdUtf8{};
    uint32_t passIdLen = 0u;
    FixedArray<uint8_t, kMaxMaterialConstantBytes> constantBytes{};
    uint32_t constantByteCount = 0u;

    [[nodiscard]] StringView MaterialId() const noexcept {
        return StringView(materialIdUtf8.Data(), materialIdLen);
    }

    [[nodiscard]] StringView PassId() const noexcept { return StringView(passIdUtf8.Data(), passIdLen); }

    [[nodiscard]] Span<const uint8_t> Constants() const noexcept {
        return Span<const uint8_t>(constantBytes.Data(), constantByteCount);
    }
};

// Bounded zero-STL registry binding non-zero sprite/mesh materialSlotId values to
// verified per-material RHI pipelines (TD-019).
// - Distinguishes two materials that share identical BlendMode2D.
// - Rejects layout digest mismatches before activation, keeping active bindings intact.
// - Rejects stale device-generation handles after device loss until explicitly rebound.
class MaterialPipelineRegistry {
public:
    MaterialPipelineRegistry() noexcept = default;
    ~MaterialPipelineRegistry() = default;
    MaterialPipelineRegistry(const MaterialPipelineRegistry&) = delete;
    MaterialPipelineRegistry& operator=(const MaterialPipelineRegistry&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator,
                                          size_t maxSlots = kDefaultMaterialPipelineSlots) noexcept;
    void Reset() noexcept;

    // Stage an independent index including manual and stale entries. Entries
    // only reference pipelines, their lifetime belongs to the runtime or caller.
    [[nodiscard]] Result<void> StageFrom(const MaterialPipelineRegistry& active) noexcept;
    // Requires successful staging. Keep the active registry's address stable.
    void CommitStaged(MaterialPipelineRegistry&& staged) noexcept;

    [[nodiscard]] Result<void> RegisterOrUpdate(
        const MaterialPipelineDesc& desc, const ExpectedMaterialLayout* expectedLayout = nullptr) noexcept;
    [[nodiscard]] Result<void> Unregister(uint32_t materialSlotId) noexcept;

    // Marks all entries belonging to oldGeneration (or any generation if 0) stale on device loss.
    void InvalidateDeviceGeneration(uint32_t oldGeneration = 0u) noexcept;

    // Rebinds an existing material slot onto a recovered device generation/epoch with optional layout check.
    [[nodiscard]] Result<void> RebindMaterial(uint32_t materialSlotId, uint32_t newGeneration, uint32_t newEpoch,
                                              rhi::RenderPipelineHandle newPipeline,
                                              rhi::BindGroupLayoutHandle newBgl = {},
                                              rhi::BindGroupHandle newBg = {},
                                              const ExpectedMaterialLayout* expectedLayout = nullptr) noexcept;

    // Resolves the exact per-material pipeline for extraction. Fails closed on missing/stale/mismatched slots.
    [[nodiscard]] Result<rhi::RenderPipelineHandle> ResolvePipeline(uint32_t materialSlotId,
                                                                    uint32_t currentDeviceGeneration,
                                                                    bool isMesh) const noexcept;

    [[nodiscard]] const MaterialPipelineEntry* Find(uint32_t materialSlotId) const noexcept;
    [[nodiscard]] size_t ActiveCount() const noexcept;
    [[nodiscard]] size_t StaleCount() const noexcept;
    [[nodiscard]] size_t TotalCount() const noexcept { return m_entries.Size(); }
    [[nodiscard]] size_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

private:
    Array<MaterialPipelineEntry> m_entries;
    size_t m_capacity = 0u;
    bool m_initialized = false;
};

// Bounded non-allocating runtime attachment table so runtime_app_render.cpp and renderer_2d.cpp
// can resolve and invalidate per-material pipelines and synchronize presentation pools across
// device loss / rebind / shutdown without changing public ABI.
struct AppLifecycleCallbacks {
    void* userData = nullptr;
    void (*onDeviceLost)(void* userData, uint32_t oldGeneration) noexcept = nullptr;
    void (*onDeviceRebound)(void* userData, uint32_t newGeneration, rhi::IDevice* activeDevice) noexcept = nullptr;
    void (*onShutdown)(void* userData) noexcept = nullptr;
};

[[nodiscard]] Result<void> BindAppMaterialRegistry(const void* appKey,
                                                   MaterialPipelineRegistry* registry) noexcept;
// Reserve both keys before publishing either. Existing lifecycle callbacks
// remain installed. As with the other binding calls, use on the runtime thread.
[[nodiscard]] Result<void> BindAppMaterialRegistryPair(const void* appKey, const void* rendererKey,
                                                       MaterialPipelineRegistry& registry) noexcept;
[[nodiscard]] Result<void> SetAppLifecycleCallbacks(const void* appKey,
                                                    const AppLifecycleCallbacks& callbacks) noexcept;
void UnbindAppMaterialRegistry(const void* appKey) noexcept;
[[nodiscard]] const MaterialPipelineRegistry* LookupAppMaterialRegistry(const void* appKey) noexcept;
void InvalidateAppMaterialRegistryGeneration(const void* appKey, uint32_t oldGeneration = 0u) noexcept;
void NotifyAppDeviceRebound(const void* appKey, uint32_t newGeneration,
                            rhi::IDevice* activeDevice = nullptr) noexcept;

} // namespace nova::runtime2d::presentation
