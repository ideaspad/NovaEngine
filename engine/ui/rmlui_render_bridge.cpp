#define NOVA_UI_INTERNAL_BRIDGE 1
#include "rmlui_bridge_private.h"

namespace nova::ui::detail {

namespace {

[[nodiscard]] bool HasPathTraversalSegment(StringView p) noexcept {
    size_t pos = 0u;
    while (pos < p.Size()) {
        size_t next = pos;
        while (next < p.Size() && p.Data()[next] != '/' && p.Data()[next] != '\\') {
            ++next;
        }
        if (next - pos == 2u && p.Data()[pos] == '.' && p.Data()[pos + 1u] == '.') {
            return true;
        }
        pos = next + 1u;
    }
    return false;
}

[[nodiscard]] bool PathMatchesAsset(StringView requested, StringView assetPath) noexcept {
    if (HasPathTraversalSegment(requested)) {
        return false;
    }
    if (requested == assetPath) {
        return true;
    }
    if (!assetPath.IsEmpty() && requested.Size() >= assetPath.Size()) {
        const size_t diff = requested.Size() - assetPath.Size();
        if (memcmp(requested.Data() + diff, assetPath.Data(), assetPath.Size()) == 0 &&
            (diff == 0u || requested.Data()[diff - 1u] == '/' || requested.Data()[diff - 1u] == '\\')) {
            return true;
        }
    }
    return false;
}

// All bridge uploads retry a full queue once after a non-blocking poll.
// Only the full texture path below can escalate a second capacity error to WaitIdle.
[[nodiscard]] NOVA_UI_NOINLINE ErrorCode WriteBufferWithPoll(rhi::IDevice& device, rhi::BufferHandle buffer,
                                                            uint64_t offset, Span<const uint8_t> bytes) noexcept {
    const ErrorCode first = device.WriteBuffer(buffer, offset, bytes).Code();
    if (first != ErrorCode::OutOfCapacity) {
        return first;
    }
    device.Poll();
    return device.WriteBuffer(buffer, offset, bytes).Code();
}

// Release matching RmlUi FileTextureDatabase entries for this render interface so live UI <img>
// elements reload updated pixels/dimensions on next render and old GPU textures retire cleanly
// during live execution (CORE-49 G-03). CallbackTextureDatabase (glyph atlas) is untouched.
[[nodiscard]] NOVA_UI_NOINLINE bool InvalidateRmlCachedTexturesForPath(NovaRmlRenderInterface* self, StringView path,
                                                                       bool relayoutLiveDocs) noexcept {
    if (self == nullptr || path.IsEmpty()) {
        return false;
    }
    bool releasedAny = false;
    const Rml::StringList sources = Rml::GetTextureSourceList();
    for (size_t i = 0u; i < sources.size(); ++i) {
        const Rml::String& src = sources[i];
        const StringView srcView(src.c_str(), src.size());
        if (PathMatchesAsset(srcView, path)) {
            if (Rml::ReleaseTexture(src, self)) {
                releasedAny = true;
            }
        }
    }
    if (!releasedAny) {
        const Rml::String direct(path.Data(), path.Size());
        if (Rml::ReleaseTexture(direct, self)) {
            releasedAny = true;
        }
    }
    if (releasedAny) {
        const int numContexts = Rml::GetNumContexts();
        for (int c = 0; c < numContexts; ++c) {
            Rml::Context* ctx = Rml::GetContext(c);
            if (ctx == nullptr) {
                continue;
            }
            const int numDocs = ctx->GetNumDocuments();
            for (int d = 0; d < numDocs; ++d) {
                Rml::ElementDocument* doc = ctx->GetDocument(d);
                if (auto* tracked = rmlui_dynamic_cast<NovaTrackedDocument*>(doc)) {
                    tracked->InvalidateLayout();
                    if (relayoutLiveDocs) {
                        doc->UpdateDocument();
                    }
                }
            }
        }
    }
    return releasedAny;
}

} // namespace

Result<void> NovaRmlRenderInterface::Initialize(AllocatorContext allocator, rhi::IDevice* device,
                                                render::Graphics2D* graphics2D, uint16_t canvasId, int32_t canvasOrder,
                                                uint16_t viewportId, UiMeshSubmitMode meshSubmitMode) noexcept {
    Shutdown();
    m_allocator = allocator;
    m_device = device;
    m_deviceEpoch = device != nullptr ? device->GetEpoch() : 0u;
    m_defaultGraphics2D = graphics2D;
    m_activeGraphics2D = graphics2D;
    m_canvasId = canvasId;
    m_canvasOrder = canvasOrder;
    m_viewportId = viewportId;
    m_meshSubmitMode = meshSubmitMode;

    m_lastFrameDraws = Array<UiDrawRecord>(allocator);
    m_textureAssets = Array<RegisteredTextureAsset>(allocator);
    m_dirtyRectScratch = Array<uint8_t>(allocator);
    if (!m_lastFrameDraws.Reserve(kMaxCompiledGeometries) || !m_textureAssets.Reserve(16u)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "render bridge reserve failed", 1));
    }
    const Result<void> defInit = m_deferredQueue.Initialize(allocator, 512u);
    if (defInit.IsErr()) {
        return defInit;
    }

    for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
        m_geometries[i] = GeometrySlot{};
        m_geometries[i].cpuVertices = Array<render::Vertex2D>(allocator);
        m_geometries[i].cpuIndices = Array<uint32_t>(allocator);
        m_geometries[i].cpuIndices16 = Array<uint16_t>(allocator);
    }
    for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
        m_textures[i] = TextureSlot{};
        m_textures[i].cpuRgba = Array<uint8_t>(allocator);
    }
    m_textureStagingBuffer = rhi::BufferHandle{};
    m_textureStagingCapacity = 0u;
    m_stagingWritePos = 0u;
    m_stagingReadPos = 0u;
    m_stagingSpanHead = 0u;
    m_stagingSpanCount = 0u;
    m_stagingToken = {};
    m_lastSubmittedToken = {};
    m_lastGeneratedGlyphTexture = 0u;
    m_freeCursor = 0u;
    m_cpuReuseEnd = 0u;
    for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
        m_cacheHeads[i] = kMaxCompiledGeometries;
    }
    m_stats = UiRenderStats{};
    m_initialized = true;
    return Result<void>::Success();
}

void NovaRmlRenderInterface::Shutdown() noexcept {
    if (!m_initialized) {
        return;
    }
    NotifyFrameSubmitted({}, true);
    if (m_device != nullptr && !m_device->IsLost()) {
        (void)m_device->WaitIdle();
    }
    (void)m_deferredQueue.DestroyAll(&NovaRmlRenderInterface::DeferredDestroyCallback, this);
    ReleaseDeviceResources(m_device != nullptr && !m_device->IsLost());
    m_dirtyRectScratch.Reset();
    for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
        m_geometries[i].cpuVertices.Reset();
        m_geometries[i].cpuIndices.Reset();
        m_geometries[i].cpuIndices16.Reset();
        m_geometries[i].alive = false;
        m_geometries[i].vertexBuffer = rhi::BufferHandle{};
        m_geometries[i].indexBuffer = rhi::BufferHandle{};
    }
    for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
        m_textures[i].cpuRgba.Reset();
        m_textures[i].alive = false;
        m_textures[i].externalOwned = false;
        m_textures[i].rhiTexture = rhi::TextureHandle{};
        m_textures[i].lastUsedToken = rhi::SubmissionToken{};
        m_textures[i].drawnInCurrentFrame = false;
    }
    m_deferredQueue.Reset();
    m_unqueuedResources = 0u;
    m_lastFrameDraws.Reset();
    m_textureAssets.Reset();
    m_assetProviderFn = nullptr;
    m_assetProviderUserData = nullptr;
    m_textureInvalidatedFn = nullptr;
    m_textureInvalidatedUserData = nullptr;
    m_glyphSource = {};
    m_lastGeneratedGlyphTexture = 0u;
    m_device = nullptr;
    m_defaultGraphics2D = nullptr;
    m_activeGraphics2D = nullptr;
    m_initialized = false;
}

Result<void> NovaRmlRenderInterface::RegisterTextureAsset(StringView path, uint32_t width, uint32_t height,
                                                          Span<const uint8_t> rgbaPixels) noexcept {
    if (path.IsEmpty() || width == 0u || height == 0u) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid texture asset", 1));
    }
    if (width > INT32_MAX || height > INT32_MAX || width > SIZE_MAX / 4u / height) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "texture asset size overflow"));
    }
    const size_t expected = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (rgbaPixels.Size() < expected) {
        return Result<void>::Failure(MakeUiError(ErrorCode::BufferTooSmall, "texture RGBA bytes too small", 2));
    }
    // Update existing entry in-place if path already registered (atomic staging preserves old bytes on OOM).
    for (size_t i = 0; i < m_textureAssets.Size(); ++i) {
        if (m_textureAssets.Data()[i].path.Equals(path)) {
            RegisteredTextureAsset& existing = m_textureAssets.Data()[i];
            Array<uint8_t> staged(m_allocator);
            if (!ResizeBytes(staged, expected)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "texture asset update OOM", 3));
            }
            memcpy(staged.Data(), rgbaPixels.Data(), expected);
            const rhi::TextureHandle prevExt = existing.externalOwned ? existing.externalTexture : rhi::TextureHandle{};
            existing.rgba = std::move(staged);
            existing.width = width;
            existing.height = height;
            existing.externalOwned = false;
            existing.externalTexture = rhi::TextureHandle{};
            ++existing.assetVersion;
            const bool released = InvalidateRmlCachedTexturesForPath(this, path, !m_rendering);
            if (prevExt.IsValid() && !released) {
                NotifyExternalInvalidation(prevExt, UiBridgeTextureInvalidationReason::TextureReleased);
            }
            return Result<void>::Success();
        }
    }
    RegisteredTextureAsset asset;
    asset.path.Assign(path);
    asset.width = width;
    asset.height = height;
    asset.externalOwned = false;
    asset.assetVersion = 1u;
    asset.rgba = Array<uint8_t>(m_allocator);
    if (!ResizeBytes(asset.rgba, expected)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "texture asset copy OOM", 3));
    }
    memcpy(asset.rgba.Data(), rgbaPixels.Data(), expected);
    if (m_textureAssets.Size() >= m_textureAssets.Capacity()) {
        if (!m_textureAssets.Reserve(m_textureAssets.Capacity() * 2u + 8u)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "texture asset table OOM", 4));
        }
    }
    (void)m_textureAssets.TryPushBack(std::move(asset));
    (void)InvalidateRmlCachedTexturesForPath(this, path, !m_rendering);
    return Result<void>::Success();
}

