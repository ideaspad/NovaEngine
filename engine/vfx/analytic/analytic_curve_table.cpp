#include "analytic_curve_table.hpp"

#include <math.h>
#include <string.h>

#include "hash/hash.hpp"
#include "particle_buffer.hpp"

namespace nova::vfx::analytic {
namespace {

[[nodiscard]] Error MakeCurveError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("Vfx.AnalyticCurve"), StringView(msg), pos};
}

[[nodiscard]] bool IsFiniteF32(float v) noexcept { return isfinite(v) != 0; }
[[nodiscard]] bool IsFiniteF64(double v) noexcept { return isfinite(v) != 0; }

[[nodiscard]] uint32_t NextPow2AtLeast(uint32_t v, uint32_t minPow2) noexcept {
    uint32_t p = minPow2;
    while (p < v && p < 4096u) {
        p <<= 1u;
    }
    return p;
}

[[nodiscard]] AnalyticCurveSample EvaluateBakedRecords(const AnalyticCurveRecord* records, uint32_t recordCount,
                                                       float u) noexcept {
    AnalyticCurveSample out{};
    if (records == nullptr || recordCount == 0u) {
        return out;
    }
    float clampedU = u;
    if (!(clampedU > 0.0f)) {
        clampedU = 0.0f;
    } else if (clampedU > 1.0f) {
        clampedU = 1.0f;
    }

    uint32_t lo = 0u;
    uint32_t hi = recordCount;
    for (uint32_t iter = 0u; iter < 6u; ++iter) {
        if (hi - lo <= 1u) {
            break;
        }
        const uint32_t mid = (lo + hi) >> 1u;
        if (records[mid].u0 <= clampedU) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    const AnalyticCurveRecord& rec = records[lo];
    const float q = clampedU - rec.u0;
    out.recordIndex = lo;
    out.value = rec.v0 + rec.m * q;
    out.integral = rec.j0 + q * (rec.v0 + 0.5f * rec.m * q);
    return out;
}

} // namespace

