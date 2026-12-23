#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../emitter.hpp"
#include "../particle_buffer.hpp"
#include "../vfx_system.hpp"

namespace nova::vfx {

inline constexpr size_t kMaxVfxJsonBytes = 256u * 1024u;
inline constexpr uint32_t kMaxVfxJsonDepth = 32u;
inline constexpr uint32_t kMaxVfxKeyBytes = 64u;
inline constexpr uint32_t kMaxParticlesHardCap = 1000000u;

// Degradation / quality tiers for particle budget and ribbon scaling.
enum class VfxQualityTier : uint8_t {
    High = 0,
    Medium = 1,
    Low = 2,
    Minimal = 3,
    Count = 4,
};

// Fixed-capacity UTF-8 resource/asset key (no heap allocation, trivially copyable).
struct VfxKey {
    char data[kMaxVfxKeyBytes]{};
    uint8_t length = 0u;

    [[nodiscard]] StringView View() const noexcept { return StringView(data, length); }
    [[nodiscard]] bool IsEmpty() const noexcept { return length == 0u; }
    [[nodiscard]] bool Equals(StringView other) const noexcept { return View() == other; }
    [[nodiscard]] bool operator==(const VfxKey& other) const noexcept { return View() == other.View(); }
    [[nodiscard]] bool operator!=(const VfxKey& other) const noexcept { return !(*this == other); }

    [[nodiscard]] bool TrySet(StringView value) noexcept {
        if (value.Size() >= kMaxVfxKeyBytes || value.ContainsEmbeddedNul() || !value.CheckUtf8().IsValid()) {
            return false;
        }
        memset(data, 0, sizeof(data));
        if (value.Size() > 0u) {
            memcpy(data, value.Data(), value.Size());
        }
        length = static_cast<uint8_t>(value.Size());
        return true;
    }
};

// Pure C-style resource resolver callbacks (zero STL, zero Renderer2D dependency).
// Any null callback falls back to deterministic non-zero FNV-1a key hashing.
struct VfxResourceResolver {
    void* userData = nullptr;
    rhi::TextureHandle (*resolveTexture)(void* userData, StringView key) noexcept = nullptr;
    uint32_t (*resolveMaterial)(void* userData, StringView key) noexcept = nullptr;
    rhi::SamplerHandle (*resolveSampler)(void* userData, StringView key) noexcept = nullptr;
    rhi::RenderPipelineHandle (*resolvePipeline)(void* userData, StringView key) noexcept = nullptr;
};

struct VfxTierOverride {
    bool configured = false;
    uint32_t maxParticles = 0u;
    bool hasSpawnRateScale = false;
    float spawnRateScale = 1.0f;
    bool hasBurstCountScale = false;
    float burstCountScale = 1.0f;
    bool hasRibbonOverride = false;
    bool ribbonEnabled = true;
};

enum class VfxLoadDiagReason : uint16_t {
    None = 0u,
    EmptyInput = 1u,
    SizeLimitExceeded = 2u,
    InvalidUtf8 = 3u,
    JsonSyntaxError = 4u,
    DuplicateKey = 5u,
    UnknownField = 6u,
    MissingRequiredField = 7u,
    UnsupportedSchema = 8u,
    InvalidRangeOrValue = 9u,
    InvalidCurveOrGradient = 10u,
    CurveQuantizationCollapse = 11u,
    InvalidColorFormat = 12u,
    InvalidBlendOrSortGroup = 13u,
    InvalidOutputBinding = 14u,
    DuplicateEmitterNameOrId = 15u,
    CascadeReferenceInvalid = 16u,
    CascadeCycleDetected = 17u,
    CascadeDepthExceeded = 18u,
    CapabilityUnsupported = 19u,
    CompileValidationFailed = 20u,
    OutOfMemory = 21u,
};

[[nodiscard]] inline const char* VfxLoadDiagReasonName(VfxLoadDiagReason reason) noexcept {
    switch (reason) {
        case VfxLoadDiagReason::None: return "none";
        case VfxLoadDiagReason::EmptyInput: return "empty_input";
        case VfxLoadDiagReason::SizeLimitExceeded: return "size_limit_exceeded";
        case VfxLoadDiagReason::InvalidUtf8: return "invalid_utf8";
        case VfxLoadDiagReason::JsonSyntaxError: return "json_syntax_error";
        case VfxLoadDiagReason::DuplicateKey: return "duplicate_key";
        case VfxLoadDiagReason::UnknownField: return "unknown_field";
        case VfxLoadDiagReason::MissingRequiredField: return "missing_required_field";
        case VfxLoadDiagReason::UnsupportedSchema: return "unsupported_schema";
        case VfxLoadDiagReason::InvalidRangeOrValue: return "invalid_range_or_value";
        case VfxLoadDiagReason::InvalidCurveOrGradient: return "invalid_curve_or_gradient";
        case VfxLoadDiagReason::CurveQuantizationCollapse: return "curve_quantization_collapse";
        case VfxLoadDiagReason::InvalidColorFormat: return "invalid_color_format";
        case VfxLoadDiagReason::InvalidBlendOrSortGroup: return "invalid_blend_or_sort_group";
        case VfxLoadDiagReason::InvalidOutputBinding: return "invalid_output_binding";
        case VfxLoadDiagReason::DuplicateEmitterNameOrId: return "duplicate_emitter_name_or_id";
        case VfxLoadDiagReason::CascadeReferenceInvalid: return "cascade_reference_invalid";
        case VfxLoadDiagReason::CascadeCycleDetected: return "cascade_cycle_detected";
        case VfxLoadDiagReason::CascadeDepthExceeded: return "cascade_depth_exceeded";
        case VfxLoadDiagReason::CapabilityUnsupported: return "capability_unsupported";
        case VfxLoadDiagReason::CompileValidationFailed: return "compile_validation_failed";
        case VfxLoadDiagReason::OutOfMemory: return "out_of_memory";
    }
    return "unknown";
}

struct VfxLoadDiagnostic {
    ErrorCode code = ErrorCode::Ok;
    VfxLoadDiagReason reason = VfxLoadDiagReason::None;
    uint64_t emitterId = 0u;
    uint32_t emitterIndex = UINT32_MAX;
    uint32_t byteOffset = 0u;
    char fieldPath[128]{};
    char message[160]{};

