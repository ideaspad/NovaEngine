#include "graphics2d.hpp"

#include <cmath>
#include <cstring>

namespace nova::render {

namespace {

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
[[nodiscard]] inline Error MakeGraphicsError(ErrorCode code, const char*, uint32_t position = 0u) noexcept {
    return Error{code, StringView{}, StringView{}, position};
}
#else
[[nodiscard]] Error MakeGraphicsError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.Graphics2D"), StringView(message), position};
}
#endif

[[nodiscard]] float MinF(float a, float b) noexcept { return a < b ? a : b; }
[[nodiscard]] float MaxF(float a, float b) noexcept { return a > b ? a : b; }
[[nodiscard]] int64_t MinI64(int64_t a, int64_t b) noexcept { return a < b ? a : b; }
[[nodiscard]] int64_t MaxI64(int64_t a, int64_t b) noexcept { return a > b ? a : b; }

[[nodiscard]] size_t NextGrowthCapacity(size_t current, size_t needed) noexcept {
    size_t next = current > 0 ? current : 64u;
    while (next < needed) {
        if (next > (static_cast<size_t>(-1) / 2u)) {
            return needed;
        }
        next *= 2u;
    }
    return next;
}

[[nodiscard]] uint64_t HashEntityUUID(EntityUUID uuid) noexcept {
    const uint64_t words[2] = {uuid.high, uuid.low};
    return Hash64(words, sizeof(words), UINT64_C(0x454E5432));
}

[[nodiscard]] ClipState2D IntersectClipStates(const ClipState2D& parent, const ClipState2D& child) noexcept {
    ClipState2D out;
    if (parent.empty || child.empty || parent.rect.width == 0u || parent.rect.height == 0u ||
        child.rect.width == 0u || child.rect.height == 0u) {
        out.empty = true;
        return out;
    }
    const int64_t px0 = static_cast<int64_t>(parent.rect.x);
    const int64_t py0 = static_cast<int64_t>(parent.rect.y);
    const int64_t px1 = px0 + static_cast<int64_t>(parent.rect.width);
    const int64_t py1 = py0 + static_cast<int64_t>(parent.rect.height);

    const int64_t cx0 = static_cast<int64_t>(child.rect.x);
    const int64_t cy0 = static_cast<int64_t>(child.rect.y);
    const int64_t cx1 = cx0 + static_cast<int64_t>(child.rect.width);
    const int64_t cy1 = cy0 + static_cast<int64_t>(child.rect.height);

    const int64_t ix0 = MaxI64(px0, cx0);
    const int64_t iy0 = MaxI64(py0, cy0);
    const int64_t ix1 = MinI64(px1, cx1);
    const int64_t iy1 = MinI64(py1, cy1);

    if (ix1 <= ix0 || iy1 <= iy0) {
        out.rect.x = static_cast<int32_t>(ix0);
        out.rect.y = static_cast<int32_t>(iy0);
        out.rect.width = 0u;
        out.rect.height = 0u;
        out.empty = true;
        return out;
    }
    out.rect.x = static_cast<int32_t>(ix0);
    out.rect.y = static_cast<int32_t>(iy0);
    out.rect.width = static_cast<uint32_t>(ix1 - ix0);
    out.rect.height = static_cast<uint32_t>(iy1 - iy0);
    out.empty = false;
    return out;
}

} // namespace

Rect2 ComputeTransformedRectBounds2D(const Transform2D& worldTransform, const Rect2& localRect) noexcept {
    const Vec2 p0 = worldTransform.Apply(Vec2(localRect.position.x, localRect.position.y));
    const Vec2 p1 = worldTransform.Apply(Vec2(localRect.position.x + localRect.size.x, localRect.position.y));
    const Vec2 p2 =
        worldTransform.Apply(Vec2(localRect.position.x + localRect.size.x, localRect.position.y + localRect.size.y));
    const Vec2 p3 = worldTransform.Apply(Vec2(localRect.position.x, localRect.position.y + localRect.size.y));

    const float minX = MinF(MinF(p0.x, p1.x), MinF(p2.x, p3.x));
    const float maxX = MaxF(MaxF(p0.x, p1.x), MaxF(p2.x, p3.x));
    const float minY = MinF(MinF(p0.y, p1.y), MinF(p2.y, p3.y));
    const float maxY = MaxF(MaxF(p0.y, p1.y), MaxF(p2.y, p3.y));
    return Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY));
}

Result<ViewBounds2D> ComputeCameraViewBounds2D(const camera::Camera2DSnapshot& snapshot,
                                               camera::CameraSample sample) noexcept {
    if (!snapshot.valid || !snapshot.layout.active || snapshot.layout.minimized) {
        return Result<ViewBounds2D>::Failure(
            MakeGraphicsError(ErrorCode::InvalidState, "camera snapshot is inactive or minimized", 1));
    }
    const camera::ViewProj2D& vp =
        sample == camera::CameraSample::FixedTick ? snapshot.fixedViewProj : snapshot.visualViewProj;
    if (!vp.valid) {
        return Result<ViewBounds2D>::Failure(
            MakeGraphicsError(ErrorCode::SingularMatrix, "camera ViewProj2D is invalid", 2));
    }
    const Rect2& screenRect = snapshot.layout.effectiveRect;
    if (screenRect.IsEmpty()) {
        return Result<ViewBounds2D>::Failure(
            MakeGraphicsError(ErrorCode::InvalidState, "camera effectiveRect is empty", 3));
    }
    const Vec2 s0(screenRect.position.x, screenRect.position.y);
    const Vec2 s1(screenRect.position.x + screenRect.size.x, screenRect.position.y);
    const Vec2 s2(screenRect.position.x + screenRect.size.x, screenRect.position.y + screenRect.size.y);
    const Vec2 s3(screenRect.position.x, screenRect.position.y + screenRect.size.y);

    ViewBounds2D out;
    out.worldCorners[0] = vp.screenToWorld.ApplyPoint(s0);
    out.worldCorners[1] = vp.screenToWorld.ApplyPoint(s1);
    out.worldCorners[2] = vp.screenToWorld.ApplyPoint(s2);
    out.worldCorners[3] = vp.screenToWorld.ApplyPoint(s3);

    float minX = out.worldCorners[0].x;
    float maxX = out.worldCorners[0].x;
    float minY = out.worldCorners[0].y;
    float maxY = out.worldCorners[0].y;
    for (size_t i = 1; i < 4; ++i) {
        if (!IsFiniteFloat2D(out.worldCorners[i].x) || !IsFiniteFloat2D(out.worldCorners[i].y)) {
            return Result<ViewBounds2D>::Failure(
                MakeGraphicsError(ErrorCode::SingularMatrix, "camera corner projection is non-finite", 4));
        }
        minX = MinF(minX, out.worldCorners[i].x);
        maxX = MaxF(maxX, out.worldCorners[i].x);
        minY = MinF(minY, out.worldCorners[i].y);
        maxY = MaxF(maxY, out.worldCorners[i].y);
    }
    out.worldAabb = Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY));
    out.valid = true;
    return Result<ViewBounds2D>::Success(out);
}

bool IsBoundsVisible2D(const Rect2& worldBounds, const ViewBounds2D& view) noexcept {
    if (!view.valid) {
        return false;
    }
    // Inclusive AABB overlap test: edge-intersecting sprites are RETAINED;
    // strictly separated sprites emit zero items/batches.
    const float aMinX = worldBounds.position.x;
    const float aMinY = worldBounds.position.y;
    const float aMaxX = worldBounds.position.x + worldBounds.size.x;
    const float aMaxY = worldBounds.position.y + worldBounds.size.y;

    const float vMinX = view.worldAabb.position.x;
    const float vMinY = view.worldAabb.position.y;
    const float vMaxX = view.worldAabb.position.x + view.worldAabb.size.x;
    const float vMaxY = view.worldAabb.position.y + view.worldAabb.size.y;

    if (aMaxX < vMinX || aMinX > vMaxX || aMaxY < vMinY || aMinY > vMaxY) {
        return false;
    }

    // Separating Axis Test against the oriented camera frustum edges (handles rotated cameras accurately).
    const Vec2 boxCorners[4] = {
        Vec2(aMinX, aMinY),
        Vec2(aMaxX, aMinY),
        Vec2(aMaxX, aMaxY),
        Vec2(aMinX, aMaxY),
    };
    for (size_t edge = 0; edge < 4; ++edge) {
        const Vec2 a = view.worldCorners[edge];
        const Vec2 b = view.worldCorners[(edge + 1u) & 3u];
        const Vec2 axis(-(b.y - a.y), b.x - a.x);
        if (axis.LengthSquared() <= 1e-12f) {
            continue;
        }
        float vProjMin = view.worldCorners[0].Dot(axis);
        float vProjMax = vProjMin;
        for (size_t i = 1; i < 4; ++i) {
            const float p = view.worldCorners[i].Dot(axis);
            vProjMin = MinF(vProjMin, p);
            vProjMax = MaxF(vProjMax, p);
        }
        float bProjMin = boxCorners[0].Dot(axis);
        float bProjMax = bProjMin;
        for (size_t i = 1; i < 4; ++i) {
            const float p = boxCorners[i].Dot(axis);
            bProjMin = MinF(bProjMin, p);
            bProjMax = MaxF(bProjMax, p);
        }
        if (bProjMax < vProjMin || bProjMin > vProjMax) {
            return false;
        }
    }
    return true;
}

