#include "canvas_composer.hpp"

#include <cmath>

namespace nova::render {

namespace {

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] inline Error MakeCanvasError(ErrorCode code, const char*, uint32_t position = 0u) noexcept {
    return Error{code, StringView{}, StringView{}, position};
}
#else
[[nodiscard]] Error MakeCanvasError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.CanvasComposer"), StringView(message), position};
}
#endif

[[nodiscard]] Mat3 BuildScreenToNdc(float width, float height) noexcept {
    Mat3 m = Mat3::Identity();
    if (width > 0.0f && height > 0.0f) {
        m.m[0][0] = 2.0f / width;
        m.m[0][2] = -1.0f;
        m.m[1][1] = -2.0f / height;
        m.m[1][2] = 1.0f;
    }
    return m;
}

} // namespace

CanvasComposer::CanvasSlot* CanvasComposer::FindCanvasSlot(uint16_t canvasId) noexcept {
    for (size_t i = 0; i < m_canvases.Size(); ++i) {
        if (m_canvases[i].occupied && m_canvases[i].entry.id == canvasId) {
            return &m_canvases[i];
        }
    }
    return nullptr;
}

const CanvasComposer::CanvasSlot* CanvasComposer::FindCanvasSlot(uint16_t canvasId) const noexcept {
    for (size_t i = 0; i < m_canvases.Size(); ++i) {
        if (m_canvases[i].occupied && m_canvases[i].entry.id == canvasId) {
            return &m_canvases[i];
        }
    }
    return nullptr;
}

OffscreenCompositeSlot* CanvasComposer::FindOffscreenSlotMutable(uint16_t slotId) noexcept {
    for (size_t i = 0; i < m_offscreenSlots.Size(); ++i) {
        if (m_offscreenSlots[i].occupied && m_offscreenSlots[i].slotId == slotId) {
            return &m_offscreenSlots[i];
        }
    }
    return nullptr;
}

const OffscreenCompositeSlot* CanvasComposer::FindOffscreenSlot(uint16_t slotId) const noexcept {
    for (size_t i = 0; i < m_offscreenSlots.Size(); ++i) {
        if (m_offscreenSlots[i].occupied && m_offscreenSlots[i].slotId == slotId) {
            return &m_offscreenSlots[i];
        }
    }
    return nullptr;
}

Result<void> CanvasComposer::RegisterCanvas(uint16_t canvasId, int32_t canvasOrder, CanvasKind kind,
                                            uint16_t viewportId, uint32_t visibilityMask) noexcept {
    if (canvasId == 0u || viewportId == 0u) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::InvalidArgument, "canvasId and viewportId must be > 0", 1));
    }
    if (FindCanvasSlot(canvasId) != nullptr) {
        return Result<void>::Failure(
            MakeCanvasError(ErrorCode::AlreadyExists, "duplicate canvas ID registration rejected", canvasId));
    }
    for (size_t i = 0; i < m_canvases.Size(); ++i) {
        if (!m_canvases[i].occupied) {
            CanvasEntry2D entry;
            entry.id = canvasId;
            entry.canvasOrder = canvasOrder;
            entry.creationOrder = m_nextCreationOrder++;
            entry.kind = kind;
            entry.viewportId = viewportId;
            entry.visibilityMask = visibilityMask;
            entry.projectionToScreen = Mat3::Identity();
            entry.screenToNdc = BuildScreenToNdc(entry.screenLogicalSize.x, entry.screenLogicalSize.y);
            entry.cameraBound = false;
            entry.active = true;
            m_canvases[i].occupied = true;
            m_canvases[i].entry = entry;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeCanvasError(ErrorCode::OutOfCapacity, "canvas table full", 2));
}

Result<void> CanvasComposer::RegisterWorldCanvas(uint16_t canvasId, uint16_t viewportId, int32_t canvasOrder) noexcept {
    return RegisterCanvas(canvasId, canvasOrder, CanvasKind::World, viewportId);
}

Result<void> CanvasComposer::RegisterScreenCanvas(uint16_t canvasId, uint16_t viewportId, int32_t canvasOrder) noexcept {
    return RegisterCanvas(canvasId, canvasOrder, CanvasKind::Screen, viewportId);
}

Result<void> CanvasComposer::UnregisterCanvas(uint16_t canvasId) noexcept {
    CanvasSlot* slot = FindCanvasSlot(canvasId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::NotFound, "canvas not found", canvasId));
    }
    slot->occupied = false;
    slot->entry = CanvasEntry2D{};
    return Result<void>::Success();
}

