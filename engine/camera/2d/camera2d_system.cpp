#include "camera2d_system.hpp"

#include <cmath>
#include <cstdint>

namespace nova::camera {

namespace {

constexpr const char* kSystemSource = "Camera2D.System";
constexpr float kMinDeterminant = 1e-12f;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

[[nodiscard]] inline bool IsFiniteFloat(float value) noexcept { return std::isfinite(value); }
[[nodiscard]] inline bool IsFiniteVec2(Vec2 v) noexcept { return IsFiniteFloat(v.x) && IsFiniteFloat(v.y); }

[[nodiscard]] inline bool IsFiniteMat3(const Mat3& m) noexcept {
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            if (!IsFiniteFloat(m.m[r][c])) {
                return false;
            }
        }
    }
    return true;
}

[[nodiscard]] inline constexpr float ClampFloat(float value, float lo, float hi) noexcept {
    return value < lo ? lo : (value > hi ? hi : value);
}

[[nodiscard]] inline float LerpFloat(float a, float b, float t) noexcept { return a + (b - a) * t; }
[[nodiscard]] inline Vec2 LerpVec2(Vec2 a, Vec2 b, float t) noexcept { return a + (b - a) * t; }

// Shortest-arc angle interpolation in radians.
[[nodiscard]] inline float LerpAngleRadians(float a, float b, float t) noexcept {
    float diff = std::fmod(b - a, kTwoPi);
    if (diff > kPi) {
        diff -= kTwoPi;
    } else if (diff < -kPi) {
        diff += kTwoPi;
    }
    return a + diff * t;
}

[[nodiscard]] inline Error MakeError(ErrorCode code, const char* message) noexcept {
    return Error{code, StringView(kSystemSource), StringView(message), 0};
}

// Visual-only pixel snapping in camera-local basis so texels align to the pixel
// grid without mutating authoritative Camera2DState::position.
[[nodiscard]] Vec2 SnapVisualPositionToPixelGrid(Vec2 position, float rotation, float zoom, float pixelsPerUnit,
                                                 const ScreenLayout& layout) noexcept {
    const float gridDensity =
        (pixelsPerUnit > 0.0f) ? pixelsPerUnit : (layout.scaleFactor * layout.effectiveDpr * zoom);
    if (!IsFiniteFloat(gridDensity) || !(gridDensity > 1e-6f)) {
        return position;
    }
    const Result<Vec2> snapped = SnapPositionToPixelGrid(position, gridDensity, rotation);
    return snapped.IsOk() ? snapped.Value() : position;
}

[[nodiscard]] inline Vec2 VisibleCanvasSizeForLayout(const ScreenLayout& layout) noexcept {
    if (layout.scaleMode == ScaleMode::Cover && layout.scaleFactor > 1e-9f) {
        return layout.effectiveRect.size / layout.scaleFactor;
    }
    return layout.logicalCanvasSize;
}

[[nodiscard]] Camera2DState InterpolateCameraState(const Camera2DState& prev, const Camera2DState& curr,
                                                   float alpha) noexcept {
    Camera2DState out = curr;
    const float t = ClampFloat(alpha, 0.0f, 1.0f);
    out.position = LerpVec2(prev.position, curr.position, t);
    out.rotation = LerpAngleRadians(prev.rotation, curr.rotation, t);
    out.zoom = LerpFloat(prev.zoom, curr.zoom, t);
    return out;
}

[[nodiscard]] Result<const ViewProj2D*> CheckSample(const Camera2DSnapshot* snap, const SnapshotToken& token,
                                                    CameraSample sample) noexcept {
    if (snap == nullptr) {
        return MakeError(ErrorCode::InvalidState, "viewport has no published snapshot");
    }
    if (snap->metricsRevision != token.metricsRevision) {
        return MakeError(ErrorCode::VersionMismatch, "metricsRevision mismatch");
    }
    if (snap->cameraGeneration != token.cameraGeneration) {
        return MakeError(ErrorCode::StaleLease, "cameraGeneration mismatch");
    }
    if (!snap->valid || snap->layout.minimized || !snap->layout.active) {
        return MakeError(ErrorCode::InvalidState, "viewport snapshot is minimized or inactive");
    }
    switch (sample) {
        case CameraSample::FixedTick: return &snap->fixedViewProj;
        case CameraSample::InterpolatedVisual: return &snap->visualViewProj;
    }
    return MakeError(ErrorCode::InvalidArgument, "invalid CameraSample");
}

} // namespace

Result<void> ValidateCamera2DState(const Camera2DState& state) noexcept {
    if (!IsFiniteVec2(state.position) || !IsFiniteFloat(state.rotation) || !IsFiniteFloat(state.zoom) ||
        !IsFiniteFloat(state.nearZ) || !IsFiniteFloat(state.farZ) || !IsFiniteFloat(state.pixelsPerUnit)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "camera state contains non-finite values"));
    }
    if (!(state.zoom > 0.0f)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "camera zoom must be strictly positive"));
    }
    if (state.pixelsPerUnit < 0.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "camera pixelsPerUnit must be >= 0"));
    }
    if (!(state.farZ > state.nearZ) || !IsFiniteFloat(state.farZ - state.nearZ)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "camera farZ must be greater than nearZ"));
    }
    if (state.clampToBounds) {
        if (!IsFiniteVec2(state.worldBounds.position) || !IsFiniteVec2(state.worldBounds.size) ||
            !IsFiniteVec2(state.worldBounds.End()) || state.worldBounds.size.x < 0.0f ||
            state.worldBounds.size.y < 0.0f) {
            return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "worldBounds must have finite coordinates and non-negative size"));
        }
    }
    return Result<void>::Success();
}

