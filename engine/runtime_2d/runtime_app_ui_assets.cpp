#include "runtime_app_internal.hpp"

namespace nova::runtime2d {

using namespace internal;

Result<void> Runtime2DAppImpl::TextOnlyLocaleConsumer::PrepareLocale(const i18n::LocaleSnapshot&,
                                                                     const i18n::LocaleSnapshot&) noexcept {
    return Result<void>::Success();
}

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
void Runtime2DAppImpl::OnWindowStackExternalTextureInvalidated(void* userData,
                                                               const ui::UiTextureInvalidationEvent&) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self != nullptr && self->renderer.IsInitialized()) {
        self->renderer.InvalidateAllExternalTextureViews();
    }
}

bool Runtime2DAppImpl::ResolveLocaleTextCallback(void* userData, StringView /*localeTag*/, StringView key,
                                                 StringView& outText) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self == nullptr || !self->loc || key.IsEmpty()) {
        return false;
    }
    const StringView resolved = self->loc->Get(i18n::LocKey{key});
    if (resolved.IsEmpty()) {
        return false;
    }
    outText = resolved;
    return true;
}

Result<ui::UiWindowPrepareTicket> Runtime2DAppImpl::BeginWorldWindow(const ui::UiWindowDesc& desc,
                                                                     bool preload) noexcept {
    // A close can invalidate a pending request before its external completion arrives.
    // Keep only live tickets so canceled requests cannot grow the queue across retries.
    for (size_t i = preparingWindows.Size(); i != 0u; --i) {
        if (uiWindowStack.GetWindowState(preparingWindows.Data()[i - 1u].handle) != ui::UiWindowState::Preparing) {
            SwapRemoveResult removed{};
            (void)preparingWindows.TrySwapRemove(i - 1u, removed);
        }
    }
    auto ticket = uiWindowStack.BeginPushWindow(desc, preload);
    if (ticket.IsErr()) {
        return ticket;
    }
    if (!preparingWindows.TryPushBack(ticket.Value())) {
        (void)uiWindowStack.CancelPreparingWindow(ticket.Value());
        return MakeRuntimeError(ErrorCode::OutOfMemory, "preparing window tracking failed");
    }
    return ticket;
}

void Runtime2DAppImpl::OnWindowWorldChanged() noexcept {
    if (livePresentation.bundle) {
        auto& b = *livePresentation.bundle;
        for (size_t i = 0u; i < b.uiMountedDocActive.Size(); ++i) {
            if (b.uiMountedDocActive[i]) {
                (void)b.uiBridge.CloseDocument(b.uiMountedDocs[i], 0u);
                b.uiMountedDocActive[i] = false;
                b.uiMountedDocs[i] = ui_presentation::DocumentTableIdentity{};
                b.uiMountedDocWindowIds[i].Clear();
            }
        }
    }
    if (!uiWindowStack.IsInitialized()) {
        return;
    }
    // The stack owns all pending documents, including deferred synchronous reopens.
    preparingWindows.Clear();
    uiWindowStack.OnWorldChanged(activeWorldKey);
}

Result<void> Runtime2DAppImpl::RuntimeWindowStackLocaleConsumer::BuildRefreshRequest(
    const i18n::LocaleSnapshot& candidate, const i18n::LocaleSnapshot&,
    ui::UiLocaleRefreshRequest& outRequest) noexcept {
    m_stagedWorldKey = m_app.activeWorldKey;
    m_overrideCount = 0u;
    m_app.lastLocalePrepareBoundWrites = 0u;
    if (m_app.prepareHudLocale != nullptr) {
        const StringView overrideRml(m_app.hudCandidateRmlOverride.Data(), m_app.hudCandidateRmlOverride.Size());
        auto prepared = m_app.prepareHudLocale(m_app.hudUserData, m_app.uiSystem, *m_app.loc, candidate, overrideRml,
                                               m_app.hudLastFieldFaultForTest, m_app.lastLocalePrepareBoundWrites);
        if (prepared.IsErr()) {
            return prepared;
        }
    }
    const Span<const UiWindowLocaleReloadItem> items = m_app.pendingWindowLocaleOverrides;
    if (items.Size() > m_overrideSpecs.Size()) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "too many window locale overrides", 99u);
    }
    for (size_t i = 0u; i < items.Size(); ++i) {
        ui::UiWindowReloadSpec& spec = m_overrideSpecs[m_overrideCount++];
        spec = ui::UiWindowReloadSpec{};
        spec.windowId = items[i].windowId;
        spec.rmlContent = items[i].rmlContent;
        spec.isInlineRml = !items[i].rmlContent.IsEmpty();
        spec.reloadDocument = items[i].reloadDocument;
        spec.stylePathOrContent = items[i].styleContent;
        spec.applyStyle = items[i].applyStyle && !items[i].styleContent.IsEmpty();
        spec.isInlineStyle = spec.applyStyle;
        spec.requiredHitElementIds = items[i].requiredHitElementIds;
    }
    outRequest = ui::UiLocaleRefreshRequest{};
    outRequest.localeTag = candidate.uiLocale.Tag();
    outRequest.localeGeneration = candidate.generation;
    outRequest.overrides = Span<const ui::UiWindowReloadSpec>(m_overrideSpecs.Data(), m_overrideCount);
    outRequest.verifyCriticalHitTargets = true;
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::RuntimeWindowStackLocaleConsumer::ValidateOwner(
    const i18n::LocaleSnapshot&) noexcept {
    if (m_app.activeWorldKey != m_stagedWorldKey) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::StaleLease, "window stack locale world key drifted", 99u));
    }
    return Result<void>::Success();
}
#endif

Result<void> Runtime2DAppImpl::RegisterLocaleCsvInternal(StringView localeTag, StringView csvUtf8) noexcept {
    if (!loc) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "LocalizationServer uninitialized", 32u));
    }
    if (localeTag.IsEmpty() || localeTag.Size() >= 32u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid localeTag", 32u));
    }
    size_t existingIdx = registeredLocales.Size();
    for (size_t i = 0u; i < registeredLocales.Size(); ++i) {
        if (StringView(registeredLocales.Data()[i].localeTag) == localeTag) {
            existingIdx = i;
            break;
        }
    }
    // Reserve all registry storage before publishing a table to the localization server.
    RegisteredLocaleTable rec(allocator);
    if (!csvUtf8.IsEmpty() && !rec.csvUtf8.TryAssign(csvUtf8)) {
        return MakeRuntimeError(ErrorCode::OutOfMemory, "locale CSV allocation failed", 32u);
    }
    if (existingIdx == registeredLocales.Size()) {
        if (!registeredLocales.Reserve(existingIdx + 1u)) {
            return MakeRuntimeError(ErrorCode::OutOfMemory, "locale registry reserve failed", 32u);
        }
        CopyUtf8(rec.localeTag, sizeof(rec.localeTag), localeTag);
        Result<void> addNode = loc->AddLocaleNode(localeTag);
        if (addNode.IsErr() && addNode.Code() != ErrorCode::AlreadyExists &&
            addNode.Code() != ErrorCode::DuplicateKey) {
            return addNode;
        }
        // Automatically attach fallback edge to the first registered locale (typically en-US) when distinct.
        if (!registeredLocales.IsEmpty()) {
            const StringView rootLoc(registeredLocales.Data()[0].localeTag);
            if (rootLoc != localeTag) {
                auto edge = loc->AddFallbackEdge(localeTag, rootLoc);
                if (edge.IsErr() && edge.Code() != ErrorCode::AlreadyExists && edge.Code() != ErrorCode::DuplicateKey) {
                    return edge;
                }
            }
        }
    }
    if (!csvUtf8.IsEmpty()) {
        Result<void> loaded = loc->LoadStringTable(localeTag, csvUtf8, i18n::StringTableFormat::Csv);
        if (loaded.IsErr()) {
            return loaded;
        }
    }
    if (existingIdx == registeredLocales.Size()) {
        if (!registeredLocales.TryPushBack(std::move(rec))) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "locale registry push OOM", 32u));
        }
    } else if (!csvUtf8.IsEmpty()) {
        registeredLocales.Data()[existingIdx].csvUtf8 = std::move(rec.csvUtf8);
    }
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::RefreshLocalizedHudStrings() noexcept {
    if (!loc) {
        return Result<void>::Success();
    }
    // Optional legacy HUD text mirror (only populated if project actually loaded those keys;
    // runtime core carries zero hardcoded HUD strings or required keys!).
    const StringView title = loc->Get(i18n::LocKey{"hud.title"});
    if (!title.IsEmpty()) {
        CopyUtf8(hudText.title, sizeof(hudText.title), title);
    }
    const bool hostBlocked = hostServices && hostServices->lifecycle.HostBlocked();
    const bool manualPaused = hostServices && hostServices->lifecycle.ManualPaused();
    const char* statusKey = hostBlocked ? "hud.status.focus_lost"
                                        : (manualPaused ? "hud.status.paused" : "hud.status.running");
    const StringView status = loc->Get(i18n::LocKey{statusKey});
    if (!status.IsEmpty() && status.Size() < sizeof(hudText.status)) {
        CopyUtf8(hudText.status, sizeof(hudText.status), status);
    }
    const i18n::LocArg lvlArg = i18n::LocArg::FromInt(StringView("level"), static_cast<int64_t>(meta.levelId));
    Result<String> lvlStr = loc->FormatRequired(i18n::LocKey{"hud.level"}, Span<const i18n::LocArg>(&lvlArg, 1u), nullptr);
    if (lvlStr.IsOk()) {
        CopyUtf8(hudText.level, sizeof(hudText.level), lvlStr.Value().View());
    }
    const i18n::LocArg scoreArg = i18n::LocArg::FromInt(StringView("score"), static_cast<int64_t>(meta.score));
    Result<String> scoreStr =
        loc->FormatRequired(i18n::LocKey{"hud.score"}, Span<const i18n::LocArg>(&scoreArg, 1u), nullptr);
    if (scoreStr.IsOk()) {
        CopyUtf8(hudText.score, sizeof(hudText.score), scoreStr.Value().View());
    }
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::SwitchLocaleTransactional(
    StringView nextLocale, Span<const UiWindowLocaleReloadItem> windowOverrides) noexcept {
    if (!loc) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "LocalizationServer uninitialized"));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    pendingWindowLocaleOverrides = windowOverrides;
#else
    (void)windowOverrides;
#endif
    Result<void> r = loc->SetActiveLocale(nextLocale);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    pendingWindowLocaleOverrides = {};
    hudCandidateRmlOverride.Clear();