Result<void> NovaRmlRenderInterface::RegisterExternalTextureAsset(StringView path, uint32_t width, uint32_t height,
                                                                  rhi::TextureHandle texture,
                                                                  uint64_t assetVersion) noexcept {
    if (path.IsEmpty() || width == 0u || height == 0u || width > INT32_MAX || height > INT32_MAX || !texture.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid external texture asset", 1));
    }
    for (size_t i = 0; i < m_textureAssets.Size(); ++i) {
        if (m_textureAssets.Data()[i].path.Equals(path)) {
            RegisteredTextureAsset& existing = m_textureAssets.Data()[i];
            const rhi::TextureHandle prevExt = existing.externalOwned ? existing.externalTexture : rhi::TextureHandle{};
            existing.width = width;
            existing.height = height;
            existing.externalOwned = true;
            existing.externalTexture = texture;
            existing.assetVersion = assetVersion;
            existing.rgba.Reset();
            const bool released = InvalidateRmlCachedTexturesForPath(this, path, !m_rendering);
            if (prevExt.IsValid() && prevExt != texture && !released) {
                NotifyExternalInvalidation(prevExt, UiBridgeTextureInvalidationReason::TextureReleased);
            }
            return Result<void>::Success();
        }
    }
    RegisteredTextureAsset asset;
    asset.path.Assign(path);
    asset.width = width;
    asset.height = height;
    asset.externalOwned = true;
    asset.externalTexture = texture;
    asset.assetVersion = assetVersion;
    asset.rgba = Array<uint8_t>(m_allocator);
    if (m_textureAssets.Size() >= m_textureAssets.Capacity()) {
        if (!m_textureAssets.Reserve(m_textureAssets.Capacity() * 2u + 8u)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "texture asset table OOM", 2));
        }
    }
    (void)m_textureAssets.TryPushBack(std::move(asset));
    (void)InvalidateRmlCachedTexturesForPath(this, path, !m_rendering);
    return Result<void>::Success();
}

void NovaRmlRenderInterface::UnregisterTextureAsset(StringView path) noexcept {
    for (size_t i = 0; i < m_textureAssets.Size(); ++i) {
        if (m_textureAssets.Data()[i].path.Equals(path)) {
            const rhi::TextureHandle ext = m_textureAssets.Data()[i].externalTexture;
            const size_t last = m_textureAssets.Size() - 1u;
            if (i != last) {
                m_textureAssets.Data()[i] = std::move(m_textureAssets.Data()[last]);
            }
            m_textureAssets.PopBack();
            const bool released = InvalidateRmlCachedTexturesForPath(this, path, false);
            if (ext.IsValid() && !released) {
                NotifyExternalInvalidation(ext, UiBridgeTextureInvalidationReason::TextureReleased);
            }
            return;
        }
    }
    (void)InvalidateRmlCachedTexturesForPath(this, path, false);
}

void NovaRmlRenderInterface::SetTextureAssetProvider(UiTextureAssetResolveFn fn, void* userData) noexcept {
    m_assetProviderFn = fn;
    m_assetProviderUserData = userData;
}

void NovaRmlRenderInterface::SetTextureInvalidationCallback(UiTextureInvalidatedFn fn, void* userData) noexcept {
    m_textureInvalidatedFn = fn;
    m_textureInvalidatedUserData = userData;
}

void NovaRmlRenderInterface::NotifyExternalInvalidation(rhi::TextureHandle texture,
                                                        UiBridgeTextureInvalidationReason reason) noexcept {
    if (m_textureInvalidatedFn != nullptr) {
        m_textureInvalidatedFn(m_textureInvalidatedUserData, texture, reason);
    }
}

void NovaRmlRenderInterface::BeginContextRender(render::Graphics2D* overrideG2D, float /*dpr*/) noexcept {
    m_renderFailed = false;
    m_rendering = true;
    m_activeGraphics2D = overrideG2D != nullptr ? overrideG2D : m_defaultGraphics2D;
    m_scissorEnabled = false;
    m_scissorRect = rhi::Rect2D{};
    m_hasCustomTransform = false;
    m_currentTransform = Mat3::Identity();
    m_lastFrameDraws.Clear();
    m_stats.drawCommandsLastFrame = 0u;
    m_stats.verticesLastFrame = 0u;
    m_stats.indicesLastFrame = 0u;
    if (m_activeGraphics2D != nullptr && m_activeGraphics2D->IsInitialized()) {
        m_activeGraphics2D->SetActiveCanvas(m_canvasId, m_canvasOrder, 0u, m_viewportId);
    }
}

void NovaRmlRenderInterface::EndContextRender() noexcept {
    m_rendering = false;
    m_scissorEnabled = false;
    m_hasCustomTransform = false;
    m_currentTransform = Mat3::Identity();
}

void NovaRmlRenderInterface::SetGlyphSource(DynamicGlyphAtlas* atlas, uint32_t pageIndex,
                                            uint32_t pageGeneration) noexcept {
    m_glyphSource = {atlas, pageIndex, pageGeneration};
}

void NovaRmlRenderInterface::RejectDraw() noexcept {
    m_renderFailed = true;
    ++m_stats.submissionRejections;
}

void NovaRmlRenderInterface::NotifyFrameSubmitted(rhi::SubmissionToken token, bool finalBatch,
                                                  Span<const rhi::TextureHandle> sampledTextures) noexcept {
    if (token.IsValid() && (token.epoch != m_deviceEpoch || token.value < m_lastSubmittedToken.value)) {
        return;
    }
    if (token.IsValid()) {
        m_lastSubmittedToken = token;
    }
    for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
        GeometrySlot& slot = m_geometries[i];
        if (!slot.drawnInCurrentFrame) {
            continue;
        }
        if (token.IsValid() && token.value > slot.lastUsedToken.value) {
            slot.lastUsedToken = token;
        }
        if (finalBatch) {
            slot.drawnInCurrentFrame = false;
            if (!slot.alive) {
                RetireGeometry(slot);
            }
        }
    }
    for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
        TextureSlot& slot = m_textures[i];
        if (!slot.drawnInCurrentFrame) {
            continue;
        }
        bool sampled = sampledTextures.IsEmpty();
        for (size_t j = 0; !sampled && j < sampledTextures.Size(); ++j) {
            sampled = sampledTextures[j] == slot.rhiTexture;
        }
        const GlyphSource& source = slot.source;
        if (sampled && token.IsValid()) {
            if (token.value > slot.lastUsedToken.value) {
                slot.lastUsedToken = token;
            }
            if (source.atlas != nullptr &&
                source.atlas->NotifyPageSubmitted(source.pageIndex, source.pageGeneration, token)) {
                ++m_stats.pageSamples;
            }
        }
        if (finalBatch) {
            if (source.atlas != nullptr) {
                source.atlas->UnpinPage(source.pageIndex, source.pageGeneration);
            }
            slot.drawnInCurrentFrame = false;
            if (!slot.alive) {
                RetireTexture(slot);
            }
        }
    }
}

size_t NovaRmlRenderInterface::CollectDeferredDeletions(rhi::SubmissionToken completedToken) noexcept {
    if (m_device == nullptr || completedToken.epoch != m_deviceEpoch || !m_device->IsComplete(completedToken)) {
        return 0u;
    }
    ReclaimCompletedStagingSpans();
    const size_t destroyed =
        m_deferredQueue.CollectCompleted(completedToken, &NovaRmlRenderInterface::DeferredDestroyCallback, this);
    if (m_unqueuedResources != 0u) {
        for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
            GeometrySlot& slot = m_geometries[i];
            if (!slot.alive && !slot.drawnInCurrentFrame) {
                RetireGeometry(slot);
            }
        }
        for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
            TextureSlot& slot = m_textures[i];
            if (!slot.alive && !slot.drawnInCurrentFrame) {
                RetireTexture(slot);
            }
        }
    }
    m_stats.deferredPendingGeometries = PendingDeferredCount();
    m_stats.deferredDestroyedGeometries = static_cast<uint32_t>(m_deferredQueue.DestroyedCount());
    return destroyed;
}

Result<void> NovaRmlRenderInterface::RebindDevice(rhi::IDevice* newDevice) noexcept {
    if (newDevice != nullptr && newDevice->IsLost()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "replacement device lost"));
    }
    NotifyFrameSubmitted({}, true);
    bool releaseOld = m_device != nullptr && m_device->GetEpoch() == m_deviceEpoch && !m_device->IsLost();
    if (releaseOld) {
        const Result<void> idle = m_device->WaitIdle();
        if (idle.IsErr() && newDevice != nullptr) {
            return idle;
        }
        releaseOld = idle.IsOk();
    }
    // OnDeviceLost may release the device as soon as detach returns. If it
    // cannot drain, leave GPU reclamation to its teardown. Retain queue
    // storage so detaching never needs a fresh allocation.
    (void)m_deferredQueue.DestroyAll(releaseOld ? &NovaRmlRenderInterface::DeferredDestroyCallback : nullptr, this);
    ReleaseDeviceResources(releaseOld);
    m_unqueuedResources = 0u;
    m_device = newDevice;
    m_deviceEpoch = newDevice != nullptr ? newDevice->GetEpoch() : 0u;
    m_stagingToken = {};
    m_lastSubmittedToken = {};

    NotifyExternalInvalidation(rhi::TextureHandle{}, UiBridgeTextureInvalidationReason::DeviceRebound);

    uint64_t geometryBytes = 0u;
    for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
        GeometrySlot& slot = m_geometries[i];
        slot.vertexBuffer = rhi::BufferHandle{};
        slot.indexBuffer = rhi::BufferHandle{};
        slot.deviceEpoch = 0u;
        slot.lastUsedToken = rhi::SubmissionToken{};
        if (slot.alive) {
            slot.needsGpuRebuild = true;
            geometryBytes += static_cast<uint64_t>(slot.cpuVertices.Size()) * sizeof(render::Vertex2D);
            geometryBytes += static_cast<uint64_t>(slot.cpuIndices.Size()) * sizeof(uint32_t);
        }
    }
    for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
        TextureSlot& tslot = m_textures[i];
        tslot.rhiTexture = rhi::TextureHandle{};
        tslot.deviceEpoch = 0u;
        tslot.lastUsedToken = rhi::SubmissionToken{};
        tslot.drawnInCurrentFrame = false;
    }
    for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
        TextureSlot& tslot = m_textures[i];
        if (tslot.alive && !tslot.externalOwned && m_device != nullptr && !m_device->IsLost() && tslot.width > 0 &&
            tslot.height > 0) {
            rhi::TextureDesc td;
            td.label = NOVA_UI_LABEL("UI.RebuiltTexture");
            td.dimension = rhi::TextureDimension::Dim2D;
            td.format = rhi::Format::RGBA8Unorm;
            td.extent = rhi::Extent3D{static_cast<uint32_t>(tslot.width), static_cast<uint32_t>(tslot.height), 1u};
            td.mipLevels = 1u;
            td.arrayLayers = 1u;
            td.sampleCount = 1u;
            td.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
            const Result<rhi::TextureHandle> created = m_device->CreateTexture(td);
            if (created.IsOk()) {
                const size_t expectedBytes =
                    static_cast<size_t>(tslot.width) * static_cast<size_t>(tslot.height) * 4u;
                bool uploadOk = false;
                rhi::SubmissionToken uploadToken{};
                if (tslot.cpuRgba.Size() >= expectedBytes) {
                    uploadOk = UploadTexturePixels(created.Value(), static_cast<uint32_t>(tslot.width),
                                                   static_cast<uint32_t>(tslot.height),
                                                   Span<const uint8_t>(tslot.cpuRgba.Data(), expectedBytes),
                                                   &uploadToken);
                }
                if (uploadOk) {
                    tslot.rhiTexture = created.Value();
                    tslot.deviceEpoch = m_deviceEpoch;
                    tslot.lastUsedToken = uploadToken;
                } else {
                    if (!uploadToken.IsValid() || m_device->IsComplete(uploadToken) || m_device->WaitIdle().IsOk()) {
                        (void)m_device->RetireTexture(created.Value());
                    }
                }
            }
            if (!tslot.rhiTexture.IsValid()) {
                return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UI texture rebuild failed", i));
            }
        }
    }
    // A restored page can occupy the entire replacement upload ring. Finish the
    // recovery uploads before lazy mesh rebuilds compete for those same bytes.
    if (!ShouldSubmitCpuMesh() && m_stagingToken.IsValid() && geometryBytes > m_device->GetUploadRing().FreeBytes()) {
        const auto recovered = m_device->WaitIdle();
        if (recovered.IsErr()) {
            return recovered;
        }
    }
    m_stats.deferredPendingGeometries = 0u;
    return Result<void>::Success();
}

