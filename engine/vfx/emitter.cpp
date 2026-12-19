#include "emitter.hpp"

namespace nova::vfx {

namespace {

inline constexpr float kPi = 3.14159265358979323846f;
inline constexpr float kTwoPi = 6.28318530717958647692f;
inline constexpr float kHalfPi = 1.57079632679489661923f;

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] inline Error MakeCompileError(const char*, uint32_t position) noexcept {
    return Error{ErrorCode::InvalidArgument, StringView{}, StringView{}, position};
}
#else
[[nodiscard]] Error MakeCompileError(const char* message, uint32_t position) noexcept {
    return Error{ErrorCode::InvalidArgument, StringView("VFX.Compiler"), StringView(message), position};
}
#endif

[[nodiscard]] bool IsFiniteVec2(Vec2 v) noexcept { return IsFiniteFloat(v.x) && IsFiniteFloat(v.y); }
[[nodiscard]] bool IsFiniteVec3(Vec3 v) noexcept {
    return IsFiniteFloat(v.x) && IsFiniteFloat(v.y) && IsFiniteFloat(v.z);
}
[[nodiscard]] bool IsFiniteVec4(Vec4 v) noexcept {
    return IsFiniteFloat(v.x) && IsFiniteFloat(v.y) && IsFiniteFloat(v.z) && IsFiniteFloat(v.w);
}

void MixU32(uint64_t& hash, uint32_t value) noexcept {
    for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
        hash ^= static_cast<uint64_t>((value >> shift) & 0xFFu);
        hash *= kFnvPrime64;
    }
}

void MixU64(uint64_t& hash, uint64_t value) noexcept {
    MixU32(hash, static_cast<uint32_t>(value & 0xFFFFFFFFu));
    MixU32(hash, static_cast<uint32_t>((value >> 32u) & 0xFFFFFFFFu));
}

void MixFloat(uint64_t& hash, float value) noexcept { MixU32(hash, CanonicalFloatBits(value)); }