Result<void> FrozenScene2DSnapshot::ExtractFromScene(const SceneWorld& world, Span<const SceneSpriteBinding> bindings,
                                                     AllocatorContext allocator, ClockSource clock) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::InvalidArgument, "invalid allocator for extract", 1));
    }
    const uint64_t startNs = clock.IsAvailable() ? clock.NowNs() : 0u;
    Array<FrozenSpriteRecord> records(allocator);
    if (!bindings.IsEmpty() && !records.Reserve(bindings.Size())) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfMemory, "frozen snapshot reserve failed", 2));
    }

    for (size_t i = 0; i < bindings.Size(); ++i) {
        const SceneSpriteBinding& binding = bindings[i];
        if (!binding.visual.visible) {
            continue;
        }
        if (!world.Entities().IsAlive(binding.entity) || world.Entities().Pending(binding.entity)) {
            continue;
        }
        const HierarchyComponent* node = world.Tree().Get(binding.entity);
        if (node == nullptr) {
            continue;
        }
        const EntityUUID uuid = world.Id(binding.entity);
        if (!uuid.Valid()) {
            continue;
        }
        FrozenSpriteRecord rec;
        rec.entityId = uuid;
        rec.entityStableId = HashEntityUUID(uuid);
        rec.stableOrder = binding.stableOrder != 0u ? binding.stableOrder : binding.entity.raw;
        rec.worldTransform = node->worldMatrix;
        rec.visual = binding.visual;

        const Vec2 origin(-binding.visual.pivot.x * binding.visual.size.x,
                          -binding.visual.pivot.y * binding.visual.size.y);
        const Rect2 localRect(origin, binding.visual.size);
        rec.worldBounds = ComputeTransformedRectBounds2D(rec.worldTransform, localRect);

        if (!records.TryPushBack(rec)) {
            return Result<void>::Failure(
                MakeGraphicsError(ErrorCode::OutOfCapacity, "frozen snapshot push failed", 3));
        }
    }

    m_records = std::move(records);
    m_sourceWorldKey = world.Key();
    m_lastExtractCopyBytes = static_cast<uint64_t>(m_records.Size()) * sizeof(FrozenSpriteRecord);
    if (clock.IsAvailable()) {
        const uint64_t endNs = clock.NowNs();
        m_lastExtractTimeNs = OptionalMetric<uint64_t>::Available(endNs >= startNs ? endNs - startNs : 0u);
    } else {
        m_lastExtractTimeNs = OptionalMetric<uint64_t>::Unavailable();
    }
    return Result<void>::Success();
}

Result<void> Graphics2D::Initialize(AllocatorContext allocator, size_t initialItemCapacity,
                                    size_t initialVertexCapacity, size_t initialIndexCapacity) noexcept {
    if (!allocator.IsValid()) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::InvalidArgument, "invalid allocator for Graphics2D", 1));
    }
    m_allocator = allocator;
    m_items = Array<DrawItem2D>(allocator);
    m_instances = Array<Instance2D>(allocator);
    m_inlineParams = Array<uint32_t>(allocator);
    m_meshes = Array<RecordedMeshPayload>(allocator);
    m_meshVertices = Array<Vertex2D>(allocator);
    m_meshIndices16 = Array<uint16_t>(allocator);
    m_meshIndices32 = Array<uint32_t>(allocator);
    m_analyticPayloads = Array<RecordedAnalyticPayload>(allocator);
    m_clipTable = Array<ClipState2D>(allocator);
    m_clipLookup = FlatHashMap<ClipState2D, uint32_t>(allocator);

    if ((initialItemCapacity > 0 && (!m_items.Reserve(initialItemCapacity) || !m_instances.Reserve(initialItemCapacity))) ||
        !m_inlineParams.Reserve(64u) || !m_meshes.Reserve(64u) || !m_analyticPayloads.Reserve(32u) ||
        (initialVertexCapacity > 0 && !m_meshVertices.Reserve(initialVertexCapacity)) ||
        (initialIndexCapacity > 0 && !m_meshIndices16.Reserve(initialIndexCapacity)) ||
        !m_meshIndices32.Reserve(64u) || !m_clipTable.Reserve(64u)) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfMemory, "Graphics2D initial reserve failed", 2));
    }
    m_initialized = true;
    BeginFrame();
    return Result<void>::Success();
}

void Graphics2D::BeginFrame() noexcept {
    m_items.Clear();
    m_instances.Clear();
    m_inlineParams.Clear();
    m_meshes.Clear();
    m_meshVertices.Clear();
    m_meshIndices16.Clear();
    m_meshIndices32.Clear();
    m_analyticPayloads.Clear();
    m_clipTable.Clear();
    m_clipLookup.Clear();
    m_nextStableOrder = 1u;
    m_culledCount = 0u;
    m_skippedEmptyAtlasCount = 0u;
    m_shearFallbackCount = 0u;
    m_cpuCopyBytes = 0u;
    ResetState();
}

void Graphics2D::ResetState() noexcept {
    m_transformStack[0] = Mat3::Identity();
    m_transformDepth = 1u;
    m_opacityStack[0] = 1.0f;
    m_opacityDepth = 1u;
    m_clipDepth = 0u;
}

void Graphics2D::SetActiveCanvas(uint16_t canvasId, int32_t canvasOrder, uint32_t canvasCreateOrder,
                                 uint16_t viewportId) noexcept {
    m_activeCanvasId = canvasId;
    m_activeCanvasOrder = canvasOrder;
    m_activeCanvasCreateOrder = canvasCreateOrder;
    m_activeViewportId = viewportId;
}

void Graphics2D::SetDefaultPipelines(rhi::RenderPipelineHandle instancedPipeline,
                                     rhi::RenderPipelineHandle meshPipeline) noexcept {
    m_defaultInstancedPipeline = instancedPipeline;
    m_defaultMeshPipeline = meshPipeline;
}

void Graphics2D::SetBlendPipelines(const BlendPipelineSet2D& instancedPipelines,
                                   const BlendPipelineSet2D& meshPipelines) noexcept {
    m_instancedBlendPipelines = instancedPipelines;
    m_meshBlendPipelines = meshPipelines;
}

rhi::RenderPipelineHandle Graphics2D::ResolveInstancedPipeline(rhi::RenderPipelineHandle explicitPipeline,
                                                               uint8_t blendMode) const noexcept {
    if (explicitPipeline.IsValid()) {
        return explicitPipeline;
    }
    return m_instancedBlendPipelines.ResolveOrDefault(blendMode, m_defaultInstancedPipeline);
}

rhi::RenderPipelineHandle Graphics2D::ResolveMeshPipeline(rhi::RenderPipelineHandle explicitPipeline,
                                                          uint8_t blendMode) const noexcept {
    if (explicitPipeline.IsValid()) {
        return explicitPipeline;
    }
    return m_meshBlendPipelines.ResolveOrDefault(blendMode, m_defaultMeshPipeline);
}

rhi::SamplerHandle Graphics2D::ResolveSampler(rhi::SamplerHandle explicitSampler,
                                              FilterMode2D filterMode) const noexcept {
    if (explicitSampler.IsValid()) {
        return explicitSampler;
    }
    if (filterMode == FilterMode2D::Linear && m_linearSampler.IsValid()) {
        return m_linearSampler;
    }
    return m_defaultSampler;
}

Result<void> Graphics2D::EnsureInitialized() const noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::InvalidState, "Graphics2D not initialized", 1));
    }
    return Result<void>::Success();
}

Result<void> Graphics2D::EnsureItemCapacity(size_t extra) noexcept {
    if (extra > SIZE_MAX - m_items.Size()) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "DrawItem2D count overflow", 2));
    }
    const size_t needed = m_items.Size() + extra;
    if (m_frameLimits.maxItems > 0u && needed > m_frameLimits.maxItems) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::OutOfCapacity, "DrawItem2D frame limit exceeded", 2));
    }
    if (needed <= m_items.Capacity()) {
        return Result<void>::Success();
    }
    if (!m_items.Reserve(NextGrowthCapacity(m_items.Capacity(), needed))) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfMemory, "DrawItem2D buffer growth failed", 2));
    }
    return Result<void>::Success();
}

Result<void> Graphics2D::EnsureInstanceCapacity(size_t extra) noexcept {
    if (extra > SIZE_MAX - m_instances.Size()) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "Instance2D count overflow", 3));
    }
    const size_t needed = m_instances.Size() + extra;
    if (m_frameLimits.maxInstances > 0u && needed > m_frameLimits.maxInstances) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::OutOfCapacity, "Instance2D frame limit exceeded", 3));
    }
    if (needed <= m_instances.Capacity()) {
        return Result<void>::Success();
    }
    if (!m_instances.Reserve(NextGrowthCapacity(m_instances.Capacity(), needed))) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfMemory, "Instance2D buffer growth failed", 3));
    }
    return Result<void>::Success();
}

Result<void> Graphics2D::EnsureInlineParamCapacity(size_t extra) noexcept {
    if (extra == 0u) {
        return Result<void>::Success();
    }
    if (extra > SIZE_MAX - m_inlineParams.Size()) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "inline param count overflow", 8));
    }
    const size_t needed = m_inlineParams.Size() + extra;
    if (m_frameLimits.maxInlineParams > 0u && needed > m_frameLimits.maxInlineParams) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::OutOfCapacity, "inline param frame limit exceeded", 8));
    }
    if (needed <= m_inlineParams.Capacity()) {
        return Result<void>::Success();
    }
    if (!m_inlineParams.Reserve(NextGrowthCapacity(m_inlineParams.Capacity(), needed))) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::OutOfMemory, "inline param buffer growth failed", 8));
    }
    return Result<void>::Success();
}

