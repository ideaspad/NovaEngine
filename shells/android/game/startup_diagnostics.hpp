#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#if defined(NOVA_ANDROID_VULKAN) || defined(NOVA_STARTUP_DIAGNOSTICS_WITH_VULKAN_REQUIREMENTS)
#include "vulkan_requirements.hpp"
#endif

#if !defined(NOVA_ANDROID_DISABLE_EXTENSION_LOADER)
#if defined(NOVA_ANDROID_WITH_EXTENSION_LOADER) && NOVA_ANDROID_WITH_EXTENSION_LOADER
#define NOVA_ANDROID_HAS_EXTENSION_LOADER_HEADER 1
#elif defined(__has_include)
#if __has_include("../../../engine/extension/nova_extension_loader.h")
#define NOVA_ANDROID_HAS_EXTENSION_LOADER_HEADER 1
#endif
#endif
#endif

#if defined(NOVA_ANDROID_HAS_EXTENSION_LOADER_HEADER) && NOVA_ANDROID_HAS_EXTENSION_LOADER_HEADER
#include "../../../engine/extension/nova_extension_loader.h"
#endif

namespace nova::android_game {

// RFC-0017 §3 raw capability state. Unqueried is never collapsed into Unsupported.
enum class FeatureSupport : uint8_t {
    Unqueried = 0,
    Supported = 1,
    Unsupported = 2,
    QueryFailed = 3,
};

enum class StartupBackend : uint8_t {
    GLES3 = 0,
    Vulkan = 1,
};

enum class StartupPolicy : uint8_t {
    Unready = 0,
    GLES3 = 1,
    Classic = 2,
    Modern = 3,
    Enhanced = 4,
};

enum class StartupFailureStage : uint8_t {
    None = 0,
    Window = 1,
    Profile = 2,
    Loader = 3,
    Instance = 4,
    Validation = 5,
    Surface = 6,
    Adapters = 7,
    LogicalDevice = 8,
    Dispatch = 9,
    Allocator = 10,
    Gles3Device = 11,
    Swapchain = 12,
};

enum class StartupOutcome : uint8_t {
    Ready = 0,
    RetrySurface = 1,
    Failed = 2,
};

enum StartupRestrictionBits : uint32_t {
    kRestrictNone = 0u,
    kRestrictInvalidWindow = 1u << 0,
    kRestrictInvalidExtent = 1u << 1,
    kRestrictProfileMismatch = 1u << 2,
    kRestrictLoaderBelow11 = 1u << 3,
    kRestrictLoaderBelow13 = 1u << 4,
    kRestrictMissingInstanceExt = 1u << 5,
    kRestrictMissingValidation = 1u << 6,
    kRestrictMissingSurfaceCaps2 = 1u << 7,
    kRestrictMissingSurfaceMaint1 = 1u << 8,
    kRestrictNoEligibleAdapter = 1u << 9,
    kRestrictDeviceBelow13 = 1u << 10,
    kRestrictMissingSwapchainMaint1 = 1u << 11,
    kRestrictMissingPresentFences = 1u << 12,
    kRestrictMissingDynamicRendering = 1u << 13,
    kRestrictMissingSync2 = 1u << 14,
    kRestrictMissingTimeline = 1u << 15,
    kRestrictDriverRestriction = 1u << 16,
    kRestrictGles3Unavailable = 1u << 17,
    kRestrictSwapchainUnavailable = 1u << 18,
};

struct VulkanRawSupport {
    FeatureSupport loader11 = FeatureSupport::Unqueried;
    FeatureSupport loader13 = FeatureSupport::Unqueried;
    FeatureSupport surface = FeatureSupport::Unqueried;
    FeatureSupport androidSurface = FeatureSupport::Unqueried;
    FeatureSupport surfaceCaps2 = FeatureSupport::Unqueried;
    FeatureSupport surfaceMaint1 = FeatureSupport::Unqueried;
    FeatureSupport device11 = FeatureSupport::Unqueried;
    FeatureSupport device13 = FeatureSupport::Unqueried;
    FeatureSupport swapchain = FeatureSupport::Unqueried;
    FeatureSupport swapchainMaint1 = FeatureSupport::Unqueried;
    FeatureSupport dynamicRendering = FeatureSupport::Unqueried;
    FeatureSupport sync2 = FeatureSupport::Unqueried;
    FeatureSupport timeline = FeatureSupport::Unqueried;
    FeatureSupport presentFences = FeatureSupport::Unqueried;
    FeatureSupport graphicsPresent = FeatureSupport::Unqueried;
    FeatureSupport surfaceColor = FeatureSupport::Unqueried;
    FeatureSupport formats = FeatureSupport::Unqueried;
};

struct Gles3RawSupport {
    FeatureSupport window = FeatureSupport::Unqueried;
    FeatureSupport egl = FeatureSupport::Unqueried;
    FeatureSupport gles3 = FeatureSupport::Unqueried;
    FeatureSupport swapchain = FeatureSupport::Unqueried;
};

struct VulkanStartupInput {
    uint64_t runId = 0;
    uint32_t deviceGeneration = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool windowValid = false;
    bool profileMismatch = false;
    bool deviceCreated = false;
    bool swapchainCreated = false;
    StartupOutcome outcome = StartupOutcome::Failed;