[[nodiscard]] uint64_t ComputeEmitterHash(const EmitterDesc& d) noexcept {
    uint64_t h = kFnvOffsetBasis64;
    MixU64(h, d.emitterId);
    MixU32(h, d.simulation.maxParticles);
    MixU32(h, d.simulation.localSpace ? 1u : 0u);
    MixU32(h, static_cast<uint32_t>(d.simulation.simMode));
    MixU32(h, d.simulation.dimensionMode);
    MixU64(h, d.simulation.seed);
    MixU64(h, d.simulation.streamId);
    MixU32(h, d.attributeMask);

    MixFloat(h, d.spawnRate);
    MixU32(h, d.burstCount);
    for (uint32_t i = 0u; i < d.burstCount; ++i) {
        MixFloat(h, d.bursts[i].time);
        MixU32(h, d.bursts[i].count);
        MixU32(h, d.bursts[i].cycles);
        MixFloat(h, d.bursts[i].interval);
    }

    MixFloat(h, d.lifetimeMin);
    MixFloat(h, d.lifetimeMax);
    MixU32(h, static_cast<uint32_t>(d.initShape.kind));
    MixFloat(h, d.initShape.radius);
    MixFloat(h, d.initShape.innerRadius);
    MixFloat(h, d.initShape.halfExtents.x);
    MixFloat(h, d.initShape.halfExtents.y);

    MixFloat(h, d.velocityMin.x);
    MixFloat(h, d.velocityMin.y);
    MixFloat(h, d.velocityMin.z);
    MixFloat(h, d.velocityMax.x);
    MixFloat(h, d.velocityMax.y);
    MixFloat(h, d.velocityMax.z);
    MixFloat(h, d.radialSpeedMin);
    MixFloat(h, d.radialSpeedMax);
    MixFloat(h, d.initialSizeMin.x);
    MixFloat(h, d.initialSizeMin.y);
    MixFloat(h, d.initialSizeMax.x);
    MixFloat(h, d.initialSizeMax.y);
    MixU32(h, d.initialColorRGBA);
    MixFloat(h, d.initialRotationMin);
    MixFloat(h, d.initialRotationMax);
    MixFloat(h, d.angularVelocity);
    MixFloat(h, d.defaultZDepth);
    MixFloat(h, d.initialCustom0.x);
    MixFloat(h, d.initialCustom0.y);
    MixFloat(h, d.initialCustom0.z);
    MixFloat(h, d.initialCustom0.w);

    MixFloat(h, d.gravity.x);
    MixFloat(h, d.gravity.y);
    MixFloat(h, d.gravity.z);
    MixFloat(h, d.drag);

    MixU32(h, d.sizeOverLife.keyCount);
    for (uint32_t i = 0u; i < d.sizeOverLife.keyCount; ++i) {
        MixFloat(h, d.sizeOverLife.keys[i].t);
        MixFloat(h, d.sizeOverLife.keys[i].size.x);
        MixFloat(h, d.sizeOverLife.keys[i].size.y);
    }
    if (d.sizeOverLife.interpMode != CurveInterpMode::Linear) {
        MixU32(h, static_cast<uint32_t>(d.sizeOverLife.interpMode));
    }
    MixU32(h, d.colorOverLife.keyCount);
    for (uint32_t i = 0u; i < d.colorOverLife.keyCount; ++i) {
        MixFloat(h, d.colorOverLife.keys[i].t);
        MixU32(h, d.colorOverLife.keys[i].colorRGBA);
    }
    if (d.colorOverLife.interpMode != CurveInterpMode::Linear) {
        MixU32(h, static_cast<uint32_t>(d.colorOverLife.interpMode));
    }
    if (d.alphaOverLife.keyCount > 0u || d.alphaOverLife.interpMode != CurveInterpMode::Linear) {
        MixU32(h, d.alphaOverLife.keyCount);
        MixU32(h, static_cast<uint32_t>(d.alphaOverLife.interpMode));
        for (uint32_t i = 0u; i < d.alphaOverLife.keyCount; ++i) {
            MixFloat(h, d.alphaOverLife.keys[i].t);
            MixFloat(h, d.alphaOverLife.keys[i].alpha);
        }
    }

    MixU32(h, d.subUv.columns);
    MixU32(h, d.subUv.rows);
    MixU32(h, d.subUv.frameCount);
    MixFloat(h, d.subUv.fps);
    MixU32(h, d.subUv.loop ? 1u : 0u);

    MixU32(h, d.ribbon.enabled ? 1u : 0u);
    MixU32(h, d.ribbon.maxPoints);
    MixFloat(h, d.ribbon.pointLifetime);
    MixFloat(h, d.ribbon.minVertexDistance);
    MixFloat(h, d.ribbon.widthStart);
    MixFloat(h, d.ribbon.widthEnd);
    MixU32(h, d.ribbon.colorStartRGBA);
    MixU32(h, d.ribbon.colorEndRGBA);
    MixFloat(h, d.ribbon.zDepth);
    if (d.ribbon.alphaOverLife.keyCount > 0u || d.ribbon.alphaOverLife.interpMode != CurveInterpMode::Linear) {
        MixU32(h, d.ribbon.alphaOverLife.keyCount);
        MixU32(h, static_cast<uint32_t>(d.ribbon.alphaOverLife.interpMode));
        for (uint32_t i = 0u; i < d.ribbon.alphaOverLife.keyCount; ++i) {
            MixFloat(h, d.ribbon.alphaOverLife.keys[i].t);
            MixFloat(h, d.ribbon.alphaOverLife.keys[i].alpha);
        }
    }

    MixU32(h, d.outputCount);
    for (uint32_t i = 0u; i < d.outputCount; ++i) {
        const OutputConfig& o = d.outputs[i];
        MixU32(h, static_cast<uint32_t>(o.type));
        MixU32(h, static_cast<uint32_t>(o.canvasTarget));
        MixU64(h, o.texture.value);
        MixU64(h, o.sampler.value);
        MixU64(h, o.pipeline.value);
        MixU32(h, o.materialBindingId);
        MixU32(h, o.blendMode);
        MixU32(h, static_cast<uint32_t>(static_cast<uint16_t>(o.sortingLayer)));
        MixU32(h, static_cast<uint32_t>(static_cast<uint16_t>(o.zIndex)));
        MixU32(h, o.groupOrder);
        MixFloat(h, o.zDepth);
        MixU32(h, o.sortBackToFront ? 1u : 0u);
        MixU32(h, o.isOpaque ? 1u : 0u);
        if (o.drawOrderMode != DrawOrderMode::Auto) {
            MixU32(h, static_cast<uint32_t>(o.drawOrderMode));
        }
    }
    if (d.deathSubEmitterKey != 0u) {
        MixU64(h, d.deathSubEmitterKey);
    }
    return h;
}

} // namespace