#endif
    if (r.IsErr()) {
        return r;
    }
    // Explicit cross-frame external texture view invalidation on locale switch (RFC-0012 G13).
    if (renderer.IsInitialized()) {
        renderer.InvalidateAllExternalTextureViews();
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        (void)uiWindowStack.SetLocale(nextLocale, loc->Generation());
        (void)uiWindowStack.Update(0.0);
    }
#endif
    (void)RefreshLocalizedHudStrings();
    CancelHudPress();
    if (input.IsInitialized()) {
        (void)input.CancelAllCaptures(true);
    }
    return Result<void>::Success();
}

Result<void> Runtime2DApp::RegisterLocaleCsv(StringView localeTag, StringView csvUtf8) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 32u));
    }
    Result<void> r = m_impl->RegisterLocaleCsvInternal(localeTag, csvUtf8);
    if (r.IsOk() && StringView(m_impl->meta.activeLocale) == localeTag) {
        (void)m_impl->RefreshLocalizedHudStrings();
    }
    return r;
}

Result<void> Runtime2DApp::SetLocale(StringView localeTag) noexcept {
    return SetLocaleWithWindowOverrides(localeTag, {});
}

Result<void> Runtime2DApp::SetLocaleWithWindowOverrides(
    StringView localeTag, Span<const UiWindowLocaleReloadItem> windowOverrides) noexcept {
    if (!IsInitialized() || !m_impl->loc) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 32u));
    }
    Result<void> r = m_impl->SwitchLocaleTransactional(localeTag, windowOverrides);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.I18n"), StringView("rt.locale_switch_failed"),
                         r.GetError().message, r.GetError().code);
        return r;
    }
    CopyUtf8(m_impl->meta.activeLocale, sizeof(m_impl->meta.activeLocale), localeTag);
    (void)m_impl->RecomputeCanonicalHash();
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.I18n"), StringView("rt.locale_switch"), localeTag);
    return Result<void>::Success();
}

void Runtime2DApp::SetHudLocaleCandidateRmlOverride(StringView rmlUtf8) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl == nullptr) {
        return;
    }
    m_impl->hudCandidateRmlOverride.Clear();
    if (!rmlUtf8.IsEmpty() && m_impl->hudCandidateRmlOverride.Reserve(rmlUtf8.Size())) {
        for (size_t i = 0u; i < rmlUtf8.Size(); ++i) {
            (void)m_impl->hudCandidateRmlOverride.TryPushBack(rmlUtf8.Data()[i]);
        }
    }
#else
    (void)rmlUtf8;
#endif
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
void Runtime2DApp::SetHudLastFieldFaultForTest(bool enable) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr) {
        m_impl->hudLastFieldFaultForTest = enable;
    }
#else
    (void)enable;
#endif
}
#endif

uint32_t Runtime2DApp::LastLocalePrepareBoundWrites() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    return m_impl != nullptr ? m_impl->lastLocalePrepareBoundWrites : 0u;
#else
    return 0u;
#endif
}

uint64_t Runtime2DApp::LocaleGeneration() const noexcept {
    return (m_impl != nullptr && m_impl->loc) ? m_impl->loc->Generation() : 0u;
}

uint64_t Runtime2DApp::HudLocaleAppliedGeneration() const noexcept {
    if (m_impl == nullptr) {
        return 0u;
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl->windowStackLocaleConsumer) {
        return m_impl->windowStackLocaleConsumer->AppliedGeneration();
    }
#endif
    return m_impl->textOnlyLocaleConsumer.AppliedGeneration();
}

uint64_t Runtime2DApp::WindowStackLocaleAppliedGeneration() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr && m_impl->windowStackLocaleConsumer) {
        return m_impl->windowStackLocaleConsumer->AppliedGeneration();
    }
#endif
    return 0u;
}

StringView Runtime2DApp::GetLocalizedText(StringView locKey) const noexcept {
    if (m_impl == nullptr || !m_impl->loc) {
        return StringView();
    }
    return m_impl->loc->Get(i18n::LocKey{locKey});
}

Result<void> Runtime2DApp::LoadExternalSpriteTexture(const char* pngPath) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 37u));
    }
    Result<void> r = m_impl->renderer.LoadExternalSpriteTexture(pngPath);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Texture"), StringView("rt.tex_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshLoadedVfxOutputHandles();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Texture"), StringView("rt.tex_loaded"),
                         pngPath != nullptr ? StringView(pngPath) : StringView(""));
    }
    return r;
}

Result<void> Runtime2DApp::LoadExternalSpriteTextureFromPngBytes(Span<const uint8_t> pngBytes) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 38u));
    }
    Result<void> r = m_impl->renderer.LoadExternalSpriteTextureFromPngBytes(pngBytes);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Texture"), StringView("rt.tex_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshLoadedVfxOutputHandles();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Texture"), StringView("rt.tex_loaded"),
                         StringView("memory_png"));
    }
    return r;
}

Result<void> Runtime2DApp::LoadExternalSpriteTextureRGBA8(uint32_t width, uint32_t height,
                                                          Span<const uint8_t> rgbaPixels) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    Result<void> r = m_impl->renderer.LoadExternalSpriteTextureRGBA8(width, height, rgbaPixels);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Texture"), StringView("rt.tex_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshLoadedVfxOutputHandles();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Texture"), StringView("rt.tex_loaded"),
                         StringView("rgba8"));
    }
    return r;
}

Result<void> Runtime2DApp::RegisterProjectTextureRGBA8(uint64_t assetId, uint32_t width, uint32_t height,
                                                       Span<const uint8_t> rgbaPixels, bool premultiplied) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    Result<void> r = m_impl->renderer.RegisterProjectTextureRGBA8(assetId, width, height, rgbaPixels, premultiplied);
    if (r.IsOk() && m_impl->livePresentation.bundle) {
        const rhi::TextureHandle h = m_impl->renderer.ResolveProjectTexture(assetId);
        if (h.IsValid()) {
            nova::presentation::sprites::StandaloneTextureDesc desc{};
            desc.textureGuid = assetId;
            desc.variant = 0u;
            desc.width = width;
            desc.height = height;
            desc.texture = h;
            desc.contentVersion = 1u;
            desc.deviceEpoch = m_impl->livePresentation.bundle->spriteCache.CurrentDeviceEpoch();
            desc.premultiplied = premultiplied;
            (void)m_impl->livePresentation.bundle->spriteCache.RegisterStandaloneTexture(desc);
        }
    }
    return r;
}

Result<void> Runtime2DApp::UnregisterProjectTexture(uint64_t assetId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    if (m_impl->livePresentation.bundle) {
        (void)m_impl->livePresentation.bundle->spriteCache.UnregisterStandaloneTexture(assetId, 0u);
    }
    return m_impl->renderer.UnregisterProjectTexture(assetId);
}

void Runtime2DApp::InvalidateExternalTextureViews() noexcept {
    if (IsInitialized()) {
        m_impl->renderer.InvalidateAllExternalTextureViews();
    }
}

ExternalViewCacheStats Runtime2DApp::ExternalViewStats() const noexcept {
    return IsInitialized() ? m_impl->renderer.ExternalViewStats() : ExternalViewCacheStats{};
}

Result<void> Runtime2DApp::LoadCookedSpriteBundle(StringView manifestJson, uint64_t rootGuid,
                                                  Span<const CookedArtifactBlob> blobs) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    Result<void> r = m_impl->renderer.LoadCookedSpriteBundle(manifestJson, rootGuid, blobs);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Asset"), StringView("rt.cooked_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshLoadedVfxOutputHandles();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Asset"), StringView("rt.cooked_loaded"),
                         StringView("cooked_bundle"));
    }
    return r;
}

Result<StagedSpriteUploadTicket> Runtime2DApp::StageExternalSpriteUploadRGBA8(
    uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels) noexcept {
    if (!IsInitialized()) {
        return Result<StagedSpriteUploadTicket>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    return m_impl->renderer.StageExternalSpriteUploadRGBA8(width, height, rgbaPixels);
}

Result<void> Runtime2DApp::FinishStagedSpriteUpload(StagedSpriteUploadTicket ticket) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    Result<void> r = m_impl->renderer.FinishStagedSpriteUpload(ticket);
    if (r.IsOk()) {
        m_impl->RefreshLoadedVfxOutputHandles();
    }
    return r;
}

void Runtime2DApp::AcquireSpriteReaderLease() noexcept {
    if (IsInitialized()) {
        m_impl->renderer.AcquireSpriteReaderLease();
    }
}

void Runtime2DApp::ReleaseSpriteReaderLease() noexcept {
    if (IsInitialized()) {
        m_impl->renderer.ReleaseSpriteReaderLease();
    }
}

void Runtime2DApp::ReclaimRetiredTextures() noexcept {
    if (IsInitialized()) {
        m_impl->renderer.ReclaimRetiredTextures();
    }
}

AssetTextureStateInfo Runtime2DApp::AssetTextureState() const noexcept {
    return IsInitialized() ? m_impl->renderer.AssetTextureState() : AssetTextureStateInfo{};
}

Result<void> Runtime2DApp::LoadShaderWarmupManifest(StringView manifestJson, Span<const StringView> requiredVariantKeys,
                                                    Span<const uint8_t> projectBundleBytes,
                                                    bool rejectStaleDiskCache) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 40u));
    }
    Result<void> r = m_impl->renderer.LoadShaderWarmupManifest(manifestJson, requiredVariantKeys, projectBundleBytes,
                                                               rejectStaleDiskCache);
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Shader"), StringView("rt.warmup_rejected"),
                         r.GetError().message, r.GetError().code);
    } else {
        if (m_impl->livePresentation.bundle && m_impl->livePresentation.bundle->materialRegistry.IsInitialized()) {
            (void)presentation::BindAppMaterialRegistry(m_impl, &m_impl->livePresentation.bundle->materialRegistry);
            (void)presentation::BindAppMaterialRegistry(&m_impl->renderer,
                                                        &m_impl->livePresentation.bundle->materialRegistry);
        }
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Shader"), StringView("rt.warmup_loaded"),
                         StringView("warmup_manifest"));
    }
    return r;
}

ShaderWarmupStats Runtime2DApp::LastShaderWarmupStats() const noexcept {
    return IsInitialized() ? m_impl->renderer.LastShaderWarmupStats() : ShaderWarmupStats{};
}