    void Reset() noexcept { *this = VfxLoadDiagnostic{}; }
    void SetFieldPath(StringView path) noexcept {
        memset(fieldPath, 0, sizeof(fieldPath));
        const size_t n = path.Size() < (sizeof(fieldPath) - 1u) ? path.Size() : (sizeof(fieldPath) - 1u);
        if (n > 0u && path.Data() != nullptr) {
            memcpy(fieldPath, path.Data(), n);
        }
    }
    void SetMessage(StringView msg) noexcept {
        memset(message, 0, sizeof(message));
        const size_t n = msg.Size() < (sizeof(message) - 1u) ? msg.Size() : (sizeof(message) - 1u);
        if (n > 0u && msg.Data() != nullptr) {
            memcpy(message, msg.Data(), n);
        }
    }
    [[nodiscard]] const char* ReasonName() const noexcept { return VfxLoadDiagReasonName(reason); }
    [[nodiscard]] StringView FieldPathView() const noexcept { return StringView(fieldPath, strlen(fieldPath)); }
    [[nodiscard]] StringView MessageView() const noexcept { return StringView(message, strlen(message)); }
};

struct VfxLoadOptions {
    VfxQualityTier tier = VfxQualityTier::High;
    // Optional upper cap applied after tier resolution (0 = use kMaxParticlesHardCap).
    uint32_t maxParticleBudgetCap = 0u;
    VfxResourceResolver resolver{};
    // Opt in to the player's schema-1 canvas contract. Custom loaders keep their own bindings.
    bool builtinCanvas = false;
    // Optional structured authoring diagnostic sink populated on failure.
    VfxLoadDiagnostic* diagnostic = nullptr;
};

// Schema 1 can describe a custom renderer. The player and its host tool
// opt into the same built-in bindings and draw-order defaults.
[[nodiscard]] inline DrawOrderMode CanvasDrawOrder(const OutputConfig& output) noexcept {
    if (output.drawOrderMode != DrawOrderMode::Auto) return output.drawOrderMode;
    return output.sortBackToFront ? DrawOrderMode::TransparentDepthBackToFront : DrawOrderMode::NormalPainterOrder;
}

[[nodiscard]] inline bool IsCanvasSamplerKey(StringView key) noexcept {
    return key.IsEmpty() || key == StringView("nearest") || key == StringView("linear");
}

[[nodiscard]] inline bool IsCanvasPipelineKey(StringView key, OutputType type) noexcept {
    if (type == OutputType::CanvasQuad) return key.IsEmpty() || key == StringView("quad");
    return type == OutputType::CanvasTrail &&
           (key.IsEmpty() || key == StringView("mesh") || key == StringView("trail"));
}

struct VfxOutputResourceKeys {
    VfxKey materialKey{};
    VfxKey textureKey{};
    VfxKey samplerKey{};
    VfxKey pipelineKey{};
    uint8_t blendMode = 0u;
};

// Validated, compiled single-emitter asset loaded from external data.
// `compiled` plugs directly into VfxSystem::SpawnEmitter(...).
struct LoadedEmitterAsset {
    VfxKey name{};
    CompiledEmitter compiled{};
    VfxQualityTier appliedTier = VfxQualityTier::High;
    uint32_t authoredMaxParticles = 0u;
    FixedArray<VfxTierOverride, static_cast<size_t>(VfxQualityTier::Count)> tierOverrides{};
    FixedArray<VfxOutputResourceKeys, kMaxOutputsPerEmitter> outputKeys{};
    uint32_t outputKeyCount = 0u;
    uint64_t dataHash = 0u;
    bool valid = false;