bool NovaRmlRenderInterface::UpdateGlyphPageDirtyRects(Rml::TextureHandle bridgeTexture, uint32_t pageWidth,
                                                       uint32_t pageHeight, Span<const uint8_t> pageR8,
                                                       Span<const AtlasDirtyRect> dirtyRects) noexcept {
    if (bridgeTexture == 0u || dirtyRects.IsEmpty() || pageWidth == 0u || pageHeight == 0u) {
        return false;
    }
    uint32_t texSlotIdx = 0u;
    uint32_t texGen = 0u;
    if (!DecodeBridgeHandle(bridgeTexture, kMaxBridgeTextures, texSlotIdx, texGen)) {
        return false;
    }
    TextureSlot& slot = m_textures[texSlotIdx];
    if (!slot.alive || slot.externalOwned || slot.generation != texGen ||
        static_cast<uint32_t>(slot.width) != pageWidth || static_cast<uint32_t>(slot.height) != pageHeight) {
        return false;
    }
    const size_t pagePixelCount = static_cast<size_t>(pageWidth) * static_cast<size_t>(pageHeight);
    if (pageR8.Size() < pagePixelCount || slot.cpuRgba.Size() < pagePixelCount * 4u) {
        return false;
    }

    // 1. Update ONLY dirty sub-rectangles in slot.cpuRgba (keeps CPU copy synced for device-lost rebuild;
    //    zero neighbor pixel pollution, strict premultiplied RGBA8: {a, a, a, a}).
    uint64_t totalDirtyRgbaBytes = 0u;
    uint64_t totalStagingBytes = 0u;
    for (size_t i = 0u; i < dirtyRects.Size(); ++i) {
        const AtlasDirtyRect& r = dirtyRects[i];
        if (r.width == 0u || r.height == 0u || r.x >= pageWidth || r.y >= pageHeight) {
            continue;
        }
        const uint32_t w = (r.x + r.width <= pageWidth) ? r.width : (pageWidth - r.x);
        const uint32_t h = (r.y + r.height <= pageHeight) ? r.height : (pageHeight - r.y);
        for (uint32_t row = 0u; row < h; ++row) {
            const uint8_t* srcRow = pageR8.Data() + static_cast<size_t>(r.y + row) * pageWidth + r.x;
            uint8_t* dstRow =
                slot.cpuRgba.Data() + (static_cast<size_t>(r.y + row) * pageWidth + r.x) * 4u;
            for (uint32_t col = 0u; col < w; ++col) {
                const uint8_t a = srcRow[col];
                dstRow[col * 4u + 0u] = a;
                dstRow[col * 4u + 1u] = a;
                dstRow[col * 4u + 2u] = a;
                dstRow[col * 4u + 3u] = a;
            }
        }
        const uint64_t rectBytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4u;
        totalDirtyRgbaBytes += rectBytes;
        totalStagingBytes += AlignUpU64(rectBytes, 4u);
    }

    if (totalDirtyRgbaBytes == 0u) {
        return true;
    }

    // Headless (no GPU device): CPU copy already updated in-place.
    if (m_device == nullptr) {
        ++m_stats.glyphPageDirtyUploads;
        m_stats.glyphPageDirtyUploadBytes += totalDirtyRgbaBytes;
        m_stats.textureUploadBytes += totalDirtyRgbaBytes;
        return true;
    }

    if (m_device->IsLost() || m_device->GetEpoch() != m_deviceEpoch || !slot.rhiTexture.IsValid() ||
        slot.deviceEpoch != m_deviceEpoch) {
        return false;
    }

    // 2. Upload dirty rects in upload-ring-safe chunks (ZERO WaitIdle(), ZERO GPU readback, ZERO texture recreation!).
    const size_t ringCap = m_device->GetUploadRing().CapacityBytes();
    const uint64_t chunkBudget = ringCap > 0u ? static_cast<uint64_t>(ringCap / 2u) : UINT64_MAX;

    // Fast path: batch all dirty rects into a single CommandBuffer when they fit within upload-ring chunk budget.
    if (totalStagingBytes <= chunkBudget) {
        uint64_t stagingBaseOffset = 0u;
        if (!AllocateStagingRegion(totalStagingBytes, stagingBaseOffset)) {
            return false;
        }
        rhi::CommandEncoder encoder;
        rhi::CommandEncoderDescriptor encDesc;
        encDesc.label = NOVA_UI_LABEL("UI.GlyphDirtyRectUpload");
        if (encoder.Initialize(*m_device, m_allocator, encDesc).IsErr()) {
            return false;
        }
        uint64_t curStagingOffset = stagingBaseOffset;
        for (size_t i = 0u; i < dirtyRects.Size(); ++i) {
            const AtlasDirtyRect& r = dirtyRects[i];
            if (r.width == 0u || r.height == 0u || r.x >= pageWidth || r.y >= pageHeight) {
                continue;
            }
            const uint32_t w = (r.width <= pageWidth - r.x) ? r.width : (pageWidth - r.x);
            const uint32_t h = (r.height <= pageHeight - r.y) ? r.height : (pageHeight - r.y);
            if (!StageDirtyRectSubImage(slot, encoder, curStagingOffset, pageWidth, r.x, r.y, w, h)) {
                return false;
            }
            curStagingOffset += AlignUpU64(static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4u, 4u);
        }
        if (!FinishAndSubmitDirtyRectUpload(slot, encoder, stagingBaseOffset, totalStagingBytes)) {
            return false;
        }
    } else {
        // Chunked path: split large dirty batches / full-page refreshes into upload-ring-sized strips (ZERO WaitIdle).
        for (size_t i = 0u; i < dirtyRects.Size(); ++i) {
            const AtlasDirtyRect& r = dirtyRects[i];
            if (r.width == 0u || r.height == 0u || r.x >= pageWidth || r.y >= pageHeight) {
                continue;
            }
            const uint32_t w = (r.width <= pageWidth - r.x) ? r.width : (pageWidth - r.x);
            const uint32_t h = (r.height <= pageHeight - r.y) ? r.height : (pageHeight - r.y);
            const uint64_t rowBytes64 = static_cast<uint64_t>(w) * 4u;
            if (rowBytes64 == 0u || rowBytes64 > UINT32_MAX) {
                return false;
            }
            uint32_t maxRows = h;
            if (chunkBudget != UINT64_MAX && rowBytes64 * static_cast<uint64_t>(h) > chunkBudget) {
                const uint64_t rowsFit = chunkBudget / rowBytes64;
                maxRows = rowsFit > 0u ? static_cast<uint32_t>(rowsFit < h ? rowsFit : h) : 1u;
            }
            uint32_t rowOff = 0u;
            while (rowOff < h) {
                const uint32_t stripH = (h - rowOff) < maxRows ? (h - rowOff) : maxRows;
                const uint64_t alignedBytes = AlignUpU64(rowBytes64 * static_cast<uint64_t>(stripH), 4u);
                uint64_t stagingOffset = 0u;
                if (!AllocateStagingRegion(alignedBytes, stagingOffset)) {
                    return false;
                }
                rhi::CommandEncoder encoder;
                rhi::CommandEncoderDescriptor encDesc;
                encDesc.label = NOVA_UI_LABEL("UI.GlyphDirtyRectUpload");
                if (encoder.Initialize(*m_device, m_allocator, encDesc).IsErr() ||
                    !StageDirtyRectSubImage(slot, encoder, stagingOffset, pageWidth, r.x, r.y + rowOff, w, stripH) ||
                    !FinishAndSubmitDirtyRectUpload(slot, encoder, stagingOffset, alignedBytes)) {
                    return false;
                }
                rowOff += stripH;
            }
        }
    }

    ++m_stats.glyphPageDirtyUploads;
    m_stats.glyphPageDirtyUploadBytes += totalDirtyRgbaBytes;
    m_stats.textureUploadBytes += totalDirtyRgbaBytes;
    return true;
}

bool NovaRmlRenderInterface::StageDirtyRectSubImage(TextureSlot& slot, rhi::CommandEncoder& encoder,
                                                    uint64_t stagingOffset, uint32_t pageWidth, uint32_t rx,
                                                    uint32_t ry, uint32_t w, uint32_t h) noexcept {
    const size_t rowBytes = static_cast<size_t>(w) * 4u;
    const size_t stripBytes = rowBytes * static_cast<size_t>(h);
    const uint8_t* uploadSrc = nullptr;
    if (w == pageWidth) {
        uploadSrc = slot.cpuRgba.Data() + static_cast<size_t>(ry) * static_cast<size_t>(pageWidth) * 4u;
    } else {
        if (m_dirtyRectScratch.Size() < stripBytes && !ResizeBytes(m_dirtyRectScratch, stripBytes)) {
            return false;
        }
        for (uint32_t row = 0u; row < h; ++row) {
            const uint8_t* srcRow = slot.cpuRgba.Data() + (static_cast<size_t>(ry + row) * pageWidth + rx) * 4u;
            memcpy(m_dirtyRectScratch.Data() + static_cast<size_t>(row) * rowBytes, srcRow, rowBytes);
        }
        uploadSrc = m_dirtyRectScratch.Data();
    }
    if (WriteBufferWithPoll(*m_device, m_textureStagingBuffer, stagingOffset,
                            Span<const uint8_t>(uploadSrc, stripBytes)) != ErrorCode::Ok) {
        return false;
    }
    rhi::BufferTextureCopy copy;
    copy.buffer = m_textureStagingBuffer;
    copy.bufferOffset = stagingOffset;
    copy.bytesPerRow = static_cast<uint32_t>(rowBytes);
    copy.rowsPerImage = h;
    copy.texture = slot.rhiTexture;
    copy.mipLevel = 0u;
    copy.arrayLayer = 0u;
    copy.origin = rhi::Origin3D{rx, ry, 0u};
    copy.extent = rhi::Extent3D{w, h, 1u};
    return encoder.CopyBufferToTexture(copy).IsOk();
}