    uint8_t stage = 0;
    uint32_t loaderVersion = 0;
    uint32_t instanceVersion = 0;
    uint32_t enabledVersion = 0;
    uint32_t availableInstance = 0;
    uint32_t missingInstance = 0;
    uint32_t adapterCount = 0;
    uint32_t examined = 0;
    uint32_t selected = UINT32_MAX;
    bool enhanced = false;
    bool hasAdapter = false;
    uint32_t adapterApiVersion = 0;
    uint32_t adapterAvailable = 0;
    uint32_t extraRestrictions = kRestrictNone;
};

struct Gles3StartupInput {
    uint64_t runId = 0;
    uint32_t deviceGeneration = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool windowValid = false;
    bool profileMismatch = false;
    bool deviceCreated = false;
    bool swapchainCreated = false;
    StartupOutcome outcome = StartupOutcome::Failed;
    uint32_t extraRestrictions = kRestrictNone;
};

struct StartupDiagnosticRecord {
    uint64_t runId = 0;
    uint32_t deviceGeneration = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    StartupBackend backend = StartupBackend::GLES3;
    VulkanRawSupport vulkanRaw{};
    Gles3RawSupport gles3Raw{};
    StartupPolicy candidate = StartupPolicy::Unready;
    uint32_t restrictions = kRestrictNone;
    StartupPolicy enabledPolicy = StartupPolicy::Unready;
    bool swapchainEnabled = false;
    StartupPolicy finalPolicy = StartupPolicy::Unready;
    StartupFailureStage firstFailedStage = StartupFailureStage::None;
    StartupOutcome outcome = StartupOutcome::Failed;
};

[[nodiscard]] char FeatureSupportChar(FeatureSupport state) noexcept;
[[nodiscard]] const char* StartupBackendName(StartupBackend backend) noexcept;
[[nodiscard]] const char* StartupCandidateName(StartupPolicy policy) noexcept;
[[nodiscard]] const char* StartupFinalPolicyName(StartupPolicy policy) noexcept;
[[nodiscard]] const char* StartupEnabledSetName(StartupBackend backend, StartupPolicy enabledPolicy,
                                                bool swapchainEnabled) noexcept;
[[nodiscard]] const char* StartupFailureStageName(StartupFailureStage stage) noexcept;
[[nodiscard]] const char* StartupOutcomeName(StartupOutcome outcome) noexcept;

[[nodiscard]] StartupDiagnosticRecord BuildVulkanStartupRecord(const VulkanStartupInput& input) noexcept;
[[nodiscard]] StartupDiagnosticRecord BuildGles3StartupRecord(const Gles3StartupInput& input) noexcept;

// Writes a single-line structured log (RFC-0017 §3) into out[0..capacity-1], always null-terminating
// when capacity > 0. Returns the full length required (excluding null terminator), like snprintf.
[[nodiscard]] size_t FormatStartupDiagnosticLine(const StartupDiagnosticRecord& record, char* out,
                                                 size_t capacity) noexcept;

// ---------------------------------------------------------------------------
// Wave 5 Android Native Host Manifest Parity (strictly zero-STL per ADR-0012):
//   - Optional runtime.workerThreads (0..8 or "auto")
//   - Optional ui.defaultTheme (validated safe theme ID) + optional themesJson / inline themes
//   - Optional plugins[] (strictly relative `.so` paths, optional C entry symbol & SHA-256 preflight)
//   - Structured host manifest startup diagnostics + Wave 3 nova_extension_loader.h integration
// ---------------------------------------------------------------------------

inline constexpr int32_t kAndroidWorkerPolicyAuto = -1;
inline constexpr int32_t kAndroidWorkerPolicyInlineZero = 0;
inline constexpr int32_t kAndroidMaxWorkerThreads = 8;
inline constexpr int32_t kAndroidDefaultWorkerThreads = 2;

inline constexpr size_t kMaxAndroidManifestJsonBytes = 1024u * 1024u;
inline constexpr size_t kMaxAndroidThemeIdBytes = 64u;
inline constexpr size_t kMaxAndroidThemesJsonPathBytes = 256u;
inline constexpr uint32_t kMaxAndroidManifestPlugins = 16u;
inline constexpr size_t kMaxAndroidPluginIdBytes = 64u;
inline constexpr size_t kMaxAndroidPluginPathBytes = 256u;
inline constexpr size_t kMaxAndroidPluginSymbolBytes = 128u;
inline constexpr size_t kMaxAndroidPluginDiagnosticBytes = 256u;
inline constexpr size_t kMaxAndroidPluginFileBytes = 64u * 1024u * 1024u;
inline constexpr size_t kAndroidPluginSha256Bytes = 32u;
inline constexpr size_t kAndroidPluginSha256HexLen = 64u;

// Mirrors NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_DOMAIN_ALLOC.
inline constexpr uint32_t kAndroidDefaultPluginCapabilities = (1u << 0) | (1u << 2);

enum class ManifestParseStatus : uint8_t {
    Ok = 0,
    MalformedJson = 1,
    InvalidWorkerThreads = 2,
    InvalidThemeId = 3,
    InvalidThemesJsonPath = 4,
    ConflictingThemesJsonPath = 5,
    InvalidPluginsArray = 6,
    TooManyPlugins = 7,
    InvalidPluginId = 8,
    DuplicatePluginId = 9,
    UnsafePluginPath = 10,
    InvalidPluginSymbol = 11,
    InvalidPluginSha256 = 12,
    InvalidPluginCapabilities = 13,
    ManifestMismatch = 14,
};

struct AndroidPluginSha256 {
    uint8_t bytes[kAndroidPluginSha256Bytes]{};