SimCapabilityReport EvaluateSimCapability(const rhi::DeviceCaps& caps, SimMode requestedMode) noexcept {
    SimCapabilityReport report;
    report.requestedMode = requestedMode;
    report.deviceTier = caps.tier;
    report.deviceBackend = caps.backend;

    rhi::Feature missing = rhi::Feature::None;
    if (!rhi::HasFeature(caps.features, rhi::Feature::Compute)) {
        missing = missing | rhi::Feature::Compute;
    }
    if (!rhi::HasFeature(caps.features, rhi::Feature::StorageBuffer)) {
        missing = missing | rhi::Feature::StorageBuffer;
    }
    // Hardware features alone do not provide a VFX simulator or a draw pipeline.
    const bool hasHardwareFeatures = (missing == rhi::Feature::None);

    switch (requestedMode) {
        case SimMode::CpuOnly:
            report.supported = true;
            report.resolvedBackend = ResolvedSimBackend::Cpu;
            report.diagnostic = CapabilityDiagnosticCode::Ok;
            report.missingFeatures = rhi::Feature::None;
            report.reason = StringView("CPU simulation path explicitly selected");
            return report;

        case SimMode::Auto:
            report.supported = true;
            report.resolvedBackend = ResolvedSimBackend::Cpu;
            report.diagnostic = CapabilityDiagnosticCode::FallbackToCpu;
            report.missingFeatures = missing;
            report.reason = hasHardwareFeatures
                ? StringView("VFX GPU simulation unavailable in this build; using CPU")
                : StringView("Compute/StorageBuffer unavailable; falling back to CPU path");
            return report;

        case SimMode::ForceGpu:
            report.supported = false;
            report.resolvedBackend = ResolvedSimBackend::None;
            report.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
            report.missingFeatures = missing;
            report.reason = hasHardwareFeatures
                ? StringView("UnsupportedCapability: VFX GPU simulation unavailable in this build")
                : StringView("UnsupportedCapability: device lacks Compute and/or StorageBuffer");
            return report;
    }

    report.supported = false;
    report.resolvedBackend = ResolvedSimBackend::None;
    report.diagnostic = CapabilityDiagnosticCode::InvalidConfig;
    report.reason = StringView("unknown SimMode");
    return report;
}

