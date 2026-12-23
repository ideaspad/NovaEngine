#include "analytic_runtime.hpp"

#include <math.h>

namespace nova::vfx::analytic {
namespace {

[[nodiscard]] Error MakeRuntimeError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Vfx.AnalyticRuntime"), StringView(msg), pos};
}

[[nodiscard]] bool BoundsOverlapViewport(const EmitterBounds2D& bounds, const Rect2& vp) noexcept {
    if (!bounds.hasGeometry) {
        return false;
    }
    if (bounds.conservative) {
        return true;
    }
    if (vp.IsEmpty() || !vp.IsFinite()) {
        return false;
    }
    const Vec2 vpEnd = vp.End();
    return bounds.maxPoint.x >= vp.position.x && bounds.minPoint.x <= vpEnd.x &&
           bounds.maxPoint.y >= vp.position.y && bounds.minPoint.y <= vpEnd.y;
}

template <typename T>
[[nodiscard]] bool EnsureCapacityForPush(Array<T>& arr) noexcept {
    if (arr.Size() < arr.Capacity()) {
        return true;
    }
    const size_t nextCap = arr.Capacity() == 0u ? 8u : arr.Capacity() * 2u;
    return arr.Reserve(nextCap);
}

} // namespace

AnalyticEligibilityResult ClassifyNef1GroupForAnalytic(const Nef1Plan& plan, uint32_t groupRow,
                                                       uint32_t extraStatefulMask) noexcept {
    AnalyticEligibilityResult res{};
    if (!plan.IsValid() || groupRow >= plan.Groups().Size()) {
        res.eligible = false;
        res.firstRejectReason = AnalyticRejectReason::RequiresHistoryOrFeedback;
        res.recommendedFallback = AnalyticFallbackTarget::Invalid;
        res.reasonText = StringView("invalid NEF1 plan or groupRow out of range");
        return res;
    }

    const Nef1GroupRow& group = plan.Groups()[groupRow];
    res.offendingEmitterId = group.minEmitterId;

    uint32_t mask = extraStatefulMask;
    uint32_t firstOffender = group.minEmitterId;
    bool offenderLocked = false;
    auto recordOffender = [&](uint32_t emitterId) noexcept {
        if (!offenderLocked) {
            firstOffender = emitterId;
            offenderLocked = true;
        }
    };

    const Span<const Nef1NodeRow> nodes = plan.Nodes();
    const Span<const Nef1OutputRow> outputs = plan.Outputs();
    bool exceededAgeBound = false;
    uint32_t ageOffender = group.minEmitterId;

    for (size_t i = 0u; i < nodes.Size(); ++i) {
        const Nef1NodeRow& node = nodes[i];
        if (node.groupRow != groupRow) {
            continue;
        }

        if ((node.featureBits & Nef1Feature_SpeedLimit) != 0u || node.speedLimit > 0.0f) {
            mask |= AnalyticStateful_SpeedLimit;
            recordOffender(node.emitterId);
        }
        if ((node.featureBits & Nef1Feature_DeathInherit) != 0u ||
            (node.dataNeeds & Nef1Need_ParentDeathSnapshot) != 0u || node.deathEdges.count > 0u) {
            mask |= AnalyticStateful_DeathCascade;
            recordOffender(node.emitterId);
        }
        if ((node.featureBits & Nef1Feature_TrailHistory) != 0u ||
            (node.dataNeeds & Nef1Need_TrailHistory) != 0u) {
            mask |= AnalyticStateful_TrailHistory;
            recordOffender(node.emitterId);
        }
        for (uint32_t o = 0u; o < node.outputs.count; ++o) {
            const uint32_t outIdx = node.outputs.first + o;
            if (outIdx < outputs.Size() &&
                (outputs[outIdx].kind == static_cast<uint8_t>(Nef1OutputKind::Trail) ||
                 outputs[outIdx].historyRow >= 0)) {
                mask |= AnalyticStateful_TrailHistory;
                recordOffender(node.emitterId);
            }
        }

        const Result<uint64_t> lifeSteps = ComputeQuantizedLifetimeSteps(node.lifetimeNs, plan.Header().stepHz);
        if (lifeSteps.IsErr() || lifeSteps.Value() > kAnalyticMaxLiveAgeSteps) {
            if (!exceededAgeBound) {
                exceededAgeBound = true;
                ageOffender = node.emitterId;
            }
        }
    }

    if (group.maxParentEventsPerStep > 0u || group.maxCascadeBirthRequestsPerStep > 0u) {
        mask |= AnalyticStateful_DeathCascade;
    }
    if (group.maxHistoryPoints > 0u) {
        mask |= AnalyticStateful_TrailHistory;
    }

    res.rejectedStatefulMask = mask;
    if (mask != AnalyticStateful_None) {
        res.eligible = false;
        res.offendingEmitterId = firstOffender;
        res.firstRejectReason = FirstStatefulRejectReason(mask, res.reasonText);
        res.recommendedFallback = AnalyticFallbackTarget::ComputeOrCpu;
        return res;
    }

    if (exceededAgeBound) {
        res.eligible = false;
        res.offendingEmitterId = ageOffender;
        res.firstRejectReason = AnalyticRejectReason::LiveAgeExceeds24BitBound;
        res.recommendedFallback = AnalyticFallbackTarget::ComputeOrCpu;
        res.reasonText = StringView("NEF1 node lifetime exceeds 2^24 analytic step precision bound");
        return res;
    }

    if ((group.semanticCandidates & Nef1Path_Analytic) == 0u) {
        res.eligible = false;
        res.offendingEmitterId = group.minEmitterId;
        res.firstRejectReason = AnalyticRejectReason::RequiresHistoryOrFeedback;
        res.recommendedFallback = AnalyticFallbackTarget::ComputeOrCpu;
        res.reasonText = StringView("NEF1 dependency group semantic candidates exclude Analytic GPU");
        return res;
    }

    res.eligible = true;
    res.firstRejectReason = AnalyticRejectReason::None;
    res.recommendedFallback = AnalyticFallbackTarget::None;
    res.reasonText = StringView("NEF1 dependency group eligible for Analytic GPU");
    return res;
}

