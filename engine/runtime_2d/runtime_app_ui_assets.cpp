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
    return m_impl->renderer.RegisterProjectTextureRGBA8(assetId, width, height, rgbaPixels, premultiplied);
}

Result<void> Runtime2DApp::UnregisterProjectTexture(uint64_t assetId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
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

} // namespace nova::runtime2d
