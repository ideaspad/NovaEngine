#include "camera2d_director.hpp"

#include <cmath>
#include <cstdint>

namespace nova::camera {

namespace {

constexpr const char* kDirectorSource = "Camera2D.Director";
constexpr float kMinDeterminant = 1e-12f;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

[[nodiscard]] inline bool IsFiniteF(float value) noexcept { return std::isfinite(value); }
[[nodiscard]] inline bool IsFiniteV2(Vec2 v) noexcept { return IsFiniteF(v.x) && IsFiniteF(v.y); }

[[nodiscard]] inline constexpr float ClampF(float value, float lo, float hi) noexcept {
    return value < lo ? lo : (value > hi ? hi : value);
}

[[nodiscard]] inline constexpr float MinF(float a, float b) noexcept { return a < b ? a : b; }
[[nodiscard]] inline constexpr float MaxF(float a, float b) noexcept { return a > b ? a : b; }

[[nodiscard]] inline float LerpF(float a, float b, float t) noexcept { return a + (b - a) * t; }
[[nodiscard]] inline Vec2 LerpV2(Vec2 a, Vec2 b, float t) noexcept { return a + (b - a) * t; }

// Shortest-arc angle interpolation in radians (e.g., 170 deg -> -170 deg goes through 180 deg).
[[nodiscard]] inline float LerpShortestAngle(float a, float b, float t) noexcept {
    float diff = std::fmod(b - a, kTwoPi);
    if (diff > kPi) {
        diff -= kTwoPi;
    } else if (diff < -kPi) {
        diff += kTwoPi;
    }
    return a + diff * t;
}

[[nodiscard]] inline Error MakeError(ErrorCode code, const char* message) noexcept {
    return Error{code, StringView(kDirectorSource), StringView(message), 0};
}

[[nodiscard]] inline uint64_t HashMix64(uint64_t h, uint64_t v) noexcept {
    h ^= v + UINT64_C(0x9E3779B97F4A7C15) + (h << 6u) + (h >> 2u);
    return h;
}

[[nodiscard]] Camera2DState BlendStates(const Camera2DState& src, const Camera2DState& dst, float weight) noexcept {
    Camera2DState out = dst;
    const float w = ClampF(weight, 0.0f, 1.0f);
    out.position = LerpV2(src.position, dst.position, w);
    out.rotation = LerpShortestAngle(src.rotation, dst.rotation, w);
    out.zoom = LerpF(src.zoom, dst.zoom, w);
    return out;
}

[[nodiscard]] ScreenLayout MakeRenderTextureLayout(Extent2U extent, uint64_t revision) noexcept {
    ScreenLayout layout{};
    layout.metricsRevision = revision;
    layout.active = (extent.width > 0u && extent.height > 0u);
    layout.minimized = !layout.active;
    layout.scaleMode = ScaleMode::Letterbox;
    layout.safePolicy = SafeAreaPolicy::Ignore;
    layout.rawDpr = 1.0f;
    layout.effectiveDpr = 1.0f;
    layout.scaleFactor = 1.0f;
    layout.renderScale = 1.0f;
    const float fw = static_cast<float>(extent.width);
    const float fh = static_cast<float>(extent.height);
    layout.surfaceLogicalSize = Vec2(fw, fh);
    layout.framebufferSize = extent;
    layout.normalizedViewportLogical = Rect2(Vec2(0.0f, 0.0f), Vec2(fw, fh));
    layout.safeAreaLogical = layout.normalizedViewportLogical;
    layout.worldHostRect = layout.normalizedViewportLogical;
    layout.effectiveRect = layout.normalizedViewportLogical;
    layout.viewportOffset = Vec2(0.0f, 0.0f);
    layout.logicalCanvasSize = Vec2(fw, fh);
    layout.uiSafeLogicalRect = layout.normalizedViewportLogical;
    layout.uiSafeDesignRect = layout.normalizedViewportLogical;
    layout.uiUnoccludedLogicalRect = layout.normalizedViewportLogical;
    layout.framebufferRect = PixelRect{0, 0, extent.width, extent.height};
    layout.internalRenderTargetSize = extent;
    return layout;
}

void RecordId(FixedArray<uint64_t, FramingClipDiagnostic::kMaxRecordedMembers>& arr, uint32_t& count,
              uint64_t id) noexcept {
    for (uint32_t i = 0; i < count; ++i) {
        if (arr[i] == id) {
            return;
        }
    }
    if (count < FramingClipDiagnostic::kMaxRecordedMembers) {
        arr[count++] = id;
    }
}

} // namespace

float EvaluateCameraEaseCurve(CameraEaseCurve curve, float t) noexcept {
    if (!IsFiniteF(t)) {
        return 0.0f;
    }
    const float u = ClampF(t, 0.0f, 1.0f);
    switch (curve) {
        case CameraEaseCurve::Linear: return u;
        case CameraEaseCurve::SmoothStep: return u * u * (3.0f - 2.0f * u);
        case CameraEaseCurve::EaseInQuad: return u * u;
        case CameraEaseCurve::EaseOutQuad: {
            const float inv = 1.0f - u;
            return 1.0f - inv * inv;
        }
        case CameraEaseCurve::EaseInOutQuad: {
            if (u < 0.5f) {
                return 2.0f * u * u;
            }
            const float inv = -2.0f * u + 2.0f;
            return 1.0f - (inv * inv) * 0.5f;
        }
        case CameraEaseCurve::EaseInOutCubic: {
            if (u < 0.5f) {
                return 4.0f * u * u * u;
            }
            const float inv = -2.0f * u + 2.0f;
            return 1.0f - (inv * inv * inv) * 0.5f;
        }
    }
    return u;
}

Result<void> ValidateViewportOutputDecl(const ViewportOutputDecl& decl) noexcept {
    if (decl.schemaVersion != ViewportOutputDecl::kCurrentSchemaVersion) {
        return Result<void>::Failure(MakeError(ErrorCode::VersionMismatch, "viewport output schemaVersion mismatch"));
    }
    if (decl.viewportId == 0u) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "viewportId must be non-zero"));
    }
    if (decl.enabled && decl.visibleLayerMask == 0u) {
        return Result<void>::Failure(
            MakeError(ErrorCode::InvalidArgument, "enabled viewport must declare non-zero visibleLayerMask"));
    }
    if (decl.outputKind == ViewportOutputKind::Surface) {
        const Result<void> cfgValid = ValidateScreenAdapterConfig(decl.adapterConfig);
        if (cfgValid.IsErr()) {
            return cfgValid;
        }
        const Result<void> vpValid = ValidateNormalizedViewport(decl.normalizedViewport);
        if (vpValid.IsErr()) {
            return vpValid;
        }
        return Result<void>::Success();
    }
    if (decl.outputKind == ViewportOutputKind::RenderTexture) {
        if (!decl.renderTarget.IsValid()) {
            return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "RenderTexture viewport requires valid target ref and positive size"));
        }
        return Result<void>::Success();
    }
    return Result<void>::Failure(
        MakeError(ErrorCode::InvalidArgument, "viewport outputKind must be explicitly Surface or RenderTexture"));
}

Result<void> ValidateTargetGroupConfig(const TargetGroupConfig& config) noexcept {
    if (!IsFiniteF(config.paddingX) || !IsFiniteF(config.paddingY) || !IsFiniteF(config.minZoom) ||
        !IsFiniteF(config.maxZoom) || !IsFiniteF(config.defaultZoom)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "target group config has non-finite values"));
    }
    if (config.paddingX < 0.0f || config.paddingY < 0.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "target group padding must be >= 0"));
    }
    if (!(config.minZoom > 0.0f) || !(config.maxZoom >= config.minZoom)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "target group zoom bounds invalid"));
    }
    if (!(config.defaultZoom > 0.0f)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "target group defaultZoom must be positive"));
    }
    return Result<void>::Success();
}