Result<void> Runtime2DApp::LoadVfxEmitterJson(StringView emitterJsonUtf8) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 42u));
    }
    vfx::VfxLoadOptions opts{};
    opts.tier = vfx::VfxQualityTier::High;
    opts.resolver.userData = &m_impl->renderer;
    opts.resolver.resolveTexture = &ResolveRuntimeVfxTexture;
    opts.resolver.resolveSampler = &ResolveRuntimeVfxSampler;
    opts.resolver.resolvePipeline = &ResolveRuntimeVfxPipeline;

    Result<vfx::LoadedEmitterAsset> parsed = vfx::LoadEmitterFromJson(emitterJsonUtf8, opts);
    if (parsed.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_json_failed"),
                         parsed.GetError().message, parsed.GetError().code);
        return parsed.GetError();
    }
    if (m_impl->vfxHandle.IsValid() && m_impl->vfxSystem.IsAlive(m_impl->vfxHandle)) {
        Result<vfx::EffectInstanceHandle> rep =
            m_impl->vfxSystem.ReplaceEmitter(m_impl->vfxHandle, parsed.Value().compiled);
        if (rep.IsErr()) {
            m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_replace_failed"),
                             rep.GetError().message, rep.GetError().code);
            return rep.GetError();
        }
        m_impl->loadedVfxEmitter = parsed.Value();
        m_impl->hasLoadedVfxEmitter = true;
        m_impl->hasLoadedVfxEffect = false;
        m_impl->loadedVfxEffect = vfx::LoadedEffectAsset{};
        m_impl->vfxHandle = rep.Value();
        m_impl->vfxQuadOut.Reset();
        m_impl->vfxTrailOut.Reset();
        m_impl->meta.vfxStepCount = 0u;
        (void)m_impl->StageAndCommitVfxOutputSet(++m_impl->vfxOutputGeneration, false);
    } else {
        const Vec2 vfxAnchor = m_impl->ResolveVfxAnchorForMeta(m_impl->meta);
        vfx::EffectInstanceHandle candidateVfx{};
        Result<void> r = m_impl->SpawnCandidateVfx(m_impl->activeWorldKey, vfxAnchor.x, vfxAnchor.y, candidateVfx,
                                                   &parsed.Value().compiled);
        if (r.IsErr()) {
            return r;
        }
        m_impl->loadedVfxEmitter = parsed.Value();
        m_impl->hasLoadedVfxEmitter = true;
        m_impl->hasLoadedVfxEffect = false;
        m_impl->loadedVfxEffect = vfx::LoadedEffectAsset{};
        m_impl->CommitCandidateVfx(m_impl->activeWorldKey, candidateVfx, 0u);
    }
    (void)m_impl->RecomputeCanonicalHash();
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Vfx"), StringView("rt.vfx_json_loaded"),
                     m_impl->loadedVfxEmitter.name.View());
    return Result<void>::Success();
}

Result<void> Runtime2DApp::LoadVfxEffectJson(StringView effectJsonUtf8, uint32_t qualityTier) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 42u));
    }
    if (qualityTier >= static_cast<uint32_t>(vfx::VfxQualityTier::Count)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid VFX quality tier", 42u));
    }
    vfx::VfxLoadOptions opts{};
    opts.tier = static_cast<vfx::VfxQualityTier>(qualityTier);
    opts.resolver.userData = &m_impl->renderer;
    opts.resolver.resolveTexture = &ResolveRuntimeVfxTexture;
    opts.resolver.resolveSampler = &ResolveRuntimeVfxSampler;
    opts.resolver.resolvePipeline = &ResolveRuntimeVfxPipeline;

    Result<vfx::LoadedEffectAsset> parsed = vfx::LoadEffectFromJson(effectJsonUtf8, m_impl->allocator, opts);
    if (parsed.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_effect_json_failed"),
                         parsed.GetError().message, parsed.GetError().code);
        return parsed.GetError();
    }

    const Vec2 vfxAnchor = m_impl->ResolveVfxAnchorForMeta(m_impl->meta);
    const uint64_t worldKey = m_impl->activeWorldKey != 0u ? m_impl->activeWorldKey : 1u;
    Result<vfx::EffectInstanceHandle> spawned =
        m_impl->vfxSystem.SpawnEffect(parsed.Value().Compiled(), worldKey, vfx::Vec3(vfxAnchor.x, vfxAnchor.y, 0.0f));
    if (spawned.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_effect_spawn_failed"),
                         spawned.GetError().message, spawned.GetError().code);
        return spawned.GetError();
    }

    m_impl->loadedVfxEffect = std::move(parsed.Value());
    m_impl->hasLoadedVfxEffect = true;
    m_impl->hasLoadedVfxEmitter = false;
    m_impl->loadedVfxEmitter = vfx::LoadedEmitterAsset{};
    m_impl->CommitCandidateVfx(worldKey, spawned.Value(), 0u);
    (void)m_impl->RecomputeCanonicalHash();
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Vfx"), StringView("rt.vfx_effect_json_loaded"),
                     m_impl->loadedVfxEffect.Name());
    return Result<void>::Success();
}

uint64_t Runtime2DApp::ActiveVfxEmitterHash() const noexcept {
    if (m_impl == nullptr) {
        return 0u;
    }
    if (m_impl->hasLoadedVfxEffect && m_impl->loadedVfxEffect.IsValid()) {
        return m_impl->loadedVfxEffect.DataHash();
    }
    if (m_impl->hasLoadedVfxEmitter && m_impl->loadedVfxEmitter.IsValid()) {
        return m_impl->loadedVfxEmitter.dataHash;
    }
    return 0u;
}

StringView Runtime2DApp::ActiveVfxEmitterName() const noexcept {
    if (m_impl == nullptr) {
        return StringView();
    }
    if (m_impl->hasLoadedVfxEffect && m_impl->loadedVfxEffect.IsValid()) {
        return m_impl->loadedVfxEffect.Name();
    }
    if (m_impl->hasLoadedVfxEmitter && m_impl->loadedVfxEmitter.IsValid()) {
        return m_impl->loadedVfxEmitter.name.View();
    }
    return StringView();
}

VfxRenderStats Runtime2DApp::LastVfxRenderStats() const noexcept {
    if (m_impl == nullptr) {
        return VfxRenderStats{};
    }
    VfxRenderStats out = m_impl->lastVfxRenderStats;
    out.outputState = static_cast<VfxOutputState>(static_cast<uint8_t>(m_impl->vfxOutputSet.State()));
    out.activeDeviceGeneration = m_impl->vfxOutputSet.ActiveDeviceGeneration();
    out.bindingCount = static_cast<uint32_t>(m_impl->vfxOutputSet.ActiveBindings().Size());
    return out;
}

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
Result<void> Runtime2DApp::SetActiveVfxPositionForTest(float x, float y) noexcept {
    if (!IsInitialized() || !m_impl->vfxHandle.IsValid()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "no active VFX instance", 42u));
    }
    m_impl->vfxPositionOverrideActive = true;
    m_impl->vfxPositionOverride = Vec2(x, y);
    return m_impl->vfxSystem.SetEffectTransform(m_impl->vfxHandle, vfx::Vec3(x, y, 0.0f));
}
#endif

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1) && (!defined(NOVA_SHIPPING) || !NOVA_SHIPPING)
Result<uint64_t> BeginWindowForTest(Runtime2DApp& app, StringView id, StringView rml) noexcept {
    ui::UiWindowDesc desc{};
    desc.windowId = id;
    desc.rmlContent = rml;
    desc.isInlineRml = true;
    desc.mode = ui::UiWindowMode::Modal;
    auto result = app.m_impl->BeginWorldWindow(desc, true);
    if (result.IsErr()) {
        return result.GetError();
    }
    return Result<uint64_t>::Success(result.Value().requestSeq);
}

Result<void> CompleteWindowForTest(Runtime2DApp& app, uint64_t sequence) noexcept {
    auto& tickets = app.m_impl->preparingWindows;
    for (size_t i = 0u; i < tickets.Size(); ++i) {
        const ui::UiWindowPrepareTicket ticket = tickets.Data()[i];
        if (ticket.requestSeq == sequence) {
            SwapRemoveResult removed{};
            (void)tickets.TrySwapRemove(i, removed);
            auto result = app.m_impl->uiWindowStack.CompletePushWindow(ticket);
            if (result.IsErr()) {
                return result.GetError();
            }
            return Result<void>::Success();
        }
    }
    return MakeRuntimeError(ErrorCode::StaleLease, "window request superseded");
}

bool WindowPreparingForTest(Runtime2DApp& app, StringView id) noexcept {
    return app.m_impl->uiWindowStack.GetWindowState(id) == ui::UiWindowState::Preparing;
}
#elif !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
Result<uint64_t> BeginWindowForTest(Runtime2DApp&, StringView, StringView) noexcept {
    return MakeRuntimeError(ErrorCode::InvalidState, "UI disabled at build time");
}
Result<void> CompleteWindowForTest(Runtime2DApp&, uint64_t) noexcept {
    return MakeRuntimeError(ErrorCode::InvalidState, "UI disabled at build time");
}
bool WindowPreparingForTest(Runtime2DApp&, StringView) noexcept {
    return false;
}
#endif

Result<void> Runtime2DApp::PushUiWindow(const UiWindowRequest& request) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 43u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!m_impl->uiEnabled || !m_impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 44u));
    }
    ui::UiWindowDesc desc{};
    desc.windowId = request.windowId;
    desc.mode = static_cast<ui::UiWindowMode>(static_cast<uint8_t>(request.mode));
    desc.rmlContent = request.rmlContent;
    desc.isInlineRml = true;
    if (!request.styleContent.IsEmpty()) {
        desc.stylePathOrContent = request.styleContent;
        desc.applyInitialStyle = true;
        desc.isInlineStyle = true;
    }
    desc.defaultFocusElementId = request.defaultFocusElementId;
    desc.backdropElementId = request.backdropElementId;
    desc.handleBackAction = request.handleBackAction;
    desc.closeOnBackdropClick = request.closeOnBackdropClick;
    desc.requiredHitElementIds = request.requiredHitElementIds;

    // Synchronous pushes never span a world change. Only async work needs a tracked ticket.
    auto pushed = m_impl->uiWindowStack.PushWindow(desc);
    if (pushed.IsErr()) {
        return pushed.GetError();
    }
    m_impl->CancelHudPress();
    (void)m_impl->uiWindowStack.Update(0.0);
    return Result<void>::Success();
#else
    (void)request;
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 45u));
#endif
}

Result<void> Runtime2DApp::PushUiWindow(StringView windowId, StringView rmlContent, UiLayerMode mode,
                                        StringView styleContent) noexcept {
    UiWindowRequest req{};
    req.windowId = windowId;
    req.mode = mode;
    req.rmlContent = rmlContent;
    req.styleContent = styleContent;
    return PushUiWindow(req);
}