    [[nodiscard]] bool IsValid() const noexcept { return valid && compiled.valid; }
};

struct LoadedEmitterOutputKeys {
    FixedArray<VfxOutputResourceKeys, kMaxOutputsPerEmitter> outputs{};
    uint32_t outputCount = 0u;
};

// Validated, compiled multi-emitter effect asset loaded from external data.
// `Compiled()` plugs directly into VfxSystem::SpawnEffect(...).
class LoadedEffectAsset {
public:
    LoadedEffectAsset() noexcept = default;
    ~LoadedEffectAsset() = default;
    LoadedEffectAsset(const LoadedEffectAsset&) = delete;
    LoadedEffectAsset& operator=(const LoadedEffectAsset&) = delete;
    LoadedEffectAsset(LoadedEffectAsset&&) noexcept = default;
    LoadedEffectAsset& operator=(LoadedEffectAsset&&) noexcept = default;

    [[nodiscard]] bool IsValid() const noexcept { return m_valid && m_compiled.IsValid(); }
    [[nodiscard]] StringView Name() const noexcept { return m_name.View(); }
    [[nodiscard]] uint64_t AssetGuid() const noexcept { return m_compiled.AssetGuid(); }
    [[nodiscard]] VfxQualityTier AppliedTier() const noexcept { return m_appliedTier; }
    [[nodiscard]] const CompiledEffectAsset& Compiled() const noexcept { return m_compiled; }
    [[nodiscard]] Span<const VfxKey> EmitterNames() const noexcept { return m_emitterNames.AsSpan(); }
    [[nodiscard]] Span<const LoadedEmitterOutputKeys> EmitterOutputKeys() const noexcept {
        return m_emitterOutputKeys.AsSpan();
    }
    [[nodiscard]] uint64_t DataHash() const noexcept { return m_dataHash; }

private:
    friend Result<LoadedEffectAsset> LoadEffectFromJson(StringView json, AllocatorContext allocator,
                                                        const VfxLoadOptions& options) noexcept;

    VfxKey m_name{};
    VfxQualityTier m_appliedTier = VfxQualityTier::High;
    CompiledEffectAsset m_compiled;
    Array<VfxKey> m_emitterNames;
    Array<LoadedEmitterOutputKeys> m_emitterOutputKeys;
    uint64_t m_dataHash = 0u;
    bool m_valid = false;
};

// Parse, validate, apply quality-tier budget, and compile a single 2D particle/trail emitter from JSON.
[[nodiscard]] Result<LoadedEmitterAsset> LoadEmitterFromJson(StringView json,
                                                             const VfxLoadOptions& options = {}) noexcept;

// Transactionally reload `target` from JSON. On any error (malformed JSON, invalid lifetime,
// negative budget, NaN/Inf, unknown blend mode, etc.), `target` remains completely untouched.
[[nodiscard]] Result<void> ReloadEmitterFromJson(LoadedEmitterAsset& target, StringView json,
                                                 const VfxLoadOptions& options = {}) noexcept;

// Parse, validate, apply quality-tier budget, and compile a multi-emitter effect from JSON.
[[nodiscard]] Result<LoadedEffectAsset> LoadEffectFromJson(StringView json, AllocatorContext allocator,
                                                           const VfxLoadOptions& options = {}) noexcept;

// Transactionally reload `target` from JSON. On any error or OOM, `target` remains untouched and 0 bytes leak.
[[nodiscard]] Result<void> ReloadEffectFromJson(LoadedEffectAsset& target, StringView json, AllocatorContext allocator,
                                                const VfxLoadOptions& options = {}) noexcept;

// Helper to parse blend mode string matching Renderer2D BlendMode2D (0..4).
[[nodiscard]] bool ParseBlendModeName(StringView name, uint8_t& outBlendMode) noexcept;

// Helper to parse quality tier string ("high", "medium", "low", "minimal").
[[nodiscard]] bool ParseQualityTierName(StringView name, VfxQualityTier& outTier) noexcept;

} // namespace nova::vfx