Result<Vec2> SnapPositionToPixelGrid(Vec2 position, float pixelsPerUnit, float rotationRadians) noexcept {
    if (!IsFiniteVec2(position) || !IsFiniteFloat(pixelsPerUnit) || !(pixelsPerUnit > 0.0f) ||
        !IsFiniteFloat(rotationRadians)) {
        return Result<Vec2>::Failure(
            MakeError(ErrorCode::InvalidArgument, "pixel snap requires finite inputs and pixelsPerUnit > 0"));
    }
    const double ppu = static_cast<double>(pixelsPerUnit);
    if (AbsFloat(rotationRadians) <= 1e-7f) {
        const double sx = std::floor(static_cast<double>(position.x) * ppu + 0.5) / ppu;
        const double sy = std::floor(static_cast<double>(position.y) * ppu + 0.5) / ppu;
        const Vec2 out(static_cast<float>(sx), static_cast<float>(sy));
        if (!IsFiniteVec2(out)) {
            return Result<Vec2>::Failure(MakeError(ErrorCode::Overflow, "pixel snap overflowed finite range"));
        }
        return Result<Vec2>::Success(out);
    }
    const double c = std::cos(static_cast<double>(rotationRadians));
    const double s = std::sin(static_cast<double>(rotationRadians));
    const double px = static_cast<double>(position.x);
    const double py = static_cast<double>(position.y);
    const double localX = px * c + py * s;
    const double localY = -px * s + py * c;
    const double snappedLocalX = std::floor(localX * ppu + 0.5) / ppu;
    const double snappedLocalY = std::floor(localY * ppu + 0.5) / ppu;
    const Vec2 out(static_cast<float>(snappedLocalX * c - snappedLocalY * s),
                   static_cast<float>(snappedLocalX * s + snappedLocalY * c));
    if (!IsFiniteVec2(out)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::Overflow, "rotated pixel snap overflowed finite range"));
    }
    return Result<Vec2>::Success(out);
}

Vec2 ClampCameraPositionToBounds(Vec2 position, float rotation, float zoom, Vec2 logicalCanvasSize,
                                 const Rect2& worldBounds) noexcept {
    if (!IsFiniteVec2(position) || !IsFiniteFloat(rotation) || !IsFiniteFloat(zoom) ||
        !IsFiniteVec2(logicalCanvasSize) || !IsFiniteVec2(worldBounds.position) || !IsFiniteVec2(worldBounds.size) ||
        !IsFiniteVec2(worldBounds.End()) || worldBounds.IsEmpty() || !(zoom > 0.0f) ||
        !(logicalCanvasSize.x > 0.0f) || !(logicalCanvasSize.y > 0.0f)) {
        return position;
    }
    const double halfW = (static_cast<double>(logicalCanvasSize.x) * 0.5) / static_cast<double>(zoom);
    const double halfH = (static_cast<double>(logicalCanvasSize.y) * 0.5) / static_cast<double>(zoom);
    const double absCos = std::fabs(std::cos(static_cast<double>(rotation)));
    const double absSin = std::fabs(std::sin(static_cast<double>(rotation)));
    const double visibleHalfW = halfW * absCos + halfH * absSin;
    const double visibleHalfH = halfW * absSin + halfH * absCos;

    const double minX = static_cast<double>(worldBounds.position.x);
    const double sizeX = static_cast<double>(worldBounds.size.x);
    const double maxX = minX + sizeX;
    const double minY = static_cast<double>(worldBounds.position.y);
    const double sizeY = static_cast<double>(worldBounds.size.y);
    const double maxY = minY + sizeY;

    const double clampMinX = minX + visibleHalfW;
    const double clampMaxX = maxX - visibleHalfW;
    const double clampMinY = minY + visibleHalfH;
    const double clampMaxY = maxY - visibleHalfH;

    // Auto-center when map bounds are smaller than or equal to visible view (zero jitter).
    const double px = static_cast<double>(position.x);
    const double py = static_cast<double>(position.y);
    const double clampedX = (clampMinX >= clampMaxX)
                                ? (minX + sizeX * 0.5)
                                : (px < clampMinX ? clampMinX : (px > clampMaxX ? clampMaxX : px));
    const double clampedY = (clampMinY >= clampMaxY)
                                ? (minY + sizeY * 0.5)
                                : (py < clampMinY ? clampMinY : (py > clampMaxY ? clampMaxY : py));
    return Vec2(static_cast<float>(clampedX), static_cast<float>(clampedY));
}