Result<CompiledEmitter> CompileEmitter(const EmitterDesc& desc) noexcept {
    if (desc.simulation.maxParticles == 0u) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("maxParticles must be greater than zero", 1u));
    }
    if (desc.simulation.dimensionMode != 2u) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("dimensionMode must be 2", 2u));
    }
    if (desc.attributeMask == 0u || (desc.attributeMask & ~Attr_AllKnown) != 0u) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("invalid particle attributeMask", 3u));
    }
    const uint32_t requiredAttrs = Attr_Position | Attr_Age | Attr_Lifetime;
    if ((desc.attributeMask & requiredAttrs) != requiredAttrs) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("emitter attributeMask must include Position, Age, and Lifetime", 4u));
    }

    // Lifetime validation: strictly positive, finite, min <= max (FX-01).
    if (!IsFiniteFloat(desc.lifetimeMin) || !IsFiniteFloat(desc.lifetimeMax) ||
        !(desc.lifetimeMin > 0.0f) || !(desc.lifetimeMax > 0.0f) || desc.lifetimeMin > desc.lifetimeMax) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("invalid lifetime: must be finite, > 0, and min <= max", 5u));
    }

    if (!IsFiniteFloat(desc.spawnRate) || desc.spawnRate < 0.0f) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("spawnRate must be finite and >= 0", 6u));
    }
    if (desc.burstCount > kMaxBurstsPerEmitter) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("burstCount exceeds kMaxBurstsPerEmitter", 7u));
    }
    for (uint32_t i = 0u; i < desc.burstCount; ++i) {
        const BurstEntry& b = desc.bursts[i];
        if (!IsFiniteFloat(b.time) || b.time < 0.0f || b.count == 0u || b.cycles == 0u ||
            !IsFiniteFloat(b.interval) || b.interval < 0.0f) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("invalid burst entry parameters", 10u + i));
        }
    }

    // InitShape validation.
    if (!IsFiniteFloat(desc.initShape.radius) || desc.initShape.radius < 0.0f ||
        !IsFiniteFloat(desc.initShape.innerRadius) || desc.initShape.innerRadius < 0.0f ||
        desc.initShape.innerRadius > desc.initShape.radius ||
        !IsFiniteVec2(desc.initShape.halfExtents) ||
        desc.initShape.halfExtents.x < 0.0f || desc.initShape.halfExtents.y < 0.0f) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("invalid initShape parameters", 20u));
    }

    if (!IsFiniteVec3(desc.velocityMin) || !IsFiniteVec3(desc.velocityMax) ||
        !IsFiniteFloat(desc.radialSpeedMin) || !IsFiniteFloat(desc.radialSpeedMax) ||
        desc.radialSpeedMin > desc.radialSpeedMax ||
        !IsFiniteVec2(desc.initialSizeMin) || !IsFiniteVec2(desc.initialSizeMax) ||
        desc.initialSizeMin.x < 0.0f || desc.initialSizeMin.y < 0.0f ||
        desc.initialSizeMax.x < desc.initialSizeMin.x || desc.initialSizeMax.y < desc.initialSizeMin.y ||
        !IsFiniteFloat(desc.initialRotationMin) || !IsFiniteFloat(desc.initialRotationMax) ||
        desc.initialRotationMin > desc.initialRotationMax ||
        !IsFiniteFloat(desc.angularVelocity) || !IsFiniteFloat(desc.defaultZDepth) ||
        !IsFiniteVec4(desc.initialCustom0)) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("invalid initial velocity, size, rotation, or custom parameters", 21u));
    }

    if (!IsFiniteVec3(desc.gravity) || !IsFiniteFloat(desc.drag) || desc.drag < 0.0f) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("invalid gravity or negative/non-finite drag", 22u));
    }

    // SizeOverLife curve validation.
    if (static_cast<uint8_t>(desc.sizeOverLife.interpMode) > static_cast<uint8_t>(CurveInterpMode::SmoothStep)) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("invalid sizeOverLife interpMode", 30u));
    }
    if (desc.sizeOverLife.keyCount > kMaxCurveKeys) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("sizeOverLife keyCount exceeds kMaxCurveKeys", 30u));
    }
    for (uint32_t i = 0u; i < desc.sizeOverLife.keyCount; ++i) {
        const SizeKey& k = desc.sizeOverLife.keys[i];
        if (!IsFiniteFloat(k.t) || k.t < 0.0f || k.t > 1.0f ||
            !IsFiniteVec2(k.size) || k.size.x < 0.0f || k.size.y < 0.0f) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("invalid sizeOverLife key", 31u + i));
        }
        if (i > 0u && k.t < desc.sizeOverLife.keys[i - 1u].t) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("sizeOverLife keys must have non-decreasing t", 31u + i));
        }
    }

    // ColorOverLife gradient validation.
    if (static_cast<uint8_t>(desc.colorOverLife.interpMode) > static_cast<uint8_t>(CurveInterpMode::SmoothStep)) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("invalid colorOverLife interpMode", 40u));
    }
    if (desc.colorOverLife.keyCount > kMaxCurveKeys) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("colorOverLife keyCount exceeds kMaxCurveKeys", 40u));
    }
    for (uint32_t i = 0u; i < desc.colorOverLife.keyCount; ++i) {
        const ColorKey& k = desc.colorOverLife.keys[i];
        if (!IsFiniteFloat(k.t) || k.t < 0.0f || k.t > 1.0f) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("invalid colorOverLife key", 41u + i));
        }
        if (i > 0u && k.t < desc.colorOverLife.keys[i - 1u].t) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("colorOverLife keys must have non-decreasing t", 41u + i));
        }
    }

    // AlphaOverLife blend curve validation.
    if (static_cast<uint8_t>(desc.alphaOverLife.interpMode) > static_cast<uint8_t>(CurveInterpMode::SmoothStep)) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("invalid alphaOverLife interpMode", 45u));
    }
    if (desc.alphaOverLife.keyCount > kMaxCurveKeys) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("alphaOverLife keyCount exceeds kMaxCurveKeys", 45u));
    }
    for (uint32_t i = 0u; i < desc.alphaOverLife.keyCount; ++i) {
        const AlphaKey& k = desc.alphaOverLife.keys[i];
        if (!IsFiniteFloat(k.t) || k.t < 0.0f || k.t > 1.0f ||
            !IsFiniteFloat(k.alpha) || k.alpha < 0.0f || k.alpha > 1.0f) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("invalid alphaOverLife key", 46u + i));
        }
        if (i > 0u && k.t < desc.alphaOverLife.keys[i - 1u].t) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("alphaOverLife keys must have non-decreasing t", 46u + i));
        }
    }

    // SubUV validation (wide multiply avoids uint32_t overflow).
    const uint64_t subUvGrid = static_cast<uint64_t>(desc.subUv.columns) * static_cast<uint64_t>(desc.subUv.rows);
    if (desc.subUv.columns == 0u || desc.subUv.rows == 0u || desc.subUv.frameCount == 0u ||
        static_cast<uint64_t>(desc.subUv.frameCount) > subUvGrid ||
        !IsFiniteFloat(desc.subUv.fps) || desc.subUv.fps < 0.0f) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("invalid SubUV grid or frameCount", 50u));
    }

    // RibbonTrail validation (cap maxPoints <= 32767 so 2*maxPoints fits uint16 trail vertex index range).
    if (desc.ribbon.enabled) {
        if (desc.ribbon.maxPoints < 2u || desc.ribbon.maxPoints > 32767u || !IsFiniteFloat(desc.ribbon.pointLifetime) ||
            !(desc.ribbon.pointLifetime > 0.0f) || !IsFiniteFloat(desc.ribbon.minVertexDistance) ||
            desc.ribbon.minVertexDistance < 0.0f || !IsFiniteFloat(desc.ribbon.widthStart) ||
            desc.ribbon.widthStart < 0.0f || !IsFiniteFloat(desc.ribbon.widthEnd) ||
            desc.ribbon.widthEnd < 0.0f || !IsFiniteFloat(desc.ribbon.zDepth)) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("invalid RibbonTrail configuration", 60u));
        }
        if (static_cast<uint8_t>(desc.ribbon.alphaOverLife.interpMode) >
                static_cast<uint8_t>(CurveInterpMode::SmoothStep) ||
            desc.ribbon.alphaOverLife.keyCount > kMaxCurveKeys) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("invalid RibbonTrail alphaOverLife configuration", 61u));
        }
        for (uint32_t i = 0u; i < desc.ribbon.alphaOverLife.keyCount; ++i) {
            const AlphaKey& k = desc.ribbon.alphaOverLife.keys[i];
            if (!IsFiniteFloat(k.t) || k.t < 0.0f || k.t > 1.0f ||
                !IsFiniteFloat(k.alpha) || k.alpha < 0.0f || k.alpha > 1.0f) {
                return Result<CompiledEmitter>::Failure(
                    MakeCompileError("invalid RibbonTrail alphaOverLife key", 62u + i));
            }
            if (i > 0u && k.t < desc.ribbon.alphaOverLife.keys[i - 1u].t) {
                return Result<CompiledEmitter>::Failure(
                    MakeCompileError("RibbonTrail alphaOverLife keys must have non-decreasing t", 62u + i));
            }
        }
    }

    // Outputs validation.
    if (desc.outputCount > kMaxOutputsPerEmitter) {
        return Result<CompiledEmitter>::Failure(
            MakeCompileError("outputCount exceeds kMaxOutputsPerEmitter", 70u));
    }
    for (uint32_t i = 0u; i < desc.outputCount; ++i) {
        const OutputConfig& o = desc.outputs[i];
        if (static_cast<uint8_t>(o.type) >= static_cast<uint8_t>(OutputType::Count) ||
            static_cast<uint8_t>(o.canvasTarget) > static_cast<uint8_t>(CanvasTarget::ScreenCanvas) ||
            !IsValidBlendMode(o.blendMode) ||
            static_cast<uint8_t>(o.drawOrderMode) > static_cast<uint8_t>(DrawOrderMode::LocalYSort) ||
            !IsFiniteFloat(o.zDepth)) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("invalid OutputConfig", 71u + i));
        }
        if (o.isOpaque && !IsOpaqueBlendMode(o.blendMode)) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("isOpaque output requires Opaque blendMode", 71u + i));
        }
        if (o.drawOrderMode == DrawOrderMode::ExplicitDepthOpaqueFrontToBack &&
            (!IsOpaqueBlendMode(o.blendMode) || !o.isOpaque || o.zDepth < 0.0f || o.zDepth > 1.0f)) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("ExplicitDepthOpaqueFrontToBack output requires Opaque blendMode and zDepth in [0,1]",
                                 71u + i));
        }
        const bool usesTransparentDepth =
            (o.drawOrderMode == DrawOrderMode::TransparentDepthBackToFront) ||
            (o.drawOrderMode == DrawOrderMode::Auto && o.sortBackToFront && !o.isOpaque);
        if (usesTransparentDepth && (o.zDepth < 0.0f || o.zDepth > 1.0f)) {
            return Result<CompiledEmitter>::Failure(
                MakeCompileError("TransparentDepthBackToFront output requires zDepth in [0,1]", 71u + i));
        }
    }

    CompiledEmitter compiled;
    compiled.desc = desc;
    compiled.compiledHash = ComputeEmitterHash(desc);
    compiled.valid = true;
    return Result<CompiledEmitter>::Success(compiled);
}

