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
#include "shader/material_binding.hpp"
#include "shader/shader_artifact.hpp"
#include "shader/shader_package.hpp"
#include "shader/shader_pipeline_contract.hpp"
#include "shader/warmup_manifest.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::shader {

// The strings belong to the device and the caller. ShaderLibrary copies them
// during Initialize. A backend with no trustworthy ID must miss on disk.
[[nodiscard]] inline DiskCacheIdentity DeviceDiskCacheIdentity(const rhi::IDevice& device,
                                                               rhi::BackendType target, StringView buildId,
                                                               uint32_t cacheVersion = 1u) noexcept {
    DiskCacheIdentity id{};
    id.backendType = target;
    id.engineCacheVersion = cacheVersion;
    id.buildId = buildId;
    const auto actual = device.GetShaderCacheIdentity();
    if (actual.IsAvailable() &&
        (device.GetBackendType() == target || device.GetBackendType() == rhi::BackendType::Null)) {
        id.gpuVendorId = actual.vendorId;
        id.deviceId = actual.deviceId;
        id.driverVersion = actual.driverVersion;
    }
    return id;
}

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
    // Legacy WebGL2 callers default to Web. Android GLES3 must select its profile
    // explicitly because NVSH uses the same ESSL family code for both targets.
    rhi::GraphicsProfile graphicsProfile = rhi::GraphicsProfile::Invalid;
    // Required for Metal mounts. Encoded major:minor:patch (16:8:8) from the target lock.
    uint32_t metalMinIosVersion = 0;
    uint32_t metalMslVersion = 0;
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

using ShaderNowUsFn = double (*)() noexcept;

struct NamedBundleBytes {
    StringView bundlePath{};
    Span<const uint8_t> bytes{};
};

// Separated timing breakdown per RFC-0013 §06 & RENDERING_ACCEPTANCE.md §2.4.
struct PackageWarmupTimings {
    double manifestParseUs = 0.0;
    double moduleCreateUs = 0.0;
    double programLinkUs = 0.0;
    double fullPsoReadyUs = 0.0;
    double firstDrawUs = 0.0;
};

struct PackageWarmupReport {
    bool diskCacheCompatible = false;
    bool diskCacheResetRequired = false;
    uint32_t builtinPipelinesRequired = 0;
    uint32_t builtinPipelinesReady = 0;
    uint32_t projectPipelinesRequired = 0;
    uint32_t projectPipelinesReady = 0;
    uint32_t optionalPipelinesReady = 0;
    uint32_t optionalPipelinesSkipped = 0;
    uint32_t distinctPrograms = 0;
    uint32_t modulesCreated = 0;
    uint32_t modulesCached = 0;
    uint32_t pipelinesCreated = 0;
    uint32_t pipelinesCached = 0;
    uint32_t failed = 0;
    ErrorCode firstError = ErrorCode::Ok;
    ShaderPackageErrorCode firstPackageError = ShaderPackageErrorCode::None;
    PackageWarmupTimings timings{};
};

struct PipelineSinkResult {
    rhi::RenderPipelineHandle handle{};
    bool fromCache = false;
    double createUs = 0.0;
};

// Non-owning sink connecting ShaderLibrary::WarmupPackageTier to the consolidated
// RenderCore PipelineCache without adding an upward link dependency from nova_shader_runtime.
struct PipelinePrewarmSink {
    void* context = nullptr;
    Result<rhi::PipelineLayoutHandle> (*resolveLayout)(
            void* context,
            const ShaderPackageManifest& manifest,
            size_t pipelineIndex) noexcept = nullptr;
    Result<PipelineSinkResult> (*getOrCreatePipeline)(
            void* context,
            const ShaderPackageManifest& manifest,
            size_t pipelineIndex,
            const rhi::RenderPipelineDesc& desc,
            PackageLeaseToken lease) noexcept = nullptr;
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

    // Formal v2 atomic package mount: validates all NVSH bundles against the v2 manifest
    // (rejecting BackendType::Auto, unknown versions, mismatched hashes/remaps), stages all
    // bundles atomically (preserving live library & leases on error), and returns a live lease.
    [[nodiscard]] Result<MountReport> MountPackageV2(
            const ShaderPackageManifest& manifest,
            Span<const NamedBundleBytes> bundles,
            PackageLeaseToken* outLease = nullptr,
            ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

    [[nodiscard]] Result<void> ReleasePackageLease(PackageLeaseToken lease) noexcept;
    [[nodiscard]] bool IsLeaseLive(PackageLeaseToken lease) const noexcept;
    [[nodiscard]] const LeaseRegistry& Leases() const noexcept { return m_leases; }

    // Tiered v2 prewarm separating module creation, program link/PSO creation, and full PSO readiness.
    // Selects highest declared slot count k fitting deviceLimits; legal-candidate driver failure
    // fails closed with shader_device (never silently masked by lower k).
    [[nodiscard]] Result<PackageWarmupReport> WarmupPackageTier(
            const ShaderPackageManifest& manifest,
            PackageLeaseToken lease,
            WarmupTier maxTier,
            StringView activeSceneId,
            const rhi::Limits& deviceLimits,
            const PipelinePrewarmSink& sink,
            PackageWarmupReport* outReport = nullptr,
            ShaderPackageDiagnostic* outDiag = nullptr,
            ShaderNowUsFn nowUs = nullptr,
            double manifestParseUs = 0.0) noexcept;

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
    rhi::GraphicsProfile m_graphicsProfile = rhi::GraphicsProfile::Invalid;
    uint32_t m_metalMinIosVersion = 0;
    uint32_t m_metalMslVersion = 0;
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
    LeaseRegistry m_leases;
    ShaderRuntimeStats m_stats{};
    bool m_initialized = false;
};

} // namespace nova::shader