Result<AnalyticCurveSample> EvaluateSourceCurveReference(Span<const AnalyticCurveKey> keys, double u) noexcept {
    if (keys.IsEmpty()) {
        return Result<AnalyticCurveSample>::Failure(MakeCurveError(ErrorCode::InvalidArgument, "empty source curve", 1u));
    }
    if (!IsFiniteF64(u)) {
        return Result<AnalyticCurveSample>::Failure(MakeCurveError(ErrorCode::InvalidArgument, "non-finite u", 2u));
    }
    for (size_t i = 0u; i < keys.Size(); ++i) {
        if (!IsFiniteF32(keys[i].u) || !IsFiniteF32(keys[i].value)) {
            return Result<AnalyticCurveSample>::Failure(
                MakeCurveError(ErrorCode::InvalidArgument, "non-finite curve key", static_cast<uint32_t>(i)));
        }
        if (i > 0u && keys[i].u < keys[i - 1u].u) {
            return Result<AnalyticCurveSample>::Failure(
                MakeCurveError(ErrorCode::InvalidArgument, "curve keys out of order", static_cast<uint32_t>(i)));
        }
        if (i > 0u && keys[i].u == keys[i - 1u].u && !keys[i].isStep) {
            return Result<AnalyticCurveSample>::Failure(MakeCurveError(
                ErrorCode::InvalidArgument, "duplicate key time requires explicit step flag", static_cast<uint32_t>(i)));
        }
    }

    const double clampedU = u < 0.0 ? 0.0 : (u > 1.0 ? 1.0 : u);

    // Build normalized [0, 1] segment endpoints in double precision and integrate.
    double curU = 0.0;
    double curV = static_cast<double>(keys[0].value);
    double integral = 0.0;

    // Prefix clamp segment [0, keys[0].u] if keys[0].u > 0.
    const double firstU = static_cast<double>(keys[0].u);
    if (firstU > 0.0) {
        const double segEnd = firstU < 1.0 ? firstU : 1.0;
        if (clampedU < segEnd) {
            AnalyticCurveSample res{};
            res.value = static_cast<float>(curV);
            res.integral = static_cast<float>(curV * clampedU);
            return Result<AnalyticCurveSample>::Success(res);
        }
        integral += curV * segEnd;
        curU = segEnd;
        if (clampedU == segEnd && keys.Size() == 1u) {
            AnalyticCurveSample res{};
            res.value = static_cast<float>(curV);
            res.integral = static_cast<float>(integral);
            return Result<AnalyticCurveSample>::Success(res);
        }
    }

    // Walk segments between keys[i-1] and keys[i].
    for (size_t i = 1u; i < keys.Size(); ++i) {
        const double kPrevU = static_cast<double>(keys[i - 1u].u);
        const double kPrevV = static_cast<double>(keys[i - 1u].value);
        const double kNextU = static_cast<double>(keys[i].u);
        const double kNextV = static_cast<double>(keys[i].value);

        const double segStart = kPrevU < 0.0 ? 0.0 : (kPrevU > 1.0 ? 1.0 : kPrevU);
        const double segEnd = kNextU < 0.0 ? 0.0 : (kNextU > 1.0 ? 1.0 : kNextU);

        if (keys[i].isStep) {
            // Prior segment holds kPrevV up to segEnd; at segEnd value jumps to kNextV.
            const double d = segEnd - curU;
            if (d > 0.0) {
                if (clampedU < segEnd) {
                    const double q = clampedU - curU;
                    AnalyticCurveSample res{};
                    res.value = static_cast<float>(kPrevV);
                    res.integral = static_cast<float>(integral + kPrevV * q);
                    return Result<AnalyticCurveSample>::Success(res);
                }
                integral += kPrevV * d;
                curU = segEnd;
            }
            curV = kNextV;
            if (clampedU == segEnd && i + 1u == keys.Size()) {
                AnalyticCurveSample res{};
                res.value = static_cast<float>(curV);
                res.integral = static_cast<float>(integral);
                return Result<AnalyticCurveSample>::Success(res);
            }
            continue;
        }

        const double d = segEnd - segStart;
        if (d > 0.0) {
            const double fullD = kNextU - kPrevU;
            const double slope = (kNextV - kPrevV) / fullD;
            const double vAtStart = kPrevV + slope * (segStart - kPrevU);
            const double vAtEnd = kPrevV + slope * (segEnd - kPrevU);
            if (clampedU < segEnd || (clampedU == segEnd && segEnd == 1.0 && i + 1u == keys.Size())) {
                const double q = clampedU - segStart;
                const double val = vAtStart + slope * q;
                const double integ = integral + q * (vAtStart + 0.5 * slope * q);
                AnalyticCurveSample res{};
                res.value = static_cast<float>(val);
                res.integral = static_cast<float>(integ);
                return Result<AnalyticCurveSample>::Success(res);
            }
            integral += d * (vAtStart + 0.5 * slope * d);
            curU = segEnd;
            curV = vAtEnd;
        }
    }

    // Suffix clamp segment [curU, 1].
    const double tail = clampedU - curU;
    if (tail > 0.0) {
        integral += curV * tail;
    }
    AnalyticCurveSample res{};
    res.value = static_cast<float>(curV);
    res.integral = static_cast<float>(integral);
    return Result<AnalyticCurveSample>::Success(res);
}

AnalyticCurveRowBakeResult MakeConstantAnalyticCurveRow(float constantValue) noexcept {
    AnalyticCurveRowBakeResult out{};
    out.records[0] = AnalyticCurveRecord{0.0f, constantValue, 0.0f, 0.0f};
    out.records[1] = AnalyticCurveRecord{1.0f, constantValue, 0.0f, constantValue};
    out.recordCount = 2u;
    return out;
}