Result<CompiledEffectAsset> CompileEffectAsset(const EffectAssetDesc& asset, AllocatorContext allocator) noexcept {
    if (!allocator.IsValid()) {
        return Result<CompiledEffectAsset>::Failure(MakeCompileError("invalid allocator for EffectAsset", 80u));
    }
    if (asset.emitters.IsEmpty() || asset.emitters.Size() > kMaxEmittersPerEffect) {
        return Result<CompiledEffectAsset>::Failure(
            MakeCompileError("EffectAsset must contain 1..kMaxEmittersPerEffect emitters", 81u));
    }

    CompiledEffectAsset out;
    out.m_assetGuid = asset.assetGuid;
    out.m_emitters = Array<CompiledEmitter>(allocator);
    if (!out.m_emitters.Reserve(asset.emitters.Size())) {
        return Result<CompiledEffectAsset>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.Compiler"), StringView("EffectAsset reserve failed"), 82u});
    }

    uint64_t hash = kFnvOffsetBasis64;
    MixU64(hash, asset.assetGuid);
    MixU32(hash, static_cast<uint32_t>(asset.emitters.Size()));

    for (size_t i = 0u; i < asset.emitters.Size(); ++i) {
        Result<CompiledEmitter> compiled = CompileEmitter(asset.emitters[i]);
        if (compiled.IsErr()) {
            return Result<CompiledEffectAsset>::Failure(compiled.GetError());
        }
        MixU64(hash, compiled.Value().compiledHash);
        (void)out.m_emitters.TryPushBack(compiled.Value());
    }

    out.m_compiledHash = hash;
    out.m_valid = true;
    return Result<CompiledEffectAsset>::Success(std::move(out));
}