const CanvasEntry2D* CanvasComposer::FindCanvas(uint16_t canvasId) const noexcept {
    const CanvasSlot* slot = FindCanvasSlot(canvasId);
    return slot != nullptr ? &slot->entry : nullptr;
}

uint32_t CanvasComposer::CanvasCount() const noexcept {
    uint32_t count = 0u;
    for (size_t i = 0; i < m_canvases.Size(); ++i) {
        if (m_canvases[i].occupied) {
            ++count;
        }
    }
    return count;
}

Result<void> CanvasComposer::BindCameraSnapshot(uint16_t canvasId, const camera::Camera2DSnapshot& snapshot,
                                                camera::CameraSample sample) noexcept {
    CanvasSlot* slot = FindCanvasSlot(canvasId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::NotFound, "canvas not registered", canvasId));
    }
    if (!snapshot.valid || !snapshot.layout.active || snapshot.layout.minimized) {
        return Result<void>::Failure(
            MakeCanvasError(ErrorCode::InvalidState, "camera snapshot is inactive or minimized", 1));
    }
    const Vec2 surfSize = snapshot.layout.surfaceLogicalSize;
    if (!(surfSize.x > 0.0f) || !(surfSize.y > 0.0f)) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::InvalidState, "surface logical size is empty", 2));
    }

    CanvasEntry2D& entry = slot->entry;
    entry.screenLogicalSize = surfSize;
    entry.effectiveDpr = snapshot.layout.effectiveDpr;
    entry.safeArea = snapshot.layout.effectiveRect;

    if (entry.kind == CanvasKind::World) {
        const bool isFixed = (sample == camera::CameraSample::FixedTick);
        const camera::ViewProj2D& vp = isFixed ? snapshot.fixedViewProj : snapshot.visualViewProj;
        const camera::Camera2DState& camState = isFixed ? snapshot.fixedState : snapshot.visualState;
        if (!vp.valid) {
            return Result<void>::Failure(
                MakeCanvasError(ErrorCode::SingularMatrix, "camera ViewProj2D is invalid", 3));
        }
        entry.projectionToScreen = vp.worldToScreen;
        entry.screenToNdc = vp.worldToNdc;
        entry.cameraPosition = camState.position;
        entry.cameraZoom = camState.zoom;
        entry.cameraRotation = camState.rotation;
        entry.interpolationAlpha = isFixed ? 1.0f : snapshot.interpolationAlpha;
        entry.nearZ = camState.nearZ;
        entry.farZ = camState.farZ;
        entry.cameraBound = true;
    } else {
        // ScreenCanvas / Offscreen uses screen ortho ONLY; independent of Camera2D position/rotation/zoom.
        entry.projectionToScreen = Mat3::Identity();
        entry.screenToNdc = BuildScreenToNdc(surfSize.x, surfSize.y);
        entry.cameraPosition = Vec2(surfSize.x * 0.5f, surfSize.y * 0.5f);
        entry.cameraZoom = 1.0f;
        entry.cameraRotation = 0.0f;
        entry.interpolationAlpha = 1.0f;
        entry.nearZ = -1000.0f;
        entry.farZ = 1000.0f;
        entry.cameraBound = true;
    }
    return Result<void>::Success();
}

