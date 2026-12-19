#include "parallax2d.hpp"

#include <cmath>
#include <cstdint>
#include <limits>

namespace nova::camera {

namespace {

constexpr const char* kParallaxSource = "Camera2D.Parallax";

[[nodiscard]] inline bool IsFiniteDouble(double value) noexcept { return std::isfinite(value); }
[[nodiscard]] inline bool IsFiniteFloatValue(float value) noexcept { return std::isfinite(value); }
[[nodiscard]] inline bool IsFiniteVec2Value(Vec2 v) noexcept {
    return IsFiniteFloatValue(v.x) && IsFiniteFloatValue(v.y);
}

[[nodiscard]] inline Error MakeError(ErrorCode code, const char* message) noexcept {
    return Error{code, StringView(kParallaxSource), StringView(message), 0};
}

// Wraps scroll offset velocity * elapsed modulo period using whole-cycle + remainder
// so long-running scrolling never loses mantissa precision.
[[nodiscard]] inline double ComputeAxisAnchor(double anchor, double parallaxK, double cameraDelta, double velocity,
                                              double elapsedSeconds, double period, bool repeat) noexcept {
    const double parallaxShift = parallaxK * cameraDelta;
    if (!repeat) {
        return anchor - parallaxShift + velocity * elapsedSeconds;
    }
    // Reduce each additive term modulo period before summing to preserve precision
    // for very large elapsedSeconds or far camera coordinates.
    const double scrollCycles = std::floor((velocity * elapsedSeconds) / period);
    const double scrollRem = velocity * elapsedSeconds - scrollCycles * period;

    const double baseTerm = anchor - parallaxShift;
    const double baseCycles = std::floor(baseTerm / period);
    const double baseRem = baseTerm - baseCycles * period;

    return baseRem + scrollRem;
}

[[nodiscard]] inline double SnapSharedEdge(double coord, bool pixelSnap, double pixelsPerUnit) noexcept {
    if (!pixelSnap || !(pixelsPerUnit > 1e-6)) {
        return coord;
    }
    return std::floor(coord * pixelsPerUnit + 0.5) / pixelsPerUnit;
}

[[nodiscard]] Result<void> ComputeAxisIndices(double viewMin, double viewMax, double anchor, double period, bool repeat,
                                              double& outPhase, int64_t& outStartIdx, int64_t& outEndIdx) noexcept {
    if (!IsFiniteDouble(viewMin) || !IsFiniteDouble(viewMax) || !IsFiniteDouble(anchor) || !IsFiniteDouble(period) ||
        !(period > 0.0) || !(viewMax > viewMin)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid parallax axis interval or period"));
    }

    if (!repeat) {
        outPhase = anchor;
        // Emit single original tile [anchor, anchor + period) only if it overlaps [viewMin, viewMax).
        if (anchor + period > viewMin && anchor < viewMax) {
            outStartIdx = 0;
            outEndIdx = 1;
        } else {
            outStartIdx = 0;
            outEndIdx = 0;
        }
        return Result<void>::Success();
    }

    const Result<double> phaseRes = ComputeSeamlessModuloPhase(anchor, period);
    if (phaseRes.IsErr()) {
        return Result<void>::Failure(phaseRes.GetError());
    }
    const double u = phaseRes.Value();
    outPhase = u;

    // camera-target.md §3.2:
    // i in [floor((l - u) / P), ceil((r - u) / P))
    const double startD = std::floor((viewMin - u) / period);
    const double endD = std::ceil((viewMax - u) / period);
    if (!IsFiniteDouble(startD) || !IsFiniteDouble(endD)) {
        return Result<void>::Failure(MakeError(ErrorCode::Overflow, "parallax tile index range non-finite"));
    }

    constexpr double kMaxSafeIndex = 4.5e15; // Well within int64 and double exact integer range
    if (startD < -kMaxSafeIndex || endD > kMaxSafeIndex || startD > endD) {
        return Result<void>::Failure(MakeError(ErrorCode::Overflow, "parallax tile index range overflow"));
    }

    outStartIdx = static_cast<int64_t>(startD);
    outEndIdx = static_cast<int64_t>(endD);
    return Result<void>::Success();
}

} // namespace

Result<void> ValidateParallaxLayerConfig(const ParallaxLayerConfig& config) noexcept {
    if (!IsFiniteVec2Value(config.anchor) || !IsFiniteVec2Value(config.parallaxFactor) ||
        !IsFiniteVec2Value(config.velocity) || !IsFiniteVec2Value(config.spriteLogicalSize) ||
        !IsFiniteVec2Value(config.scale)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "parallax layer config contains non-finite values"));
    }
    if (!(config.spriteLogicalSize.x > 0.0f) || !(config.spriteLogicalSize.y > 0.0f)) {
        return Result<void>::Failure(
            MakeError(ErrorCode::InvalidArgument, "parallax spriteLogicalSize must be strictly positive"));
    }
    const double periodX = static_cast<double>(config.spriteLogicalSize.x) * std::fabs(static_cast<double>(config.scale.x));
    const double periodY = static_cast<double>(config.spriteLogicalSize.y) * std::fabs(static_cast<double>(config.scale.y));
    if (!IsFiniteDouble(periodX) || !IsFiniteDouble(periodY) || !(periodX > 0.0) || !(periodY > 0.0)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "parallax period must be positive and finite"));
    }
    return Result<void>::Success();
}