Result<void> Runtime2DApp::PopUiWindow() noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 46u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!m_impl->uiEnabled || !m_impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 47u));
    }
    Result<void> r = m_impl->uiWindowStack.PopWindow();
    if (r.IsOk()) {
        m_impl->renderer.InvalidateAllExternalTextureViews();
        m_impl->CancelHudPress();
        (void)m_impl->uiWindowStack.Update(0.0);
    }
    return r;
#else
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 48u));
#endif
}

Result<void> Runtime2DApp::CloseUiWindow(StringView windowId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 49u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (!m_impl->uiEnabled || !m_impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 50u));
    }
    Result<void> r = m_impl->uiWindowStack.CloseWindow(windowId);
    if (r.IsOk()) {
        m_impl->renderer.InvalidateAllExternalTextureViews();
        m_impl->CancelHudPress();
        (void)m_impl->uiWindowStack.Update(0.0);
    }
    return r;
#else
    (void)windowId;
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 51u));
#endif
}

uint32_t Runtime2DApp::UiWindowStackDepth() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr && m_impl->uiWindowStack.IsInitialized()) {
        return m_impl->uiWindowStack.GetStackDepth();
    }
#endif
    return 0u;
}

bool Runtime2DApp::HasActiveModalUiWindow() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr && m_impl->uiWindowStack.IsInitialized()) {
        return m_impl->uiWindowStack.HasActiveModalBarrier();
    }
#endif
    return false;
}

StringView Runtime2DApp::TopUiWindowId() const noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (m_impl != nullptr && m_impl->uiWindowStack.IsInitialized()) {
        return m_impl->uiWindowStack.GetTopWindowId();
    }
#endif
    return StringView();
}

// ============================================================================
// P23 Closeout Stream 1: Live Presentation Host Table, Catalog Mount,
// RmlUi <nova-view> Bridge, Offscreen Targets & Material Pipeline Registry
// ============================================================================

namespace {

struct LivePresentationHostEntry {
    const Renderer2D* rendererKey = nullptr;
    Runtime2DAppImpl* impl = nullptr;
};

LivePresentationHostEntry g_livePresentationHosts[presentation::kMaxAttachedRuntimeApps]{};

[[nodiscard]] Runtime2DAppImpl* LookupLivePresentationImpl(const Runtime2DApp& app) noexcept {
    if (!app.IsInitialized()) {
        return nullptr;
    }
    const Renderer2D* key = app.Renderer();
    if (key == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < presentation::kMaxAttachedRuntimeApps; ++i) {
        if (g_livePresentationHosts[i].rendererKey == key) {
            return g_livePresentationHosts[i].impl;
        }
    }
    return nullptr;
}

void UnregisterLivePresentationByImpl(const Runtime2DAppImpl* impl) noexcept {
    if (impl == nullptr) {
        return;
    }
    for (size_t i = 0u; i < presentation::kMaxAttachedRuntimeApps; ++i) {
        if (g_livePresentationHosts[i].impl == impl) {
            g_livePresentationHosts[i].rendererKey = nullptr;
            g_livePresentationHosts[i].impl = nullptr;
        }
    }
}

void OnRendererDeviceLostStatic(void* userData, uint32_t oldGeneration) noexcept {
    if (userData != nullptr) {
        static_cast<Runtime2DAppImpl*>(userData)->OnLivePresentationDeviceLost(oldGeneration);
    }
}

void OnRendererDeviceReboundStatic(void* userData, uint32_t newGeneration, rhi::IDevice* activeDevice) noexcept {
    if (userData != nullptr) {
        static_cast<Runtime2DAppImpl*>(userData)->OnLivePresentationDeviceRebound(newGeneration, activeDevice);
    }
}

void OnRendererShutdownStatic(void* userData) noexcept {
    if (userData != nullptr) {
        static_cast<Runtime2DAppImpl*>(userData)->ShutdownLivePresentation(true);
    }
}

[[nodiscard]] rhi::TextureHandle CreateOffscreenBackingTexture(rhi::IDevice* device, AllocatorContext allocator,
                                                               uint32_t width, uint32_t height) noexcept {
    if (device == nullptr || device->IsLost() || width == 0u || height == 0u) {
        return rhi::TextureHandle{};
    }
    rhi::TextureDesc td{};
    td.label = StringView("nova.presentation.offscreen");
    td.dimension = rhi::TextureDimension::Dim2D;
    td.format = rhi::Format::RGBA8Unorm;
    td.extent = rhi::Extent3D{width, height, 1u};
    td.mipLevels = 1u;
    td.arrayLayers = 1u;
    td.sampleCount = 1u;
    td.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc;
    const Result<rhi::TextureHandle> created = device->CreateTexture(td);
    if (created.IsErr()) {
        return rhi::TextureHandle{};
    }
    const rhi::TextureHandle tex = created.Value();

    // Perform an initial clear render pass so RHI ground-truth subresource validity (TD-015)
    // is established before any <nova-view> Sample pass reads this RenderTexture.
    rhi::TextureViewDesc tvd{};
    tvd.label = StringView("nova.presentation.offscreen.init_view");
    Result<rhi::TextureViewHandle> viewRes = device->CreateTextureView(tex, tvd);
    if (viewRes.IsErr()) {
        (void)device->DestroyTexture(tex);
        return rhi::TextureHandle{};
    }
    rhi::RenderPassColorAttachment colorAtt{};
    colorAtt.view = viewRes.Value();
    colorAtt.loadOp = rhi::LoadOp::Clear;
    colorAtt.storeOp = rhi::StoreOp::Store;
    colorAtt.clearValue = rhi::ColorF{0.10f, 0.22f, 0.36f, 1.0f};
    rhi::RenderPassDesc rp{};
    rp.label = StringView("nova.presentation.offscreen.clear");
    rp.colorAttachments = Span<const rhi::RenderPassColorAttachment>(&colorAtt, 1u);

    rhi::CommandEncoder enc;
    Result<void> passStep = enc.Initialize(*device, allocator, {});
    if (passStep.IsOk()) {
        passStep = enc.BeginRenderPass(rp);
    }
    if (passStep.IsOk()) {
        passStep = enc.EndRenderPass();
    }
    if (passStep.IsOk()) {
        Result<rhi::CommandBuffer> cmd = enc.Finish();
        if (cmd.IsErr()) {
            passStep = cmd.GetError();
        } else {
            Result<rhi::SubmissionToken> sub = device->Submit(cmd.Value());
            if (sub.IsErr()) {
                passStep = sub.GetError();
            } else {
                passStep = device->WaitIdle();
            }
        }
    } else {
        enc.Abort();
    }
    (void)device->DestroyTextureView(viewRes.Value());
    if (passStep.IsErr()) {
        (void)device->DestroyTexture(tex);
        return rhi::TextureHandle{};
    }
    return tex;
}

} // namespace

namespace internal {

LivePresentationRuntime::~LivePresentationRuntime() noexcept {
    if (bundle) {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (bundle->novaViewRegistered) {
            ui_presentation::UnregisterNovaViewRmlUiElementScope();
            bundle->novaViewRegistered = false;
        }
#endif
        bundle->tweenEngine.Shutdown();
        bundle->assemblySession.Shutdown();
        bundle->catalogMount.Reset();
        bundle.Reset();
    }
    hostRegistered = false;
}

} // namespace internal

void Runtime2DAppImpl::RegisterPresentationHost() noexcept {
    if (livePresentation.hostRegistered) {
        return;
    }
    const Renderer2D* key = &renderer;
    for (size_t i = 0u; i < presentation::kMaxAttachedRuntimeApps; ++i) {
        if (g_livePresentationHosts[i].rendererKey == key) {
            g_livePresentationHosts[i].impl = this;
            livePresentation.hostRegistered = true;
            break;
        }
    }
    if (!livePresentation.hostRegistered) {
        for (size_t i = 0u; i < presentation::kMaxAttachedRuntimeApps; ++i) {
            if (g_livePresentationHosts[i].rendererKey == nullptr) {
                g_livePresentationHosts[i].rendererKey = key;
                g_livePresentationHosts[i].impl = this;
                livePresentation.hostRegistered = true;
                break;
            }
        }
    }
    presentation::AppLifecycleCallbacks cbs{};
    cbs.userData = this;
    cbs.onDeviceLost = &OnRendererDeviceLostStatic;
    cbs.onDeviceRebound = &OnRendererDeviceReboundStatic;
    cbs.onShutdown = &OnRendererShutdownStatic;
    (void)presentation::SetAppLifecycleCallbacks(key, cbs);
}

void Runtime2DAppImpl::UnregisterPresentationHost() noexcept {
    UnregisterLivePresentationByImpl(this);
    livePresentation.hostRegistered = false;
}

Result<internal::LivePresentationBundle*> Runtime2DAppImpl::EnsureLivePresentationReady() noexcept {
    RegisterPresentationHost();
    if (livePresentation.bundle) {
        return Result<internal::LivePresentationBundle*>::Success(livePresentation.bundle.Get());
    }

    Unique<internal::LivePresentationBundle> created = MakeUnique<internal::LivePresentationBundle>(allocator, allocator);
    if (!created) {
        return Result<internal::LivePresentationBundle*>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "failed to allocate LivePresentationBundle", 101u));
    }

    const uint64_t worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;
    const uint32_t devGen = renderer.DeviceGeneration() > 0u ? renderer.DeviceGeneration() : 1u;

    Result<void> r = created->materialRegistry.Initialize(allocator, presentation::kDefaultMaterialPipelineSlots);
    if (r.IsErr()) {
        return r.GetError();
    }

    presentation::PresentationProfileConfig profCfg{};
    profCfg.explicitEmptyCatalog = true;
    profCfg.enableSpine = false;
    profCfg.enableCompute = false;
#if defined(NOVA_SHIPPING) && (NOVA_SHIPPING == 1)
    profCfg.shippingProfile = true;
