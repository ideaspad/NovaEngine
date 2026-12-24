#pragma once

#include <stdint.h>
#include <type_traits>

#include "metal_compute_draw.hpp"
#include "metal_contract.hpp"

namespace nova::rhi::metal {

// Host-executable Metal Player auto-mount & recovery parity contract (N03-M09 / ADR-0032).
// Verifies BOTH Classic Baseline and Enhanced Compute Metal player paths, Auto/CpuOnly/ForceGpu
// selection, mount ordering (bind presentation before catalog registration), and bounded 3-attempt
// device-lost recovery without catalog remounting or silent backend fallback.
// Strictly HOST CONTRACT ONLY on Windows/Linux; real Xcode 27 IPA signing & physical iPhone/iPad
// verification remain MAC-HANDOFF-REQUIRED.

inline constexpr u32 kMetalPlayerMinIosEncoded = 0x000F0000u; // iOS 15.0 (ADR-0031)
inline constexpr u32 kMetalPlayerMinMslEncoded = 0x00020400u; // MSL 2.4 (ADR-0031)
inline constexpr u32 kMetalPlayerMaxRecoveryAttempts = 3u;
inline constexpr i32 kMetalHostWorkerPolicyAuto = -1;
inline constexpr i32 kMetalHostWorkerPolicyInlineZero = 0;
inline constexpr i32 kMetalHostMaxWorkerThreads = 8;
inline constexpr u32 kMetalHostMaxStaticPlugins = 16u;
inline constexpr u32 kMetalHostPluginAbiMajor = 1u;

enum class MetalPresentationProfile : u8 {
    ClassicBaseline = 0u,
    EnhancedCompute = 1u,
};

enum class MetalVfxExecutionMode : u8 {
    Auto = 0u,
    CpuOnly = 1u,
    ForceGpu = 2u,
};

enum class MetalMountStage : u8 {
    Unmounted = 0u,
    DeviceOpened = 1u,
    ComputeConfigured = 2u,
    PresentationBound = 3u,
    CatalogMounted = 4u,
    Ready = 5u,
    Failed = 6u,
    Lost = 7u,
    Recovering = 8u,
};

enum class MetalPlayerParityError : u16 {
    Ok = 0u,
    ManifestUnsignedOrInvalid,
    BuildIdMismatch,
    BackendMismatch,
    DeviceAdmissionFailed,
    EnhancedBundleInvalid,
    ComputeRequiredButUnavailable,
    PresentationBindFailed,
    CatalogRegistrationFailed,
    DuplicateMountRejected,
    RebindBeforeDeviceReady,
    RecoveryAttemptsExhausted,
    RecoveryTickDrift,
    StaleEpochAfterRecovery,
    ClassicPathUnexpectedCompute,
    HostManifestInvalid,
    HostManifestWorkerPolicyInvalid,
    HostManifestUiThemeInvalid,
    HostManifestDynamicPluginUnsupported,
    HostManifestStaticPluginInvalid,
};

[[nodiscard]] inline const char* MetalPlayerParityErrorName(MetalPlayerParityError err) noexcept {
    switch (err) {
        case MetalPlayerParityError::Ok: return "Ok";
        case MetalPlayerParityError::ManifestUnsignedOrInvalid: return "ManifestUnsignedOrInvalid";
        case MetalPlayerParityError::BuildIdMismatch: return "BuildIdMismatch";
        case MetalPlayerParityError::BackendMismatch: return "BackendMismatch";
        case MetalPlayerParityError::DeviceAdmissionFailed: return "DeviceAdmissionFailed";
        case MetalPlayerParityError::EnhancedBundleInvalid: return "EnhancedBundleInvalid";
        case MetalPlayerParityError::ComputeRequiredButUnavailable: return "ComputeRequiredButUnavailable";
        case MetalPlayerParityError::PresentationBindFailed: return "PresentationBindFailed";
        case MetalPlayerParityError::CatalogRegistrationFailed: return "CatalogRegistrationFailed";
        case MetalPlayerParityError::DuplicateMountRejected: return "DuplicateMountRejected";
        case MetalPlayerParityError::RebindBeforeDeviceReady: return "RebindBeforeDeviceReady";
        case MetalPlayerParityError::RecoveryAttemptsExhausted: return "RecoveryAttemptsExhausted";
        case MetalPlayerParityError::RecoveryTickDrift: return "RecoveryTickDrift";
        case MetalPlayerParityError::StaleEpochAfterRecovery: return "StaleEpochAfterRecovery";
        case MetalPlayerParityError::ClassicPathUnexpectedCompute: return "ClassicPathUnexpectedCompute";
        case MetalPlayerParityError::HostManifestInvalid: return "HostManifestInvalid";
        case MetalPlayerParityError::HostManifestWorkerPolicyInvalid: return "HostManifestWorkerPolicyInvalid";
        case MetalPlayerParityError::HostManifestUiThemeInvalid: return "HostManifestUiThemeInvalid";
        case MetalPlayerParityError::HostManifestDynamicPluginUnsupported: return "HostManifestDynamicPluginUnsupported";
        case MetalPlayerParityError::HostManifestStaticPluginInvalid: return "HostManifestStaticPluginInvalid";
    }
    return "Unknown";
}

struct MetalNvshBundleMetadata {
    bool present = false;
    u32 bundleVersion = 0u;
    u32 variantCount = 0u;
    u32 minIosEncoded = 0u;
    u32 mslEncoded = 0u;
    bool isSimulatorTarget = false;
    bool digestValid = false;
    bool bindingsValid = false;
    u32 psoMaxThreadsPerThreadgroup = kGroupSize;
    u32 psoStaticThreadgroupMemoryBytes = 0u;
};

// Decoupled iOS host manifest preflight snapshot (Wave 6: runtime.workerThreads, ui.defaultTheme
// + ui/themes.json, and iOS static-only plugin policy). Zero dependency on shells/ios headers.
struct MetalHostManifestPreflight {
    bool enforce = false;
    bool parsedOk = false;
    bool workerValid = false;
    i32 requestedWorkerPolicy = 2;
    u32 effectiveWorkers = 0u;
    u32 hardwareConcurrency = 0u;
    bool workerClamped = false;
    bool uiThemeValid = true;
    bool hasDefaultTheme = false;
    bool hasThemesJson = false;
    bool dynamicPluginRejected = false;
    bool staticPluginsValid = true;
    u32 staticPluginCount = 0u;
    u32 staticPluginAbiMajor = kMetalHostPluginAbiMajor;
};

[[nodiscard]] constexpr MetalPlayerParityError ValidateMetalHostManifestPreflight(
    const MetalHostManifestPreflight& preflight) noexcept {
    if (!preflight.enforce) {
        return MetalPlayerParityError::Ok;
    }
    // Fail-closed iOS App Store static-only enforcement takes highest diagnostic precedence.
    if (preflight.dynamicPluginRejected) {
        return MetalPlayerParityError::HostManifestDynamicPluginUnsupported;
    }
    if (!preflight.workerValid ||
        preflight.requestedWorkerPolicy < kMetalHostWorkerPolicyAuto ||
        preflight.requestedWorkerPolicy > kMetalHostMaxWorkerThreads ||
        preflight.effectiveWorkers > static_cast<u32>(kMetalHostMaxWorkerThreads)) {
        return MetalPlayerParityError::HostManifestWorkerPolicyInvalid;
    }
    if (preflight.hardwareConcurrency > 0u) {
        const u32 avail = preflight.hardwareConcurrency > 1u ? (preflight.hardwareConcurrency - 1u) : 0u;
        const u32 maxCap = avail > static_cast<u32>(kMetalHostMaxWorkerThreads)
                               ? static_cast<u32>(kMetalHostMaxWorkerThreads)
                               : avail;
        if (preflight.effectiveWorkers > maxCap) {
            return MetalPlayerParityError::HostManifestWorkerPolicyInvalid;
        }
    }
    if (!preflight.uiThemeValid) {
        return MetalPlayerParityError::HostManifestUiThemeInvalid;
    }
    if (!preflight.staticPluginsValid ||
        preflight.staticPluginCount > kMetalHostMaxStaticPlugins ||
        (preflight.staticPluginCount > 0u && preflight.staticPluginAbiMajor != kMetalHostPluginAbiMajor)) {
        return MetalPlayerParityError::HostManifestStaticPluginInvalid;
    }
    if (!preflight.parsedOk) {
        return MetalPlayerParityError::HostManifestInvalid;
    }
    return MetalPlayerParityError::Ok;
}

struct MetalPlayerManifestDesc {
    bool manifestSigned = false;
    bool buildIdMatches = false;
    bool backendIsMetal = false;
    MetalPresentationProfile profile = MetalPresentationProfile::ClassicBaseline;
    MetalVfxExecutionMode vfxMode = MetalVfxExecutionMode::Auto;
    bool allowIndirectDraw = false;
    bool requireIndirectDraw = false;
    MetalNvshBundleMetadata computeBundle{};
    MetalHostManifestPreflight hostManifest{};
};

struct MetalPlayerMountCallbacks {
    bool presentationBindSucceeds = true;
    bool catalogRegisterSucceeds = true;
    bool deviceRebindSucceeds = true;
};

[[nodiscard]] constexpr bool IsValidEnhancedComputeBundle(const MetalNvshBundleMetadata& bundle) noexcept {
    return bundle.present && bundle.bundleVersion == 2u && bundle.variantCount == 3u &&
           bundle.minIosEncoded >= kMetalPlayerMinIosEncoded && bundle.mslEncoded >= kMetalPlayerMinMslEncoded &&
           !bundle.isSimulatorTarget && bundle.digestValid && bundle.bindingsValid;
}

class MetalPlayerMountSession {
public:
    MetalPlayerMountSession() noexcept = default;

