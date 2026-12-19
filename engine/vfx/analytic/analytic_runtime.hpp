#pragma once

#include <stddef.h>
#include <stdint.h>

#include "analytic_birth_page.hpp"
#include "analytic_curve_table.hpp"
#include "analytic_eval.hpp"
#include "analytic_types.hpp"
#include "commands/command_encoder.hpp"
#include "device/device.hpp"
#include "device/handles.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "vfx_system.hpp"

namespace nova::vfx::analytic {

struct AnalyticRecordDrawParams {
    rhi::RenderPipelineHandle pipeline{};
    Span<const rhi::BindGroupHandle> bindGroups{};
    AnalyticGeometrySlice geometry{};
    Span<const AnalyticDrawSegment> segments{};
    uint64_t birthPageBufferByteSize = 0u;
    bool hasScissor = false;
    rhi::Rect2D scissor{};
};

struct AnalyticRecordStats {
    uint32_t segmentsRecorded = 0u;
    uint32_t instancesRecorded = 0u;
    uint32_t drawIndexedCalls = 0u;
};

// Validates geometry slice index bounds and non-zero counts prior to RHI recording.
[[nodiscard]] Result<void> ValidateAnalyticGeometrySlice(const AnalyticGeometrySlice& geometry) noexcept;

// Records dual-stream indexed-instanced analytic draws into an active RHI render pass:
//   slot 0 -> 20 B geometry vertex buffer @ geometry.vertexByteOffset
//   slot 1 -> 64 B birth page buffer @ segment.byteOffset
//   DrawIndexed(geometry.indexCount, segment.instanceCount, 0, 0, 0)
// Skips zero-instance segments cleanly and enforces overflow-safe byte range checks before encoding.
[[nodiscard]] Result<AnalyticRecordStats> RecordAnalyticDraws(rhi::CommandEncoder& encoder,
                                                              const AnalyticRecordDrawParams& params) noexcept;

// Per-viewport extraction summary produced by AnalyticParticleEmitter.
struct AnalyticViewportFrameResult {
    uint16_t viewportId = 1u;
    uint64_t completedStep = 0u;
    bool culled = false;
    uint32_t visibleInstances = 0u;
    uint32_t drawSegments = 0u;
    uint64_t birthUploadBytes = 0u;
    uint64_t compactUploadBytes = 0u;
    bool usedCompaction = false;
    AnalyticFrameUniforms uniforms{};
};

// Analytic emitter configuration (matches Node 10 Halo & §6.1 wraparound vectors cleanly).
struct AnalyticEmitterConfig {
    uint64_t emitterId = 1u;
    uint64_t instanceSeed = 1u;
    uint32_t maxParticles = 64u;
    uint32_t stepHz = 60u;
    bool localSpace = false;
    Vec2 acceleration{0.0f, 0.0f};
    float orbitAngularVel = 0.0f;
    float tintRGBA[4] = {1.0f, 1.0f, 1.0f, 1.0f};
    uint8_t blendMode = static_cast<uint8_t>(BlendMode::Alpha);
    AnalyticGeometryKind geometryKind = AnalyticGeometryKind::Quad;
    uint32_t maxSegmentsBudget = 0u; // 0 = unlimited direct segments
};

// High-level analytic GPU particle emitter holding curve page, birth page pool,
// monotonic completed step cursor, drain latch, and multi-viewport extraction.
class AnalyticParticleEmitter {
public:
    AnalyticParticleEmitter() noexcept = default;
    ~AnalyticParticleEmitter() = default;
    AnalyticParticleEmitter(const AnalyticParticleEmitter&) = delete;
    AnalyticParticleEmitter& operator=(const AnalyticParticleEmitter&) = delete;
    AnalyticParticleEmitter(AnalyticParticleEmitter&&) noexcept = default;
    AnalyticParticleEmitter& operator=(AnalyticParticleEmitter&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, const AnalyticEmitterConfig& config,
                                          uint64_t initialDeviceGeneration = 1u) noexcept;
    void Reset() noexcept;

    // Step progression: advances completed step monotonically, expires dead particles,
    // and updates drain latch once emission is stopped and live count reaches 0.
    // Redraw at the same step (targetStep == completedStep) performs ZERO duplicate aging/spawning.
    [[nodiscard]] Result<uint32_t> AdvanceToStep(uint64_t targetStep) noexcept;
    void SetEmissionComplete(bool complete) noexcept;

    // Builds the 128-byte VS constant block for a given viewport affine transform at the current step.
    [[nodiscard]] AnalyticFrameUniforms BuildFrameUniforms(const Mat3& simToViewportAffine) const noexcept;

    // Evaluates all currently alive particles on CPU using the exact analytic VS equations
    // (for CPU-vs-Analytic verification and conservative bounds calculation).
    [[nodiscard]] Result<void> EvaluateLiveParticles(const Mat3& simToViewportAffine,
                                                     Array<AnalyticEvaluatedParticle>& outEvaluated) const noexcept;

    // Computes conservative 2D bounds covering all alive particles at the current step.
    [[nodiscard]] EmitterBounds2D ComputeCurrentBounds(const Mat3& simToWorldAffine) const noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] const AnalyticEmitterConfig& Config() const noexcept { return m_config; }
    [[nodiscard]] AnalyticCurvePage& CurvePage() noexcept { return m_curvePage; }
    [[nodiscard]] const AnalyticCurvePage& CurvePage() const noexcept { return m_curvePage; }
    [[nodiscard]] AnalyticBirthPagePool& BirthPool() noexcept { return m_birthPool; }
    [[nodiscard]] const AnalyticBirthPagePool& BirthPool() const noexcept { return m_birthPool; }
    [[nodiscard]] uint64_t CompletedStep() const noexcept { return m_completedStep; }
    [[nodiscard]] bool IsDrained() const noexcept { return m_drainLatched; }
    [[nodiscard]] uint64_t DrainStep() const noexcept { return m_drainStep; }

private:
    AllocatorContext m_allocator{};
    AnalyticEmitterConfig m_config{};
    AnalyticCurvePage m_curvePage;
    AnalyticBirthPagePool m_birthPool;
    uint64_t m_completedStep = 0u;
    bool m_emissionComplete = false;
    bool m_drainLatched = false;
    uint64_t m_drainStep = 0u;
    bool m_initialized = false;
};

} // namespace nova::vfx::analytic
