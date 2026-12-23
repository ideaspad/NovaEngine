// Included inside nova::runtime2d. P16 owns the segment cursor and the graphics watermark.
// P20 supplies the pose's local-to-target transform, keeping its active scissor and canvas.
namespace {
using SpineViewport = spine_2d::SpineViewportExtractParams;
static uint32_t WithOpacity(uint32_t rgba, float opacity) noexcept {
    const auto a = static_cast<uint32_t>(static_cast<float>(rgba >> 24u) * opacity + 0.5f);
    return (rgba & 0x00ffffffu) | (a << 24u);
}

static Result<void> InsertQuad(render::Graphics2D& dst, Renderer2D& renderer, rhi::TextureHandle texture,
                               const Vec2 (&points)[4], const Vec2 (&uv)[4], uint32_t color, bool premul,
                               render::DrawSubmitOptions options) noexcept {
    render::Vertex2D vertices[4]{};
    for (size_t i = 0; i < 4u; ++i) {
        if (!points[i].IsFinite() || !uv[i].IsFinite())
            return MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite slot geometry");
        vertices[i].x = points[i].x;
        vertices[i].y = points[i].y;
        vertices[i].u = uv[i].x;
        vertices[i].v = uv[i].y;
        vertices[i].colorRGBA = color;
    }
    constexpr uint16_t indices[] = {0u, 1u, 2u, 0u, 2u, 3u};
    render::Mesh2DData mesh{};
    mesh.vertices = {vertices, 4u};
    mesh.indices16 = {indices, 6u};
    mesh.indexFormat = rhi::IndexFormat::Uint16;
    mesh.texture = texture;
    mesh.pipeline = options.pipeline = premul ? renderer.MeshPremulPipeline() : renderer.MeshAlphaPipeline();
    mesh.sampler = options.sampler = renderer.NearestSampler();
    mesh.blendMode = options.blendMode =
        static_cast<uint8_t>(premul ? render::BlendMode2D::PremultipliedAlpha : render::BlendMode2D::Alpha);
    return dst.DrawMeshWithOptions(mesh, options);
}

static Result<void> InsertSprite(Runtime2DAppImpl& app, render::Graphics2D& dst,
                                 const ::nova::presentation::sprites::SpriteDrawRequest& req, const Transform2D& map,
                                 float opacity, render::DrawSubmitOptions options) noexcept {
    if (!req.style.visible) return {};
    auto& b = *app.livePresentation.bundle;
    const auto resolved = b.spriteCache.ResolveImageRef(req.image);
    if (!resolved.IsReady()) return MakeRuntimeError(ErrorCode::MissingDependency, "unavailable slot sprite");
    const auto& src = resolved.source;
    if (src.fullyTransparent) return {};
    // PresSpriteBind resolves a simple, cropped project image. Use P14's pivot/flip/UV mapping.
    const Vec2 extent(static_cast<float>(src.sourceWidth) / src.pixelsPerUnit,
                      static_cast<float>(src.sourceHeight) / src.pixelsPerUnit);
    Vec2 points[4]{}, uv[4]{};
    const auto transform = map.Compose(req.worldTransform);
    for (uint32_t i = 0; i < 4u; ++i) {
        const Vec2 texel(static_cast<float>(src.cropX + ((i == 1u || i == 2u) ? src.cropW : 0u)),
                         static_cast<float>(src.cropY + (i >= 2u ? src.cropH : 0u)));
        const auto vertex = ::nova::presentation::sprites::EvaluateSourcePoint(
            src, extent, src.defaultPivot, req.style.flipX, req.style.flipY, texel);
        points[i] = transform.Apply(vertex.localPos);
        uv[i] = vertex.uv;
    }
    return InsertQuad(dst, app.renderer, src.texture, points, uv, WithOpacity(req.style.colorRgba, opacity),
                      false, options);
}

static Result<void> InsertParticle(render::Graphics2D& dst, Renderer2D& renderer, const Transform2D& map,
                                   rhi::TextureHandle texture, Vec2 center, Vec2 size, float rotation,
                                   uint32_t color, bool premul, render::DrawSubmitOptions options) noexcept {
    const Vec2 uv[] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    const float c = cosf(rotation);
    const float s = sinf(rotation);
    Vec2 points[4]{};
    for (size_t i = 0; i < 4u; ++i) {
        const float x = size.x * (uv[i].x - 0.5f);
        const float y = size.y * (uv[i].y - 0.5f);
        points[i] = map.Apply(Vec2(center.x + x * c - y * s, center.y + x * s + y * c));
    }
    return InsertQuad(dst, renderer, texture, points, uv, color, premul, options);
}

static Result<uint32_t> InsertAtSpineSlot(void* context, EntityRef host, uint32_t key, render::Graphics2D& dst,
                                         const SpineViewport& vp, uint32_t firstPart) noexcept {
    auto& app = *static_cast<Runtime2DAppImpl*>(context);
    auto& b = *app.livePresentation.bundle;
    const size_t start = dst.Items().Size();
    const bool primary = vp.canvasId == kWorldCanvasId && vp.viewportId == kPrimaryViewportId && &dst == &app.graphics;
    const auto* node = b.presentationScene->GetNode(host);
    render::DrawSubmitOptions opts{};
    opts.sortingLayer = vp.sortingLayer;
    opts.zIndex = vp.orderInLayer;
    opts.sortingGroupId = opts.groupOrder = vp.sortingGroupId;
    const auto next = [&]() noexcept {
        const auto count = dst.Items().Size() - start;
        if (count >= UINT32_MAX - firstPart) return false;
        opts.partOrder = firstPart + static_cast<uint32_t>(count);
        return true;
    };
    for (const auto& binding : b.insertions.AsSpan()) {
        if (binding.slot != key || !(binding.host == host)) continue;
        if (!node || node->uuid != binding.hostUuid)
            return MakeRuntimeError(ErrorCode::StaleLease, "stale insertion host");
        Transform2D map = Transform2D::Identity();
        if (vp.canvasId != kWorldCanvasId) {
            // Inputs are already in world space, including the committed socket offset.
            Transform2D inverse{};
            if (!node->worldMatrix.TryInverse(inverse))
                return MakeRuntimeError(ErrorCode::SingularMatrix, "cannot mirror singular insertion host");
            map = vp.hostToTarget.Compose(inverse);
        }
        if (!binding.effect) {
            for (size_t i = 0; i < b.boundSpritePoses.Size(); ++i) {
                if (!(b.boundSpritePoses[i].target == binding.sprite)) continue;
                if (!next()) return MakeRuntimeError(ErrorCode::Overflow, "slot order exhausted");
                const auto drawn = InsertSprite(app, dst, b.activeSpriteDraws[i], map, vp.parentOpacity, opts);
                if (!drawn) return drawn.GetError();
            }
            continue;
        }
        for (const auto& slot : b.liveVfxSlots.AsSpan()) {
            if (!slot.active || slot.instanceId != binding.effect || slot.playGeneration != binding.generation) continue;
            if (slot.worldKey != app.activeWorldKey || !(slot.anchorEntity == host) || slot.anchorUuid != binding.hostUuid)
                return MakeRuntimeError(ErrorCode::StaleLease, "stale inserted effect");
            if (slot.gpu.Active()) {
                Rect2 image{};
                const auto ready = slot.gpu.ReadPrepared(app.renderer, slot.worldKey, slot.instanceId,
                                                          slot.playGeneration, image);
                if (!ready) return ready.GetError();
                if (!next()) return MakeRuntimeError(ErrorCode::Overflow, "slot order exhausted");
                const auto alpha = static_cast<uint32_t>(vp.parentOpacity * 255.0f + 0.5f);
                const auto draw = InsertParticle(dst, app.renderer, map, slot.gpu.PreparedTexture(),
                    image.position + image.size * 0.5f, image.size, 0.0f, alpha * 0x01010101u, true, opts);
                if (!draw) return draw.GetError();
                if (primary) ++b.lastExtractedGpuImages;
                break;
            }
            if (!slot.instance.IsInitialized() || slot.instance.WorldKey() != slot.worldKey ||
                slot.instance.InstanceId() != slot.instanceId || slot.instance.PlayGeneration() != slot.playGeneration)
                return MakeRuntimeError(ErrorCode::StaleLease, "stale inserted CPU effect");
            auto& scratch = b.cpuVfxExtractScratch;
            scratch.Clear();
            const auto ex = slot.instance.ExtractReadOnly(vp.viewportId, vp.targetGeneration,
                app.renderer.DeviceGeneration(), {}, app.deviceLost, scratch);
            if (!ex) return ex.GetError();
            for (const auto& view : scratch.views.AsSpan()) {
                if (view.kind == vfx::VfxOutputViewKind::Empty) continue;
                if (!next()) return MakeRuntimeError(ErrorCode::Overflow, "slot order exhausted");
                if (view.kind == vfx::VfxOutputViewKind::CpuTrail) {
                    auto draw = b.trailMesh.Draw(dst, app.renderer, scratch, view, 0u, &opts, vp.parentOpacity, map);
                    if (!draw) return draw.GetError();
                    if (primary) {
                        ++b.lastExtractedTrails;
                        app.lastVfxRenderStats.trailPointsTraversed += view.elementCount;
                    }
                    continue;
                }
                if (view.kind != vfx::VfxOutputViewKind::CpuQuad || view.firstElement > scratch.quads.Size() ||
                    view.elementCount > scratch.quads.Size() - view.firstElement)
                    return MakeRuntimeError(ErrorCode::InvalidState, "invalid slot quad range");
                for (size_t q = 0; q < view.elementCount; ++q) {
                    const auto& quad = scratch.quads[view.firstElement + q];
                    if (!next()) return MakeRuntimeError(ErrorCode::Overflow, "slot order exhausted");
                    const auto draw = InsertParticle(dst, app.renderer, map, app.renderer.ParticleTexture(),
                        quad.worldPos, quad.size, quad.rotationRad, WithOpacity(quad.straightRgba, vp.parentOpacity),
                        false, opts);
                    if (!draw) return draw.GetError();
                    if (primary) ++b.lastExtractedVfxQuads;
                }
            }
            break;
        }
    }
    return static_cast<uint32_t>(dst.Items().Size() - start);
}
} // namespace