Result<void> ValidateAnalyticGeometrySlice(const AnalyticGeometrySlice& geometry) noexcept {
    if (!geometry.vertexBuffer.IsValid() || !geometry.indexBuffer.IsValid()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidHandle, "analytic geometry missing vertex or index buffer", 1u));
    }
    if (geometry.vertexCount == 0u || geometry.indexCount == 0u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "analytic geometry vertexCount and indexCount must be > 0", 2u));
    }
    if (geometry.maxIndexValue >= geometry.vertexCount) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "analytic geometry maxIndexValue exceeds vertexCount", 3u));
    }
    if (geometry.indexFormat == rhi::IndexFormat::Uint16 && geometry.maxIndexValue > 65535u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "uint16 analytic geometry index exceeds 65535", 4u));
    }
    return Result<void>::Success();
}

Result<AnalyticRecordStats> RecordAnalyticDraws(rhi::CommandEncoder& encoder,
                                                const AnalyticRecordDrawParams& params) noexcept {
    AnalyticRecordStats stats{};
    if (!encoder.InRenderPass()) {
        return Result<AnalyticRecordStats>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "RecordAnalyticDraws requires an active render pass", 1u));
    }
    if (params.segments.IsEmpty()) {
        return Result<AnalyticRecordStats>::Success(stats);
    }
    if (!params.pipeline.IsValid()) {
        return Result<AnalyticRecordStats>::Failure(
            MakeRuntimeError(ErrorCode::InvalidHandle, "invalid analytic render pipeline handle", 2u));
    }
    const Result<void> geomCheck = ValidateAnalyticGeometrySlice(params.geometry);
    if (geomCheck.IsErr()) {
        return Result<AnalyticRecordStats>::Failure(geomCheck.GetError());
    }

    // Preflight every segment before encoding any commands so invalid bounds produce zero partial draws.
    uint32_t nonEmptyCount = 0u;
    for (size_t i = 0u; i < params.segments.Size(); ++i) {
        const AnalyticDrawSegment& seg = params.segments[i];
        if (seg.instanceCount == 0u) {
            continue;
        }
        if (!seg.birthBuffer.IsValid()) {
            return Result<AnalyticRecordStats>::Failure(
                MakeRuntimeError(ErrorCode::InvalidHandle, "invalid birth page buffer in segment", static_cast<uint32_t>(i)));
        }
        if (seg.byteOffset > params.birthPageBufferByteSize ||
            static_cast<uint64_t>(seg.instanceCount) >
                (params.birthPageBufferByteSize - seg.byteOffset) / kAnalyticBirthRecordBytes) {
            return Result<AnalyticRecordStats>::Failure(MakeRuntimeError(
                ErrorCode::InvalidArgument, "analytic birth segment exceeds page buffer byte size", static_cast<uint32_t>(i)));
        }
        ++nonEmptyCount;
    }

    if (nonEmptyCount == 0u) {
        return Result<AnalyticRecordStats>::Success(stats);
    }

    const Result<void> pipeRes = encoder.SetPipeline(params.pipeline);
    if (pipeRes.IsErr()) {
        return Result<AnalyticRecordStats>::Failure(pipeRes.GetError());
    }
    if (params.hasScissor) {
        const Result<void> scRes = encoder.SetScissor(params.scissor);
        if (scRes.IsErr()) {
            return Result<AnalyticRecordStats>::Failure(scRes.GetError());
        }
    }
    for (uint32_t g = 0u; g < static_cast<uint32_t>(params.bindGroups.Size()); ++g) {
        if (params.bindGroups[g].IsValid()) {
            const Result<void> bgRes = encoder.SetBindGroup(g, params.bindGroups[g]);
            if (bgRes.IsErr()) {
                return Result<AnalyticRecordStats>::Failure(bgRes.GetError());
            }
        }
    }

    // Bind geometry slot 0 and index buffer once for the batch; rebind slot 1 per contiguous birth segment.
    // Pass exact consumed byte ranges (P06/TD-015) so partial-page uploads pass strict read-range validation.
    const uint64_t geomVbBytes = static_cast<uint64_t>(params.geometry.vertexCount) * kAnalyticGeometryVertexBytes;
    const Result<void> vb0Res =
        encoder.SetVertexBuffer(0u, params.geometry.vertexBuffer, params.geometry.vertexByteOffset, geomVbBytes);
    if (vb0Res.IsErr()) {
        return Result<AnalyticRecordStats>::Failure(vb0Res.GetError());
    }
    const Result<void> ibRes = encoder.SetIndexBuffer(params.geometry.indexBuffer, params.geometry.indexFormat,
                                                      params.geometry.indexByteOffset);
    if (ibRes.IsErr()) {
        return Result<AnalyticRecordStats>::Failure(ibRes.GetError());
    }

    for (size_t i = 0u; i < params.segments.Size(); ++i) {
        const AnalyticDrawSegment& seg = params.segments[i];
        if (seg.instanceCount == 0u) {
            continue;
        }
        const uint64_t segBytes = static_cast<uint64_t>(seg.instanceCount) * kAnalyticBirthRecordBytes;
        const Result<void> vb1Res = encoder.SetVertexBuffer(1u, seg.birthBuffer, seg.byteOffset, segBytes);
        if (vb1Res.IsErr()) {
            return Result<AnalyticRecordStats>::Failure(vb1Res.GetError());
        }
        // WebGL2 / GLES3 portable: firstInstance = 0, baseVertex = 0; segment start encoded in slot-1 byteOffset.
        const Result<void> drawRes = encoder.DrawIndexed(params.geometry.indexCount, seg.instanceCount, 0u, 0, 0u);
        if (drawRes.IsErr()) {
            return Result<AnalyticRecordStats>::Failure(drawRes.GetError());
        }
        ++stats.segmentsRecorded;
        ++stats.drawIndexedCalls;
        stats.instancesRecorded += seg.instanceCount;
    }

    return Result<AnalyticRecordStats>::Success(stats);
}