Result<ViewProj2D> BuildViewProj2D(const ScreenLayout& layout, const Camera2DState& state,
                                   bool applyVisualPixelSnap) noexcept {
    const Result<void> validState = ValidateCamera2DState(state);
    if (validState.IsErr()) {
        return Result<ViewProj2D>::Failure(validState.GetError());
    }
    if (layout.minimized || !layout.active || !(layout.scaleFactor > 1e-9f) || !(layout.logicalCanvasSize.x > 0.0f) ||
        !(layout.logicalCanvasSize.y > 0.0f)) {
        return Result<ViewProj2D>::Failure(
            MakeError(ErrorCode::InvalidState, "cannot build ViewProj2D for minimized/inactive screen layout"));
    }

    // Cover crops the design canvas. Its visible span, not the entire design size,
    // maps to the GPU viewport. Both rectangles are centered on canvasCenter.
    const Vec2 visibleSize = VisibleCanvasSizeForLayout(layout);
    if (!IsFiniteVec2(visibleSize) || visibleSize.x <= 0.0f || visibleSize.y <= 0.0f) {
        return MakeError(ErrorCode::SingularMatrix, "invalid visible camera span");
    }

    Vec2 effectivePos = state.position;
    if (state.clampToBounds && !state.worldBounds.IsEmpty()) {
        effectivePos =
            ClampCameraPositionToBounds(effectivePos, state.rotation, state.zoom, visibleSize, state.worldBounds);
    }
    if (applyVisualPixelSnap && state.pixelSnap) {
        effectivePos =
            SnapVisualPositionToPixelGrid(effectivePos, state.rotation, state.zoom, state.pixelsPerUnit, layout);
    }

    const Vec2 canvasCenter(layout.logicalCanvasSize.x * 0.5f, layout.logicalCanvasSize.y * 0.5f);

    // World -> Design Canvas: T(canvasCenter) * S(zoom) * R(-rotation) * T(-effectivePos)
    const Transform2D tNegPos = Transform2D::Translation(-effectivePos);
    const Transform2D tRot = Transform2D::Rotation(-state.rotation);
    const Transform2D tZoom = Transform2D::Scaling(Vec2(state.zoom, state.zoom));
    const Transform2D tCenter = Transform2D::Translation(canvasCenter);
    const Transform2D worldToCanvas2D = tCenter.Compose(tZoom.Compose(tRot.Compose(tNegPos)));

    // Design Canvas -> Host Logical Screen: T(viewportOffset) * S(scaleFactor)
    const Transform2D canvasToScreen2D =
        Transform2D::Translation(layout.viewportOffset)
            .Compose(Transform2D::Scaling(Vec2(layout.scaleFactor, layout.scaleFactor)));
    const Transform2D worldToScreen2D = canvasToScreen2D.Compose(worldToCanvas2D);

    const Transform2D canvasToNdc2D(2.0f / visibleSize.x, 0.0f, -layout.logicalCanvasSize.x / visibleSize.x,
                                    0.0f, -2.0f / visibleSize.y, layout.logicalCanvasSize.y / visibleSize.y);
    const Transform2D worldToNdc2D = canvasToNdc2D.Compose(worldToCanvas2D);

    ViewProj2D out{};
    out.worldToCanvas = Mat3::FromTransform2D(worldToCanvas2D);
    out.worldToScreen = Mat3::FromTransform2D(worldToScreen2D);
    out.worldToNdc = Mat3::FromTransform2D(worldToNdc2D);

    if (!IsFiniteMat3(out.worldToCanvas) || !IsFiniteMat3(out.worldToScreen) || !IsFiniteMat3(out.worldToNdc)) {
        return Result<ViewProj2D>::Failure(MakeError(ErrorCode::SingularMatrix, "non-finite camera matrix"));
    }

    const float canvasDet = out.worldToCanvas.Determinant();
    const float screenDet = out.worldToScreen.Determinant();
    if (!IsFiniteFloat(canvasDet) || !(AbsFloat(canvasDet) > kMinDeterminant) || !IsFiniteFloat(screenDet) ||
        !(AbsFloat(screenDet) > kMinDeterminant)) {
        return Result<ViewProj2D>::Failure(MakeError(ErrorCode::SingularMatrix, "singular 2D camera transform"));
    }

    if (!out.worldToCanvas.TryInverse(out.canvasToWorld) || !out.worldToScreen.TryInverse(out.screenToWorld)) {
        return Result<ViewProj2D>::Failure(MakeError(ErrorCode::SingularMatrix, "failed to invert 2D camera matrix"));
    }
    const float inverseDet = out.screenToWorld.Determinant();
    const float inverseCanvasDet = out.canvasToWorld.Determinant();
    const float ndcDet = out.worldToNdc.Determinant();
    if (!IsFiniteMat3(out.canvasToWorld) || !IsFiniteMat3(out.screenToWorld) ||
        !IsFiniteFloat(inverseDet) || !(AbsFloat(inverseDet) > kMinDeterminant) ||
        !IsFiniteFloat(inverseCanvasDet) || !(AbsFloat(inverseCanvasDet) > kMinDeterminant) ||
        !IsFiniteFloat(ndcDet) || ndcDet == 0.0f) {
        return Result<ViewProj2D>::Failure(MakeError(ErrorCode::SingularMatrix, "degenerate inverse or NDC camera matrix"));
    }

    out.valid = true;
    return Result<ViewProj2D>::Success(out);
}

Result<ViewProj2D> BuildTargetViewProj2D(const PixelRect& viewport, const Camera2DState& state) noexcept {
    if (viewport.x < 0 || viewport.y < 0 || viewport.width == 0 || viewport.height == 0 ||
        viewport.width > static_cast<uint32_t>(INT32_MAX - viewport.x) ||
        viewport.height > static_cast<uint32_t>(INT32_MAX - viewport.y)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid target camera viewport");
    }
    ScreenLayout layout{};
    layout.active = true;
    layout.scaleFactor = 1.0f;
    layout.logicalCanvasSize = Vec2(static_cast<float>(viewport.width), static_cast<float>(viewport.height));
    layout.viewportOffset = Vec2(static_cast<float>(viewport.x), static_cast<float>(viewport.y));
    layout.effectiveRect = Rect2(layout.viewportOffset, layout.logicalCanvasSize);
    return BuildViewProj2D(layout, state, state.pixelSnap);
}

