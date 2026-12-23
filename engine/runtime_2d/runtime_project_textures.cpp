#include "runtime_app_internal.hpp"

namespace nova::runtime2d {

using namespace internal;

namespace internal {
namespace {

const CatalogTextureEntry* FindTexture(const Array<CatalogTextureEntry>& entries, uint64_t guid) noexcept {
    for (const auto& entry : entries.AsSpan()) {
        if (entry.guid == guid) return &entry;
    }
    return nullptr;
}

bool SceneUsesTexture(const SceneWorld* scene, uint64_t guid) noexcept {
    if (!scene || !guid) return false;
    const auto& pool = scene->Entities();
    for (uint32_t slot = 0u; slot < pool.Capacity(); ++slot) {
        const auto entity = pool.At(slot);
        if (!entity.IsValid() || !pool.IsAlive(entity)) continue;
        const auto* sprite = scene->GetSprite2D(entity);
        if (sprite && sprite->textureAssetId == guid) return true;
    }
    return false;
}

bool InUse(const LivePresentationBundle& b, const SceneWorld* scene, uint64_t guid) noexcept {
    if (SceneUsesTexture(scene, guid)) return true;
    for (const auto& request : b.activeSpriteDraws.AsSpan()) {
        if (request.image.guid == guid) return true;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    for (size_t i = 0u; i < b.uiMountedDocs.Size(); ++i) {
        if (b.uiMountedDocActive[i] && b.uiSlotBindings[i].slotKey && b.uiSlotBindings[i].textureGuid == guid) return true;
    }
#endif
    return false;
}

Result<void> BindTexture(LivePresentationBundle& b, uint64_t guid, uint32_t variant, uint64_t version,
                         uint32_t width, uint32_t height, rhi::TextureHandle handle, bool premultiplied) noexcept {
    ::nova::presentation::sprites::StandaloneTextureDesc desc{};
    desc.textureGuid = guid;
    desc.variant = variant;
    desc.width = width;
    desc.height = height;
    desc.texture = handle;
    desc.contentVersion = version;
    desc.deviceEpoch = b.spriteCache.CurrentDeviceEpoch();
    desc.premultiplied = premultiplied;
    return b.spriteCache.PrepareStandaloneTexture(desc);
}

} // namespace

ProjectTextureTransaction::~ProjectTextureTransaction() {
    if (!m_active) return;
    m_bundle.spriteCache.RollbackStandaloneBatch();
    m_renderer.RollbackProjectTextureBatch();
}

Result<void> ProjectTextureTransaction::Begin() noexcept {
    auto started = m_renderer.BeginProjectTextureBatch();
    if (started.IsErr()) return started;
    started = m_bundle.spriteCache.BeginStandaloneBatch();
    if (started.IsErr()) {
        m_renderer.RollbackProjectTextureBatch();
        return started;
    }
    m_active = true;
    return {};
}

Result<void> ProjectTextureTransaction::Stage(uint64_t guid, uint32_t variant, uint64_t contentVersion,
                                               uint32_t width, uint32_t height, Span<const uint8_t> pixels,
                                               bool premultiplied) noexcept {
    // A replacement changes the natural size of every existing whole-texture binding.
    // Validate the currently published transforms before uploading or committing this batch.
    if (!m_bundle.activeSpriteDraws.IsEmpty()) {
        const auto image = ::nova::presentation::sprites::SpriteImageRef::MakeTexture(guid, variant);
        auto resolved = m_bundle.spriteCache.ResolveImageRef(image);
        auto& source = resolved.source;
        if (!resolved.IsReady() || source.sourceWidth != width || source.sourceHeight != height) {
            source.sourceWidth = source.cropW = width;
            source.sourceHeight = source.cropH = height;
            for (const auto& draw : m_bundle.activeSpriteDraws.AsSpan()) {
                if (draw.image.guid != guid || draw.image.variant != variant) continue;
                Rect2 bounds{};
                const auto geometry = ::nova::presentation::sprites::ComputeSpriteWorldBounds(
                    source, draw.worldTransform, draw.style, bounds);
                if (geometry.IsErr()) return geometry;
            }
        }
    }
    auto upload = m_renderer.PrepareProjectTextureRGBA8(guid, width, height, pixels, premultiplied);
    if (upload.IsErr()) return upload.GetError();
    return BindTexture(m_bundle, guid, variant, contentVersion, width, height, upload.Value(), premultiplied);
}

Result<void> ProjectTextureTransaction::RemoveBinding(uint64_t guid) noexcept {
    const auto* previous = FindTexture(m_bundle.catalogTextures, guid);
    return m_bundle.spriteCache.PrepareStandaloneRemoval(guid, previous ? previous->variant : 0u);
}

Result<void> ProjectTextureTransaction::PrepareOverride(uint64_t id, uint32_t width, uint32_t height,
                                                         Span<const uint8_t> pixels, bool premultiplied) noexcept {
    if (m_bundle.IsPrivateTexture(id)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "texture is owned by a presentation extension");
    }
    auto step = Begin();
    if (step.IsErr()) return step;
    const auto* previous = FindTexture(m_bundle.catalogTextures, id);
    if (previous && previous->variant != 0u && InUse(m_bundle, m_scene, id)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "cannot replace an active variant with a default binding");
    }
    m_explicitId = id;
    step = RemoveBinding(id);
    if (step.IsErr()) return step;
    return Stage(id, 0u, 1u, width, height, pixels, premultiplied);
}

Result<void> ProjectTextureTransaction::PrepareRemoval(uint64_t id) noexcept {
    if (m_bundle.IsPrivateTexture(id)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "texture is owned by a presentation extension");
    }
    auto step = Begin();
    if (step.IsErr()) return step;
    if (id && InUse(m_bundle, m_scene, id)) return MakeRuntimeError(ErrorCode::InvalidState, "project texture still in use");
    m_explicitId = id;
    step = m_renderer.PrepareProjectTextureRemoval(id);
    if (step.IsErr()) return step;
    return RemoveBinding(id);
}