// ============================================================================
// AnalyticParticleEmitter
// ============================================================================

Result<void> AnalyticParticleEmitter::ValidateConfig(const AnalyticEmitterConfig& config) const noexcept {
    if (config.maxParticles == 0u || config.stepHz == 0u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid analytic emitter configuration", 1u));
    }
    if (!IsValidBlendMode(config.blendMode)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid analytic emitter blend mode", 2u));
    }
    if (!IsFiniteFloat(config.acceleration.x) || !IsFiniteFloat(config.acceleration.y) ||
        !IsFiniteFloat(config.orbitAngularVel)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite analytic emitter motion parameters", 3u));
    }
    for (uint32_t i = 0u; i < 4u; ++i) {
        if (!IsFiniteFloat(config.tintRGBA[i])) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite analytic tintRGBA", 4u + i));
        }
    }
    if (config.statefulModuleMask != AnalyticStateful_None) {
        StringView reason{};
        const AnalyticRejectReason reject = FirstStatefulRejectReason(config.statefulModuleMask, reason);
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::UnsupportedPlatform, AnalyticRejectReasonName(reject), static_cast<uint32_t>(reject)));
    }
    if (!ValidateAnalyticStretchConfig(config.stretch)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid analytic stretch billboard config", 10u));
    }
    if (!ValidateAnalyticFlipbookConfig(config.flipbook)) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid analytic flipbook config", 11u));
    }
    return Result<void>::Success();
}

Result<void> AnalyticParticleEmitter::Initialize(AllocatorContext allocator, const AnalyticEmitterConfig& config,
                                                 uint64_t initialDeviceGeneration) noexcept {
    if (!allocator.IsValid() || initialDeviceGeneration == 0u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid allocator or device generation", 1u));
    }
    const Result<void> cfgRes = ValidateConfig(config);
    if (cfgRes.IsErr()) {
        return cfgRes;
    }

    const Result<void> curveRes = m_curvePage.Initialize(allocator, kAnalyticCurveSliceRowCount);
    if (curveRes.IsErr()) {
        return curveRes;
    }
    const Result<void> poolRes = m_birthPool.Initialize(allocator, config.maxParticles, initialDeviceGeneration);
    if (poolRes.IsErr()) {
        m_curvePage.Reset();
        return poolRes;
    }

    m_allocator = allocator;
    m_config = config;
    m_sharedCurvePage = nullptr;
    m_curveSlice = MakeAnalyticCurveSlice(0u, kAnalyticCurveSliceRowCount);
    m_completedStep = 0u;
    m_emissionComplete = false;
    m_drainLatched = false;
    m_drainStep = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

Result<void> AnalyticParticleEmitter::InitializeWithSharedCurvePage(AllocatorContext allocator,
                                                                    const AnalyticEmitterConfig& config,
                                                                    AnalyticCurvePage* sharedCurvePage,
                                                                    const AnalyticCurveSlice& curveSlice,
                                                                    uint64_t initialDeviceGeneration) noexcept {
    if (!allocator.IsValid() || initialDeviceGeneration == 0u || sharedCurvePage == nullptr ||
        !sharedCurvePage->IsInitialized()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid allocator, device generation, or shared curve page", 1u));
    }
    if (curveSlice.rowCount < kAnalyticCurveSliceRowCount ||
        curveSlice.baseRow > sharedCurvePage->Height() ||
        curveSlice.rowCount > sharedCurvePage->Height() - curveSlice.baseRow) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "curve slice exceeds shared curve page height", curveSlice.baseRow));
    }
    const Result<void> cfgRes = ValidateConfig(config);
    if (cfgRes.IsErr()) {
        return cfgRes;
    }

    const Result<void> poolRes = m_birthPool.Initialize(allocator, config.maxParticles, initialDeviceGeneration);
    if (poolRes.IsErr()) {
        return poolRes;
    }

    m_curvePage.Reset();
    m_allocator = allocator;
    m_config = config;
    m_sharedCurvePage = sharedCurvePage;
    m_curveSlice = curveSlice;
    m_completedStep = 0u;
    m_emissionComplete = false;
    m_drainLatched = false;
    m_drainStep = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void AnalyticParticleEmitter::Reset() noexcept {
    m_curvePage.Reset();
    m_sharedCurvePage = nullptr;
    m_curveSlice = AnalyticCurveSlice{};
    m_birthPool.Reset();
    m_completedStep = 0u;
    m_emissionComplete = false;
    m_drainLatched = false;
    m_drainStep = 0u;
    m_initialized = false;
}