bool NovaRmlRenderInterface::FinishAndSubmitDirtyRectUpload(TextureSlot& slot, rhi::CommandEncoder& encoder,
                                                            uint64_t baseOffset, uint64_t alignedBytes) noexcept {
    const Result<rhi::CommandBuffer> cmdBuf = encoder.Finish();
    if (cmdBuf.IsErr()) {
        return false;
    }
    const Result<rhi::SubmissionToken> submitRes = m_device->Submit(cmdBuf.Value());
    if (submitRes.IsErr()) {
        return false;
    }
    const rhi::SubmissionToken token = submitRes.Value();
    RecordStagingSpanToken(baseOffset, alignedBytes, token);
    if (token.IsValid() && (slot.lastUsedToken.epoch != token.epoch || token.value > slot.lastUsedToken.value)) {
        slot.lastUsedToken = token;
    }
    return true;
}

Rml::CompiledGeometryHandle NovaRmlRenderInterface::CompileGeometry(Rml::Span<const Rml::Vertex> vertices,
                                                                    Rml::Span<const int> indices) {
    ++m_stats.geometryRequests;
    const size_t vCount = vertices.size();
    const size_t iCount = indices.size();
    if (vCount == 0u || iCount == 0u || iCount % 3u != 0u || vCount > UINT32_MAX || iCount > UINT32_MAX ||
        vCount > SIZE_MAX / sizeof(Rml::Vertex) || iCount > SIZE_MAX / sizeof(int)) {
        RejectDraw();
        return 0;
    }
    for (size_t i = 0; i < iCount; ++i) {
        const int idx = indices[i];
        if (idx < 0 || static_cast<size_t>(idx) >= vCount) {
            ++m_stats.invalidIndexRejections;
            RejectDraw();
            return 0;
        }
    }

    const bool cpu = ShouldSubmitCpuMesh();
    const uint64_t key = cpu ? Hash64(vertices.data(), vCount * sizeof(Rml::Vertex),
                                      Hash64(indices.data(), iCount * sizeof(int), 0x433135u))
                             : 0u;
    if (cpu) {
        // RmlUi may release a whole screen before rebuilding it in another
        // locale. Keep room for both sets plus a small stream of changing
        // labels. Recycling starts here, but the full pool remains available.
        constexpr uint32_t kTransientSlots = 64u;
        const uint32_t workingSet = 2u * (m_stats.activeGeometries + 1u) + kTransientSlots;
        if (workingSet > m_cpuReuseEnd) {
            m_cpuReuseEnd = workingSet < kMaxCompiledGeometries ? workingSet : kMaxCompiledGeometries;
        }
        uint32_t index = m_cacheHeads[key % kMaxCompiledGeometries];
        for (uint32_t probe = 0; index < kMaxCompiledGeometries && probe < 16u; ++probe) {
            GeometrySlot& cached = m_geometries[index];
            if (cached.key == key && Matches(cached, vertices, indices)) {
                RemoveCached(cached);
                cached.alive = true;
                cached.glyphUvs = {};
                cached.needsGpuRebuild = false;
                ++m_stats.geometryCacheHits;
                ++m_stats.activeGeometries;
                return static_cast<Rml::CompiledGeometryHandle>(EncodeBridgeHandle(index, cached.generation));
            }
            index = cached.next;
        }
    }

    // An unused slot retains three array capacities. Cycling through the entire
    // pool on misses would keep growing those arrays for minutes on a small HUD.
    if (cpu && m_freeCursor >= m_cpuReuseEnd) {
        m_freeCursor = 0u;
    }
    uint32_t freeSlot = kMaxCompiledGeometries;
    for (uint32_t count = 0; count < kMaxCompiledGeometries; ++count) {
        const uint32_t i = m_freeCursor;
        m_freeCursor = (m_freeCursor + 1u) % kMaxCompiledGeometries;
        if (!m_geometries[i].alive && !m_geometries[i].drawnInCurrentFrame &&
            !m_geometries[i].vertexBuffer.IsValid() && !m_geometries[i].indexBuffer.IsValid()) {
            freeSlot = i;
            break;
        }
    }
    if (freeSlot >= kMaxCompiledGeometries) {
        RejectDraw();
        return 0;
    }

    // On a CPU miss, try other idle slots before growing three retained arrays.
    // Keep the original slot as fallback and bound lookahead to the reuse window.
    // TD-022: For nontrivial misses landing on a virgin slot (e.g. after a
    // heavy window closes and leaves hundreds of virgin slots in [0, m_cpuReuseEnd)),
    // also search fitting idle slots once >=2 cached copies exist, preserving 2-way
    // ABA cache hits while preventing unbounded duplicate oversize allocations.
    if (cpu) {
        const auto fits = [vCount, iCount](const GeometrySlot& item) noexcept {
            return item.cpuVertices.Capacity() >= vCount && item.cpuIndices.Capacity() >= iCount &&
                   (vCount > UINT16_MAX || item.cpuIndices16.Capacity() >= iCount);
        };
        const GeometrySlot& first = m_geometries[freeSlot];
        const bool firstIsVirgin = (first.cpuVertices.Capacity() == 0u);
        const bool isLargeMesh = (vCount >= 128u || iCount >= 192u);
        // Even a short text run can retain several KiB across the three arrays.
        // Keep tiny quads on the cheap path. Only large meshes scan beyond 256 slots.
        const bool searchUnused = isLargeMesh ||
            vCount * sizeof(render::Vertex2D) + iCount * (sizeof(uint32_t) + sizeof(uint16_t)) >= 1024u;
        if (!fits(first) && (!firstIsVirgin || (searchUnused && m_stats.releasedGeometries > 0u))) {
            const uint32_t scanLimit = isLargeMesh ? m_cpuReuseEnd : (m_cpuReuseEnd < 256u ? m_cpuReuseEnd : 256u);
            const size_t maxVirginCap =
                (vCount <= SIZE_MAX / 4u) ? (static_cast<size_t>(vCount) * 4u + 64u) : SIZE_MAX;
            uint32_t next = m_freeCursor;
            uint32_t bestSlot = freeSlot;
            size_t best = SIZE_MAX;
            uint32_t virginFitCount = 0u;
            for (uint32_t n = 0u; n < scanLimit; ++n) {
                if (next >= m_cpuReuseEnd) {
                    next = 0u;
                }
                const GeometrySlot& other = m_geometries[next];
                if (!other.alive && !other.drawnInCurrentFrame && !other.vertexBuffer.IsValid() &&
                    !other.indexBuffer.IsValid() && fits(other) &&
                    (!firstIsVirgin || other.cpuVertices.Capacity() <= maxVirginCap)) {
                    if (firstIsVirgin) {
                        ++virginFitCount;
                    }
                    if (other.cpuVertices.Capacity() < best) {
                        bestSlot = next;
                        best = other.cpuVertices.Capacity();
                    }
                    if (best == vCount && (!firstIsVirgin || virginFitCount >= 2u)) {
                        break;
                    }
                }
                ++next;
            }
            if (!firstIsVirgin || virginFitCount >= 2u) {
                freeSlot = bestSlot;
            }
        }
    }
    GeometrySlot& slot = m_geometries[freeSlot];
    RemoveCached(slot);
    slot.key = key;
    slot.cpuVertices.Clear();
    slot.cpuIndices.Clear();
    slot.cpuIndices16.Clear();
    if (!slot.cpuVertices.Reserve(vCount) || !slot.cpuIndices.Reserve(iCount) ||
        (vCount <= UINT16_MAX && !slot.cpuIndices16.Reserve(iCount))) {
        RejectDraw();
        return 0;
    }

    for (size_t i = 0; i < vCount; ++i) {
        const Rml::Vertex& src = vertices[i];
        render::Vertex2D dst;
        dst.x = src.position.x;
        dst.y = src.position.y;
        dst.colorRGBA = render::PackRGBA8(src.colour.red, src.colour.green, src.colour.blue, src.colour.alpha);
        dst.u = src.tex_coord.x;
        dst.v = src.tex_coord.y;
        (void)slot.cpuVertices.TryPushBack(dst);
    }
    for (size_t i = 0; i < iCount; ++i) {
        (void)slot.cpuIndices.TryPushBack(static_cast<uint32_t>(indices[i]));
        if (vCount <= UINT16_MAX) {
            (void)slot.cpuIndices16.TryPushBack(static_cast<uint16_t>(indices[i]));
        }
    }

    slot.alive = true;
    slot.glyphUvs = {};
    slot.vertexCount = static_cast<uint32_t>(vCount);
    slot.indexCount = static_cast<uint32_t>(iCount);
    slot.vertexBuffer = rhi::BufferHandle{};
    slot.indexBuffer = rhi::BufferHandle{};
    slot.deviceEpoch = 0u;
    slot.lastUsedToken = rhi::SubmissionToken{};
    slot.drawnInCurrentFrame = false;
    slot.needsGpuRebuild = false;

    if (!ShouldSubmitCpuMesh() && !UploadGeometryGpuBuffers(slot)) {
        RejectDraw();
        slot.alive = false;
        return 0;
    }

    ++m_stats.compiledGeometries;
    ++m_stats.activeGeometries;
    return static_cast<Rml::CompiledGeometryHandle>(EncodeBridgeHandle(freeSlot, slot.generation));
}