Result<void> Graphics2D::EnsureMeshCapacity(size_t extraMeshes, size_t extraVerts, size_t extraIdx16,
                                            size_t extraIdx32) noexcept {
    if (extraMeshes > SIZE_MAX - m_meshes.Size() || extraVerts > SIZE_MAX - m_meshVertices.Size() ||
        extraIdx16 > SIZE_MAX - m_meshIndices16.Size() || extraIdx32 > SIZE_MAX - m_meshIndices32.Size()) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "mesh capacity count overflow", 4));
    }
    const size_t needMeshes = m_meshes.Size() + extraMeshes;
    const size_t needVerts = m_meshVertices.Size() + extraVerts;
    const size_t needIdx16 = m_meshIndices16.Size() + extraIdx16;
    const size_t needIdx32 = m_meshIndices32.Size() + extraIdx32;
    if ((m_frameLimits.maxMeshes > 0u && needMeshes > m_frameLimits.maxMeshes) ||
        (m_frameLimits.maxVertices > 0u && needVerts > m_frameLimits.maxVertices) ||
        (m_frameLimits.maxIndices16 > 0u && needIdx16 > m_frameLimits.maxIndices16) ||
        (m_frameLimits.maxIndices32 > 0u && needIdx32 > m_frameLimits.maxIndices32)) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "mesh frame limit exceeded", 4));
    }
    if (needMeshes > m_meshes.Capacity()) {
        if (!m_meshes.Reserve(NextGrowthCapacity(m_meshes.Capacity(), needMeshes))) {
            return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfMemory, "mesh payload growth failed", 4));
        }
    }
    if (extraVerts > 0 && needVerts > m_meshVertices.Capacity()) {
        if (!m_meshVertices.Reserve(NextGrowthCapacity(m_meshVertices.Capacity(), needVerts))) {
            return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfMemory, "mesh vertex growth failed", 5));
        }
    }
    if (extraIdx16 > 0 && needIdx16 > m_meshIndices16.Capacity()) {
        if (!m_meshIndices16.Reserve(NextGrowthCapacity(m_meshIndices16.Capacity(), needIdx16))) {
            return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfMemory, "mesh index16 growth failed", 6));
        }
    }
    if (extraIdx32 > 0 && needIdx32 > m_meshIndices32.Capacity()) {
        if (!m_meshIndices32.Reserve(NextGrowthCapacity(m_meshIndices32.Capacity(), needIdx32))) {
            return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfMemory, "mesh index32 growth failed", 7));
        }
    }
    return Result<void>::Success();
}

Result<void> Graphics2D::EnsureAnalyticCapacity(size_t extra) noexcept {
    if (extra == 0u) {
        return Result<void>::Success();
    }
    if (extra > SIZE_MAX - m_analyticPayloads.Size()) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "analytic payload count overflow", 9));
    }
    const size_t needed = m_analyticPayloads.Size() + extra;
    if (m_frameLimits.maxAnalyticDraws > 0u && needed > m_frameLimits.maxAnalyticDraws) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::OutOfCapacity, "analytic draw frame limit exceeded", 9));
    }
    if (needed <= m_analyticPayloads.Capacity()) {
        return Result<void>::Success();
    }
    if (!m_analyticPayloads.Reserve(NextGrowthCapacity(m_analyticPayloads.Capacity(), needed))) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::OutOfMemory, "analytic payload buffer growth failed", 9));
    }
    return Result<void>::Success();
}

Graphics2DWatermark Graphics2D::CaptureWatermark() const noexcept {
    Graphics2DWatermark w{};
    w.itemCount = m_items.Size();
    w.instanceCount = m_instances.Size();
    w.inlineParamCount = m_inlineParams.Size();
    w.meshCount = m_meshes.Size();
    w.vertexCount = m_meshVertices.Size();
    w.index16Count = m_meshIndices16.Size();
    w.index32Count = m_meshIndices32.Size();
    w.analyticCount = m_analyticPayloads.Size();
    w.nextStableOrder = m_nextStableOrder;
    w.culledCount = m_culledCount;
    w.skippedEmptyAtlasCount = m_skippedEmptyAtlasCount;
    w.shearFallbackCount = m_shearFallbackCount;
    w.cpuCopyBytes = m_cpuCopyBytes;
    return w;
}

void Graphics2D::RollbackToWatermark(const Graphics2DWatermark& w) noexcept {
    while (m_items.Size() > w.itemCount) m_items.PopBack();
    while (m_instances.Size() > w.instanceCount) m_instances.PopBack();
    while (m_inlineParams.Size() > w.inlineParamCount) m_inlineParams.PopBack();
    while (m_meshes.Size() > w.meshCount) m_meshes.PopBack();
    while (m_meshVertices.Size() > w.vertexCount) m_meshVertices.PopBack();
    while (m_meshIndices16.Size() > w.index16Count) m_meshIndices16.PopBack();
    while (m_meshIndices32.Size() > w.index32Count) m_meshIndices32.PopBack();
    while (m_analyticPayloads.Size() > w.analyticCount) m_analyticPayloads.PopBack();
    m_nextStableOrder = w.nextStableOrder;
    m_culledCount = w.culledCount;
    m_skippedEmptyAtlasCount = w.skippedEmptyAtlasCount;
    m_shearFallbackCount = w.shearFallbackCount;
    m_cpuCopyBytes = w.cpuCopyBytes;
}

Result<MultiSegmentReservation2D> Graphics2D::ReserveMultiSegment(const MultiSegmentBudget2D& budget) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return Result<MultiSegmentReservation2D>::Failure(init.GetError());
    }
    const Graphics2DWatermark mark = CaptureWatermark();
    const Result<void> cItems = EnsureItemCapacity(budget.itemCount);
    if (cItems.IsErr()) return Result<MultiSegmentReservation2D>::Failure(cItems.GetError());
    const Result<void> cInst = EnsureInstanceCapacity(budget.instanceCount);
    if (cInst.IsErr()) return Result<MultiSegmentReservation2D>::Failure(cInst.GetError());
    const Result<void> cParams = EnsureInlineParamCapacity(budget.inlineParamCount);
    if (cParams.IsErr()) return Result<MultiSegmentReservation2D>::Failure(cParams.GetError());
    const Result<void> cMesh =
        EnsureMeshCapacity(budget.meshPayloadCount, budget.vertexCount, budget.index16Count, budget.index32Count);
    if (cMesh.IsErr()) return Result<MultiSegmentReservation2D>::Failure(cMesh.GetError());
    const Result<void> cAnalytic = EnsureAnalyticCapacity(budget.analyticDrawCount);
    if (cAnalytic.IsErr()) return Result<MultiSegmentReservation2D>::Failure(cAnalytic.GetError());

    MultiSegmentReservation2D res{};
    res.watermark = mark;
    res.reserved = budget;
    res.active = true;
    return res;
}

void Graphics2D::CommitMultiSegment(MultiSegmentReservation2D& reservation) noexcept { reservation.active = false; }

void Graphics2D::RollbackMultiSegment(MultiSegmentReservation2D& reservation) noexcept {
    if (!reservation.active) {
        return;
    }
    RollbackToWatermark(reservation.watermark);
    reservation.active = false;
}

Result<uint32_t> Graphics2D::RegisterClipState(const ClipState2D& state) noexcept {
    if (const uint32_t* existing = m_clipLookup.Find(state); existing != nullptr) {
        return Result<uint32_t>::Success(*existing);
    }
    if (m_clipTable.Size() >= static_cast<size_t>(UINT32_MAX - 1u)) {
        return Result<uint32_t>::Failure(
            MakeGraphicsError(ErrorCode::OutOfCapacity, "clip state table capacity exhausted", 8));
    }
    if (m_clipTable.Size() + 1u > m_clipTable.Capacity()) {
        if (!m_clipTable.Reserve(NextGrowthCapacity(m_clipTable.Capacity(), m_clipTable.Size() + 1u))) {
            return Result<uint32_t>::Failure(MakeGraphicsError(ErrorCode::OutOfMemory, "clip table growth failed", 9));
        }
    }
    const uint32_t newId = static_cast<uint32_t>(m_clipTable.Size() + 1u);
    if (!m_clipTable.TryPushBack(state)) {
        return Result<uint32_t>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "clip table push failed", 10));
    }
    const auto status = m_clipLookup.TryInsert(state, newId);
    if (status != FlatHashMap<ClipState2D, uint32_t>::MapStatus::Ok) {
        m_clipTable.PopBack();
        return Result<uint32_t>::Failure(
            MakeGraphicsError(ErrorCode::OutOfMemory, "clip lookup hash map insert failed", 11));
    }
    return Result<uint32_t>::Success(newId);
}

const ClipState2D* Graphics2D::TryGetClipState(uint32_t clipStateId) const noexcept {
    if (clipStateId == 0u || clipStateId > m_clipTable.Size()) {
        return nullptr;
    }
    return m_clipTable.TryGet(static_cast<size_t>(clipStateId - 1u));
}

uint64_t Graphics2D::AllocateStableOrder(uint64_t explicitOrder) noexcept {
    if (explicitOrder != 0u) {
        if (explicitOrder >= m_nextStableOrder) {
            m_nextStableOrder = explicitOrder + 1u;
        }
        return explicitOrder;
    }
    return m_nextStableOrder++;
}

Result<void> Graphics2D::PushTransform(const Mat3& transform) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (!IsFiniteMat3(transform)) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::InvalidArgument, "transform contains non-finite value", 1));
    }
    if (m_transformDepth >= kMaxStackDepth) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "transform stack overflow", 2));
    }
    m_transformStack[m_transformDepth] = m_transformStack[m_transformDepth - 1u].Multiply(transform);
    ++m_transformDepth;
    return Result<void>::Success();
}