Result<AnalyticCurveRowBakeResult> BakeAnalyticCurveRow(Span<const AnalyticCurveKey> keys,
                                                        const AnalyticCurveBakeOptions& options) noexcept {
    if (keys.IsEmpty()) {
        return Result<AnalyticCurveRowBakeResult>::Failure(
            MakeCurveError(ErrorCode::InvalidArgument, "curve keys cannot be empty", 1u));
    }
    for (size_t i = 0u; i < keys.Size(); ++i) {
        if (!IsFiniteF32(keys[i].u) || !IsFiniteF32(keys[i].value)) {
            return Result<AnalyticCurveRowBakeResult>::Failure(
                MakeCurveError(ErrorCode::InvalidArgument, "non-finite curve key", static_cast<uint32_t>(i)));
        }
        if (i > 0u && keys[i].u < keys[i - 1u].u) {
            return Result<AnalyticCurveRowBakeResult>::Failure(
                MakeCurveError(ErrorCode::InvalidArgument, "curve keys must be non-decreasing", static_cast<uint32_t>(i)));
        }
        if (i > 0u && keys[i].u == keys[i - 1u].u && !keys[i].isStep) {
            return Result<AnalyticCurveRowBakeResult>::Failure(MakeCurveError(
                ErrorCode::InvalidArgument, "coincident keys require step flag", static_cast<uint32_t>(i)));
        }
    }

    struct SegD {
        double u0 = 0.0;
        double v0 = 0.0;
        double m = 0.0;
        double j0 = 0.0;
    };
    FixedArray<SegD, kAnalyticMaxCurveRecordsPerRow> segs{};
    uint32_t segCount = 0u;

    auto pushSeg = [&](double u0, double v0, double m, double j0) noexcept -> Result<void> {
        if (!IsFiniteF64(u0) || !IsFiniteF64(v0) || !IsFiniteF64(m) || !IsFiniteF64(j0)) {
            return Result<void>::Failure(MakeCurveError(ErrorCode::InvalidArgument, "curve segment overflow/non-finite", segCount));
        }
        if (segCount >= kAnalyticMaxCurveRecordsPerRow) {
            return Result<void>::Failure(
                MakeCurveError(ErrorCode::OutOfCapacity, "curve exceeds 64 record limit", segCount));
        }
        if (segCount > 0u) {
            const float prevU = static_cast<float>(segs[segCount - 1u].u0);
            const float curU = static_cast<float>(u0);
            if (curU <= prevU) {
                return Result<void>::Failure(MakeCurveError(
                    ErrorCode::InvalidArgument, "curve keys collapse after f32 quantization", segCount));
            }
        }
        segs[segCount++] = SegD{u0, v0, m, j0};
        return Result<void>::Success();
    };

    double curU = 0.0;
    double curJ = 0.0;
    double curV = static_cast<double>(keys[0].value);

    // 1. Optional prefix clamp [0, keys[0].u] if first key > 0.
    const double firstU = static_cast<double>(keys[0].u);
    if (firstU > 0.0) {
        const double segEnd = firstU < 1.0 ? firstU : 1.0;
        const Result<void> r = pushSeg(0.0, curV, 0.0, 0.0);
        if (r.IsErr()) {
            return Result<AnalyticCurveRowBakeResult>::Failure(r.GetError());
        }
        curJ += segEnd * curV;
        curU = segEnd;
    }

    // 2. Interior segments between keys[i-1] and keys[i].
    for (size_t i = 1u; i < keys.Size(); ++i) {
        const double kPrevU = static_cast<double>(keys[i - 1u].u);
        const double kPrevV = static_cast<double>(keys[i - 1u].value);
        const double kNextU = static_cast<double>(keys[i].u);
        const double kNextV = static_cast<double>(keys[i].value);

        const double segStart = kPrevU < 0.0 ? 0.0 : (kPrevU > 1.0 ? 1.0 : kPrevU);
        const double segEnd = kNextU < 0.0 ? 0.0 : (kNextU > 1.0 ? 1.0 : kNextU);

        if (keys[i].isStep) {
            // If step occurs after curU, emit flat segment holding kPrevV on [curU, segEnd).
            if (segEnd > curU) {
                const Result<void> r = pushSeg(curU, kPrevV, 0.0, curJ);
                if (r.IsErr()) {
                    return Result<AnalyticCurveRowBakeResult>::Failure(r.GetError());
                }
                const double d = segEnd - curU;
                curJ += d * kPrevV;
                curU = segEnd;
            }
            // Update right-value at segEnd (if another segment starts at segEnd it will emit with kNextV).
            curV = kNextV;
            // If this is the final key and segEnd < 1.0, suffix clamp below emits (segEnd, kNextV, 0, curJ).
            continue;
        }

        const double d = segEnd - segStart;
        if (d <= 0.0) {
            curV = kNextV;
            continue;
        }
        const double fullD = kNextU - kPrevU;
        const double slope = (kNextV - kPrevV) / fullD;
        const double vAtStart = kPrevV + slope * (segStart - kPrevU);
        const double vAtEnd = kPrevV + slope * (segEnd - kPrevU);

        const Result<void> r = pushSeg(segStart, vAtStart, slope, curJ);
        if (r.IsErr()) {
            return Result<AnalyticCurveRowBakeResult>::Failure(r.GetError());
        }
        curJ += d * (vAtStart + 0.5 * slope * d);
        curU = segEnd;
        curV = vAtEnd;
    }

    // 3. Suffix clamp [curU, 1.0) if curU < 1.0 (also covers single-key constant curves).
    if (curU < 1.0) {
        const Result<void> r = pushSeg(curU, curV, 0.0, curJ);
        if (r.IsErr()) {
            return Result<AnalyticCurveRowBakeResult>::Failure(r.GetError());
        }
        const double d = 1.0 - curU;
        curJ += d * curV;
        curU = 1.0;
    }

    // 4. Terminal record at u = 1.0 with m = 0, final value, and total integral.
    {
        const Result<void> r = pushSeg(1.0, curV, 0.0, curJ);
        if (r.IsErr()) {
            return Result<AnalyticCurveRowBakeResult>::Failure(r.GetError());
        }
    }

    AnalyticCurveRowBakeResult out{};
    out.recordCount = segCount;
    for (uint32_t i = 0u; i < segCount; ++i) {
        const float u0 = static_cast<float>(segs[i].u0);
        const float v0 = static_cast<float>(segs[i].v0);
        const float m = static_cast<float>(segs[i].m);
        const float j0 = static_cast<float>(segs[i].j0);
        if (!IsFiniteF32(u0) || !IsFiniteF32(v0) || !IsFiniteF32(m) || !IsFiniteF32(j0)) {
            return Result<AnalyticCurveRowBakeResult>::Failure(
                MakeCurveError(ErrorCode::InvalidArgument, "quantized f32 curve record overflow", i));
        }
        out.records[i] = AnalyticCurveRecord{u0, v0, m, j0};
    }

    // 5. Re-verify quantized f32 table against f64 reference at keys, jump limits, and midpoints.
    if (options.verifyErrorBounds) {
        auto checkSample = [&](double uSample) noexcept -> Result<void> {
            const Result<AnalyticCurveSample> refRes = EvaluateSourceCurveReference(keys, uSample);
            if (refRes.IsErr()) {
                return Result<void>::Failure(refRes.GetError());
            }
            const AnalyticCurveSample got =
                EvaluateBakedRecords(out.records.Data(), out.recordCount, static_cast<float>(uSample));
            const float valErr = fabsf(got.value - refRes.Value().value);
            const float intErr = fabsf(got.integral - refRes.Value().integral);
            if (valErr > out.maxObservedValueError) {
                out.maxObservedValueError = valErr;
            }
            if (intErr > out.maxObservedIntegralError) {
                out.maxObservedIntegralError = intErr;
            }
            if (valErr > options.maxValueError || intErr > options.maxIntegralError) {
                return Result<void>::Failure(MakeCurveError(
                    ErrorCode::InvalidArgument, "quantized curve exceeds analytic error tolerance", 100u));
            }
            return Result<void>::Success();
        };

        for (uint32_t i = 0u; i < out.recordCount; ++i) {
            const double u0 = static_cast<double>(out.records[i].u0);
            const Result<void> r0 = checkSample(u0);
            if (r0.IsErr()) {
                return Result<AnalyticCurveRowBakeResult>::Failure(r0.GetError());
            }
            if (i + 1u < out.recordCount) {
                const double u1 = static_cast<double>(out.records[i + 1u].u0);
                const Result<void> rMid = checkSample(0.5 * (u0 + u1));
                if (rMid.IsErr()) {
                    return Result<AnalyticCurveRowBakeResult>::Failure(rMid.GetError());
                }
            }
        }
    }

    return Result<AnalyticCurveRowBakeResult>::Success(out);
}