    [[nodiscard]] bool IsZero() const noexcept {
        uint8_t acc = 0u;
        for (size_t i = 0u; i < kAndroidPluginSha256Bytes; ++i) {
            acc |= bytes[i];
        }
        return acc == 0u;
    }

    [[nodiscard]] bool Equals(const AndroidPluginSha256& other) const noexcept {
        uint8_t diff = 0u;
        for (size_t i = 0u; i < kAndroidPluginSha256Bytes; ++i) {
            diff |= static_cast<uint8_t>(bytes[i] ^ other.bytes[i]);
        }
        return diff == 0u;
    }
};

struct AndroidWorkerThreadManifest {
    bool hasRuntimeBlock = false;
    bool hasWorkerThreads = false;
    int32_t requestedPolicy = kAndroidDefaultWorkerThreads;
    uint32_t effectiveWorkers = 0u;
    uint32_t hardwareConcurrency = 0u;
    bool clampedForPlatform = false;
    bool valid = false;
};

struct AndroidUiThemeManifest {
    bool hasUiBlock = false;
    bool hasDefaultTheme = false;
    bool hasThemesJson = false;
    bool hasInlineThemes = false;
    char defaultTheme[kMaxAndroidThemeIdBytes]{};
    char themesJsonPath[kMaxAndroidThemesJsonPathBytes]{};
};

struct AndroidPluginManifestEntry {
    char id[kMaxAndroidPluginIdBytes]{};
    char path[kMaxAndroidPluginPathBytes]{};
    char symbol[kMaxAndroidPluginSymbolBytes]{};
    bool hasSha256 = false;
    AndroidPluginSha256 expectedSha256{};
    char expectedSha256Hex[kAndroidPluginSha256HexLen + 1u]{};
    uint32_t requiredCapabilities = kAndroidDefaultPluginCapabilities;
};

struct AndroidPluginManifest {
    bool present = false;
    uint32_t count = 0u;
    AndroidPluginManifestEntry entries[kMaxAndroidManifestPlugins]{};
};

struct AndroidHostManifest {
    AndroidWorkerThreadManifest workers{};
    AndroidUiThemeManifest uiTheme{};
    AndroidPluginManifest plugins{};
};

struct AndroidManifestParseResult {
    ManifestParseStatus status = ManifestParseStatus::Ok;
    uint32_t errorIndex = 0u;
    char diagnostic[kMaxAndroidPluginDiagnosticBytes]{};