Result<Vec2> TransformScreenToWorld(const ViewProj2D& viewProj, const ScreenLayout& layout, Vec2 screenLogicalPos,
                                    float edgeTolerance) noexcept {
    if (!IsFiniteVec2(screenLogicalPos) || !IsFiniteFloat(edgeTolerance) || edgeTolerance < 0.0f) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidArgument, "screenLogicalPos must be finite"));
    }
    if (layout.minimized || !layout.active) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::InvalidState, "viewport is minimized or inactive"));
    }
    if (!viewProj.valid || !IsFiniteMat3(viewProj.worldToScreen) || !IsFiniteMat3(viewProj.screenToWorld)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::SingularMatrix, "invalid or degenerate ViewProj2D"));
    }
    const float fwdDet = viewProj.worldToScreen.Determinant();
    const float invDet = viewProj.screenToWorld.Determinant();
    if (!IsFiniteFloat(fwdDet) || !(AbsFloat(fwdDet) > kMinDeterminant) || !IsFiniteFloat(invDet) ||
        !(AbsFloat(invDet) > kMinDeterminant)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::SingularMatrix, "singular ViewProj2D matrix"));
    }
    if (!layout.ContainsHostPoint(screenLogicalPos, edgeTolerance)) {
        return Result<Vec2>::Failure(
            MakeError(ErrorCode::InvalidArgument, "screenLogicalPos is outside active viewport (OutsideViewport)"));
    }
    const Vec2 worldPos = viewProj.screenToWorld.ApplyPoint(screenLogicalPos);
    if (!IsFiniteVec2(worldPos)) {
        return Result<Vec2>::Failure(MakeError(ErrorCode::SingularMatrix, "non-finite inverse projection result"));
    }
    return Result<Vec2>::Success(worldPos);
}

Result<ProjectedPoint2D> TransformWorldToScreen(const ViewProj2D& viewProj, const ScreenLayout& layout, Vec2 worldPos,
                                                float edgeTolerance) noexcept {
    if (!IsFiniteVec2(worldPos) || !IsFiniteFloat(edgeTolerance) || edgeTolerance < 0.0f) {
        return Result<ProjectedPoint2D>::Failure(MakeError(ErrorCode::InvalidArgument, "worldPos must be finite"));
    }
    if (layout.minimized || !layout.active) {
        return Result<ProjectedPoint2D>::Failure(
            MakeError(ErrorCode::InvalidState, "viewport is minimized or inactive"));
    }
    if (!viewProj.valid || !IsFiniteMat3(viewProj.worldToScreen) || !IsFiniteMat3(viewProj.worldToCanvas)) {
        return Result<ProjectedPoint2D>::Failure(MakeError(ErrorCode::SingularMatrix, "invalid or degenerate ViewProj2D"));
    }
    const float fwdDet = viewProj.worldToScreen.Determinant();
    if (!IsFiniteFloat(fwdDet) || !(AbsFloat(fwdDet) > kMinDeterminant)) {
        return Result<ProjectedPoint2D>::Failure(MakeError(ErrorCode::SingularMatrix, "singular ViewProj2D matrix"));
    }
    const Vec2 screenPos = viewProj.worldToScreen.ApplyPoint(worldPos);
    const Vec2 canvasPos = viewProj.worldToCanvas.ApplyPoint(worldPos);
    if (!IsFiniteVec2(screenPos) || !IsFiniteVec2(canvasPos)) {
        return Result<ProjectedPoint2D>::Failure(MakeError(ErrorCode::SingularMatrix, "non-finite projected point"));
    }
    ProjectedPoint2D out{};
    out.screenLogicalPos = screenPos;
    out.designCanvasPos = canvasPos;
    out.insideViewport = layout.ContainsHostPoint(screenPos, edgeTolerance);
    return Result<ProjectedPoint2D>::Success(out);
}

Camera2DSystem::ViewportSlot* Camera2DSystem::FindSlot(uint16_t viewportId) noexcept {
    for (size_t i = 0; i < kMaxViewports; ++i) {
        if (m_slots[i].occupied && m_slots[i].viewportId == viewportId) {
            return &m_slots[i];
        }
    }
    return nullptr;
}

const Camera2DSystem::ViewportSlot* Camera2DSystem::FindSlot(uint16_t viewportId) const noexcept {
    for (size_t i = 0; i < kMaxViewports; ++i) {
        if (m_slots[i].occupied && m_slots[i].viewportId == viewportId) {
            return &m_slots[i];
        }
    }
    return nullptr;
}