Result<double> ComputeSeamlessModuloPhase(double anchorCoord, double period) noexcept {
    if (!IsFiniteDouble(anchorCoord) || !IsFiniteDouble(period) || !(period > 0.0)) {
        return Result<double>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid anchor or period for modulo phase"));
    }
    double u = anchorCoord - std::floor(anchorCoord / period) * period;
    if (!IsFiniteDouble(u)) {
        return Result<double>::Failure(MakeError(ErrorCode::Overflow, "modulo phase computation overflowed"));
    }
    // Guard floating-point rounding at boundary where anchorCoord is tiny negative (-1e-17 -> u == period).
    if (u >= period || u < 0.0) {
        u = 0.0;
    }
    return Result<double>::Success(u);
}

Result<Rect2> ComputeParallaxViewBounds(const ParallaxCameraView& view, bool followRotation, bool followZoom) noexcept {
    if (!IsFiniteVec2Value(view.cameraCenter) || !IsFiniteVec2Value(view.referenceCameraCenter) ||
        !IsFiniteVec2Value(view.shakeOffset) || !IsFiniteFloatValue(view.rotation) ||
        !IsFiniteFloatValue(view.zoom) || !IsFiniteVec2Value(view.logicalCanvasSize) ||
        !IsFiniteFloatValue(view.pixelsPerDesignUnit)) {
        return Result<Rect2>::Failure(MakeError(ErrorCode::InvalidArgument, "parallax camera view has non-finite values"));
    }
    if (!(view.logicalCanvasSize.x > 0.0f) || !(view.logicalCanvasSize.y > 0.0f)) {
        return Result<Rect2>::Failure(MakeError(ErrorCode::InvalidArgument, "parallax logicalCanvasSize must be positive"));
    }
    if (followZoom && !(view.zoom > 0.0f)) {
        return Result<Rect2>::Failure(MakeError(ErrorCode::InvalidArgument, "parallax camera zoom must be positive"));
    }

    const double w = static_cast<double>(view.logicalCanvasSize.x);
    const double h = static_cast<double>(view.logicalCanvasSize.y);
    const double effZoom = followZoom ? static_cast<double>(view.zoom) : 1.0;
    const double effRot = followRotation ? static_cast<double>(view.rotation) : 0.0;

    // Layer plane corners before inverse view transform:
    // Centered: [-W/2, +W/2] x [-H/2, +H/2]
    // TopLeft:  [0, W] x [0, H]
    double cornersX[4];
    double cornersY[4];
    if (view.originTopLeft) {
        cornersX[0] = 0.0;
        cornersY[0] = 0.0;
        cornersX[1] = w;
        cornersY[1] = 0.0;
        cornersX[2] = w;
        cornersY[2] = h;
        cornersX[3] = 0.0;
        cornersY[3] = h;
    } else {
        const double hw = w * 0.5;
        const double hh = h * 0.5;
        cornersX[0] = -hw;
        cornersY[0] = -hh;
        cornersX[1] = hw;
        cornersY[1] = -hh;
        cornersX[2] = hw;
        cornersY[2] = hh;
        cornersX[3] = -hw;
        cornersY[3] = hh;
    }

    // Forward view on layer plane is S(z) * R(-theta); inverse is R(+theta) * S(1/z).
    const double invZoom = 1.0 / effZoom;
    const double c = std::cos(effRot);
    const double s = std::sin(effRot);

    double minX = std::numeric_limits<double>::infinity();
    double minY = std::numeric_limits<double>::infinity();
    double maxX = -std::numeric_limits<double>::infinity();
    double maxY = -std::numeric_limits<double>::infinity();

    for (int i = 0; i < 4; ++i) {
        const double sx = cornersX[i] * invZoom;
        const double sy = cornersY[i] * invZoom;
        const double lx = sx * c - sy * s;
        const double ly = sx * s + sy * c;
        if (!IsFiniteDouble(lx) || !IsFiniteDouble(ly)) {
            return Result<Rect2>::Failure(MakeError(ErrorCode::Overflow, "parallax inverse view corner overflow"));
        }
        if (lx < minX) minX = lx;
        if (ly < minY) minY = ly;
        if (lx > maxX) maxX = lx;
        if (ly > maxY) maxY = ly;
    }

    const Rect2 bounds = Rect2::FromMinMax(Vec2(static_cast<float>(minX), static_cast<float>(minY)),
                                           Vec2(static_cast<float>(maxX), static_cast<float>(maxY)));
    if (!bounds.IsFinite() || bounds.IsEmpty()) {
        return Result<Rect2>::Failure(MakeError(ErrorCode::InvalidState, "degenerate parallax view bounds"));
    }
    return Result<Rect2>::Success(bounds);
}

