#pragma once

#include <stddef.h>
#include <stdint.h>

#include "compute_trail.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "trail_ribbon.hpp"

namespace nova::vfx::compute {

// Header-only P19 -> P15 geometry bridge (zero Renderer2D link dependency in nova_vfx_compute core).
// Converts resident ComputeTrailHistoryPage records into P15 PolylinePoint or ParticleRibbonSample spans
// so callers and tests can cross-check P19 GPU strip output against P15's CPU reference StripMeshGenerator2D.

[[nodiscard]] inline Result<void> ConvertComputeTrailToP15Polyline(
    const ComputeTrailHistoryPage& trail, Array<nova::render::geometry::PolylinePoint>& outPoints) noexcept {
    outPoints.Clear();
    const Span<const ComputeTrailPointRecord> recs = trail.Records();
    if (recs.IsEmpty()) {
        return Result<void>::Success();
    }
    if (recs.Size() > outPoints.Capacity() && !outPoints.Reserve(recs.Size())) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.Compute.P15Bridge"), StringView("polyline reserve failed"), 1u});
    }
    for (size_t i = 0u; i < recs.Size(); ++i) {
        const ComputeTrailPointRecord& r = recs[i];
        nova::render::geometry::PolylinePoint pt{};
        pt.position = r.position;
        pt.widthScale = trail.Config().defaultWidth > 1e-6f ? (r.width / trail.Config().defaultWidth) : 1.0f;
        pt.colorRGBA = r.colorRGBA;
        pt.hasExplicitColor = true;
        pt.isKeypoint = false;
        pt.breakBefore = r.breakSegment;
        (void)outPoints.TryPushBack(pt);
    }
    return Result<void>::Success();
}

[[nodiscard]] inline Result<void> ConvertComputeRibbonToP15Samples(
    const ComputeTrailHistoryPage& ribbon, uint64_t currentStep, float stepDtSeconds,
    Array<nova::render::geometry::ParticleRibbonSample>& outSamples) noexcept {
    outSamples.Clear();
    const Span<const ComputeTrailPointRecord> recs = ribbon.Records();
    if (recs.IsEmpty()) {
        return Result<void>::Success();
    }
    if (recs.Size() > outSamples.Capacity() && !outSamples.Reserve(recs.Size())) {
        return Result<void>::Failure(
            Error{ErrorCode::OutOfMemory, StringView("VFX.Compute.P15Bridge"), StringView("ribbon reserve failed"), 2u});
    }
    for (size_t i = 0u; i < recs.Size(); ++i) {
        const ComputeTrailPointRecord& r = recs[i];
        nova::render::geometry::ParticleRibbonSample s{};
        s.emitterInstanceGen = r.ownerInstanceGen;
        s.ribbonId = r.bandId;
        s.parentBirthSeq = (ribbon.Config().mode == ComputeTrailMode::TrailPerParticle) ? r.ownerBirthSeq : 0u;
        s.birthSeq = (ribbon.Config().mode == ComputeTrailMode::TrailPerParticle) ? r.sampleOrdinal : r.ownerBirthSeq;
        s.stableLocalKey = r.ownerBirthSeq;
        s.position = r.position;
        s.width = r.width;
        s.colorRGBA = r.colorRGBA;
        const uint64_t ageSteps = currentStep >= r.sampleStep ? (currentStep - r.sampleStep) : 0u;
        const uint64_t lifeSteps = r.expireStep > r.sampleStep ? (r.expireStep - r.sampleStep) : 1u;
        s.age = static_cast<float>(ageSteps) * stepDtSeconds;
        s.lifetime = static_cast<float>(lifeSteps) * stepDtSeconds;
        s.alive = r.alive;
        (void)outSamples.TryPushBack(s);
    }
    return Result<void>::Success();
}

} // namespace nova::vfx::compute
