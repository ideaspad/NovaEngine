#include "screen_adapter.hpp"

#include <cmath>
#include <cstdint>

namespace nova::camera {

namespace {

constexpr const char* kAdapterSource = "Camera2D.ScreenAdapter";
constexpr float kMinPositiveScale = 1e-9f;
constexpr float kNormalizedEpsilon = 1e-6f;
constexpr uint32_t kMaxPixelExtent = 0x7FFF0000u;

[[nodiscard]] inline bool IsFiniteFloat(float value) noexcept { return std::isfinite(value); }
[[nodiscard]] inline bool IsFiniteDouble(double value) noexcept { return std::isfinite(value); }

[[nodiscard]] inline constexpr float MinFloat(float a, float b) noexcept { return a < b ? a : b; }
[[nodiscard]] inline constexpr float MaxFloat(float a, float b) noexcept { return a > b ? a : b; }
[[nodiscard]] inline constexpr float ClampFloat(float value, float lo, float hi) noexcept {
    return value < lo ? lo : (value > hi ? hi : value);
}
[[nodiscard]] inline constexpr double ClampDouble(double value, double lo, double hi) noexcept {
    return value < lo ? lo : (value > hi ? hi : value);
}
[[nodiscard]] inline constexpr uint32_t MaxU32(uint32_t a, uint32_t b) noexcept { return a > b ? a : b; }
[[nodiscard]] inline constexpr int32_t ClampI32(int32_t value, int32_t lo, int32_t hi) noexcept {
    return value < lo ? lo : (value > hi ? hi : value);
}

[[nodiscard]] inline bool IsValidScaleMode(ScaleMode mode) noexcept {
    switch (mode) {
        case ScaleMode::FitWidth:
        case ScaleMode::FitHeight:
        case ScaleMode::Expand:
        case ScaleMode::Letterbox:
        case ScaleMode::Cover:
            return true;
    }
    return false;
}

[[nodiscard]] inline bool IsValidSafeAreaPolicy(SafeAreaPolicy policy) noexcept {
    switch (policy) {
        case SafeAreaPolicy::WorldFullBleed_UIInset:
        case SafeAreaPolicy::InsetAll:
        case SafeAreaPolicy::Ignore:
            return true;
    }
    return false;
}

[[nodiscard]] inline uint32_t RoundToPositiveU32(float value) noexcept {
    if (!IsFiniteFloat(value) || value <= 0.0f) {
        return 0;
    }
    const double rounded = std::floor(static_cast<double>(value) + 0.5);
    if (rounded >= 4294967295.0) {
        return 0xFFFFFFFFu;
    }
    return static_cast<uint32_t>(rounded);
}

[[nodiscard]] inline int32_t RoundToI32(float value) noexcept {
    if (!IsFiniteFloat(value)) {
        return 0;
    }
    const double rounded = std::floor(static_cast<double>(value) + 0.5);
    const double clamped = ClampDouble(rounded, -2147483648.0, 2147483647.0);
    return static_cast<int32_t>(clamped);
}

[[nodiscard]] inline Error MakeError(ErrorCode code, const char* message) noexcept {
    return Error{code, StringView(kAdapterSource), StringView(message), 0};
}

// Trims `base` by a single temporary occlusion rect along the edge that
// preserves the largest remaining rectangular area (e.g. bottom IME trims
// bottom; top capsule trims top; left/right cutout trims side).
[[nodiscard]] Rect2 TrimRectByOcclusion(const Rect2& base, const Rect2& occlusion) noexcept {
    if (base.IsEmpty() || occlusion.IsEmpty()) {
        return base;
    }
    Rect2 overlap{};
    if (!base.TryIntersect(occlusion, overlap)) {
        return base;
    }

    const float baseLeft = base.position.x;
    const float baseTop = base.position.y;
    const float baseRight = base.End().x;
    const float baseBottom = base.End().y;

    const Rect2 candidates[4] = {
        // Keep region above occlusion (trim bottom, e.g. IME keyboard).
        Rect2::FromMinMax(Vec2(baseLeft, baseTop), Vec2(baseRight, overlap.position.y)),
        // Keep region below occlusion (trim top, e.g. top status/capsule bar).
        Rect2::FromMinMax(Vec2(baseLeft, overlap.End().y), Vec2(baseRight, baseBottom)),
        // Keep region left of occlusion (trim right).
        Rect2::FromMinMax(Vec2(baseLeft, baseTop), Vec2(overlap.position.x, baseBottom)),
        // Keep region right of occlusion (trim left).
        Rect2::FromMinMax(Vec2(overlap.End().x, baseTop), Vec2(baseRight, baseBottom)),
    };

    Rect2 best{};
    float bestArea = 0.0f;
    for (int i = 0; i < 4; ++i) {
        if (!candidates[i].IsEmpty()) {
            const float area = candidates[i].Area();
            if (area > bestArea) {
                bestArea = area;
                best = candidates[i];
            }
        }
    }
    return best;
}

} // namespace

bool SurfaceMetrics::TryAddOcclusion(OcclusionKind kind, Rect2 rect) noexcept {
    if (occlusionCount >= kMaxOcclusions) {
        return false;
    }
    if (!IsFiniteFloat(rect.position.x) || !IsFiniteFloat(rect.position.y) || !IsFiniteFloat(rect.size.x) ||
        !IsFiniteFloat(rect.size.y)) {
        return false;
    }
    if (rect.size.x < 0.0f || rect.size.y < 0.0f) {
        return false;
    }
    occlusions[occlusionCount] = OcclusionRect{kind, rect};
    ++occlusionCount;
    return true;
}

bool ScreenLayout::HasOcclusion(OcclusionKind kind) const noexcept {
    const Span<const OcclusionRect> list = ActiveOcclusions();
    for (size_t i = 0; i < list.Size(); ++i) {
        if (list[i].kind == kind && !list[i].rect.IsEmpty()) {
            return true;
        }
    }
    return false;
}

bool ScreenLayout::ContainsHostPoint(Vec2 hostLogicalPos, float edgeTolerance) const noexcept {
    if (!active || minimized || effectiveRect.IsEmpty()) {
        return false;
    }
    if (!IsFiniteFloat(hostLogicalPos.x) || !IsFiniteFloat(hostLogicalPos.y) || !IsFiniteFloat(edgeTolerance) ||
        edgeTolerance < 0.0f) {
        return false;
    }
    if (edgeTolerance == 0.0f) {
        const Vec2 end = effectiveRect.End();
        return hostLogicalPos.x >= effectiveRect.position.x && hostLogicalPos.x < end.x &&
               hostLogicalPos.y >= effectiveRect.position.y && hostLogicalPos.y < end.y;
    }
    const float left = effectiveRect.position.x - edgeTolerance;
    const float top = effectiveRect.position.y - edgeTolerance;
    const float right = effectiveRect.End().x + edgeTolerance;
    const float bottom = effectiveRect.End().y + edgeTolerance;
    return hostLogicalPos.x >= left && hostLogicalPos.x <= right && hostLogicalPos.y >= top &&
           hostLogicalPos.y <= bottom;
}

HostToDesignResult ScreenLayout::HostToDesign(Vec2 hostLogicalPos, float edgeTolerance) const noexcept {
    HostToDesignResult result{};
    if (!IsFiniteFloat(hostLogicalPos.x) || !IsFiniteFloat(hostLogicalPos.y) || !IsFiniteFloat(edgeTolerance) ||
        edgeTolerance < 0.0f) {
        result.status = HostToDesignStatus::InvalidInput;
        return result;
    }
    if (minimized || !active || !(scaleFactor > kMinPositiveScale)) {
        result.status = HostToDesignStatus::Minimized;
        return result;
    }
    if (!ContainsHostPoint(hostLogicalPos, edgeTolerance)) {
        result.status = HostToDesignStatus::OutsideViewport;
        return result;
    }
    const Vec2 design((hostLogicalPos.x - viewportOffset.x) / scaleFactor,
                      (hostLogicalPos.y - viewportOffset.y) / scaleFactor);
    if (!IsFiniteFloat(design.x) || !IsFiniteFloat(design.y)) {
        result.status = HostToDesignStatus::InvalidInput;
        return result;
    }
    result.status = HostToDesignStatus::Inside;
    result.designPos = design;
    return result;
}

Result<Vec2> ScreenLayout::DesignToHost(Vec2 designPos) const noexcept {
    if (!IsFiniteFloat(designPos.x) || !IsFiniteFloat(designPos.y)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidArgument, "non-finite design coordinate"));
    }
    if (minimized || !active || !(scaleFactor > kMinPositiveScale)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidState, "screen layout is minimized or inactive"));
    }
    const Vec2 host(viewportOffset.x + scaleFactor * designPos.x, viewportOffset.y + scaleFactor * designPos.y);
    if (!IsFiniteFloat(host.x) || !IsFiniteFloat(host.y)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidArgument, "design to host mapping overflow"));
    }
    return Result<Vec2>::Success(host);
}