Result<void> CanvasComposer::BindInterpolatedCamera(uint16_t canvasId, const camera::Camera2DState& prevFixed,
                                                    const camera::Camera2DState& currFixed,
                                                    const camera::ScreenLayout& layout,
                                                    float interpolationAlpha) noexcept {
    CanvasSlot* slot = FindCanvasSlot(canvasId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::NotFound, "canvas not registered", canvasId));
    }
    if (!layout.active || layout.minimized || !(layout.surfaceLogicalSize.x > 0.0f) ||
        !(layout.surfaceLogicalSize.y > 0.0f)) {
        return Result<void>::Failure(
            MakeCanvasError(ErrorCode::InvalidState, "screen layout is inactive, minimized, or empty", 1));
    }

    CanvasEntry2D& entry = slot->entry;
    entry.screenLogicalSize = layout.surfaceLogicalSize;
    entry.effectiveDpr = layout.effectiveDpr;
    entry.safeArea = layout.effectiveRect;

    if (entry.kind == CanvasKind::World) {
        Vec2 interpPos{};
        float interpRot = 0.0f;
        float interpZoom = 1.0f;
        const Result<void> interpRes =
            InterpolateCamera2DParams(prevFixed.position, prevFixed.rotation, prevFixed.zoom, currFixed.position,
                                      currFixed.rotation, currFixed.zoom, interpolationAlpha, interpPos, interpRot,
                                      interpZoom);
        if (interpRes.IsErr()) {
            return interpRes;
        }
        camera::Camera2DState interpState = currFixed;
        interpState.position = interpPos;
        interpState.rotation = interpRot;
        interpState.zoom = interpZoom;
        const Result<camera::ViewProj2D> vp = camera::BuildViewProj2D(layout, interpState, currFixed.pixelSnap);
        if (vp.IsErr()) {
            return Result<void>::Failure(vp.GetError());
        }
        entry.projectionToScreen = vp.Value().worldToScreen;
        entry.screenToNdc = vp.Value().worldToNdc;
        entry.cameraPosition = interpPos;
        entry.cameraZoom = interpZoom;
        entry.cameraRotation = interpRot;
        entry.interpolationAlpha = interpolationAlpha;
        entry.nearZ = currFixed.nearZ;
        entry.farZ = currFixed.farZ;
        entry.cameraBound = true;
    } else {
        entry.projectionToScreen = Mat3::Identity();
        entry.screenToNdc = BuildScreenToNdc(layout.surfaceLogicalSize.x, layout.surfaceLogicalSize.y);
        entry.cameraPosition = Vec2(layout.surfaceLogicalSize.x * 0.5f, layout.surfaceLogicalSize.y * 0.5f);
        entry.cameraZoom = 1.0f;
        entry.cameraRotation = 0.0f;
        entry.interpolationAlpha = 1.0f;
        entry.nearZ = -1000.0f;
        entry.farZ = 1000.0f;
        entry.cameraBound = true;
    }
    return Result<void>::Success();
}

Result<void> CanvasComposer::BuildCanvasCameraUbo(uint16_t canvasId, bool flipV,
                                                  Camera2DUboData& out) const noexcept {
    const CanvasSlot* slot = FindCanvasSlot(canvasId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::NotFound, "canvas not registered", canvasId));
    }
    const CanvasEntry2D& e = slot->entry;
    if (!(e.screenLogicalSize.x > 0.0f) || !(e.screenLogicalSize.y > 0.0f)) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::InvalidState, "canvas logical size is empty", 1));
    }
    out = BuildCamera2DUboFromMat3(e.screenToNdc, e.screenLogicalSize, e.cameraPosition, e.cameraZoom, e.cameraRotation,
                                   e.interpolationAlpha, flipV, e.nearZ, e.farZ, e.safeArea);
    return Result<void>::Success();
}

Result<void> CanvasComposer::BuildInterpolatedCameraUbo(const camera::Camera2DState& prevFixed,
                                                        const camera::Camera2DState& currFixed,
                                                        const camera::ScreenLayout& layout, float interpolationAlpha,
                                                        bool flipV, Camera2DUboData& out) noexcept {
    if (!layout.active || layout.minimized || !(layout.surfaceLogicalSize.x > 0.0f) ||
        !(layout.surfaceLogicalSize.y > 0.0f)) {
        return Result<void>::Failure(
            MakeCanvasError(ErrorCode::InvalidState, "screen layout is inactive, minimized, or empty", 1));
    }
    Vec2 interpPos{};
    float interpRot = 0.0f;
    float interpZoom = 1.0f;
    const Result<void> interpRes =
        InterpolateCamera2DParams(prevFixed.position, prevFixed.rotation, prevFixed.zoom, currFixed.position,
                                  currFixed.rotation, currFixed.zoom, interpolationAlpha, interpPos, interpRot,
                                  interpZoom);
    if (interpRes.IsErr()) {
        return interpRes;
    }
    camera::Camera2DState interpState = currFixed;
    interpState.position = interpPos;
    interpState.rotation = interpRot;
    interpState.zoom = interpZoom;
    const Result<camera::ViewProj2D> vp = camera::BuildViewProj2D(layout, interpState, currFixed.pixelSnap);
    if (vp.IsErr()) {
        return Result<void>::Failure(vp.GetError());
    }
    out = BuildCamera2DUboFromMat3(vp.Value().worldToNdc, layout.surfaceLogicalSize, interpPos, interpZoom, interpRot,
                                   interpolationAlpha, flipV, currFixed.nearZ, currFixed.farZ, layout.effectiveRect);
    return Result<void>::Success();
}

