#pragma once

#include <stddef.h>
#include <stdint.h>

#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "particle_buffer.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::vfx {

inline constexpr uint32_t kMaxBurstsPerEmitter = 8u;
inline constexpr uint32_t kMaxCurveKeys = 8u;
inline constexpr uint32_t kMaxOutputsPerEmitter = 4u;
inline constexpr uint32_t kMaxEmittersPerEffect = 16u;
inline constexpr uint32_t kMaxPendingDeathEvents = 64u;
inline constexpr uint8_t kMaxCascadeDepth = 2u;
inline constexpr uint32_t kMaxDeathSubEmitterTemplates = 32u;
inline constexpr uint32_t kMaxStepEventDedupEntries = 128u;

// Simulation execution policy (FX-05, docs/vfx.md §4).
enum class SimMode : uint8_t {
    CpuOnly = 0,  // Always CPU (Tier 0 baseline, including NullDevice / WebGL2)
    Auto = 1,     // CPU fallback until the runtime implements GPU simulation.
    ForceGpu = 2, // Require an executable GPU simulation path, otherwise UnsupportedCapability.
};

enum class ResolvedSimBackend : uint8_t {
    None = 0,
    Cpu = 1,
    GpuCompute = 2,
};

enum class CapabilityDiagnosticCode : uint8_t {
    Ok = 0,
    UnsupportedCapability = 1,
    FallbackToCpu = 2,
    InvalidConfig = 3,
};

[[nodiscard]] inline const char* CapabilityDiagnosticName(CapabilityDiagnosticCode code) noexcept {
    switch (code) {
        case CapabilityDiagnosticCode::Ok: return "Ok";
        case CapabilityDiagnosticCode::UnsupportedCapability: return "UnsupportedCapability";
        case CapabilityDiagnosticCode::FallbackToCpu: return "FallbackToCpu";
        case CapabilityDiagnosticCode::InvalidConfig: return "InvalidConfig";
    }
    return "Unknown";
}

struct SimCapabilityReport {
    bool supported = false;
    SimMode requestedMode = SimMode::CpuOnly;
    ResolvedSimBackend resolvedBackend = ResolvedSimBackend::None;
    CapabilityDiagnosticCode diagnostic = CapabilityDiagnosticCode::Ok;
    rhi::Feature missingFeatures = rhi::Feature::None;
    rhi::DeviceTier deviceTier = rhi::DeviceTier::Tier0;
    rhi::BackendType deviceBackend = rhi::BackendType::Null;
    StringView reason{};
};

// Explicit capability check against rhi::DeviceCaps (FX-05).
// Checks rhi::Feature::Compute and rhi::Feature::StorageBuffer.
[[nodiscard]] SimCapabilityReport EvaluateSimCapability(const rhi::DeviceCaps& caps, SimMode requestedMode) noexcept;

// Pluggable output domain types (docs/vfx.md §3).
enum class OutputType : uint8_t {
    CanvasQuad = 0,
    CanvasTrail = 1,
    Count = 2,
};

enum class CanvasTarget : uint8_t {
    WorldCanvas = 0,
    ScreenCanvas = 1,
};

// Unified 2D draw-order mode matching Renderer2D DrawGroupMode without Renderer2D header dependency.
// Auto preserves legacy `sortBackToFront ? TransparentDepthBackToFront : NormalPainterOrder`.
enum class DrawOrderMode : uint8_t {
    Auto = 0,
    NormalPainterOrder = 1,
    TransparentDepthBackToFront = 2,
    ExplicitDepthOpaqueFrontToBack = 3,
    LocalYSort = 4,
};

// Deterministic curve interpolation modes for Size/Color/Alpha blend curves.
enum class CurveInterpMode : uint8_t {
    Linear = 0,
    Step = 1,
    SmoothStep = 2,
};

// Pure data descriptor for one output attached to an emitter (zero Renderer2D dependency).
struct OutputConfig {
    OutputType type = OutputType::CanvasQuad;
    CanvasTarget canvasTarget = CanvasTarget::WorldCanvas;
    rhi::TextureHandle texture{};
    rhi::SamplerHandle sampler{};
    rhi::RenderPipelineHandle pipeline{};
    uint32_t materialBindingId = 0u;
    uint8_t blendMode = 0u; // Matches BlendMode & Renderer2D BlendMode2D (0=Alpha..4=Multiply)
    int16_t sortingLayer = 0;
    int16_t zIndex = 0;
    uint32_t groupOrder = 0u;
    float zDepth = 0.0f;
    bool sortBackToFront = true;
    bool isOpaque = false;
    DrawOrderMode drawOrderMode = DrawOrderMode::Auto;
};

