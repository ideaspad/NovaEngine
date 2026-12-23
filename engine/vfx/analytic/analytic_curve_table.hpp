#pragma once

#include <stddef.h>
#include <stdint.h>

#include "analytic_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::vfx::analytic {

// Source key point for analytic curve baking.
// Duplicate u values are allowed only for step discontinuities (isStep == true).
struct AnalyticCurveKey {
    float u = 0.0f;
    float value = 0.0f;
    bool isStep = false;
};

// One baked segment stored as 4 consecutive R32Float texels at columns 4*i + [0, 1, 2, 3].
// For q = u - u0: value(u) = v0 + m * q, integral(u) = j0 + q * (v0 + 0.5 * m * q).
struct AnalyticCurveRecord {
    float u0 = 0.0f;
    float v0 = 0.0f;
    float m = 0.0f;
    float j0 = 0.0f;
};
static_assert(sizeof(AnalyticCurveRecord) == 16u);

struct AnalyticCurveSample {
    float value = 0.0f;
    float integral = 0.0f;
    uint32_t recordIndex = 0u;
};

struct AnalyticCurveBakeOptions {
    // Maximum allowed deviation between f64 reference and quantized f32 table at keys/midpoints.
    float maxValueError = 1e-4f;
    float maxIntegralError = 1e-4f;
    bool verifyErrorBounds = true;
};

struct AnalyticCurveRowBakeResult {
    FixedArray<AnalyticCurveRecord, kAnalyticMaxCurveRecordsPerRow> records{};
    uint32_t recordCount = 0u;
    float maxObservedValueError = 0.0f;
    float maxObservedIntegralError = 0.0f;
};

// High-precision f64 reference evaluator over source keys (used for offline verification and P17 tests).
[[nodiscard]] Result<AnalyticCurveSample> EvaluateSourceCurveReference(Span<const AnalyticCurveKey> keys,
                                                                       double u) noexcept;

// Bakes a piecewise-linear / step curve into up to 64 AnalyticCurveRecords (particle-analytic.md §3.1).
// Extends/clamps endpoints to [0, 1], preserves step jumps, computes exact f64 integrals before f32
// quantization, and rejects non-finite values, out-of-order keys, key collapse, or >64 records.
[[nodiscard]] Result<AnalyticCurveRowBakeResult> BakeAnalyticCurveRow(
    Span<const AnalyticCurveKey> keys, const AnalyticCurveBakeOptions& options = {}) noexcept;

// Builds a constant curve row with 2 records: (0, c, 0, 0) and (1, c, 0, c).
[[nodiscard]] AnalyticCurveRowBakeResult MakeConstantAnalyticCurveRow(float constantValue) noexcept;

// R32Float 256 x H (power-of-2, default 8) read-only curve page for analytic vertex shaders.
// Rows 0..4 default to VelX, VelY, Alpha, SizeMin, SizeMax; unused rows and trailing columns are zero.
class AnalyticCurvePage {
public:
    AnalyticCurvePage() noexcept = default;
    ~AnalyticCurvePage() = default;
    AnalyticCurvePage(const AnalyticCurvePage&) = delete;
    AnalyticCurvePage& operator=(const AnalyticCurvePage&) = delete;
    AnalyticCurvePage(AnalyticCurvePage&&) noexcept = default;
    AnalyticCurvePage& operator=(AnalyticCurvePage&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator,
                                          uint32_t rowCount = kAnalyticCurveDefaultHeight) noexcept;
    void Reset() noexcept;

    [[nodiscard]] Result<void> SetRowRecords(uint32_t row, Span<const AnalyticCurveRecord> records) noexcept;
    [[nodiscard]] Result<void> BakeAndSetRow(uint32_t row, Span<const AnalyticCurveKey> keys,
                                             const AnalyticCurveBakeOptions& options = {}) noexcept;
    [[nodiscard]] Result<void> SetConstantRow(uint32_t row, float constantValue) noexcept;

    // Allocates a disjoint per-emitter row slice [baseRow, baseRow + requestedRows) in this curve page
    // and initializes canonical slice rows to neutral defaults (vel=0, alpha=1, size=1, colorRGB=1, angVel=0).
    [[nodiscard]] Result<AnalyticCurveSlice> AllocateEmitterSlice(
        uint32_t requestedRows = kAnalyticCurveSliceRowCount) noexcept;