Result<void> Camera2DSystem::PublishSnapshot(ViewportSlot& slot, float visualAlpha, bool bumpGeneration) noexcept {
    if (bumpGeneration && slot.cameraGeneration == UINT64_MAX) {
        return Result<void>::Failure(MakeError(ErrorCode::Overflow, "camera generation exhausted"));
    }
    const uint8_t nextBuffer = static_cast<uint8_t>(1u - slot.publishedIndex);
    Camera2DSnapshot candidate{};
    candidate.viewportId = slot.viewportId;
    candidate.layout = slot.adapter.Layout();
    candidate.metricsRevision = candidate.layout.metricsRevision;
    candidate.cameraGeneration = bumpGeneration ? (slot.cameraGeneration + 1u) : slot.cameraGeneration;
    candidate.tickIndex = slot.tickIndex;
    candidate.interpolationAlpha = ClampFloat(visualAlpha, 0.0f, 1.0f);
    candidate.shake = slot.controller.CurrentShake();

    const Vec2 visibleCanvasSize = VisibleCanvasSizeForLayout(candidate.layout);

    // Authoritative FixedTick state (clamped to bounds if active, never touched by shake/pixelSnap).
    Camera2DState fixedEffective = slot.currentFixedState;
    if (candidate.layout.active && !candidate.layout.minimized && fixedEffective.clampToBounds &&
        !fixedEffective.worldBounds.IsEmpty()) {
        fixedEffective.position = ClampCameraPositionToBounds(fixedEffective.position, fixedEffective.rotation,
                                                              fixedEffective.zoom, visibleCanvasSize,
                                                              fixedEffective.worldBounds);
    }
    candidate.fixedState = fixedEffective;

    // Visual state = interpolated FixedTick + visual-only shake, clamped to worldBounds
    // at the shaken pose & zoom so shake never exposes void outside worldBounds.
    Camera2DState visualBase =
        slot.hasCameraHistory ? InterpolateCameraState(slot.previousFixedState, slot.currentFixedState, candidate.interpolationAlpha)
                              : slot.currentFixedState;
    if (candidate.layout.active && !candidate.layout.minimized && visualBase.clampToBounds &&
        !visualBase.worldBounds.IsEmpty()) {
        visualBase.position = ClampCameraPositionToBounds(visualBase.position, visualBase.rotation, visualBase.zoom,
                                                          visibleCanvasSize, visualBase.worldBounds);
    }
    Camera2DState visualShaken = visualBase;
    visualShaken.position = visualBase.position + candidate.shake.offset;
    visualShaken.rotation = visualBase.rotation + candidate.shake.rotationRadians;
    if (!IsFiniteVec2(visualShaken.position) || !IsFiniteFloat(visualShaken.rotation)) {
        return Result<void>::Failure(MakeError(ErrorCode::SingularMatrix, "visual shaken camera state is non-finite"));
    }
    if (candidate.layout.active && !candidate.layout.minimized && visualShaken.clampToBounds &&
        !visualShaken.worldBounds.IsEmpty()) {
        visualShaken.position = ClampCameraPositionToBounds(visualShaken.position, visualShaken.rotation,
                                                            visualShaken.zoom, visibleCanvasSize,
                                                            visualShaken.worldBounds);
    }
    // Bounds clamping is already applied at the final shaken visual pose; keep pixelSnap active on visual matrix only.
    Camera2DState visualForMatrix = visualShaken;
    visualForMatrix.clampToBounds = false;
    candidate.visualState = visualShaken;

    if (candidate.layout.active && !candidate.layout.minimized) {
        const Result<ViewProj2D> fixedVp = BuildViewProj2D(candidate.layout, candidate.fixedState, false);
        if (fixedVp.IsErr()) {
            return Result<void>::Failure(fixedVp.GetError());
        }
        const Result<ViewProj2D> visualVp = BuildViewProj2D(candidate.layout, visualForMatrix, true);
        if (visualVp.IsErr()) {
            return Result<void>::Failure(visualVp.GetError());
        }
        candidate.fixedViewProj = fixedVp.Value();
        candidate.visualViewProj = visualVp.Value();
        candidate.valid = true;
    } else {
        candidate.fixedViewProj = ViewProj2D{};
        candidate.visualViewProj = ViewProj2D{};
        candidate.valid = false;
    }

    // Atomic double-buffer publish.
    slot.buffers[nextBuffer] = candidate;
    slot.publishedIndex = nextBuffer;
    slot.cameraGeneration = candidate.cameraGeneration;
    slot.lastVisualAlpha = candidate.interpolationAlpha;
    return Result<void>::Success();
}

Result<void> Camera2DSystem::RegisterViewport(uint16_t viewportId, const ScreenAdapterConfig& config,
                                              const NormalizedViewport& normalizedViewport) noexcept {
    if (FindSlot(viewportId) != nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::AlreadyExists, "viewportId already registered"));
    }
    ViewportSlot* freeSlot = nullptr;
    for (size_t i = 0; i < kMaxViewports; ++i) {
        if (!m_slots[i].occupied) {
            freeSlot = &m_slots[i];
            break;
        }
    }
    if (freeSlot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "maximum viewport capacity reached"));
    }

    ScreenAdapter candidateAdapter{};
    const Result<void> configured = candidateAdapter.Configure(config, normalizedViewport);
    if (configured.IsErr()) {
        return configured;
    }

    // An ID may move between slots. Keep the generation high-water mark even
    // for vacant slots, without retaining a retired snapshot or changing ABI.
    uint64_t generation = 0;
    for (size_t i = 0; i < kMaxViewports; ++i) {
        if (m_slots[i].cameraGeneration > generation) {
            generation = m_slots[i].cameraGeneration;
        }
    }
    *freeSlot = ViewportSlot{};
    freeSlot->occupied = true;
    freeSlot->viewportId = viewportId;
    freeSlot->adapter = candidateAdapter;
    freeSlot->currentFixedState = Camera2DState{};
    freeSlot->previousFixedState = Camera2DState{};
    freeSlot->hasCameraHistory = false;
    freeSlot->cameraGeneration = generation;
    freeSlot->tickIndex = 0;
    freeSlot->publishedIndex = 0;
    return Result<void>::Success();
}

Result<void> Camera2DSystem::UnregisterViewport(uint16_t viewportId) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const uint64_t generation = slot->cameraGeneration;
    *slot = ViewportSlot{};
    slot->cameraGeneration = generation;
    return Result<void>::Success();
}

bool Camera2DSystem::HasViewport(uint16_t viewportId) const noexcept { return FindSlot(viewportId) != nullptr; }

uint32_t Camera2DSystem::ActiveViewportCount() const noexcept {
    uint32_t count = 0;
    for (size_t i = 0; i < kMaxViewports; ++i) {
        if (m_slots[i].occupied) {
            ++count;
        }
    }
    return count;
}

Result<void> Camera2DSystem::CommitSurfaceMetrics(uint16_t viewportId, const SurfaceMetrics& metrics) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    return CommitViewport(viewportId, metrics, slot->adapter.Config(), slot->adapter.GetNormalizedViewport());
}