Result<Vec2> ScreenLayout::HostToFramebuffer(Vec2 hostLogicalPos) const noexcept {
    if (!IsFiniteFloat(hostLogicalPos.x) || !IsFiniteFloat(hostLogicalPos.y)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidArgument, "non-finite host logical coordinate"));
    }
    if (minimized || !active || !(surfaceLogicalSize.x > 0.0f) || !(surfaceLogicalSize.y > 0.0f)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidState, "screen layout is minimized or inactive"));
    }
    // Convert using actual physical-to-logical ratio (never double-multiply DPR).
    const float ratioX = static_cast<float>(framebufferSize.width) / surfaceLogicalSize.x;
    const float ratioY = static_cast<float>(framebufferSize.height) / surfaceLogicalSize.y;
    const Vec2 pixel(hostLogicalPos.x * ratioX, hostLogicalPos.y * ratioY);
    if (!IsFiniteFloat(pixel.x) || !IsFiniteFloat(pixel.y)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidArgument, "host to framebuffer mapping overflow"));
    }
    return Result<Vec2>::Success(pixel);
}

PixelRect ScreenLayout::ComputeClipPixelRect(Rect2 hostLogicalClip) const noexcept {
    if (minimized || !active || !IsFiniteFloat(hostLogicalClip.position.x) ||
        !IsFiniteFloat(hostLogicalClip.position.y) || !IsFiniteFloat(hostLogicalClip.size.x) ||
        !IsFiniteFloat(hostLogicalClip.size.y) || hostLogicalClip.IsEmpty() || !(surfaceLogicalSize.x > 0.0f) ||
        !(surfaceLogicalSize.y > 0.0f)) {
        return PixelRect{};
    }
    const Vec2 clipEnd = hostLogicalClip.End();
    if (!IsFiniteFloat(clipEnd.x) || !IsFiniteFloat(clipEnd.y)) {
        return PixelRect{};
    }
    const double ratioX = static_cast<double>(framebufferSize.width) / static_cast<double>(surfaceLogicalSize.x);
    const double ratioY = static_cast<double>(framebufferSize.height) / static_cast<double>(surfaceLogicalSize.y);
    if (!IsFiniteDouble(ratioX) || !IsFiniteDouble(ratioY)) {
        return PixelRect{};
    }

    const int32_t vpMinX = framebufferRect.x;
    const int32_t vpMinY = framebufferRect.y;
    const int32_t vpMaxX = framebufferRect.x + static_cast<int32_t>(framebufferRect.width);
    const int32_t vpMaxY = framebufferRect.y + static_cast<int32_t>(framebufferRect.height);

    // docs/camera.md §1.3: floor minimum edge, ceil maximum edge, then intersect with viewport.
    // Clamp in double prior to integer conversion so extreme coordinates never trigger float-cast overflow.
    const double scaledMinX = ClampDouble(static_cast<double>(hostLogicalClip.position.x) * ratioX,
                                          static_cast<double>(vpMinX), static_cast<double>(vpMaxX));
    const double scaledMinY = ClampDouble(static_cast<double>(hostLogicalClip.position.y) * ratioY,
                                          static_cast<double>(vpMinY), static_cast<double>(vpMaxY));
    const double scaledMaxX = ClampDouble(static_cast<double>(clipEnd.x) * ratioX, static_cast<double>(vpMinX),
                                          static_cast<double>(vpMaxX));
    const double scaledMaxY = ClampDouble(static_cast<double>(clipEnd.y) * ratioY, static_cast<double>(vpMinY),
                                          static_cast<double>(vpMaxY));

    const int32_t clampedMinX = ClampI32(static_cast<int32_t>(std::floor(scaledMinX)), vpMinX, vpMaxX);
    const int32_t clampedMinY = ClampI32(static_cast<int32_t>(std::floor(scaledMinY)), vpMinY, vpMaxY);
    const int32_t clampedMaxX = ClampI32(static_cast<int32_t>(std::ceil(scaledMaxX)), vpMinX, vpMaxX);
    const int32_t clampedMaxY = ClampI32(static_cast<int32_t>(std::ceil(scaledMaxY)), vpMinY, vpMaxY);

    if (clampedMaxX <= clampedMinX || clampedMaxY <= clampedMinY) {
        return PixelRect{clampedMinX, clampedMinY, 0, 0};
    }
    return PixelRect{clampedMinX, clampedMinY, static_cast<uint32_t>(clampedMaxX - clampedMinX),
                     static_cast<uint32_t>(clampedMaxY - clampedMinY)};
}