void DeterministicSinCos(float radians, float& outSin, float& outCos) noexcept {
    if (!IsFiniteFloat(radians)) {
        outSin = 0.0f;
        outCos = 1.0f;
        return;
    }
    // Range reduction to [-pi, pi] using pure float32 operations (no libm sinf/cosf drift),
    // with safe range guard before int32 conversion to prevent UBSan float-to-int overflow.
    const float scaled = radians / kTwoPi;
    float x = 0.0f;
    if (scaled > -1.0e7f && scaled < 1.0e7f) {
        const float turns = static_cast<float>(static_cast<int32_t>(radians >= 0.0f ? (scaled + 0.5f) : (scaled - 0.5f)));
        x = radians - turns * kTwoPi;
    } else {
        x = fmodf(radians, kTwoPi);
        if (x > kPi) {
            x -= kTwoPi;
        } else if (x < -kPi) {
            x += kTwoPi;
        }
    }
    float cosSign = 1.0f;
    if (x > kHalfPi) {
        x = kPi - x;
        cosSign = -1.0f;
    } else if (x < -kHalfPi) {
        x = -kPi - x;
        cosSign = -1.0f;
    }

    const float x2 = x * x;
    const float x3 = x2 * x;
    const float x4 = x2 * x2;
    const float x5 = x4 * x;
    const float x6 = x4 * x2;
    const float x7 = x6 * x;
    const float x8 = x4 * x4;

    outSin = x - x3 * (1.0f / 6.0f) + x5 * (1.0f / 120.0f) - x7 * (1.0f / 5040.0f);
    outCos = cosSign * (1.0f - x2 * 0.5f + x4 * (1.0f / 24.0f) - x6 * (1.0f / 720.0f) + x8 * (1.0f / 40320.0f));
}