void NovaRmlRenderInterface::RenderGeometry(Rml::CompiledGeometryHandle geometry, Rml::Vector2f translation,
                                            Rml::TextureHandle texture) {
    if (m_rendering && m_renderFailed) {
        return;
    }
    uint32_t geoSlotIdx = 0u;
    uint32_t geoGen = 0u;
    if (!DecodeBridgeHandle(geometry, kMaxCompiledGeometries, geoSlotIdx, geoGen) ||
        !m_geometries[geoSlotIdx].alive || m_geometries[geoSlotIdx].generation != geoGen ||
        (m_device != nullptr && (m_device->IsLost() || m_device->GetEpoch() != m_deviceEpoch))) {
        ++m_stats.staleGeometryRejections;
        RejectDraw();
        return;
    }
    GeometrySlot& geoSlot = m_geometries[geoSlotIdx];
    TextureSlot* texSlot = nullptr;
    rhi::TextureHandle resolvedRhiTex{};
    if (texture != 0) {
        uint32_t texSlotIdx = 0u;
        uint32_t texGen = 0u;
        if (!DecodeBridgeHandle(texture, kMaxBridgeTextures, texSlotIdx, texGen)) {
            ++m_stats.staleTextureRejections;
            RejectDraw();
            return;
        }
        texSlot = &m_textures[texSlotIdx];
        resolvedRhiTex = texSlot->rhiTexture;
        const GlyphSource& source = texSlot->source;
        if (!texSlot->alive || texSlot->generation != texGen ||
            (m_device != nullptr &&
             (texSlot->deviceEpoch != m_deviceEpoch || resolvedRhiTex.DeviceEpoch() != m_deviceEpoch ||
              m_device->GetTextureDesc(resolvedRhiTex).IsErr())) ||
            (source.atlas != nullptr && source.atlas->PageGeneration(source.pageIndex) != source.pageGeneration)) {
            ++m_stats.staleTextureRejections;
            RejectDraw();
            return;
        }
    }

    const GlyphSource source = texSlot != nullptr ? texSlot->source : GlyphSource{};
    const GlyphSource& uvs = geoSlot.glyphUvs;
    if (uvs.atlas != nullptr && (uvs.atlas != source.atlas || uvs.pageIndex != source.pageIndex ||
                                 uvs.pageGeneration != source.pageGeneration)) {
        ++m_stats.staleGeometryRejections;
        RejectDraw();
        return;
    }
    geoSlot.glyphUvs = source;

    const bool submitCpu = ShouldSubmitCpuMesh() ||
        (m_device->GetBackendType() != rhi::BackendType::Null &&
         (m_hasCustomTransform || translation.x != 0.0f || translation.y != 0.0f ||
          (m_activeGraphics2D != nullptr && m_activeGraphics2D->IsInitialized() &&
           m_activeGraphics2D->CurrentOpacity() != 1.0f)));
    if (!submitCpu && geoSlot.needsGpuRebuild) {
        if (!UploadGeometryGpuBuffers(geoSlot)) {
            RejectDraw();
            return;
        }
        geoSlot.needsGpuRebuild = false;
        ++m_stats.epochRebuiltGeometries;
    }
    if (!submitCpu &&
        (geoSlot.deviceEpoch != m_deviceEpoch || geoSlot.vertexBuffer.DeviceEpoch() != m_deviceEpoch ||
         geoSlot.indexBuffer.DeviceEpoch() != m_deviceEpoch || m_device->GetBufferDesc(geoSlot.vertexBuffer).IsErr() ||
         m_device->GetBufferDesc(geoSlot.indexBuffer).IsErr())) {
        ++m_stats.staleGeometryRejections;
        RejectDraw();
        return;
    }

    Mat3 transMat = Mat3::Identity();
    transMat.m[0][2] = translation.x;
    transMat.m[1][2] = translation.y;
    const Mat3 finalTransform = m_hasCustomTransform ? m_currentTransform.Multiply(transMat) : transMat;
    const rhi::Rect2D scissorToSubmit = m_scissorRect;
    if (m_lastFrameDraws.Size() == m_lastFrameDraws.Capacity()) {
        RejectDraw();
        return;
    }
    if (m_activeGraphics2D != nullptr) {
        if (!m_activeGraphics2D->IsInitialized()) {
            RejectDraw();
            return;
        }
        if (m_scissorEnabled && m_activeGraphics2D->PushClipRect(scissorToSubmit).IsErr()) {
            ++m_stats.clipRejections;
            RejectDraw();
            return;
        }
        render::Mesh2DData mesh;
        mesh.vertexCount = geoSlot.vertexCount;
        mesh.indexCount = geoSlot.indexCount;
        if (!submitCpu) {
            mesh.indexFormat = rhi::IndexFormat::Uint32;
            mesh.vertexBuffer = geoSlot.vertexBuffer;
            mesh.indexBuffer = geoSlot.indexBuffer;
        } else {
            mesh.vertices = geoSlot.cpuVertices.AsSpan();
            if (!geoSlot.cpuIndices16.IsEmpty()) {
                mesh.indexFormat = rhi::IndexFormat::Uint16;
                mesh.indices16 = geoSlot.cpuIndices16.AsSpan();
            } else {
                mesh.indexFormat = rhi::IndexFormat::Uint32;
                mesh.indices32 = geoSlot.cpuIndices.AsSpan();
            }
        }
        mesh.texture = resolvedRhiTex;
        mesh.blendMode = static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
        mesh.transform = finalTransform;

        const bool needPin = source.atlas != nullptr && m_device != nullptr && !texSlot->drawnInCurrentFrame;
        const size_t itemsBefore = m_activeGraphics2D->Items().Size();
        const bool pinned = !needPin || source.atlas->PinPage(source.pageIndex, source.pageGeneration);
        const bool ok = pinned && m_activeGraphics2D->DrawMesh(mesh).IsOk();
        if (m_scissorEnabled && m_activeGraphics2D->PopClipRect().IsErr()) {
            RejectDraw();
        }
        if (!ok || itemsBefore == m_activeGraphics2D->Items().Size()) {
            if (needPin && pinned) {
                source.atlas->UnpinPage(source.pageIndex, source.pageGeneration);
            }
            if (!ok) {
                RejectDraw();
            }
            return;
        }
        if (!submitCpu) {
            geoSlot.drawnInCurrentFrame = true;
        }
        if (texSlot != nullptr && m_device != nullptr) {
            texSlot->drawnInCurrentFrame = true;
        }
        if (submitCpu) {
            m_stats.cpuTransformBytes += static_cast<uint64_t>(mesh.vertexCount) * sizeof(render::Vertex2D);
        }
        ++m_stats.graphics2DSubmissions;
    }
    if (texSlot != nullptr) {
        ++texSlot->drawHits;
    }

    UiDrawRecord rec;
    rec.geometryHandle = static_cast<uint64_t>(geometry);
    rec.textureHandle = static_cast<uint64_t>(texture);
    rec.vertexBuffer = geoSlot.vertexBuffer;
    rec.indexBuffer = geoSlot.indexBuffer;
    rec.rhiTexture = resolvedRhiTex;
    rec.vertexCount = geoSlot.vertexCount;
    rec.indexCount = geoSlot.indexCount;
    rec.translationX = translation.x;
    rec.translationY = translation.y;
    rec.scissorEnabled = m_scissorEnabled;
    rec.scissorRect = scissorToSubmit;
    rec.hasCustomTransform = m_hasCustomTransform;
    rec.transform = finalTransform;

    (void)m_lastFrameDraws.TryPushBack(rec);
    ++m_stats.drawCommandsLastFrame;
    m_stats.verticesLastFrame += geoSlot.vertexCount;
    m_stats.indicesLastFrame += geoSlot.indexCount;
}

void NovaRmlRenderInterface::ReleaseGeometry(Rml::CompiledGeometryHandle geometry) {
    uint32_t geoSlotIdx = 0u;
    uint32_t geoGen = 0u;
    if (!DecodeBridgeHandle(geometry, kMaxCompiledGeometries, geoSlotIdx, geoGen)) {
        return;
    }
    GeometrySlot& slot = m_geometries[geoSlotIdx];
    if (!slot.alive || slot.generation != geoGen) {
        return;
    }

    slot.alive = false;
    slot.generation = BumpGen20(slot.generation);
    if (ShouldSubmitCpuMesh() && !slot.drawnInCurrentFrame && !slot.vertexBuffer.IsValid()) {
        uint32_t& head = m_cacheHeads[slot.key % kMaxCompiledGeometries];
        if (head < kMaxCompiledGeometries) {
            m_geometries[head].prev = geoSlotIdx;
        }
        slot.next = head;
        slot.cached = true;
        head = geoSlotIdx;
    }
    m_unqueuedResources += static_cast<uint32_t>(slot.vertexBuffer.IsValid()) +
                           static_cast<uint32_t>(slot.indexBuffer.IsValid());
    if (!slot.drawnInCurrentFrame) {
        RetireGeometry(slot);
    }
    slot.needsGpuRebuild = false;
    if (m_stats.activeGeometries > 0u) {
        --m_stats.activeGeometries;
    }
    ++m_stats.releasedGeometries;
}

Rml::TextureHandle NovaRmlRenderInterface::BindExternalTexture(uint32_t width, uint32_t height,
                                                               rhi::TextureHandle externalTex) noexcept {
    if (width == 0u || height == 0u || width > INT32_MAX || height > INT32_MAX || !externalTex.IsValid()) {
        return 0u;
    }
    if (m_device != nullptr && (m_device->IsLost() || m_device->GetEpoch() != m_deviceEpoch ||
                                externalTex.DeviceEpoch() != m_deviceEpoch ||
                                m_device->GetTextureDesc(externalTex).IsErr())) {
        return 0u;
    }
    uint32_t freeSlot = kMaxBridgeTextures;
    for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
        if (!m_textures[i].alive && !m_textures[i].drawnInCurrentFrame && !m_textures[i].rhiTexture.IsValid()) {
            freeSlot = i;
            break;
        }
    }
    if (freeSlot >= kMaxBridgeTextures) {
        return 0u;
    }
    TextureSlot& slot = m_textures[freeSlot];
    slot.alive = true;
    slot.externalOwned = true;
    slot.source = GlyphSource{};
    slot.width = static_cast<int32_t>(width);
    slot.height = static_cast<int32_t>(height);
    slot.drawHits = 0u;
    slot.rhiTexture = externalTex;
    slot.deviceEpoch = m_deviceEpoch;
    slot.lastUsedToken = rhi::SubmissionToken{};
    slot.drawnInCurrentFrame = false;
    slot.cpuRgba.Reset();
    ++m_stats.activeTextures;
    return static_cast<Rml::TextureHandle>(EncodeBridgeHandle(freeSlot, slot.generation));
}