#endif
    r = created->assemblySession.Initialize(allocator, profCfg);
    if (r.IsErr()) {
        return r.GetError();
    }

    created->catalogMount =
        MakeUnique<asset::PresentationCatalogMount>(allocator, allocator, runtimeSessionId, worldKey, 1u);
    if (!created->catalogMount) {
        return Result<internal::LivePresentationBundle*>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "failed to allocate PresentationCatalogMount", 102u));
    }

    nova::presentation::time::WorldClockConfig clockCfg{};
    clockCfg.session = runtimeSessionId;
    clockCfg.worldKey = worldKey;
    clockCfg.worldCreationOrder = 0u;
    r = created->clockController.Initialize(clockCfg);
    if (r.IsErr()) {
        return r.GetError();
    }

    const uint32_t presSceneCap = (sceneEntityCapacity > 0u && sceneEntityCapacity <= 256u) ? sceneEntityCapacity : 256u;
    created->presentationScene = MakeUnique<scene::PresentationScene>(
        allocator, worldKey, presSceneCap, created->sceneComponentRegistry, allocator);
    if (!created->presentationScene) {
        return Result<internal::LivePresentationBundle*>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "failed to allocate PresentationScene", 103u));
    }
    r = created->presentationScene->Initialize(256u);
    if (r.IsErr()) {
        return r.GetError();
    }

    tween::TweenEngineConfig twCfg{};
    twCfg.sessionId = runtimeSessionId;
    twCfg.worldKey = worldKey;
    twCfg.maxRoots = 128u;
    twCfg.maxSegments = 512u;
    twCfg.maxBindings = 512u;
    twCfg.maxEventsPerPlan = 64u;
    twCfg.maxNotificationsPerStep = 256u;
    twCfg.maxWritesPerStep = 512u;
    twCfg.maxCommandsPerQueue = 256u;
    twCfg.maxRequestReceipts = 512u;
    twCfg.maxCustomCurves = 16u;
    twCfg.maxSubsequenceDepth = 8u;
    twCfg.maxInvalidatedTargets = 256u;
    r = created->tweenEngine.Initialize(twCfg, allocator);
    if (r.IsErr()) {
        return r.GetError();
    }

    r = created->spriteCache.Initialize(allocator, devGen);
    if (r.IsErr()) {
        return r.GetError();
    }
    if (!created->activeSpriteDraws.Reserve(64u) || !created->activeCpuVfx.Reserve(32u) ||
        !created->cpuVfxExtractScratch.views.Reserve(32u) ||
        !created->cpuVfxExtractScratch.quads.Reserve(512u) ||
        !created->cpuVfxExtractScratch.trailPoints.Reserve(512u)) {
        return Result<internal::LivePresentationBundle*>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "failed to reserve live presentation pools", 104u));
    }

    nova::presentation::targets::RenderTexturePoolConfig rtCfg{};
    rtCfg.maxLogicalTargets = 16u;
    rtCfg.maxPhysicalSlots = 16u;
    rtCfg.initialDeviceEpoch = devGen;
    nova::presentation::targets::TargetDeviceCapabilities rtCaps{};
    if (device != nullptr) {
        const rhi::DeviceCaps dc = device->GetCaps();
        if (dc.limits.maxTextureDimension2D > 0u) {
            rtCaps.maxTextureDimension2D = dc.limits.maxTextureDimension2D;
        }
    }
    r = created->renderTexturePool.Initialize(rtCfg, rtCaps);
    if (r.IsErr()) {
        return r.GetError();
    }
    created->targetFences.ResetForNewEpoch(devGen);

    nova::presentation::quality::QualityPolicy qPol{};
    qPol.policyVersion = 1u;
    qPol.mode = nova::presentation::quality::QualityPolicyMode::RecordOnly;
    qPol.timingMode = nova::presentation::quality::TimingPolicyMode::CpuAndGpu;
    qPol.windowFrameCount = nova::presentation::quality::QualityPolicy::kDefaultWindowFrames;
    const ErrorCode qErr = created->qualityController.Configure(qPol, nova::presentation::quality::QualityTier::High,
                                                                devGen, 1u);
    if (qErr != ErrorCode::Ok) {
        return Result<internal::LivePresentationBundle*>::Failure(
            MakeRuntimeError(qErr, "QualityTierController::Configure failed", 104u));
    }

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    created->uiBridge.Initialize(runtimeSessionId, devGen);
    if (uiEnabled && uiSystem.IsInitialized()) {
        Result<void> nvReg = ui_presentation::RegisterNovaViewRmlUiElement();
        if (nvReg.IsOk()) {
            created->novaViewRegistered = true;
        }
    }
#endif

    created->lastObservedDeviceGeneration = devGen;
    livePresentation.bundle = std::move(created);

    // Bind per-material registry to BOTH app impl and renderer so extraction & device loss stay synchronized.
    (void)presentation::BindAppMaterialRegistry(this, &livePresentation.bundle->materialRegistry);
    (void)presentation::BindAppMaterialRegistry(&renderer, &livePresentation.bundle->materialRegistry);

    return Result<internal::LivePresentationBundle*>::Success(livePresentation.bundle.Get());
}

void Runtime2DAppImpl::ShutdownLivePresentation(bool releaseGpuTextures) noexcept {
    presentation::UnbindAppMaterialRegistry(this);
    if (livePresentation.bundle) {
        auto& b = *livePresentation.bundle;
        if (releaseGpuTextures && device != nullptr && !device->IsLost()) {
            for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
                if (b.offscreenTargets[i].gpuTexture.IsValid()) {
                    (void)device->DestroyTexture(b.offscreenTargets[i].gpuTexture);
                    b.offscreenTargets[i].gpuTexture = rhi::TextureHandle{};
                }
            }
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (b.novaViewRegistered) {
            ui_presentation::UnregisterNovaViewRmlUiElementScope();
            b.novaViewRegistered = false;
        }
        for (size_t i = 0u; i < b.uiMountedDocWindowIds.Size(); ++i) {
            b.uiMountedDocWindowIds[i].Clear();
            b.uiMountedDocActive[i] = false;
            b.uiMountedDocs[i] = ui_presentation::DocumentTableIdentity{};
        }
        b.uiBridge.Reset();
#endif
        b.activeCpuVfx.Reset();
        b.decodedNef1Plans.Reset();
        b.decodedNef1Guids.Reset();
        b.activeSpriteDraws.Reset();
        b.spritePlanScratch.Clear();
        b.stagedStepCmds.Reset();
        b.stagedAssemblyCmds.Reset();
        b.spriteCache.Reset();
        b.tweenEngine.Shutdown();
        b.presentationScene.Reset();
        b.assemblySession.Shutdown();
        b.catalogMount.Reset();
        b.materialRegistry.Reset();
        livePresentation.bundle.Reset();
    }
    UnregisterPresentationHost();
}

void Runtime2DAppImpl::OnLivePresentationDeviceLost(uint32_t oldGeneration) noexcept {
    if (!livePresentation.bundle) {
        return;
    }
    auto& b = *livePresentation.bundle;
    b.materialRegistry.InvalidateDeviceGeneration(oldGeneration);

    for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
        if (b.offscreenTargets[i].gpuTexture.IsValid()) {
            if (device != nullptr && !device->IsLost()) {
                (void)device->DestroyTexture(b.offscreenTargets[i].gpuTexture);
            }
            b.offscreenTargets[i].gpuTexture = rhi::TextureHandle{};
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (b.offscreenTargets[i].active && b.offscreenTargets[i].handle.IsValid()) {
            b.uiBridge.MarkTargetUnwritten(b.offscreenTargets[i].handle.slot);
        }
#endif
    }

    const uint32_t nextEpoch = b.renderTexturePool.CurrentDeviceEpoch() + 1u;
    (void)b.renderTexturePool.OnDeviceLost(nextEpoch, &b.targetFences);
    b.spriteCache.NotifyDeviceLost(nextEpoch);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    b.uiBridge.OnDeviceLost(nextEpoch);
#endif
    b.qualityController.OnDeviceGenerationChanged(nextEpoch);
    b.clockController.BumpLifecycleRevision();
}

void Runtime2DAppImpl::OnLivePresentationDeviceRebound(uint32_t newGeneration, rhi::IDevice* activeDevice) noexcept {
    if (!livePresentation.bundle) {
        return;
    }
    rhi::IDevice* const targetDevice = activeDevice != nullptr ? activeDevice : device;
    auto& b = *livePresentation.bundle;
    b.lastReboundHadError = false;
    b.lastReboundError = Error{};
    const uint32_t effectiveGen = newGeneration > 0u ? newGeneration : (b.lastObservedDeviceGeneration + 1u);
    b.lastObservedDeviceGeneration = effectiveGen;
    const uint32_t poolEpoch = b.renderTexturePool.CurrentDeviceEpoch();
    const uint64_t worldKey = activeWorldKey != 0u ? activeWorldKey : 1u;

    auto recordReboundError = [&b](Error err) noexcept {
        if (!b.lastReboundHadError) {
            b.lastReboundHadError = true;
            b.lastReboundError = err;
        }
    };

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    (void)b.uiBridge.RebuildDevice(false);
#endif

    // Recreate backing RHI textures for any active logical offscreen targets on the recovered device.
    for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
        auto& rec = b.offscreenTargets[i];
        if (!rec.active || !rec.handle.IsValid()) {
            continue;
        }
        if (rec.gpuTexture.IsValid()) {
            if (targetDevice != nullptr && !targetDevice->IsLost()) {
                (void)targetDevice->DestroyTexture(rec.gpuTexture);
            }
            rec.gpuTexture = rhi::TextureHandle{};
        }
        rec.gpuTexture = CreateOffscreenBackingTexture(targetDevice, allocator, rec.width, rec.height);
        if (!rec.gpuTexture.IsValid()) {
            recordReboundError(
                MakeRuntimeError(ErrorCode::DeviceLost, "failed to recreate backing RHI offscreen texture", 124u));
            continue;
        }
        const uint64_t attempt = b.nextPresentationFrameId++;
        Result<nova::presentation::targets::TargetCommandReceipt> beg =
            b.renderTexturePool.BeginCandidateWrite(worldKey, rec.handle, attempt, nullptr, &b.targetFences);
        if (beg.IsErr()) {
            if (targetDevice != nullptr && !targetDevice->IsLost()) {
                (void)targetDevice->DestroyTexture(rec.gpuTexture);
            }
            rec.gpuTexture = rhi::TextureHandle{};
            recordReboundError(beg.GetError());
            continue;
        }
        nova::presentation::targets::SubmissionFenceToken tok{};
        tok.deviceEpoch = poolEpoch;
        tok.queueId = 0u;
        tok.value = attempt;
        Result<nova::presentation::targets::TargetCommandReceipt> pub =
            b.renderTexturePool.PublishCandidate(worldKey, rec.handle, attempt, tok, true, &b.targetFences);
        if (pub.IsErr()) {
            if (targetDevice != nullptr && !targetDevice->IsLost()) {
                (void)targetDevice->DestroyTexture(rec.gpuTexture);
            }
            rec.gpuTexture = rhi::TextureHandle{};
            recordReboundError(pub.GetError());
            continue;
        }
        rec.contentVersion = pub.Value().contentVersion;
        b.targetFences.MarkQueueCompleted(poolEpoch, 0u, attempt);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        Result<void> upd = b.uiBridge.UpdateTargetContent(rec.handle.slot, rec.contentVersion,
                                                          b.uiBridge.DeviceEpoch(), rec.gpuTexture);
        if (upd.IsErr()) {
            recordReboundError(upd.GetError());
        }
#endif
    }

    // Recover standalone sprite textures AND device-bound pipeline/sampler handles onto the new device epoch.
    const uint64_t newSpriteEpoch = b.spriteCache.CurrentDeviceEpoch();
    for (size_t i = 0u; i < b.activeSpriteDraws.Size(); ++i) {
        auto& req = b.activeSpriteDraws.Data()[i];
        req.style.pipeline = renderer.QuadAlphaPipeline();
        req.style.sampler = renderer.NearestSampler();
        if (req.image.tag == ::nova::presentation::sprites::SpriteImageTag::Texture && req.image.guid != 0u) {
            const rhi::TextureHandle rebuiltTex = renderer.ResolveProjectTexture(req.image.guid);
            if (rebuiltTex.IsValid()) {
                uint32_t tw = 4u;
                uint32_t th = 4u;
                if (targetDevice != nullptr) {
                    const Result<rhi::NormalizedTextureDesc> td = targetDevice->GetTextureDesc(rebuiltTex);
                    if (td.IsOk()) {
                        tw = td.Value().extent.width;
                        th = td.Value().extent.height;
                    }
                }
                ::nova::presentation::sprites::StandaloneTextureDesc sdesc{};
                sdesc.textureGuid = req.image.guid;
                sdesc.variant = req.image.variant;
                sdesc.width = tw;
                sdesc.height = th;
                sdesc.texture = rebuiltTex;
                sdesc.contentVersion = 1u;
                sdesc.deviceEpoch = newSpriteEpoch;
                (void)b.spriteCache.RegisterStandaloneTexture(sdesc);
            }
        }
    }

    // Recover active CPU VFX instances on the new device epoch using each instance's pinned Shared<Nef1Plan> lease.
    vfx::VfxInjectedCapabilities vfxCaps{};
    if (targetDevice != nullptr) {
        vfxCaps.deviceCaps = targetDevice->GetCaps();
    }
    for (size_t i = 0u; i < b.activeCpuVfx.Size(); ++i) {
        auto& slot = b.activeCpuVfx.Data()[i];
        if (!slot.active) {
            continue;
        }
        (void)slot.instance.RecoverFromDeviceLost(vfxCaps, effectiveGen);
    }

    b.qualityController.OnDeviceGenerationChanged(effectiveGen);
}