Result<void> Graphics2D::PopTransform() noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (m_transformDepth <= 1u) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::InvalidState, "transform stack underflow", 3));
    }
    --m_transformDepth;
    return Result<void>::Success();
}

Result<void> Graphics2D::PushOpacity(float opacity) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (!IsFiniteFloat2D(opacity) || opacity < 0.0f || opacity > 1.0f) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::InvalidArgument, "opacity must be finite and within [0, 1]", 1));
    }
    if (m_opacityDepth >= kMaxStackDepth) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "opacity stack overflow", 2));
    }
    m_opacityStack[m_opacityDepth] = m_opacityStack[m_opacityDepth - 1u] * opacity;
    ++m_opacityDepth;
    return Result<void>::Success();
}

Result<void> Graphics2D::PopOpacity() noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (m_opacityDepth <= 1u) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::InvalidState, "opacity stack underflow", 3));
    }
    --m_opacityDepth;
    return Result<void>::Success();
}

Result<void> Graphics2D::PushClipRect(rhi::Rect2D scissorRect) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (m_clipDepth >= kMaxStackDepth) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::OutOfCapacity, "clip stack overflow", 1));
    }
    ClipState2D incoming;
    incoming.rect = scissorRect;
    incoming.empty = (scissorRect.width == 0u || scissorRect.height == 0u);
    const ClipState2D resolved =
        m_clipDepth > 0u ? IntersectClipStates(m_clipRectStack[m_clipDepth - 1u], incoming) : incoming;
    const Result<uint32_t> clipId = RegisterClipState(resolved);
    if (clipId.IsErr()) {
        return Result<void>::Failure(clipId.GetError());
    }
    m_clipRectStack[m_clipDepth] = resolved;
    m_clipIdStack[m_clipDepth] = clipId.Value();
    ++m_clipDepth;
    return Result<void>::Success();
}

Result<void> Graphics2D::PopClipRect() noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (m_clipDepth == 0u) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::InvalidState, "clip stack underflow", 2));
    }
    --m_clipDepth;
    return Result<void>::Success();
}

Result<void> Graphics2D::EmitTransformedQuadAsMesh(rhi::TextureHandle texture, const Mat3& worldMatrix, Rect2 localRect,
                                                   const Vec2 uvCorners[4], uint32_t rgba, float zDepth,
                                                   const DrawSubmitOptions& options) noexcept {
    const uint32_t effectiveColor = ApplyOpacityToRGBA8(rgba, CurrentOpacity());
    const Vec2 localCorners[4] = {
        Vec2(localRect.position.x, localRect.position.y),
        Vec2(localRect.position.x + localRect.size.x, localRect.position.y),
        Vec2(localRect.position.x + localRect.size.x, localRect.position.y + localRect.size.y),
        Vec2(localRect.position.x, localRect.position.y + localRect.size.y),
    };
    Vertex2D verts[4];
    for (int i = 0; i < 4; ++i) {
        const Vec2 worldPos = worldMatrix.ApplyPoint(localCorners[i]);
        verts[i].x = worldPos.x;
        verts[i].y = worldPos.y;
        verts[i].colorRGBA = effectiveColor;
        verts[i].u = uvCorners[i].x;
        verts[i].v = uvCorners[i].y;
    }
    const uint16_t indices[6] = {0u, 1u, 2u, 0u, 2u, 3u};

    const Result<void> capItem = EnsureItemCapacity(1u);
    if (capItem.IsErr()) {
        return capItem;
    }
    const Result<void> capMesh = EnsureMeshCapacity(1u, 4u, 6u, 0u);
    if (capMesh.IsErr()) {
        return capMesh;
    }

    RecordedMeshPayload payload;
    payload.firstVertex = static_cast<uint32_t>(m_meshVertices.Size());
    payload.vertexCount = 4u;
    payload.firstIndex = static_cast<uint32_t>(m_meshIndices16.Size());
    payload.indexCount = 6u;
    payload.indexFormat = rhi::IndexFormat::Uint16;
    payload.usesExternalGpuBuffers = false;

    for (int i = 0; i < 4; ++i) {
        (void)m_meshVertices.TryPushBack(verts[i]);
    }
    for (int i = 0; i < 6; ++i) {
        (void)m_meshIndices16.TryPushBack(indices[i]);
    }
    const uint32_t payloadIndex = static_cast<uint32_t>(m_meshes.Size());
    (void)m_meshes.TryPushBack(payload);

    DrawItem2D item;
    item.batchKey.pipeline = ResolveMeshPipeline(options.pipeline, options.blendMode);
    item.batchKey.materialBindingId = options.materialBindingId;
    item.batchKey.textureBindingId = static_cast<uint32_t>(texture.value & 0xFFFFFFFFu);
    item.batchKey.sampler = ResolveSampler(options.sampler, options.filterMode);
    item.batchKey.blendMode = options.blendMode;
    item.batchKey.clipStateId = CurrentClipStateId();
    item.batchKey.vertexLayout = Draw2DKind::IndexedMesh20B;
    item.batchKey.canvasId = m_activeCanvasId;
    item.batchKey.viewportId = m_activeViewportId;
    item.canvasOrder = m_activeCanvasOrder;
    item.canvasCreateOrder = m_activeCanvasCreateOrder;
    item.sortingLayer = options.sortingLayer;
    item.zIndex = options.zIndex;
    item.groupOrder = options.groupOrder;
    item.groupMode = options.groupMode;
    item.stableOrder = AllocateStableOrder(options.explicitStableOrder);
    item.entityStableId = options.entityStableId;
    item.sourceTexture = texture;
    item.zDepth = zDepth;
    item.sortY = MaxF(MaxF(verts[0].y, verts[1].y), MaxF(verts[2].y, verts[3].y));
    item.payloadIndex = payloadIndex;
    item.isOpaque = options.isOpaque && (verts[0].colorRGBA >> 24u) == 255u;
    (void)m_items.TryPushBack(item);
    m_cpuCopyBytes += sizeof(verts) + sizeof(indices);
    return Result<void>::Success();
}

Result<void> Graphics2D::DrawImage(rhi::TextureHandle texture, Rect2 uv, Rect2 dst, float rotation, float zDepth,
                                   uint32_t rgba, const DrawSubmitOptions& options) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (!IsFiniteFloat2D(dst.position.x) || !IsFiniteFloat2D(dst.position.y) || !IsFiniteFloat2D(dst.size.x) ||
        !IsFiniteFloat2D(dst.size.y) || !IsFiniteFloat2D(rotation) || !IsFiniteFloat2D(zDepth)) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::InvalidArgument, "DrawImage has non-finite values", 1));
    }
    if (m_clipDepth > 0u && m_clipRectStack[m_clipDepth - 1u].empty) {
        ++m_culledCount;
        return Result<void>::Success();
    }

    const Vec2 center = dst.Center();
    const Transform2D localXform = Transform2D::Translation(center).Compose(Transform2D::Rotation(rotation));
    const Mat3 composed = CurrentTransform().Multiply(Mat3::FromTransform2D(localXform));
    const DecomposedAffine2D decomp = DecomposeAffine2D(composed);

    if (decomp.sheared) {
        ++m_shearFallbackCount;
        const Rect2 centeredLocal(Vec2(-dst.size.x * 0.5f, -dst.size.y * 0.5f), dst.size);
        const Vec2 uvCorners[4] = {
            Vec2(uv.position.x, uv.position.y),
            Vec2(uv.position.x + uv.size.x, uv.position.y),
            Vec2(uv.position.x + uv.size.x, uv.position.y + uv.size.y),
            Vec2(uv.position.x, uv.position.y + uv.size.y),
        };
        return EmitTransformedQuadAsMesh(texture, composed, centeredLocal, uvCorners, rgba, zDepth, options);
    }

    const Result<void> capItem = EnsureItemCapacity(1u);
    if (capItem.IsErr()) {
        return capItem;
    }
    const Result<void> capInst = EnsureInstanceCapacity(1u);
    if (capInst.IsErr()) {
        return capInst;
    }

    const bool hasInlineWord = options.usesInlineParamStream || options.usesParamPage;
    if (hasInlineWord) {
        const Result<void> capParam = EnsureInlineParamCapacity(1u);
        if (capParam.IsErr()) {
            return capParam;
        }
    }

    Instance2D inst;
    inst.x = decomp.translation.x;
    inst.y = decomp.translation.y;
    inst.sx = dst.size.x * decomp.scale.x;
    inst.sy = dst.size.y * decomp.scale.y;
    inst.rotation = decomp.rotation;
    inst.zDepth = zDepth;
    inst.colorRGBA = ApplyOpacityToRGBA8(rgba, CurrentOpacity());
    inst.packedFlags = PackInstanceFlags(0u, ShapeType2D::Sprite, options.blendMode, 0u);
    inst.u0 = uv.position.x;
    inst.v0 = uv.position.y;
    inst.u1 = uv.position.x + uv.size.x;
    inst.v1 = uv.position.y + uv.size.y;

    const uint32_t payloadIndex = static_cast<uint32_t>(m_instances.Size());
    (void)m_instances.TryPushBack(inst);
    const uint32_t paramWord = options.usesParamPage ? options.paramRowIndex : options.inlineParamWord;
    if (hasInlineWord) {
        (void)m_inlineParams.TryPushBack(paramWord);
        m_cpuCopyBytes += sizeof(uint32_t);
    }

    DrawItem2D item;
    item.batchKey.pipeline = ResolveInstancedPipeline(options.pipeline, options.blendMode);
    item.batchKey.materialBindingId = options.materialBindingId;
    item.batchKey.textureBindingId = 0u;
    item.batchKey.sampler = ResolveSampler(options.sampler, options.filterMode);
    item.batchKey.blendMode = options.blendMode;
    item.batchKey.clipStateId = CurrentClipStateId();
    item.batchKey.vertexLayout = Draw2DKind::InstancedQuad48B;
    item.batchKey.canvasId = m_activeCanvasId;
    item.batchKey.viewportId = m_activeViewportId;
    item.batchKey.paramPageId = options.usesParamPage ? options.paramPageId : 0u;
    item.batchKey.paramPageGeneration = options.usesParamPage ? options.paramPageGeneration : 0u;
    item.batchKey.maskStateId = options.maskStateId;
    item.batchKey.compositeSlotId = options.compositeSlotId;
    item.batchKey.sortingGroupId = options.sortingGroupId;
    item.batchKey.usesInlineParamStream = hasInlineWord;
    item.canvasOrder = m_activeCanvasOrder;
    item.canvasCreateOrder = m_activeCanvasCreateOrder;
    item.sortingLayer = options.sortingLayer;
    item.zIndex = options.zIndex;
    item.groupOrder = options.groupOrder;
    item.groupMode = options.groupMode;
    item.stableOrder = AllocateStableOrder(options.explicitStableOrder);
    item.entityStableId = options.entityStableId;
    item.sourceTexture = texture;
    item.zDepth = zDepth;
    item.sortY = inst.y + AbsFloat(inst.sy) * 0.5f;
    item.payloadIndex = payloadIndex;
    item.isOpaque = options.isOpaque;
    item.inlineParamWord = paramWord;
    item.paramRowIndex = options.paramRowIndex;
    item.paramPageEpoch = options.paramPageEpoch;
    item.usesParamPage = options.usesParamPage;
    item.componentLocalOrder = options.componentLocalOrder;
    item.partOrder = options.partOrder;
    item.maskInteraction = options.maskInteraction;
    (void)m_items.TryPushBack(item);
    m_cpuCopyBytes += sizeof(Instance2D);
    return Result<void>::Success();
}

