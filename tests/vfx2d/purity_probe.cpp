#include "vfx.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "backends/null/null_device.hpp"

// Compile-time zero-STL & zero-platform-header leak guard for public VFX Core headers (ADR-0012).
#if defined(_VECTOR_) || defined(_GLIBCXX_VECTOR) || defined(_LIBCPP_VECTOR) || defined(_STRING_) || \
    defined(_GLIBCXX_STRING) || defined(_LIBCPP_STRING) || defined(_MAP_) || defined(_GLIBCXX_MAP) || \
    defined(_LIBCPP_MAP) || defined(_UNORDERED_MAP_) || defined(_GLIBCXX_UNORDERED_MAP) || \
    defined(_LIBCPP_UNORDERED_MAP) || defined(_ALGORITHM_) || defined(_GLIBCXX_ALGORITHM) || \
    defined(_LIBCPP_ALGORITHM) || defined(_FUNCTIONAL_) || defined(_GLIBCXX_FUNCTIONAL) || \
    defined(_LIBCPP_FUNCTIONAL) || defined(_IOSTREAM_) || defined(_GLIBCXX_IOSTREAM) || defined(_LIBCPP_IOSTREAM)
#error "ADR-0012 violation: competing STL header leaked through engine/vfx/vfx.hpp"
#endif

#if defined(_WINDOWS_) || defined(WIN32_LEAN_AND_MEAN) || defined(VK_VERSION_1_0) || defined(__egl_h_) || \
    defined(__gl3_h_) || defined(RMLUI_CORE_CORE_H)
#error "Platform or vendor header leaked through engine/vfx/vfx.hpp"
#endif

namespace {

using namespace nova;
using namespace nova::vfx;

template <typename T>
concept CopyConstructible = requires(const T& v) { T(v); };

template <typename T>
concept CopyAssignable = requires(T& a, const T& b) { a = b; };

template <typename T>
concept MoveConstructible = requires(T&& v) { T(static_cast<T&&>(v)); };

// ABI & layout invariants for VFX Core value types and enums (zero reverse Renderer2D dependency).
static_assert(__is_standard_layout(Vec3) && __is_trivially_copyable(Vec3) && sizeof(Vec3) == 12u,
              "vfx::Vec3 layout freeze");
static_assert(__is_standard_layout(Vec4) && __is_trivially_copyable(Vec4) && sizeof(Vec4) == 16u,
              "vfx::Vec4 layout freeze");
static_assert(__is_standard_layout(EffectInstanceHandle) && __is_trivially_copyable(EffectInstanceHandle) &&
                  sizeof(EffectInstanceHandle) == 8u && offsetof(EffectInstanceHandle, index) == 0u &&
                  offsetof(EffectInstanceHandle, generation) == 4u,
              "EffectInstanceHandle layout freeze");
static_assert(__is_standard_layout(RibbonTrailPoint) && __is_trivially_copyable(RibbonTrailPoint) &&
                  sizeof(RibbonTrailPoint) == 28u,
              "RibbonTrailPoint layout freeze");
static_assert(__is_standard_layout(EmitterBounds2D) && __is_trivially_copyable(EmitterBounds2D),
              "EmitterBounds2D layout freeze");
static_assert(sizeof(BlendMode) == 1u && static_cast<uint8_t>(BlendMode::Alpha) == 0u &&
                  static_cast<uint8_t>(BlendMode::Opaque) == 1u && static_cast<uint8_t>(BlendMode::Additive) == 2u &&
                  static_cast<uint8_t>(BlendMode::PremultipliedAlpha) == 3u &&
                  static_cast<uint8_t>(BlendMode::Multiply) == 4u && static_cast<uint8_t>(BlendMode::Count) == 5u,
              "BlendMode wire values must remain stable");
static_assert(IsValidBlendMode(0u) && IsValidBlendMode(4u) && !IsValidBlendMode(5u) && !IsValidBlendMode(255u),
              "IsValidBlendMode must enforce [0, Count)");
static_assert(IsOpaqueBlendMode(static_cast<uint8_t>(BlendMode::Opaque)) &&
                  !IsOpaqueBlendMode(static_cast<uint8_t>(BlendMode::Alpha)),
              "IsOpaqueBlendMode must match BlendMode::Opaque only");
static_assert(PackRGBA8(10u, 20u, 30u, 40u) == 0x281E140Au && UnpackR(0x281E140Au) == 10u &&
                  UnpackG(0x281E140Au) == 20u && UnpackB(0x281E140Au) == 30u && UnpackA(0x281E140Au) == 40u,
              "RGBA8 byte-order packing must remain stable");
static_assert(UnpackA(EncodeColorForBlendMode(PackRGBA8(200u, 100u, 50u, 10u),
                                              static_cast<uint8_t>(BlendMode::Opaque))) == 255u,
              "Opaque encoding must force alpha=255");
static_assert(EncodeColorForBlendMode(PackRGBA8(200u, 100u, 50u, 128u),
                                      static_cast<uint8_t>(BlendMode::PremultipliedAlpha)) ==
                  PremultiplyRGBA8(PackRGBA8(200u, 100u, 50u, 128u)),
              "PremultipliedAlpha encoding must premultiply RGB by alpha");
static_assert((Attr_Default2D & ~Attr_AllKnown) == 0u && (Attr_Position & Attr_Age) == 0u,
              "Particle attribute bitmask invariants");

// RAII ownership invariants (non-copyable move-only VFX owners).
static_assert(!CopyConstructible<ParticleBufferSoA> && !CopyAssignable<ParticleBufferSoA> &&
                  MoveConstructible<ParticleBufferSoA>,
              "ParticleBufferSoA must be move-only");
static_assert(!CopyConstructible<RibbonTrailBuffer> && !CopyAssignable<RibbonTrailBuffer> &&
                  MoveConstructible<RibbonTrailBuffer>,
              "RibbonTrailBuffer must be move-only");
static_assert(!CopyConstructible<CompiledEffectAsset> && !CopyAssignable<CompiledEffectAsset> &&
                  MoveConstructible<CompiledEffectAsset>,
              "CompiledEffectAsset must be move-only");
static_assert(!CopyConstructible<VfxSystem> && !CopyAssignable<VfxSystem> && MoveConstructible<VfxSystem>,
              "VfxSystem must be move-only");

class PurityCountingOutput final : public IEffectOutput {
public:
    uint32_t calls = 0u;
    uint32_t lastAlive = 0u;