// ============================================================================
// AnalyticCurvePage
// ============================================================================

Result<void> AnalyticCurvePage::Initialize(AllocatorContext allocator, uint32_t rowCount) noexcept {
    if (!allocator.IsValid() || rowCount == 0u || rowCount > 4096u) {
        return Result<void>::Failure(
            MakeCurveError(ErrorCode::InvalidArgument, "invalid allocator or curve page row count", 1u));
    }
    const uint32_t height = NextPow2AtLeast(rowCount, kAnalyticCurveDefaultHeight);
    const size_t totalTexels = static_cast<size_t>(kAnalyticCurveTableWidth) * static_cast<size_t>(height);

    Array<float> texels(allocator);
    Array<uint32_t> counts(allocator);
    if (!texels.Reserve(totalTexels) || !counts.Reserve(height)) {
        return Result<void>::Failure(MakeCurveError(ErrorCode::OutOfMemory, "failed to allocate curve page", 2u));
    }
    for (size_t i = 0u; i < totalTexels; ++i) {
        (void)texels.TryPushBack(0.0f);
    }
    for (uint32_t i = 0u; i < height; ++i) {
        (void)counts.TryPushBack(0u);
    }

    m_allocator = allocator;
    m_texels = std::move(texels);
    m_rowRecordCounts = std::move(counts);
    m_height = height;
    m_contentDigest = 0u;
    m_initialized = true;

    // Default rows 0..4 to identity/neutral curves: velX=0, velY=0, alpha=1, sizeMin=1, sizeMax=1.
    (void)SetConstantRow(kCurveRowVelX, 0.0f);
    (void)SetConstantRow(kCurveRowVelY, 0.0f);
    (void)SetConstantRow(kCurveRowAlpha, 1.0f);
    (void)SetConstantRow(kCurveRowSizeMin, 1.0f);
    (void)SetConstantRow(kCurveRowSizeMax, 1.0f);
    FinalizeDigest();
    return Result<void>::Success();
}