Result<void> ProjectTextureTransaction::PrepareCatalog(const asset::PresentationCatalog& catalog,
                                                        Span<const uint8_t> payload) noexcept {
    // Physical project textures are keyed by GUID. Never alias two variants to the last upload.
    const auto records = catalog.Records();
    size_t count = 0u;
    for (const auto& rec : records) {
        if (rec.kind == asset::CatalogKind::TextureNrg1) ++count;
    }
    if (count == 0u && m_bundle.catalogTextures.IsEmpty()) return {};
    if (count > 64u) return MakeRuntimeError(ErrorCode::OutOfCapacity, "catalog exceeds project texture limit");
    if (count && !m_catalog.Reserve(count)) return MakeRuntimeError(ErrorCode::OutOfMemory, "catalog texture index");
    for (const auto& rec : records) {
        if (rec.kind != asset::CatalogKind::TextureNrg1) continue;
        if (FindTexture(m_catalog, rec.guid)) {
            return MakeRuntimeError(ErrorCode::DuplicateKey, "multiple catalog textures use the same project GUID");
        }
        if (!FindTexture(m_bundle.catalogTextures, rec.guid) && m_renderer.ResolveProjectTexture(rec.guid).IsValid()) {
            return MakeRuntimeError(ErrorCode::AlreadyExists, "catalog texture conflicts with a project texture");
        }
        if (!m_catalog.TryPushBack(CatalogTextureEntry{rec.guid, rec.variant, rec.contentVersion})) {
            return MakeRuntimeError(ErrorCode::OutOfMemory, "catalog texture record");
        }
    }
    auto step = Begin();
    if (step.IsErr()) return step;
    // Mark retired rows before adding anything, including a complete 64-to-64 replacement.
    for (const auto& old : m_bundle.catalogTextures.AsSpan()) {
        const auto* next = FindTexture(m_catalog, old.guid);
        if (next && next->variant == old.variant) continue;
        if (InUse(m_bundle, m_scene, old.guid)) {
            return MakeRuntimeError(ErrorCode::InvalidState, "cannot retire texture of an active presentation");
        }
        step = RemoveBinding(old.guid);
        if (step.IsErr()) return step;
        if (!next) {
            step = m_renderer.PrepareProjectTextureRemoval(old.guid);
            if (step.IsErr()) return step;
        }
    }

    asset::CatalogDiagnostic diagnostic{};
    for (size_t i = 0u; i < records.Size(); ++i) {
        const auto& rec = records[i];
        if (rec.kind != asset::CatalogKind::TextureNrg1) continue;
        auto wire = catalog.SlicePayload(static_cast<uint32_t>(i), payload, &diagnostic);
        if (wire.IsErr()) return wire.GetError();
        auto nrg = asset::Nrg1TextureView::Parse(wire.Value(), 4096u, &diagnostic);
        if (nrg.IsErr()) return nrg.GetError();
        step = Stage(rec.guid, rec.variant, rec.contentVersion, nrg.Value().Width(), nrg.Value().Height(),
                     nrg.Value().Pixels(), false);
        if (step.IsErr()) return step;
    }
    return {};
}

