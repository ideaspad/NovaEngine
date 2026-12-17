#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "shader/shader_artifact.hpp"
#include "shader/warmup_manifest.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::shader {

enum class MissingVariantPolicy : uint8_t {
    // Development / strict mode: fail immediately with ErrorCode::NotFound.
    StrictFail = 0,
    // Shipping mode: fall back to a pre-verified fallback variant and record fallbackHits.
    FallbackToVerified = 1,
};

struct ShaderLibraryConfig {
    rhi::BackendType targetBackend = rhi::BackendType::Vulkan;
    DiskCacheIdentity diskCacheIdentity{};
    MissingVariantPolicy missingPolicy = MissingVariantPolicy::StrictFail;
    StringView fallbackVariantKey{};
    bool verifyPayloadDigestOnLoad = true;
};

struct MountReport {
    size_t totalInBundle = 0;
    size_t acceptedForTarget = 0;
    size_t filteredOutOtherBackends = 0;
    Digest32 bundleSha256{};
};

struct AcquiredShader {
    rhi::ShaderModuleHandle handle{};
    uint64_t variantHash64 = 0;
    rhi::ShaderStage stage = rhi::ShaderStage::None;
    rhi::BackendType backend = rhi::BackendType::Null;
    bool fromCache = false;
    bool usedFallback = false;
};

struct WarmupReport {
    bool diskCacheCompatible = false;
    bool diskCacheResetRequired = false;
    // Module counts are project-only. The renderer independently creates and accounts for these.
    uint32_t builtinPipelinesRequired = sizeof(kRuntime2DBuiltins) / sizeof(kRuntime2DBuiltins[0]);
    uint32_t totalEntries = 0;
    uint32_t succeeded = 0;
    uint32_t cacheHits = 0;
    uint32_t fallbackUsed = 0;
    uint32_t failed = 0;
    ErrorCode firstError = ErrorCode::Ok;
    uint32_t firstFailedIndex = 0;
};

struct ShaderRuntimeStats {
    uint64_t bundlesMounted = 0;
    uint64_t variantsIndexedForTarget = 0;
    uint64_t variantsFilteredOut = 0;
    uint64_t modulesCreated = 0;
    uint64_t modulesDestroyed = 0;
    uint64_t liveModules = 0;
    uint64_t cacheHits = 0;
    uint64_t cacheMisses = 0;
    uint64_t variantMisses = 0;
    uint64_t fallbackHits = 0;
    uint64_t rejectedCrossBackend = 0;
    uint64_t rejectedCorrupted = 0;
    uint64_t rejectedUncompiled = 0;
    uint64_t rejectedDuplicates = 0;
    uint64_t diskCacheInvalidations = 0;
    uint64_t warmupEntriesProcessed = 0;
    uint64_t warmupEntriesSucceeded = 0;
    uint64_t warmupEntriesFailed = 0;
};

// Runtime consumer for offline-compiled NVSH shader bundles and EXPORT-08
// pso_prewarm.json warmup manifests. Owns mounted bundles and cached RHI
// ShaderModuleHandles; destroys all live GPU modules on ClearModuleCache/Shutdown.
class ShaderLibrary {
public:
    ShaderLibrary() noexcept = default;
    ~ShaderLibrary() noexcept { Shutdown(); }

    ShaderLibrary(const ShaderLibrary&) = delete;
    ShaderLibrary& operator=(const ShaderLibrary&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator,
                                          rhi::IDevice& device,
                                          const ShaderLibraryConfig& config) noexcept;

    [[nodiscard]] Result<MountReport> MountBundle(
            Span<const uint8_t> bundleBytes,
            const BundleLoadOptions& options = BundleLoadOptions{}) noexcept;

    // Device owner thread. Validate all target rows against the expected manifest before
    // publishing a full or patch bundle. Failed candidates reserve no keys. The caller
    // verifies package digests and the independent required set before activation.
    [[nodiscard]] Result<MountReport> MountProjectBundle(
            Span<const uint8_t> bundleBytes, const WarmupManifest& expected) noexcept;

    [[nodiscard]] Result<AcquiredShader> AcquireVariant(
            StringView variantKey,
            rhi::ShaderStage expectedStage = rhi::ShaderStage::None) noexcept;

    [[nodiscard]] Result<WarmupReport> WarmupFromManifest(
            const WarmupManifest& manifest,
            WarmupTier maxTier = WarmupTier::Optional,
            WarmupReport* outReport = nullptr) noexcept;

    [[nodiscard]] const ShaderVariantArtifact* FindMountedVariant(
            StringView variantKey,
            rhi::ShaderStage expectedStage = rhi::ShaderStage::None) const noexcept;

    void ClearModuleCache() noexcept;
    void Shutdown() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] rhi::BackendType TargetBackend() const noexcept { return m_targetBackend; }
    [[nodiscard]] uint32_t DeviceEpoch() const noexcept { return m_deviceEpoch; }
    [[nodiscard]] size_t MountedBundleCount() const noexcept { return m_bundles.Size(); }
    [[nodiscard]] size_t CachedModuleCount() const noexcept { return static_cast<size_t>(m_stats.liveModules); }
    [[nodiscard]] const ShaderRuntimeStats& Stats() const noexcept { return m_stats; }

private:
    [[nodiscard]] Result<MountReport> MountChecked(Span<const uint8_t> bytes,
                                                   const BundleLoadOptions& options,
                                                   const WarmupManifest* expected) noexcept;
    struct ModuleSlot {
        const ShaderVariantArtifact* artifact = nullptr; // Owned by a mounted bundle.
        rhi::ShaderModuleHandle handle{};
        bool pending = false;
    };

    [[nodiscard]] size_t FindSlot(StringView key) const noexcept;
    void ReleaseSlot(ModuleSlot& slot) noexcept;
    Digest32 m_lastStaleHeader{};
    [[nodiscard]] DiskCacheIdentity CurrentDiskCacheIdentity() const noexcept;
    void SyncDeviceEpoch() noexcept;
    [[nodiscard]] Result<AcquiredShader> AcquireVariantInternal(StringView variantKey,
                                                                rhi::ShaderStage expectedStage,
                                                                bool allowFallback) noexcept;

    AllocatorContext m_allocator{};
    rhi::IDevice* m_device = nullptr;
    uint32_t m_deviceEpoch = 0;
    rhi::BackendType m_targetBackend = rhi::BackendType::Vulkan;
    MissingVariantPolicy m_missingPolicy = MissingVariantPolicy::StrictFail;
    bool m_verifyPayloadDigestOnLoad = true;
    uint32_t m_gpuVendorId = 0;
    uint32_t m_deviceId = 0;
    uint32_t m_engineCacheVersion = 1;
    String m_driverVersion;
    String m_buildId;
    String m_fallbackVariantKey;
    Array<ShaderArtifactBundle> m_bundles;
    Array<ModuleSlot> m_slots;
    ShaderRuntimeStats m_stats{};
    bool m_initialized = false;
};

} // namespace nova::shader