Result<Vec2> CanvasComposer::ProjectPoint(uint16_t canvasId, Vec2 canvasPoint) const noexcept {
    const CanvasSlot* slot = FindCanvasSlot(canvasId);
    if (slot == nullptr) {
        return Result<Vec2>::Failure(MakeCanvasError(ErrorCode::NotFound, "canvas not registered", canvasId));
    }
    if (!IsFiniteFloat2D(canvasPoint.x) || !IsFiniteFloat2D(canvasPoint.y)) {
        return Result<Vec2>::Failure(MakeCanvasError(ErrorCode::InvalidArgument, "non-finite point", 1));
    }
    return Result<Vec2>::Success(slot->entry.projectionToScreen.ApplyPoint(canvasPoint));
}

Result<void> CanvasComposer::ActivateCanvas(Graphics2D& graphics, uint16_t canvasId) const noexcept {
    const CanvasSlot* slot = FindCanvasSlot(canvasId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::NotFound, "canvas not registered", canvasId));
    }
    const CanvasEntry2D& e = slot->entry;
    graphics.SetActiveCanvas(e.id, e.canvasOrder, e.creationOrder, e.viewportId);
    return Result<void>::Success();
}

Result<uint32_t> CanvasComposer::CollectOrderedCanvasIds(Span<uint16_t> outIds) const noexcept {
    const uint32_t count = CanvasCount();
    if (outIds.Size() < count) {
        return Result<uint32_t>::Failure(MakeCanvasError(ErrorCode::BufferTooSmall, "canvas id output span too small", 1));
    }
    FixedArray<const CanvasEntry2D*, kMaxCanvases> entries{};
    uint32_t n = 0u;
    for (size_t i = 0; i < m_canvases.Size(); ++i) {
        if (m_canvases[i].occupied) {
            entries[n++] = &m_canvases[i].entry;
        }
    }
    // Insertion sort by (canvasOrder, creationOrder).
    for (uint32_t i = 1; i < n; ++i) {
        const CanvasEntry2D* key = entries[i];
        uint32_t j = i;
        while (j > 0u) {
            const CanvasEntry2D* prev = entries[j - 1u];
            const bool greater = (prev->canvasOrder > key->canvasOrder) ||
                                 (prev->canvasOrder == key->canvasOrder && prev->creationOrder > key->creationOrder);
            if (!greater) {
                break;
            }
            entries[j] = prev;
            --j;
        }
        entries[j] = key;
    }
    for (uint32_t i = 0; i < n; ++i) {
        outIds[i] = entries[i]->id;
    }
    return Result<uint32_t>::Success(n);
}

Result<void> CanvasComposer::ProjectEntityAnchor(const SceneWorld& world, EntityHandle target, Vec2 worldOffset,
                                                 bool entityVisible, const camera::Camera2DSystem& cameraSystem,
                                                 const camera::SnapshotToken& token, camera::CameraSample sample,
                                                 WorldAnchorProjection2D& out) noexcept {
    out = WorldAnchorProjection2D{};
    if (!IsFiniteFloat2D(worldOffset.x) || !IsFiniteFloat2D(worldOffset.y)) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::InvalidArgument, "anchor offset is non-finite", 1));
    }
    if (!entityVisible || !target.IsValid() || !world.Entities().IsAlive(target) || world.Entities().Pending(target)) {
        out.visible = false;
        out.insideViewport = false;
        return Result<void>::Success();
    }
    const HierarchyComponent* node = world.Tree().Get(target);
    if (node == nullptr) {
        out.visible = false;
        out.insideViewport = false;
        return Result<void>::Success();
    }
    const Vec2 worldAnchor = node->worldMatrix.Apply(worldOffset);
    const Result<camera::ProjectedPoint2D> projected = cameraSystem.WorldToScreen2D(token, worldAnchor, sample);
    if (projected.IsErr()) {
        return Result<void>::Failure(projected.GetError());
    }
    out.targetEntity = world.Id(target);
    out.worldAnchor = worldAnchor;
    out.screenAnchor = projected.Value().screenLogicalPos;
    out.designAnchor = projected.Value().designCanvasPos;
    out.insideViewport = projected.Value().insideViewport;
    out.visible = projected.Value().insideViewport;
    return Result<void>::Success();
}