void ProjectTextureTransaction::Commit() noexcept {
    if (!m_active) return;
    m_renderer.CommitProjectTextureBatch();
    m_bundle.spriteCache.CommitStandaloneBatch();
    if (m_explicitId) {
        auto& owned = m_bundle.catalogTextures;
        for (size_t i = 0u; i < owned.Size(); ++i) {
            if (owned[i].guid != m_explicitId) continue;
            owned[i] = owned[owned.Size() - 1u];
            owned.PopBack();
            break;
        }
    } else {
        m_bundle.catalogTextures = std::move(m_catalog);
    }
    m_active = false;
}

Result<void> RefreshProjectTextureBindings(Renderer2D& renderer, LivePresentationBundle& bundle) noexcept {
    const auto count = renderer.ProjectTextureCount();
    if (!count) return {};
    auto result = bundle.spriteCache.BeginStandaloneBatch();
    if (result.IsErr()) return result;
    for (uint32_t i = 0u; i < count; ++i) {
        uint64_t guid = 0u;
        uint32_t width = 0u, height = 0u;
        rhi::TextureHandle texture{};
        if (!renderer.ProjectTextureAt(i, guid, width, height, texture) || !texture.IsValid()) {
            result = MakeRuntimeError(ErrorCode::InvalidHandle, "project texture unavailable during rebind", i + 1u);
            break;
        }
        if (bundle.IsPrivateTexture(guid)) continue;
        const auto* entry = FindTexture(bundle.catalogTextures, guid);
        result = BindTexture(bundle, guid, entry ? entry->variant : 0u, entry ? entry->contentVersion : 1u,
                             width, height, texture, renderer.IsProjectTexturePremultiplied(guid));
        if (result.IsErr()) break;
    }
    if (result.IsErr()) {
        bundle.spriteCache.RollbackStandaloneBatch();
        return result;
    }
    bundle.spriteCache.CommitStandaloneBatch();
    return {};
}

} // namespace internal

const internal::ProjectAtlasPage* Runtime2DAppImpl::FindProjectAtlas(uint64_t id) const noexcept {
    for (const auto& page : projectAtlases.AsSpan()) {
        if (page.assetId == id) {
            return &page;
        }
    }
    return nullptr;
}

Result<Rect2> Runtime2DAppImpl::ResolveSpriteUv(const Sprite2DComponent* sprite) const noexcept {
    const Rect2 full(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f));
    if (!sprite) {
        return Result<Rect2>::Success(full);
    }
    if (sprite->useExplicitUv) {
        return Result<Rect2>::Success(
            Rect2(Vec2(sprite->u0, sprite->v0), Vec2(sprite->u1 - sprite->u0, sprite->v1 - sprite->v0)));
    }
    if (sprite->textureAssetId == 0u) {
        const uint32_t tile = sprite->atlasTileIndex & 3u;
        const float u0 = (tile & 1u) ? 0.5f : 0.0f;
        const float v0 = (tile & 2u) ? 0.5f : 0.0f;
        return Result<Rect2>::Success(Rect2(Vec2(u0, v0), Vec2(0.5f, 0.5f)));
    }
    const auto* page = FindProjectAtlas(sprite->textureAssetId);
    if (!page) {
        return Result<Rect2>::Success(full);
    }
    const auto* tile = page->Find(sprite->atlasTileIndex);
    if (!tile) {
        return Result<Rect2>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "project sprite tile not found", sprite->atlasTileIndex));
    }
    const float pageWidth = static_cast<float>(page->width);
    const float pageHeight = static_cast<float>(page->height);
    // The sampler clamps only at the outer page. For an unpadded sub-rectangle,
    // interpolate between texel centers so filtering cannot pull in its neighbors.
    const bool linear = sprite->sampler == SpriteSamplerMode2D::Linear;
    const float dx = linear && tile->width < page->width ? 0.5f : 0.0f;
    const float dy = linear && tile->height < page->height ? 0.5f : 0.0f;
    const float u0 = (static_cast<float>(tile->x) + dx) / pageWidth;
    const float v0 = (static_cast<float>(tile->y) + dy) / pageHeight;
    const float u1 = (static_cast<float>(tile->x + tile->width) - dx) / pageWidth;
    const float v1 = (static_cast<float>(tile->y + tile->height) - dy) / pageHeight;
    return Result<Rect2>::Success(Rect2(Vec2(u0, v0), Vec2(u1 - u0, v1 - v0)));
}