namespace presentation {

Result<void> EnsureRuntimePresentationReady(Runtime2DApp& app) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 110u));
    }
    Result<internal::LivePresentationBundle*> ready = impl->EnsureLivePresentationReady();
    return ready.IsOk() ? Result<void>::Success() : ready.GetError();
}

Result<void> MountRuntimePresentationCatalog(Runtime2DApp& app, Span<const uint8_t> catalogBytes,
                                             Span<const uint8_t> payloadBytes,
                                             const PresentationMountOptions& options) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 111u));
    }
    Result<internal::LivePresentationBundle*> ready = impl->EnsureLivePresentationReady();
    if (ready.IsErr()) {
        return ready.GetError();
    }
    auto& b = *ready.Value();

    // Case A: explicit empty catalog without bytes -> fast path via PresentationAssemblySession.
    if (options.explicitEmptyCatalog && catalogBytes.IsEmpty()) {
        if (!payloadBytes.IsEmpty()) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "explicit empty catalog cannot carry payload bytes", 112u));
        }
        Result<void> emptyRes = b.assemblySession.MountExplicitEmptyCatalog();
        if (emptyRes.IsErr()) {
            return emptyRes;
        }
        if (b.catalogMount) {
            b.catalogMount->Reset();
        }
        b.decodedNef1Plans.Clear();
        b.decodedNef1Guids.Clear();
        b.decodedSpriteMapCount = 0u;
        ++b.nef1CatalogVersion;
        return Result<void>::Success();
    }

    // Parse & collect roots for asset::PresentationCatalogMount atomic transaction.
    asset::CatalogLimits catLimits{};
    catLimits.allowEmptyCatalog = options.explicitEmptyCatalog;
    asset::CatalogDiagnostic diag{};
    Result<asset::PresentationCatalog> parsed =
        asset::PresentationCatalog::Parse(impl->allocator, catalogBytes, true, payloadBytes.Size(), catLimits, &diag);
    if (parsed.IsErr()) {
        return parsed.GetError();
    }

    // Explicit empty 32B NPAC (0 records, 0 roots): validated by PresentationCatalog::Parse + PresentationAssemblySession.
    if (options.explicitEmptyCatalog && parsed.Value().Records().IsEmpty()) {
        Result<void> asmRes = b.assemblySession.MountCandidateCatalog(
            catalogBytes, payloadBytes, options.apiSchemaSha256, options.shaderPackageSha256, options.opTableSha256);
        if (asmRes.IsErr()) {
            return asmRes;
        }
        if (b.catalogMount) {
            b.catalogMount->Reset();
        }
        b.decodedNef1Plans.Clear();
        b.decodedNef1Guids.Clear();
        b.decodedSpriteMapCount = 0u;
        ++b.nef1CatalogVersion;
        return Result<void>::Success();
    }

    Array<asset::PresentationCatalog::RootRequest> roots(impl->allocator);
    const Span<const uint32_t> rootIndices = parsed.Value().Roots();
    const Span<const asset::CatalogRecord> records = parsed.Value().Records();
    if (!rootIndices.IsEmpty() && !roots.Reserve(rootIndices.Size())) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "catalog roots reserve failed", 113u));
    }
    for (size_t i = 0u; i < rootIndices.Size(); ++i) {
        const uint32_t idx = rootIndices[i];
        if (idx < records.Size()) {
            asset::PresentationCatalog::RootRequest rr{};
            rr.guid = records[idx].guid;
            rr.variant = records[idx].variant;
            (void)roots.TryPushBack(rr);
        }
    }

    // Stage into isolated candidate AssetManager mount first (rejects bad deps / digests / Spine disabled).
    asset::CatalogValidationHooks hooks{};
    Result<void> prep = b.catalogMount->PrepareCandidate(catalogBytes, payloadBytes, roots.AsSpan(), hooks,
                                                         asset::AssetManager::kCapacity, asset::Limits{}, catLimits,
                                                         &diag);
    if (prep.IsErr()) {
        return prep;
    }

    // Decode candidate NEF1 effects BEFORE committing so any corrupt NEF1 rolls back cleanly.
    Array<Shared<vfx::Nef1Plan>> candNef1Plans(impl->allocator);
    Array<uint64_t> candNef1Guids(impl->allocator);
    if (!records.IsEmpty() && (!candNef1Plans.Reserve(records.Size()) || !candNef1Guids.Reserve(records.Size()))) {
        b.catalogMount->RollbackCandidate();
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "NEF1 plan store reserve OOM", 114u));
    }
    uint32_t candSpriteMaps = 0u;
    for (size_t i = 0u; i < records.Size(); ++i) {
        const asset::CatalogRecord& rec = records[i];
        if (rec.kind == asset::CatalogKind::SpriteMap) {
            ++candSpriteMaps;
            continue;
        }
        if (rec.kind == asset::CatalogKind::Effect) {
            Result<asset::Bytes> wire = parsed.Value().SlicePayload(static_cast<uint32_t>(i), payloadBytes, &diag);
            if (wire.IsErr()) {
                b.catalogMount->RollbackCandidate();
                return wire.GetError();
            }
            vfx::Nef1Diagnostic nefDiag{};
            Result<vfx::Nef1Plan> plan = vfx::ValidateAndReadNef1Envelope(wire.Value(), impl->allocator, nullptr,
                                                                          &nefDiag);
            if (plan.IsErr()) {
                b.catalogMount->RollbackCandidate();
                return plan.GetError();
            }
            Shared<vfx::Nef1Plan> sharedPlan = MakeShared<vfx::Nef1Plan>(impl->allocator, std::move(plan.Value()));
            if (!sharedPlan) {
                b.catalogMount->RollbackCandidate();
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "NEF1 shared plan allocation OOM", 114u));
            }
            if (!candNef1Plans.TryPushBack(std::move(sharedPlan)) || !candNef1Guids.TryPushBack(rec.guid)) {
                b.catalogMount->RollbackCandidate();
                return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "NEF1 plan store OOM", 114u));
            }
        }
    }

    // Validate & commit on PresentationAssemblySession (preserves active state on failure).
    Result<void> asmRes = b.assemblySession.MountCandidateCatalog(
        catalogBytes, payloadBytes, options.apiSchemaSha256, options.shaderPackageSha256, options.opTableSha256);
    if (asmRes.IsErr()) {
        b.catalogMount->RollbackCandidate();
        return asmRes;
    }

    Result<void> commitRes = b.catalogMount->CommitCandidate();
    if (commitRes.IsErr()) {
        return commitRes;
    }

    b.decodedNef1Plans = std::move(candNef1Plans);
    b.decodedNef1Guids = std::move(candNef1Guids);
    b.decodedSpriteMapCount = candSpriteMaps;
    ++b.nef1CatalogVersion;

    // Register standalone NRG1 textures into Renderer2D + SpriteBindingCache if present.
    for (size_t i = 0u; i < records.Size(); ++i) {
        const asset::CatalogRecord& rec = records[i];
        if (rec.kind != asset::CatalogKind::TextureNrg1) {
            continue;
        }
        Result<asset::Bytes> wire = parsed.Value().SlicePayload(static_cast<uint32_t>(i), payloadBytes, &diag);
        if (wire.IsErr()) {
            continue;
        }
        Result<asset::Nrg1TextureView> nrg = asset::Nrg1TextureView::Parse(wire.Value(), 4096u, &diag);
        if (nrg.IsOk()) {
            (void)impl->renderer.RegisterProjectTextureRGBA8(rec.guid, nrg.Value().Width(), nrg.Value().Height(),
                                                             nrg.Value().Pixels(), false);
            const rhi::TextureHandle h = impl->renderer.ResolveProjectTexture(rec.guid);
            if (h.IsValid()) {
                nova::presentation::sprites::StandaloneTextureDesc sdesc{};
                sdesc.textureGuid = rec.guid;
                sdesc.variant = rec.variant;
                sdesc.width = nrg.Value().Width();
                sdesc.height = nrg.Value().Height();
                sdesc.texture = h;
                sdesc.contentVersion = rec.contentVersion;
                sdesc.deviceEpoch = b.spriteCache.CurrentDeviceEpoch();
                (void)b.spriteCache.RegisterStandaloneTexture(sdesc);
            }
        }
    }

    return Result<void>::Success();
}