Result<void> Camera2DSystem::CommitViewport(uint16_t viewportId, const SurfaceMetrics& metrics,
                                            const ScreenAdapterConfig& config,
                                            const NormalizedViewport& viewport) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const ScreenAdapter prevAdapter = slot->adapter;
    const Result<void> committed = slot->adapter.CommitSurface(metrics, config, viewport);
    if (committed.IsErr()) {
        return committed;
    }
    const Result<void> published = PublishSnapshot(*slot, slot->lastVisualAlpha, true);
    if (published.IsErr()) {
        slot->adapter = prevAdapter;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::UpdateAdapterConfig(uint16_t viewportId, const ScreenAdapterConfig& config) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const ScreenAdapter prevAdapter = slot->adapter;
    const Result<void> updated = slot->adapter.UpdateConfig(config);
    if (updated.IsErr()) {
        return updated;
    }
    if (!slot->adapter.HasCommittedMetrics()) {
        return Result<void>::Success();
    }
    const Result<void> published = PublishSnapshot(*slot, slot->lastVisualAlpha, true);
    if (published.IsErr()) {
        slot->adapter = prevAdapter;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::SetNormalizedViewport(uint16_t viewportId, const NormalizedViewport& viewport) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const ScreenAdapter prevAdapter = slot->adapter;
    const Result<void> updated = slot->adapter.SetNormalizedViewport(viewport);
    if (updated.IsErr()) {
        return updated;
    }
    if (!slot->adapter.HasCommittedMetrics()) {
        return Result<void>::Success();
    }
    const Result<void> published = PublishSnapshot(*slot, slot->lastVisualAlpha, true);
    if (published.IsErr()) {
        slot->adapter = prevAdapter;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::SetCameraState(uint16_t viewportId, const Camera2DState& state) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Result<void> valid = ValidateCamera2DState(state);
    if (valid.IsErr()) {
        return valid;
    }
    const Camera2DState prevFixed = slot->previousFixedState;
    const Camera2DState currFixed = slot->currentFixedState;
    const bool prevHasHistory = slot->hasCameraHistory;
    if (!slot->hasCameraHistory) {
        slot->previousFixedState = state;
        slot->hasCameraHistory = true;
    } else {
        slot->previousFixedState = slot->currentFixedState;
    }
    slot->currentFixedState = state;
    if (!slot->adapter.HasCommittedMetrics()) {
        // No token exists until the first successful publication.
        return Result<void>::Success();
    }
    const Result<void> published = PublishSnapshot(*slot, 1.0f, true);
    if (published.IsErr()) {
        slot->previousFixedState = prevFixed;
        slot->currentFixedState = currFixed;
        slot->hasCameraHistory = prevHasHistory;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::SwitchCamera(uint16_t viewportId, const Camera2DState& newState) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Result<void> valid = ValidateCamera2DState(newState);
    if (valid.IsErr()) {
        return valid;
    }
    const Camera2DState prevFixed = slot->previousFixedState;
    const Camera2DState currFixed = slot->currentFixedState;
    const bool prevHasHistory = slot->hasCameraHistory;
    const Camera2DController prevController = slot->controller;
    // Reset interpolation & follow history on camera switch so no stale flight or stale click survives.
    slot->previousFixedState = newState;
    slot->currentFixedState = newState;
    slot->hasCameraHistory = true;
    (void)slot->controller.Teleport(newState.position);
    if (!slot->adapter.HasCommittedMetrics()) {
        // No token exists until the first successful publication.
        return Result<void>::Success();
    }
    const Result<void> published = PublishSnapshot(*slot, 1.0f, true);
    if (published.IsErr()) {
        slot->previousFixedState = prevFixed;
        slot->currentFixedState = currFixed;
        slot->hasCameraHistory = prevHasHistory;
        slot->controller = prevController;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::StepFixedTick(uint16_t viewportId, const Camera2DState& nextFixedState) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Result<void> valid = ValidateCamera2DState(nextFixedState);
    if (valid.IsErr()) {
        return valid;
    }
    const Camera2DState prevFixed = slot->previousFixedState;
    const Camera2DState currFixed = slot->currentFixedState;
    const bool prevHasHistory = slot->hasCameraHistory;
    const uint64_t prevTickIndex = slot->tickIndex;
    slot->previousFixedState = slot->hasCameraHistory ? slot->currentFixedState : nextFixedState;
    slot->currentFixedState = nextFixedState;
    slot->hasCameraHistory = true;
    ++slot->tickIndex;
    if (!slot->adapter.HasCommittedMetrics()) {
        // No token exists until the first successful publication.
        return Result<void>::Success();
    }
    const Result<void> published = PublishSnapshot(*slot, 1.0f, true);
    if (published.IsErr()) {
        slot->previousFixedState = prevFixed;
        slot->currentFixedState = currFixed;
        slot->hasCameraHistory = prevHasHistory;
        slot->tickIndex = prevTickIndex;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::StepVisualFrame(uint16_t viewportId, float alpha, float visualDtSeconds) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (!IsFiniteFloat(alpha) || alpha < 0.0f || alpha > 1.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "interpolation alpha must be in [0, 1]"));
    }
    if (!IsFiniteFloat(visualDtSeconds) || visualDtSeconds < 0.0f) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "visual dtSeconds must be finite and >= 0"));
    }
    if (!slot->adapter.HasCommittedMetrics()) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "no surface metrics committed for viewport"));
    }
    const Camera2DController prevController = slot->controller;
    const Result<Shake2DSample> shakeRes = slot->controller.StepVisualShake(visualDtSeconds);
    if (shakeRes.IsErr()) {
        slot->controller = prevController;
        return Result<void>::Failure(shakeRes.GetError());
    }
    const Result<void> published = PublishSnapshot(*slot, alpha, true);
    if (published.IsErr()) {
        slot->controller = prevController;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::ConfigureController(uint16_t viewportId, const Follow2DConfig& followConfig,
                                                 const Shake2DConfig& shakeConfig) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Result<void> validFollow = ValidateFollow2DConfig(followConfig);
    if (validFollow.IsErr()) {
        return validFollow;
    }
    const Result<void> validShake = ValidateShake2DConfig(shakeConfig);
    if (validShake.IsErr()) {
        return validShake;
    }
    (void)slot->controller.SetFollowConfig(followConfig);
    (void)slot->controller.SetShakeConfig(shakeConfig);
    return Result<void>::Success();
}

Result<void> Camera2DSystem::SetFollowConfig(uint16_t viewportId, const Follow2DConfig& followConfig) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    return slot->controller.SetFollowConfig(followConfig);
}