    // Synchronous initial auto-mount sequence (ADR-0032 / shells/ios/package_mount.hpp):
    // 1. Verify signed manifest, buildId, and Metal backend.
    // 2. Open Metal device via 4-layer capability negotiation.
    // 3. ClassicBaseline: compute stays OFF; ForceGpu rejected.
    //    EnhancedCompute: validate NVSH v2 bundle + PSO threadgroup memory cap + Auto/CpuOnly/ForceGpu.
    // 4. Bind presentation BEFORE catalog registration so ForceGpu validates its live consumer.
    // 5. Register native catalog exactly once and emit Boot only on complete success.
    [[nodiscard]] MetalPlayerParityError MountInitial(const MetalPlayerManifestDesc& manifest,
                                                      const DeviceProbe& probe, u32 initialEpoch,
                                                      const MetalPlayerMountCallbacks& callbacks) noexcept {
        if (m_stage == MetalMountStage::Ready || m_stage == MetalMountStage::Recovering ||
            m_stage == MetalMountStage::Lost || m_catalogMountCount > 0u) {
            return MetalPlayerParityError::DuplicateMountRejected;
        }
        ResetTransientState();
        m_manifest = manifest;

        if (!manifest.manifestSigned) {
            return FailMount(MetalPlayerParityError::ManifestUnsignedOrInvalid);
        }
        if (!manifest.buildIdMatches) {
            return FailMount(MetalPlayerParityError::BuildIdMismatch);
        }
        if (!manifest.backendIsMetal) {
            return FailMount(MetalPlayerParityError::BackendMismatch);
        }

        // Wave 6 iOS host manifest preflight (workerThreads, ui.defaultTheme/themes.json,
        // and static-only plugin policy) MUST pass BEFORE opening Metal or registering catalog.
        const MetalPlayerParityError hostErr = ValidateMetalHostManifestPreflight(manifest.hostManifest);
        if (hostErr != MetalPlayerParityError::Ok) {
            return FailMount(hostErr);
        }
        if (manifest.hostManifest.enforce) {
            m_hostManifestValidated = true;
            m_effectiveWorkers = manifest.hostManifest.effectiveWorkers;
            m_staticPluginCount = manifest.hostManifest.staticPluginCount;
            m_uiThemeConfigured = manifest.hostManifest.hasDefaultTheme || manifest.hostManifest.hasThemesJson;
        }

        const MetalPlayerParityError devErr = OpenAndConfigureDevice(probe, initialEpoch);
        if (devErr != MetalPlayerParityError::Ok) {
            return FailMount(devErr);
        }

        // Strict ordering: bind presentation hooks BEFORE catalog registration.
        if (!callbacks.presentationBindSucceeds) {
            return FailMount(MetalPlayerParityError::PresentationBindFailed);
        }
        m_presentationBound = true;
        m_stage = MetalMountStage::PresentationBound;

        if (!callbacks.catalogRegisterSucceeds) {
            m_presentationBound = false;
            return FailMount(MetalPlayerParityError::CatalogRegistrationFailed);
        }
        ++m_catalogMountCount;
        m_stage = MetalMountStage::CatalogMounted;

        // Post-condition sanity: classic profile must NEVER advertise compute.
        if (manifest.profile == MetalPresentationProfile::ClassicBaseline &&
            (m_gpuComputeActive || m_session.caps.effectiveCompute)) {
            m_presentationBound = false;
            return FailMount(MetalPlayerParityError::ClassicPathUnexpectedCompute);
        }

        m_stage = MetalMountStage::Ready;
        m_bootNotified = true;
        m_canAcceptInput = true;
        m_lastError = MetalPlayerParityError::Ok;
        return MetalPlayerParityError::Ok;
    }