Result<void> Graphics2D::DrawAtlasSprite(rhi::TextureHandle texture, const AtlasRegion& region, Rect2 dst,
                                         float rotation, float zDepth, uint32_t rgba,
                                         const DrawSubmitOptions& options) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    AtlasUVQuad quad;
    const Result<void> uvRes = ComputeAtlasUV(region, quad);
    if (uvRes.IsErr()) {
        return uvRes;
    }
    // Empty / zero-size tile is safely skipped without polluting subsequent draws (DRAW-04).
    if (quad.empty) {
        ++m_skippedEmptyAtlasCount;
        return Result<void>::Success();
    }
    if (m_clipDepth > 0u && m_clipRectStack[m_clipDepth - 1u].empty) {
        ++m_culledCount;
        return Result<void>::Success();
    }

    const Rect2 trimmedDst(Vec2(dst.position.x + quad.normalizedTrimRect.position.x * dst.size.x,
                                dst.position.y + quad.normalizedTrimRect.position.y * dst.size.y),
                           Vec2(quad.normalizedTrimRect.size.x * dst.size.x,
                                quad.normalizedTrimRect.size.y * dst.size.y));

    if (quad.rotated90) {
        const Vec2 center = dst.Center();
        const Transform2D localXform = Transform2D::Translation(center).Compose(Transform2D::Rotation(rotation));
        const Mat3 composed = CurrentTransform().Multiply(Mat3::FromTransform2D(localXform));
        const Rect2 centeredTrimmed(Vec2(trimmedDst.position.x - center.x, trimmedDst.position.y - center.y),
                                    trimmedDst.size);
        const Vec2 uvCorners[4] = {quad.uvTL, quad.uvTR, quad.uvBR, quad.uvBL};
        return EmitTransformedQuadAsMesh(texture, composed, centeredTrimmed, uvCorners, rgba, zDepth, options);
    }

    const Rect2 uvRect(quad.uvTL, quad.uvBR - quad.uvTL);
    return DrawImage(texture, uvRect, trimmedDst, rotation, zDepth, rgba, options);
}

Result<void> Graphics2D::DrawRect(Rect2 dst, uint32_t rgba, float cornerRadius, float zDepth,
                                  const DrawSubmitOptions& options) noexcept {
    return DrawRoundedRect(dst, rgba, cornerRadius, 0.0f, zDepth, options);
}

Result<void> Graphics2D::DrawRoundedRect(Rect2 dst, uint32_t rgba, float cornerRadius, float rotation, float zDepth,
                                         const DrawSubmitOptions& options) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (!IsFiniteFloat2D(dst.position.x) || !IsFiniteFloat2D(dst.position.y) || !IsFiniteFloat2D(dst.size.x) ||
        !IsFiniteFloat2D(dst.size.y) || !IsFiniteFloat2D(cornerRadius) || cornerRadius < 0.0f ||
        !IsFiniteFloat2D(rotation) || !IsFiniteFloat2D(zDepth)) {
        return Result<void>::Failure(MakeGraphicsError(ErrorCode::InvalidArgument, "invalid DrawRoundedRect arguments", 1));
    }
    if (m_clipDepth > 0u && m_clipRectStack[m_clipDepth - 1u].empty) {
        ++m_culledCount;
        return Result<void>::Success();
    }

    const Vec2 center = dst.Center();
    const Transform2D localXform = Transform2D::Translation(center).Compose(Transform2D::Rotation(rotation));
    const Mat3 composed = CurrentTransform().Multiply(Mat3::FromTransform2D(localXform));
    const DecomposedAffine2D decomp = DecomposeAffine2D(composed);
    if (decomp.sheared) {
        ++m_shearFallbackCount;
        const Rect2 centeredLocal(Vec2(-dst.size.x * 0.5f, -dst.size.y * 0.5f), dst.size);
        const Vec2 uvCorners[4] = {Vec2(0.0f, 0.0f), Vec2(1.0f, 0.0f), Vec2(1.0f, 1.0f), Vec2(0.0f, 1.0f)};
        return EmitTransformedQuadAsMesh(m_whiteTexture, composed, centeredLocal, uvCorners, rgba, zDepth, options);
    }

    const Result<void> capItem = EnsureItemCapacity(1u);
    if (capItem.IsErr()) {
        return capItem;
    }
    const Result<void> capInst = EnsureInstanceCapacity(1u);
    if (capInst.IsErr()) {
        return capInst;
    }

    Instance2D inst;
    inst.x = decomp.translation.x;
    inst.y = decomp.translation.y;
    inst.sx = dst.size.x * decomp.scale.x;
    inst.sy = dst.size.y * decomp.scale.y;
    inst.rotation = decomp.rotation;
    inst.zDepth = zDepth;
    inst.colorRGBA = ApplyOpacityToRGBA8(rgba, CurrentOpacity());
    const float clampedRadius = ClampCornerRadius2D(cornerRadius, inst.sx, inst.sy);
    inst.packedFlags =
        PackInstanceFlags(0u, ShapeType2D::SDFRect, options.blendMode, EncodeCornerRadius8_8(clampedRadius));
    inst.u0 = 0.0f;
    inst.v0 = 0.0f;
    inst.u1 = 1.0f;
    inst.v1 = 1.0f;

    const uint32_t payloadIndex = static_cast<uint32_t>(m_instances.Size());
    (void)m_instances.TryPushBack(inst);

    DrawItem2D item;
    item.batchKey.pipeline = ResolveInstancedPipeline(options.pipeline, options.blendMode);
    item.batchKey.materialBindingId = options.materialBindingId;
    item.batchKey.textureBindingId = 0u;
    item.batchKey.sampler = ResolveSampler(options.sampler, options.filterMode);
    item.batchKey.blendMode = options.blendMode;
    item.batchKey.clipStateId = CurrentClipStateId();
    item.batchKey.vertexLayout = Draw2DKind::InstancedQuad48B;
    item.batchKey.canvasId = m_activeCanvasId;
    item.batchKey.viewportId = m_activeViewportId;
    item.canvasOrder = m_activeCanvasOrder;
    item.canvasCreateOrder = m_activeCanvasCreateOrder;
    item.sortingLayer = options.sortingLayer;
    item.zIndex = options.zIndex;
    item.groupOrder = options.groupOrder;
    item.groupMode = options.groupMode;
    item.stableOrder = AllocateStableOrder(options.explicitStableOrder);
    item.entityStableId = options.entityStableId;
    item.sourceTexture = m_whiteTexture;
    item.zDepth = zDepth;
    item.sortY = inst.y + AbsFloat(inst.sy) * 0.5f;
    item.payloadIndex = payloadIndex;
    item.isOpaque = options.isOpaque;
    (void)m_items.TryPushBack(item);
    m_cpuCopyBytes += sizeof(Instance2D);
    return Result<void>::Success();
}

Result<void> Graphics2D::DrawInstances(rhi::TextureHandle texture, Span<const Instance2D> instances,
                                       const DrawSubmitOptions& options) noexcept {
    return DrawInstancesWithParams(texture, instances, Span<const uint32_t>{}, options);
}