Result<void> ValidateVirtualCamera2DDesc(const VirtualCamera2DDesc& desc) noexcept {
    if (desc.cameraId == 0u) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "virtual cameraId must be non-zero"));
    }
    const Result<void> stateValid = ValidateCamera2DState(desc.initialState);
    if (stateValid.IsErr()) {
        return stateValid;
    }
    if (!IsFiniteV2(desc.targetAnchorOffset)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "targetAnchorOffset must be finite"));
    }
    switch (desc.followMode) {
        case CameraFollowMode::Static: return Result<void>::Success();
        case CameraFollowMode::SingleTarget: return ValidateFollow2DConfig(desc.followConfig);
        case CameraFollowMode::TargetGroup: {
            const Result<void> fValid = ValidateFollow2DConfig(desc.followConfig);
            if (fValid.IsErr()) {
                return fValid;
            }
            return ValidateTargetGroupConfig(desc.targetGroupConfig);
        }
    }
    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid CameraFollowMode"));
}

Result<void> ValidateCameraBlendConfig(const CameraBlendConfig& config) noexcept {
    if (!IsFiniteF(config.durationSeconds) || config.durationSeconds < 0.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "blend durationSeconds must be finite and >= 0"));
    }
    return Result<void>::Success();
}

Result<TargetGroupFrameResult> SolveTargetGroupFraming(Span<const TargetGroupMember> members,
                                                       const TargetGroupConfig& config, Vec2 designCanvasSize,
                                                       float cameraRotation, Vec2 fallbackCenter,
                                                       float fallbackZoom) noexcept {
    const Result<void> cfgValid = ValidateTargetGroupConfig(config);
    if (cfgValid.IsErr()) {
        return Result<TargetGroupFrameResult>::Failure(cfgValid.GetError());
    }
    if (!IsFiniteV2(designCanvasSize) || !(designCanvasSize.x > 0.0f) || !(designCanvasSize.y > 0.0f) ||
        !IsFiniteF(cameraRotation) || !IsFiniteV2(fallbackCenter) || !IsFiniteF(fallbackZoom) || !(fallbackZoom > 0.0f)) {
        return Result<TargetGroupFrameResult>::Failure(
            MakeError(ErrorCode::InvalidArgument, "invalid canvas size, rotation, or fallback pose for target group"));
    }

    TargetGroupFrameResult out{};
    double weightSum = 0.0;
    double weightedPosX = 0.0;
    double weightedPosY = 0.0;
    double weightedVelX = 0.0;
    double weightedVelY = 0.0;
    uint64_t memberHash = UINT64_C(0xCBF29CE484222325);
    uint32_t activeCount = 0u;

    for (size_t i = 0; i < members.Size(); ++i) {
        const TargetGroupMember& m = members[i];
        const bool coordsValid = IsFiniteV2(m.worldPosition) && IsFiniteV2(m.worldVelocity) && IsFiniteF(m.radius) &&
                                 m.radius >= 0.0f && IsFiniteF(m.weight) && m.weight >= 0.0f;
        if (!m.enabled || !coordsValid) {
            RecordId(out.diagnostic.excludedMemberIds, out.diagnostic.excludedCount, m.memberId);
            continue;
        }
        if (m.weight == 0.0f) {
            continue;
        }
        const double w = static_cast<double>(m.weight);
        weightSum += w;
        weightedPosX += w * static_cast<double>(m.worldPosition.x);
        weightedPosY += w * static_cast<double>(m.worldPosition.y);
        weightedVelX += w * static_cast<double>(m.worldVelocity.x);
        weightedVelY += w * static_cast<double>(m.worldVelocity.y);
        memberHash = HashMix64(memberHash, m.memberId != 0u ? m.memberId : static_cast<uint64_t>(i + 1u));
        ++activeCount;
    }

    out.activeMemberCount = activeCount;
    out.membershipHash = memberHash;

    if (activeCount == 0u || !(weightSum > 0.0)) {
        out.center = fallbackCenter;
        out.velocity = Vec2{};
        out.zoom = ClampF(fallbackZoom, config.minZoom, config.maxZoom);
        return Result<TargetGroupFrameResult>::Success(out);
    }

    const double cx = weightedPosX / weightSum;
    const double cy = weightedPosY / weightSum;
    const double vx = weightedVelX / weightSum;
    const double vy = weightedVelY / weightSum;
    if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(vx) || !std::isfinite(vy)) {
        return Result<TargetGroupFrameResult>::Failure(MakeError(ErrorCode::Overflow, "target group weighted center overflow"));
    }

    const double cosR = std::cos(static_cast<double>(cameraRotation));
    const double sinR = std::sin(static_cast<double>(cameraRotation));

    double maxLocalX = 0.0;
    double maxLocalY = 0.0;
    for (size_t i = 0; i < members.Size(); ++i) {
        const TargetGroupMember& m = members[i];
        if (!m.enabled || !IsFiniteV2(m.worldPosition) || !IsFiniteF(m.radius) || m.radius < 0.0f ||
            !IsFiniteF(m.weight) || !(m.weight > 0.0f)) {
            continue;
        }
        const double dx = static_cast<double>(m.worldPosition.x) - cx;
        const double dy = static_cast<double>(m.worldPosition.y) - cy;
        const double projX = std::fabs(dx * cosR + dy * sinR) + static_cast<double>(m.radius);
        const double projY = std::fabs(-dx * sinR + dy * cosR) + static_cast<double>(m.radius);
        if (projX > maxLocalX) maxLocalX = projX;
        if (projY > maxLocalY) maxLocalY = projY;
    }

    const double hx = (maxLocalX > 0.0 || config.paddingX > 0.0f) ? (maxLocalX + static_cast<double>(config.paddingX)) : 0.0;
    const double hy = (maxLocalY > 0.0 || config.paddingY > 0.0f) ? (maxLocalY + static_cast<double>(config.paddingY)) : 0.0;

    bool hasZoomCandidate = false;
    double rawZoom = static_cast<double>(config.defaultZoom);
    if (hx > 0.0) {
        const double zx = static_cast<double>(designCanvasSize.x) / (2.0 * hx);
        rawZoom = zx;
        hasZoomCandidate = true;
    }
    if (hy > 0.0) {
        const double zy = static_cast<double>(designCanvasSize.y) / (2.0 * hy);
        rawZoom = hasZoomCandidate ? (zy < rawZoom ? zy : rawZoom) : zy;
        hasZoomCandidate = true;
    }
    if (!std::isfinite(rawZoom) || !(rawZoom > 0.0)) {
        rawZoom = static_cast<double>(config.defaultZoom);
    }

    const float clampedZoom = ClampF(static_cast<float>(rawZoom), config.minZoom, config.maxZoom);
    if (rawZoom < static_cast<double>(config.minZoom) - 1e-6) {
        const double visibleHalfX = static_cast<double>(designCanvasSize.x) / (2.0 * static_cast<double>(clampedZoom));
        const double visibleHalfY = static_cast<double>(designCanvasSize.y) / (2.0 * static_cast<double>(clampedZoom));
        out.diagnostic.clipped = true;
        out.diagnostic.reason = FramingClipReason::MinZoomReached;
        out.diagnostic.clippedX = (hx > visibleHalfX + 1e-5);
        out.diagnostic.clippedY = (hy > visibleHalfY + 1e-5);
        for (size_t i = 0; i < members.Size(); ++i) {
            const TargetGroupMember& m = members[i];
            if (!m.enabled || !IsFiniteV2(m.worldPosition) || !IsFiniteF(m.radius) || m.radius < 0.0f ||
                !IsFiniteF(m.weight) || !(m.weight > 0.0f)) {
                continue;
            }
            const double dx = static_cast<double>(m.worldPosition.x) - cx;
            const double dy = static_cast<double>(m.worldPosition.y) - cy;
            const double projX = std::fabs(dx * cosR + dy * sinR) + static_cast<double>(m.radius);
            const double projY = std::fabs(-dx * sinR + dy * cosR) + static_cast<double>(m.radius);
            if (projX > visibleHalfX + 1e-4 || projY > visibleHalfY + 1e-4) {
                RecordId(out.diagnostic.outOfFrameMemberIds, out.diagnostic.outOfFrameCount, m.memberId);
            }
        }
    }

    out.center = Vec2(static_cast<float>(cx), static_cast<float>(cy));
    out.velocity = Vec2(static_cast<float>(vx), static_cast<float>(vy));
    out.zoom = clampedZoom;
    out.halfExtents = Vec2(static_cast<float>(hx), static_cast<float>(hy));
    return Result<TargetGroupFrameResult>::Success(out);
}