    // Convenience entry point wiring a parsed `nova::ios_host::IosHostManifestConfig` directly
    // into initial Metal Player auto-mount preflight without adding an engine -> shell include.
    template <typename IosHostManifestConfigT>
    [[nodiscard]] MetalPlayerParityError MountInitialWithHostManifest(
        const MetalPlayerManifestDesc& baseManifest, const IosHostManifestConfigT& hostConfig,
        const DeviceProbe& probe, u32 initialEpoch,
        const MetalPlayerMountCallbacks& callbacks) noexcept {
        MetalPlayerManifestDesc desc = baseManifest;
        desc.hostManifest.enforce = true;
        desc.hostManifest.parsedOk = hostConfig.parsedOk;
        desc.hostManifest.workerValid = hostConfig.workers.valid;
        desc.hostManifest.requestedWorkerPolicy = hostConfig.workers.requestedPolicy;
        desc.hostManifest.effectiveWorkers = hostConfig.workers.effectiveWorkers;
        desc.hostManifest.hardwareConcurrency = hostConfig.workers.hardwareConcurrency;
        desc.hostManifest.workerClamped = hostConfig.workers.clampedForPlatform;
        desc.hostManifest.uiThemeValid = hostConfig.uiTheme.valid;
        desc.hostManifest.hasDefaultTheme = hostConfig.uiTheme.hasDefaultTheme;
        desc.hostManifest.hasThemesJson = hostConfig.uiTheme.hasThemesJson;
        desc.hostManifest.dynamicPluginRejected = hostConfig.plugins.dynamicPluginRejected;
        desc.hostManifest.staticPluginsValid = hostConfig.plugins.valid;
        desc.hostManifest.staticPluginCount = hostConfig.plugins.count;
        desc.hostManifest.staticPluginAbiMajor = hostConfig.plugins.abiMajor;
        return MountInitial(desc, probe, initialEpoch, callbacks);
    }