    // Atomically bakes color/alpha gradient, size-over-life, angular velocity, or velocity curves into an
    // allocated emitter slice (preflights all rows before mutating page storage).
    [[nodiscard]] Result<void> BakeColorGradientSlice(AnalyticCurveSlice& slice,
                                                      Span<const AnalyticColorGradientKey> keys,
                                                      const AnalyticCurveBakeOptions& options = {}) noexcept;
    [[nodiscard]] Result<void> BakeColorOverLifeSlice(AnalyticCurveSlice& slice,
                                                      const ColorOverLifeConfig& colorCurve,
                                                      const AlphaOverLifeConfig& alphaCurve,
                                                      const AnalyticCurveBakeOptions& options = {}) noexcept;
    [[nodiscard]] Result<void> BakeSizeOverLifeSlice(AnalyticCurveSlice& slice, Span<const AnalyticCurveKey> minKeys,
                                                     Span<const AnalyticCurveKey> maxKeys,
                                                     const AnalyticCurveBakeOptions& options = {}) noexcept;
    [[nodiscard]] Result<void> BakeAngularVelocitySlice(AnalyticCurveSlice& slice, Span<const AnalyticCurveKey> keys,
                                                        const AnalyticCurveBakeOptions& options = {}) noexcept;
    [[nodiscard]] Result<void> BakeVelocityOverLifeSlice(AnalyticCurveSlice& slice,
                                                         Span<const AnalyticCurveKey> velXKeys,
                                                         Span<const AnalyticCurveKey> velYKeys,
                                                         const AnalyticCurveBakeOptions& options = {}) noexcept;

    // Packs an emitter's curve slice row indices and record counts into the 128-byte AnalyticFrameUniforms.
    void ApplyCurveSliceToUniforms(const AnalyticCurveSlice& slice, AnalyticFrameUniforms& uniforms) const noexcept;

    // Finalizes content digest (FNV-1a 64-bit over canonical IEEE-754 float bits) for cache reuse.
    void FinalizeDigest() noexcept;

    // Exact binary-search lookup mirroring the analytic vertex shader (max 6 iterations).
    [[nodiscard]] AnalyticCurveSample SampleRow(uint32_t row, uint32_t recordCount, float u) const noexcept;
    [[nodiscard]] AnalyticCurveSample SampleRow(uint32_t row, float u) const noexcept;

    // RHI descriptors for uploading this page as R32Float, Nearest, ClampToEdge, 1 mip.
    [[nodiscard]] rhi::TextureDesc MakeTextureDesc(StringView label = StringView("VfxAnalyticCurvePage")) const noexcept;
    [[nodiscard]] rhi::SamplerDesc MakeSamplerDesc(StringView label = StringView("VfxAnalyticCurveSampler")) const noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] uint32_t Width() const noexcept { return kAnalyticCurveTableWidth; }
    [[nodiscard]] uint32_t Height() const noexcept { return m_height; }
    [[nodiscard]] uint32_t AllocatedRows() const noexcept { return m_allocatedRows; }
    [[nodiscard]] uint32_t RemainingRows() const noexcept {
        return m_height >= m_allocatedRows ? (m_height - m_allocatedRows) : 0u;
    }
    [[nodiscard]] uint32_t RecordCount(uint32_t row) const noexcept {
        return row < m_rowRecordCounts.Size() ? m_rowRecordCounts[row] : 0u;
    }
    [[nodiscard]] Span<const float> Texels() const noexcept { return m_texels.AsSpan(); }
    [[nodiscard]] Span<const uint8_t> RawBytes() const noexcept {
        return Span<const uint8_t>(reinterpret_cast<const uint8_t*>(m_texels.Data()),
                                   m_texels.Size() * sizeof(float));
    }
    [[nodiscard]] uint64_t ContentDigest() const noexcept { return m_contentDigest; }

private:
    AllocatorContext m_allocator{};
    Array<float> m_texels;
    Array<uint32_t> m_rowRecordCounts;
    uint32_t m_height = 0u;
    uint32_t m_allocatedRows = 0u;
    uint64_t m_contentDigest = 0u;
    bool m_initialized = false;
};

} // namespace nova::vfx::analytic