Result<void> VerifyAndRefineTargetGroupCoverage(Span<const TargetGroupMember> members, const TargetGroupConfig& config,
                                                Vec2 designCanvasSize, const Camera2DState& currentState,
                                                Camera2DState& outRefinedState,
                                                FramingClipDiagnostic& outDiagnostic) noexcept {
    const Result<void> cfgValid = ValidateTargetGroupConfig(config);
    if (cfgValid.IsErr()) {
        return cfgValid;
    }
    const Result<void> stateValid = ValidateCamera2DState(currentState);
    if (stateValid.IsErr()) {
        return stateValid;
    }
    if (!IsFiniteV2(designCanvasSize) || !(designCanvasSize.x > 0.0f) || !(designCanvasSize.y > 0.0f)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "designCanvasSize must be positive finite"));
    }

    outRefinedState = currentState;
    outDiagnostic = FramingClipDiagnostic{};

    // First apply bounds clamp to currentState if enabled.
    bool boundsShifted = false;
    if (outRefinedState.clampToBounds && !outRefinedState.worldBounds.IsEmpty()) {
        const Vec2 clamped = ClampCameraPositionToBounds(outRefinedState.position, outRefinedState.rotation,
                                                         outRefinedState.zoom, designCanvasSize,
                                                         outRefinedState.worldBounds);
        boundsShifted = !clamped.ApproxEquals(outRefinedState.position, 1e-4f);
        outRefinedState.position = clamped;
    }

    const double cosR = std::cos(static_cast<double>(outRefinedState.rotation));
    const double sinR = std::sin(static_cast<double>(outRefinedState.rotation));

    auto measureMaxProj = [&](Vec2 center, double& outMaxX, double& outMaxY) {
        outMaxX = 0.0;
        outMaxY = 0.0;
        for (size_t i = 0; i < members.Size(); ++i) {
            const TargetGroupMember& m = members[i];
            if (!m.enabled || !IsFiniteV2(m.worldPosition) || !IsFiniteF(m.radius) || m.radius < 0.0f ||
                !IsFiniteF(m.weight) || !(m.weight > 0.0f)) {
                continue;
            }
            const double dx = static_cast<double>(m.worldPosition.x) - static_cast<double>(center.x);
            const double dy = static_cast<double>(m.worldPosition.y) - static_cast<double>(center.y);
            const double px = std::fabs(dx * cosR + dy * sinR) + static_cast<double>(m.radius);
            const double py = std::fabs(-dx * sinR + dy * cosR) + static_cast<double>(m.radius);
            if (px > outMaxX) outMaxX = px;
            if (py > outMaxY) outMaxY = py;
        }
    };

    double maxX = 0.0;
    double maxY = 0.0;
    measureMaxProj(outRefinedState.position, maxX, maxY);

    const double hx = (maxX > 0.0 || config.paddingX > 0.0f) ? (maxX + static_cast<double>(config.paddingX)) : 0.0;
    const double hy = (maxY > 0.0 || config.paddingY > 0.0f) ? (maxY + static_cast<double>(config.paddingY)) : 0.0;

    // Shrink zoom at most once if members extend outside the current view (camera-target.md §2.2).
    double requiredZoom = static_cast<double>(outRefinedState.zoom);
    if (hx > 0.0) {
        const double zx = static_cast<double>(designCanvasSize.x) / (2.0 * hx);
        if (zx < requiredZoom) requiredZoom = zx;
    }
    if (hy > 0.0) {
        const double zy = static_cast<double>(designCanvasSize.y) / (2.0 * hy);
        if (zy < requiredZoom) requiredZoom = zy;
    }

    const bool hitMinZoom = (requiredZoom < static_cast<double>(config.minZoom) - 1e-6);
    const float nextZoom = ClampF(static_cast<float>(requiredZoom), config.minZoom, outRefinedState.zoom);
    if (nextZoom < outRefinedState.zoom) {
        outRefinedState.zoom = nextZoom;
        if (outRefinedState.clampToBounds && !outRefinedState.worldBounds.IsEmpty()) {
            const Vec2 reclamped = ClampCameraPositionToBounds(outRefinedState.position, outRefinedState.rotation,
                                                               outRefinedState.zoom, designCanvasSize,
                                                               outRefinedState.worldBounds);
            if (!reclamped.ApproxEquals(outRefinedState.position, 1e-4f)) {
                boundsShifted = true;
            }
            outRefinedState.position = reclamped;
        }
    }

    // Final corner/member coverage check with no further iteration.
    const double visHalfX = static_cast<double>(designCanvasSize.x) / (2.0 * static_cast<double>(outRefinedState.zoom));
    const double visHalfY = static_cast<double>(designCanvasSize.y) / (2.0 * static_cast<double>(outRefinedState.zoom));
    for (size_t i = 0; i < members.Size(); ++i) {
        const TargetGroupMember& m = members[i];
        if (!m.enabled || !IsFiniteV2(m.worldPosition) || !IsFiniteF(m.radius) || m.radius < 0.0f ||
            !IsFiniteF(m.weight) || !(m.weight > 0.0f)) {
            if (!m.enabled || !IsFiniteV2(m.worldPosition) || !IsFiniteF(m.radius) || m.radius < 0.0f ||
                !IsFiniteF(m.weight) || m.weight < 0.0f) {
                RecordId(outDiagnostic.excludedMemberIds, outDiagnostic.excludedCount, m.memberId);
            }
            continue;
        }
        const double dx = static_cast<double>(m.worldPosition.x) - static_cast<double>(outRefinedState.position.x);
        const double dy = static_cast<double>(m.worldPosition.y) - static_cast<double>(outRefinedState.position.y);
        const double px = std::fabs(dx * cosR + dy * sinR) + static_cast<double>(m.radius);
        const double py = std::fabs(-dx * sinR + dy * cosR) + static_cast<double>(m.radius);
        const bool outX = (px > visHalfX + 1e-4);
        const bool outY = (py > visHalfY + 1e-4);
        if (outX || outY) {
            outDiagnostic.clipped = true;
            outDiagnostic.clippedX = outDiagnostic.clippedX || outX;
            outDiagnostic.clippedY = outDiagnostic.clippedY || outY;
            RecordId(outDiagnostic.outOfFrameMemberIds, outDiagnostic.outOfFrameCount, m.memberId);
        }
    }

    if (outDiagnostic.clipped) {
        if (hitMinZoom && boundsShifted) {
            outDiagnostic.reason = FramingClipReason::Both;
        } else if (hitMinZoom) {
            outDiagnostic.reason = FramingClipReason::MinZoomReached;
        } else {
            outDiagnostic.reason = FramingClipReason::WorldBoundsConstrained;
        }
    }
    return Result<void>::Success();
}

Result<ViewProj2D> BuildRenderTextureViewProj2D(Extent2U textureExtent, const Camera2DState& state,
                                                bool applyVisualPixelSnap) noexcept {
    if (textureExtent.width == 0u || textureExtent.height == 0u) {
        return Result<ViewProj2D>::Failure(
            MakeError(ErrorCode::InvalidArgument, "RenderTexture extent must be strictly positive"));
    }
    const ScreenLayout rtLayout = MakeRenderTextureLayout(textureExtent, 1u);
    return BuildViewProj2D(rtLayout, state, applyVisualPixelSnap);
}