    [[nodiscard]] bool IsOk() const noexcept { return status == ManifestParseStatus::Ok; }
};

struct AndroidHostManifestDiagnostics {
    bool manifestParsed = false;
    bool workerFromManifest = false;
    int32_t requestedWorkerPolicy = kAndroidDefaultWorkerThreads;
    uint32_t activeWorkers = 0u;
    uint32_t hardwareConcurrency = 0u;
    bool workerClamped = false;
    bool uiThemeConfigured = false;
    bool uiThemeMounted = false;
    char defaultTheme[kMaxAndroidThemeIdBytes]{};
    bool pluginManifestPresent = false;
    uint32_t declaredPluginCount = 0u;
    uint32_t loadedPluginCount = 0u;
    uint32_t unloadedPluginCount = 0u;
    int32_t pluginLastStatus = 0;
    char pluginDiagnostic[kMaxAndroidPluginDiagnosticBytes]{};
};

[[nodiscard]] const char* ManifestParseStatusName(ManifestParseStatus status) noexcept;

// Strict identifier, path, and digest validators (parity with Windows DX12 Waves 2 & 4).
[[nodiscard]] bool ValidateAndroidUiThemeId(const char* themeId, size_t len) noexcept;
[[nodiscard]] bool ValidateAndroidSafeRelativePath(const char* relPath, size_t len) noexcept;
[[nodiscard]] bool ValidateAndroidPluginId(const char* pluginId, size_t len) noexcept;
[[nodiscard]] bool ValidateAndroidPluginSymbol(const char* symbol, size_t len) noexcept;
// Strict relative `.so` validator: rejects `..`, `.`, leading `/` or `\`, backslashes,
// drive letters/`:`, empty segments `//`, control chars, empty stem, and non-`.so` suffixes.
[[nodiscard]] bool ValidateAndroidPluginRelativeSoPath(const char* relPath, size_t len) noexcept;

// Pure FIPS 180-4 SHA-256 (zero STL, zero heap allocations).
[[nodiscard]] bool ParseAndroidSha256Hex(const char* hex64, size_t len, AndroidPluginSha256& out) noexcept;
void ComputeAndroidSha256(const uint8_t* data, size_t len, AndroidPluginSha256& out) noexcept;
[[nodiscard]] bool ComputeAndroidFileSha256(const char* filePath, AndroidPluginSha256& out,
                                            char* outDiag, size_t diagCap) noexcept;

// Worker thread policy parsing and deterministic native resolution.
[[nodiscard]] bool ParseAndroidWorkerThreadsValue(const char* valueJson, size_t len,
                                                  int32_t& outPolicy) noexcept;
[[nodiscard]] bool ResolveAndroidWorkerPolicy(int32_t policy, uint32_t hardwareConcurrency,
                                              AndroidWorkerThreadManifest& outResolved) noexcept;

// Parses optional `runtime.workerThreads`, `ui.defaultTheme` (plus `ui.themesJson`, `ui.themes`,
// `runtime2d.uiThemesJson`, `uiThemesJson`), and `plugins[]` from a manifest JSON document.
// Fail-closed on malformed JSON, duplicate keys, out-of-range workerThreads, invalid theme IDs,
// path traversal, non-`.so` paths, duplicate plugin IDs, invalid symbols, or invalid SHA-256 hex.
[[nodiscard]] AndroidManifestParseResult ParseAndroidHostManifest(
    const char* manifestJson, size_t len, AndroidHostManifest& outManifest,
    int32_t defaultWorkerPolicy = kAndroidDefaultWorkerThreads,
    uint32_t hardwareConcurrency = 0u) noexcept;

// Extracts the raw top-level `"ui"` JSON object slice (if present) for Runtime2D theme auto-mount.
[[nodiscard]] bool ExtractAndroidManifestUiObjectSlice(const char* manifestJson, size_t len,
                                                       const char*& outSlice, size_t& outSliceLen) noexcept;

[[nodiscard]] bool SameAndroidHostManifest(const AndroidHostManifest& a,
                                           const AndroidHostManifest& b) noexcept;

// Formats a single-line structured host manifest diagnostic log (zero heap allocation).
// Always null-terminates when capacity > 0; returns required length like snprintf.
[[nodiscard]] size_t FormatHostManifestDiagnosticLine(const AndroidHostManifestDiagnostics& diag,
                                                      char* out, size_t capacity) noexcept;

#if defined(NOVA_ANDROID_HAS_EXTENSION_LOADER_HEADER) && NOVA_ANDROID_HAS_EXTENSION_LOADER_HEADER

static_assert(kAndroidDefaultPluginCapabilities ==
                  (NOVA_HOST_CAP_LANGUAGE_REGISTRY | NOVA_HOST_CAP_DOMAIN_ALLOC),
              "Android default plugin capability mask must match nova_extension_api.h");

struct AndroidLoadedPluginSlot {
    bool active = false;
    char id[kMaxAndroidPluginIdBytes]{};
    char resolvedPath[NOVA_DYNAMIC_PATH_CAPACITY]{};
    NovaExtensionHost host{};
    NovaExtensionToken token{};
    NovaDynamicLibrary library{};
    NovaNegotiationResult negotiation{};
};

struct AndroidPluginSession {
    uint32_t loadedCount = 0u;
    AndroidLoadedPluginSlot slots[kMaxAndroidManifestPlugins]{};
};

struct AndroidPluginUnloadReport {
    uint32_t unloadedCount = 0u;
    uint32_t failedCount = 0u;
    char unloadedIds[kMaxAndroidManifestPlugins][kMaxAndroidPluginIdBytes]{};
};

namespace plugin_detail {

inline void CopyBoundedCstr(char* dst, size_t cap, const char* src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    const size_t len = strlen(src);
    const size_t n = len < (cap - 1u) ? len : (cap - 1u);
    if (n > 0u) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

[[nodiscard]] inline bool BoundedStrLen(const char* src, size_t cap, size_t& outLen) noexcept {
    outLen = 0u;
    if (src == nullptr || cap == 0u) {
        return false;
    }
    for (size_t i = 0u; i < cap; ++i) {
        if (src[i] == '\0') {
            outLen = i;
            return true;
        }
    }
    return false;
}

[[nodiscard]] inline bool JoinRootAndRelativePath(char* out, size_t cap, const char* rootDir,
                                                  const char* relPath) noexcept {
    if (out == nullptr || cap < 4u || rootDir == nullptr || relPath == nullptr) {
        return false;
    }
    const size_t rootLen = strlen(rootDir);
    const size_t relLen = strlen(relPath);
    if (rootLen == 0u || relLen == 0u) {
        return false;
    }
    if (relPath[0] == '/' || relPath[0] == '\\') {
        return false;
    }
    const bool hasSep = (rootDir[rootLen - 1u] == '/' || rootDir[rootLen - 1u] == '\\');
    const size_t need = rootLen + (hasSep ? 0u : 1u) + relLen;
    if (need >= cap) {
        return false;
    }
    memcpy(out, rootDir, rootLen);
    size_t pos = rootLen;
    if (!hasSep) {
        out[pos++] = '/';
    }
    memcpy(out + pos, relPath, relLen);
    out[pos + relLen] = '\0';
    return true;
}

struct Sha256PreflightContext {
    bool checkSha256 = false;
    AndroidPluginSha256 expectedSha256{};
};

} // namespace plugin_detail

// Wave 3 NovaDynamicPluginValidateFn hook invoked BEFORE dlopen (Android/POSIX) or LoadLibraryW (Win32).
inline int32_t AndroidPluginSha256PreflightValidator(const char* libraryPath, uint32_t libraryPathLen,
                                                     void* userData, char* outDiagnostic,
                                                     uint32_t diagnosticCapacity) noexcept {
    if (libraryPath == nullptr || libraryPathLen == 0u || userData == nullptr) {
        plugin_detail::CopyBoundedCstr(outDiagnostic, diagnosticCapacity,
                                       "invalid SHA-256 preflight arguments");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    const auto* ctx = static_cast<const plugin_detail::Sha256PreflightContext*>(userData);
    if (!ctx->checkSha256) {
        return NOVA_EXT_OK;
    }
    AndroidPluginSha256 actual{};
    if (!ComputeAndroidFileSha256(libraryPath, actual, outDiagnostic, diagnosticCapacity)) {
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    if (!actual.Equals(ctx->expectedSha256)) {
        plugin_detail::CopyBoundedCstr(outDiagnostic, diagnosticCapacity,
                                       "plugin SHA-256 digest mismatch (preflight rejected)");
        return NOVA_EXT_ERR_VALIDATION_FAILED;
    }
    return NOVA_EXT_OK;
}

// Strict reverse-order (LIFO) shutdown unload: revokes host tokens and closes OS handles via
// Wave 3 NovaDynamicPlugin_Close (dlclose on Android/POSIX, FreeLibrary on Win32). Idempotent.
inline void UnloadAndroidPluginSession(AndroidPluginSession& session,
                                       AndroidPluginUnloadReport* outReport = nullptr) noexcept {
    if (outReport != nullptr) {
        *outReport = AndroidPluginUnloadReport{};
    }
    for (uint32_t i = session.loadedCount; i > 0u; --i) {
        AndroidLoadedPluginSlot& slot = session.slots[i - 1u];
        if (!slot.active) {
            continue;
        }
        NovaExtensionHost_RevokeToken(&slot.host, &slot.token);
        const int32_t closeStatus = NovaDynamicPlugin_Close(&slot.library);
        if (outReport != nullptr) {
            if (closeStatus == NOVA_EXT_OK) {
                if (outReport->unloadedCount < kMaxAndroidManifestPlugins) {
                    plugin_detail::CopyBoundedCstr(outReport->unloadedIds[outReport->unloadedCount],
                                                   kMaxAndroidPluginIdBytes, slot.id);
                }
                ++outReport->unloadedCount;
            } else {
                ++outReport->failedCount;
            }
        }
        slot.active = false;
    }
    session.loadedCount = 0u;
}

// Loads and negotiates all manifest `.so` plugins relative to `pluginRootDir` via Wave 3
// NovaDynamicPlugin_LoadIntoHost (running SHA-256 preflight BEFORE dlopen/LoadLibraryW).
// On ANY failure, rolls back all previously loaded plugins in strict reverse LIFO order.
[[nodiscard]] inline int32_t LoadAndroidPluginSession(const AndroidPluginManifest& manifest,
                                                      const char* pluginRootDir,
                                                      AndroidPluginSession& outSession,
                                                      char* outDiag, size_t outDiagCap) noexcept {
    if (outDiag != nullptr && outDiagCap > 0u) {
        outDiag[0] = '\0';
    }
    if (outSession.loadedCount > 0u) {
        UnloadAndroidPluginSession(outSession, nullptr);
    }
    if (!manifest.present || manifest.count == 0u) {
        plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "none");
        return NOVA_EXT_OK;
    }
    if (manifest.count > kMaxAndroidManifestPlugins) {
        plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "manifest plugin count exceeds capacity");
        return NOVA_EXT_ERR_OUT_OF_CAPACITY;
    }
    if (pluginRootDir == nullptr || pluginRootDir[0] == '\0') {
        plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "missing pluginRootDir for Android plugin load");
        return NOVA_EXT_ERR_INVALID_ARGUMENT;
    }