namespace {

[[nodiscard]] float ApplyCurveInterp(float alpha, CurveInterpMode mode) noexcept {
    if (!(alpha > 0.0f)) {
        return 0.0f;
    }
    if (alpha >= 1.0f) {
        return mode == CurveInterpMode::Step ? 0.0f : 1.0f;
    }
    switch (mode) {
        case CurveInterpMode::Step:
            return 0.0f;
        case CurveInterpMode::SmoothStep:
            return alpha * alpha * (3.0f - 2.0f * alpha);
        case CurveInterpMode::Linear:
        default:
            return alpha;
    }
}

} // namespace

Vec2 EvaluateSizeOverLife(const SizeOverLifeConfig& curve, float normalizedAge, Vec2 fallbackSize) noexcept {
    if (curve.keyCount == 0u) {
        return fallbackSize;
    }
    if (curve.keyCount == 1u || !(normalizedAge > curve.keys[0u].t)) {
        return curve.keys[0u].size;
    }
    const uint32_t last = curve.keyCount - 1u;
    if (normalizedAge >= curve.keys[last].t) {
        return curve.keys[last].size;
    }
    for (uint32_t i = 0u; i < last; ++i) {
        const SizeKey& a = curve.keys[i];
        const SizeKey& b = curve.keys[i + 1u];
        if (normalizedAge <= b.t) {
            if (curve.interpMode == CurveInterpMode::Step) {
                return (normalizedAge >= b.t) ? b.size : a.size;
            }
            const float span = b.t - a.t;
            const float rawAlpha = span > 1e-7f ? (normalizedAge - a.t) / span : 0.0f;
            const float alpha = ApplyCurveInterp(rawAlpha, curve.interpMode);
            return Vec2(a.size.x + (b.size.x - a.size.x) * alpha, a.size.y + (b.size.y - a.size.y) * alpha);
        }
    }
    return curve.keys[last].size;
}