struct BurstEntry {
    float time = 0.0f;     // Seconds since emitter start (>= 0)
    uint32_t count = 0u;   // Particles per burst (> 0)
    uint32_t cycles = 1u;  // Repeat count (>= 1)
    float interval = 0.0f; // Seconds between cycles (>= 0)
};

enum class InitShapeKind : uint8_t {
    Point = 0,
    Circle = 1,
    Ring = 2,
    Box = 3,
};

struct InitShapeConfig {
    InitShapeKind kind = InitShapeKind::Point;
    float radius = 0.0f;
    float innerRadius = 0.0f;
    Vec2 halfExtents{0.0f, 0.0f};
};

struct SizeKey {
    float t = 0.0f; // Normalized age in [0, 1]
    Vec2 size{1.0f, 1.0f};
};

struct SizeOverLifeConfig {
    FixedArray<SizeKey, kMaxCurveKeys> keys{};
    uint32_t keyCount = 0u;
    CurveInterpMode interpMode = CurveInterpMode::Linear;
};

struct ColorKey {
    float t = 0.0f; // Normalized age in [0, 1]
    uint32_t colorRGBA = 0xFFFFFFFFu;
};

struct ColorOverLifeConfig {
    FixedArray<ColorKey, kMaxCurveKeys> keys{};
    uint32_t keyCount = 0u;
    CurveInterpMode interpMode = CurveInterpMode::Linear;
};

struct AlphaKey {
    float t = 0.0f;     // Normalized age in [0, 1]
    float alpha = 1.0f; // Scalar opacity multiplier in [0, 1]
};

struct AlphaOverLifeConfig {
    FixedArray<AlphaKey, kMaxCurveKeys> keys{};
    uint32_t keyCount = 0u;
    CurveInterpMode interpMode = CurveInterpMode::Linear;
};

struct SubUvConfig {
    uint32_t columns = 1u;
    uint32_t rows = 1u;
    uint32_t frameCount = 1u;
    float fps = 0.0f; // 0 = map normalized age [0,1) across frameCount
    bool loop = true;
};

struct RibbonTrailConfig {
    bool enabled = false;
    uint32_t maxPoints = 32u;
    float pointLifetime = 0.5f;
    float minVertexDistance = 1.0f;
    float widthStart = 8.0f;
    float widthEnd = 0.0f;
    uint32_t colorStartRGBA = 0xFFFFFFFFu;
    uint32_t colorEndRGBA = 0x00FFFFFFu;
    float zDepth = 0.0f;
    AlphaOverLifeConfig alphaOverLife{};
};

struct SimulationConfig {
    uint32_t maxParticles = 256u;
    bool localSpace = false;
    SimMode simMode = SimMode::CpuOnly;
    uint8_t dimensionMode = 2u;
    uint64_t seed = UINT64_C(0x5646583244);
    uint64_t streamId = 1u;
};

// Authoring descriptor for one emitter (FX-01).
struct EmitterDesc {
    uint64_t emitterId = 1u;
    SimulationConfig simulation{};
    uint32_t attributeMask = Attr_Default2D;

    // Spawn modules
    float spawnRate = 0.0f; // Particles per second
    FixedArray<BurstEntry, kMaxBurstsPerEmitter> bursts{};
    uint32_t burstCount = 0u;

    // Init modules
    float lifetimeMin = 1.0f;
    float lifetimeMax = 1.0f;
    InitShapeConfig initShape{};
    Vec3 velocityMin{0.0f, 0.0f, 0.0f};
    Vec3 velocityMax{0.0f, 0.0f, 0.0f};
    float radialSpeedMin = 0.0f;
    float radialSpeedMax = 0.0f;
    Vec2 initialSizeMin{8.0f, 8.0f};
    Vec2 initialSizeMax{8.0f, 8.0f};
    uint32_t initialColorRGBA = 0xFFFFFFFFu;
    float initialRotationMin = 0.0f;
    float initialRotationMax = 0.0f;
    float angularVelocity = 0.0f;
    float defaultZDepth = 0.0f;
    Vec4 initialCustom0{0.0f, 0.0f, 0.0f, 0.0f};