Result<EmbeddedTextureHitResult> TransformEmbeddedTextureHitToWorld(const EmbeddedTextureHitBox& box,
                                                                    const ViewProj2D& sourceVisualViewProj,
                                                                    Vec2 pointerPos, float hostDpr,
                                                                    bool pointerIsPhysicalPixels,
                                                                    uint64_t actualTargetContentVersion,
                                                                    uint64_t actualBoxRevision) noexcept {
    if (!IsFiniteV2(pointerPos) || !IsFiniteF(hostDpr) || !(hostDpr > 0.0f)) {
        return Result<EmbeddedTextureHitResult>::Failure(
            MakeError(ErrorCode::InvalidArgument, "pointerPos and hostDpr must be finite and valid"));
    }
    if (box.expectedTargetContentVersion != 0u && actualTargetContentVersion != box.expectedTargetContentVersion) {
        return Result<EmbeddedTextureHitResult>::Failure(
            MakeError(ErrorCode::VersionMismatch, "embedded texture contentVersion mismatch"));
    }
    if (box.expectedBoxRevision != 0u && actualBoxRevision != box.expectedBoxRevision) {
        return Result<EmbeddedTextureHitResult>::Failure(
            MakeError(ErrorCode::VersionMismatch, "embedded texture layout boxRevision mismatch"));
    }
    if (box.sourceTextureSize.width == 0u || box.sourceTextureSize.height == 0u || box.contentBoxLogical.IsEmpty() ||
        !box.contentBoxLogical.IsFinite() || box.displayUvRect.IsEmpty() || !box.displayUvRect.IsFinite()) {
        return Result<EmbeddedTextureHitResult>::Failure(
            MakeError(ErrorCode::InvalidArgument, "embedded texture box or UV rect is invalid"));
    }
    if (!sourceVisualViewProj.valid) {
        return Result<EmbeddedTextureHitResult>::Failure(
            MakeError(ErrorCode::SingularMatrix, "source camera visual ViewProj2D is invalid"));
    }
    const float invDet = sourceVisualViewProj.screenToWorld.Determinant();
    if (!IsFiniteF(invDet) || !(AbsFloat(invDet) > kMinDeterminant)) {
        return Result<EmbeddedTextureHitResult>::Failure(
            MakeError(ErrorCode::SingularMatrix, "source camera inverse matrix is singular"));
    }

    EmbeddedTextureHitResult out{};
    if (box.decorativeOnly) {
        out.hit = false;
        out.rejectReason = ErrorCode::InvalidState;
        return Result<EmbeddedTextureHitResult>::Success(out);
    }

    // Divide by host DPR at most once when caller passed physical host coordinates.
    const Vec2 hostLogical = pointerIsPhysicalPixels ? Vec2(pointerPos.x / hostDpr, pointerPos.y / hostDpr) : pointerPos;
    if (!IsFiniteV2(hostLogical)) {
        return Result<EmbeddedTextureHitResult>::Failure(MakeError(ErrorCode::InvalidArgument, "non-finite logical pointer"));
    }

    // Inverse ancestor UI transform.
    Transform2D invBoxTransform{};
    if (!box.boxToHostTransform.TryInverse(invBoxTransform)) {
        return Result<EmbeddedTextureHitResult>::Failure(
            MakeError(ErrorCode::SingularMatrix, "embedded texture box transform is singular"));
    }
    const Vec2 localPoint = invBoxTransform.Apply(hostLogical);
    if (!IsFiniteV2(localPoint)) {
        return Result<EmbeddedTextureHitResult>::Failure(MakeError(ErrorCode::SingularMatrix, "non-finite local hit point"));
    }

    // Reject if outside ancestor clip rect (half-open).
    if (box.hasClipRect) {
        if (!box.clipRectLogical.HasPoint(localPoint)) {
            out.hit = false;
            out.rejectReason = ErrorCode::InvalidArgument;
            return Result<EmbeddedTextureHitResult>::Success(out);
        }
    }

    // Compute active image display rect inside contentBoxLogical (excluding letterbox padding).
    Rect2 activeRect = box.contentBoxLogical;
    if (box.preserveAspectFit) {
        const float srcW = static_cast<float>(box.sourceTextureSize.width) * box.displayUvRect.size.x;
        const float srcH = static_cast<float>(box.sourceTextureSize.height) * box.displayUvRect.size.y;
        if (!(srcW > 0.0f) || !(srcH > 0.0f)) {
            return Result<EmbeddedTextureHitResult>::Failure(
                MakeError(ErrorCode::InvalidArgument, "degenerate aspect-fit source size"));
        }
        const float scaleX = box.contentBoxLogical.size.x / srcW;
        const float scaleY = box.contentBoxLogical.size.y / srcH;
        const float fitScale = MinF(scaleX, scaleY);
        const float fitW = srcW * fitScale;
        const float fitH = srcH * fitScale;
        const float padX = MaxF(0.0f, (box.contentBoxLogical.size.x - fitW) * 0.5f);
        const float padY = MaxF(0.0f, (box.contentBoxLogical.size.y - fitH) * 0.5f);
        activeRect = Rect2(Vec2(box.contentBoxLogical.position.x + padX, box.contentBoxLogical.position.y + padY),
                           Vec2(fitW, fitH));
    }

    // Half-open containment check: right/bottom boundary rejected.
    if (!activeRect.HasPoint(localPoint)) {
        out.hit = false;
        out.rejectReason = ErrorCode::InvalidArgument;
        return Result<EmbeddedTextureHitResult>::Success(out);
    }

    const float uLocal = (localPoint.x - activeRect.position.x) / activeRect.size.x;
    const float vLocal = (localPoint.y - activeRect.position.y) / activeRect.size.y;
    const float uTex = box.displayUvRect.position.x + uLocal * box.displayUvRect.size.x;
    const float vTex = box.displayUvRect.position.y + vLocal * box.displayUvRect.size.y;

    const Vec2 texPixel(uTex * static_cast<float>(box.sourceTextureSize.width),
                        vTex * static_cast<float>(box.sourceTextureSize.height));
    const Vec2 worldPos = sourceVisualViewProj.screenToWorld.ApplyPoint(texPixel);
    if (!IsFiniteV2(worldPos)) {
        return Result<EmbeddedTextureHitResult>::Failure(
            MakeError(ErrorCode::SingularMatrix, "embedded texture inverse world projection overflow"));
    }

    out.hit = true;
    out.normalizedUv = Vec2(uTex, vTex);
    out.sourceTexturePixelPos = texPixel;
    out.worldPos = worldPos;
    out.rejectReason = ErrorCode::Ok;
    return Result<EmbeddedTextureHitResult>::Success(out);
}

// ---- Camera2DDirector -------------------------------------------------------

Camera2DDirector::ViewportEntry* Camera2DDirector::FindViewport(uint16_t viewportId) noexcept {
    for (size_t i = 0; i < kMaxViewports; ++i) {
        if (m_viewports[i].occupied && m_viewports[i].decl.viewportId == viewportId) {
            return &m_viewports[i];
        }
    }
    return nullptr;
}

const Camera2DDirector::ViewportEntry* Camera2DDirector::FindViewport(uint16_t viewportId) const noexcept {
    for (size_t i = 0; i < kMaxViewports; ++i) {
        if (m_viewports[i].occupied && m_viewports[i].decl.viewportId == viewportId) {
            return &m_viewports[i];
        }
    }
    return nullptr;
}

Camera2DDirector::VirtualCameraSlot* Camera2DDirector::FindCamera(ViewportEntry& vp, uint32_t cameraId) noexcept {
    for (size_t i = 0; i < kMaxCamerasPerViewport; ++i) {
        if (vp.cameras[i].occupied && vp.cameras[i].desc.cameraId == cameraId) {
            return &vp.cameras[i];
        }
    }
    return nullptr;
}

const Camera2DDirector::VirtualCameraSlot* Camera2DDirector::FindCamera(const ViewportEntry& vp,
                                                                        uint32_t cameraId) noexcept {
    for (size_t i = 0; i < kMaxCamerasPerViewport; ++i) {
        if (vp.cameras[i].occupied && vp.cameras[i].desc.cameraId == cameraId) {
            return &vp.cameras[i];
        }
    }
    return nullptr;
}

Camera2DDirector::VirtualCameraSlot* Camera2DDirector::SelectBestCamera(ViewportEntry& vp) noexcept {
    VirtualCameraSlot* best = nullptr;
    for (size_t i = 0; i < kMaxCamerasPerViewport; ++i) {
        VirtualCameraSlot& slot = vp.cameras[i];
        if (!slot.occupied || !slot.desc.enabled) {
            continue;
        }
        // camera-target.md §2.1: priority DESC, stable cameraId ASC.
        if (best == nullptr || slot.desc.priority > best->desc.priority ||
            (slot.desc.priority == best->desc.priority && slot.desc.cameraId < best->desc.cameraId)) {
            best = &slot;
        }
    }
    return best;
}