    // Resets a failed initial mount so a fresh retry can run cleanly.
    void ResetAfterFailedMount() noexcept {
        if (m_stage == MetalMountStage::Failed || m_stage == MetalMountStage::Unmounted) {
            ResetTransientState();
            m_catalogMountCount = 0u;
            m_stage = MetalMountStage::Unmounted;
        }
    }

    // Mirrors shells/ios/ios_host.mm Lose(): invalidates active epoch/presentation, blocks input,
    // latches lostSimTick, and preserves catalog mount count (never remounts package on recovery).
    void OnDeviceLost(u64 lostSimTick) noexcept {
        m_session.MarkLost();
        m_presentationBound = false;
        m_gpuComputeActive = false;
        m_gpuIndirectActive = false;
        m_canAcceptInput = false;
        m_waitingForFirstVisibleFrame = false;
        m_lostSimTick = lostSimTick;
        m_stage = MetalMountStage::Lost;
    }

    // Bounded recovery attempt (max 3 consecutive attempts; never falls back to another backend).
    // Re-opens Metal device with strictly increasing epoch, re-binds device + presentation WITHOUT
    // re-mounting native package catalog, and verifies firstFrameSimTick == lostSimTick.
    [[nodiscard]] MetalPlayerParityError AttemptRecovery(const DeviceProbe& newProbe, u32 newEpoch,
                                                         const MetalPlayerMountCallbacks& callbacks,
                                                         u64 firstFrameSimTick) noexcept {
        if (m_stage != MetalMountStage::Lost && m_stage != MetalMountStage::Recovering) {
            return MetalPlayerParityError::RebindBeforeDeviceReady;
        }
        if (m_recoveryAttempts >= kMetalPlayerMaxRecoveryAttempts) {
            m_stage = MetalMountStage::Failed;
            m_lastError = MetalPlayerParityError::RecoveryAttemptsExhausted;
            return MetalPlayerParityError::RecoveryAttemptsExhausted;
        }
        ++m_recoveryAttempts;
        m_stage = MetalMountStage::Recovering;

        if (newEpoch == 0u || newEpoch <= m_lastActiveEpoch) {
            m_lastError = MetalPlayerParityError::StaleEpochAfterRecovery;
            return MetalPlayerParityError::StaleEpochAfterRecovery;
        }
        const MetalPlayerParityError devErr = OpenAndConfigureDevice(newProbe, newEpoch);
        if (devErr != MetalPlayerParityError::Ok) {
            m_session.MarkLost();
            m_stage = MetalMountStage::Recovering;
            m_lastError = devErr;
            return devErr;
        }
        if (!callbacks.deviceRebindSucceeds || !callbacks.presentationBindSucceeds) {
            m_session.MarkLost();
            m_stage = MetalMountStage::Recovering;
            m_lastError = MetalPlayerParityError::PresentationBindFailed;
            return MetalPlayerParityError::PresentationBindFailed;
        }
        if (firstFrameSimTick != m_lostSimTick) {
            m_session.MarkLost();
            m_stage = MetalMountStage::Recovering;
            m_lastError = MetalPlayerParityError::RecoveryTickDrift;
            return MetalPlayerParityError::RecoveryTickDrift;
        }

        m_presentationBound = true;
        m_waitingForFirstVisibleFrame = true;
        m_canAcceptInput = false; // Input remains blocked until first visible frame arrives.
        m_stage = MetalMountStage::Recovering;
        m_lastError = MetalPlayerParityError::Ok;
        return MetalPlayerParityError::Ok;
    }