void AnalyticCurvePage::Reset() noexcept {
    m_texels.Reset();
    m_rowRecordCounts.Reset();
    m_height = 0u;
    m_contentDigest = 0u;
    m_initialized = false;
}

Result<void> AnalyticCurvePage::SetRowRecords(uint32_t row, Span<const AnalyticCurveRecord> records) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeCurveError(ErrorCode::InvalidState, "AnalyticCurvePage uninitialized", 1u));
    }
    if (row >= m_height) {
        return Result<void>::Failure(MakeCurveError(ErrorCode::InvalidArgument, "curve row out of range", row));
    }
    if (records.IsEmpty() || records.Size() > kAnalyticMaxCurveRecordsPerRow) {
        return Result<void>::Failure(MakeCurveError(
            ErrorCode::InvalidArgument, "curve row record count must be in 1..64", static_cast<uint32_t>(records.Size())));
    }

    // Preflight all records before mutating row storage so invalid input leaves prior curve intact.
    for (size_t i = 0u; i < records.Size(); ++i) {
        const AnalyticCurveRecord& rec = records[i];
        if (!IsFiniteF32(rec.u0) || !IsFiniteF32(rec.v0) || !IsFiniteF32(rec.m) || !IsFiniteF32(rec.j0)) {
            return Result<void>::Failure(
                MakeCurveError(ErrorCode::InvalidArgument, "non-finite curve record", static_cast<uint32_t>(i)));
        }
        if (i > 0u && rec.u0 <= records[i - 1u].u0) {
            return Result<void>::Failure(
                MakeCurveError(ErrorCode::InvalidArgument, "curve record u0 must strictly increase", static_cast<uint32_t>(i)));
        }
    }

    float* rowPtr = m_texels.Data() + static_cast<size_t>(row) * kAnalyticCurveTableWidth;
    memset(rowPtr, 0, kAnalyticCurveRowBytes);
    for (size_t i = 0u; i < records.Size(); ++i) {
        const AnalyticCurveRecord& rec = records[i];
        rowPtr[i * 4u + 0u] = rec.u0;
        rowPtr[i * 4u + 1u] = rec.v0;
        rowPtr[i * 4u + 2u] = rec.m;
        rowPtr[i * 4u + 3u] = rec.j0;
    }
    m_rowRecordCounts[row] = static_cast<uint32_t>(records.Size());
    return Result<void>::Success();
}

Result<void> AnalyticCurvePage::BakeAndSetRow(uint32_t row, Span<const AnalyticCurveKey> keys,
                                              const AnalyticCurveBakeOptions& options) noexcept {
    const Result<AnalyticCurveRowBakeResult> baked = BakeAnalyticCurveRow(keys, options);
    if (baked.IsErr()) {
        return Result<void>::Failure(baked.GetError());
    }
    return SetRowRecords(row, Span<const AnalyticCurveRecord>(baked.Value().records.Data(), baked.Value().recordCount));
}