Result<bool> AnalyticParticleEmitter::TrySpawnParticle(const AnalyticBirthRecord& record, uint64_t lifetimeSteps,
                                                       uint32_t& outSlotIndex, uint64_t& outBirthSeq) noexcept {
    if (!m_initialized) {
        return Result<bool>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "AnalyticParticleEmitter uninitialized", 1u));
    }
    return m_birthPool.TrySpawn(record, m_completedStep, lifetimeSteps, outSlotIndex, outBirthSeq);
}

Result<uint32_t> AnalyticParticleEmitter::AdvanceToStep(uint64_t targetStep) noexcept {
    if (!m_initialized) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "AnalyticParticleEmitter uninitialized", 1u));
    }
    if (targetStep < m_completedStep) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "analytic targetStep cannot move backward", 2u));
    }
    if (targetStep == m_completedStep) {
        return Result<uint32_t>::Success(0u);
    }

    m_completedStep = targetStep;
    const uint32_t expired = m_birthPool.ExpireAtStep(m_completedStep);
    if (m_emissionComplete && !m_drainLatched && m_birthPool.AliveCount() == 0u) {
        m_drainLatched = true;
        m_drainStep = m_completedStep;
    }
    return Result<uint32_t>::Success(expired);
}

void AnalyticParticleEmitter::SetEmissionComplete(bool complete) noexcept {
    m_emissionComplete = complete;
    if (m_emissionComplete && !m_drainLatched && m_birthPool.AliveCount() == 0u) {
        m_drainLatched = true;
        m_drainStep = m_completedStep;
    }
}

AnalyticFrameUniforms AnalyticParticleEmitter::BuildFrameUniforms(const Mat3& simToViewportAffine) const noexcept {
    AnalyticFrameUniforms u{};
    u.completedStepLo = static_cast<uint32_t>(m_completedStep & UINT64_C(0xFFFFFFFF));
    u.instanceSeedLo = static_cast<uint32_t>(m_config.instanceSeed & UINT64_C(0xFFFFFFFF));
    u.instanceSeedHi = static_cast<uint32_t>((m_config.instanceSeed >> 32u) & UINT64_C(0xFFFFFFFF));
    u.emitterIdLo = static_cast<uint32_t>(m_config.emitterId & UINT64_C(0xFFFFFFFF));
    u.emitterIdHi = static_cast<uint32_t>((m_config.emitterId >> 32u) & UINT64_C(0xFFFFFFFF));

    u.stepSec = 1.0f / static_cast<float>(m_config.stepHz);
    u.accelX = m_config.acceleration.x;
    u.accelY = m_config.acceleration.y;
    u.orbitAngularVel = m_config.orbitAngularVel;
    SetAffineFromMat3(u, simToViewportAffine);

    const AnalyticCurvePage& page = CurvePage();
    page.ApplyCurveSliceToUniforms(m_curveSlice, u);
    SetAnalyticStretchUniforms(u, m_config.stretch);
    SetAnalyticFlipbookUniforms(u, m_config.flipbook);

    if (m_config.useSeparateSizeXYWeight) {
        EnableAnalyticFeatureFlags(u, AnalyticFeature_SizeSeparateXY);
    }
    const BlendMode bm = static_cast<BlendMode>(m_config.blendMode);
    if (bm == BlendMode::PremultipliedAlpha || bm == BlendMode::Multiply) {
        EnableAnalyticFeatureFlags(u, AnalyticFeature_PremultiplyAlpha);
    }

    for (uint32_t i = 0u; i < 4u; ++i) {
        u.tintRGBA[i] = m_config.tintRGBA[i];
    }
    return u;
}