Result<ParallaxCoverageResult> EvaluateParallaxLayerInBounds(const ParallaxLayerConfig& config, Rect2 layerViewBounds,
                                                             Vec2 effectiveAnchor, float pixelsPerDesignUnit,
                                                             Span<ParallaxTileInstance> outTiles,
                                                             uint32_t maxBatchCapacity) noexcept {
    const Result<void> valid = ValidateParallaxLayerConfig(config);
    if (valid.IsErr()) {
        return Result<ParallaxCoverageResult>::Failure(valid.GetError());
    }
    if (!layerViewBounds.IsFinite() || layerViewBounds.IsEmpty()) {
        return Result<ParallaxCoverageResult>::Failure(
            MakeError(ErrorCode::InvalidArgument, "layerViewBounds must be finite and non-empty"));
    }
    if (!IsFiniteVec2Value(effectiveAnchor) || !IsFiniteFloatValue(pixelsPerDesignUnit) ||
        !(pixelsPerDesignUnit > 0.0f)) {
        return Result<ParallaxCoverageResult>::Failure(
            MakeError(ErrorCode::InvalidArgument, "effectiveAnchor and pixelsPerDesignUnit must be finite and valid"));
    }

    const double periodX = static_cast<double>(config.spriteLogicalSize.x) * std::fabs(static_cast<double>(config.scale.x));
    const double periodY = static_cast<double>(config.spriteLogicalSize.y) * std::fabs(static_cast<double>(config.scale.y));

    double phaseX = 0.0;
    double phaseY = 0.0;
    int64_t startX = 0;
    int64_t endX = 0;
    int64_t startY = 0;
    int64_t endY = 0;

    const Result<void> axX = ComputeAxisIndices(static_cast<double>(layerViewBounds.position.x),
                                                static_cast<double>(layerViewBounds.End().x),
                                                static_cast<double>(effectiveAnchor.x), periodX, config.repeatX, phaseX,
                                                startX, endX);
    if (axX.IsErr()) {
        return Result<ParallaxCoverageResult>::Failure(axX.GetError());
    }
    const Result<void> axY = ComputeAxisIndices(static_cast<double>(layerViewBounds.position.y),
                                                static_cast<double>(layerViewBounds.End().y),
                                                static_cast<double>(effectiveAnchor.y), periodY, config.repeatY, phaseY,
                                                startY, endY);
    if (axY.IsErr()) {
        return Result<ParallaxCoverageResult>::Failure(axY.GetError());
    }

    const uint64_t countX = static_cast<uint64_t>(endX - startX);
    const uint64_t countY = static_cast<uint64_t>(endY - startY);

    // Overflow-safe multiplication before checking batch & output capacities.
    if (countX > 0u && countY > (UINT64_MAX / countX)) {
        return Result<ParallaxCoverageResult>::Failure(
            MakeError(ErrorCode::SizeOverflow, "parallax tile count multiplication overflowed"));
    }
    const uint64_t totalCount = countX * countY;
    if (totalCount > static_cast<uint64_t>(maxBatchCapacity)) {
        return Result<ParallaxCoverageResult>::Failure(
            MakeError(ErrorCode::OutOfCapacity, "parallax layer tile count exceeds batch capacity"));
    }
    if (totalCount > static_cast<uint64_t>(outTiles.Size())) {
        return Result<ParallaxCoverageResult>::Failure(
            MakeError(ErrorCode::BufferTooSmall, "parallax output span smaller than required tile count"));
    }

    const double ppu = static_cast<double>(pixelsPerDesignUnit);
    uint32_t emitted = 0u;
    float prevRowEndY = 0.0f;
    for (int64_t iy = startY; iy < endY; ++iy) {
        const double y0Raw = phaseY + static_cast<double>(iy) * periodY;
        const double y1Raw = phaseY + static_cast<double>(iy + 1) * periodY;
        // Shared horizontal edges are snapped once; chain from previous row's float End()
        // so adjacent tiles share BIT-EXACT float32 edges with zero 1-ULP seam.
        const float y0 = (iy == startY) ? static_cast<float>(SnapSharedEdge(y0Raw, config.pixelSnap, ppu)) : prevRowEndY;
        const float y1 = static_cast<float>(SnapSharedEdge(y1Raw, config.pixelSnap, ppu));
        const float height = y1 - y0;
        const float actualEndY = y0 + height;

        float prevColEndX = 0.0f;
        for (int64_t ix = startX; ix < endX; ++ix) {
            const double x0Raw = phaseX + static_cast<double>(ix) * periodX;
            const double x1Raw = phaseX + static_cast<double>(ix + 1) * periodX;
            // Shared vertical edges are snapped once and chained for BIT-EXACT float32 continuity.
            const float x0 =
                (ix == startX) ? static_cast<float>(SnapSharedEdge(x0Raw, config.pixelSnap, ppu)) : prevColEndX;
            const float x1 = static_cast<float>(SnapSharedEdge(x1Raw, config.pixelSnap, ppu));
            const float width = x1 - x0;

            ParallaxTileInstance tile{};
            tile.tileIndexX = ix;
            tile.tileIndexY = iy;
            tile.layerRect = Rect2(Vec2(x0, y0), Vec2(width, height));
            tile.spriteAssetId = config.spriteAssetId;
            tile.sortOrder = config.sortOrder;
            outTiles[emitted++] = tile;
            prevColEndX = tile.layerRect.End().x;
        }
        prevRowEndY = actualEndY;
    }

    ParallaxCoverageResult result{};
    result.effectiveAnchor = effectiveAnchor;
    result.period = Vec2(static_cast<float>(periodX), static_cast<float>(periodY));
    result.phase = Vec2(static_cast<float>(phaseX), static_cast<float>(phaseY));
    result.layerViewBounds = layerViewBounds;
    result.startIndexX = startX;
    result.endIndexX = endX;
    result.startIndexY = startY;
    result.endIndexY = endY;
    result.totalTileCount = totalCount;
    result.emittedTileCount = emitted;
    return Result<ParallaxCoverageResult>::Success(result);
}