const ScreenLayout& Camera2DDirector::ActiveLayout(const ViewportEntry& vp) noexcept {
    return (vp.decl.outputKind == ViewportOutputKind::RenderTexture) ? vp.rtLayout : vp.adapter.Layout();
}

void Camera2DDirector::HandleActiveCameraChange(ViewportEntry& vp, uint32_t previousCameraId,
                                                const CameraBlendConfig& blend) noexcept {
    VirtualCameraSlot* best = SelectBestCamera(vp);
    if (best == nullptr) {
        vp.hasActiveCamera = false;
        vp.activeCameraId = 0u;
        vp.blend.active = false;
        return;
    }
    const uint32_t newId = best->desc.cameraId;
    const bool hadPrevious = (previousCameraId != 0u);
    vp.hasActiveCamera = true;
    vp.activeCameraId = newId;

    if (hadPrevious && newId != previousCameraId && blend.durationSeconds > 0.0f) {
        // Freeze the current already-blended, unshaken, unsnapped pose so interruptible
        // transitions start smoothly even if the previous virtual camera is destroyed!
        Camera2DState frozenSource = best->currentFixedState;
        if (vp.hasBlendedPose) {
            frozenSource = vp.lastBlendedUnshakenPose;
        } else {
            const VirtualCameraSlot* prevSlot = FindCamera(vp, previousCameraId);
            if (prevSlot != nullptr) {
                frozenSource = prevSlot->currentFixedState;
            }
        }
        vp.blend.active = true;
        vp.blend.frozenSource = frozenSource;
        vp.blend.elapsedSeconds = 0.0f;
        vp.blend.durationSeconds = blend.durationSeconds;
        vp.blend.curve = blend.curve;
    } else if (!hadPrevious || newId != previousCameraId) {
        // Zero duration cuts immediately to the newly active camera.
        vp.blend.active = false;
        vp.blend.elapsedSeconds = 0.0f;
        vp.blend.durationSeconds = 0.0f;
        vp.lastBlendedUnshakenPose = best->currentFixedState;
        vp.hasBlendedPose = true;
    }
}

Result<void> Camera2DDirector::PublishViewportSnapshot(ViewportEntry& vp, float visualAlpha,
                                                       bool bumpGeneration) noexcept {
    if (bumpGeneration && vp.cameraGeneration == UINT64_MAX) {
        return Result<void>::Failure(MakeError(ErrorCode::Overflow, "camera generation exhausted"));
    }

    const uint8_t nextBuf = static_cast<uint8_t>(1u - vp.publishedIndex);
    DirectorViewportSnapshot candidate{};
    candidate.outputKind = vp.decl.outputKind;
    candidate.renderTarget = vp.decl.renderTarget;
    candidate.visibleLayerMask = vp.decl.visibleLayerMask;
    candidate.outputOrder = vp.decl.outputOrder;
    candidate.viewportEnabled = vp.decl.enabled;
    candidate.activeCameraId = vp.activeCameraId;
    candidate.presentationStepSeq = vp.lastPresentationStepSeq;

    const ScreenLayout& layout = ActiveLayout(vp);
    candidate.camera.viewportId = vp.decl.viewportId;
    candidate.camera.layout = layout;
    candidate.camera.metricsRevision = layout.metricsRevision;
    candidate.camera.cameraGeneration = bumpGeneration ? (vp.cameraGeneration + 1u) : vp.cameraGeneration;
    candidate.camera.tickIndex = vp.tickIndex;
    candidate.camera.interpolationAlpha = ClampF(visualAlpha, 0.0f, 1.0f);
    candidate.camera.shake = vp.shakeController.CurrentShake();

    const VirtualCameraSlot* activeCam = vp.hasActiveCamera ? FindCamera(vp, vp.activeCameraId) : nullptr;
    if (!vp.decl.enabled || activeCam == nullptr || !layout.active || layout.minimized) {
        candidate.camera.valid = false;
        candidate.blendActive = false;
        candidate.blendWeight = 1.0f;
        vp.buffers[nextBuf] = candidate;
        vp.publishedIndex = nextBuf;
        vp.cameraGeneration = candidate.camera.cameraGeneration;
        vp.lastVisualAlpha = candidate.camera.interpolationAlpha;
        return Result<void>::Success();
    }

    candidate.framingDiagnostic = activeCam->lastDiagnostic;

    // 1. Authoritative FixedTick state (never mutated by shake or pixel snap).
    Camera2DState fixedEffective = activeCam->currentFixedState;
    if (fixedEffective.clampToBounds && !fixedEffective.worldBounds.IsEmpty()) {
        fixedEffective.position = ClampCameraPositionToBounds(fixedEffective.position, fixedEffective.rotation,
                                                              fixedEffective.zoom, layout.logicalCanvasSize,
                                                              fixedEffective.worldBounds);
    }
    candidate.camera.fixedState = fixedEffective;

    // 2. Interpolated visual pose + interruptible blend (unshaken, unsnapped).
    Camera2DState interpTarget =
        activeCam->hasHistory
            ? BlendStates(activeCam->previousFixedState, activeCam->currentFixedState, candidate.camera.interpolationAlpha)
            : activeCam->currentFixedState;

    Camera2DState blendedUnshaken = interpTarget;
    if (vp.blend.active && vp.blend.durationSeconds > 0.0f) {
        const float rawT = ClampF(vp.blend.elapsedSeconds / vp.blend.durationSeconds, 0.0f, 1.0f);
        const float weight = EvaluateCameraEaseCurve(vp.blend.curve, rawT);
        blendedUnshaken = BlendStates(vp.blend.frozenSource, interpTarget, weight);
        candidate.blendActive = (rawT < 1.0f);
        candidate.blendWeight = weight;
    } else {
        candidate.blendActive = false;
        candidate.blendWeight = 1.0f;
    }
    vp.lastBlendedUnshakenPose = blendedUnshaken;
    vp.hasBlendedPose = true;

    // 3. Apply visual-only shake offset & rotation, then clamp at shaken angle (camera-target.md §2.3),
    //    then pixel-snap inside visual matrix only (never mutating authoritative fixed state).
    Camera2DState visualShaken = blendedUnshaken;
    visualShaken.position = blendedUnshaken.position + candidate.camera.shake.offset;
    visualShaken.rotation = blendedUnshaken.rotation + candidate.camera.shake.rotationRadians;
    if (visualShaken.clampToBounds && !visualShaken.worldBounds.IsEmpty()) {
        visualShaken.position = ClampCameraPositionToBounds(visualShaken.position, visualShaken.rotation,
                                                            visualShaken.zoom, layout.logicalCanvasSize,
                                                            visualShaken.worldBounds);
    }
    candidate.camera.visualState = visualShaken;

    Camera2DState visualForMatrix = visualShaken;
    visualForMatrix.clampToBounds = false;

    const Result<ViewProj2D> fixedVp = BuildViewProj2D(layout, candidate.camera.fixedState, false);
    if (fixedVp.IsErr()) {
        return Result<void>::Failure(fixedVp.GetError());
    }
    const Result<ViewProj2D> visualVp = BuildViewProj2D(layout, visualForMatrix, true);
    if (visualVp.IsErr()) {
        return Result<void>::Failure(visualVp.GetError());
    }
    candidate.camera.fixedViewProj = fixedVp.Value();
    candidate.camera.visualViewProj = visualVp.Value();
    candidate.camera.valid = true;

    vp.buffers[nextBuf] = candidate;
    vp.publishedIndex = nextBuf;
    vp.cameraGeneration = candidate.camera.cameraGeneration;
    vp.lastVisualAlpha = candidate.camera.interpolationAlpha;
    return Result<void>::Success();
}