Result<void> AnalyticParticleEmitter::EvaluateLiveParticles(
    const Mat3& simToViewportAffine, Array<AnalyticEvaluatedParticle>& outEvaluated) const noexcept {
    outEvaluated.Clear();
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "AnalyticParticleEmitter uninitialized", 1u));
    }
    const Span<const uint32_t> live = m_birthPool.LiveSlotsInBirthOrder();
    if (live.IsEmpty()) {
        return Result<void>::Success();
    }
    if (live.Size() > outEvaluated.Capacity() && !outEvaluated.Reserve(live.Size())) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "failed to reserve evaluated analytic particles", 2u));
    }
    const AnalyticFrameUniforms uniforms = BuildFrameUniforms(simToViewportAffine);
    const AnalyticCurvePage& page = CurvePage();
    const Span<const AnalyticLogicalSlot> slots = m_birthPool.LogicalSlots();
    for (size_t i = 0u; i < live.Size(); ++i) {
        const AnalyticLogicalSlot& slot = slots[live[i]];
        (void)outEvaluated.TryPushBack(
            EvaluateAnalyticParticle(slot.record, uniforms, page, m_config.blendMode));
    }
    return Result<void>::Success();
}

EmitterBounds2D AnalyticParticleEmitter::ComputeCurrentBounds(const Mat3& simToWorldAffine) const noexcept {
    EmitterBounds2D bounds{};
    if (!m_initialized || m_birthPool.AliveCount() == 0u) {
        return bounds;
    }
    const AnalyticFrameUniforms uniforms = BuildFrameUniforms(simToWorldAffine);
    const AnalyticCurvePage& page = CurvePage();
    const Span<const uint32_t> live = m_birthPool.LiveSlotsInBirthOrder();
    const Span<const AnalyticLogicalSlot> slots = m_birthPool.LogicalSlots();

    const float row0Scale = sqrtf(simToWorldAffine.m[0][0] * simToWorldAffine.m[0][0] +
                                  simToWorldAffine.m[0][1] * simToWorldAffine.m[0][1]);
    const float row1Scale = sqrtf(simToWorldAffine.m[1][0] * simToWorldAffine.m[1][0] +
                                  simToWorldAffine.m[1][1] * simToWorldAffine.m[1][1]);
    if (!IsFiniteFloat(row0Scale) || !IsFiniteFloat(row1Scale)) {
        bounds.hasGeometry = true;
        bounds.conservative = true;
        return bounds;
    }

    bool first = true;
    for (size_t i = 0u; i < live.Size(); ++i) {
        const AnalyticEvaluatedParticle p =
            EvaluateAnalyticParticle(slots[live[i]].record, uniforms, page, m_config.blendMode);
        const float halfDiag = 0.5f * sqrtf(p.effectiveSize.x * p.effectiveSize.x +
                                            p.effectiveSize.y * p.effectiveSize.y);
        // Cauchy-Schwarz exact world-axis bound of the sim-space bounding disk under arbitrary 2D affine transform.
        const float extX = halfDiag * row0Scale;
        const float extY = halfDiag * row1Scale;
        const float minX = p.viewportCenter.x - extX;
        const float maxX = p.viewportCenter.x + extX;
        const float minY = p.viewportCenter.y - extY;
        const float maxY = p.viewportCenter.y + extY;
        if (!IsFiniteFloat(minX) || !IsFiniteFloat(maxX) || !IsFiniteFloat(minY) || !IsFiniteFloat(maxY)) {
            bounds.hasGeometry = true;
            bounds.conservative = true;
            return bounds;
        }
        if (first) {
            bounds.minPoint = Vec2(minX, minY);
            bounds.maxPoint = Vec2(maxX, maxY);
            bounds.hasGeometry = true;
            first = false;
        } else {
            if (minX < bounds.minPoint.x) bounds.minPoint.x = minX;
            if (minY < bounds.minPoint.y) bounds.minPoint.y = minY;
            if (maxX > bounds.maxPoint.x) bounds.maxPoint.x = maxX;
            if (maxY > bounds.maxPoint.y) bounds.maxPoint.y = maxY;
        }
    }
    return bounds;
}

// ============================================================================
// AnalyticMultiEmitterBatch
// ============================================================================

Result<void> AnalyticMultiEmitterBatch::Initialize(AllocatorContext allocator, uint32_t maxEmitters,
                                                   uint64_t initialDeviceGeneration) noexcept {
    if (!allocator.IsValid() || maxEmitters == 0u || maxEmitters > kAnalyticMaxBatchEmitters ||
        initialDeviceGeneration == 0u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid multi-emitter analytic batch parameters", 1u));
    }

    const uint32_t requiredRows = maxEmitters * kAnalyticCurveSliceRowCount;
    const Result<void> curveRes = m_sharedCurvePage.Initialize(allocator, requiredRows);
    if (curveRes.IsErr()) {
        return curveRes;
    }

    Array<AnalyticParticleEmitter> emitters(allocator);
    Array<uint64_t> offsets(allocator);
    if (!emitters.Reserve(maxEmitters) || !offsets.Reserve(maxEmitters)) {
        m_sharedCurvePage.Reset();
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "failed to reserve multi-emitter analytic batch arrays", 2u));
    }

    m_allocator = allocator;
    m_emitters = std::move(emitters);
    m_emitterSlotOffsets = std::move(offsets);
    m_emitterCount = 0u;
    m_maxEmitters = maxEmitters;
    m_totalSlotCapacity = 0u;
    m_completedStep = 0u;
    m_deviceGeneration = initialDeviceGeneration;
    m_initialized = true;
    return Result<void>::Success();
}