Result<void> AnalyticCurvePage::SetConstantRow(uint32_t row, float constantValue) noexcept {
    if (!IsFiniteF32(constantValue)) {
        return Result<void>::Failure(MakeCurveError(ErrorCode::InvalidArgument, "non-finite constant curve value", row));
    }
    const AnalyticCurveRowBakeResult baked = MakeConstantAnalyticCurveRow(constantValue);
    return SetRowRecords(row, Span<const AnalyticCurveRecord>(baked.records.Data(), baked.recordCount));
}

void AnalyticCurvePage::FinalizeDigest() noexcept {
    if (!m_initialized) {
        m_contentDigest = 0u;
        return;
    }
    uint64_t h = UINT64_C(0xcbf29ce484222325);
    auto mix32 = [&h](uint32_t v) noexcept {
        h ^= static_cast<uint64_t>(v);
        h *= UINT64_C(0x100000001b3);
    };
    mix32(kAnalyticCurveTableWidth);
    mix32(m_height);
    for (uint32_t r = 0u; r < m_height; ++r) {
        mix32(m_rowRecordCounts[r]);
    }
    for (size_t i = 0u; i < m_texels.Size(); ++i) {
        mix32(CanonicalFloatBits(m_texels[i]));
    }
    m_contentDigest = h;
}

AnalyticCurveSample AnalyticCurvePage::SampleRow(uint32_t row, uint32_t recordCount, float u) const noexcept {
    if (!m_initialized || row >= m_height || recordCount == 0u || recordCount > kAnalyticMaxCurveRecordsPerRow) {
        return AnalyticCurveSample{};
    }
    const float* rowPtr = m_texels.Data() + static_cast<size_t>(row) * kAnalyticCurveTableWidth;
    float clampedU = u;
    if (!(clampedU > 0.0f)) {
        clampedU = 0.0f;
    } else if (clampedU > 1.0f) {
        clampedU = 1.0f;
    }

    uint32_t lo = 0u;
    uint32_t hi = recordCount;
    for (uint32_t iter = 0u; iter < 6u; ++iter) {
        if (hi - lo <= 1u) {
            break;
        }
        const uint32_t mid = (lo + hi) >> 1u;
        if (rowPtr[mid * 4u] <= clampedU) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    const float u0 = rowPtr[lo * 4u + 0u];
    const float v0 = rowPtr[lo * 4u + 1u];
    const float m = rowPtr[lo * 4u + 2u];
    const float j0 = rowPtr[lo * 4u + 3u];
    const float q = clampedU - u0;
    return AnalyticCurveSample{v0 + m * q, j0 + q * (v0 + 0.5f * m * q), lo};
}

AnalyticCurveSample AnalyticCurvePage::SampleRow(uint32_t row, float u) const noexcept {
    return SampleRow(row, RecordCount(row), u);
}

rhi::TextureDesc AnalyticCurvePage::MakeTextureDesc(StringView label) const noexcept {
    rhi::TextureDesc desc{};
    desc.label = label;
    desc.dimension = rhi::TextureDimension::Dim2D;
    desc.extent = rhi::Extent3D{kAnalyticCurveTableWidth, m_height > 0u ? m_height : kAnalyticCurveDefaultHeight, 1u};
    desc.mipLevels = 1u;
    desc.sampleCount = 1u;
    desc.format = rhi::Format::R32Float;
    desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
    return desc;
}

rhi::SamplerDesc AnalyticCurvePage::MakeSamplerDesc(StringView label) const noexcept {
    rhi::SamplerDesc desc{};
    desc.label = label;
    desc.minFilter = rhi::FilterMode::Nearest;
    desc.magFilter = rhi::FilterMode::Nearest;
    desc.mipmapFilter = rhi::FilterMode::Nearest;
    desc.addressU = rhi::AddressMode::ClampToEdge;
    desc.addressV = rhi::AddressMode::ClampToEdge;
    desc.addressW = rhi::AddressMode::ClampToEdge;
    desc.maxAnisotropy = 1.0f;
    return desc;
}

} // namespace nova::vfx::analytic
