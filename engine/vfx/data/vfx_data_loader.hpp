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

struct VfxLoadOptions {
    VfxQualityTier tier = VfxQualityTier::High;
    // Optional upper cap applied after tier resolution (0 = use kMaxParticlesHardCap).
    uint32_t maxParticleBudgetCap = 0u;
    VfxResourceResolver resolver{};
    // Opt in to the player's schema-1 canvas contract. Custom loaders keep their own bindings.
    bool builtinCanvas = false;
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