void AnalyticMultiEmitterBatch::Reset() noexcept {
    m_emitters.Reset();
    m_emitterSlotOffsets.Reset();
    m_sharedCurvePage.Reset();
    m_emitterCount = 0u;
    m_maxEmitters = 0u;
    m_totalSlotCapacity = 0u;
    m_completedStep = 0u;
    m_deviceGeneration = 0u;
    m_initialized = false;
}

Result<uint32_t> AnalyticMultiEmitterBatch::AddEmitter(const AnalyticEmitterConfig& config,
                                                       AnalyticEligibilityResult* outEligibility) noexcept {
    if (!m_initialized) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "AnalyticMultiEmitterBatch uninitialized", 1u));
    }

    AnalyticEligibilityDesc eligDesc{};
    eligDesc.emitterId = static_cast<uint32_t>(config.emitterId & UINT64_C(0xFFFFFFFF));
    eligDesc.statefulModuleMask = config.statefulModuleMask;
    eligDesc.usesVelocityStretch = config.stretch.enabled;
    eligDesc.stretch = config.stretch;
    eligDesc.usesFlipbook =
        (config.flipbook.columns != 1u || config.flipbook.rows != 1u || config.flipbook.frameCount != 1u ||
         config.flipbook.startFrame != 0u || config.flipbook.fps != 0.0f);
    eligDesc.flipbook = config.flipbook;
    eligDesc.requiredCurveRows = kAnalyticCurveSliceRowCount;
    const AnalyticEligibilityResult elig = ClassifyAnalyticEligibility(eligDesc);
    if (outEligibility != nullptr) {
        *outEligibility = elig;
    }
    if (!elig.eligible) {
        const ErrorCode code = (elig.recommendedFallback == AnalyticFallbackTarget::Invalid)
                                   ? ErrorCode::InvalidArgument
                                   : ErrorCode::UnsupportedPlatform;
        return Result<uint32_t>::Failure(
            MakeRuntimeError(code, AnalyticRejectReasonName(elig.firstRejectReason),
                             static_cast<uint32_t>(elig.firstRejectReason)));
    }

    if (m_emitterCount >= m_maxEmitters) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::OutOfCapacity, "multi-emitter batch capacity exceeded", m_emitterCount));
    }
    if (config.maxParticles == 0u || m_totalSlotCapacity > (UINT64_MAX / kAnalyticBirthRecordBytes) - config.maxParticles) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "emitter maxParticles invalid or overflows shared page", 2u));
    }

    const Result<AnalyticCurveSlice> sliceRes = m_sharedCurvePage.AllocateEmitterSlice(kAnalyticCurveSliceRowCount);
    if (sliceRes.IsErr()) {
        return Result<uint32_t>::Failure(sliceRes.GetError());
    }

    AnalyticParticleEmitter em;
    const Result<void> initRes = em.InitializeWithSharedCurvePage(
        m_allocator, config, &m_sharedCurvePage, sliceRes.Value(), m_deviceGeneration);
    if (initRes.IsErr()) {
        return Result<uint32_t>::Failure(initRes.GetError());
    }
    if (m_completedStep > 0u) {
        const Result<uint32_t> syncRes = em.AdvanceToStep(m_completedStep);
        if (syncRes.IsErr()) {
            em.Reset();
            return Result<uint32_t>::Failure(syncRes.GetError());
        }
    }

    const uint32_t idx = m_emitterCount;
    if (!m_emitters.TryPushBack(std::move(em)) || !m_emitterSlotOffsets.TryPushBack(m_totalSlotCapacity)) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "failed to push batched analytic emitter", idx));
    }

    m_totalSlotCapacity += config.maxParticles;
    ++m_emitterCount;
    return Result<uint32_t>::Success(idx);
}

