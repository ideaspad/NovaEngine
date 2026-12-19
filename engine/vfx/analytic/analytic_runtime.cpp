#include "analytic_runtime.hpp"

#include <math.h>

namespace nova::vfx::analytic {
namespace {

[[nodiscard]] Error MakeRuntimeError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Vfx.AnalyticRuntime"), StringView(msg), pos};
}

} // namespace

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

Result<void> AnalyticParticleEmitter::Initialize(AllocatorContext allocator, const AnalyticEmitterConfig& config,
                                                 uint64_t initialDeviceGeneration) noexcept {
    if (!allocator.IsValid() || config.maxParticles == 0u || config.stepHz == 0u || initialDeviceGeneration == 0u) {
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

    const Result<void> curveRes = m_curvePage.Initialize(allocator, kAnalyticCurveDefaultHeight);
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
    m_completedStep = 0u;
    m_emissionComplete = false;
    m_drainLatched = false;
    m_drainStep = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void AnalyticParticleEmitter::Reset() noexcept {
    m_curvePage.Reset();
    m_birthPool.Reset();
    m_completedStep = 0u;
    m_emissionComplete = false;
    m_drainLatched = false;
    m_drainStep = 0u;
    m_initialized = false;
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

    u.velXCurveRow = kCurveRowVelX;
    u.velYCurveRow = kCurveRowVelY;
    u.alphaCurveRow = kCurveRowAlpha;
    u.stepSec = 1.0f / static_cast<float>(m_config.stepHz);
    u.accelX = m_config.acceleration.x;
    u.accelY = m_config.acceleration.y;
    u.orbitAngularVel = m_config.orbitAngularVel;
    SetAffineFromMat3(u, simToViewportAffine);

    u.velXRecordCount = m_curvePage.RecordCount(kCurveRowVelX);
    u.velYRecordCount = m_curvePage.RecordCount(kCurveRowVelY);
    u.alphaRecordCount = m_curvePage.RecordCount(kCurveRowAlpha);
    u.curveTableHeight = m_curvePage.Height();

    u.sizeMinCurveRow = kCurveRowSizeMin;
    u.sizeMaxCurveRow = kCurveRowSizeMax;
    u.sizeMinRecordCount = m_curvePage.RecordCount(kCurveRowSizeMin);
    u.sizeMaxRecordCount = m_curvePage.RecordCount(kCurveRowSizeMax);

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
    const Span<const AnalyticLogicalSlot> slots = m_birthPool.LogicalSlots();
    for (size_t i = 0u; i < live.Size(); ++i) {
        const AnalyticLogicalSlot& slot = slots[live[i]];
        (void)outEvaluated.TryPushBack(
            EvaluateAnalyticParticle(slot.record, uniforms, m_curvePage, m_config.blendMode));
    }
    return Result<void>::Success();
}

EmitterBounds2D AnalyticParticleEmitter::ComputeCurrentBounds(const Mat3& simToWorldAffine) const noexcept {
    EmitterBounds2D bounds{};
    if (!m_initialized || m_birthPool.AliveCount() == 0u) {
        return bounds;
    }
    const AnalyticFrameUniforms uniforms = BuildFrameUniforms(simToWorldAffine);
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
            EvaluateAnalyticParticle(slots[live[i]].record, uniforms, m_curvePage, m_config.blendMode);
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

} // namespace nova::vfx::analytic