Result<uint64_t> CanvasComposer::CreateOffscreenTarget(rhi::IDevice& device, uint16_t slotId, rhi::Extent2D extent,
                                                       float dpr, rhi::Format colorFormat, bool hasDepth) noexcept {
    if (slotId == 0u || extent.width == 0u || extent.height == 0u || !IsFiniteFloat2D(dpr) || !(dpr > 0.0f)) {
        return Result<uint64_t>::Failure(
            MakeCanvasError(ErrorCode::InvalidArgument, "invalid offscreen target parameters", 1));
    }
    if (FindOffscreenSlotMutable(slotId) != nullptr) {
        return Result<uint64_t>::Failure(
            MakeCanvasError(ErrorCode::AlreadyExists, "offscreen target slot already exists", slotId));
    }
    for (size_t i = 0; i < m_offscreenSlots.Size(); ++i) {
        if (!m_offscreenSlots[i].occupied) {
            RenderTargetDesc desc;
            desc.extent = extent;
            desc.colorFormat = colorFormat;
            desc.hasDepth = hasDepth;
            desc.sampleCount = 1u;

            RenderTarget target;
            const Result<void> created = target.Create(device, desc);
            if (created.IsErr()) {
                return Result<uint64_t>::Failure(created.GetError());
            }
            OffscreenCompositeSlot& slot = m_offscreenSlots[i];
            slot.slotId = slotId;
            slot.occupied = true;
            slot.rebuilding = false;
            slot.colorTexture = target.ColorTexture();
            slot.colorView = target.ColorView();
            slot.extent = extent;
            slot.colorFormat = colorFormat;
            slot.dpr = dpr;
            slot.generation = 1u;
            slot.target = std::move(target);
            return Result<uint64_t>::Success(slot.generation);
        }
    }
    return Result<uint64_t>::Failure(MakeCanvasError(ErrorCode::OutOfCapacity, "offscreen slot table full", 2));
}

Result<void> CanvasComposer::BeginRebuildOffscreenTarget(rhi::IDevice& device, uint16_t slotId) noexcept {
    OffscreenCompositeSlot* slot = FindOffscreenSlotMutable(slotId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::NotFound, "offscreen slot not found", slotId));
    }
    if (slot->rebuilding) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::InvalidState, "offscreen slot already rebuilding", 1));
    }
    slot->rebuilding = true;
    const Result<void> destroyed = slot->target.Destroy(device);
    slot->colorTexture = rhi::TextureHandle{};
    slot->colorView = rhi::TextureViewHandle{};
    slot->extent = rhi::Extent2D{0u, 0u};
    return destroyed;
}

Result<uint64_t> CanvasComposer::CompleteRebuildOffscreenTarget(rhi::IDevice& device, uint16_t slotId,
                                                                rhi::Extent2D newExtent, float newDpr,
                                                                rhi::Format colorFormat, bool hasDepth) noexcept {
    OffscreenCompositeSlot* slot = FindOffscreenSlotMutable(slotId);
    if (slot == nullptr) {
        return Result<uint64_t>::Failure(MakeCanvasError(ErrorCode::NotFound, "offscreen slot not found", slotId));
    }
    if (!slot->rebuilding) {
        return Result<uint64_t>::Failure(
            MakeCanvasError(ErrorCode::InvalidState, "offscreen slot is not in rebuilding state", 1));
    }
    if (newExtent.width == 0u || newExtent.height == 0u || !IsFiniteFloat2D(newDpr) || !(newDpr > 0.0f)) {
        return Result<uint64_t>::Failure(
            MakeCanvasError(ErrorCode::InvalidArgument, "invalid rebuild offscreen target parameters", 2));
    }
    RenderTargetDesc desc;
    desc.extent = newExtent;
    desc.colorFormat = colorFormat;
    desc.hasDepth = hasDepth;
    desc.sampleCount = 1u;

    RenderTarget next;
    const Result<void> created = next.Create(device, desc);
    if (created.IsErr()) {
        return Result<uint64_t>::Failure(created.GetError());
    }
    slot->colorTexture = next.ColorTexture();
    slot->colorView = next.ColorView();
    slot->extent = newExtent;
    slot->colorFormat = colorFormat;
    slot->dpr = newDpr;
    slot->generation += 1u;
    slot->rebuilding = false;
    slot->target = std::move(next);
    return Result<uint64_t>::Success(slot->generation);
}