Result<uint32_t> AnalyticMultiEmitterBatch::RegisterSharedBirthPage(rhi::BufferHandle buffer, uint64_t bufferByteSize,
                                                                    uint64_t baseByteOffset,
                                                                    bool isCompactScratch) noexcept {
    if (!m_initialized || m_emitterCount == 0u) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "batch must be initialized with at least one emitter", 1u));
    }
    if (!buffer.IsValid()) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidHandle, "invalid shared birth page buffer handle", 2u));
    }
    if (baseByteOffset > bufferByteSize ||
        m_totalSlotCapacity > (bufferByteSize - baseByteOffset) / kAnalyticBirthRecordBytes) {
        return Result<uint32_t>::Failure(MakeRuntimeError(
            ErrorCode::InvalidArgument, "shared birth page buffer too small for all batched emitters", 3u));
    }

    uint32_t sharedPageIndex = 0u;
    for (uint32_t i = 0u; i < m_emitterCount; ++i) {
        const uint64_t partOffset = baseByteOffset + m_emitterSlotOffsets[i] * kAnalyticBirthRecordBytes;
        const uint64_t partEnd =
            partOffset + static_cast<uint64_t>(m_emitters[i].Config().maxParticles) * kAnalyticBirthRecordBytes;
        const Result<uint32_t> regRes =
            m_emitters[i].BirthPool().RegisterPhysicalPage(buffer, partEnd, partOffset, isCompactScratch);
        if (regRes.IsErr()) {
            return regRes;
        }
        if (i == 0u) {
            sharedPageIndex = regRes.Value();
        }
    }
    return Result<uint32_t>::Success(sharedPageIndex);
}

Result<AnalyticBatchAdvanceSummary> AnalyticMultiEmitterBatch::AdvanceAllToStep(uint64_t targetStep) noexcept {
    if (!m_initialized) {
        return Result<AnalyticBatchAdvanceSummary>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "AnalyticMultiEmitterBatch uninitialized", 1u));
    }
    if (targetStep < m_completedStep) {
        return Result<AnalyticBatchAdvanceSummary>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "batch targetStep cannot move backward", 2u));
    }

    AnalyticBatchAdvanceSummary summary{};
    summary.completedStep = targetStep;
    m_completedStep = targetStep;

    for (uint32_t i = 0u; i < m_emitterCount; ++i) {
        const Result<uint32_t> advRes = m_emitters[i].AdvanceToStep(targetStep);
        if (advRes.IsErr()) {
            return Result<AnalyticBatchAdvanceSummary>::Failure(advRes.GetError());
        }
        summary.totalExpired += advRes.Value();
        summary.totalAlive += m_emitters[i].BirthPool().AliveCount();
        summary.totalFreeSlots += m_emitters[i].BirthPool().FreeSlotCount();
        if (m_emitters[i].IsDrained()) {
            ++summary.drainedEmitterCount;
        }
    }
    summary.allDrained = (m_emitterCount > 0u && summary.drainedEmitterCount == m_emitterCount);
    return Result<AnalyticBatchAdvanceSummary>::Success(summary);
}

Result<void> AnalyticMultiEmitterBatch::ExtractViewportBatch(uint16_t viewportId, const Rect2* cullViewportRect,
                                                             const Mat3& simToWorldAffine,
                                                             const Mat3& simToViewportAffine, uint32_t basePageIndex,
                                                             uint32_t maxSegmentsBudget, uint64_t completedFenceValue,
                                                             AnalyticMultiEmitterViewportBatch& outBatch) const noexcept {
    outBatch.Clear();
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "AnalyticMultiEmitterBatch uninitialized", 1u));
    }
    outBatch.viewportId = viewportId;
    outBatch.completedStep = m_completedStep;

    AnalyticSegmentPlan segPlan(m_allocator);
    for (uint32_t i = 0u; i < m_emitterCount; ++i) {
        const AnalyticParticleEmitter& em = m_emitters[i];
        AnalyticBatchEmitterDrawItem item{};
        item.emitterIndex = i;
        item.emitterId = em.Config().emitterId;
        item.aliveCount = em.BirthPool().AliveCount();
        item.birthPartitionByteOffset = m_emitterSlotOffsets[i] * kAnalyticBirthRecordBytes;
        item.birthPartitionByteSize =
            static_cast<uint64_t>(em.Config().maxParticles) * kAnalyticBirthRecordBytes;
        item.worldBounds = em.ComputeCurrentBounds(simToWorldAffine);

        if (item.aliveCount == 0u) {
            item.culled = true;
            ++outBatch.culledEmitterCount;
            if (!EnsureCapacityForPush(outBatch.emitters) || !outBatch.emitters.TryPushBack(item)) {
                return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "batch emitter push failed", i));
            }
            continue;
        }

        if (cullViewportRect != nullptr && !BoundsOverlapViewport(item.worldBounds, *cullViewportRect)) {
            item.culled = true;
            ++outBatch.culledEmitterCount;
            if (!EnsureCapacityForPush(outBatch.emitters) || !outBatch.emitters.TryPushBack(item)) {
                return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "batch emitter push failed", i));
            }
            continue;
        }

        const uint32_t effBudget =
            (em.Config().maxSegmentsBudget > 0u) ? em.Config().maxSegmentsBudget : maxSegmentsBudget;
        const Result<void> buildRes =
            em.BirthPool().BuildDrawSegments(basePageIndex, em.BirthPool().LiveSlotsInBirthOrder(),
                                             Span<const uint32_t>{}, effBudget, completedFenceValue, segPlan);
        if (buildRes.IsErr()) {
            return buildRes;
        }

        item.culled = false;
        item.firstSegmentIndex = static_cast<uint32_t>(outBatch.segments.Size());
        item.segmentCount = static_cast<uint32_t>(segPlan.segments.Size());
        item.compactUploadBytes = segPlan.compactUploadBytes;
        item.usedCompaction = segPlan.usedCompaction;
        item.uniforms = em.BuildFrameUniforms(simToViewportAffine);

        for (size_t s = 0u; s < segPlan.segments.Size(); ++s) {
            if (!EnsureCapacityForPush(outBatch.segments) || !outBatch.segments.TryPushBack(segPlan.segments[s])) {
                return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "batch segment push failed", i));
            }
        }

        ++outBatch.visibleEmitterCount;
        outBatch.totalInstances += segPlan.totalInstances;
        outBatch.totalSegments += item.segmentCount;
        outBatch.totalCompactUploadBytes += segPlan.compactUploadBytes;

        if (!EnsureCapacityForPush(outBatch.emitters) || !outBatch.emitters.TryPushBack(item)) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "batch emitter push failed", i));
        }
    }

    return Result<void>::Success();
}