    // Mirrors shells/ios/ios_host.mm first-display completion: unlocks input and resets attempt budget.
    [[nodiscard]] MetalPlayerParityError OnFirstVisibleFrame(u32 presentedEpoch) noexcept {
        if (!m_waitingForFirstVisibleFrame || m_stage != MetalMountStage::Recovering) {
            return MetalPlayerParityError::RebindBeforeDeviceReady;
        }
        if (presentedEpoch != m_session.deviceEpoch || !m_session.active) {
            return MetalPlayerParityError::StaleEpochAfterRecovery;
        }
        m_waitingForFirstVisibleFrame = false;
        m_recoveryAttempts = 0u;
        ++m_successfulRecoveries;
        m_canAcceptInput = true;
        m_stage = MetalMountStage::Ready;
        return MetalPlayerParityError::Ok;
    }

    [[nodiscard]] MetalPlayerParityError ValidateRuntimeEpoch(u32 epoch) const noexcept {
        if (m_stage != MetalMountStage::Ready || !m_session.active || m_session.lost) {
            return MetalPlayerParityError::RebindBeforeDeviceReady;
        }
        if (epoch == 0u || epoch != m_session.deviceEpoch) {
            return MetalPlayerParityError::StaleEpochAfterRecovery;
        }
        return MetalPlayerParityError::Ok;
    }