uint32_t EvaluateColorOverLife(const ColorOverLifeConfig& curve, float normalizedAge,
                               uint32_t fallbackRGBA) noexcept {
    if (curve.keyCount == 0u) {
        return fallbackRGBA;
    }
    if (curve.keyCount == 1u || !(normalizedAge > curve.keys[0u].t)) {
        return curve.keys[0u].colorRGBA;
    }
    const uint32_t last = curve.keyCount - 1u;
    if (normalizedAge >= curve.keys[last].t) {
        return curve.keys[last].colorRGBA;
    }
    for (uint32_t i = 0u; i < last; ++i) {
        const ColorKey& a = curve.keys[i];
        const ColorKey& b = curve.keys[i + 1u];
        if (normalizedAge <= b.t) {
            if (curve.interpMode == CurveInterpMode::Step) {
                return (normalizedAge >= b.t) ? b.colorRGBA : a.colorRGBA;
            }
            const float span = b.t - a.t;
            const float rawAlpha = span > 1e-7f ? (normalizedAge - a.t) / span : 0.0f;
            const float alpha = ApplyCurveInterp(rawAlpha, curve.interpMode);
            return LerpRGBA8(a.colorRGBA, b.colorRGBA, alpha);
        }
    }
    return curve.keys[last].colorRGBA;
}

float EvaluateAlphaOverLife(const AlphaOverLifeConfig& curve, float normalizedAge, float fallbackAlpha) noexcept {
    if (curve.keyCount == 0u) {
        if (!(fallbackAlpha > 0.0f)) {
            return 0.0f;
        }
        return fallbackAlpha > 1.0f ? 1.0f : fallbackAlpha;
    }
    if (curve.keyCount == 1u || !(normalizedAge > curve.keys[0u].t)) {
        return curve.keys[0u].alpha;
    }
    const uint32_t last = curve.keyCount - 1u;
    if (normalizedAge >= curve.keys[last].t) {
        return curve.keys[last].alpha;
    }
    for (uint32_t i = 0u; i < last; ++i) {
        const AlphaKey& a = curve.keys[i];
        const AlphaKey& b = curve.keys[i + 1u];
        if (normalizedAge <= b.t) {
            if (curve.interpMode == CurveInterpMode::Step) {
                return (normalizedAge >= b.t) ? b.alpha : a.alpha;
            }
            const float span = b.t - a.t;
            const float rawAlpha = span > 1e-7f ? (normalizedAge - a.t) / span : 0.0f;
            const float alpha = ApplyCurveInterp(rawAlpha, curve.interpMode);
            const float val = a.alpha + (b.alpha - a.alpha) * alpha;
            if (!(val > 0.0f)) {
                return 0.0f;
            }
            return val > 1.0f ? 1.0f : val;
        }
    }
    return curve.keys[last].alpha;
}

} // namespace nova::vfx

#ifndef NOVA_VFX_SEPARATE_DATA_LOADER_TU
#include "data/vfx_data_loader.cpp"
#endif