    NovaExtensionHostProfile hostProfile{};
    NovaExtensionHost_FillDefaultProfile(&hostProfile);

    for (uint32_t i = 0u; i < manifest.count; ++i) {
        const AndroidPluginManifestEntry& entry = manifest.entries[i];
        size_t idLen = 0u;
        size_t pathLen = 0u;
        size_t symLen = 0u;
        if (!plugin_detail::BoundedStrLen(entry.id, sizeof(entry.id), idLen) ||
            !plugin_detail::BoundedStrLen(entry.path, sizeof(entry.path), pathLen) ||
            !plugin_detail::BoundedStrLen(entry.symbol, sizeof(entry.symbol), symLen) ||
            !ValidateAndroidPluginId(entry.id, idLen) ||
            !ValidateAndroidPluginRelativeSoPath(entry.path, pathLen)) {
            UnloadAndroidPluginSession(outSession, nullptr);
            plugin_detail::CopyBoundedCstr(outDiag, outDiagCap,
                                           "plugin entry failed id or relative .so path validation");
            return NOVA_EXT_ERR_VALIDATION_FAILED;
        }
        for (uint32_t prev = 0u; prev < i; ++prev) {
            if (strcmp(outSession.slots[prev].id, entry.id) == 0) {
                UnloadAndroidPluginSession(outSession, nullptr);
                plugin_detail::CopyBoundedCstr(outDiag, outDiagCap,
                                               "duplicate plugin id rejected before load");
                return NOVA_EXT_ERR_VALIDATION_FAILED;
            }
        }
        if (symLen > 0u && !ValidateAndroidPluginSymbol(entry.symbol, symLen)) {
            UnloadAndroidPluginSession(outSession, nullptr);
            plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "plugin entry failed symbol validation");
            return NOVA_EXT_ERR_VALIDATION_FAILED;
        }