Result<void> Runtime2DApp::RegisterProjectTextureRGBA8(uint64_t assetId, uint32_t width, uint32_t height,
                                                       Span<const uint8_t> rgbaPixels, bool premultiplied) noexcept {
    if (!IsInitialized()) return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u);
    if (m_impl->scriptWorldCtx && m_impl->scriptWorldCtx->IsBound()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "project texture change during script transaction");
    }
    const auto* page = m_impl->FindProjectAtlas(assetId);
    if (page && (width != page->width || height != page->height)) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "replacement changes project atlas dimensions");
    }
    Result<void> result{};
    if (m_impl->livePresentation.bundle) {
        ProjectTextureTransaction tx(m_impl->renderer, *m_impl->livePresentation.bundle, m_impl->ActiveSceneWorld());
        result = tx.PrepareOverride(assetId, width, height, rgbaPixels, premultiplied);
        if (result.IsOk()) tx.Commit();
    } else {
        result = m_impl->renderer.RegisterProjectTextureRGBA8(assetId, width, height, rgbaPixels, premultiplied);
    }
    if (result.IsOk()) m_impl->RefreshVfxProjectTexture(assetId);
    if (result.Code() == ErrorCode::OutOfMemory) RequestAssetTrim(rgbaPixels.Size());
    return result;
}

Result<void> Runtime2DApp::UnregisterProjectTexture(uint64_t assetId) noexcept {
    if (!IsInitialized()) return MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u);
    if (m_impl->scriptWorldCtx && m_impl->scriptWorldCtx->IsBound()) {
        return MakeRuntimeError(ErrorCode::InvalidState, "project texture change during script transaction");
    }
    if (m_impl->VfxUsesProjectTexture(assetId)) {
        return MakeRuntimeError(ErrorCode::InvalidState, "project texture still in use by VFX");
    }
    Result<void> result{};
    if (m_impl->livePresentation.bundle) {
        ProjectTextureTransaction tx(m_impl->renderer, *m_impl->livePresentation.bundle, m_impl->ActiveSceneWorld());
        result = tx.PrepareRemoval(assetId);
        if (result.IsOk()) tx.Commit();
    } else {
        if (SceneUsesTexture(m_impl->ActiveSceneWorld(), assetId)) {
            return MakeRuntimeError(ErrorCode::InvalidState, "project texture still in use by scene");
        }
        result = m_impl->renderer.UnregisterProjectTexture(assetId);
    }
    // Only initial project PNGs can have an alias. A live project GUID already
    // excludes catalog ownership, and a later registration must not inherit it.
    if (result.IsOk()) {
        m_impl->ForgetVfxProjectTexture(assetId);
        auto& pages = m_impl->projectAtlases;
        for (size_t i = 0u; i < pages.Size(); ++i) {
            if (pages[i].assetId != assetId) {
                continue;
            }
            if (i + 1u < pages.Size()) {
                pages[i] = std::move(pages[pages.Size() - 1u]);
            }
            pages.PopBack();
            break;
        }
    }
    return result;
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
rhi::TextureHandle Runtime2DApp::InspectVfxOutputTexture(uint32_t emitterIndex, uint32_t outputIndex) const noexcept {
    if (!IsInitialized() || IsDeviceLost() || m_impl->vfxOutputSet.IsDeviceLost() ||
        !m_impl->vfxSystem.IsAlive(m_impl->vfxHandle)) return {};
    for (const auto& binding : m_impl->vfxOutputSet.ActiveBindings()) {
        if (binding.instanceGeneration == m_impl->vfxHandle.generation &&
            binding.emitterIndex == emitterIndex && binding.outputIndex == outputIndex) {
            return binding.config.texture;
        }
    }
    return {};
}

bool Runtime2DApp::InspectProjectTexture(uint64_t guid, uint32_t variant, ProjectTextureSnapshot& out) const noexcept {
    out = {};
    if (!IsInitialized() || !m_impl->livePresentation.bundle) return false;
    const auto& cache = m_impl->livePresentation.bundle->spriteCache;
    const auto image = ::nova::presentation::sprites::SpriteImageRef::MakeTexture(guid, variant);
    const auto resolved = cache.ResolveImageRef(image);
    if (!resolved.IsReady()) return false;
    const auto& source = resolved.source;
    out = {source.texture, source.assetVersion, source.deviceEpoch, source.sourceWidth, source.sourceHeight,
           source.premultiplied};
    return true;
}
#endif

} // namespace nova::runtime2d