Result<void> Camera2DSystem::SetShakeConfig(uint16_t viewportId, const Shake2DConfig& shakeConfig) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Camera2DController prevController = slot->controller;
    const Result<void> res = slot->controller.SetShakeConfig(shakeConfig);
    if (res.IsErr()) {
        return res;
    }
    if (slot->adapter.HasCommittedMetrics()) {
        const Result<void> published = PublishSnapshot(*slot, slot->lastVisualAlpha, true);
        if (published.IsErr()) {
            slot->controller = prevController;
            return published;
        }
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::SetFollowTarget(uint16_t viewportId, Vec2 targetWorldPos, Vec2 targetVelocity) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    return slot->controller.SetTarget(targetWorldPos, targetVelocity);
}

Result<void> Camera2DSystem::TeleportCamera(uint16_t viewportId, Vec2 worldPos) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Camera2DController prevController = slot->controller;
    const Camera2DState prevFixed = slot->previousFixedState;
    const Camera2DState currFixed = slot->currentFixedState;
    const bool prevHasHistory = slot->hasCameraHistory;
    const Result<void> tp = slot->controller.Teleport(worldPos);
    if (tp.IsErr()) {
        return tp;
    }
    Camera2DState next = slot->currentFixedState;
    next.position = worldPos;
    slot->previousFixedState = next;
    slot->currentFixedState = next;
    slot->hasCameraHistory = true;
    if (!slot->adapter.HasCommittedMetrics()) {
        // No token exists until the first successful publication.
        return Result<void>::Success();
    }
    const Result<void> published = PublishSnapshot(*slot, 1.0f, true);
    if (published.IsErr()) {
        slot->controller = prevController;
        slot->previousFixedState = prevFixed;
        slot->currentFixedState = currFixed;
        slot->hasCameraHistory = prevHasHistory;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::AddTrauma(uint16_t viewportId, float traumaDelta, uint32_t seed) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    return slot->controller.AddTrauma(traumaDelta, seed);
}

Result<void> Camera2DSystem::AddShakeImpulse(uint16_t viewportId, float traumaDelta, uint32_t seed) noexcept {
    return AddTrauma(viewportId, traumaDelta, seed);
}