Result<void> Camera2DDirector::RegisterViewport(const ViewportOutputDecl& decl) noexcept {
    const Result<void> valid = ValidateViewportOutputDecl(decl);
    if (valid.IsErr()) {
        return valid;
    }
    if (FindViewport(decl.viewportId) != nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::AlreadyExists, "viewportId already registered"));
    }
    ViewportEntry* freeSlot = nullptr;
    uint64_t highWaterGen = 0u;
    for (size_t i = 0; i < kMaxViewports; ++i) {
        if (m_viewports[i].cameraGeneration > highWaterGen) {
            highWaterGen = m_viewports[i].cameraGeneration;
        }
        if (!m_viewports[i].occupied && freeSlot == nullptr) {
            freeSlot = &m_viewports[i];
        }
    }
    if (freeSlot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "maximum viewport capacity reached"));
    }

    ViewportEntry candidate{};
    candidate.occupied = true;
    candidate.decl = decl;
    candidate.cameraGeneration = highWaterGen;

    if (decl.outputKind == ViewportOutputKind::Surface) {
        const Result<void> cfgRes = candidate.adapter.Configure(decl.adapterConfig, decl.normalizedViewport);
        if (cfgRes.IsErr()) {
            return cfgRes;
        }
        candidate.hasCommittedLayout = false;
    } else {
        candidate.rtMetricsRevision = 1u;
        candidate.rtLayout =
            MakeRenderTextureLayout(Extent2U{decl.renderTarget.width, decl.renderTarget.height}, candidate.rtMetricsRevision);
        candidate.hasCommittedLayout = true;
    }

    *freeSlot = candidate;
    return Result<void>::Success();
}

Result<void> Camera2DDirector::UnregisterViewport(uint16_t viewportId) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const uint64_t gen = vp->cameraGeneration;
    *vp = ViewportEntry{};
    vp->cameraGeneration = gen;
    return Result<void>::Success();
}

Result<void> Camera2DDirector::SetViewportEnabled(uint16_t viewportId, bool enabled) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (enabled && vp->decl.visibleLayerMask == 0u) {
        return Result<void>::Failure(
            MakeError(ErrorCode::InvalidState, "cannot enable viewport with zero visibleLayerMask"));
    }
    vp->decl.enabled = enabled;
    if (vp->hasCommittedLayout) {
        return PublishViewportSnapshot(*vp, vp->lastVisualAlpha, true);
    }
    return Result<void>::Success();
}

bool Camera2DDirector::HasViewport(uint16_t viewportId) const noexcept { return FindViewport(viewportId) != nullptr; }

uint32_t Camera2DDirector::ActiveViewportCount() const noexcept {
    uint32_t count = 0u;
    for (size_t i = 0; i < kMaxViewports; ++i) {
        if (m_viewports[i].occupied && m_viewports[i].decl.enabled) {
            ++count;
        }
    }
    return count;
}

Result<void> Camera2DDirector::CommitSurfaceMetrics(uint16_t viewportId, const SurfaceMetrics& metrics) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (vp->decl.outputKind != ViewportOutputKind::Surface) {
        return Result<void>::Failure(
            MakeError(ErrorCode::InvalidState, "CommitSurfaceMetrics is only valid for Surface viewports"));
    }
    const ScreenAdapter prevAdapter = vp->adapter;
    const bool prevHasLayout = vp->hasCommittedLayout;
    const Result<void> committed = vp->adapter.CommitMetrics(metrics);
    if (committed.IsErr()) {
        return committed;
    }
    vp->hasCommittedLayout = true;
    const Result<void> pub = PublishViewportSnapshot(*vp, vp->lastVisualAlpha, true);
    if (pub.IsErr()) {
        vp->adapter = prevAdapter;
        vp->hasCommittedLayout = prevHasLayout;
        return pub;
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::ResizeRenderTextureViewport(uint16_t viewportId,
                                                           const ViewportTargetRef& newTarget) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (vp->decl.outputKind != ViewportOutputKind::RenderTexture) {
        return Result<void>::Failure(
            MakeError(ErrorCode::InvalidState, "ResizeRenderTextureViewport is only valid for RenderTexture viewports"));
    }
    if (!newTarget.IsValid()) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "new RenderTexture target ref is invalid"));
    }
    if (vp->rtMetricsRevision == UINT64_MAX) {
        return Result<void>::Failure(MakeError(ErrorCode::Overflow, "RenderTexture metrics revision exhausted"));
    }
    const ViewportTargetRef prevTarget = vp->decl.renderTarget;
    const ScreenLayout prevLayout = vp->rtLayout;
    const uint64_t prevRev = vp->rtMetricsRevision;

    vp->decl.renderTarget = newTarget;
    vp->rtMetricsRevision = prevRev + 1u;
    vp->rtLayout = MakeRenderTextureLayout(Extent2U{newTarget.width, newTarget.height}, vp->rtMetricsRevision);
    vp->hasCommittedLayout = true;

    const Result<void> pub = PublishViewportSnapshot(*vp, vp->lastVisualAlpha, true);
    if (pub.IsErr()) {
        vp->decl.renderTarget = prevTarget;
        vp->rtLayout = prevLayout;
        vp->rtMetricsRevision = prevRev;
        return pub;
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::AddVirtualCamera(uint16_t viewportId, const VirtualCamera2DDesc& desc,
                                                const CameraBlendConfig& blendOnActivate) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Result<void> validDesc = ValidateVirtualCamera2DDesc(desc);
    if (validDesc.IsErr()) {
        return validDesc;
    }
    const Result<void> validBlend = ValidateCameraBlendConfig(blendOnActivate);
    if (validBlend.IsErr()) {
        return validBlend;
    }
    if (FindCamera(*vp, desc.cameraId) != nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::DuplicateKey, "duplicate virtual cameraId in viewport"));
    }
    VirtualCameraSlot* freeSlot = nullptr;
    for (size_t i = 0; i < kMaxCamerasPerViewport; ++i) {
        if (!vp->cameras[i].occupied) {
            freeSlot = &vp->cameras[i];
            break;
        }
    }
    if (freeSlot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "maximum virtual cameras reached in viewport"));
    }

    VirtualCameraSlot slot{};
    slot.occupied = true;
    slot.desc = desc;
    slot.previousFixedState = desc.initialState;
    slot.currentFixedState = desc.initialState;
    slot.hasHistory = true;
    (void)slot.followController.SetFollowConfig(desc.followConfig);
    (void)slot.followController.Teleport(desc.initialState.position);
    *freeSlot = slot;

    const uint32_t prevActive = vp->hasActiveCamera ? vp->activeCameraId : 0u;
    HandleActiveCameraChange(*vp, prevActive, blendOnActivate);
    if (vp->hasCommittedLayout) {
        return PublishViewportSnapshot(*vp, vp->lastVisualAlpha, true);
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::RemoveVirtualCamera(uint16_t viewportId, uint32_t cameraId,
                                                   const CameraBlendConfig& blendOnFallback) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Result<void> validBlend = ValidateCameraBlendConfig(blendOnFallback);
    if (validBlend.IsErr()) {
        return validBlend;
    }
    VirtualCameraSlot* slot = FindCamera(*vp, cameraId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "virtual cameraId not found"));
    }
    const uint32_t prevActive = vp->hasActiveCamera ? vp->activeCameraId : 0u;
    // Note: if this camera was the active source, vp.lastBlendedUnshakenPose already holds its frozen pose!
    *slot = VirtualCameraSlot{};
    HandleActiveCameraChange(*vp, prevActive, blendOnFallback);
    if (vp->hasCommittedLayout) {
        return PublishViewportSnapshot(*vp, vp->lastVisualAlpha, true);
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::SetVirtualCameraEnabled(uint16_t viewportId, uint32_t cameraId, bool enabled,
                                                       const CameraBlendConfig& blend) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Result<void> validBlend = ValidateCameraBlendConfig(blend);
    if (validBlend.IsErr()) {
        return validBlend;
    }
    VirtualCameraSlot* slot = FindCamera(*vp, cameraId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "virtual cameraId not found"));
    }
    const uint32_t prevActive = vp->hasActiveCamera ? vp->activeCameraId : 0u;
    slot->desc.enabled = enabled;
    HandleActiveCameraChange(*vp, prevActive, blend);
    if (vp->hasCommittedLayout) {
        return PublishViewportSnapshot(*vp, vp->lastVisualAlpha, true);
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::SetVirtualCameraPriority(uint16_t viewportId, uint32_t cameraId, int32_t priority,
                                                        const CameraBlendConfig& blend) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Result<void> validBlend = ValidateCameraBlendConfig(blend);
    if (validBlend.IsErr()) {
        return validBlend;
    }
    VirtualCameraSlot* slot = FindCamera(*vp, cameraId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "virtual cameraId not found"));
    }
    const uint32_t prevActive = vp->hasActiveCamera ? vp->activeCameraId : 0u;
    slot->desc.priority = priority;
    HandleActiveCameraChange(*vp, prevActive, blend);
    if (vp->hasCommittedLayout) {
        return PublishViewportSnapshot(*vp, vp->lastVisualAlpha, true);
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::SetVirtualCameraState(uint16_t viewportId, uint32_t cameraId,
                                                     const Camera2DState& state) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Result<void> valid = ValidateCamera2DState(state);
    if (valid.IsErr()) {
        return valid;
    }
    VirtualCameraSlot* slot = FindCamera(*vp, cameraId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "virtual cameraId not found"));
    }
    slot->previousFixedState = slot->hasHistory ? slot->currentFixedState : state;
    slot->currentFixedState = state;
    slot->hasHistory = true;
    if (vp->hasCommittedLayout && vp->hasActiveCamera && vp->activeCameraId == cameraId) {
        return PublishViewportSnapshot(*vp, 1.0f, true);
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::SetSingleTarget(uint16_t viewportId, uint32_t cameraId, Vec2 worldPosition,
                                               Vec2 worldVelocity) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    VirtualCameraSlot* slot = FindCamera(*vp, cameraId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "virtual cameraId not found"));
    }
    if (slot->desc.followMode != CameraFollowMode::SingleTarget) {
        return Result<void>::Failure(
            MakeError(ErrorCode::InvalidState, "SetSingleTarget requires CameraFollowMode::SingleTarget"));
    }
    return slot->followController.SetTarget(worldPosition + slot->desc.targetAnchorOffset, worldVelocity);
}