    [[nodiscard]] OutputType Type() const noexcept override { return OutputType::CanvasQuad; }
    [[nodiscard]] Result<void> ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState&,
                                          RenderExtractionContext&) noexcept override {
        ++calls;
        lastAlive = particles.aliveCount;
        return Result<void>::Success();
    }
};

} // namespace

int main() {
    using namespace nova;
    using namespace nova::vfx;

    HeapAllocator heap;
    {
        const rhi::DeviceCaps nullCaps = rhi::NullDevice::NullCaps();

        // 1. Verify capability gate on Tier 0/Null caps (Compute=0, StorageBuffer=0) and partial caps.
        const SimCapabilityReport cpuCheck = EvaluateSimCapability(nullCaps, SimMode::CpuOnly);
        if (!cpuCheck.supported || cpuCheck.resolvedBackend != ResolvedSimBackend::Cpu ||
            cpuCheck.diagnostic != CapabilityDiagnosticCode::Ok) {
            return 1;
        }
        const SimCapabilityReport autoCheck = EvaluateSimCapability(nullCaps, SimMode::Auto);
        if (!autoCheck.supported || autoCheck.resolvedBackend != ResolvedSimBackend::Cpu ||
            autoCheck.diagnostic != CapabilityDiagnosticCode::FallbackToCpu ||
            !rhi::HasFeature(autoCheck.missingFeatures, rhi::Feature::Compute) ||
            !rhi::HasFeature(autoCheck.missingFeatures, rhi::Feature::StorageBuffer)) {
            return 2;
        }
        const SimCapabilityReport gpuCheck = EvaluateSimCapability(nullCaps, SimMode::ForceGpu);
        if (gpuCheck.supported || gpuCheck.resolvedBackend != ResolvedSimBackend::None ||
            gpuCheck.diagnostic != CapabilityDiagnosticCode::UnsupportedCapability ||
            !rhi::HasFeature(gpuCheck.missingFeatures, rhi::Feature::Compute) ||
            !rhi::HasFeature(gpuCheck.missingFeatures, rhi::Feature::StorageBuffer)) {
            return 3;
        }
        rhi::DeviceCaps partialCaps = nullCaps;
        partialCaps.features = rhi::Feature::Compute;
        const SimCapabilityReport partialCheck = EvaluateSimCapability(partialCaps, SimMode::ForceGpu);
        if (partialCheck.supported || rhi::HasFeature(partialCheck.missingFeatures, rhi::Feature::Compute) ||
            !rhi::HasFeature(partialCheck.missingFeatures, rhi::Feature::StorageBuffer)) {
            return 4;
        }

        // 2. CompileEmitter positive and fail-closed negative rejections (NaN/Inf/bounds/blend).
        EmitterDesc desc;
        desc.simulation.maxParticles = 32u;
        desc.simulation.simMode = SimMode::CpuOnly;
        desc.simulation.seed = UINT64_C(0x123456789ABCDEF0);
        desc.attributeMask = Attr_Position | Attr_Velocity | Attr_Age | Attr_Lifetime | Attr_Color;
        desc.spawnRate = 60.0f;
        desc.lifetimeMin = 0.5f;
        desc.lifetimeMax = 1.0f;
        desc.gravity = Vec3(0.0f, 98.0f, 0.0f);
        desc.outputs[0] = OutputConfig{};
        desc.outputs[0].type = OutputType::CanvasQuad;
        desc.outputCount = 1u;

        const Result<CompiledEmitter> compiled = CompileEmitter(desc);
        if (compiled.IsErr() || !compiled.Value().valid || compiled.Value().compiledHash == 0u) {
            return 5;
        }
        {
            EmitterDesc bad = desc;
            bad.lifetimeMin = nanf("");
            if (CompileEmitter(bad).IsOk()) return 6;
            bad = desc;
            bad.lifetimeMax = INFINITY;
            if (CompileEmitter(bad).IsOk()) return 7;
            bad = desc;
            bad.simulation.maxParticles = 0u;
            if (CompileEmitter(bad).IsOk()) return 8;
            bad = desc;
            bad.outputs[0].blendMode = static_cast<uint8_t>(BlendMode::Count);
            if (CompileEmitter(bad).IsOk()) return 9;
        }

        // 3. Pure VfxSystem simulation, zero-step / bad-dt guards, SoA column sparsity, pluggable output,
        //    deterministic replay parity, and clean world-switch teardown (zero Renderer2D link).
        uint64_t fpRun1 = 0u;
        uint64_t fpRun2 = 0u;
        for (uint32_t run = 0u; run < 2u; ++run) {
            VfxSystem vfx;
            if (vfx.Initialize(heap.Context(), nullCaps, 8u).IsErr()) {
                return 10;
            }
            vfx.SetActiveWorld(1u);

            PurityCountingOutput outProbe;
            if (vfx.RegisterOutput(&outProbe).IsErr()) {
                return 11;
            }

            const Result<EffectInstanceHandle> handle =
                vfx.SpawnEmitter(compiled.Value(), 1u, Vec3(10.0f, 20.0f, 0.0f));
            if (handle.IsErr() || !handle.Value().IsValid()) {
                return 12;
            }

            const uint64_t fpInitial = vfx.ComputeStateFingerprint();
            if (vfx.StepFixed(0u, 1.0f / 60.0f).IsErr() || vfx.ComputeStateFingerprint() != fpInitial ||
                vfx.SimulationTickCount() != 0u) {
                return 13;
            }
            if (vfx.StepFixed(1u, nanf("")).Code() != ErrorCode::InvalidArgument ||
                vfx.StepFixed(1u, 0.0f).Code() != ErrorCode::InvalidArgument ||
                vfx.StepFixed(1u, INFINITY).Code() != ErrorCode::InvalidArgument ||
                vfx.ComputeStateFingerprint() != fpInitial) {
                return 14;
            }

            if (vfx.StepFixed(5u, 1.0f / 60.0f).IsErr()) {
                return 15;
            }
            const ParticleBufferSoA* buf = vfx.TryGetParticleBuffer(handle.Value(), 0u);
            if (buf == nullptr || buf->aliveCount == 0u || buf->sizes.Capacity() != 0u ||
                buf->sizes.Data() != nullptr || buf->rotations.Capacity() != 0u || buf->rotations.Data() != nullptr ||
                buf->subUvFrames.Capacity() != 0u || buf->custom0.Capacity() != 0u) {
                return 16;
            }

            const uint64_t fpBeforeExtract = vfx.ComputeStateFingerprint();
            RenderExtractionContext extCtx{1u, 1u, 1u, nullptr};
            if (vfx.Extract(extCtx).IsErr() || outProbe.calls != 1u || outProbe.lastAlive != buf->aliveCount ||
                vfx.ComputeStateFingerprint() != fpBeforeExtract || vfx.SimulationTickCount() != 5u) {
                return 17;
            }

            if (run == 0u) {
                fpRun1 = fpBeforeExtract;
            } else {
                fpRun2 = fpBeforeExtract;
            }

            vfx.SetActiveWorld(2u, true);
            if (vfx.ActiveInstanceCount() != 0u || vfx.IsAlive(handle.Value())) {
                return 18;
            }
            vfx.Shutdown();
        }
        if (fpRun1 == 0u || fpRun1 != fpRun2) {
            return 19;
        }
    }

    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u || heap.InvalidDeallocationCount() != 0u ||
        heap.CrossContextDeallocationCount() != 0u) {
        return 20;
    }

    puts("NOVA_VFX_PURITY ok");
    return 0;
}