Rml::TextureHandle NovaRmlRenderInterface::LoadTexture(Rml::Vector2i& textureDimensions, const Rml::String& source) {
    const StringView path(source.c_str(), source.size());
    for (size_t i = 0; i < m_textureAssets.Size(); ++i) {
        const RegisteredTextureAsset& asset = m_textureAssets.Data()[i];
        if (PathMatchesAsset(path, asset.path.View())) {
            textureDimensions = Rml::Vector2i(static_cast<int>(asset.width), static_cast<int>(asset.height));
            if (asset.externalOwned) {
                return BindExternalTexture(asset.width, asset.height, asset.externalTexture);
            }
            return GenerateTexture(Rml::Span<const Rml::byte>(asset.rgba.Data(), asset.rgba.Size()), textureDimensions);
        }
    }
    if (m_assetProviderFn != nullptr) {
        UiResolvedTextureAsset resolved{};
        if (m_assetProviderFn(m_assetProviderUserData, path, resolved) && resolved.width > 0u && resolved.height > 0u &&
            resolved.width <= INT32_MAX && resolved.height <= INT32_MAX) {
            textureDimensions = Rml::Vector2i(static_cast<int>(resolved.width), static_cast<int>(resolved.height));
            if (resolved.externalTexture.IsValid()) {
                return BindExternalTexture(resolved.width, resolved.height, resolved.externalTexture);
            }
            if (static_cast<size_t>(resolved.width) > SIZE_MAX / 4u / static_cast<size_t>(resolved.height)) {
                textureDimensions = Rml::Vector2i(0, 0);
                return 0;
            }
            const size_t expected = static_cast<size_t>(resolved.width) * static_cast<size_t>(resolved.height) * 4u;
            if (resolved.rgbaPixels.Size() >= expected) {
                if (resolved.isPremultiplied) {
                    return GenerateTexture(Rml::Span<const Rml::byte>(resolved.rgbaPixels.Data(), expected),
                                           textureDimensions);
                }
                // Convert straight-alpha PNG/RGBA8 to premultiplied RGBA8 before upload (docs/ui.md §2.1).
                Array<uint8_t> premul(m_allocator);
                if (ResizeBytes(premul, expected)) {
                    const uint8_t* src = resolved.rgbaPixels.Data();
                    uint8_t* dst = premul.Data();
                    for (size_t p = 0u; p < expected; p += 4u) {
                        const uint32_t a = src[p + 3u];
                        dst[p + 0u] = static_cast<uint8_t>((static_cast<uint32_t>(src[p + 0u]) * a + 127u) / 255u);
                        dst[p + 1u] = static_cast<uint8_t>((static_cast<uint32_t>(src[p + 1u]) * a + 127u) / 255u);
                        dst[p + 2u] = static_cast<uint8_t>((static_cast<uint32_t>(src[p + 2u]) * a + 127u) / 255u);
                        dst[p + 3u] = static_cast<uint8_t>(a);
                    }
                    return GenerateTexture(Rml::Span<const Rml::byte>(premul.Data(), premul.Size()), textureDimensions);
                }
            }
        }
    }
    textureDimensions = Rml::Vector2i(0, 0);
    return 0;
}

Rml::TextureHandle NovaRmlRenderInterface::GenerateTexture(Rml::Span<const Rml::byte> source,
                                                           Rml::Vector2i sourceDimensions) {
    if (sourceDimensions.x <= 0 || sourceDimensions.y <= 0 ||
        static_cast<size_t>(sourceDimensions.x) > SIZE_MAX / 4u / static_cast<size_t>(sourceDimensions.y) ||
        (m_device != nullptr && (m_device->IsLost() || m_device->GetEpoch() != m_deviceEpoch))) {
        RejectDraw();
        return 0;
    }
    const size_t expectedBytes =
        static_cast<size_t>(sourceDimensions.x) * static_cast<size_t>(sourceDimensions.y) * 4u;
    if (source.size() < expectedBytes) {
        RejectDraw();
        return 0;
    }
    uint32_t freeSlot = kMaxBridgeTextures;
    for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
        if (!m_textures[i].alive && !m_textures[i].drawnInCurrentFrame && !m_textures[i].rhiTexture.IsValid()) {
            freeSlot = i;
            break;
        }
    }
    if (freeSlot >= kMaxBridgeTextures) {
        RejectDraw();
        return 0;
    }
    TextureSlot& slot = m_textures[freeSlot];
    if (!ResizeBytes(slot.cpuRgba, expectedBytes)) {
        RejectDraw();
        return 0;
    }
    memcpy(slot.cpuRgba.Data(), source.data(), expectedBytes);

    rhi::TextureHandle rhiTex{};
    rhi::SubmissionToken uploadToken{};
    uint32_t texEpoch = 0u;

    if (m_device != nullptr && !m_device->IsLost()) {
        rhi::TextureDesc desc;
        desc.label = m_glyphSource.atlas != nullptr ? NOVA_UI_LABEL("UI.GlyphPageRGBA8")
                                                    : NOVA_UI_LABEL("UI.GeneratedTexture");
        desc.dimension = rhi::TextureDimension::Dim2D;
        desc.format = rhi::Format::RGBA8Unorm;
        desc.extent =
            rhi::Extent3D{static_cast<uint32_t>(sourceDimensions.x), static_cast<uint32_t>(sourceDimensions.y), 1u};
        desc.mipLevels = 1u;
        desc.arrayLayers = 1u;
        desc.sampleCount = 1u;
        desc.usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst;
        const Result<rhi::TextureHandle> created = m_device->CreateTexture(desc);
        if (created.IsErr()) {
            slot.cpuRgba.Reset();
            RejectDraw();
            return 0;
        }
        if (!UploadTexturePixels(created.Value(), static_cast<uint32_t>(sourceDimensions.x),
                                 static_cast<uint32_t>(sourceDimensions.y),
                                 Span<const uint8_t>(slot.cpuRgba.Data(), expectedBytes), &uploadToken)) {
            slot.rhiTexture = created.Value();
            slot.lastUsedToken = uploadToken;
            ++m_unqueuedResources;
            RetireTexture(slot);
            slot.cpuRgba.Reset();
            RejectDraw();
            return 0;
        }
        rhiTex = created.Value();
        texEpoch = m_deviceEpoch;
    }

    slot.alive = true;
    slot.externalOwned = false;
    slot.source = m_glyphSource;
    slot.width = sourceDimensions.x;
    slot.height = sourceDimensions.y;
    slot.drawHits = 0u;
    slot.rhiTexture = rhiTex;
    slot.deviceEpoch = texEpoch;
    slot.lastUsedToken = uploadToken;
    slot.drawnInCurrentFrame = false;

    ++m_stats.texturesGenerated;
    ++m_stats.activeTextures;
    const Rml::TextureHandle handle = static_cast<Rml::TextureHandle>(EncodeBridgeHandle(freeSlot, slot.generation));
    if (m_glyphSource.atlas != nullptr) {
        m_lastGeneratedGlyphTexture = handle;
        ++m_stats.glyphPageFullRebuilds;
    }
    return handle;
}

void NovaRmlRenderInterface::ReleaseTexture(Rml::TextureHandle texture) {
    uint32_t texSlotIdx = 0u;
    uint32_t texGen = 0u;
    if (!DecodeBridgeHandle(texture, kMaxBridgeTextures, texSlotIdx, texGen)) {
        return;
    }
    TextureSlot& slot = m_textures[texSlotIdx];
    if (!slot.alive || slot.generation != texGen) {
        return;
    }
    if (slot.rhiTexture.IsValid()) {
        NotifyExternalInvalidation(slot.rhiTexture, UiBridgeTextureInvalidationReason::TextureReleased);
    }
    if (slot.externalOwned) {
        slot.rhiTexture = rhi::TextureHandle{};
        slot.externalOwned = false;
    } else {
        m_unqueuedResources += static_cast<uint32_t>(slot.rhiTexture.IsValid());
        if (!slot.drawnInCurrentFrame) {
            RetireTexture(slot);
        }
    }
    slot.cpuRgba.Reset();
    slot.alive = false;
    slot.generation = BumpGen20(slot.generation);
    if (m_stats.activeTextures > 0u) {
        --m_stats.activeTextures;
    }
    ++m_stats.texturesReleased;
}

void NovaRmlRenderInterface::EnableScissorRegion(bool enable) {
    m_scissorEnabled = enable;
    if (enable) {
        ++m_stats.scissorEnableCalls;
    } else {
        ++m_stats.scissorDisableCalls;
    }
}

void NovaRmlRenderInterface::SetScissorRegion(Rml::Rectanglei region) {
    m_scissorRect.x = region.Left();
    m_scissorRect.y = region.Top();
    m_scissorRect.width = region.Width() > 0 ? static_cast<uint32_t>(region.Width()) : 0u;
    m_scissorRect.height = region.Height() > 0 ? static_cast<uint32_t>(region.Height()) : 0u;
    m_stats.lastScissorRect = m_scissorRect;
    ++m_stats.scissorSetCalls;
}

void NovaRmlRenderInterface::SetTransform(const Rml::Matrix4f* transform) {
    if (transform == nullptr) {
        m_hasCustomTransform = false;
        m_currentTransform = Mat3::Identity();
        ++m_stats.transformResetCalls;
        return;
    }
    m_hasCustomTransform = true;
    Mat3 m = Mat3::Identity();
    m.m[0][0] = (*transform)[0][0];
    m.m[0][1] = (*transform)[1][0];
    m.m[0][2] = (*transform)[3][0];
    m.m[1][0] = (*transform)[0][1];
    m.m[1][1] = (*transform)[1][1];
    m.m[1][2] = (*transform)[3][1];
    m_currentTransform = m;
    ++m_stats.transformSetCalls;
}

UiRenderStats NovaRmlRenderInterface::GetStats() const noexcept {
    UiRenderStats out = m_stats;
    out.deferredPendingGeometries = PendingDeferredCount();
    out.deferredDestroyedGeometries = static_cast<uint32_t>(m_deferredQueue.DestroyedCount());
    return out;
}