Result<void> Graphics2D::DrawInstancesWithParams(rhi::TextureHandle texture, Span<const Instance2D> instances,
                                                 Span<const uint32_t> inlineParams,
                                                 const DrawSubmitOptions& options) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (instances.IsEmpty()) {
        return Result<void>::Success();
    }
    if (!inlineParams.IsEmpty() && inlineParams.Size() != instances.Size()) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::InvalidArgument, "inlineParams size must match instances size", 1u));
    }
    if (m_clipDepth > 0u && m_clipRectStack[m_clipDepth - 1u].empty) {
        m_culledCount += static_cast<uint32_t>(instances.Size());
        return Result<void>::Success();
    }
    const bool hasInlineStream = !inlineParams.IsEmpty() || options.usesInlineParamStream || options.usesParamPage;
    const Result<void> capItem = EnsureItemCapacity(instances.Size());
    if (capItem.IsErr()) {
        return capItem;
    }
    const Result<void> capInst = EnsureInstanceCapacity(instances.Size());
    if (capInst.IsErr()) {
        return capInst;
    }
    if (hasInlineStream) {
        const Result<void> capParam = EnsureInlineParamCapacity(instances.Size());
        if (capParam.IsErr()) {
            return capParam;
        }
    }

    const float opacity = CurrentOpacity();
    const bool applyOpacity = opacity < 1.0f;
    const uint32_t clipId = CurrentClipStateId();
    const rhi::RenderPipelineHandle pipe = ResolveInstancedPipeline(options.pipeline, options.blendMode);
    const rhi::SamplerHandle sampler = ResolveSampler(options.sampler, options.filterMode);

    for (size_t i = 0; i < instances.Size(); ++i) {
        Instance2D copy = instances[i];
        if (applyOpacity) {
            copy.colorRGBA = ApplyOpacityToRGBA8(copy.colorRGBA, opacity);
        }
        const uint32_t payloadIndex = static_cast<uint32_t>(m_instances.Size());
        (void)m_instances.TryPushBack(copy);

        const uint32_t paramWord = !inlineParams.IsEmpty()
                                       ? inlineParams[i]
                                       : (options.usesParamPage ? (options.paramRowIndex + static_cast<uint32_t>(i))
                                                                : options.inlineParamWord);
        if (hasInlineStream) {
            (void)m_inlineParams.TryPushBack(paramWord);
        }

        DrawItem2D item;
        item.batchKey.pipeline = pipe;
        item.batchKey.materialBindingId = options.materialBindingId;
        item.batchKey.textureBindingId = 0u;
        item.batchKey.sampler = sampler;
        item.batchKey.blendMode = options.blendMode;
        item.batchKey.clipStateId = clipId;
        item.batchKey.vertexLayout = Draw2DKind::InstancedQuad48B;
        item.batchKey.canvasId = m_activeCanvasId;
        item.batchKey.viewportId = m_activeViewportId;
        item.batchKey.paramPageId = options.usesParamPage ? options.paramPageId : 0u;
        item.batchKey.paramPageGeneration = options.usesParamPage ? options.paramPageGeneration : 0u;
        item.batchKey.maskStateId = options.maskStateId;
        item.batchKey.compositeSlotId = options.compositeSlotId;
        item.batchKey.sortingGroupId = options.sortingGroupId;
        item.batchKey.usesInlineParamStream = hasInlineStream;
        item.canvasOrder = m_activeCanvasOrder;
        item.canvasCreateOrder = m_activeCanvasCreateOrder;
        item.sortingLayer = options.sortingLayer;
        item.zIndex = options.zIndex;
        item.groupOrder = options.groupOrder;
        item.groupMode = options.groupMode;
        item.stableOrder = AllocateStableOrder(options.explicitStableOrder != 0u
                                                   ? options.explicitStableOrder + static_cast<uint64_t>(i)
                                                   : 0u);
        item.entityStableId = options.entityStableId;
        item.sourceTexture = texture;
        item.zDepth = copy.zDepth;
        item.sortY = copy.y + AbsFloat(copy.sy) * 0.5f;
        item.payloadIndex = payloadIndex;
        item.isOpaque = options.isOpaque;
        item.inlineParamWord = paramWord;
        item.paramRowIndex = options.usesParamPage ? paramWord : options.paramRowIndex;
        item.paramPageEpoch = options.paramPageEpoch;
        item.usesParamPage = options.usesParamPage;
        item.componentLocalOrder = options.componentLocalOrder;
        item.partOrder = options.partOrder + static_cast<uint32_t>(i);
        item.maskInteraction = options.maskInteraction;
        (void)m_items.TryPushBack(item);
    }
    m_cpuCopyBytes += static_cast<uint64_t>(instances.Size()) * sizeof(Instance2D);
    if (hasInlineStream) {
        m_cpuCopyBytes += static_cast<uint64_t>(instances.Size()) * sizeof(uint32_t);
    }
    return Result<void>::Success();
}

Result<void> Graphics2D::DrawMesh(const Mesh2DData& mesh, int16_t sortingLayer, int16_t zIndex, uint32_t groupOrder,
                                  DrawGroupMode groupMode, uint64_t explicitStableOrder,
                                  uint64_t entityStableId) noexcept {
    DrawSubmitOptions opts{};
    opts.sortingLayer = sortingLayer;
    opts.zIndex = zIndex;
    opts.groupOrder = groupOrder;
    opts.groupMode = groupMode;
    opts.explicitStableOrder = explicitStableOrder;
    opts.entityStableId = entityStableId;
    return DrawMeshWithOptions(mesh, opts);
}

Result<void> Graphics2D::DrawMeshWithOptions(const Mesh2DData& mesh, const DrawSubmitOptions& options) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    const Result<void> valid = ValidateMesh2DData(mesh);
    if (valid.IsErr()) {
        return valid;
    }
    if (m_clipDepth > 0u && m_clipRectStack[m_clipDepth - 1u].empty) {
        ++m_culledCount;
        return Result<void>::Success();
    }

    const Result<void> capItem = EnsureItemCapacity(1u);
    if (capItem.IsErr()) {
        return capItem;
    }

    RecordedMeshPayload payload;
    payload.indexFormat = mesh.indexFormat;
    bool opaque = mesh.isOpaque;

    float maxY = 0.0f;
    if (!mesh.vertices.IsEmpty()) {
        const bool isU16 = (mesh.indexFormat == rhi::IndexFormat::Uint16);
        const uint32_t idxCount =
            mesh.indexCount != 0u
                ? mesh.indexCount
                : static_cast<uint32_t>(isU16 ? mesh.indices16.Size() : mesh.indices32.Size());
        const Result<void> capMesh =
            EnsureMeshCapacity(1u, mesh.vertices.Size(), isU16 ? idxCount : 0u, isU16 ? 0u : idxCount);
        if (capMesh.IsErr()) {
            return capMesh;
        }
        payload.firstVertex = static_cast<uint32_t>(m_meshVertices.Size());
        payload.vertexCount = static_cast<uint32_t>(mesh.vertices.Size());
        payload.firstIndex =
            static_cast<uint32_t>(isU16 ? m_meshIndices16.Size() : m_meshIndices32.Size());
        payload.indexCount = idxCount;
        payload.usesExternalGpuBuffers = false;

        const Mat3 composed = CurrentTransform().Multiply(mesh.transform);
        const float opacity = CurrentOpacity();
        for (size_t i = 0; i < mesh.vertices.Size(); ++i) {
            Vertex2D v = mesh.vertices[i];
            const Vec2 pos = composed.ApplyPoint(Vec2(v.x, v.y));
            v.x = pos.x;
            v.y = pos.y;
            v.colorRGBA = ApplyOpacityToRGBA8(v.colorRGBA, opacity);
            opaque = opaque && (v.colorRGBA >> 24u) == 255u;
            if (i == 0 || v.y > maxY) {
                maxY = v.y;
            }
            (void)m_meshVertices.TryPushBack(v);
        }
        if (isU16) {
            for (uint32_t i = 0; i < idxCount; ++i) {
                (void)m_meshIndices16.TryPushBack(mesh.indices16[mesh.indexOffset + i]);
            }
            m_cpuCopyBytes +=
                static_cast<uint64_t>(payload.vertexCount) * sizeof(Vertex2D) + static_cast<uint64_t>(idxCount) * 2u;
        } else {
            for (uint32_t i = 0; i < idxCount; ++i) {
                (void)m_meshIndices32.TryPushBack(mesh.indices32[mesh.indexOffset + i]);
            }
            m_cpuCopyBytes +=
                static_cast<uint64_t>(payload.vertexCount) * sizeof(Vertex2D) + static_cast<uint64_t>(idxCount) * 4u;
        }
    } else {
        const Result<void> capMesh = EnsureMeshCapacity(1u, 0u, 0u, 0u);
        if (capMesh.IsErr()) {
            return capMesh;
        }
        payload.vertexCount = mesh.vertexCount;
        payload.indexCount = mesh.indexCount;
        payload.externalVertexBuffer = mesh.vertexBuffer;
        payload.externalIndexBuffer = mesh.indexBuffer;
        payload.externalIndexOffset = mesh.indexOffset;
        payload.usesExternalGpuBuffers = true;
    }

    const uint32_t payloadIndex = static_cast<uint32_t>(m_meshes.Size());
    (void)m_meshes.TryPushBack(payload);

    const rhi::TextureHandle resolvedTexture = mesh.texture.IsValid() ? mesh.texture : m_whiteTexture;
    DrawItem2D item;
    item.batchKey.pipeline =
        ResolveMeshPipeline(mesh.pipeline.IsValid() ? mesh.pipeline : options.pipeline, mesh.blendMode);
    item.batchKey.materialBindingId =
        mesh.materialBindingId != 0u ? mesh.materialBindingId : options.materialBindingId;
    item.batchKey.textureBindingId = static_cast<uint32_t>(resolvedTexture.value & 0xFFFFFFFFu);
    item.batchKey.sampler =
        ResolveSampler(mesh.sampler.IsValid() ? mesh.sampler : options.sampler, options.filterMode);
    item.batchKey.blendMode = mesh.blendMode;
    item.batchKey.clipStateId = CurrentClipStateId();
    item.batchKey.vertexLayout = Draw2DKind::IndexedMesh20B;
    item.batchKey.canvasId = m_activeCanvasId;
    item.batchKey.viewportId = m_activeViewportId;
    item.batchKey.paramPageId = options.usesParamPage ? options.paramPageId : 0u;
    item.batchKey.paramPageGeneration = options.usesParamPage ? options.paramPageGeneration : 0u;
    item.batchKey.maskStateId = options.maskStateId;
    item.batchKey.compositeSlotId = options.compositeSlotId;
    item.batchKey.sortingGroupId = options.sortingGroupId;
    item.canvasOrder = m_activeCanvasOrder;
    item.canvasCreateOrder = m_activeCanvasCreateOrder;
    item.sortingLayer = options.sortingLayer;
    item.zIndex = options.zIndex;
    item.groupOrder = options.groupOrder;
    item.groupMode = options.groupMode;
    item.stableOrder = AllocateStableOrder(options.explicitStableOrder);
    item.entityStableId = options.entityStableId;
    item.sourceTexture = resolvedTexture;
    item.zDepth = mesh.zDepth;
    item.sortY = maxY;
    item.payloadIndex = payloadIndex;
    item.isOpaque = opaque;
    item.paramRowIndex = options.paramRowIndex;
    item.paramPageEpoch = options.paramPageEpoch;
    item.usesParamPage = options.usesParamPage;
    item.componentLocalOrder = options.componentLocalOrder;
    item.partOrder = options.partOrder;
    item.maskInteraction = options.maskInteraction;
    (void)m_items.TryPushBack(item);
    return Result<void>::Success();
}