Result<void> ValidateScreenAdapterConfig(const ScreenAdapterConfig& config) noexcept {
    if (!IsValidScaleMode(config.scaleMode)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid ScaleMode"));
    }
    if (!IsValidSafeAreaPolicy(config.safePolicy)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid SafeAreaPolicy"));
    }
    if (!IsFiniteFloat(config.designWidth) || !IsFiniteFloat(config.designHeight) || !(config.designWidth > 0.0f) ||
        !(config.designHeight > 0.0f)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "design dimensions must be positive finite"));
    }
    if (!IsFiniteFloat(config.maxDpr) || !(config.maxDpr > 0.0f)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "maxDpr must be positive finite"));
    }
    if (!IsFiniteFloat(config.renderScale) || !(config.renderScale > 0.0f)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "renderScale must be positive finite"));
    }
    return Result<void>::Success();
}

Result<void> ValidateNormalizedViewport(const NormalizedViewport& viewport) noexcept {
    if (!IsFiniteFloat(viewport.x) || !IsFiniteFloat(viewport.y) || !IsFiniteFloat(viewport.width) ||
        !IsFiniteFloat(viewport.height)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "normalized viewport must be finite"));
    }
    if (viewport.x < -kNormalizedEpsilon || viewport.y < -kNormalizedEpsilon || !(viewport.width > 0.0f) ||
        !(viewport.height > 0.0f)) {
        return Result<void>::Failure(
            MakeError(ErrorCode::InvalidArgument, "normalized viewport must be in [0,1] with positive size"));
    }
    if (viewport.x + viewport.width > 1.0f + kNormalizedEpsilon ||
        viewport.y + viewport.height > 1.0f + kNormalizedEpsilon) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "normalized viewport exceeds [0,1] bounds"));
    }
    return Result<void>::Success();
}