Result<ParallaxCoverageResult> EvaluateParallaxLayer(const ParallaxLayerConfig& config, const ParallaxCameraView& view,
                                                     double elapsedSeconds, Span<ParallaxTileInstance> outTiles,
                                                     uint32_t maxBatchCapacity) noexcept {
    const Result<void> valid = ValidateParallaxLayerConfig(config);
    if (valid.IsErr()) {
        return Result<ParallaxCoverageResult>::Failure(valid.GetError());
    }
    if (!IsFiniteDouble(elapsedSeconds) || elapsedSeconds < 0.0) {
        return Result<ParallaxCoverageResult>::Failure(
            MakeError(ErrorCode::InvalidArgument, "elapsedSeconds must be finite and >= 0"));
    }

    const Result<Rect2> boundsRes = ComputeParallaxViewBounds(view, config.followRotation, config.followZoom);
    if (boundsRes.IsErr()) {
        return Result<ParallaxCoverageResult>::Failure(boundsRes.GetError());
    }

    const double periodX = static_cast<double>(config.spriteLogicalSize.x) * std::fabs(static_cast<double>(config.scale.x));
    const double periodY = static_cast<double>(config.spriteLogicalSize.y) * std::fabs(static_cast<double>(config.scale.y));

    // Apply visual shake offset at most once, and only when followShake is enabled.
    const double effCamX =
        static_cast<double>(view.cameraCenter.x) + (config.followShake ? static_cast<double>(view.shakeOffset.x) : 0.0);
    const double effCamY =
        static_cast<double>(view.cameraCenter.y) + (config.followShake ? static_cast<double>(view.shakeOffset.y) : 0.0);
    const double deltaCamX = effCamX - static_cast<double>(view.referenceCameraCenter.x);
    const double deltaCamY = effCamY - static_cast<double>(view.referenceCameraCenter.y);

    const double anchorX = ComputeAxisAnchor(static_cast<double>(config.anchor.x),
                                             static_cast<double>(config.parallaxFactor.x), deltaCamX,
                                             static_cast<double>(config.velocity.x), elapsedSeconds, periodX,
                                             config.repeatX);
    const double anchorY = ComputeAxisAnchor(static_cast<double>(config.anchor.y),
                                             static_cast<double>(config.parallaxFactor.y), deltaCamY,
                                             static_cast<double>(config.velocity.y), elapsedSeconds, periodY,
                                             config.repeatY);
    if (!IsFiniteDouble(anchorX) || !IsFiniteDouble(anchorY)) {
        return Result<ParallaxCoverageResult>::Failure(
            MakeError(ErrorCode::Overflow, "computed parallax anchor overflowed finite range"));
    }

    return EvaluateParallaxLayerInBounds(config, boundsRes.Value(),
                                         Vec2(static_cast<float>(anchorX), static_cast<float>(anchorY)),
                                         view.pixelsPerDesignUnit, outTiles, maxBatchCapacity);
}

} // namespace nova::camera