Result<AnalyticBatchUploadSummary> AnalyticMultiEmitterBatch::UploadVisibleDirtySlots(
    rhi::IDevice& device, uint32_t pageIndex, const AnalyticMultiEmitterViewportBatch& batch,
    uint64_t completedFenceValue, uint64_t readFenceValue) noexcept {
    if (!m_initialized) {
        return Result<AnalyticBatchUploadSummary>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "AnalyticMultiEmitterBatch uninitialized", 1u));
    }

    AnalyticBatchUploadSummary summary{};
    AnalyticUploadPlan upPlan(m_allocator);

    for (size_t i = 0u; i < batch.emitters.Size(); ++i) {
        const AnalyticBatchEmitterDrawItem& item = batch.emitters[i];
        if (item.culled || item.aliveCount == 0u || item.emitterIndex >= m_emitterCount) {
            continue;
        }
        AnalyticBirthPagePool& pool = m_emitters[item.emitterIndex].BirthPool();
        const Result<void> planRes =
            pool.PlanIncrementalUpload(pageIndex, pool.LiveSlotsInBirthOrder(), upPlan);
        if (planRes.IsErr()) {
            return Result<AnalyticBatchUploadSummary>::Failure(planRes.GetError());
        }
        if (upPlan.totalUploadBytes == 0u) {
            if (readFenceValue > 0u) {
                (void)pool.MarkPageReadByFence(pageIndex, readFenceValue);
            }
            continue;
        }
        const Result<void> execRes = pool.ExecuteUploadToDevice(device, upPlan, completedFenceValue);
        if (execRes.IsErr()) {
            return Result<AnalyticBatchUploadSummary>::Failure(execRes.GetError());
        }
        const Result<void> commitRes = pool.CommitUploadedVersions(upPlan, readFenceValue);
        if (commitRes.IsErr()) {
            return Result<AnalyticBatchUploadSummary>::Failure(commitRes.GetError());
        }
        ++summary.emittersUploaded;
        summary.rangesUploaded += static_cast<uint32_t>(upPlan.ranges.Size());
        summary.totalUploadBytes += upPlan.totalUploadBytes;
    }

    return Result<AnalyticBatchUploadSummary>::Success(summary);
}

void AnalyticMultiEmitterBatch::InvalidateDeviceGeneration(uint64_t nextDeviceGeneration) noexcept {
    if (nextDeviceGeneration > m_deviceGeneration) {
        m_deviceGeneration = nextDeviceGeneration;
    } else {
        ++m_deviceGeneration;
    }
    for (uint32_t i = 0u; i < m_emitterCount; ++i) {
        m_emitters[i].BirthPool().InvalidateDeviceGeneration(m_deviceGeneration);
    }
}

Result<void> AnalyticMultiEmitterBatch::RebindSharedBirthPage(uint32_t pageIndex, rhi::BufferHandle newBuffer,
                                                              uint64_t bufferByteSize,
                                                              uint64_t baseByteOffset) noexcept {
    if (!m_initialized || m_emitterCount == 0u) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "AnalyticMultiEmitterBatch uninitialized", 1u));
    }
    if (!newBuffer.IsValid()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidHandle, "invalid rebound shared birth page handle", 2u));
    }
    if (baseByteOffset > bufferByteSize ||
        m_totalSlotCapacity > (bufferByteSize - baseByteOffset) / kAnalyticBirthRecordBytes) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "rebound shared birth buffer too small", 3u));
    }
    for (uint32_t i = 0u; i < m_emitterCount; ++i) {
        const uint64_t partOffset = baseByteOffset + m_emitterSlotOffsets[i] * kAnalyticBirthRecordBytes;
        const uint64_t partEnd =
            partOffset + static_cast<uint64_t>(m_emitters[i].Config().maxParticles) * kAnalyticBirthRecordBytes;
        const Result<void> res =
            m_emitters[i].BirthPool().RebindPhysicalPageBuffer(pageIndex, newBuffer, partEnd, partOffset);
        if (res.IsErr()) {
            return res;
        }
    }
    return Result<void>::Success();
}

} // namespace nova::vfx::analytic