    [[nodiscard]] MetalMountStage Stage() const noexcept { return m_stage; }
    [[nodiscard]] MetalPlayerParityError LastError() const noexcept { return m_lastError; }
    [[nodiscard]] bool BootNotified() const noexcept { return m_bootNotified; }
    [[nodiscard]] bool CanAcceptInput() const noexcept { return m_canAcceptInput; }
    [[nodiscard]] bool IsPresentationBound() const noexcept { return m_presentationBound; }
    [[nodiscard]] bool IsGpuComputeActive() const noexcept { return m_gpuComputeActive; }
    [[nodiscard]] bool IsGpuIndirectActive() const noexcept { return m_gpuIndirectActive; }
    [[nodiscard]] bool DegradedToCpu() const noexcept { return m_degradedToCpu; }
    [[nodiscard]] bool IsHostManifestValidated() const noexcept { return m_hostManifestValidated; }
    [[nodiscard]] u32 EffectiveWorkers() const noexcept { return m_effectiveWorkers; }
    [[nodiscard]] u32 StaticPluginCount() const noexcept { return m_staticPluginCount; }
    [[nodiscard]] bool IsUiThemeConfigured() const noexcept { return m_uiThemeConfigured; }
    [[nodiscard]] u32 CatalogMountCount() const noexcept { return m_catalogMountCount; }
    [[nodiscard]] u32 RecoveryAttempts() const noexcept { return m_recoveryAttempts; }
    [[nodiscard]] u32 SuccessfulRecoveries() const noexcept { return m_successfulRecoveries; }
    [[nodiscard]] u32 ActiveEpoch() const noexcept { return m_session.active ? m_session.deviceEpoch : 0u; }
    [[nodiscard]] const DeviceSession& Session() const noexcept { return m_session; }

private:
    void ResetTransientState() noexcept {
        m_session = {};
        m_presentationBound = false;
        m_gpuComputeActive = false;
        m_gpuIndirectActive = false;
        m_degradedToCpu = false;
        m_bootNotified = false;
        m_canAcceptInput = false;
        m_waitingForFirstVisibleFrame = false;
        m_hostManifestValidated = false;
        m_effectiveWorkers = 0u;
        m_staticPluginCount = 0u;
        m_uiThemeConfigured = false;
        m_recoveryAttempts = 0u;
        m_lastActiveEpoch = 0u;
        m_lostSimTick = 0u;
        m_lastError = MetalPlayerParityError::Ok;
    }

    [[nodiscard]] MetalPlayerParityError FailMount(MetalPlayerParityError err) noexcept {
        m_session.MarkLost();
        m_presentationBound = false;
        m_gpuComputeActive = false;
        m_gpuIndirectActive = false;
        m_canAcceptInput = false;
        m_bootNotified = false;
        m_hostManifestValidated = false;
        m_effectiveWorkers = 0u;
        m_staticPluginCount = 0u;
        m_uiThemeConfigured = false;
        m_stage = MetalMountStage::Failed;
        m_lastError = err;
        return err;
    }