Result<void> Camera2DDirector::SetTargetGroupMembers(uint16_t viewportId, uint32_t cameraId,
                                                     Span<const TargetGroupMember> members,
                                                     bool preserveFollowHistory) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    VirtualCameraSlot* slot = FindCamera(*vp, cameraId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "virtual cameraId not found"));
    }
    if (slot->desc.followMode != CameraFollowMode::TargetGroup) {
        return Result<void>::Failure(
            MakeError(ErrorCode::InvalidState, "SetTargetGroupMembers requires CameraFollowMode::TargetGroup"));
    }
    if (members.Size() > kMaxTargetGroupMembers) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "target group member count exceeds maximum"));
    }
    for (size_t i = 0; i < members.Size(); ++i) {
        slot->groupMembers[i] = members[i];
    }
    slot->groupMemberCount = static_cast<uint32_t>(members.Size());
    if (!preserveFollowHistory) {
        (void)slot->followController.Teleport(slot->currentFixedState.position);
        slot->hasLastMembershipHash = false;
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::TeleportCamera(uint16_t viewportId, uint32_t cameraId, Vec2 worldPosition) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    VirtualCameraSlot* slot = FindCamera(*vp, cameraId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "virtual cameraId not found"));
    }
    const Result<void> tp = slot->followController.Teleport(worldPosition);
    if (tp.IsErr()) {
        return tp;
    }
    Camera2DState next = slot->currentFixedState;
    next.position = worldPosition;
    slot->previousFixedState = next;
    slot->currentFixedState = next;
    slot->hasHistory = true;
    if (vp->hasCommittedLayout && vp->hasActiveCamera && vp->activeCameraId == cameraId) {
        vp->lastBlendedUnshakenPose = next;
        vp->hasBlendedPose = true;
        return PublishViewportSnapshot(*vp, 1.0f, true);
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::SetShakeConfig(uint16_t viewportId, const Shake2DConfig& config) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    return vp->shakeController.SetShakeConfig(config);
}

Result<void> Camera2DDirector::AddShakeImpulse(uint16_t viewportId, float traumaDelta, uint32_t seed,
                                               uint64_t eventSeq) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    // Deduplicate confirmed event sequences so redraws / replays never double-add trauma.
    if (eventSeq != 0u) {
        if (eventSeq <= vp->lastConsumedImpulseSeq) {
            return Result<void>::Success();
        }
        const Result<void> res = vp->shakeController.AddShakeImpulse(traumaDelta, seed);
        if (res.IsOk()) {
            vp->lastConsumedImpulseSeq = eventSeq;
        }
        return res;
    }
    return vp->shakeController.AddShakeImpulse(traumaDelta, seed);
}

Result<void> Camera2DDirector::SetReducedMotion(uint16_t viewportId, bool enabled) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    vp->shakeController.SetReducedMotion(enabled);
    if (vp->hasCommittedLayout) {
        return PublishViewportSnapshot(*vp, vp->lastVisualAlpha, true);
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::ResetShake(uint16_t viewportId, uint32_t seed) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    vp->shakeController.ResetShake(seed);
    vp->lastConsumedImpulseSeq = 0u;
    if (vp->hasCommittedLayout) {
        return PublishViewportSnapshot(*vp, vp->lastVisualAlpha, true);
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::StepFixedTick(uint16_t viewportId, float fixedDtSeconds) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (!IsFiniteF(fixedDtSeconds) || fixedDtSeconds < 0.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "fixedDtSeconds must be finite and >= 0"));
    }

    const ScreenLayout& layout = ActiveLayout(*vp);
    const Vec2 canvasSize = (layout.logicalCanvasSize.x > 0.0f && layout.logicalCanvasSize.y > 0.0f)
                                ? layout.logicalCanvasSize
                                : Vec2(vp->decl.adapterConfig.designWidth, vp->decl.adapterConfig.designHeight);

    for (size_t i = 0; i < kMaxCamerasPerViewport; ++i) {
        VirtualCameraSlot& cam = vp->cameras[i];
        if (!cam.occupied || !cam.desc.enabled) {
            continue;
        }

        Camera2DState nextState = cam.currentFixedState;
        cam.lastDiagnostic = FramingClipDiagnostic{};

        if (cam.desc.followMode == CameraFollowMode::SingleTarget) {
            const Result<Vec2> posRes = cam.followController.StepFollow(fixedDtSeconds);
            if (posRes.IsErr()) {
                return Result<void>::Failure(posRes.GetError());
            }
            nextState.position = posRes.Value();
            if (nextState.clampToBounds && !nextState.worldBounds.IsEmpty()) {
                nextState.position = ClampCameraPositionToBounds(nextState.position, nextState.rotation, nextState.zoom,
                                                                 canvasSize, nextState.worldBounds);
            }
        } else if (cam.desc.followMode == CameraFollowMode::TargetGroup) {
            const Span<const TargetGroupMember> memberSpan(cam.groupMembers.Data(), cam.groupMemberCount);
            const Result<TargetGroupFrameResult> frameRes =
                SolveTargetGroupFraming(memberSpan, cam.desc.targetGroupConfig, canvasSize, nextState.rotation,
                                        cam.currentFixedState.position, cam.currentFixedState.zoom);
            if (frameRes.IsErr()) {
                return Result<void>::Failure(frameRes.GetError());
            }
            const TargetGroupFrameResult& framed = frameRes.Value();

            // Reset lookahead when active membership changes so weight jump is not treated as velocity.
            if (cam.hasLastMembershipHash && cam.lastMembershipHash != framed.membershipHash) {
                (void)cam.followController.Teleport(cam.currentFixedState.position);
            }
            cam.lastMembershipHash = framed.membershipHash;
            cam.hasLastMembershipHash = true;

            if (framed.activeMemberCount > 0u) {
                (void)cam.followController.SetTarget(framed.center, framed.velocity);
                const Result<Vec2> posRes = cam.followController.StepFollow(fixedDtSeconds);
                if (posRes.IsErr()) {
                    return Result<void>::Failure(posRes.GetError());
                }
                nextState.position = posRes.Value();
                nextState.zoom = framed.zoom;

                Camera2DState refined{};
                FramingClipDiagnostic diag{};
                const Result<void> refineRes = VerifyAndRefineTargetGroupCoverage(
                    memberSpan, cam.desc.targetGroupConfig, canvasSize, nextState, refined, diag);
                if (refineRes.IsErr()) {
                    return refineRes;
                }
                nextState = refined;
                cam.lastDiagnostic = diag;
            } else {
                cam.lastDiagnostic = framed.diagnostic;
            }
        } else {
            // Static mode: still enforce worldBounds if configured.
            if (nextState.clampToBounds && !nextState.worldBounds.IsEmpty()) {
                nextState.position = ClampCameraPositionToBounds(nextState.position, nextState.rotation, nextState.zoom,
                                                                 canvasSize, nextState.worldBounds);
            }
        }

        cam.previousFixedState = cam.hasHistory ? cam.currentFixedState : nextState;
        cam.currentFixedState = nextState;
        cam.hasHistory = true;
    }

    ++vp->tickIndex;
    if (vp->hasCommittedLayout) {
        return PublishViewportSnapshot(*vp, 1.0f, true);
    }
    return Result<void>::Success();
}