        AndroidLoadedPluginSlot& slot = outSession.slots[i];
        slot = AndroidLoadedPluginSlot{};
        if (!plugin_detail::JoinRootAndRelativePath(slot.resolvedPath, sizeof(slot.resolvedPath),
                                                    pluginRootDir, entry.path)) {
            UnloadAndroidPluginSession(outSession, nullptr);
            plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "resolved plugin path exceeds capacity");
            return NOVA_EXT_ERR_INVALID_ARGUMENT;
        }
        plugin_detail::CopyBoundedCstr(slot.id, sizeof(slot.id), entry.id);

        NovaExtensionHost_Init(&slot.host);
        NovaExtensionToken* tok = NovaExtensionHost_IssueToken(&slot.host, &slot.token);
        NovaExtensionInitInfo initInfo{};
        NovaExtensionHost_FillInitInfo(&slot.host, tok, &initInfo);

        NovaPluginContract contract{};
        contract.struct_size = static_cast<uint32_t>(sizeof(contract));
        contract.min_host_abi = {NOVA_EXT_ABI_MAJOR, 0u};
        contract.max_host_abi = {NOVA_EXT_ABI_MAJOR, NOVA_EXT_ABI_MINOR};
        contract.required_capabilities = entry.requiredCapabilities;
        contract.optional_features = 0u;