    [[nodiscard]] MetalPlayerParityError OpenAndConfigureDevice(const DeviceProbe& probe, u32 epoch) noexcept {
        if (!m_session.Open(probe, EnginePolicy{}, epoch)) {
            return MetalPlayerParityError::DeviceAdmissionFailed;
        }
        m_lastActiveEpoch = epoch;
        m_gpuComputeActive = false;
        m_gpuIndirectActive = false;
        m_degradedToCpu = false;
        m_stage = MetalMountStage::DeviceOpened;

        if (m_manifest.profile == MetalPresentationProfile::ClassicBaseline) {
            if (m_manifest.vfxMode == MetalVfxExecutionMode::ForceGpu) {
                return MetalPlayerParityError::ComputeRequiredButUnavailable;
            }
            return MetalPlayerParityError::Ok;
        }

        // EnhancedCompute profile.
        if (m_manifest.vfxMode == MetalVfxExecutionMode::CpuOnly) {
            return MetalPlayerParityError::Ok;
        }

        // Corrupted, simulator, or downgraded NVSH v2 compute bundles are ALWAYS rejected
        // (never silently masked by Auto fallback).
        if (!IsValidEnhancedComputeBundle(m_manifest.computeBundle)) {
            return MetalPlayerParityError::EnhancedBundleInvalid;
        }

        const CapabilityState computeCaps = ComputeDrawCaps(probe, m_manifest.allowIndirectDraw);
        const bool tgMemLive = probe.maxThreadgroupMemoryLength.origin == ValueOrigin::LiveQueried &&
                               probe.maxThreadgroupMemoryLength.value > 0u;
        const bool psoFits = tgMemLive &&
                             m_manifest.computeBundle.psoMaxThreadsPerThreadgroup >= kGroupSize &&
                             m_manifest.computeBundle.psoStaticThreadgroupMemoryBytes <=
                                 probe.maxThreadgroupMemoryLength.value;
        const bool indirectSatisfied = !m_manifest.requireIndirectDraw || computeCaps.effectiveDrawIndexedIndirect;

        if (!computeCaps.ready || !computeCaps.effectiveCompute || !computeCaps.effectiveStorageBuffer ||
            computeCaps.effectiveCaps.limits.maxComputeWorkgroupSizeX < kGroupSize || !psoFits ||
            !indirectSatisfied) {
            if (m_manifest.vfxMode == MetalVfxExecutionMode::ForceGpu) {
                return MetalPlayerParityError::ComputeRequiredButUnavailable;
            }
            // Auto mode degrades cleanly to baseline CPU path on capability/PSO shortfall.
            m_degradedToCpu = true;
            return MetalPlayerParityError::Ok;
        }

        m_session.caps = computeCaps;
        m_gpuComputeActive = true;
        m_gpuIndirectActive = computeCaps.effectiveDrawIndexedIndirect;
        m_stage = MetalMountStage::ComputeConfigured;
        return MetalPlayerParityError::Ok;
    }

    MetalPlayerManifestDesc m_manifest{};
    DeviceSession m_session{};
    MetalMountStage m_stage = MetalMountStage::Unmounted;
    MetalPlayerParityError m_lastError = MetalPlayerParityError::Ok;
    u32 m_catalogMountCount = 0u;
    u32 m_recoveryAttempts = 0u;
    u32 m_successfulRecoveries = 0u;
    u32 m_lastActiveEpoch = 0u;
    u64 m_lostSimTick = 0u;
    u32 m_effectiveWorkers = 0u;
    u32 m_staticPluginCount = 0u;
    bool m_hostManifestValidated = false;
    bool m_uiThemeConfigured = false;
    bool m_presentationBound = false;
    bool m_gpuComputeActive = false;
    bool m_gpuIndirectActive = false;
    bool m_degradedToCpu = false;
    bool m_bootNotified = false;
    bool m_canAcceptInput = false;
    bool m_waitingForFirstVisibleFrame = false;
};

static_assert(std::is_trivially_destructible_v<MetalPlayerMountSession>,
              "MetalPlayerMountSession must hold zero heap allocations");

} // namespace nova::rhi::metal