Result<void> RegisterRuntimeMaterialPipeline(Runtime2DApp& app, const MaterialPipelineDesc& desc,
                                             const ExpectedMaterialLayout* expected) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 115u));
    }
    Result<internal::LivePresentationBundle*> ready = impl->EnsureLivePresentationReady();
    if (ready.IsErr()) {
        return ready.GetError();
    }
    MaterialPipelineDesc effective = desc;
    if (effective.deviceGeneration == 0u) {
        effective.deviceGeneration = impl->renderer.DeviceGeneration();
    }
    if (effective.deviceEpoch == 0u && impl->device != nullptr) {
        effective.deviceEpoch = static_cast<uint32_t>(impl->device->GetEpoch());
    }
    return ready.Value()->materialRegistry.RegisterOrUpdate(effective, expected);
}

Result<void> RebindRuntimeMaterialPipeline(Runtime2DApp& app, uint32_t materialSlotId, uint32_t newGeneration,
                                           uint32_t newEpoch, rhi::RenderPipelineHandle newPipeline,
                                           const ExpectedMaterialLayout* expected) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 116u));
    }
    Result<internal::LivePresentationBundle*> ready = impl->EnsureLivePresentationReady();
    if (ready.IsErr()) {
        return ready.GetError();
    }
    const uint32_t gen = newGeneration != 0u ? newGeneration : impl->renderer.DeviceGeneration();
    const uint32_t ep = (newEpoch != 0u || impl->device == nullptr) ? newEpoch
                                                                    : static_cast<uint32_t>(impl->device->GetEpoch());
    return ready.Value()->materialRegistry.RebindMaterial(materialSlotId, gen, ep, newPipeline, {}, {}, expected);
}

Result<uint32_t> CreateRuntimeOffscreenTarget(Runtime2DApp& app, uint32_t width, uint32_t height) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 117u));
    }
    if (width == 0u || height == 0u || width > 4096u || height > 4096u) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid offscreen target dimensions", 117u));
    }
    Result<internal::LivePresentationBundle*> ready = impl->EnsureLivePresentationReady();
    if (ready.IsErr()) {
        return ready.GetError();
    }
    auto& b = *ready.Value();
    size_t freeIdx = b.offscreenTargets.Size();
    for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
        if (!b.offscreenTargets[i].active) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx == b.offscreenTargets.Size()) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::OutOfCapacity, "offscreen target table full", 117u));
    }

    const uint64_t worldKey = impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u;
    nova::presentation::targets::RenderTextureDesc desc{};
    desc.stableResourceKey = static_cast<uint64_t>(freeIdx + 1u);
    desc.width = width;
    desc.height = height;
    desc.colorFormat = nova::presentation::targets::TargetFormat::RGBA8Unorm;
    desc.colorEncoding = nova::presentation::targets::TargetColorEncoding::Linear;
    desc.alphaMode = nova::presentation::targets::TargetAlphaMode::Premultiplied;
    desc.usage = nova::presentation::targets::TargetUsageFlags::ColorAttachment |
                 nova::presentation::targets::TargetUsageFlags::Sampled |
                 nova::presentation::targets::TargetUsageFlags::CopySrc;
    desc.retention = nova::presentation::targets::TargetRetentionPolicy::Persistent;

    Result<nova::presentation::targets::TargetCommandReceipt> created =
        b.renderTexturePool.CreateTarget(worldKey, desc, b.nextPresentationFrameId++);
    if (created.IsErr()) {
        return created.GetError();
    }
    const nova::presentation::targets::LogicalTargetHandle handle = created.Value().handle;
    const rhi::TextureHandle gpuTex = CreateOffscreenBackingTexture(impl->device, impl->allocator, width, height);
    if (!gpuTex.IsValid()) {
        (void)b.renderTexturePool.DestroyTarget(worldKey, handle);
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "failed to create backing RHI offscreen texture", 118u));
    }

    const uint64_t attempt = b.nextPresentationFrameId++;
    const uint32_t poolEpoch = b.renderTexturePool.CurrentDeviceEpoch();
    Result<nova::presentation::targets::TargetCommandReceipt> beg =
        b.renderTexturePool.BeginCandidateWrite(worldKey, handle, attempt, nullptr, &b.targetFences);
    if (beg.IsErr()) {
        (void)impl->device->DestroyTexture(gpuTex);
        (void)b.renderTexturePool.DestroyTarget(worldKey, handle);
        return beg.GetError();
    }
    nova::presentation::targets::SubmissionFenceToken tok{};
    tok.deviceEpoch = poolEpoch;
    tok.queueId = 0u;
    tok.value = attempt;
    Result<nova::presentation::targets::TargetCommandReceipt> pub =
        b.renderTexturePool.PublishCandidate(worldKey, handle, attempt, tok, true, &b.targetFences);
    if (pub.IsErr()) {
        (void)impl->device->DestroyTexture(gpuTex);
        (void)b.renderTexturePool.DestroyTarget(worldKey, handle);
        return pub.GetError();
    }
    b.targetFences.MarkQueueCompleted(poolEpoch, 0u, attempt);

    auto& rec = b.offscreenTargets[freeIdx];
    rec.active = true;
    rec.handle = handle;
    rec.width = width;
    rec.height = height;
    rec.gpuTexture = gpuTex;
    rec.contentVersion = pub.Value().contentVersion;

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    ui_presentation::RegisteredTargetDesc rtDesc{};
    rtDesc.ref.worldKey = worldKey;
    rtDesc.ref.slot = handle.slot;
    rtDesc.ref.generation = handle.generation;
    rtDesc.ref.descRevision = pub.Value().descRevision;
    rtDesc.ref.contentVersion = rec.contentVersion;
    rtDesc.ref.deviceEpoch = b.uiBridge.DeviceEpoch();
    rtDesc.width = width;
    rtDesc.height = height;
    rtDesc.texture = gpuTex;
    rtDesc.writtenThisFrameOrValidHistory = true;
    rtDesc.alive = true;
    (void)b.uiBridge.RegisterTarget(rtDesc);
#endif

    return Result<uint32_t>::Success(handle.slot);
}

Result<uint32_t> MountRuntimeUiPresentationDocumentForWindow(Runtime2DApp& app, uint32_t documentSlot,
                                                             StringView windowId,
                                                             Span<const UiSlotMountDesc> slots) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 119u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (documentSlot == 0u || documentSlot > ui_presentation::kMaxDocuments || slots.IsEmpty() ||
        slots.Size() > ui_presentation::kMaxSlotsPerDocument) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid documentSlot or slot count", 119u));
    }
    Result<internal::LivePresentationBundle*> ready = impl->EnsureLivePresentationReady();
    if (ready.IsErr()) {
        return ready.GetError();
    }
    auto& b = *ready.Value();
    if (!b.novaViewRegistered && impl->uiEnabled && impl->uiSystem.IsInitialized()) {
        if (ui_presentation::RegisterNovaViewRmlUiElement().IsOk()) {
            b.novaViewRegistered = true;
        }
    }

    const uint64_t worldKey = impl->activeWorldKey != 0u ? impl->activeWorldKey : 1u;
    FixedArray<ui_presentation::SlotBindingDesc, ui_presentation::kMaxSlotsPerDocument> bindings{};
    for (size_t i = 0u; i < slots.Size(); ++i) {
        const UiSlotMountDesc& s = slots[i];
        ui_presentation::SlotBindingDesc dst{};
        dst.viewKey.Assign(s.viewKey);
        dst.fitMode = ui_presentation::SlotFitMode::Contain;
        dst.inputMode = s.interactive ? ui_presentation::SlotInputMode::Box : ui_presentation::SlotInputMode::None;
        dst.elementPointerEventsAuto = s.interactive;
        dst.ownership = s.ownedByDocument ? ui_presentation::SlotOwnership::Own : ui_presentation::SlotOwnership::Borrow;
        dst.clockDomain = s.worldSpaceSource ? ui_presentation::PresentationClockDomain::WorldScaled
                                             : ui_presentation::PresentationClockDomain::UIUnscaled;
        dst.sourceWorldKey = worldKey;
        dst.sourceExtent = Vec2(s.sourceWidth > 0.0f ? s.sourceWidth : 128.0f,
                                s.sourceHeight > 0.0f ? s.sourceHeight : 128.0f);
        if (s.targetSlot != 0u) {
            dst.sourceKind = ui_presentation::SlotSourceKind::RenderTexture;
            dst.renderMode = ui_presentation::SlotRenderMode::Sample;
            dst.sampleTargetSlot = s.targetSlot;
            dst.sourceInstanceId = 0u;
        } else {
            dst.sourceKind = ui_presentation::SlotSourceKind::ColorPatchMatrix;
            dst.renderMode = ui_presentation::SlotRenderMode::Direct;
            dst.sourceInstanceId = s.sourceInstanceId != 0u ? s.sourceInstanceId : (static_cast<uint64_t>(i) + 1u);
            if (!b.uiBridge.IsSourceAlive(worldKey, dst.sourceInstanceId)) {
                ui_presentation::PresentationSourceDesc src{};
                src.worldKey = worldKey;
                src.sourceInstanceId = dst.sourceInstanceId;
                src.kind = ui_presentation::SlotSourceKind::ColorPatchMatrix;
                src.clockDomain = dst.clockDomain;
                src.extent = dst.sourceExtent;
                src.primitiveCount = 1u;
                src.primitives[0].localRect = ui_presentation::RectF{0.0f, 0.0f, dst.sourceExtent.x, dst.sourceExtent.y};
                src.primitives[0].color = ui_presentation::ColorPremulF{0.25f, 0.75f, 1.0f, 1.0f};
                src.primitives[0].stableSourceId = dst.sourceInstanceId;
                src.alive = true;
                (void)b.uiBridge.RegisterSource(src);
            }
        }
        bindings[i] = dst;
    }

    const uint64_t layoutRev = impl->screenAdapter.MetricsRevision() > 0u ? impl->screenAdapter.MetricsRevision() : 1u;
    Result<ui_presentation::DocumentTableIdentity> mounted = b.uiBridge.MountDocumentBindingTable(
        worldKey, 1u, 1u, documentSlot, layoutRev,
        Span<const ui_presentation::SlotBindingDesc>(bindings.Data(), slots.Size()));
    if (mounted.IsErr()) {
        return mounted.GetError();
    }
    b.uiMountedDocs[documentSlot - 1u] = mounted.Value();
    b.uiMountedDocActive[documentSlot - 1u] = true;
    b.uiMountedDocWindowIds[documentSlot - 1u].Assign(windowId);
    return Result<uint32_t>::Success(mounted.Value().documentGeneration);