Result<void> Graphics2D::DrawIndexedInstanced64B(const AnalyticDrawDesc2D& desc) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (!IsFiniteFloat2D(desc.zDepth) || !IsFiniteFloat2D(desc.sortY)) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::InvalidArgument, "AnalyticDrawDesc2D zDepth or sortY is non-finite", 1u));
    }
    if (!desc.geometryVertexBuffer.IsValid() || !desc.geometryIndexBuffer.IsValid() || !desc.birthBuffer.IsValid()) {
        return Result<void>::Failure(MakeGraphicsError(
            ErrorCode::InvalidArgument, "AnalyticDrawDesc2D requires valid geometry and birth buffers", 2u));
    }
    if (desc.geometryVertexCount == 0u || desc.indexCount == 0u) {
        return Result<void>::Failure(MakeGraphicsError(
            ErrorCode::InvalidArgument, "AnalyticDrawDesc2D requires non-zero geometry vertex/index counts", 3u));
    }
    // Zero instances skips cleanly without emitting a draw (particle-analytic.md §1, §6).
    if (desc.instanceCount == 0u) {
        return Result<void>::Success();
    }
    if ((desc.birthByteOffset % sizeof(AnalyticBirthInstance64B)) != 0u) {
        return Result<void>::Failure(MakeGraphicsError(
            ErrorCode::InvalidArgument, "AnalyticDrawDesc2D birthByteOffset must be 64-byte aligned", 4u));
    }
    const uint64_t birthBytes = static_cast<uint64_t>(desc.instanceCount) * sizeof(AnalyticBirthInstance64B);
    if (desc.birthByteOffset > UINT64_MAX - birthBytes) {
        return Result<void>::Failure(
            MakeGraphicsError(ErrorCode::OutOfCapacity, "AnalyticDrawDesc2D birth byte range overflow", 5u));
    }
    if (desc.birthBufferTotalBytes > 0u && desc.birthByteOffset + birthBytes > desc.birthBufferTotalBytes) {
        return Result<void>::Failure(MakeGraphicsError(
            ErrorCode::OutOfCapacity, "AnalyticDrawDesc2D birth byte range exceeds birthBufferTotalBytes", 6u));
    }
    if (m_clipDepth > 0u && m_clipRectStack[m_clipDepth - 1u].empty) {
        ++m_culledCount;
        return Result<void>::Success();
    }

    const Result<void> capItem = EnsureItemCapacity(1u);
    if (capItem.IsErr()) {
        return capItem;
    }
    const Result<void> capAnalytic = EnsureAnalyticCapacity(1u);
    if (capAnalytic.IsErr()) {
        return capAnalytic;
    }

    RecordedAnalyticPayload payload{};
    payload.geometryVertexBuffer = desc.geometryVertexBuffer;
    payload.geometryVertexByteOffset = desc.geometryVertexByteOffset;
    payload.geometryVertexCount = desc.geometryVertexCount;
    payload.geometryIndexBuffer = desc.geometryIndexBuffer;
    payload.indexFormat = desc.indexFormat;
    payload.geometryIndexByteOffset = desc.geometryIndexByteOffset;
    payload.indexCount = desc.indexCount;
    payload.firstIndex = desc.firstIndex;
    payload.birthBuffer = desc.birthBuffer;
    payload.birthByteOffset = desc.birthByteOffset;
    payload.birthBufferTotalBytes = desc.birthBufferTotalBytes;
    payload.instanceCount = desc.instanceCount;
    payload.birthPageGeneration = desc.birthPageGeneration;
    payload.birthDeviceEpoch = desc.birthDeviceEpoch;

    const uint32_t payloadIndex = static_cast<uint32_t>(m_analyticPayloads.Size());
    (void)m_analyticPayloads.TryPushBack(payload);

    const DrawSubmitOptions& opts = desc.options;
    const rhi::TextureHandle resolvedTexture = desc.texture.IsValid() ? desc.texture : m_whiteTexture;
    DrawItem2D item{};
    item.batchKey.pipeline = ResolveMeshPipeline(opts.pipeline, opts.blendMode);
    item.batchKey.materialBindingId = opts.materialBindingId;
    item.batchKey.textureBindingId = static_cast<uint32_t>(resolvedTexture.value & 0xFFFFFFFFu);
    item.batchKey.sampler = ResolveSampler(opts.sampler, opts.filterMode);
    item.batchKey.blendMode = opts.blendMode;
    item.batchKey.clipStateId = CurrentClipStateId();
    item.batchKey.vertexLayout = Draw2DKind::AnalyticIndexedInstanced64B;
    item.batchKey.canvasId = m_activeCanvasId;
    item.batchKey.viewportId = m_activeViewportId;
    item.batchKey.paramPageId = opts.usesParamPage ? opts.paramPageId : 0u;
    item.batchKey.paramPageGeneration = opts.usesParamPage ? opts.paramPageGeneration : 0u;
    item.batchKey.maskStateId = opts.maskStateId;
    item.batchKey.compositeSlotId = opts.compositeSlotId;
    item.batchKey.sortingGroupId = opts.sortingGroupId;
    item.canvasOrder = m_activeCanvasOrder;
    item.canvasCreateOrder = m_activeCanvasCreateOrder;
    item.sortingLayer = opts.sortingLayer;
    item.zIndex = opts.zIndex;
    item.groupOrder = opts.groupOrder;
    item.groupMode = opts.groupMode;
    item.stableOrder = AllocateStableOrder(opts.explicitStableOrder);
    item.entityStableId = opts.entityStableId;
    item.sourceTexture = resolvedTexture;
    item.zDepth = desc.zDepth;
    item.sortY = desc.sortY;
    item.payloadIndex = payloadIndex;
    item.isOpaque = opts.isOpaque;
    item.paramRowIndex = opts.paramRowIndex;
    item.paramPageEpoch = opts.paramPageEpoch;
    item.usesParamPage = opts.usesParamPage;
    item.componentLocalOrder = opts.componentLocalOrder;
    item.partOrder = opts.partOrder;
    item.maskInteraction = opts.maskInteraction;
    (void)m_items.TryPushBack(item);
    return Result<void>::Success();
}