    // Update modules
    Vec3 gravity{0.0f, 0.0f, 0.0f}; // 2D uses +Y down per kernel.md §2
    float drag = 0.0f;              // Semi-implicit drag coefficient (>= 0)
    SizeOverLifeConfig sizeOverLife{};
    ColorOverLifeConfig colorOverLife{};
    AlphaOverLifeConfig alphaOverLife{};
    SubUvConfig subUv{};
    RibbonTrailConfig ribbon{};

    // Pluggable outputs (1..N outputs per emitter)
    FixedArray<OutputConfig, kMaxOutputsPerEmitter> outputs{};
    uint32_t outputCount = 0u;

    // Optional death-triggered sub-emitter cascade template key (0 = disabled, never writes back to gameplay).
    uint64_t deathSubEmitterKey = 0u;
};

// Validated immutable compiled emitter ready for deterministic simulation (FX-01).
struct CompiledEmitter {
    EmitterDesc desc{};
    uint64_t compiledHash = 0u;
    bool valid = false;
};

// Authoring descriptor for a multi-emitter effect asset.
struct EffectAssetDesc {
    uint64_t assetGuid = 1u;
    Span<const EmitterDesc> emitters{};
};

// Validated compiled effect asset owning its compiled emitters.
class CompiledEffectAsset {
public:
    CompiledEffectAsset() noexcept = default;
    ~CompiledEffectAsset() = default;
    CompiledEffectAsset(const CompiledEffectAsset&) = delete;
    CompiledEffectAsset& operator=(const CompiledEffectAsset&) = delete;
    CompiledEffectAsset(CompiledEffectAsset&&) noexcept = default;
    CompiledEffectAsset& operator=(CompiledEffectAsset&&) noexcept = default;

    [[nodiscard]] bool IsValid() const noexcept { return m_valid && !m_emitters.IsEmpty(); }
    [[nodiscard]] uint64_t AssetGuid() const noexcept { return m_assetGuid; }
    [[nodiscard]] uint64_t CompiledHash() const noexcept { return m_compiledHash; }
    [[nodiscard]] Span<const CompiledEmitter> Emitters() const noexcept { return m_emitters.AsSpan(); }

private:
    friend Result<CompiledEffectAsset> CompileEffectAsset(const EffectAssetDesc& asset,
                                                          AllocatorContext allocator) noexcept;

    uint64_t m_assetGuid = 0u;
    uint64_t m_compiledHash = 0u;
    bool m_valid = false;
    Array<CompiledEmitter> m_emitters;
};

// Validates and compiles a single emitter descriptor (FX-01).
// Rejects invalid lifetime (<=0, min>max, NaN/Inf), maxParticles==0, invalid curves, etc.
[[nodiscard]] Result<CompiledEmitter> CompileEmitter(const EmitterDesc& desc) noexcept;

// Validates and compiles a multi-emitter EffectAsset (FX-01).
[[nodiscard]] Result<CompiledEffectAsset> CompileEffectAsset(const EffectAssetDesc& asset,
                                                             AllocatorContext allocator) noexcept;

// Pure IEEE-754 float32 sin/cos approximation bit-identical across x64 & wasm32 (-ffp-contract=off).
void DeterministicSinCos(float radians, float& outSin, float& outCos) noexcept;

// Deterministic curve evaluators for SizeOverLife, ColorOverLife, and AlphaOverLife (blend curves).
[[nodiscard]] Vec2 EvaluateSizeOverLife(const SizeOverLifeConfig& curve, float normalizedAge,
                                        Vec2 fallbackSize) noexcept;
[[nodiscard]] uint32_t EvaluateColorOverLife(const ColorOverLifeConfig& curve, float normalizedAge,
                                             uint32_t fallbackRGBA) noexcept;
[[nodiscard]] float EvaluateAlphaOverLife(const AlphaOverLifeConfig& curve, float normalizedAge,
                                          float fallbackAlpha = 1.0f) noexcept;

} // namespace nova::vfx