Result<void> CanvasComposer::DestroyOffscreenTarget(rhi::IDevice& device, uint16_t slotId) noexcept {
    OffscreenCompositeSlot* slot = FindOffscreenSlotMutable(slotId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::NotFound, "offscreen slot not found", slotId));
    }
    const Result<void> destroyed = slot->target.Destroy(device);
    slot->occupied = false;
    slot->rebuilding = false;
    slot->slotId = 0u;
    slot->colorTexture = rhi::TextureHandle{};
    slot->colorView = rhi::TextureViewHandle{};
    slot->extent = rhi::Extent2D{0u, 0u};
    slot->generation = 0u;
    return destroyed;
}

Result<void> CanvasComposer::BuildOffscreenCompositePlan(rhi::IDevice& device, uint16_t slotId,
                                                         rhi::TextureHandle expectedTexture,
                                                         uint64_t expectedGeneration, rhi::Extent2D mainViewportExtent,
                                                         float mainDpr, CompositeDrawPlan& out) const noexcept {
    out = CompositeDrawPlan{};
    if (mainViewportExtent.width == 0u || mainViewportExtent.height == 0u || !IsFiniteFloat2D(mainDpr) ||
        !(mainDpr > 0.0f)) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::InvalidArgument, "invalid main viewport extent or DPR", 1));
    }
    const OffscreenCompositeSlot* slot = FindOffscreenSlot(slotId);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeCanvasError(ErrorCode::NotFound, "offscreen slot not found", slotId));
    }
    // Never read old freed page/texture during rebuild (CAN-03).
    if (slot->rebuilding || !slot->target.IsValid() || !slot->colorTexture.IsValid()) {
        return Result<void>::Failure(
            MakeCanvasError(ErrorCode::InvalidState, "offscreen target is rebuilding or not live", 2));
    }
    if (expectedGeneration != slot->generation || expectedTexture != slot->colorTexture) {
        return Result<void>::Failure(
            MakeCanvasError(ErrorCode::StaleLease, "stale offscreen texture handle or generation rejected", 3));
    }
    // Verify handle is still alive on the RHI device.
    const Result<rhi::NormalizedTextureDesc> desc = device.GetTextureDesc(slot->colorTexture);
    if (desc.IsErr()) {
        return Result<void>::Failure(
            MakeCanvasError(ErrorCode::InvalidHandle, "offscreen texture handle no longer alive on device", 4));
    }

    const float mainLogicalW = static_cast<float>(mainViewportExtent.width) / mainDpr;
    const float mainLogicalH = static_cast<float>(mainViewportExtent.height) / mainDpr;
    out.slotId = slotId;
    out.sourceTexture = slot->colorTexture;
    out.sourceView = slot->colorView;
    out.sourceGeneration = slot->generation;
    out.offscreenExtent = slot->extent;
    out.mainViewportExtent = mainViewportExtent;
    out.dstRect = Rect2(Vec2(0.0f, 0.0f), Vec2(mainLogicalW, mainLogicalH));
    out.uvRect = Rect2(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
    out.offscreenDpr = slot->dpr;
    out.mainDpr = mainDpr;
    out.scaleX = static_cast<float>(mainViewportExtent.width) / static_cast<float>(slot->extent.width);
    out.scaleY = static_cast<float>(mainViewportExtent.height) / static_cast<float>(slot->extent.height);
    out.pixelExact = (slot->extent.width == mainViewportExtent.width &&
                      slot->extent.height == mainViewportExtent.height && AbsFloat(slot->dpr - mainDpr) <= 1e-4f);
    return Result<void>::Success();
}

Result<void> CanvasComposer::EmitOffscreenComposite(Graphics2D& graphics, uint16_t mainCanvasId,
                                                    const CompositeDrawPlan& plan, float zDepth, uint32_t tintRGBA,
                                                    const DrawSubmitOptions& options) const noexcept {
    if (!plan.sourceTexture.IsValid() || plan.dstRect.IsEmpty()) {
        return Result<void>::Failure(
            MakeCanvasError(ErrorCode::InvalidArgument, "invalid offscreen composite plan", 1));
    }
    const Result<void> act = ActivateCanvas(graphics, mainCanvasId);
    if (act.IsErr()) {
        return act;
    }
    return graphics.DrawImage(plan.sourceTexture, plan.uvRect, plan.dstRect, 0.0f, zDepth, tintRGBA, options);
}

} // namespace nova::render