Result<uint32_t> Graphics2D::SubmitSegmentsAtomic(Span<const MultiSegmentEntry2D> segments) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return Result<uint32_t>::Failure(init.GetError());
    }
    if (segments.IsEmpty()) {
        return 0u;
    }

    // Phase 1: Preflight aggregate budget and validate every segment before mutating any array.
    MultiSegmentBudget2D budget{};
    for (size_t i = 0u; i < segments.Size(); ++i) {
        const MultiSegmentEntry2D& seg = segments[i];
        switch (seg.kind) {
            case Draw2DKind::InstancedQuad48B: {
                if (!seg.inlineParams.IsEmpty() && seg.inlineParams.Size() != seg.instances.Size()) {
                    return Result<uint32_t>::Failure(MakeGraphicsError(
                        ErrorCode::InvalidArgument, "segment inlineParams size mismatch", static_cast<uint32_t>(i)));
                }
                if (seg.instances.Size() > UINT32_MAX - budget.itemCount ||
                    seg.instances.Size() > UINT32_MAX - budget.instanceCount) {
                    return Result<uint32_t>::Failure(MakeGraphicsError(
                        ErrorCode::OutOfCapacity, "segment instance budget overflow", static_cast<uint32_t>(i)));
                }
                const uint32_t n = static_cast<uint32_t>(seg.instances.Size());
                budget.itemCount += n;
                budget.instanceCount += n;
                if (!seg.inlineParams.IsEmpty() || seg.options.usesInlineParamStream || seg.options.usesParamPage) {
                    if (n > UINT32_MAX - budget.inlineParamCount) {
                        return Result<uint32_t>::Failure(MakeGraphicsError(
                            ErrorCode::OutOfCapacity, "segment inline param budget overflow", static_cast<uint32_t>(i)));
                    }
                    budget.inlineParamCount += n;
                }
                break;
            }
            case Draw2DKind::IndexedMesh20B: {
                const Result<void> valid = ValidateMesh2DData(seg.mesh);
                if (valid.IsErr()) {
                    return Result<uint32_t>::Failure(valid.GetError());
                }
                if (1u > UINT32_MAX - budget.itemCount || 1u > UINT32_MAX - budget.meshPayloadCount) {
                    return Result<uint32_t>::Failure(MakeGraphicsError(
                        ErrorCode::OutOfCapacity, "segment mesh count overflow", static_cast<uint32_t>(i)));
                }
                budget.itemCount += 1u;
                budget.meshPayloadCount += 1u;
                if (!seg.mesh.vertices.IsEmpty()) {
                    const uint32_t vCnt = static_cast<uint32_t>(seg.mesh.vertices.Size());
                    const bool isU16 = (seg.mesh.indexFormat == rhi::IndexFormat::Uint16);
                    const uint32_t iCnt =
                        seg.mesh.indexCount != 0u
                            ? seg.mesh.indexCount
                            : static_cast<uint32_t>(isU16 ? seg.mesh.indices16.Size() : seg.mesh.indices32.Size());
                    if (vCnt > UINT32_MAX - budget.vertexCount ||
                        (isU16 && iCnt > UINT32_MAX - budget.index16Count) ||
                        (!isU16 && iCnt > UINT32_MAX - budget.index32Count)) {
                        return Result<uint32_t>::Failure(MakeGraphicsError(
                            ErrorCode::OutOfCapacity, "segment geometry budget overflow", static_cast<uint32_t>(i)));
                    }
                    budget.vertexCount += vCnt;
                    if (isU16) {
                        budget.index16Count += iCnt;
                    } else {
                        budget.index32Count += iCnt;
                    }
                }
                break;
            }
            case Draw2DKind::AnalyticIndexedInstanced64B: {
                if (seg.analytic.instanceCount == 0u) {
                    break;
                }
                if (1u > UINT32_MAX - budget.itemCount || 1u > UINT32_MAX - budget.analyticDrawCount) {
                    return Result<uint32_t>::Failure(MakeGraphicsError(
                        ErrorCode::OutOfCapacity, "segment analytic count overflow", static_cast<uint32_t>(i)));
                }
                budget.itemCount += 1u;
                budget.analyticDrawCount += 1u;
                break;
            }
        }
    }

    const Result<MultiSegmentReservation2D> res = ReserveMultiSegment(budget);
    if (res.IsErr()) {
        return Result<uint32_t>::Failure(res.GetError());
    }
    MultiSegmentReservation2D reservation = res.Value();

    // Phase 2: Emit every segment; on ANY error (including the last segment), rollback completely!
    const size_t itemsBefore = m_items.Size();
    for (size_t i = 0u; i < segments.Size(); ++i) {
        const MultiSegmentEntry2D& seg = segments[i];
        Result<void> stepRes = Result<void>::Success();
        switch (seg.kind) {
            case Draw2DKind::InstancedQuad48B:
                stepRes = DrawInstancesWithParams(seg.texture, seg.instances, seg.inlineParams, seg.options);
                break;
            case Draw2DKind::IndexedMesh20B:
                stepRes = DrawMeshWithOptions(seg.mesh, seg.options);
                break;
            case Draw2DKind::AnalyticIndexedInstanced64B:
                stepRes = DrawIndexedInstanced64B(seg.analytic);
                break;
        }
        if (stepRes.IsErr()) {
            RollbackMultiSegment(reservation);
            return Result<uint32_t>::Failure(stepRes.GetError());
        }
    }

    CommitMultiSegment(reservation);
    return static_cast<uint32_t>(m_items.Size() - itemsBefore);
}

Result<void> Graphics2D::DrawNinePatch(const NinePatchData& data) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    if (data.dstRect.IsEmpty()) {
        return Result<void>::Success();
    }
    const float xs[4] = {
        data.dstRect.position.x,
        data.dstRect.position.x + data.borderLeft,
        data.dstRect.position.x + data.dstRect.size.x - data.borderRight,
        data.dstRect.position.x + data.dstRect.size.x,
    };
    const float ys[4] = {
        data.dstRect.position.y,
        data.dstRect.position.y + data.borderTop,
        data.dstRect.position.y + data.dstRect.size.y - data.borderBottom,
        data.dstRect.position.y + data.dstRect.size.y,
    };
    const float us[4] = {
        data.uvRect.position.x,
        data.uvRect.position.x + data.uvBorderLeft,
        data.uvRect.position.x + data.uvRect.size.x - data.uvBorderRight,
        data.uvRect.position.x + data.uvRect.size.x,
    };
    const float vs[4] = {
        data.uvRect.position.y,
        data.uvRect.position.y + data.uvBorderTop,
        data.uvRect.position.y + data.uvRect.size.y - data.uvBorderBottom,
        data.uvRect.position.y + data.uvRect.size.y,
    };

    Vertex2D verts[16];
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            Vertex2D& v = verts[r * 4 + c];
            v.x = xs[c];
            v.y = ys[r];
            v.colorRGBA = data.colorRGBA;
            v.u = us[c];
            v.v = vs[r];
        }
    }
    uint16_t indices[54];
    int k = 0;
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const uint16_t tl = static_cast<uint16_t>(r * 4 + c);
            const uint16_t tr = static_cast<uint16_t>(tl + 1u);
            const uint16_t bl = static_cast<uint16_t>(tl + 4u);
            const uint16_t br = static_cast<uint16_t>(bl + 1u);
            indices[k++] = tl;
            indices[k++] = tr;
            indices[k++] = br;
            indices[k++] = tl;
            indices[k++] = br;
            indices[k++] = bl;
        }
    }

    Mesh2DData mesh;
    mesh.vertices = Span<const Vertex2D>(verts, 16u);
    mesh.indices16 = Span<const uint16_t>(indices, 54u);
    mesh.indexFormat = rhi::IndexFormat::Uint16;
    mesh.vertexCount = 16u;
    mesh.indexCount = 54u;
    mesh.texture = data.texture;
    mesh.sampler = data.sampler;
    mesh.pipeline = data.pipeline;
    mesh.materialBindingId = data.materialBindingId;
    mesh.blendMode = data.blendMode;
    mesh.zDepth = data.zDepth;
    mesh.isOpaque = data.isOpaque;
    return DrawMesh(mesh, data.sortingLayer, data.zIndex, data.groupOrder);
}

Result<uint32_t> Graphics2D::EmitFrozenSnapshot(const FrozenScene2DSnapshot& snapshot,
                                                const ViewBounds2D* cullBounds) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return Result<uint32_t>::Failure(init.GetError());
    }
    uint32_t emitted = 0u;
    const Span<const FrozenSpriteRecord> records = snapshot.Records();
    for (size_t i = 0; i < records.Size(); ++i) {
        const FrozenSpriteRecord& rec = records[i];
        if (cullBounds != nullptr && !IsBoundsVisible2D(rec.worldBounds, *cullBounds)) {
            ++m_culledCount;
            continue;
        }
        const Result<void> pushed = PushTransform(Mat3::FromTransform2D(rec.worldTransform));
        if (pushed.IsErr()) {
            return Result<uint32_t>::Failure(pushed.GetError());
        }
        const Vec2 origin(-rec.visual.pivot.x * rec.visual.size.x, -rec.visual.pivot.y * rec.visual.size.y);
        const Rect2 localRect(origin, rec.visual.size);

        DrawSubmitOptions opts;
        opts.pipeline = rec.visual.pipeline;
        opts.sampler = rec.visual.sampler;
        opts.materialBindingId = rec.visual.materialBindingId;
        opts.blendMode = rec.visual.blendMode;
        opts.sortingLayer = rec.visual.sortingLayer;
        opts.zIndex = rec.visual.zIndex;
        opts.groupOrder = rec.visual.groupOrder;
        opts.groupMode = rec.visual.groupMode;
        opts.explicitStableOrder = rec.stableOrder;
        opts.entityStableId = rec.entityStableId;
        opts.isOpaque = rec.visual.isOpaque;

        const size_t beforeItems = m_items.Size();
        const Result<void> drawRes =
            rec.visual.useAtlas
                ? DrawAtlasSprite(rec.visual.texture, rec.visual.atlasRegion, localRect, 0.0f, rec.visual.zDepth,
                                  rec.visual.colorRGBA, opts)
                : DrawImage(rec.visual.texture, rec.visual.uvRect, localRect, 0.0f, rec.visual.zDepth,
                            rec.visual.colorRGBA, opts);
        (void)PopTransform();
        if (drawRes.IsErr()) {
            return Result<uint32_t>::Failure(drawRes.GetError());
        }
        if (m_items.Size() > beforeItems) {
            ++emitted;
        }
    }
    return Result<uint32_t>::Success(emitted);
}

Result<void> Graphics2D::AppendRawItem(const DrawItem2D& item, const Instance2D& instance) noexcept {
    const Result<void> init = EnsureInitialized();
    if (init.IsErr()) {
        return init;
    }
    const Result<void> capItem = EnsureItemCapacity(1u);
    if (capItem.IsErr()) {
        return capItem;
    }
    const Result<void> capInst = EnsureInstanceCapacity(1u);
    if (capInst.IsErr()) {
        return capInst;
    }
    const uint32_t payloadIndex = static_cast<uint32_t>(m_instances.Size());
    (void)m_instances.TryPushBack(instance);
    DrawItem2D copy = item;
    copy.payloadIndex = payloadIndex;
    (void)m_items.TryPushBack(copy);
    m_cpuCopyBytes += sizeof(Instance2D);
    return Result<void>::Success();
}

} // namespace nova::render