        plugin_detail::Sha256PreflightContext preflight{};
        preflight.checkSha256 = entry.hasSha256;
        preflight.expectedSha256 = entry.expectedSha256;

        NovaDynamicPluginSpec spec{};
        spec.struct_size = static_cast<uint32_t>(sizeof(spec));
        spec.library_path = slot.resolvedPath;
        spec.library_path_len = static_cast<uint32_t>(strlen(slot.resolvedPath));
        if (entry.symbol[0] != '\0') {
            spec.entry_symbol = entry.symbol;
            spec.entry_symbol_len = static_cast<uint32_t>(strlen(entry.symbol));
        }
        spec.validate_pre_load = &AndroidPluginSha256PreflightValidator;
        spec.validator_user_data = &preflight;

        const int32_t status = NovaDynamicPlugin_LoadIntoHost(
            &slot.host, &initInfo, &hostProfile, &contract, &spec, &slot.library, &slot.negotiation);
        if (status != NOVA_EXT_OK) {
            const char* diagSrc = slot.negotiation.diagnostic[0] != '\0'
                                      ? slot.negotiation.diagnostic
                                      : NovaDynamicPlugin_Diagnostic(&slot.library);
            if (diagSrc != nullptr && diagSrc[0] != '\0') {
                plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, diagSrc);
            } else {
                plugin_detail::CopyBoundedCstr(outDiag, outDiagCap, "Android .so plugin load/negotiation failed");
            }
            NovaExtensionHost_RevokeToken(&slot.host, &slot.token);
            UnloadAndroidPluginSession(outSession, nullptr);
            return status;
        }

        slot.active = true;
        outSession.loadedCount = i + 1u;
    }

    if (outDiag != nullptr && outDiagCap > 0u) {
        snprintf(outDiag, outDiagCap, "loaded %u plugin(s)", static_cast<unsigned>(outSession.loadedCount));
    }
    return NOVA_EXT_OK;
}