Result<void> Camera2DDirector::EvaluateVisual(uint16_t viewportId, uint64_t presentationStepSeq,
                                              float interpolationAlpha, float visualDtSeconds) noexcept {
    ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (!IsFiniteF(interpolationAlpha) || interpolationAlpha < 0.0f || interpolationAlpha > 1.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "interpolationAlpha must be in [0, 1]"));
    }
    if (!IsFiniteF(visualDtSeconds) || visualDtSeconds < 0.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "visualDtSeconds must be finite and >= 0"));
    }
    if (!vp->hasCommittedLayout) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "no layout committed for viewport"));
    }

    // Same presentation step sequence -> redraw-only, NEVER re-advance blend or shake!
    if (presentationStepSeq != 0u && vp->hasEvaluatedVisual && presentationStepSeq == vp->lastPresentationStepSeq) {
        return Result<void>::Success();
    }

    const BlendRuntime prevBlend = vp->blend;
    const Camera2DController prevShake = vp->shakeController;
    const uint64_t prevSeq = vp->lastPresentationStepSeq;
    const bool prevEvaluated = vp->hasEvaluatedVisual;

    if (vp->blend.active) {
        vp->blend.elapsedSeconds += visualDtSeconds;
        if (vp->blend.elapsedSeconds >= vp->blend.durationSeconds) {
            vp->blend.elapsedSeconds = vp->blend.durationSeconds;
        }
    }

    const Result<Shake2DSample> shakeRes = vp->shakeController.StepVisualShake(visualDtSeconds);
    if (shakeRes.IsErr()) {
        vp->blend = prevBlend;
        vp->shakeController = prevShake;
        return Result<void>::Failure(shakeRes.GetError());
    }

    vp->lastPresentationStepSeq = presentationStepSeq;
    vp->hasEvaluatedVisual = true;

    const Result<void> pub = PublishViewportSnapshot(*vp, interpolationAlpha, true);
    if (pub.IsErr()) {
        vp->blend = prevBlend;
        vp->shakeController = prevShake;
        vp->lastPresentationStepSeq = prevSeq;
        vp->hasEvaluatedVisual = prevEvaluated;
        return pub;
    }

    if (vp->blend.active && vp->blend.elapsedSeconds >= vp->blend.durationSeconds) {
        vp->blend.active = false;
    }
    return Result<void>::Success();
}

Result<DirectorViewportSnapshot> Camera2DDirector::GetSnapshot(uint16_t viewportId) const noexcept {
    const ViewportEntry* vp = FindViewport(viewportId);
    if (vp == nullptr) {
        return Result<DirectorViewportSnapshot>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (!vp->hasCommittedLayout) {
        return Result<DirectorViewportSnapshot>::Failure(
            MakeError(ErrorCode::InvalidState, "no snapshot published yet"));
    }
    return Result<DirectorViewportSnapshot>::Success(vp->buffers[vp->publishedIndex]);
}

Result<SnapshotToken> Camera2DDirector::GetSnapshotToken(uint16_t viewportId) const noexcept {
    const Result<DirectorViewportSnapshot> snap = GetSnapshot(viewportId);
    if (snap.IsErr()) {
        return Result<SnapshotToken>::Failure(snap.GetError());
    }
    return Result<SnapshotToken>::Success(snap.Value().camera.Token());
}

Result<Vec2> Camera2DDirector::ScreenToWorld(const SnapshotToken& token, Vec2 screenLogicalPos,
                                             CameraSample sample) const noexcept {
    const ViewportEntry* vp = FindViewport(token.viewportId);
    if (vp == nullptr) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (!vp->hasCommittedLayout) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidState, "viewport has no published snapshot"));
    }
    const DirectorViewportSnapshot& snap = vp->buffers[vp->publishedIndex];
    if (snap.camera.metricsRevision != token.metricsRevision) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::VersionMismatch, "metricsRevision mismatch"));
    }
    if (snap.camera.cameraGeneration != token.cameraGeneration) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::StaleLease, "cameraGeneration mismatch"));
    }
    if (!snap.viewportEnabled || !snap.camera.valid) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidState, "viewport snapshot is disabled or inactive"));
    }
    const ViewProj2D& vpMat =
        (sample == CameraSample::FixedTick) ? snap.camera.fixedViewProj : snap.camera.visualViewProj;
    return TransformScreenToWorld(vpMat, snap.camera.layout, screenLogicalPos);
}

Result<ProjectedPoint2D> Camera2DDirector::WorldToScreen(const SnapshotToken& token, Vec2 worldPos,
                                                         CameraSample sample) const noexcept {
    const ViewportEntry* vp = FindViewport(token.viewportId);
    if (vp == nullptr) {
        return Result<ProjectedPoint2D>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (!vp->hasCommittedLayout) {
        return Result<ProjectedPoint2D>::Failure(MakeError(ErrorCode::InvalidState, "viewport has no published snapshot"));
    }
    const DirectorViewportSnapshot& snap = vp->buffers[vp->publishedIndex];
    if (snap.camera.metricsRevision != token.metricsRevision) {
        return Result<ProjectedPoint2D>::Failure(MakeError(ErrorCode::VersionMismatch, "metricsRevision mismatch"));
    }
    if (snap.camera.cameraGeneration != token.cameraGeneration) {
        return Result<ProjectedPoint2D>::Failure(MakeError(ErrorCode::StaleLease, "cameraGeneration mismatch"));
    }
    if (!snap.viewportEnabled || !snap.camera.valid) {
        return Result<ProjectedPoint2D>::Failure(MakeError(ErrorCode::InvalidState, "viewport snapshot is disabled or inactive"));
    }
    const ViewProj2D& vpMat =
        (sample == CameraSample::FixedTick) ? snap.camera.fixedViewProj : snap.camera.visualViewProj;
    return TransformWorldToScreen(vpMat, snap.camera.layout, worldPos);
}

Result<Vec2> Camera2DDirector::HostToFramebuffer(const SnapshotToken& token, Vec2 hostLogicalPos) const noexcept {
    const ViewportEntry* vp = FindViewport(token.viewportId);
    if (vp == nullptr) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (!vp->hasCommittedLayout) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidState, "viewport has no published snapshot"));
    }
    const DirectorViewportSnapshot& snap = vp->buffers[vp->publishedIndex];
    if (snap.camera.metricsRevision != token.metricsRevision) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::VersionMismatch, "metricsRevision mismatch"));
    }
    if (snap.camera.cameraGeneration != token.cameraGeneration) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::StaleLease, "cameraGeneration mismatch"));
    }
    if (!snap.viewportEnabled || !snap.camera.valid) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidState, "viewport snapshot is disabled or inactive"));
    }
    return snap.camera.layout.HostToFramebuffer(hostLogicalPos);
}

} // namespace nova::camera