#else
    (void)documentSlot;
    (void)windowId;
    (void)slots;
    return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 119u));
#endif
}

Result<uint32_t> MountRuntimeUiPresentationDocument(Runtime2DApp& app, uint32_t documentSlot,
                                                    Span<const UiSlotMountDesc> slots) noexcept {
    return MountRuntimeUiPresentationDocumentForWindow(app, documentSlot, StringView(), slots);
}

Result<void> CloseRuntimeUiPresentationDocument(Runtime2DApp& app, uint32_t documentSlot,
                                                uint64_t gpuRetireFence) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->livePresentation.bundle) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime uninitialized", 120u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (documentSlot == 0u || documentSlot > ui_presentation::kMaxDocuments) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid documentSlot", 120u));
    }
    auto& b = *impl->livePresentation.bundle;
    if (!b.uiMountedDocActive[documentSlot - 1u]) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "document slot not mounted", 120u));
    }
    Result<void> res = b.uiBridge.CloseDocument(b.uiMountedDocs[documentSlot - 1u], gpuRetireFence);
    if (res.IsOk()) {
        b.uiMountedDocActive[documentSlot - 1u] = false;
        b.uiMountedDocs[documentSlot - 1u] = ui_presentation::DocumentTableIdentity{};
        b.uiMountedDocWindowIds[documentSlot - 1u].Clear();
    }
    return res;
#else
    (void)documentSlot;
    (void)gpuRetireFence;
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 120u));
#endif
}

Result<UiSlotAsyncTicketHandle> SubmitRuntimeUiSlotAsyncTicket(Runtime2DApp& app, uint32_t documentSlot,
                                                               uint32_t slotIndex, uint64_t contentVersion) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->livePresentation.bundle) {
        return Result<UiSlotAsyncTicketHandle>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime uninitialized", 121u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (documentSlot == 0u || documentSlot > ui_presentation::kMaxDocuments) {
        return Result<UiSlotAsyncTicketHandle>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid documentSlot", 121u));
    }
    auto& b = *impl->livePresentation.bundle;
    if (!b.uiMountedDocActive[documentSlot - 1u]) {
        return Result<UiSlotAsyncTicketHandle>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "document slot not mounted", 121u));
    }
    Result<ui_presentation::AsyncSlotTicket> t =
        b.uiBridge.SubmitAsyncTicket(b.uiMountedDocs[documentSlot - 1u], slotIndex, contentVersion);
    if (t.IsErr()) {
        return t.GetError();
    }
    UiSlotAsyncTicketHandle h{};
    h.sessionId = t.Value().sessionId;
    h.worldKey = t.Value().worldKey;
    h.documentSlot = t.Value().documentSlot;
    h.documentGeneration = t.Value().documentGeneration;
    h.bindingGeneration = t.Value().bindingGeneration;
    h.slotIndex = t.Value().slotIndex;
    h.deviceEpoch = t.Value().deviceEpoch;
    h.ticketSeq = t.Value().ticketId;
    h.contentVersion = t.Value().contentVersion;
    return Result<UiSlotAsyncTicketHandle>::Success(h);
#else
    (void)documentSlot;
    (void)slotIndex;
    (void)contentVersion;
    return Result<UiSlotAsyncTicketHandle>::Failure(
        MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 121u));
#endif
}

Result<void> DeliverRuntimeUiSlotAsyncTicket(Runtime2DApp& app, const UiSlotAsyncTicketHandle& ticket,
                                             uint64_t payloadTag) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->livePresentation.bundle) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "presentation runtime uninitialized", 122u));
    }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    auto& b = *impl->livePresentation.bundle;
    ui_presentation::AsyncSlotTicket raw{};
    raw.ticketId = ticket.ticketSeq;
    raw.sessionId = ticket.sessionId;
    raw.worldKey = ticket.worldKey;
    raw.documentSlot = ticket.documentSlot;
    raw.documentGeneration = ticket.documentGeneration;
    raw.bindingGeneration = ticket.bindingGeneration;
    raw.slotIndex = ticket.slotIndex;
    raw.contentVersion = ticket.contentVersion;
    raw.deviceEpoch = ticket.deviceEpoch;
    raw.valid = ticket.IsValid();
    Result<void> res = b.uiBridge.DeliverAsyncTicketCallback(raw, payloadTag);
    if (res.IsErr() && (res.Code() == ErrorCode::StaleLease || res.Code() == ErrorCode::InvalidHandle)) {
        ++b.uiStaleTicketsRejected;
    }
    return res;
#else
    (void)ticket;
    (void)payloadTag;
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 122u));
#endif
}

void NotifyRuntimePresentationGpuFenceCompleted(Runtime2DApp& app, uint64_t completedFence) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->livePresentation.bundle) {
        return;
    }
    auto& b = *impl->livePresentation.bundle;
    b.targetFences.MarkQueueCompleted(b.renderTexturePool.CurrentDeviceEpoch(), 0u, completedFence);
    b.renderTexturePool.PollCompletions(b.targetFences);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    b.uiBridge.CollectCompletedGpuFences(completedFence);
#endif
}

void NotifyRuntimePresentationDeviceLost(Runtime2DApp& app) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl != nullptr) {
        impl->OnLivePresentationDeviceLost(impl->renderer.DeviceGeneration());
    }
}

Result<void> RecoverRuntimePresentationAfterRebind(Runtime2DApp& app) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 123u));
    }
    if (impl->deviceLost || impl->device == nullptr || impl->device->IsLost()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::DeviceLost, "device still lost", 123u));
    }
    impl->OnLivePresentationDeviceRebound(impl->renderer.DeviceGeneration(), impl->device);
    if (impl->livePresentation.bundle && impl->livePresentation.bundle->lastReboundHadError) {
        return Result<void>::Failure(impl->livePresentation.bundle->lastReboundError);
    }
    return Result<void>::Success();
}

RuntimePresentationTelemetry QueryRuntimePresentationTelemetry(const Runtime2DApp& app) noexcept {
    RuntimePresentationTelemetry out{};
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->livePresentation.bundle) {
        return out;
    }
    const auto& b = *impl->livePresentation.bundle;
    out.initialized = true;
    out.catalogMounted = b.assemblySession.ActiveMountEpoch() > 0u;
    out.explicitEmptyCatalog = b.assemblySession.IsExplicitEmptyCatalog();
    out.catalogMountEpoch = b.assemblySession.ActiveMountEpoch();
    out.catalogRecordCount = static_cast<uint32_t>(b.assemblySession.ActiveRecords().Size());
    out.decodedNef1Count = static_cast<uint32_t>(b.decodedNef1Plans.Size());
    out.decodedSpriteMapCount = b.decodedSpriteMapCount;

    out.presentationUpdateSeq = b.clockController.PresentationUpdateSeq();
    out.worldVisualAdvances = b.worldVisualAdvances;
    out.uiUnscaledAdvances = b.uiUnscaledAdvances;
    out.redrawSkippedAdvances = b.redrawSkippedAdvances;

    out.committedPresentationBatches = b.committedBatches;
    out.committedPresentationOps = b.committedOps;
    out.rolledBackPresentationBatches = b.rolledBackBatches;
    out.logicFingerprint = b.assemblySession.HeadlessLogicFingerprint();
    uint32_t activeRcpts = 0u;
    for (size_t i = 0u; i < b.receiptActive.Size(); ++i) {
        if (b.receiptActive[i]) {
            ++activeRcpts;
        }
    }
    out.activeReceipts = activeRcpts;

    if (b.presentationScene) {
        uint32_t liveNodes = 0u;
        const auto& ep = b.presentationScene->Entities();
        for (uint32_t s = 0u; s < ep.Capacity(); ++s) {
            const EntityHandle h = ep.At(s);
            if (h.IsValid() && ep.IsAlive(h)) {
                ++liveNodes;
            }
        }
        out.presentationSceneNodeCount = liveNodes;
    }
    out.activeTweenRoots = b.tweenEngine.Stats().liveRoots;
    out.tweenStepsExecuted = b.tweenStepsExecuted;

    uint32_t activeVfx = 0u;
    uint32_t activeParticles = 0u;
    for (size_t i = 0u; i < b.activeCpuVfx.Size(); ++i) {
        const auto& slot = b.activeCpuVfx.Data()[i];
        if (!slot.active || !slot.instance.IsInitialized()) {
            continue;
        }
        ++activeVfx;
        for (uint32_t nr = 0u; nr < 16u; ++nr) {
            const vfx::VfxNodeRuntimeSnapshot ns = slot.instance.GetNodeSnapshot(nr);
            if (ns.emitterId == 0u && ns.aliveCount == 0u && ns.acceptedTotal == 0u) {
                break;
            }
            activeParticles += ns.aliveCount;
        }
    }
    out.activeCpuVfxEffects = activeVfx;
    out.activeCpuVfxParticles = activeParticles;
    out.extractedCpuVfxQuads = b.lastExtractedVfxQuads;
    out.activeSpriteDraws = static_cast<uint32_t>(b.activeSpriteDraws.Size());
    out.extractedSpriteSegments = b.lastExtractedSpriteSegments;
    const nova::presentation::targets::RenderTexturePoolStats rtStats = b.renderTexturePool.Stats();
    out.activeLogicalRenderTextures = rtStats.activeLogicalCount;
    out.renderTextureDeviceEpoch = rtStats.currentDeviceEpoch;

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    out.uiNovaViewRegistered = b.novaViewRegistered;
    uint32_t mountedDocs = 0u;
    for (size_t i = 0u; i < b.uiMountedDocActive.Size(); ++i) {
        if (b.uiMountedDocActive[i]) {
            ++mountedDocs;
        }
    }
    out.uiMountedDocuments = mountedDocs;
    out.uiNovaViewRenderCallbacks = b.uiNovaViewRenderCallbacks;
    out.uiSlotDrawsLastFrame = b.uiSlotDrawsLastFrame;
    out.uiStaleTicketsRejected = b.uiStaleTicketsRejected;
    const ui_presentation::LeaseCounters leases = b.uiBridge.Leases();
    out.uiActiveLeases = leases.TotalAll();
#endif

    out.qualityCurrentTier = static_cast<uint8_t>(b.qualityController.CurrentTier());
    out.qualityEvaluatedWindows = b.qualityEvaluatedWindows;
    out.qualityGpuUnavailableWindows = b.qualityGpuUnavailableWindows;

    out.materialActiveCount = static_cast<uint32_t>(b.materialRegistry.ActiveCount());
    out.materialStaleCount = static_cast<uint32_t>(b.materialRegistry.StaleCount());
    return out;
}

} // namespace presentation

} // namespace nova::runtime2d