Result<ScreenLayout> ComputeScreenLayout(const SurfaceMetrics& metrics, const ScreenAdapterConfig& config,
                                         const NormalizedViewport& viewport, uint64_t committedRevision) noexcept {
    const Result<void> cfgValid = ValidateScreenAdapterConfig(config);
    if (cfgValid.IsErr()) {
        return Result<ScreenLayout>::Failure(cfgValid.GetError());
    }
    const Result<void> vpValid = ValidateNormalizedViewport(viewport);
    if (vpValid.IsErr()) {
        return Result<ScreenLayout>::Failure(vpValid.GetError());
    }
    if (!IsFiniteFloat(metrics.rawDpr) || !(metrics.rawDpr > 0.0f)) {
        return Result<ScreenLayout>::Failure(MakeError(ErrorCode::InvalidArgument, "rawDpr must be positive finite"));
    }
    if (metrics.occlusionCount > SurfaceMetrics::kMaxOcclusions) {
        return Result<ScreenLayout>::Failure(
            MakeError(ErrorCode::InvalidArgument, "occlusionCount exceeds kMaxOcclusions"));
    }
    for (uint32_t i = 0; i < metrics.occlusionCount; ++i) {
        const Rect2& occ = metrics.occlusions[i].rect;
        if (!IsFiniteFloat(occ.position.x) || !IsFiniteFloat(occ.position.y) || !IsFiniteFloat(occ.size.x) ||
            !IsFiniteFloat(occ.size.y) || occ.size.x < 0.0f || occ.size.y < 0.0f) {
            return Result<ScreenLayout>::Failure(
                MakeError(ErrorCode::InvalidArgument, "invalid occlusion rectangle"));
        }
    }

    if (metrics.logicalWidth > kMaxPixelExtent || metrics.logicalHeight > kMaxPixelExtent ||
        metrics.physicalWidth > kMaxPixelExtent || metrics.physicalHeight > kMaxPixelExtent) {
        return Result<ScreenLayout>::Failure(
            MakeError(ErrorCode::InvalidArgument, "surface dimensions exceed supported pixel extent"));
    }

    // Validate safe area insets (finite, non-negative) even for minimized surfaces.
    const SafeAreaInsets& sa = metrics.safeArea;
    if (!IsFiniteFloat(sa.top) || !IsFiniteFloat(sa.bottom) || !IsFiniteFloat(sa.left) || !IsFiniteFloat(sa.right) ||
        sa.top < 0.0f || sa.bottom < 0.0f || sa.left < 0.0f || sa.right < 0.0f) {
        return Result<ScreenLayout>::Failure(
            MakeError(ErrorCode::InvalidArgument, "safe area insets must be finite and non-negative"));
    }

    // Revision monotonicity check: revision == 0 auto-bumps; explicit revision must strictly advance.
    uint64_t nextRevision = 0;
    if (metrics.revision == 0) {
        if (committedRevision == UINT64_MAX) {
            return Result<ScreenLayout>::Failure(MakeError(ErrorCode::Overflow, "surface revision exhausted"));
        }
        nextRevision = committedRevision + 1;
    } else if (metrics.revision <= committedRevision) {
        return Result<ScreenLayout>::Failure(
            MakeError(ErrorCode::VersionMismatch, "surface metrics revision must strictly increase"));
    } else {
        nextRevision = metrics.revision;
    }

    ScreenLayout out{};
    out.metricsRevision = nextRevision;
    out.scaleMode = config.scaleMode;
    out.safePolicy = config.safePolicy;
    out.rawDpr = metrics.rawDpr;
    out.effectiveDpr = MinFloat(metrics.rawDpr, config.maxDpr);
    out.renderScale = config.renderScale;
    out.occlusionCount = metrics.occlusionCount;
    for (uint32_t i = 0; i < metrics.occlusionCount; ++i) {
        out.occlusions[i] = metrics.occlusions[i];
    }

    // Zero-size guard (minimized surface): never divide by zero, preserve clean inactive state.
    if (metrics.logicalWidth == 0 || metrics.logicalHeight == 0) {
        out.active = false;
        out.minimized = true;
        out.scaleFactor = 0.0f;
        out.surfaceLogicalSize = Vec2(static_cast<float>(metrics.logicalWidth), static_cast<float>(metrics.logicalHeight));
        out.framebufferSize = Extent2U{0, 0};
        out.framebufferRect = PixelRect{0, 0, 0, 0};
        out.internalRenderTargetSize = Extent2U{0, 0};
        return Result<ScreenLayout>::Success(out);
    }

    const float surfW = static_cast<float>(metrics.logicalWidth);
    const float surfH = static_cast<float>(metrics.logicalHeight);
    out.surfaceLogicalSize = Vec2(surfW, surfH);

    // Negative-area safe inset rejection at surface level.
    const float surfSafeLeft = sa.left;
    const float surfSafeTop = sa.top;
    const float surfSafeRight = surfW - sa.right;
    const float surfSafeBottom = surfH - sa.bottom;
    if (surfSafeLeft >= surfSafeRight || surfSafeTop >= surfSafeBottom) {
        return Result<ScreenLayout>::Failure(
            MakeError(ErrorCode::InvalidArgument, "safe area insets exceed surface dimensions (negative/zero area)"));
    }
    const Rect2 surfaceSafeRect = Rect2::FromMinMax(Vec2(surfSafeLeft, surfSafeTop), Vec2(surfSafeRight, surfSafeBottom));

    // Step 1: Normalized viewport with unified boundary rounding (eliminates odd-pixel split-screen seams).
    const float clampedNx = ClampFloat(viewport.x, 0.0f, 1.0f);
    const float clampedNy = ClampFloat(viewport.y, 0.0f, 1.0f);
    const float clampedNxEnd = ClampFloat(viewport.x + viewport.width, 0.0f, 1.0f);
    const float clampedNyEnd = ClampFloat(viewport.y + viewport.height, 0.0f, 1.0f);

    const float vpMinX = static_cast<float>(RoundToI32(clampedNx * surfW));
    const float vpMinY = static_cast<float>(RoundToI32(clampedNy * surfH));
    const float vpMaxX = static_cast<float>(RoundToI32(clampedNxEnd * surfW));
    const float vpMaxY = static_cast<float>(RoundToI32(clampedNyEnd * surfH));
    if (vpMaxX <= vpMinX || vpMaxY <= vpMinY) {
        return Result<ScreenLayout>::Failure(
            MakeError(ErrorCode::InvalidArgument, "normalized viewport collapsed to zero logical area"));
    }
    out.normalizedViewportLogical = Rect2::FromMinMax(Vec2(vpMinX, vpMinY), Vec2(vpMaxX, vpMaxY));

    // Step 2: Intersect surface safe area with normalized viewport.
    Rect2 vpSafeRect{};
    const bool hasSafeIntersection = out.normalizedViewportLogical.TryIntersect(surfaceSafeRect, vpSafeRect);
    if (config.safePolicy != SafeAreaPolicy::Ignore && !hasSafeIntersection) {
        return Result<ScreenLayout>::Failure(
            MakeError(ErrorCode::InvalidArgument, "safe area insets leave zero/negative area inside viewport"));
    }
    out.safeAreaLogical = hasSafeIntersection ? vpSafeRect : out.normalizedViewportLogical;

    // Step 3: Select world host rect per SafeAreaPolicy.
    if (config.safePolicy == SafeAreaPolicy::InsetAll) {
        out.worldHostRect = out.safeAreaLogical;
    } else {
        out.worldHostRect = out.normalizedViewportLogical;
    }

    // Step 4: ScaleMode calculation (docs/camera.md §1.1).
    const float W = out.worldHostRect.size.x;
    const float H = out.worldHostRect.size.y;
    const float D = config.designWidth;
    const float E = config.designHeight;
    const float vx = out.worldHostRect.position.x;
    const float vy = out.worldHostRect.position.y;

    float s = 1.0f;
    switch (config.scaleMode) {
        case ScaleMode::FitWidth:
            s = W / D;
            out.logicalCanvasSize = Vec2(D, H / s);
            out.viewportOffset = Vec2(vx, vy);
            out.effectiveRect = out.worldHostRect;
            break;
        case ScaleMode::FitHeight:
            s = H / E;
            out.logicalCanvasSize = Vec2(W / s, E);
            out.viewportOffset = Vec2(vx, vy);
            out.effectiveRect = out.worldHostRect;
            break;
        case ScaleMode::Expand:
            s = MinFloat(W / D, H / E);
            out.logicalCanvasSize = Vec2(W / s, H / s);
            out.viewportOffset = Vec2(vx, vy);
            out.effectiveRect = out.worldHostRect;
            break;
        case ScaleMode::Letterbox: {
            const float ratioW = W / D;
            const float ratioH = H / E;
            out.logicalCanvasSize = Vec2(D, E);
            if (ratioW <= ratioH) {
                s = ratioW;
                const float contentW = W;
                const float contentH = MinFloat(H, E * s);
                const float oy = vy + MaxFloat(0.0f, (H - contentH) * 0.5f);
                out.viewportOffset = Vec2(vx, oy);
                out.effectiveRect = Rect2(Vec2(vx, oy), Vec2(contentW, contentH));
            } else {
                s = ratioH;
                const float contentW = MinFloat(W, D * s);
                const float contentH = H;
                const float ox = vx + MaxFloat(0.0f, (W - contentW) * 0.5f);
                out.viewportOffset = Vec2(ox, vy);
                out.effectiveRect = Rect2(Vec2(ox, vy), Vec2(contentW, contentH));
            }
            break;
        }
        case ScaleMode::Cover: {
            const float ratioW = W / D;
            const float ratioH = H / E;
            out.logicalCanvasSize = Vec2(D, E);
            if (ratioW >= ratioH) {
                s = ratioW;
                const float contentH = MaxFloat(H, E * s);
                out.viewportOffset = Vec2(vx, vy + (H - contentH) * 0.5f);
            } else {
                s = ratioH;
                const float contentW = MaxFloat(W, D * s);
                out.viewportOffset = Vec2(vx + (W - contentW) * 0.5f, vy);
            }
            // Visible region on screen is the host viewport; overflowing design canvas is cropped.
            out.effectiveRect = out.worldHostRect;
            break;
        }
    }

    if (!IsFiniteFloat(s) || !(s > kMinPositiveScale)) {
        return Result<ScreenLayout>::Failure(MakeError(ErrorCode::InvalidArgument, "computed scale factor is invalid"));
    }
    // Cover can overflow the cropped axis even when the selected scale is finite.
    if (!IsFiniteFloat(out.viewportOffset.x) || !IsFiniteFloat(out.viewportOffset.y)) {
        return Result<ScreenLayout>::Failure(MakeError(ErrorCode::InvalidArgument, "computed viewport offset overflow"));
    }
    out.scaleFactor = s;

    // Step 5: Compute UI safe rect and anti-double-deduction HUD design padding (docs/camera.md §1.2-1.3).
    if (config.safePolicy == SafeAreaPolicy::WorldFullBleed_UIInset) {
        Rect2 uiSafe{};
        if (!out.effectiveRect.TryIntersect(out.safeAreaLogical, uiSafe)) {
            return Result<ScreenLayout>::Failure(
                MakeError(ErrorCode::InvalidArgument, "safe area leaves zero/negative HUD area in effective viewport"));
        }
        out.uiSafeLogicalRect = uiSafe;
        const float padLeftHost = MaxFloat(0.0f, uiSafe.position.x - out.effectiveRect.position.x);
        const float padTopHost = MaxFloat(0.0f, uiSafe.position.y - out.effectiveRect.position.y);
        const float padRightHost = MaxFloat(0.0f, out.effectiveRect.End().x - uiSafe.End().x);
        const float padBottomHost = MaxFloat(0.0f, out.effectiveRect.End().y - uiSafe.End().y);
        out.uiDesignPadding = SafeAreaInsets{
            padTopHost / s,
            padBottomHost / s,
            padLeftHost / s,
            padRightHost / s,
        };
    } else {
        // InsetAll already constrained worldHostRect before ScaleMode; Ignore does not inset.
        out.uiSafeLogicalRect = out.effectiveRect;
        out.uiDesignPadding = SafeAreaInsets{0.0f, 0.0f, 0.0f, 0.0f};
    }

    out.uiSafeDesignRect = Rect2::FromMinMax(
        Vec2((out.uiSafeLogicalRect.position.x - out.viewportOffset.x) / s,
             (out.uiSafeLogicalRect.position.y - out.viewportOffset.y) / s),
        Vec2((out.uiSafeLogicalRect.End().x - out.viewportOffset.x) / s,
             (out.uiSafeLogicalRect.End().y - out.viewportOffset.y) / s));

    // Apply temporary occlusions ONLY to uiUnoccludedLogicalRect (never mutating permanent safeArea/uiDesignPadding).
    Rect2 unoccluded = out.uiSafeLogicalRect;
    for (uint32_t i = 0; i < out.occlusionCount; ++i) {
        if (!out.occlusions[i].rect.IsEmpty()) {
            unoccluded = TrimRectByOcclusion(unoccluded, out.occlusions[i].rect);
        }
    }
    out.uiUnoccludedLogicalRect = unoccluded;

    // Step 6: Compute framebuffer size using effectiveDpr = min(rawDpr, maxDpr) without double-multiplying DPR.
    // A host may supply raw physical dimensions or an already capped backing store.
    // Preserve actual per-axis dimensions when uncapped, and never scale a capped canvas twice.
    const auto framebufferAxis = [&](uint32_t physical, float logical) {
        const float derived = logical * out.effectiveDpr;
        if (physical == 0u || (metrics.rawDpr > out.effectiveDpr && physical == RoundToPositiveU32(derived))) {
            return derived;
        }
        return static_cast<float>(physical) * (out.effectiveDpr / metrics.rawDpr);
    };
    const float rawFbW = framebufferAxis(metrics.physicalWidth, surfW);
    const float rawFbH = framebufferAxis(metrics.physicalHeight, surfH);
    if (!IsFiniteFloat(rawFbW) || !IsFiniteFloat(rawFbH) || rawFbW > static_cast<float>(kMaxPixelExtent) ||
        rawFbH > static_cast<float>(kMaxPixelExtent)) {
        return Result<ScreenLayout>::Failure(
            MakeError(ErrorCode::InvalidArgument, "computed framebuffer size exceeds supported extent"));
    }
    const uint32_t fbW = MaxU32(1u, RoundToPositiveU32(rawFbW));
    const uint32_t fbH = MaxU32(1u, RoundToPositiveU32(rawFbH));
    out.framebufferSize = Extent2U{fbW, fbH};

    // Convert effectiveRect to framebuffer pixels via actual physical/logical ratio with unified boundary rounding.
    const float fbRatioX = static_cast<float>(fbW) / surfW;
    const float fbRatioY = static_cast<float>(fbH) / surfH;
    int32_t fbMinX = ClampI32(RoundToI32(out.effectiveRect.position.x * fbRatioX), 0, static_cast<int32_t>(fbW));
    int32_t fbMinY = ClampI32(RoundToI32(out.effectiveRect.position.y * fbRatioY), 0, static_cast<int32_t>(fbH));
    const int32_t fbMaxX = ClampI32(RoundToI32(out.effectiveRect.End().x * fbRatioX), 0, static_cast<int32_t>(fbW));
    const int32_t fbMaxY = ClampI32(RoundToI32(out.effectiveRect.End().y * fbRatioY), 0, static_cast<int32_t>(fbH));

    uint32_t fbRectW = 1u;
    if (fbMaxX > fbMinX) {
        fbRectW = static_cast<uint32_t>(fbMaxX - fbMinX);
    } else if (fbMinX >= static_cast<int32_t>(fbW)) {
        fbMinX = static_cast<int32_t>(fbW) - 1;
    }
    uint32_t fbRectH = 1u;
    if (fbMaxY > fbMinY) {
        fbRectH = static_cast<uint32_t>(fbMaxY - fbMinY);
    } else if (fbMinY >= static_cast<int32_t>(fbH)) {
        fbMinY = static_cast<int32_t>(fbH) - 1;
    }
    out.framebufferRect = PixelRect{fbMinX, fbMinY, fbRectW, fbRectH};

    // Step 7: Dynamic internal RenderTarget size (renderScale affects ONLY internal RT).
    const float rawRtW = static_cast<float>(out.framebufferRect.width) * config.renderScale;
    const float rawRtH = static_cast<float>(out.framebufferRect.height) * config.renderScale;
    if (!IsFiniteFloat(rawRtW) || !IsFiniteFloat(rawRtH) || rawRtW > static_cast<float>(kMaxPixelExtent) ||
        rawRtH > static_cast<float>(kMaxPixelExtent)) {
        return Result<ScreenLayout>::Failure(
            MakeError(ErrorCode::InvalidArgument, "computed internal RenderTarget size exceeds supported extent"));
    }
    out.internalRenderTargetSize = Extent2U{
        MaxU32(1u, RoundToPositiveU32(rawRtW)),
        MaxU32(1u, RoundToPositiveU32(rawRtH)),
    };

    out.active = true;
    out.minimized = false;
    return Result<ScreenLayout>::Success(out);
}