#endif // NOVA_ANDROID_HAS_EXTENSION_LOADER_HEADER

#if defined(NOVA_ANDROID_VULKAN) || defined(NOVA_STARTUP_DIAGNOSTICS_WITH_VULKAN_REQUIREMENTS)
[[nodiscard]] inline VulkanStartupInput MakeVulkanStartupInput(
    uint64_t runId, uint32_t deviceGeneration, uint32_t width, uint32_t height, bool windowValid,
    bool profileMismatch, bool deviceCreated, bool swapchainCreated, StartupOutcome outcome,
    const rhi::vulkan::Startup& startup, uint32_t extraRestrictions = kRestrictNone) noexcept {
    VulkanStartupInput in{};
    in.runId = runId;
    in.deviceGeneration = deviceGeneration;
    in.width = width;
    in.height = height;
    in.windowValid = windowValid;
    in.profileMismatch = profileMismatch;
    in.deviceCreated = deviceCreated;
    in.swapchainCreated = swapchainCreated;
    in.outcome = outcome;
    in.stage = static_cast<uint8_t>(startup.stage);
    in.loaderVersion = startup.loaderVersion;
    in.instanceVersion = startup.instanceVersion;
    in.enabledVersion = startup.enabledVersion;
    in.availableInstance = startup.availableInstance;
    in.missingInstance = startup.missingInstance;
    in.adapterCount = startup.adapterCount;
    in.examined = startup.examined;
    in.selected = startup.selected;
    in.enhanced = startup.enhanced;
    in.extraRestrictions = extraRestrictions;
    const uint32_t idx = (startup.selected < startup.examined && startup.selected < rhi::vulkan::Startup::kMaxAdapters)
                             ? startup.selected
                             : (startup.examined > 0 ? 0u : UINT32_MAX);
    if (idx < startup.examined && idx < rhi::vulkan::Startup::kMaxAdapters) {
        in.hasAdapter = true;
        in.adapterApiVersion = startup.adapters[idx].apiVersion;
        in.adapterAvailable = startup.adapters[idx].available;
    }
    return in;
}
#endif

} // namespace nova::android_game