#if !defined(NOVA_SHIPPING) || (NOVA_SHIPPING == 0)
bool NovaRmlRenderInterface::RunInvalidIndexSelfTest() noexcept {
    const Rml::Vertex quad[3] = {
        {Rml::Vector2f(0.0f, 0.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(0.0f, 0.0f)},
        {Rml::Vector2f(10.0f, 0.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(1.0f, 0.0f)},
        {Rml::Vector2f(10.0f, 10.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(1.0f, 1.0f)},
    };
    const int badIndicesOob[3] = {0, 1, 5};
    const int badIndicesNeg[3] = {0, -1, 2};
    const uint32_t before = m_stats.invalidIndexRejections;
    const Rml::CompiledGeometryHandle g1 =
        CompileGeometry(Rml::Span<const Rml::Vertex>(quad, 3), Rml::Span<const int>(badIndicesOob, 3));
    const Rml::CompiledGeometryHandle g2 =
        CompileGeometry(Rml::Span<const Rml::Vertex>(quad, 3), Rml::Span<const int>(badIndicesNeg, 3));
    return g1 == 0 && g2 == 0 && m_stats.invalidIndexRejections == before + 2u;
}

UiStaleTextureTestResult NovaRmlRenderInterface::RunStaleTextureSelfTest() noexcept {
    UiStaleTextureTestResult out{};
    const Rml::byte pixelA[4] = {255u, 0u, 0u, 255u};
    const Rml::byte pixelB[4] = {0u, 255u, 0u, 255u};
    const Rml::Vertex quad[4] = {
        {Rml::Vector2f(0.0f, 0.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(0.0f, 0.0f)},
        {Rml::Vector2f(16.0f, 0.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(1.0f, 0.0f)},
        {Rml::Vector2f(16.0f, 16.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(1.0f, 1.0f)},
        {Rml::Vector2f(0.0f, 16.0f), Rml::ColourbPremultiplied(255, 255, 255, 255), Rml::Vector2f(0.0f, 1.0f)},
    };
    const int indices[6] = {0, 1, 2, 0, 2, 3};

    const Rml::CompiledGeometryHandle geo =
        CompileGeometry(Rml::Span<const Rml::Vertex>(quad, 4), Rml::Span<const int>(indices, 6));
    if (geo == 0) {
        return out;
    }

    const Rml::TextureHandle texA = GenerateTexture(Rml::Span<const Rml::byte>(pixelA, 4), Rml::Vector2i(1, 1));
    ReleaseTexture(texA);
    const Rml::TextureHandle texB = GenerateTexture(Rml::Span<const Rml::byte>(pixelB, 4), Rml::Vector2i(1, 1));

    uint32_t slotA = 0u, genA = 0u, slotB = 0u, genB = 0u;
    const bool decA = DecodeBridgeHandle(texA, kMaxBridgeTextures, slotA, genA);
    const bool decB = DecodeBridgeHandle(texB, kMaxBridgeTextures, slotB, genB);

    const uint32_t rejBefore = m_stats.staleTextureRejections;
    const uint32_t drawsBefore = m_stats.drawCommandsLastFrame;

    RenderGeometry(geo, Rml::Vector2f(0.0f, 0.0f), texA);
    const bool staleRejected = (m_stats.staleTextureRejections == rejBefore + 1u) &&
                               (m_stats.drawCommandsLastFrame == drawsBefore) && decB &&
                               (m_textures[slotB].drawHits == 0u);

    const uint32_t drawsBeforeB = m_stats.drawCommandsLastFrame;
    RenderGeometry(geo, Rml::Vector2f(0.0f, 0.0f), texB);
    const bool newAccepted =
        (m_stats.drawCommandsLastFrame == drawsBeforeB + 1u) && decB && (m_textures[slotB].drawHits == 1u);

    out.oldHandle = static_cast<uint64_t>(texA);
    out.newHandle = static_cast<uint64_t>(texB);
    out.reusedSameSlot = decA && decB && slotA == slotB && genB == BumpGen20(genA);
    out.staleRejected = staleRejected;
    out.newAccepted = newAccepted;
    out.newTextureDrawHits = decB ? m_textures[slotB].drawHits : 0u;
    out.staleRejectionCountAfter = m_stats.staleTextureRejections;

    ReleaseTexture(texB);
    ReleaseGeometry(geo);
    return out;
}
#endif

void NovaRmlRenderInterface::RemoveCached(GeometrySlot& slot) noexcept {
    if (!slot.cached) {
        return;
    }
    if (slot.prev < kMaxCompiledGeometries) {
        m_geometries[slot.prev].next = slot.next;
    } else {
        m_cacheHeads[slot.key % kMaxCompiledGeometries] = slot.next;
    }
    if (slot.next < kMaxCompiledGeometries) {
        m_geometries[slot.next].prev = slot.prev;
    }
    slot.prev = slot.next = kMaxCompiledGeometries;
    slot.cached = false;
}

bool NovaRmlRenderInterface::Matches(const GeometrySlot& slot, Rml::Span<const Rml::Vertex> vertices,
                                     Rml::Span<const int> indices) noexcept {
    const GlyphSource& uvs = slot.glyphUvs;
    if (slot.cpuVertices.Size() != vertices.size() || slot.cpuIndices.Size() != indices.size() ||
        (uvs.atlas != nullptr && uvs.atlas->PageGeneration(uvs.pageIndex) != uvs.pageGeneration)) {
        return false;
    }
    for (size_t i = 0; i < vertices.size(); ++i) {
        const Rml::Vertex& src = vertices[i];
        const render::Vertex2D& dst = slot.cpuVertices.Data()[i];
        if (dst.x != src.position.x || dst.y != src.position.y || dst.u != src.tex_coord.x ||
            dst.v != src.tex_coord.y ||
            dst.colorRGBA != render::PackRGBA8(src.colour.red, src.colour.green, src.colour.blue, src.colour.alpha)) {
            return false;
        }
    }
    for (size_t i = 0; i < indices.size(); ++i) {
        if (slot.cpuIndices.Data()[i] != static_cast<uint32_t>(indices[i])) {
            return false;
        }
    }
    return true;
}

uint32_t NovaRmlRenderInterface::PendingDeferredCount() const noexcept {
    return static_cast<uint32_t>(m_deferredQueue.PendingCount()) + m_unqueuedResources;
}

void NovaRmlRenderInterface::Retire(rhi::ResourceKind kind, uint64_t& raw, rhi::SubmissionToken lastUse) noexcept {
    if (raw == 0u) {
        return;
    }
    if (m_device != nullptr && !m_device->IsLost() && m_device->GetEpoch() == m_deviceEpoch) {
        if (!lastUse.IsValid() || m_device->IsComplete(lastUse)) {
            if (kind == rhi::ResourceKind::Texture) {
                if (!m_device->RetireTexture(rhi::TextureHandle(raw))) {
                    return;
                }
            } else {
                (void)m_device->DestroyResource(kind, raw);
            }
        } else if (m_deferredQueue.Enqueue(++m_nextDeferredId, kind, raw, raw, lastUse).IsErr()) {
            return;
        }
    }
    raw = 0u;
    if (m_unqueuedResources > 0u) {
        --m_unqueuedResources;
    }
}

void NovaRmlRenderInterface::RetireGeometry(GeometrySlot& slot) noexcept {
    Retire(rhi::ResourceKind::Buffer, slot.vertexBuffer.value, slot.lastUsedToken);
    Retire(rhi::ResourceKind::Buffer, slot.indexBuffer.value, slot.lastUsedToken);
}

void NovaRmlRenderInterface::RetireTexture(TextureSlot& slot) noexcept {
    if (slot.externalOwned) {
        slot.rhiTexture = rhi::TextureHandle{};
        return;
    }
    Retire(rhi::ResourceKind::Texture, slot.rhiTexture.value, slot.lastUsedToken);
}

bool NovaRmlRenderInterface::ShouldSubmitCpuMesh() const noexcept {
    return m_device == nullptr || m_meshSubmitMode == UiMeshSubmitMode::CpuTransformed ||
           (m_meshSubmitMode == UiMeshSubmitMode::Auto && m_device->GetBackendType() != rhi::BackendType::Null);
}

void NovaRmlRenderInterface::DeferredDestroyCallback(void* ctx, const rhi::DeletionRecord& record) noexcept {
    auto* self = static_cast<NovaRmlRenderInterface*>(ctx);
    if (self == nullptr || self->m_device == nullptr || self->m_device->IsLost()) {
        return;
    }
    if (record.kind == rhi::ResourceKind::Buffer) {
        (void)self->m_device->DestroyBuffer(rhi::BufferHandle(record.handleRaw));
    } else if (record.kind == rhi::ResourceKind::Texture) {
        (void)self->m_device->RetireTexture(rhi::TextureHandle(record.handleRaw));
    }
}

bool NovaRmlRenderInterface::UploadGeometryGpuBuffers(GeometrySlot& slot) noexcept {
    if (m_device == nullptr || m_device->IsLost()) {
        return false;
    }
    const uint64_t vbBytes = static_cast<uint64_t>(slot.cpuVertices.Size()) * sizeof(render::Vertex2D);
    const uint64_t ibBytes = static_cast<uint64_t>(slot.cpuIndices.Size()) * sizeof(uint32_t);

    rhi::BufferDesc vbDesc;
    vbDesc.label = NOVA_UI_LABEL("UI.CompiledVB");
    vbDesc.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
    vbDesc.memory = rhi::MemoryType::CPUToGPU;
    vbDesc.size = AlignUpU64(vbBytes, 4u);

    const Result<rhi::BufferHandle> vbRes = m_device->CreateBuffer(vbDesc);
    if (vbRes.IsErr()) {
        return false;
    }
    const Span<const uint8_t> vbData(reinterpret_cast<const uint8_t*>(slot.cpuVertices.Data()),
                                     static_cast<size_t>(vbBytes));
    if (WriteBufferWithPoll(*m_device, vbRes.Value(), 0u, vbData) != ErrorCode::Ok) {
        (void)m_device->DestroyBuffer(vbRes.Value());
        return false;
    }

    m_stats.geometryUploadBytes += vbBytes;
    rhi::BufferDesc ibDesc;
    ibDesc.label = NOVA_UI_LABEL("UI.CompiledIB");
    ibDesc.usage = rhi::BufferUsage::Index | rhi::BufferUsage::CopyDst;
    ibDesc.memory = rhi::MemoryType::CPUToGPU;
    ibDesc.size = AlignUpU64(ibBytes, 4u);

    const Result<rhi::BufferHandle> ibRes = m_device->CreateBuffer(ibDesc);
    if (ibRes.IsErr()) {
        (void)m_device->DestroyBuffer(vbRes.Value());
        return false;
    }
    const Span<const uint8_t> ibData(reinterpret_cast<const uint8_t*>(slot.cpuIndices.Data()),
                                     static_cast<size_t>(ibBytes));
    if (WriteBufferWithPoll(*m_device, ibRes.Value(), 0u, ibData) != ErrorCode::Ok) {
        (void)m_device->DestroyBuffer(vbRes.Value());
        (void)m_device->DestroyBuffer(ibRes.Value());
        return false;
    }

    m_stats.geometryUploadBytes += ibBytes;
    slot.vertexBuffer = vbRes.Value();
    slot.indexBuffer = ibRes.Value();
    slot.deviceEpoch = m_deviceEpoch;
    return true;
}

void NovaRmlRenderInterface::ReclaimCompletedStagingSpans() noexcept {
    if (m_device == nullptr || m_stagingSpanCount == 0u) {
        return;
    }
    while (m_stagingSpanCount > 0u) {
        const StagingSpan& span = m_stagingSpans[m_stagingSpanHead];
        if (span.token.IsValid() && span.token.epoch == m_deviceEpoch && !m_device->IsComplete(span.token)) {
            break;
        }
        m_stagingSpanHead = (m_stagingSpanHead + 1u) % kMaxStagingSpans;
        --m_stagingSpanCount;
        if (m_stagingSpanCount == 0u) {
            m_stagingReadPos = 0u;
            m_stagingWritePos = 0u;
        } else {
            m_stagingReadPos = m_stagingSpans[m_stagingSpanHead].offset;
        }
    }
}

bool NovaRmlRenderInterface::AllocateStagingRegion(uint64_t alignedBytes, uint64_t& outOffset) noexcept {
    outOffset = 0u;
    if (m_device == nullptr || m_device->IsLost() || alignedBytes == 0u) {
        return false;
    }
    const uint64_t need = AlignUpU64(alignedBytes, 4u);
    ReclaimCompletedStagingSpans();
    if (m_stagingSpanCount > 0u) {
        m_device->Poll();
        ReclaimCompletedStagingSpans();
    }

    // Try allocating from the current staging ring without stalling GPU or calling WaitIdle().
    if (m_textureStagingBuffer.IsValid() && m_textureStagingCapacity >= need && m_stagingSpanCount < kMaxStagingSpans) {
        if (m_stagingSpanCount == 0u) {
            outOffset = 0u;
            m_stagingWritePos = need;
            m_stagingReadPos = 0u;
            return true;
        }
        if (m_stagingWritePos > m_stagingReadPos) {
            if (m_textureStagingCapacity - m_stagingWritePos >= need) {
                outOffset = m_stagingWritePos;
                m_stagingWritePos += need;
                return true;
            }
            if (m_stagingReadPos >= need) {
                outOffset = 0u;
                m_stagingWritePos = need;
                return true;
            }
        } else if (m_stagingWritePos < m_stagingReadPos) {
            if (m_stagingReadPos - m_stagingWritePos >= need) {
                outOffset = m_stagingWritePos;
                m_stagingWritePos += need;
                return true;
            }
        }
        // When m_stagingWritePos == m_stagingReadPos with m_stagingSpanCount > 0, ring is 100% full -> retire & grow.
    }

    // Ring full or too small: retire old staging buffer via DeferredDeletionQueue (ZERO WaitIdle()!)
    // and allocate a fresh staging buffer large enough for both current and future dirty-rect uploads.
    if (m_textureStagingBuffer.IsValid()) {
        const rhi::BufferHandle oldBuf = m_textureStagingBuffer;
        const rhi::SubmissionToken retireTok = m_stagingToken;
        if (!retireTok.IsValid() || retireTok.epoch != m_deviceEpoch || m_device->IsComplete(retireTok)) {
            (void)m_device->DestroyBuffer(oldBuf);
        } else {
            const Result<void> enq = m_deferredQueue.Enqueue(++m_nextDeferredId, rhi::ResourceKind::Buffer,
                                                             oldBuf.value, oldBuf.value, retireTok);
            if (enq.IsErr()) {
                return false;
            }
        }
        m_textureStagingBuffer = rhi::BufferHandle{};
        m_textureStagingCapacity = 0u;
        m_stagingWritePos = 0u;
        m_stagingReadPos = 0u;
        m_stagingSpanHead = 0u;
        m_stagingSpanCount = 0u;
    }

    uint64_t newCap = need > kDefaultStagingRingBytes ? need : kDefaultStagingRingBytes;
    const size_t ringCap = m_device->GetUploadRing().CapacityBytes();
    if (ringCap > 0u && newCap > static_cast<uint64_t>(ringCap) && need <= static_cast<uint64_t>(ringCap)) {
        newCap = static_cast<uint64_t>(ringCap);
    }
    newCap = AlignUpU64(newCap, 4u);

    rhi::BufferDesc bdesc;
    bdesc.label = NOVA_UI_LABEL("UI.TextureStagingRing");
    bdesc.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
    bdesc.memory = rhi::MemoryType::CPUToGPU;
    bdesc.size = newCap;
    const Result<rhi::BufferHandle> created = m_device->CreateBuffer(bdesc);
    if (created.IsErr()) {
        return false;
    }
    m_textureStagingBuffer = created.Value();
    m_textureStagingCapacity = newCap;
    m_stagingReadPos = 0u;
    m_stagingWritePos = need;
    m_stagingSpanHead = 0u;
    m_stagingSpanCount = 0u;
    outOffset = 0u;
    return true;
}

void NovaRmlRenderInterface::RecordStagingSpanToken(uint64_t offset, uint64_t alignedBytes,
                                                    rhi::SubmissionToken token) noexcept {
    if (token.IsValid()) {
        m_stagingToken = token;
    }
    if (m_stagingSpanCount < kMaxStagingSpans) {
        const uint32_t tail = (m_stagingSpanHead + m_stagingSpanCount) % kMaxStagingSpans;
        m_stagingSpans[tail] = StagingSpan{offset, alignedBytes, token};
        ++m_stagingSpanCount;
    }
}

bool NovaRmlRenderInterface::UploadTexturePixels(rhi::TextureHandle texture, uint32_t width, uint32_t height,
                                                 Span<const uint8_t> rgbaPixels,
                                                 rhi::SubmissionToken* outToken) noexcept {
    if (m_device == nullptr || m_device->IsLost() || !texture.IsValid() || width == 0u || height == 0u) {
        return false;
    }
    const uint64_t bytesPerRow64 = static_cast<uint64_t>(width) * 4u;
    if (bytesPerRow64 == 0u || bytesPerRow64 > UINT32_MAX) {
        return false;
    }
    const uint32_t bytesPerRow = static_cast<uint32_t>(bytesPerRow64);
    const uint64_t totalBytes = bytesPerRow64 * static_cast<uint64_t>(height);
    if (rgbaPixels.Size() < totalBytes) {
        return false;
    }

    const size_t ringCapacity = m_device->GetUploadRing().CapacityBytes();
    const size_t ringFree = m_device->GetUploadRing().FreeBytes();
    uint32_t maxRowsPerChunk = height;
    if (ringCapacity > 0u) {
        const uint64_t halfRing = static_cast<uint64_t>(ringCapacity / 2u);
        if (totalBytes > ringFree || (halfRing >= bytesPerRow64 && totalBytes > halfRing)) {
            const uint64_t chunkBudget = halfRing >= bytesPerRow64 ? halfRing : static_cast<uint64_t>(ringCapacity);
            const uint64_t rows = chunkBudget / bytesPerRow64;
            maxRowsPerChunk = rows > 0u ? static_cast<uint32_t>(rows < height ? rows : height) : 1u;
        }
    }

    rhi::SubmissionToken lastToken{};
    uint32_t rowOffset = 0u;
    while (rowOffset < height) {
        const uint32_t remaining = height - rowOffset;
        const uint32_t chunkRows = remaining < maxRowsPerChunk ? remaining : maxRowsPerChunk;
        const size_t chunkBytes = static_cast<size_t>(chunkRows) * static_cast<size_t>(bytesPerRow);
        const size_t srcByteOffset = static_cast<size_t>(rowOffset) * static_cast<size_t>(bytesPerRow);
        const Span<const uint8_t> chunkSpan(rgbaPixels.Data() + srcByteOffset, chunkBytes);
        const uint64_t alignedChunk = AlignUpU64(static_cast<uint64_t>(chunkBytes), 4u);

        uint64_t stagingOffset = 0u;
        if (!AllocateStagingRegion(alignedChunk, stagingOffset)) {
            return false;
        }

        ErrorCode writeCode = WriteBufferWithPoll(*m_device, m_textureStagingBuffer, stagingOffset, chunkSpan);
        if (writeCode == ErrorCode::OutOfCapacity) {
            ++m_stats.regularWaitIdleCount;
            if (m_device->WaitIdle().IsOk()) {
                writeCode = m_device->WriteBuffer(m_textureStagingBuffer, stagingOffset, chunkSpan).Code();
            }
        }
        if (writeCode != ErrorCode::Ok) {
            return false;
        }

        rhi::CommandEncoder encoder;
        rhi::CommandEncoderDescriptor encDesc;
        encDesc.label = NOVA_UI_LABEL("UI.GenerateTextureUpload");
        if (encoder.Initialize(*m_device, m_allocator, encDesc).IsErr()) {
            return false;
        }

        rhi::BufferTextureCopy copy;
        copy.buffer = m_textureStagingBuffer;
        copy.bufferOffset = stagingOffset;
        copy.bytesPerRow = bytesPerRow;
        copy.rowsPerImage = chunkRows;
        copy.texture = texture;
        copy.mipLevel = 0u;
        copy.arrayLayer = 0u;
        copy.origin = rhi::Origin3D{0u, rowOffset, 0u};
        copy.extent = rhi::Extent3D{width, chunkRows, 1u};
        if (encoder.CopyBufferToTexture(copy).IsErr()) {
            return false;
        }

        const Result<rhi::CommandBuffer> cmdBuf = encoder.Finish();
        if (cmdBuf.IsErr()) {
            return false;
        }
        const Result<rhi::SubmissionToken> submitRes = m_device->Submit(cmdBuf.Value());
        if (submitRes.IsErr()) {
            return false;
        }
        lastToken = submitRes.Value();
        RecordStagingSpanToken(stagingOffset, alignedChunk, lastToken);
        m_stats.textureUploadBytes += chunkBytes;
        if (outToken != nullptr) {
            *outToken = lastToken;
        }
        rowOffset += chunkRows;
    }

    if (outToken != nullptr) {
        *outToken = lastToken;
    }
    return true;
}

void NovaRmlRenderInterface::ReleaseDeviceResources(bool releaseOld) noexcept {
    if (releaseOld) {
        if (m_textureStagingBuffer.IsValid()) {
            (void)m_device->DestroyBuffer(m_textureStagingBuffer);
        }
        for (uint32_t i = 0; i < kMaxCompiledGeometries; ++i) {
            GeometrySlot& slot = m_geometries[i];
            if (m_device != nullptr && !m_device->IsLost() && slot.deviceEpoch == m_deviceEpoch) {
                if (slot.vertexBuffer.IsValid()) {
                    (void)m_device->DestroyBuffer(slot.vertexBuffer);
                }
                if (slot.indexBuffer.IsValid()) {
                    (void)m_device->DestroyBuffer(slot.indexBuffer);
                }
            }
            slot.vertexBuffer = rhi::BufferHandle{};
            slot.indexBuffer = rhi::BufferHandle{};
            slot.deviceEpoch = 0u;
        }
        for (uint32_t i = 0; i < kMaxBridgeTextures; ++i) {
            if (!m_textures[i].externalOwned && m_textures[i].rhiTexture.IsValid()) {
                (void)m_device->RetireTexture(m_textures[i].rhiTexture);
            }
            m_textures[i].rhiTexture = rhi::TextureHandle{};
        }
    }
    m_textureStagingBuffer = rhi::BufferHandle{};
    m_textureStagingCapacity = 0u;
    m_stagingWritePos = 0u;
    m_stagingReadPos = 0u;
    m_stagingSpanHead = 0u;
    m_stagingSpanCount = 0u;
}

} // namespace nova::ui::detail