Result<void> ScreenAdapter::Configure(const ScreenAdapterConfig& config, const NormalizedViewport& viewport) noexcept {
    const Result<void> cfgValid = ValidateScreenAdapterConfig(config);
    if (cfgValid.IsErr()) {
        return cfgValid;
    }
    const Result<void> vpValid = ValidateNormalizedViewport(viewport);
    if (vpValid.IsErr()) {
        return vpValid;
    }
    if (m_hasMetrics) {
        SurfaceMetrics recompute = m_metrics;
        recompute.revision = 0; // Auto-bump revision on config/viewport change.
        return CommitSurface(recompute, config, viewport);
    }
    m_config = config;
    m_viewport = viewport;
    return Result<void>::Success();
}

Result<void> ScreenAdapter::UpdateConfig(const ScreenAdapterConfig& config) noexcept {
    return Configure(config, m_viewport);
}

Result<void> ScreenAdapter::SetNormalizedViewport(const NormalizedViewport& viewport) noexcept {
    return Configure(m_config, viewport);
}

Result<void> ScreenAdapter::CommitMetrics(const SurfaceMetrics& metrics) noexcept {
    return CommitSurface(metrics, m_config, m_viewport);
}

Result<void> ScreenAdapter::CommitSurface(const SurfaceMetrics& metrics, const ScreenAdapterConfig& config,
                                         const NormalizedViewport& viewport) noexcept {
    const Result<ScreenLayout> candidate = ComputeScreenLayout(metrics, config, viewport, m_layout.metricsRevision);
    if (candidate.IsErr()) {
        return Result<void>::Failure(candidate.GetError());
    }
    m_config = config;
    m_viewport = viewport;
    m_layout = candidate.Value();
    m_metrics = metrics;
    m_metrics.revision = m_layout.metricsRevision;
    m_hasMetrics = true;
    return Result<void>::Success();
}

} // namespace nova::camera