Result<void> Camera2DSystem::ResetShake(uint16_t viewportId, uint32_t seed) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Camera2DController prevController = slot->controller;
    slot->controller.ResetShake(seed);
    if (slot->adapter.HasCommittedMetrics()) {
        const Result<void> published = PublishSnapshot(*slot, slot->lastVisualAlpha, true);
        if (published.IsErr()) {
            slot->controller = prevController;
            return published;
        }
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::SetReducedMotion(uint16_t viewportId, bool enabled) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Camera2DController prevController = slot->controller;
    slot->controller.SetReducedMotion(enabled);
    if (slot->adapter.HasCommittedMetrics()) {
        const Result<void> published = PublishSnapshot(*slot, slot->lastVisualAlpha, true);
        if (published.IsErr()) {
            slot->controller = prevController;
            return published;
        }
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::SetWorldBounds(uint16_t viewportId, const Rect2& worldBounds, bool enabled) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    Camera2DState candidate = slot->currentFixedState;
    candidate.clampToBounds = enabled;
    candidate.worldBounds = worldBounds;
    const Result<void> valid = ValidateCamera2DState(candidate);
    if (valid.IsErr()) {
        return valid;
    }
    const Camera2DState prevFixed = slot->previousFixedState;
    const Camera2DState currFixed = slot->currentFixedState;
    slot->currentFixedState.clampToBounds = enabled;
    slot->currentFixedState.worldBounds = worldBounds;
    slot->previousFixedState.clampToBounds = enabled;
    slot->previousFixedState.worldBounds = worldBounds;
    if (!slot->adapter.HasCommittedMetrics()) {
        return Result<void>::Success();
    }
    const Result<void> published = PublishSnapshot(*slot, slot->lastVisualAlpha, true);
    if (published.IsErr()) {
        slot->previousFixedState = prevFixed;
        slot->currentFixedState = currFixed;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::SetPixelSnap(uint16_t viewportId, bool enabled, float pixelsPerUnit) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    Camera2DState candidate = slot->currentFixedState;
    candidate.pixelSnap = enabled;
    candidate.pixelsPerUnit = pixelsPerUnit;
    const Result<void> valid = ValidateCamera2DState(candidate);
    if (valid.IsErr()) {
        return valid;
    }
    const Camera2DState prevFixed = slot->previousFixedState;
    const Camera2DState currFixed = slot->currentFixedState;
    slot->currentFixedState.pixelSnap = enabled;
    slot->currentFixedState.pixelsPerUnit = pixelsPerUnit;
    slot->previousFixedState.pixelSnap = enabled;
    slot->previousFixedState.pixelsPerUnit = pixelsPerUnit;
    if (!slot->adapter.HasCommittedMetrics()) {
        return Result<void>::Success();
    }
    const Result<void> published = PublishSnapshot(*slot, slot->lastVisualAlpha, true);
    if (published.IsErr()) {
        slot->previousFixedState = prevFixed;
        slot->currentFixedState = currFixed;
        return published;
    }
    return Result<void>::Success();
}

Result<void> Camera2DSystem::StepControllerFixedTick(uint16_t viewportId, float fixedDtSeconds) noexcept {
    ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    const Camera2DController prevController = slot->controller;
    const Result<Vec2> posRes = slot->controller.StepFollow(fixedDtSeconds);
    if (posRes.IsErr()) {
        slot->controller = prevController;
        return Result<void>::Failure(posRes.GetError());
    }
    Camera2DState next = slot->currentFixedState;
    next.position = posRes.Value();
    const Result<void> stepped = StepFixedTick(viewportId, next);
    if (stepped.IsErr()) {
        slot->controller = prevController;
        return stepped;
    }
    return Result<void>::Success();
}

Result<Camera2DSnapshot> Camera2DSystem::GetSnapshot(uint16_t viewportId) const noexcept {
    const ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr) {
        return Result<Camera2DSnapshot>::Failure(MakeError(ErrorCode::NotFound, "viewportId not found"));
    }
    if (!slot->adapter.HasCommittedMetrics()) {
        return Result<Camera2DSnapshot>::Failure(
            MakeError(ErrorCode::InvalidState, "no snapshot published yet (commit surface metrics first)"));
    }
    return Result<Camera2DSnapshot>::Success(slot->buffers[slot->publishedIndex]);
}

Result<SnapshotToken> Camera2DSystem::GetSnapshotToken(uint16_t viewportId) const noexcept {
    const Result<Camera2DSnapshot> snap = GetSnapshot(viewportId);
    if (snap.IsErr()) {
        return Result<SnapshotToken>::Failure(snap.GetError());
    }
    return Result<SnapshotToken>::Success(snap.Value().Token());
}

const Camera2DSnapshot* Camera2DSystem::TryPeekPublishedSnapshot(uint16_t viewportId) const noexcept {
    const ViewportSlot* slot = FindSlot(viewportId);
    if (slot == nullptr || !slot->adapter.HasCommittedMetrics()) {
        return nullptr;
    }
    return &slot->buffers[slot->publishedIndex];
}

Result<Vec2> Camera2DSystem::ScreenToWorld2D(uint16_t viewportId, Vec2 screenLogicalPos, CameraSample sample,
                                             uint64_t expectedMetricsRevision,
                                             uint64_t expectedCameraGeneration) const noexcept {
    const auto* snap = TryPeekPublishedSnapshot(viewportId);
    if (snap == nullptr && !HasViewport(viewportId)) {
        return MakeError(ErrorCode::NotFound, "viewportId not found");
    }
    const auto checked = CheckSample(snap, {viewportId, expectedMetricsRevision, expectedCameraGeneration}, sample);
    if (checked.IsErr()) {
        return Result<Vec2>::Failure(checked.GetError());
    }
    return TransformScreenToWorld(*checked.Value(), snap->layout, screenLogicalPos);
}

Result<Vec2> Camera2DSystem::ScreenToWorld2D(const SnapshotToken& token, Vec2 screenLogicalPos,
                                             CameraSample sample) const noexcept {
    return ScreenToWorld2D(token.viewportId, screenLogicalPos, sample, token.metricsRevision, token.cameraGeneration);
}

Result<ProjectedPoint2D> Camera2DSystem::WorldToScreen2D(uint16_t viewportId, Vec2 worldPos, CameraSample sample,
                                                         uint64_t expectedMetricsRevision,
                                                         uint64_t expectedCameraGeneration) const noexcept {
    const auto* snap = TryPeekPublishedSnapshot(viewportId);
    if (snap == nullptr && !HasViewport(viewportId)) {
        return MakeError(ErrorCode::NotFound, "viewportId not found");
    }
    const auto checked = CheckSample(snap, {viewportId, expectedMetricsRevision, expectedCameraGeneration}, sample);
    if (checked.IsErr()) {
        return Result<ProjectedPoint2D>::Failure(checked.GetError());
    }
    return TransformWorldToScreen(*checked.Value(), snap->layout, worldPos);
}

Result<ProjectedPoint2D> Camera2DSystem::WorldToScreen2D(const SnapshotToken& token, Vec2 worldPos,
                                                         CameraSample sample) const noexcept {
    return WorldToScreen2D(token.viewportId, worldPos, sample, token.metricsRevision, token.cameraGeneration);
}

Result<CameraView2D> CameraViewCache2D::Resolve(const SnapshotToken& token, CameraSample sample) noexcept {
    const auto* snap = m_system.TryPeekPublishedSnapshot(token.viewportId);
    if (snap == nullptr) {
        m_views = {};
        return MakeError(m_system.HasViewport(token.viewportId) ? ErrorCode::InvalidState : ErrorCode::NotFound,
                         "no published camera view");
    }
    const auto checked = CheckSample(snap, token, sample);
    if (checked.IsErr()) {
        return checked.GetError();
    }
    CameraView2D& cached = m_views[sample == CameraSample::FixedTick ? 0 : 1];
    if (cached.token == token && cached.sample == sample) {
        return cached;
    }

    CameraView2D view{};
    view.token = token;
    view.sample = sample;
    view.projection = *checked.Value();
    const Vec2 a = snap->layout.effectiveRect.position;
    const Vec2 b = snap->layout.effectiveRect.End();
    // Geometry includes the far corners, even though picking is half-open.
    const Vec2 corners[] = {a, Vec2(b.x, a.y), b, Vec2(a.x, b.y)};
    Vec2 lo{}, hi{};
    for (size_t i = 0; i < 4; ++i) {
        const Vec2 p = view.projection.screenToWorld.ApplyPoint(corners[i]);
        if (!IsFiniteVec2(p)) {
            return MakeError(ErrorCode::SingularMatrix, "non-finite camera view corner");
        }
        view.worldCorners[i] = p;
        if (i == 0 || p.x < lo.x) lo.x = p.x;
        if (i == 0 || p.y < lo.y) lo.y = p.y;
        if (i == 0 || p.x > hi.x) hi.x = p.x;
        if (i == 0 || p.y > hi.y) hi.y = p.y;
    }
    view.worldBounds = Rect2::FromMinMax(lo, hi);
    if (view.worldBounds.IsEmpty() || !IsFiniteVec2(view.worldBounds.size)) {
        return MakeError(ErrorCode::SingularMatrix, "invalid camera view bounds");
    }
    cached = view;
    return cached;
}

} // namespace nova::camera
