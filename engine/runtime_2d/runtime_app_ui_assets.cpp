#include "runtime_app_internal.hpp"
#include "presentation/ui_slot/live_ui_slot.hpp"

#include <stdlib.h>

#include "core/pipeline_cache.hpp"
#include "shader/shader_package.hpp"
#include "shader/shader_pipeline_contract.hpp"
#include "shader/shader_runtime.hpp"

namespace nova::runtime2d {

using namespace internal;

Result<void> Runtime2DAppImpl::TextOnlyLocaleConsumer::PrepareLocale(const i18n::LocaleSnapshot&,
                                                                     const i18n::LocaleSnapshot&) noexcept {
    return Result<void>::Success();
}

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
namespace internal {
void PruneStaleScriptUiVirtualLists(const Runtime2DAppImpl* owner) noexcept;
} // namespace internal

namespace {
void EnsureRuntimeUiThemesBootstrapped(Runtime2DAppImpl& impl) noexcept;
void ResetRuntimeUiComponentsForWorldChange(Runtime2DAppImpl& impl) noexcept;
void DestroyRuntimeUiComponentSidecar(const Runtime2DAppImpl* impl) noexcept;
} // namespace

void Runtime2DAppImpl::OnWindowStackExternalTextureInvalidated(void* userData,
                                                               const ui::UiTextureInvalidationEvent&) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self != nullptr && self->renderer.IsInitialized()) {
        self->renderer.InvalidateAllExternalTextureViews();
    }
}

bool Runtime2DAppImpl::ResolveLocaleTextCallback(void* userData, StringView localeTag, StringView key,
                                                 StringView& outText) noexcept {
    auto* self = static_cast<Runtime2DAppImpl*>(userData);
    if (self == nullptr || !self->loc || key.IsEmpty()) {
        return false;
    }
    const auto* candidate = self->pendingWindowLocaleSnapshot;
    const bool useCandidate = candidate != nullptr && candidate->uiLocale.Tag() == localeTag;
    const StringView resolved = self->loc->Get(i18n::LocKey{key}, useCandidate ? candidate : nullptr);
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
    ResetRuntimeUiComponentsForWorldChange(*this);
    uiWindowStack.OnWorldChanged(activeWorldKey);
}

Result<void> Runtime2DAppImpl::RuntimeWindowStackLocaleConsumer::BuildRefreshRequest(
    const i18n::LocaleSnapshot& candidate, const i18n::LocaleSnapshot&,
    ui::UiLocaleRefreshRequest& outRequest) noexcept {
    m_stagedWorldKey = m_app.activeWorldKey;
    m_overrideCount = 0u;
    m_app.lastLocalePrepareBoundWrites = 0u;
    m_app.pendingWindowLocaleSnapshot = &candidate;
    // Apply pending viewport insets before measuring candidates. A stack flush alone
    // does not consume the pending viewport, and a failed update must abort publication.
    const auto updated = m_stack.Update(0.0);
    if (updated.IsErr()) {
        return updated;
    }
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
    if (pendingWindowLocaleSnapshot != nullptr) {
        return MakeRuntimeError(ErrorCode::InvalidState, "window locale switch already in progress");
    }
    pendingWindowLocaleOverrides = windowOverrides;
#else
    (void)windowOverrides;
#endif
    Result<void> r = loc->SetActiveLocale(nextLocale);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    pendingWindowLocaleSnapshot = nullptr;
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
        // The checked consumer already published the localized DOM and model fields together.
        EnsureRuntimeUiThemesBootstrapped(*this);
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
    if (r.Code() == ErrorCode::OutOfMemory) {
        RequestAssetTrim(UINT64_MAX);
    }
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Texture"), StringView("rt.tex_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshVfxSpriteAtlas();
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
    if (r.Code() == ErrorCode::OutOfMemory) {
        RequestAssetTrim(UINT64_MAX);
    }
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Texture"), StringView("rt.tex_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshVfxSpriteAtlas();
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
    if (r.Code() == ErrorCode::OutOfMemory) {
        RequestAssetTrim(rgbaPixels.Size());
    }
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Texture"), StringView("rt.tex_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshVfxSpriteAtlas();
        m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Texture"), StringView("rt.tex_loaded"),
                         StringView("rgba8"));
    }
    return r;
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
    if (r.Code() == ErrorCode::OutOfMemory) {
        RequestAssetTrim(UINT64_MAX);
    }
    if (r.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Asset"), StringView("rt.cooked_load_failed"),
                         r.GetError().message, r.GetError().code);
    } else {
        m_impl->RefreshVfxSpriteAtlas();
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
    auto result = m_impl->renderer.StageExternalSpriteUploadRGBA8(width, height, rgbaPixels);
    if (result.Code() == ErrorCode::OutOfMemory) {
        RequestAssetTrim(rgbaPixels.Size());
    }
    return result;
}

Result<void> Runtime2DApp::FinishStagedSpriteUpload(StagedSpriteUploadTicket ticket) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 39u));
    }
    Result<void> r = m_impl->renderer.FinishStagedSpriteUpload(ticket);
    if (r.Code() == ErrorCode::OutOfMemory) {
        RequestAssetTrim(UINT64_MAX);
    }
    if (r.IsOk()) {
        m_impl->RefreshVfxSpriteAtlas();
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

void Runtime2DApp::RequestAssetTrim(uint64_t targetBytes) noexcept {
    if (IsInitialized() && targetBytes > m_impl->assetTrim.pendingBytes) {
        m_impl->assetTrim.pendingBytes = targetBytes;
    }
}

AssetTrimReport Runtime2DApp::AssetTrimStatus() const noexcept {
    return IsInitialized() ? m_impl->assetTrim : AssetTrimReport{};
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
    if (m_impl->livePresentation.bundle) {
        auto bound = presentation::BindAppMaterialRegistryPair(
            m_impl, &m_impl->renderer, m_impl->livePresentation.bundle->materialRegistry);
        if (!bound) return bound;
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
    opts.builtinCanvas = true;
    // Compile logical resource keys. Only the prepared output set owns device handles.

    Result<vfx::LoadedEmitterAsset> parsed = vfx::LoadEmitterFromJson(emitterJsonUtf8, opts);
    if (parsed.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_json_failed"),
                         parsed.GetError().message, parsed.GetError().code);
        return parsed.GetError();
    }
    const Vec2 vfxAnchor = m_impl->ResolveVfxAnchorForMeta(m_impl->meta);
    uint32_t candidateVfx = 0u;
    auto prepared = m_impl->SpawnCandidateVfx(m_impl->activeWorldKey, vfxAnchor.x, vfxAnchor.y, candidateVfx,
                                               &parsed.Value().compiled);
    if (prepared.IsErr()) return prepared;
    VfxOutputResourceSet outputs;
    prepared = m_impl->PrepareVfxOutputSet(outputs, candidateVfx, nullptr, &parsed.Value());
    if (prepared.IsErr()) {
        m_impl->CancelCandidateVfx(candidateVfx);
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_replace_failed"),
                         prepared.GetError().message, prepared.Code());
        return prepared;
    }

    m_impl->loadedVfxEmitter = parsed.Value();
    m_impl->hasLoadedVfxEmitter = true;
    m_impl->hasLoadedVfxEffect = false;
    m_impl->loadedVfxEffect = vfx::LoadedEffectAsset{};
    m_impl->CommitCandidateVfx(m_impl->activeWorldKey, candidateVfx, 0u, std::move(outputs));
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
    opts.builtinCanvas = true;
    // Compile logical resource keys. Only the prepared output set owns device handles.

    Result<vfx::LoadedEffectAsset> parsed = vfx::LoadEffectFromJson(effectJsonUtf8, m_impl->allocator, opts);
    if (parsed.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_effect_json_failed"),
                         parsed.GetError().message, parsed.GetError().code);
        return parsed.GetError();
    }

    const Vec2 vfxAnchor = m_impl->ResolveVfxAnchorForMeta(m_impl->meta);
    const uint64_t worldKey = m_impl->activeWorldKey != 0u ? m_impl->activeWorldKey : 1u;
    Result<uint32_t> spawned =
        m_impl->vfxSystem.PrepareSpawnEffect(parsed.Value().Compiled(), worldKey, vfx::Vec3(vfxAnchor.x, vfxAnchor.y, 0.0f));
    if (spawned.IsErr()) {
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Vfx"), StringView("rt.vfx_effect_spawn_failed"),
                         spawned.GetError().message, spawned.GetError().code);
        return spawned.GetError();
    }

    VfxOutputResourceSet outputs;
    auto candidateVfx = spawned.Value();
    auto prepared = m_impl->PrepareVfxOutputSet(outputs, candidateVfx, &parsed.Value(), nullptr);
    if (prepared.IsErr()) {
        m_impl->CancelCandidateVfx(candidateVfx);
        return prepared;
    }
    m_impl->loadedVfxEffect = std::move(parsed.Value());
    m_impl->hasLoadedVfxEffect = true;
    m_impl->hasLoadedVfxEmitter = false;
    m_impl->loadedVfxEmitter = vfx::LoadedEmitterAsset{};
    m_impl->CommitCandidateVfx(worldKey, candidateVfx, 0u, std::move(outputs));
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
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    DestroyRuntimeUiComponentSidecar(impl);
#endif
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

[[nodiscard]] Result<rhi::TextureHandle> CreateOffscreenBackingTexture(rhi::IDevice* device, AllocatorContext allocator,
                                                               uint32_t width, uint32_t height,
                                                               rhi::SubmissionToken& initialClear, rhi::TextureHandle reuse,
                                                               rhi::TextureHandle& unpublished) noexcept {
    initialClear = {};
    if (device == nullptr || device->IsLost() || width == 0u || height == 0u) {
        return MakeRuntimeError(ErrorCode::DeviceLost, "offscreen device unavailable", 118u);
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
    const auto created = reuse.IsValid() ? Result<rhi::TextureHandle>::Success(reuse) : device->CreateTexture(td);
    if (created.IsErr()) {
        return created.GetError();
    }
    const rhi::TextureHandle tex = created.Value();
    // The coordinator already tracks reused parents. A fresh one must
    // survive every early exit until either publication or RHI reclamation.
    if (!reuse.IsValid()) unpublished = tex;

    // Perform an initial clear render pass so RHI ground-truth subresource validity (TD-015)
    // is established before any <nova-view> Sample pass reads this RenderTexture.
    rhi::TextureViewDesc tvd{};
    tvd.label = StringView("nova.presentation.offscreen.init_view");
    Result<rhi::TextureViewHandle> viewRes = device->CreateTextureView(tex, tvd);
    if (viewRes.IsErr()) {
        (void)device->RetireOffscreenTexture(tex);
        return viewRes.GetError();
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
                initialClear = sub.Value();
                passStep = device->WaitIdle();
            }
        }
    } else {
        enc.Abort();
    }
    // This temporary attachment view belongs exclusively to the initial clear.
    // Transfer it with its parent if even the view deletion cannot be queued.
    if (passStep.IsOk()) passStep = device->DestroyTextureView(viewRes.Value());
    if (passStep.IsErr()) {
        (void)device->RetireOffscreenTexture(tex, viewRes.Value());
        return passStep.GetError();
    }
    return tex;
}

// ============================================================================
// TD-025 + TD-019: Canonical Shader Layout Digests, Validation Hook Adapters,
// and Auto-Managed Project Material Pipeline Runtime State (strictly zero-STL)
// ============================================================================

struct CompactJsonBuffer {
    Array<char> chars;
    explicit CompactJsonBuffer(AllocatorContext alloc) noexcept : chars(alloc) {}

    [[nodiscard]] bool Grow(size_t extra) noexcept {
        const size_t needed = chars.Size() + extra;
        if (needed <= chars.Capacity()) {
            return true;
        }
        size_t cap = chars.Capacity() > 0u ? chars.Capacity() : 256u;
        while (cap < needed) {
            if (cap > (SIZE_MAX / 2u)) {
                return false;
            }
            cap *= 2u;
        }
        return chars.Reserve(cap);
    }

    [[nodiscard]] bool Char(char c) noexcept { return Grow(1u) && chars.TryPushBack(c); }

    [[nodiscard]] bool Raw(StringView s) noexcept {
        if (s.IsEmpty()) {
            return true;
        }
        if (s.Data() == nullptr || !Grow(s.Size())) {
            return false;
        }
        for (size_t i = 0u; i < s.Size(); ++i) {
            if (!chars.TryPushBack(s.Data()[i])) {
                return false;
            }
        }
        return true;
    }

    [[nodiscard]] bool U32(uint32_t v) noexcept {
        char buf[16]{};
        const int n = snprintf(buf, sizeof(buf), "%u", static_cast<unsigned>(v));
        return n > 0 && Raw(StringView(buf, static_cast<size_t>(n)));
    }

    [[nodiscard]] bool Bool(bool v) noexcept { return Raw(v ? StringView("true") : StringView("false")); }

    [[nodiscard]] bool Str(StringView s) noexcept {
        if (!Char('"')) {
            return false;
        }
        for (size_t i = 0u; i < s.Size(); ++i) {
            const unsigned char c = static_cast<unsigned char>(s.Data()[i]);
            if (c == '"' || c == '\\') {
                if (!Char('\\') || !Char(static_cast<char>(c))) {
                    return false;
                }
            } else if (c < 0x20u) {
                char esc[8]{};
                const int n = snprintf(esc, sizeof(esc), "\\u%04x", static_cast<unsigned>(c));
                if (n <= 0 || !Raw(StringView(esc, static_cast<size_t>(n)))) {
                    return false;
                }
            } else {
                if (!Char(static_cast<char>(c))) {
                    return false;
                }
            }
        }
        return Char('"');
    }
};

[[nodiscard]] const char* ShaderScalarJsonName(shader::ReflectionScalar s) noexcept {
    switch (s) {
        case shader::ReflectionScalar::F32: return "f32";
        case shader::ReflectionScalar::I32: return "i32";
        case shader::ReflectionScalar::U32: return "u32";
    }
    return "";
}

[[nodiscard]] const char* ShaderResourceKindJsonName(shader::ReflectionResourceKind k) noexcept {
    switch (k) {
        case shader::ReflectionResourceKind::Buffer: return "buffer";
        case shader::ReflectionResourceKind::Texture: return "texture";
        case shader::ReflectionResourceKind::Sampler: return "sampler";
        case shader::ReflectionResourceKind::StorageBufferRead: return "storage_buffer_ro";
        case shader::ReflectionResourceKind::StorageBufferReadWrite: return "storage_buffer_rw";
        case shader::ReflectionResourceKind::StorageTextureRead: return "storage_texture_ro";
        case shader::ReflectionResourceKind::StorageTextureReadWrite: return "storage_texture_rw";
    }
    return "";
}

[[nodiscard]] presentation::LayoutDigest32 ShaderDigestToLayoutDigest(const shader::Digest32& src) noexcept {
    presentation::LayoutDigest32 out{};
    memcpy(out.bytes.Data(), src.bytes, 32u);
    return out;
}

[[nodiscard]] Result<presentation::LayoutDigest32> ComputeCanonicalMaterialLayoutSha256(
    AllocatorContext alloc, Span<const shader::ProgramResourceEntry> layout) noexcept {
    CompactJsonBuffer w(alloc);
    if (!w.Char('[')) {
        return Result<presentation::LayoutDigest32>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "materialLayout digest OOM", 131u));
    }
    for (size_t i = 0u; i < layout.Size(); ++i) {
        if (i > 0u && !w.Char(',')) {
            return Result<presentation::LayoutDigest32>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "materialLayout digest OOM", 131u));
        }
        const shader::ProgramResourceEntry& r = layout[i];
        if (!w.Char('[') || !w.U32(r.group) || !w.Char(',') || !w.U32(r.binding) || !w.Char(',') ||
            !w.Str(StringView(ShaderResourceKindJsonName(r.kind))) || !w.Char(',') || !w.U32(r.byteSize) ||
            !w.Char(',') || !w.Char('[')) {
            return Result<presentation::LayoutDigest32>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "materialLayout digest OOM", 131u));
        }
        for (size_t m = 0u; m < r.members.Size(); ++m) {
            if (m > 0u && !w.Char(',')) {
                return Result<presentation::LayoutDigest32>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "materialLayout digest OOM", 131u));
            }
            const shader::UboMemberReflection& mem = r.members[m];
            if (!w.Char('[') || !w.Str(mem.name.View()) || !w.Char(',') ||
                !w.Str(StringView(ShaderScalarJsonName(mem.scalar))) || !w.Char(',') || !w.U32(mem.rows) ||
                !w.Char(',') || !w.U32(mem.columns) || !w.Char(',') || !w.U32(mem.offset) || !w.Char(',') ||
                !w.U32(mem.size) || !w.Char(',') || !w.U32(mem.count) || !w.Char(',') || !w.U32(mem.arrayStride) ||
                !w.Char(',') || !w.U32(mem.matrixStride) || !w.Char(',') || !w.Bool(mem.rowMajor) || !w.Char(']')) {
                return Result<presentation::LayoutDigest32>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "materialLayout digest OOM", 131u));
            }
        }
        if (!w.Char(']') || !w.Char(',') || !w.U32(r.stageVisibility) || !w.Char(']')) {
            return Result<presentation::LayoutDigest32>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "materialLayout digest OOM", 131u));
        }
    }
    if (!w.Char(']')) {
        return Result<presentation::LayoutDigest32>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "materialLayout digest OOM", 131u));
    }
    const Span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(w.chars.Data()), w.chars.Size());
    return Result<presentation::LayoutDigest32>::Success(presentation::ComputeSha256(bytes));
}

[[nodiscard]] Result<presentation::LayoutDigest32> ComputeCanonicalVertexLayoutSha256(
    AllocatorContext alloc, const shader::PipelineRecordV2& pipe) noexcept {
    CompactJsonBuffer w(alloc);
    if (!w.Raw(StringView("{\"attributes\":["))) {
        return Result<presentation::LayoutDigest32>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "vertexLayout digest OOM", 132u));
    }
    for (size_t i = 0u; i < pipe.vertexAttributes.Size(); ++i) {
        if (i > 0u && !w.Char(',')) {
            return Result<presentation::LayoutDigest32>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "vertexLayout digest OOM", 132u));
        }
        const shader::PackageVertexAttribute& a = pipe.vertexAttributes[i];
        if (!w.Char('[') || !w.U32(a.location) || !w.Char(',') || !w.U32(a.bufferSlot) || !w.Char(',') ||
            !w.Str(StringView(shader::PackageVertexFormatName(a.format))) || !w.Char(',') || !w.U32(a.offset) ||
            !w.Char(']')) {
            return Result<presentation::LayoutDigest32>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "vertexLayout digest OOM", 132u));
        }
    }
    if (!w.Raw(StringView("],\"buffers\":["))) {
        return Result<presentation::LayoutDigest32>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "vertexLayout digest OOM", 132u));
    }
    for (size_t i = 0u; i < pipe.vertexBuffers.Size(); ++i) {
        if (i > 0u && !w.Char(',')) {
            return Result<presentation::LayoutDigest32>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "vertexLayout digest OOM", 132u));
        }
        const rhi::VertexBufferLayout& vb = pipe.vertexBuffers[i];
        if (!w.Char('[') || !w.U32(vb.slot) || !w.Char(',') || !w.U32(static_cast<uint32_t>(vb.stride)) ||
            !w.Char(',') || !w.Bool(vb.perInstance) || !w.Char(']')) {
            return Result<presentation::LayoutDigest32>::Failure(
                MakeRuntimeError(ErrorCode::OutOfMemory, "vertexLayout digest OOM", 132u));
        }
    }
    if (!w.Raw(StringView("]}"))) {
        return Result<presentation::LayoutDigest32>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "vertexLayout digest OOM", 132u));
    }
    const Span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(w.chars.Data()), w.chars.Size());
    return Result<presentation::LayoutDigest32>::Success(presentation::ComputeSha256(bytes));
}

[[nodiscard]] Result<void> ParseOptionalHexDigest(StringView hex, presentation::LayoutDigest32& out,
                                                  bool& outProvided, const char* label) noexcept {
    out = presentation::LayoutDigest32{};
    outProvided = false;
    if (hex.IsEmpty()) {
        return Result<void>::Success();
    }
    Result<presentation::LayoutDigest32> parsed = presentation::LayoutDigest32::ParseHex64(hex);
    if (parsed.IsErr()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, label, 133u));
    }
    if (parsed.Value().IsZero()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::IncompatibleContent, label, 133u));
    }
    out = parsed.Value();
    outProvided = true;
    return Result<void>::Success();
}

[[nodiscard]] render::BlendMode2D InferBlendModeFromPipeline(const shader::PipelineRecordV2& pipe) noexcept {
    if (pipe.colorTargets.IsEmpty()) {
        return render::BlendMode2D::Alpha;
    }
    const rhi::ColorTargetState& ct = pipe.colorTargets[0];
    if (!ct.blend.enabled) {
        return render::BlendMode2D::Opaque;
    }
    const rhi::BlendFactor sc = ct.blend.color.srcFactor;
    const rhi::BlendFactor dc = ct.blend.color.dstFactor;
    if (sc == rhi::BlendFactor::One && dc == rhi::BlendFactor::OneMinusSrcAlpha) {
        return render::BlendMode2D::PremultipliedAlpha;
    }
    if ((sc == rhi::BlendFactor::SrcAlpha || sc == rhi::BlendFactor::One) && dc == rhi::BlendFactor::One) {
        return render::BlendMode2D::Additive;
    }
    if (sc == rhi::BlendFactor::DstColor && dc == rhi::BlendFactor::OneMinusSrcAlpha) {
        return render::BlendMode2D::Multiply;
    }
    return render::BlendMode2D::Alpha;
}

[[nodiscard]] bool IsMeshPipelineRecord(const shader::PipelineRecordV2& pipe) noexcept {
    for (size_t i = 0u; i < pipe.vertexBuffers.Size(); ++i) {
        const rhi::VertexBufferLayout& vb = pipe.vertexBuffers[i];
        if (vb.slot == 0u && vb.stride == shader::kMeshVertexStrideBytes && !vb.perInstance) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] int CompareUtf8Views(StringView a, StringView b) noexcept {
    const size_t minLen = a.Size() < b.Size() ? a.Size() : b.Size();
    if (minLen > 0u && a.Data() != nullptr && b.Data() != nullptr) {
        const int cmp = memcmp(a.Data(), b.Data(), minLen);
        if (cmp != 0) {
            return cmp;
        }
    }
    if (a.Size() < b.Size()) {
        return -1;
    }
    if (a.Size() > b.Size()) {
        return 1;
    }
    return 0;
}

struct ValidationHookAdapterState {
    PresentationValidationCallbacks callbacks{};
    bool enableSpine = false;
};

[[nodiscard]] Result<void> InvokeSpineValidatorAdapter(void* rawCtx, uint16_t bodyVersion, asset::Bytes spn1Body,
                                                       asset::CatalogDiagnostic*) noexcept {
    const auto* st = static_cast<const ValidationHookAdapterState*>(rawCtx);
    if (st == nullptr || !st->enableSpine || st->callbacks.validateSpine == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "Spine validator unavailable", 134u));
    }
    return st->callbacks.validateSpine(st->callbacks.spineContext, bodyVersion, spn1Body);
}

[[nodiscard]] Result<void> InvokeMaterialValidatorAdapter(void* rawCtx, asset::CatalogKind, uint16_t bodyVersion,
                                                          asset::Bytes body, asset::CatalogDiagnostic*) noexcept {
    const auto* st = static_cast<const ValidationHookAdapterState*>(rawCtx);
    if (st == nullptr || st->callbacks.validateMaterial == nullptr) {
        return Result<void>::Success();
    }
    return st->callbacks.validateMaterial(st->callbacks.materialContext, bodyVersion, body);
}

[[nodiscard]] Result<void> InvokeMeshValidatorAdapter(void* rawCtx, asset::CatalogKind, uint16_t bodyVersion,
                                                      asset::Bytes body, asset::CatalogDiagnostic*) noexcept {
    const auto* st = static_cast<const ValidationHookAdapterState*>(rawCtx);
    if (st == nullptr || st->callbacks.validateMesh == nullptr) {
        return Result<void>::Success();
    }
    return st->callbacks.validateMesh(st->callbacks.meshContext, bodyVersion, body);
}

[[nodiscard]] Result<void> InvokeEffectValidatorAdapter(void* rawCtx, asset::CatalogKind, uint16_t bodyVersion,
                                                        asset::Bytes body, asset::CatalogDiagnostic*) noexcept {
    const auto* st = static_cast<const ValidationHookAdapterState*>(rawCtx);
    if (st == nullptr || st->callbacks.validateEffect == nullptr) {
        return Result<void>::Success();
    }
    return st->callbacks.validateEffect(st->callbacks.effectContext, bodyVersion, body);
}

[[nodiscard]] asset::CatalogValidationHooks BuildCatalogValidationHooks(ValidationHookAdapterState& adapter) noexcept {
    asset::CatalogValidationHooks hooks{};
    hooks.maxTextureDimension =
        adapter.callbacks.maxTextureDimension > 0u ? adapter.callbacks.maxTextureDimension : 4096u;
    if (adapter.enableSpine && adapter.callbacks.validateSpine != nullptr) {
        hooks.spineValidator.context = &adapter;
        hooks.spineValidator.validate = &InvokeSpineValidatorAdapter;
    }
    if (adapter.callbacks.validateMaterial != nullptr) {
        hooks.materialValidator.context = &adapter;
        hooks.materialValidator.validate = &InvokeMaterialValidatorAdapter;
    }
    if (adapter.callbacks.validateMesh != nullptr) {
        hooks.meshValidator.context = &adapter;
        hooks.meshValidator.validate = &InvokeMeshValidatorAdapter;
    }
    if (adapter.callbacks.validateEffect != nullptr) {
        hooks.effectValidator.context = &adapter;
        hooks.effectValidator.validate = &InvokeEffectValidatorAdapter;
    }
    return hooks;
}

} // namespace

namespace internal {

struct RetainedShaderBundle {
    String path;
    Array<uint8_t> bytes;

    explicit RetainedShaderBundle(AllocatorContext alloc) noexcept : path(alloc), bytes(alloc) {}
};

struct ManagedProjectMaterialSlot {
    uint32_t materialSlotId = 0u;
    uint32_t pipelineIndex = 0u;
    uint32_t slotCountK = 0u;
    bool isMesh = false;
    bool checkVertexLayout = false;
    render::BlendMode2D blendMode = render::BlendMode2D::Alpha;
    rhi::RenderPipelineHandle pipeline{};
    presentation::LayoutDigest32 vsLayoutSha256{};
    presentation::LayoutDigest32 fsLayoutSha256{};
    presentation::LayoutDigest32 materialLayoutSha256{};
    presentation::LayoutDigest32 mappingSha256{};
    presentation::LayoutDigest32 vertexLayoutSha256{};
    FixedArray<char, presentation::kMaxMaterialIdBytes> materialIdUtf8{};
    uint32_t materialIdLen = 0u;
    FixedArray<char, presentation::kMaxPassIdBytes> passIdUtf8{};
    uint32_t passIdLen = 0u;
    FixedArray<uint8_t, presentation::kMaxMaterialConstantBytes> constantBytes{};
    uint32_t constantByteCount = 0u;

    [[nodiscard]] StringView MaterialId() const noexcept { return StringView(materialIdUtf8.Data(), materialIdLen); }
    [[nodiscard]] StringView PassId() const noexcept { return StringView(passIdUtf8.Data(), passIdLen); }
    [[nodiscard]] Span<const uint8_t> Constants() const noexcept {
        return Span<const uint8_t>(constantBytes.Data(), constantByteCount);
    }
};

struct ProjectMaterialRuntimeState {
    AllocatorContext allocator{};
    shader::ShaderPackageManifest manifest;
    shader::ShaderLibrary shaderLibrary;
    shader::PackageLeaseToken lease{};
    render::PipelineCache pipelineCache{};
    Array<RetainedShaderBundle> retainedBundles;
    Array<ManagedProjectMaterialSlot> managedSlots;
    bool gpuReady = false;

    explicit ProjectMaterialRuntimeState(AllocatorContext alloc) noexcept
        : allocator(alloc), retainedBundles(alloc), managedSlots(alloc) {}

    void DestroyGpuResources(bool issueDestroyCalls) noexcept {
        if (pipelineCache.IsInitialized()) {
            if (issueDestroyCalls) {
                pipelineCache.DestroyAllPipelines();
            } else {
                pipelineCache.Clear();
            }
        }
        if (shaderLibrary.IsInitialized()) {
            if (lease.IsValid()) {
                (void)shaderLibrary.ReleasePackageLease(lease);
            }
            shaderLibrary.Shutdown();
        }
        lease = {};
        gpuReady = false;
        for (size_t i = 0u; i < managedSlots.Size(); ++i) {
            managedSlots.Data()[i].pipeline = rhi::RenderPipelineHandle{};
        }
    }
};

void DestroyProjectMaterialRuntimeState(ProjectMaterialRuntimeState*& state, bool releaseGpuResources) noexcept {
    if (state == nullptr) {
        return;
    }
    AllocatorContext alloc = state->allocator;
    state->DestroyGpuResources(releaseGpuResources);
    state->managedSlots.Reset();
    state->retainedBundles.Reset();
    state->manifest.Reset();
    state->~ProjectMaterialRuntimeState();
    if (alloc.IsValid()) {
        (void)alloc.DeallocateRaw(state, sizeof(ProjectMaterialRuntimeState), alignof(ProjectMaterialRuntimeState));
    }
    state = nullptr;
}

LivePresentationRuntime::~LivePresentationRuntime() noexcept {
    if (bundle) {
        DestroyProjectMaterialRuntimeState(bundle->projectMaterialState, false);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (bundle->novaViewRegistered) {
            ui_presentation::UnregisterNovaViewRmlUiElementScope();
            bundle->novaViewRegistered = false;
        }
#endif
        bundle->tweenEngine.Reset();
        bundle->assemblySession.Shutdown();
        bundle->catalogMount.Reset();
        bundle.Reset();
    }
    hostRegistered = false;
}

} // namespace internal

namespace {

[[nodiscard]] Result<void> BuildProjectMaterialGpuPipelines(Runtime2DAppImpl& impl, rhi::IDevice* targetDevice,
                                                            internal::ProjectMaterialRuntimeState& st) noexcept {
    if (targetDevice == nullptr || targetDevice->IsLost()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device unavailable for project material pipelines", 135u));
    }
    const rhi::BackendType devBackend = targetDevice->GetBackendType();
    const rhi::BackendType pkgBackend = st.manifest.Profile().nvshBackend;
    if (devBackend != rhi::BackendType::Null && devBackend != pkgBackend) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::IncompatibleContent, "project shader package backend disagrees with active RHI device", 135u));
    }

    st.DestroyGpuResources(false);

    shader::ShaderLibraryConfig libCfg{};
    libCfg.targetBackend = pkgBackend;
    libCfg.graphicsProfile = st.manifest.Profile().graphicsProfile;
    libCfg.missingPolicy = shader::MissingVariantPolicy::StrictFail;
    libCfg.verifyPayloadDigestOnLoad = true;
    libCfg.diskCacheIdentity =
        shader::DeviceDiskCacheIdentity(*targetDevice, pkgBackend, StringView(impl.buildIdStorage));

    Result<void> step = st.shaderLibrary.Initialize(st.allocator, *targetDevice, libCfg);
    if (step.IsErr()) {
        return step;
    }

    Array<shader::NamedBundleBytes> bundleViews(st.allocator);
    if (!bundleViews.Reserve(st.retainedBundles.Size())) {
        st.DestroyGpuResources(true);
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "shader bundle views OOM", 136u));
    }
    for (size_t i = 0u; i < st.retainedBundles.Size(); ++i) {
        const auto& rb = st.retainedBundles.Data()[i];
        (void)bundleViews.TryPushBack(shader::NamedBundleBytes{rb.path.View(), rb.bytes.AsSpan()});
    }

    shader::ShaderPackageDiagnostic pkgDiag{};
    Result<shader::MountReport> mounted =
        st.shaderLibrary.MountPackageV2(st.manifest, bundleViews.AsSpan(), &st.lease, &pkgDiag);
    if (mounted.IsErr()) {
        st.DestroyGpuResources(true);
        return mounted.GetError();
    }

    step = st.pipelineCache.Initialize(st.allocator, *targetDevice);
    if (step.IsErr()) {
        st.DestroyGpuResources(true);
        return step;
    }
    st.pipelineCache.SetLeaseValidator(
        {&st.shaderLibrary, [](void* ctx, render::PipelineLeaseTag tag, rhi::u32 epoch) noexcept {
             return static_cast<shader::ShaderLibrary*>(ctx)->Leases().IsLive({tag.id, tag.generation}, epoch);
         }});

    const rhi::PipelineLayoutHandle quadLayout = impl.RendererQuadPipelineLayout();
    const rhi::PipelineLayoutHandle meshLayout = impl.RendererMeshPipelineLayout();
    if (!quadLayout.IsValid() || !meshLayout.IsValid()) {
        st.DestroyGpuResources(true);
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "renderer pipeline layouts unavailable", 137u));
    }

    const render::PipelineLeaseTag leaseTag{st.lease.id, st.lease.generation};
    for (size_t i = 0u; i < st.managedSlots.Size(); ++i) {
        internal::ManagedProjectMaterialSlot& slot = st.managedSlots.Data()[i];
        const shader::PipelineRecordV2* pipe = st.manifest.Pipeline(slot.pipelineIndex);
        if (pipe == nullptr) {
            st.DestroyGpuResources(true);
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, "project pipeline index invalid", 138u));
        }
        const shader::ProgramRecordV2* prog = st.manifest.Program(pipe->programIndex);
        if (prog == nullptr) {
            st.DestroyGpuResources(true);
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, "project program index invalid", 138u));
        }
        const shader::StageRecordV2* vs = st.manifest.Stage(prog->vsIndex);
        const shader::StageRecordV2* fs = st.manifest.Stage(prog->fsIndex);
        if (vs == nullptr || fs == nullptr) {
            st.DestroyGpuResources(true);
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, "project shader stage index invalid", 138u));
        }

        Result<shader::AcquiredShader> vsAcq =
            st.shaderLibrary.AcquireVariant(vs->variantKey.View(), rhi::ShaderStage::Vertex);
        if (vsAcq.IsErr()) {
            st.DestroyGpuResources(true);
            return vsAcq.GetError();
        }
        Result<shader::AcquiredShader> fsAcq =
            st.shaderLibrary.AcquireVariant(fs->variantKey.View(), rhi::ShaderStage::Fragment);
        if (fsAcq.IsErr()) {
            st.DestroyGpuResources(true);
            return fsAcq.GetError();
        }

        shader::PreparedPipelineProgramDesc prepared{};
        Result<void> descRes = st.manifest.BuildRhiPipelineProgramDesc(st.allocator, slot.pipelineIndex, prepared, &pkgDiag);
        if (descRes.IsErr()) {
            st.DestroyGpuResources(true);
            return descRes;
        }
        // Real GPU backends enforce strict targetBackend == deviceBackend; host NullDevice tests
        // validate real WebGL2/GLES3/Vulkan/Metal packages against NullDevice while keeping all
        // PipelineLayout, binding, vertex layout, and mappingDigest checks active.
        if (targetDevice->GetCaps().backend == rhi::BackendType::Null) {
            prepared.programDesc.targetBackend = rhi::BackendType::Null;
        }

        rhi::RenderPipelineDesc rpDesc{};
        rpDesc.label = slot.MaterialId();
        rpDesc.layout = slot.isMesh ? meshLayout : quadLayout;
        rpDesc.vertexShader = vsAcq.Value().handle;
        rpDesc.fragmentShader = fsAcq.Value().handle;
        rpDesc.vertexLayout.buffers =
            Span<const rhi::VertexBufferLayout>(pipe->vertexBuffers.Data(), pipe->vertexBuffers.Size());
        rpDesc.vertexLayout.attributes =
            Span<const rhi::VertexAttribute>(prepared.vertexAttributes.Data(), prepared.vertexAttributes.Size());
        rpDesc.primitive = pipe->primitive;
        rpDesc.depthStencil = pipe->depthStencil;
        rpDesc.colorTargets = Span<const rhi::ColorTargetState>(pipe->colorTargets.Data(), pipe->colorTargets.Size());
        rpDesc.sampleCount = pipe->sampleCount;
        rpDesc.programDesc = &prepared.programDesc;

        Result<render::PipelineAcquireResult> psoRes =
            st.pipelineCache.GetOrCreateEx(render::ShaderDomain::Canvas2D, rpDesc, leaseTag);
        if (psoRes.IsErr()) {
            st.DestroyGpuResources(true);
            return psoRes.GetError();
        }
        slot.pipeline = psoRes.Value().handle;
    }

    st.gpuReady = true;
    return Result<void>::Success();
}

bool IsProjectMaterialSlot(const internal::LivePresentationBundle& b, uint32_t id) noexcept {
    if (b.projectMaterialState) {
        for (const auto& slot : b.projectMaterialState->managedSlots.AsSpan()) {
            if (slot.materialSlotId == id) return true;
        }
    }
    return false;
}

[[nodiscard]] Result<internal::ProjectMaterialRuntimeState*> StageCandidateProjectMaterials(
    const internal::LivePresentationBundle& activeBundle, presentation::MaterialPipelineRegistry& registry,
    Runtime2DAppImpl& impl, Span<const uint8_t> shaderManifestV2Bytes, Span<const uint8_t> singleShaderBundleBytes,
    Span<const PresentationNamedShaderBundle> shaderBundles, Span<const ProjectMaterialMountSpec> explicitMaterials,
    bool autoDiscoverAll, StringView activeSceneId) noexcept {
    if (impl.deviceLost || impl.device == nullptr || impl.device->IsLost() || impl.renderer.IsDeviceLost()) {
        return Result<internal::ProjectMaterialRuntimeState*>::Failure(
            MakeRuntimeError(ErrorCode::DeviceLost, "device lost during project material staging", 140u));
    }
    if (shaderManifestV2Bytes.Data() == nullptr || shaderManifestV2Bytes.IsEmpty() ||
        shaderManifestV2Bytes.Size() > shader::kMaxShaderPackageBytes) {
        return Result<internal::ProjectMaterialRuntimeState*>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid shaderManifestV2 bytes", 140u));
    }

    if (!singleShaderBundleBytes.IsEmpty() && !shaderBundles.IsEmpty()) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "ambiguous project shader bundle inputs", 141u);
    }
    void* raw = impl.renderAllocator.AllocateRaw(sizeof(internal::ProjectMaterialRuntimeState),
                                                 alignof(internal::ProjectMaterialRuntimeState));
    if (raw == nullptr) {
        return Result<internal::ProjectMaterialRuntimeState*>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "ProjectMaterialRuntimeState alloc failed", 140u));
    }
    auto* candidate = new (raw) internal::ProjectMaterialRuntimeState(impl.renderAllocator);
    auto failCandidate = [&](Error err) noexcept -> Result<internal::ProjectMaterialRuntimeState*> {
        internal::DestroyProjectMaterialRuntimeState(candidate, true);
        return Result<internal::ProjectMaterialRuntimeState*>::Failure(err);
    };

    shader::ShaderPackageDiagnostic pkgDiag{};
    const StringView jsonView(reinterpret_cast<const char*>(shaderManifestV2Bytes.Data()), shaderManifestV2Bytes.Size());
    Result<void> parsed = candidate->manifest.LoadFromCanonicalJson(impl.renderAllocator, jsonView, &pkgDiag);
    if (parsed.IsErr()) {
        return failCandidate(parsed.GetError());
    }

    // Retain validated NVSH bundle bytes for mount and automatic RebindDevice recovery.
    if (!shaderBundles.IsEmpty()) {
        if (shaderBundles.Data() == nullptr || !candidate->retainedBundles.Reserve(shaderBundles.Size())) {
            return failCandidate(MakeRuntimeError(ErrorCode::OutOfMemory, "shaderBundles reserve failed", 141u));
        }
        for (size_t i = 0u; i < shaderBundles.Size(); ++i) {
            const PresentationNamedShaderBundle& nb = shaderBundles[i];
            if (nb.bundlePath.IsEmpty() || nb.bytes.Data() == nullptr || nb.bytes.IsEmpty() ||
                nb.bytes.Size() > shader::kMaxBundleBytes) {
                return failCandidate(
                    MakeRuntimeError(ErrorCode::InvalidArgument, "invalid named NVSH shader bundle", 141u));
            }
            for (const auto& prior : candidate->retainedBundles.AsSpan()) {
                if (prior.path.View() == nb.bundlePath) {
                    return failCandidate(MakeRuntimeError(ErrorCode::DuplicateKey, "duplicate NVSH bundle path", 141u));
                }
            }
            internal::RetainedShaderBundle rec(impl.renderAllocator);
            if (!rec.path.TryAssign(nb.bundlePath) || !rec.bytes.Reserve(nb.bytes.Size())) {
                return failCandidate(MakeRuntimeError(ErrorCode::OutOfMemory, "shader bundle copy OOM", 141u));
            }
            for (size_t b = 0u; b < nb.bytes.Size(); ++b) {
                (void)rec.bytes.TryPushBack(nb.bytes[b]);
            }
            if (!candidate->retainedBundles.TryPushBack(std::move(rec))) {
                return failCandidate(MakeRuntimeError(ErrorCode::OutOfMemory, "shader bundle push OOM", 141u));
            }
        }
    } else if (!singleShaderBundleBytes.IsEmpty() && singleShaderBundleBytes.Data() != nullptr) {
        if (singleShaderBundleBytes.Size() > shader::kMaxBundleBytes || candidate->manifest.StageCount() == 0u) {
            return failCandidate(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid single NVSH bundle", 141u));
        }
        const StringView firstPath = candidate->manifest.Stage(0u)->bundlePath.View();
        for (size_t s = 1u; s < candidate->manifest.StageCount(); ++s) {
            if (candidate->manifest.Stage(s)->bundlePath.View() != firstPath) {
                return failCandidate(MakeRuntimeError(
                    ErrorCode::MissingDependency,
                    "manifest references multiple NVSH bundle paths; supply shaderBundles explicitly", 141u));
            }
        }
        if (!candidate->retainedBundles.Reserve(1u)) {
            return failCandidate(MakeRuntimeError(ErrorCode::OutOfMemory, "shader bundle reserve OOM", 141u));
        }
        internal::RetainedShaderBundle rec(impl.renderAllocator);
        if (!rec.path.TryAssign(firstPath) || !rec.bytes.Reserve(singleShaderBundleBytes.Size())) {
            return failCandidate(MakeRuntimeError(ErrorCode::OutOfMemory, "shader bundle copy OOM", 141u));
        }
        for (size_t b = 0u; b < singleShaderBundleBytes.Size(); ++b) {
            (void)rec.bytes.TryPushBack(singleShaderBundleBytes[b]);
        }
        (void)candidate->retainedBundles.TryPushBack(std::move(rec));
    } else {
        return failCandidate(
            MakeRuntimeError(ErrorCode::InvalidArgument, "missing NVSH shader bundle bytes for project materials", 141u));
    }

    const rhi::Limits deviceLimits = impl.device->GetLimits();

    auto populateSlotFromUse = [&](uint32_t assignedSlotId, const shader::PipelineUseV2& use,
                                   const ProjectMaterialMountSpec* spec) noexcept -> Result<void> {
        if (assignedSlotId == 0u) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "materialSlotId 0 is reserved for built-in material", 142u));
        }
        for (size_t k = 0u; k < candidate->managedSlots.Size(); ++k) {
            if (candidate->managedSlots.Data()[k].materialSlotId == assignedSlotId) {
                return Result<void>::Failure(MakeRuntimeError(
                    ErrorCode::DuplicateKey, "duplicate materialSlotId in project material set", assignedSlotId));
            }
        }
        if (candidate->managedSlots.Size() >= presentation::kDefaultMaterialPipelineSlots) {
            return Result<void>::Failure(MakeRuntimeError(
                ErrorCode::OutOfCapacity, "project material count exceeds MaterialPipelineRegistry capacity", 142u));
        }
        const StringView matId = use.materialId.View();
        const StringView passId = use.passId.View();
        if (matId.IsEmpty() || matId.Size() >= presentation::kMaxMaterialIdBytes ||
            matId.StartsWith(StringView("Runtime2D."))) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, "invalid project materialId", 142u));
        }
        if (passId.IsEmpty() || passId.Size() >= presentation::kMaxPassIdBytes) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::IncompatibleContent, "invalid project passId", 142u));
        }

        Result<void> contractOk = shader::ValidateUnifiedGraphicsPipeline(candidate->manifest, use.pipelineIndex);
        if (contractOk.IsErr()) {
            return contractOk;
        }
        const shader::PipelineRecordV2* pipe = candidate->manifest.Pipeline(use.pipelineIndex);
        const shader::ProgramRecordV2* prog = pipe != nullptr ? candidate->manifest.Program(pipe->programIndex) : nullptr;
        const shader::StageRecordV2* vs = prog != nullptr ? candidate->manifest.Stage(prog->vsIndex) : nullptr;
        const shader::StageRecordV2* fs = prog != nullptr ? candidate->manifest.Stage(prog->fsIndex) : nullptr;
        if (pipe == nullptr || prog == nullptr || vs == nullptr || fs == nullptr) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, "broken project shader pipeline reference", 143u));
        }

        const presentation::LayoutDigest32 actualVs = ShaderDigestToLayoutDigest(vs->layoutSha256);
        const presentation::LayoutDigest32 actualFs = ShaderDigestToLayoutDigest(fs->layoutSha256);
        const presentation::LayoutDigest32 actualMapping = ShaderDigestToLayoutDigest(prog->mappingSha256);
        Result<presentation::LayoutDigest32> actualMatRes = ComputeCanonicalMaterialLayoutSha256(
            impl.allocator, Span<const shader::ProgramResourceEntry>(prog->materialLayout.Data(), prog->materialLayout.Size()));
        if (actualMatRes.IsErr()) {
            return actualMatRes.GetError();
        }
        Result<presentation::LayoutDigest32> actualVertRes = ComputeCanonicalVertexLayoutSha256(impl.allocator, *pipe);
        if (actualVertRes.IsErr()) {
            return actualVertRes.GetError();
        }
        const presentation::LayoutDigest32 actualMat = actualMatRes.Value();
        const presentation::LayoutDigest32 actualVert = actualVertRes.Value();

        if (actualVs.IsZero() || actualFs.IsZero() || actualMat.IsZero()) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, "zero shader layout digest in project package", 143u));
        }

        bool checkVert = false;
        if (spec != nullptr) {
            if (spec->constantBytes.Size() > presentation::kMaxMaterialConstantBytes ||
                (spec->constantBytes.Size() > 0u && spec->constantBytes.Data() == nullptr)) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfCapacity, "invalid project material constantBytes", 143u));
            }
            presentation::LayoutDigest32 expVs{};
            presentation::LayoutDigest32 expFs{};
            presentation::LayoutDigest32 expMat{};
            presentation::LayoutDigest32 expMap{};
            presentation::LayoutDigest32 expVert{};
            bool hasVs = false, hasFs = false, hasMat = false, hasMap = false, hasVert = false;
            Result<void> p = ParseOptionalHexDigest(spec->expectedVsLayoutSha256Hex, expVs, hasVs, "invalid expectedVsLayoutSha256Hex");
            if (p.IsOk()) p = ParseOptionalHexDigest(spec->expectedFsLayoutSha256Hex, expFs, hasFs, "invalid expectedFsLayoutSha256Hex");
            if (p.IsOk()) p = ParseOptionalHexDigest(spec->expectedMaterialLayoutSha256Hex, expMat, hasMat, "invalid expectedMaterialLayoutSha256Hex");
            if (p.IsOk()) p = ParseOptionalHexDigest(spec->expectedMappingSha256Hex, expMap, hasMap, "invalid expectedMappingSha256Hex");
            if (p.IsOk()) p = ParseOptionalHexDigest(spec->expectedVertexLayoutSha256Hex, expVert, hasVert, "invalid expectedVertexLayoutSha256Hex");
            if (p.IsErr()) {
                return p;
            }
            if ((hasVs && expVs != actualVs) || (hasFs && expFs != actualFs) || (hasMat && expMat != actualMat) ||
                (hasMap && expMap != actualMapping) || (hasVert && expVert != actualVert)) {
                return Result<void>::Failure(MakeRuntimeError(
                    ErrorCode::IncompatibleContent, "project material shader layout digest mismatch", assignedSlotId));
            }
            checkVert = hasVert;
        }

        internal::ManagedProjectMaterialSlot slot{};
        slot.materialSlotId = assignedSlotId;
        slot.pipelineIndex = use.pipelineIndex;
        slot.slotCountK = use.slotCountK;
        slot.isMesh = IsMeshPipelineRecord(*pipe);
        slot.checkVertexLayout = checkVert;
        slot.blendMode = InferBlendModeFromPipeline(*pipe);
        slot.vsLayoutSha256 = actualVs;
        slot.fsLayoutSha256 = actualFs;
        slot.materialLayoutSha256 = actualMat;
        slot.mappingSha256 = actualMapping;
        slot.vertexLayoutSha256 = actualVert;
        slot.materialIdLen = static_cast<uint32_t>(matId.Size());
        memcpy(slot.materialIdUtf8.Data(), matId.Data(), matId.Size());
        slot.materialIdUtf8[matId.Size()] = '\0';
        slot.passIdLen = static_cast<uint32_t>(passId.Size());
        memcpy(slot.passIdUtf8.Data(), passId.Data(), passId.Size());
        slot.passIdUtf8[passId.Size()] = '\0';
        if (spec != nullptr && !spec->constantBytes.IsEmpty()) {
            slot.constantByteCount = static_cast<uint32_t>(spec->constantBytes.Size());
            memcpy(slot.constantBytes.Data(), spec->constantBytes.Data(), slot.constantByteCount);
        }
        if (!candidate->managedSlots.TryPushBack(slot)) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "managedSlots push OOM", 144u));
        }
        return Result<void>::Success();
    };

    if (!explicitMaterials.IsEmpty()) {
        if (explicitMaterials.Data() == nullptr) {
            return failCandidate(
                MakeRuntimeError(ErrorCode::InvalidArgument, "null explicitMaterials pointer", 142u));
        }
        if (explicitMaterials.Size() > presentation::kDefaultMaterialPipelineSlots) {
            return failCandidate(MakeRuntimeError(
                ErrorCode::OutOfCapacity, "explicit project materials exceed registry slot limit", 142u));
        }
        if (!candidate->managedSlots.Reserve(explicitMaterials.Size())) {
            return failCandidate(MakeRuntimeError(ErrorCode::OutOfMemory, "managedSlots reserve OOM", 142u));
        }

        auto isExplicitlyClaimed = [&](uint32_t slotId) noexcept -> bool {
            for (size_t i = 0u; i < explicitMaterials.Size(); ++i) {
                if (explicitMaterials[i].materialSlotId == slotId) {
                    return true;
                }
            }
            return false;
        };
        uint32_t nextAutoSlot = 1u;

        for (size_t i = 0u; i < explicitMaterials.Size(); ++i) {
            const ProjectMaterialMountSpec& spec = explicitMaterials[i];
            if (spec.materialId.IsEmpty() || spec.passId.IsEmpty()) {
                return failCandidate(
                    MakeRuntimeError(ErrorCode::InvalidArgument, "empty materialId or passId in mount spec", 142u));
            }
            if (spec.materialId.StartsWith(StringView("Runtime2D."))) {
                return failCandidate(MakeRuntimeError(
                    ErrorCode::IncompatibleContent, "project materialId cannot use Runtime2D. prefix", 142u));
            }
            uint32_t slotId = spec.materialSlotId;
            if (slotId == 0u) {
                while (isExplicitlyClaimed(nextAutoSlot)) {
                    ++nextAutoSlot;
                }
                slotId = nextAutoSlot++;
            }

            const shader::PipelineUseV2* chosenUse = nullptr;
            const StringView effectiveScene = !spec.sceneId.IsEmpty() ? spec.sceneId : activeSceneId;
            if (spec.slotCountK != 0u) {
                chosenUse = candidate->manifest.FindUse(shader::PipelineUseSource::Project, spec.materialId, spec.passId,
                                                        shader::ShaderSurfaceKind::Direct, spec.slotCountK,
                                                        effectiveScene);
            } else {
                Array<uint32_t> legal(impl.allocator);
                shader::ShaderPackageDiagnostic selDiag{};
                Result<size_t> selRes = candidate->manifest.SelectLegalCandidatesForUse(
                    impl.allocator, shader::PipelineUseSource::Project, spec.materialId, spec.passId, effectiveScene,
                    shader::ShaderSurfaceKind::Direct, deviceLimits, legal, &selDiag);
                if (selRes.IsOk() && !legal.IsEmpty()) {
                    chosenUse = candidate->manifest.Use(legal[0]);
                }
            }
            if (chosenUse == nullptr) {
                return failCandidate(
                    MakeRuntimeError(ErrorCode::NotFound, "missing project material shader pass in package", slotId));
            }
            Result<void> addRes = populateSlotFromUse(slotId, *chosenUse, &spec);
            if (addRes.IsErr()) {
                return failCandidate(addRes.GetError());
            }
        }
    } else if (autoDiscoverAll) {
        Array<uint32_t> projectUses(impl.allocator);
        Result<size_t> collected = candidate->manifest.CollectProjectUses(impl.allocator, activeSceneId, projectUses);
        if (collected.IsErr()) {
            return failCandidate(collected.GetError());
        }
        // Filter Direct orientation and sort canonically by (materialId, passId, slotCountK desc, pipelineKey asc).
        Array<uint32_t> directUses(impl.allocator);
        if (!projectUses.IsEmpty() && !directUses.Reserve(projectUses.Size())) {
            return failCandidate(MakeRuntimeError(ErrorCode::OutOfMemory, "directUses reserve OOM", 143u));
        }
        for (size_t i = 0u; i < projectUses.Size(); ++i) {
            const shader::PipelineUseV2* u = candidate->manifest.Use(projectUses[i]);
            if (u == nullptr) {
                continue;
            }
            const shader::PipelineRecordV2* pipe = candidate->manifest.Pipeline(u->pipelineIndex);
            const shader::ProgramRecordV2* prog =
                pipe != nullptr ? candidate->manifest.Program(pipe->programIndex) : nullptr;
            const shader::StageRecordV2* vs = prog != nullptr ? candidate->manifest.Stage(prog->vsIndex) : nullptr;
            if (vs != nullptr && vs->outputOrientation == shader::ShaderSurfaceKind::Direct) {
                (void)directUses.TryPushBack(projectUses[i]);
            }
        }
        // Deterministic insertion sort matching prewarm_v2.py canonical order (highest slotCountK first per pair).
        for (size_t i = 1u; i < directUses.Size(); ++i) {
            const uint32_t keyIdx = directUses.Data()[i];
            const shader::PipelineUseV2* ku = candidate->manifest.Use(keyIdx);
            size_t j = i;
            while (j > 0u) {
                const shader::PipelineUseV2* pu = candidate->manifest.Use(directUses.Data()[j - 1u]);
                int cmp = CompareUtf8Views(pu->materialId.View(), ku->materialId.View());
                if (cmp == 0) cmp = CompareUtf8Views(pu->passId.View(), ku->passId.View());
                if (cmp == 0) cmp = CompareUtf8Views(pu->sceneId.View(), ku->sceneId.View());
                if (cmp == 0 && pu->slotCountK != ku->slotCountK) {
                    cmp = pu->slotCountK < ku->slotCountK ? 1 : -1;
                }
                if (cmp == 0) cmp = CompareUtf8Views(pu->pipelineKey.View(), ku->pipelineKey.View());
                if (cmp <= 0) {
                    break;
                }
                directUses.Data()[j] = directUses.Data()[j - 1u];
                --j;
            }
            directUses.Data()[j] = keyIdx;
        }

        // Deduplicate by (materialId, passId), selecting highest legal slotCountK for active device limits.
        Array<uint32_t> uniqueSelected(impl.allocator);
        if (!directUses.IsEmpty() && !uniqueSelected.Reserve(directUses.Size())) {
            return failCandidate(MakeRuntimeError(ErrorCode::OutOfMemory, "uniqueSelected reserve OOM", 143u));
        }
        for (size_t i = 0u; i < directUses.Size(); ++i) {
            const shader::PipelineUseV2* u = candidate->manifest.Use(directUses[i]);
            bool seenPair = false;
            for (size_t s = 0u; s < uniqueSelected.Size(); ++s) {
                const shader::PipelineUseV2* prev = candidate->manifest.Use(uniqueSelected[s]);
                if (prev->materialId.View() == u->materialId.View() && prev->passId.View() == u->passId.View()) {
                    seenPair = true;
                    break;
                }
            }
            if (seenPair) {
                continue;
            }
            Array<uint32_t> legal(impl.allocator);
            shader::ShaderPackageDiagnostic selDiag{};
            Result<size_t> selRes = candidate->manifest.SelectLegalCandidatesForUse(
                impl.allocator, shader::PipelineUseSource::Project, u->materialId.View(), u->passId.View(),
                activeSceneId, shader::ShaderSurfaceKind::Direct, deviceLimits, legal, &selDiag);
            if (selRes.IsErr() || legal.IsEmpty()) {
                return failCandidate(MakeRuntimeError(
                    ErrorCode::IncompatibleContent, "no legal project material candidate for device limits", 143u));
            }
            (void)uniqueSelected.TryPushBack(legal[0]);
        }

        if (uniqueSelected.Size() > presentation::kDefaultMaterialPipelineSlots) {
            return failCandidate(MakeRuntimeError(
                ErrorCode::OutOfCapacity, "discovered project materials exceed registry slot capacity", 143u));
        }
        if (!uniqueSelected.IsEmpty() && !candidate->managedSlots.Reserve(uniqueSelected.Size())) {
            return failCandidate(MakeRuntimeError(ErrorCode::OutOfMemory, "managedSlots reserve OOM", 143u));
        }
        for (size_t i = 0u; i < uniqueSelected.Size(); ++i) {
            const shader::PipelineUseV2* u = candidate->manifest.Use(uniqueSelected[i]);
            Result<void> addRes = populateSlotFromUse(static_cast<uint32_t>(i + 1u), *u, nullptr);
            if (addRes.IsErr()) {
                return failCandidate(addRes.GetError());
            }
        }
    }

    // Create real GPU pipelines for every staged project material slot BEFORE activation.
    if (!candidate->managedSlots.IsEmpty()) {
        Result<void> gpuRes = BuildProjectMaterialGpuPipelines(impl, impl.device, *candidate);
        if (gpuRes.IsErr()) {
            return failCandidate(gpuRes.GetError());
        }
    }

    // Candidate GPU pipelines exist. All fallible index changes must finish
    // before the catalog or any old pipeline is published or retired.
    auto copied = registry.StageFrom(activeBundle.materialRegistry);
    if (!copied) return failCandidate(copied.GetError());
    if (activeBundle.projectMaterialState) {
        for (const auto& old : activeBundle.projectMaterialState->managedSlots.AsSpan()) {
            auto removed = registry.Unregister(old.materialSlotId);
            if (!removed) return failCandidate(removed.GetError());
        }
    }
    const uint32_t devGen = impl.renderer.DeviceGeneration();
    const uint32_t devEpoch = impl.device != nullptr ? static_cast<uint32_t>(impl.device->GetEpoch()) : 0u;
    for (size_t i = 0u; i < candidate->managedSlots.Size(); ++i) {
        const internal::ManagedProjectMaterialSlot& s = candidate->managedSlots.Data()[i];
        presentation::MaterialPipelineDesc desc{};
        desc.materialSlotId = s.materialSlotId;
        desc.deviceGeneration = devGen;
        desc.deviceEpoch = devEpoch;
        desc.pipeline = s.pipeline;
        desc.blendMode = s.blendMode;
        desc.isMesh = s.isMesh;
        desc.vsLayoutSha256 = s.vsLayoutSha256;
        desc.fsLayoutSha256 = s.fsLayoutSha256;
        desc.materialLayoutSha256 = s.materialLayoutSha256;
        desc.vertexLayoutSha256 = s.vertexLayoutSha256;
        desc.materialId = s.MaterialId();
        desc.passId = s.PassId();
        desc.constantBytes = s.Constants();

        presentation::ExpectedMaterialLayout expected{};
        expected.vsLayoutSha256 = s.vsLayoutSha256;
        expected.fsLayoutSha256 = s.fsLayoutSha256;
        expected.materialLayoutSha256 = s.materialLayoutSha256;
        expected.vertexLayoutSha256 = s.vertexLayoutSha256;
        expected.checkVertexLayout = s.checkVertexLayout;
        if (registry.Find(desc.materialSlotId)) {
            return failCandidate(MakeRuntimeError(
                ErrorCode::DuplicateKey, "slot owned by manual material", desc.materialSlotId));
        }
        auto inserted = registry.RegisterOrUpdate(desc, &expected);
        if (!inserted) return failCandidate(inserted.GetError());
    }
    return Result<internal::ProjectMaterialRuntimeState*>::Success(candidate);
}

void CommitCandidateProjectMaterials(Runtime2DAppImpl& impl, internal::LivePresentationBundle& b,
                                     internal::ProjectMaterialRuntimeState*& candidate,
                                     presentation::MaterialPipelineRegistry&& registry) noexcept {
    auto* retired = b.projectMaterialState;
    b.materialRegistry.CommitStaged(std::move(registry));
    b.autoManagedMaterialCount = static_cast<uint32_t>(candidate->managedSlots.Size());
    b.projectMaterialState = candidate;
    candidate = nullptr;
    internal::DestroyProjectMaterialRuntimeState(retired, impl.device != nullptr && !impl.device->IsLost());
}

} // namespace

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
    if (livePresentation.hostRegistered && !presentation::SetAppLifecycleCallbacks(key, cbs)) {
        UnregisterPresentationHost();
    }
}

void Runtime2DAppImpl::UnregisterPresentationHost() noexcept {
    UnregisterLivePresentationByImpl(this);
    livePresentation.hostRegistered = false;
}

Result<void> Runtime2DAppImpl::PreparePresentationWorld(
    WorldKey worldKey, scene::ComponentRegistry& registry, Unique<scene::PresentationScene>& sceneOut,
    Unique<tween::TweenEngine>& tweensOut) noexcept {
    constexpr uint32_t limit = internal::LivePresentationBundle::kMaxPresentationEntities;
    const uint32_t presSceneCap = sceneEntityCapacity > 0u && sceneEntityCapacity <= limit ? sceneEntityCapacity : limit;
    sceneOut = MakeUnique<scene::PresentationScene>(
        allocator, worldKey, presSceneCap, registry, allocator);
    if (!sceneOut) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "failed to allocate PresentationScene", 103u));
    }
    Result<void> r = sceneOut->Initialize(256u);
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
    tweensOut = MakeUnique<tween::TweenEngine>(allocator);
    if (!tweensOut) {
        return MakeRuntimeError(ErrorCode::OutOfMemory, "failed to allocate TweenEngine", 103u);
    }
    return tweensOut->Initialize(twCfg, allocator);
}

void Runtime2DAppImpl::CommitPresentationWorldNoFail(CandidateWorldTransition& trans) noexcept {
    if (!trans.nextPresentation) return;
    auto& b = *livePresentation.bundle;
    const auto oldWorld = b.presentationScene->World();
    // OnWindowWorldChanged already closed the outgoing documents. Keep session
    // registries, device identity, quality settings and all next-ID counters.
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    b.uiBridge.RetireClosedWorld(oldWorld);
#endif
    RetireOffscreenWorldNoFail(oldWorld);
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    if (b.spineActors) b.spineActors->ClearActors();
    b.insertions.Clear();
    b.ordinarySprites.Clear();
    b.spineWorldHash = 0u;
    b.lastSpineWorldDraws = 0u;
    b.lastSpineAdvance = {};
#endif
    b.liveVfxSlots.Clear();
    b.cpuVfxExtractScratch.views.Clear();
    b.cpuVfxExtractScratch.quads.Clear();
    b.cpuVfxExtractScratch.trailPoints.Clear();
    b.lastExtractedTrails = b.lastExtractedGpuImages = b.lastExtractedVfxQuads = 0u;
    b.activeSpriteDraws.Clear();
    b.boundSpritePoses.Clear();
    b.spritePlanScratch.Clear();
    b.spriteExtractionScratch.Reset();
    b.lastExtractedSpriteSegments = b.lastExtractedSpriteItems = b.uiSlotDrawsLastFrame = 0u;
    for (size_t i = 0u; i < b.receipts.Size(); ++i) {
        b.receipts[i] = {};
        b.receiptActive[i] = false;
    }
    for (size_t i = 0u; i < b.activeTweens.Size(); ++i) b.activeTweens[i] = {};
    for (size_t i = 0u; i < b.uiSlotBindings.Size(); ++i) b.uiSlotBindings[i] = {};
    // Preflight may already have staged the incoming ResetWorld commands and
    // sized their local-reference table. Preserve those slots, never old bindings.
    for (auto& entry : b.batchEntities.AsSpan()) entry = {};
    b.assemblySession.ResetWorldTimeline();
    b.clockController.ResetForNewWorld(runtimeSessionId, activeWorldKey, 0u);
    b.tweenPropertyBridge.Reset();
    b.tweenEngine = std::move(trans.nextTweens);
    b.presentationScene = std::move(trans.nextPresentation);
    b.tweenPropertyBridge.Bind(*b.presentationScene);
}

Result<internal::LivePresentationBundle*> Runtime2DAppImpl::EnsureLivePresentationReady() noexcept {
    RegisterPresentationHost();
    if (!livePresentation.hostRegistered) {
        return MakeRuntimeError(ErrorCode::OutOfCapacity, "presentation host table full", 101u);
    }
    if (livePresentation.bundle) {
        auto bound = presentation::BindAppMaterialRegistryPair(this, &renderer, livePresentation.bundle->materialRegistry);
        if (!bound) return bound.GetError();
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

    presentation::PresentationProfileConfig profCfg = configuredPresentationProfile;
    if (!presentationProfileConfigured) {
        profCfg = presentation::PresentationProfileConfig{};
        profCfg.explicitEmptyCatalog = true;
        profCfg.enableSpine = false;
        profCfg.enableCompute = false;
    }
#if defined(NOVA_SHIPPING) && (NOVA_SHIPPING == 1)
    profCfg.shippingProfile = true;
#endif
    r = created->assemblySession.Initialize(allocator, profCfg);
    if (r.IsErr()) {
        return r.GetError();
    }
    created->activeProfileConfig = profCfg;
    created->validationCallbacks = configuredPresentationValidation;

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

    r = PreparePresentationWorld(worldKey, created->sceneComponentRegistry, created->presentationScene,
                                 created->tweenEngine);
    if (r.IsErr()) return r.GetError();

    r = created->spriteCache.Initialize(allocator, devGen);
    if (r.IsErr()) {
        return r.GetError();
    }
    r = internal::RefreshProjectTextureBindings(renderer, *created);
    if (r.IsErr()) return r.GetError();
    if (!created->activeSpriteDraws.Reserve(64u) || !created->boundSpritePoses.Reserve(64u) ||
        !created->liveVfxSlots.Reserve(32u) ||
        !created->cpuVfxExtractScratch.views.Reserve(32u) ||
        !created->cpuVfxExtractScratch.quads.Reserve(512u) ||
        !created->cpuVfxExtractScratch.trailPoints.Reserve(512u)) {
        return Result<internal::LivePresentationBundle*>::Failure(
            MakeRuntimeError(ErrorCode::OutOfMemory, "failed to reserve live presentation pools", 104u));
    }

    nova::presentation::targets::RenderTexturePoolConfig rtCfg{};
    // Atomic publication can keep every previous image alive while all cameras
    // produce candidates. The independent resident byte limit still applies.
    constexpr auto targetCapacity = internal::LivePresentationBundle::kMaxOffscreenTargets;
    static_assert(targetCapacity * 2u <= nova::presentation::targets::RenderTexturePool::kMaxPhysicalSlots);
    rtCfg.maxLogicalTargets = static_cast<uint32_t>(targetCapacity);
    rtCfg.maxPhysicalSlots = rtCfg.maxLogicalTargets * 2u;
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
    r = presentation::BindAppMaterialRegistryPair(this, &renderer, created->materialRegistry);
    if (!r) return r.GetError();
    livePresentation.bundle = std::move(created);
    return Result<internal::LivePresentationBundle*>::Success(livePresentation.bundle.Get());
}

void Runtime2DAppImpl::ShutdownLivePresentation(bool releaseGpuTextures) noexcept {
    presentation::UnbindAppMaterialRegistry(this);
    presentation::UnbindAppMaterialRegistry(&renderer);
    if (livePresentation.bundle) {
        auto& b = *livePresentation.bundle;
        if (releaseGpuTextures && device != nullptr && !device->IsLost()) {
            for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
                if (b.offscreenTargets[i].gpuTexture.IsValid()) {
                    (void)device->RetireOffscreenTexture(b.offscreenTargets[i].gpuTexture);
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
        internal::DestroyProjectMaterialRuntimeState(
            b.projectMaterialState, releaseGpuTextures && device != nullptr && !device->IsLost());
        b.autoManagedMaterialCount = 0u;
        b.liveVfxSlots.Reset();
        b.decodedNef1Plans.Reset();
        b.decodedNef1Guids.Reset();
        b.activeSpriteDraws.Reset();
        b.boundSpritePoses.Reset();
        b.spritePlanScratch.Clear();
        b.stagedStepCmds.Reset();
        b.stagedAssemblyCmds.Reset();
        b.spriteCache.Reset();
        b.tweenEngine.Reset();
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    b.spineActors.Reset();
#endif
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
    for (auto& slot : b.liveVfxSlots.AsSpan()) slot.gpu.Detach();
    b.materialRegistry.InvalidateDeviceGeneration(oldGeneration);
    if (b.projectMaterialState != nullptr) {
        b.projectMaterialState->DestroyGpuResources(device != nullptr && !device->IsLost());
    }

    for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
        if (b.offscreenTargets[i].gpuTexture.IsValid()) {
            if (device != nullptr && !device->IsLost()) {
                (void)device->RetireOffscreenTexture(b.offscreenTargets[i].gpuTexture);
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
    if (auto rebuilt = b.uiBridge.RebuildDevice(false); rebuilt.IsErr()) recordReboundError(rebuilt.GetError());
#endif

    // Recreate backing RHI textures for any active logical offscreen targets on the recovered device.
    for (size_t i = 0u; i < b.offscreenTargets.Size(); ++i) {
        auto& rec = b.offscreenTargets[i];
        if (!rec.active || !rec.handle.IsValid()) {
            continue;
        }
        if (rec.gpuTexture.IsValid()) {
            if (targetDevice != nullptr && !targetDevice->IsLost()) {
                (void)targetDevice->RetireOffscreenTexture(rec.gpuTexture);
            }
            rec.gpuTexture = rhi::TextureHandle{};
        }
        if (!targetDevice || targetDevice->IsLost()) {
            recordReboundError(MakeRuntimeError(ErrorCode::DeviceLost, "offscreen device unavailable", 124u));
            continue;
        }
        const uint64_t attempt = b.nextPresentationFrameId++;
        const auto reserved = ReserveInitialOffscreenBacking(*targetDevice, worldKey, rec.handle, attempt);
        if (!reserved) {
            recordReboundError(reserved.GetError());
            continue;
        }
        const auto texture = CreateOffscreenBackingTexture(targetDevice, allocator, rec.width, rec.height,
                                                          rec.gpuLastUse, reserved.Value(), b.unpublishedOffscreenTexture);
        if (!texture) {
            const nova::presentation::targets::SubmissionFenceToken failed{poolEpoch, 0u, rec.gpuLastUse.value};
            (void)b.renderTexturePool.PublishCandidate(worldKey, rec.handle, attempt, failed, false, &b.targetFences);
            recordReboundError(texture.GetError());
            continue;
        }
        rec.gpuTexture = texture.Value();
        nova::presentation::targets::SubmissionFenceToken tok{};
        tok.deviceEpoch = poolEpoch;
        tok.queueId = 0u;
        tok.value = rec.gpuLastUse.value;
        Result<nova::presentation::targets::TargetCommandReceipt> pub =
            b.renderTexturePool.PublishCandidate(worldKey, rec.handle, attempt, tok, true, &b.targetFences);
        if (pub.IsErr()) {
            (void)b.renderTexturePool.PublishCandidate(worldKey, rec.handle, attempt, tok, false, &b.targetFences);
            if (targetDevice != nullptr && !targetDevice->IsLost()) {
                (void)targetDevice->RetireOffscreenTexture(rec.gpuTexture);
            }
            rec.gpuTexture = rhi::TextureHandle{};
            recordReboundError(pub.GetError());
            continue;
        }
        b.unpublishedOffscreenTexture = {};
        CommitInitialOffscreenBacking(reserved.Value());
        rec.contentVersion = pub.Value().contentVersion;
        b.targetFences.MarkQueueCompleted(poolEpoch, 0u, tok.value);
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        Result<void> upd = b.uiBridge.UpdateTargetContent(rec.handle.slot, rec.contentVersion,
                                                          b.uiBridge.DeviceEpoch(), rec.gpuTexture);
        if (upd.IsErr()) {
            recordReboundError(upd.GetError());
        }
#endif
    }

    // Rebuild the complete binding table, including images that were not visible when the device was lost.
    auto refresh = internal::RefreshProjectTextureBindings(renderer, b);
    if (refresh.IsErr()) recordReboundError(refresh.GetError());
    for (auto& request : b.activeSpriteDraws.AsSpan()) {
        request.style.pipeline = renderer.QuadAlphaPipeline();
        request.style.sampler = renderer.NearestSampler();
    }

    // Live CPU simulation survived detach. Refresh device-dependent selection without replaying emission.
    vfx::VfxInjectedCapabilities vfxCaps{};
    if (targetDevice != nullptr) {
        vfxCaps.deviceCaps = targetDevice->GetCaps();
    }
    for (size_t i = 0u; i < b.liveVfxSlots.Size(); ++i) {
        auto& slot = b.liveVfxSlots.Data()[i];
        if (!slot.active) {
            continue;
        }
        if (!slot.gpu.Active()) {
            auto restored = slot.instance.RebindLiveCpuDevice(vfxCaps, effectiveGen);
            if (restored.IsErr()) recordReboundError(restored.GetError());
        }
    }

    // TD-019 + TD-025: Automatically rebuild and rebind managed custom project material pipelines
    // onto the recovered device so the first valid draw succeeds without manual C++ rebind calls.
    if (b.projectMaterialState != nullptr && !b.projectMaterialState->managedSlots.IsEmpty()) {
        Result<void> matRebuild = BuildProjectMaterialGpuPipelines(*this, targetDevice, *b.projectMaterialState);
        if (matRebuild.IsErr()) {
            recordReboundError(matRebuild.GetError());
        } else {
            const uint32_t newEpoch = targetDevice != nullptr ? static_cast<uint32_t>(targetDevice->GetEpoch()) : 0u;
            for (size_t i = 0u; i < b.projectMaterialState->managedSlots.Size(); ++i) {
                const auto& slot = b.projectMaterialState->managedSlots.Data()[i];
                presentation::ExpectedMaterialLayout expected{};
                expected.vsLayoutSha256 = slot.vsLayoutSha256;
                expected.fsLayoutSha256 = slot.fsLayoutSha256;
                expected.materialLayoutSha256 = slot.materialLayoutSha256;
                expected.vertexLayoutSha256 = slot.vertexLayoutSha256;
                expected.checkVertexLayout = slot.checkVertexLayout;
                Result<void> rebindRes = b.materialRegistry.RebindMaterial(
                    slot.materialSlotId, effectiveGen, newEpoch, slot.pipeline, {}, {}, &expected);
                if (rebindRes.IsErr()) {
                    recordReboundError(rebindRes.GetError());
                } else {
                    ++b.autoReboundMaterialCount;
                }
            }
        }
    }

    b.qualityController.OnDeviceGenerationChanged(effectiveGen);
}

namespace presentation {

// The asset mount is owned by LivePresentationBundle. Every failed return,
// including failures in material or texture preparation, unwinds this lease.
struct StagedCatalogCandidate final {
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    Unique<internal::RuntimeSpine> spineActors;
#endif
    asset::PresentationCatalogMount* pending = nullptr;
    PresentationAssemblySession assembly;
    PresentationProfileConfig desiredProfile{};
    asset::PresentationCatalog parsedCatalog{};
    Array<Shared<vfx::Nef1Plan>> nef1Plans;
    Array<uint64_t> nef1Guids;
    uint32_t spriteMapCount = 0u;

    explicit StagedCatalogCandidate(AllocatorContext alloc) noexcept : nef1Plans(alloc), nef1Guids(alloc) {}
    StagedCatalogCandidate(const StagedCatalogCandidate&) = delete;
    StagedCatalogCandidate& operator=(const StagedCatalogCandidate&) = delete;
    ~StagedCatalogCandidate() {
        if (pending) pending->RollbackCandidate();
    }

    void PublishAssembly(PresentationAssemblySession& target) noexcept {
        target.PublishPreparedCatalog(std::move(assembly));
    }
};

} // namespace presentation

namespace {

using presentation::StagedCatalogCandidate;

[[nodiscard]] bool OfficialSpineAvailable() noexcept {
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    return internal::RuntimeSpine::OfficialAvailable();
#else
    return false;
#endif
}

[[nodiscard]] Result<void> StageCatalogCandidate(Runtime2DAppImpl& impl, internal::LivePresentationBundle& b,
                                                 Span<const uint8_t> catalogBytes, Span<const uint8_t> payloadBytes,
                                                 const presentation::PresentationProfileConfig& desiredProfile,
                                                 const presentation::LayoutDigest32& apiSchemaSha256,
                                                 const presentation::LayoutDigest32& shaderPackageSha256,
                                                 const presentation::LayoutDigest32& opTableSha256,
                                                 const PresentationValidationCallbacks& validation,
                                                 StagedCatalogCandidate& out) noexcept {
    if (!b.catalogMount || !b.assemblySession.IsInitialized() || b.monotonicCatalogMountEpoch == UINT64_MAX ||
        b.nef1CatalogVersion == UINT64_MAX || b.assemblySession.ActiveMountEpoch() == UINT64_MAX) {
        return MakeRuntimeError(ErrorCode::InvalidState, "catalog session unavailable or exhausted", 111u);
    }
    out.desiredProfile = desiredProfile;

    // Pre-verify expected profile digests before touching catalogMount.
    if (!desiredProfile.expectedApiSchemaSha256.IsZero() && apiSchemaSha256 != desiredProfile.expectedApiSchemaSha256) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::VersionMismatch, "apiSchemaSha256 mismatch before catalog mount", 111u));
    }
    if (!desiredProfile.expectedShaderPackageSha256.IsZero() &&
        shaderPackageSha256 != desiredProfile.expectedShaderPackageSha256) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::VersionMismatch, "shaderPackageSha256 mismatch before catalog mount", 111u));
    }
    if (!desiredProfile.expectedOpTableSha256.IsZero() && opTableSha256 != desiredProfile.expectedOpTableSha256) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::VersionMismatch, "opTableSha256 mismatch before catalog mount", 111u));
    }

    // Prepare the final assembly once. Publication must never allocate, re-parse or reset the world timeline.
    auto initialized = out.assembly.Initialize(impl.allocator, desiredProfile);
    if (initialized.IsErr()) return initialized;

    // Case A: explicit empty catalog without bytes.
    if (desiredProfile.explicitEmptyCatalog && catalogBytes.IsEmpty()) {
        if (!payloadBytes.IsEmpty()) {
            return Result<void>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "explicit empty catalog cannot carry payload bytes", 112u));
        }
        return out.assembly.MountExplicitEmptyCatalog();
    }

    // Parse & collect roots for asset::PresentationCatalogMount atomic transaction.
    asset::CatalogLimits catLimits{};
    catLimits.allowEmptyCatalog = desiredProfile.explicitEmptyCatalog;
    catLimits.maxTextureDimension =
        validation.maxTextureDimension > 0u ? validation.maxTextureDimension : 4096u;
    asset::CatalogDiagnostic diag{};
    Result<asset::PresentationCatalog> parsed =
        asset::PresentationCatalog::Parse(impl.allocator, catalogBytes, true, payloadBytes.Size(), catLimits, &diag);
    if (parsed.IsErr()) {
        return parsed.GetError();
    }

    // Explicit empty 32B NPAC (0 records, 0 roots).
    if (desiredProfile.explicitEmptyCatalog && parsed.Value().Records().IsEmpty()) {
        if (catalogBytes.Size() != presentation::kNpacHeaderBytes || !payloadBytes.IsEmpty()) {
            return Result<void>::Failure(MakeRuntimeError(
                ErrorCode::IncompatibleContent, "empty NPAC requires exact 32B header and empty payload", 112u));
        }
        out.parsedCatalog = std::move(parsed.Value());
        return out.assembly.MountCandidateCatalog(catalogBytes, payloadBytes, apiSchemaSha256,
                                                  shaderPackageSha256, opTableSha256);
    }

    auto mountedAssembly = out.assembly.MountCandidateCatalog(catalogBytes, payloadBytes, apiSchemaSha256,
                                                               shaderPackageSha256, opTableSha256);
    if (mountedAssembly.IsErr()) return mountedAssembly;

    Array<asset::PresentationCatalog::RootRequest> roots(impl.allocator);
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

    // Stage into isolated candidate AssetManager mount using real validation hooks (Spine gated by enableSpine).
    ValidationHookAdapterState adapter{};
    adapter.callbacks = validation;
    adapter.enableSpine = desiredProfile.enableSpine;
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    const bool useOfficialSpine = adapter.enableSpine && internal::RuntimeSpine::OfficialAvailable();
    if (useOfficialSpine && adapter.callbacks.validateSpine == nullptr) {
        adapter.callbacks.validateSpine = &internal::RuntimeSpine::Validate;
    }
#endif
    const asset::CatalogValidationHooks hooks = BuildCatalogValidationHooks(adapter);
    Result<void> prep = b.catalogMount->PrepareCandidate(catalogBytes, payloadBytes, roots.AsSpan(), hooks,
                                                         asset::AssetManager::kCapacity, asset::Limits{}, catLimits,
                                                         &diag);
    if (prep.IsErr()) {
        return prep;
    }
    out.pending = b.catalogMount.Get();

#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    // A caller validator may veto an asset. It cannot admit a vendor or bypass runtime loading.
    if (useOfficialSpine) {
        for (const auto& rec : records) {
            if (rec.kind != asset::CatalogKind::Spine) continue;
            out.spineActors = MakeUnique<internal::RuntimeSpine>(impl.allocator, impl.allocator);
            if (!out.spineActors) {
                return MakeRuntimeError(ErrorCode::OutOfMemory, "Spine catalog allocation failed");
            }
            const auto mounted = out.spineActors->Mount(parsed.Value(), payloadBytes,
                internal::MakeSpinePageStore(impl.renderer), impl.runtimeSessionId, b.monotonicCatalogMountEpoch + 1u);
            if (mounted.IsErr()) {
                return mounted.GetError();
            }
            break;
        }
    }
#endif

    // Decode candidate NEF1 effects BEFORE committing so any corrupt NEF1 rolls back cleanly.
    if (!records.IsEmpty() && (!out.nef1Plans.Reserve(records.Size()) || !out.nef1Guids.Reserve(records.Size()))) {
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
                return wire.GetError();
            }
            vfx::Nef1Diagnostic nefDiag{};
            Result<vfx::Nef1Plan> plan =
                vfx::ValidateAndReadNef1Envelope(wire.Value(), impl.allocator, nullptr, &nefDiag);
            if (plan.IsErr()) {
                return plan.GetError();
            }
            Shared<vfx::Nef1Plan> sharedPlan = MakeShared<vfx::Nef1Plan>(impl.allocator, std::move(plan.Value()));
            if (!sharedPlan) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::OutOfMemory, "NEF1 shared plan allocation OOM", 114u));
            }
            if (!out.nef1Plans.TryPushBack(std::move(sharedPlan)) || !out.nef1Guids.TryPushBack(rec.guid)) {
                return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "NEF1 plan store OOM", 114u));
            }
        }
    }

    out.parsedCatalog = std::move(parsed.Value());
    out.spriteMapCount = candSpriteMaps;
    return Result<void>::Success();
}

[[nodiscard]] Result<void> CommitStagedCatalogCandidate(Runtime2DAppImpl& impl, internal::LivePresentationBundle& b,
                                                        Span<const uint8_t> payloadBytes,
                                                        StagedCatalogCandidate& staged) noexcept {
    if (!staged.assembly.IsInitialized() || staged.assembly.ActiveMountEpoch() != 1u ||
        (staged.pending ? staged.pending != b.catalogMount.Get() : !staged.assembly.IsExplicitEmptyCatalog())) {
        return MakeRuntimeError(ErrorCode::InvalidState, "catalog candidate is not ready", 115u);
    }
    internal::ProjectTextureTransaction textures(impl.renderer, b, impl.ActiveSceneWorld());
    auto ready = textures.PrepareCatalog(staged.parsedCatalog, payloadBytes);
    if (ready.IsErr()) return ready;
    if (staged.pending) {
        auto committed = staged.pending->CommitCandidate();
        if (committed.IsErr()) return committed;
        staged.pending = nullptr;
    } else {
        b.catalogMount->Reset();
    }

    // All fallible operations are complete. Publish to each subsystem on the owner thread.
    textures.Commit();
    staged.PublishAssembly(b.assemblySession);
    b.activeProfileConfig = staged.desiredProfile;
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    b.spineActors = std::move(staged.spineActors);
    b.lastSpineAdvance = Error{};
#if defined(NOVA_RUNTIME2D_HAS_UI) && NOVA_RUNTIME2D_HAS_UI
    b.spinePreview.Attach(b.spineActors.Get(), &impl.renderer, b.presentationScene);
    b.uiBridge.RegisterSpineAdapter(b.spineActors ? &b.spinePreview : nullptr);
#endif
#endif
    b.decodedNef1Plans = std::move(staged.nef1Plans);
    b.decodedNef1Guids = std::move(staged.nef1Guids);
    b.decodedSpriteMapCount = staged.spriteMapCount;
    ++b.nef1CatalogVersion;
    ++b.monotonicCatalogMountEpoch;

    return Result<void>::Success();
}

} // namespace

// ============================================================================
// TD-025 + TD-019: Formal Runtime2DApp Cold-Start Auto-Mount & Material APIs
// ============================================================================

Result<void> Runtime2DApp::ConfigurePresentationCapabilities(
    bool explicitEmptyCatalog, bool enableSpine, bool enableCompute,
    const PresentationValidationCallbacks& validation) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 150u));
    }
    presentation::PresentationProfileConfig nextProfile = m_impl->configuredPresentationProfile;
    nextProfile.explicitEmptyCatalog = explicitEmptyCatalog;
    nextProfile.enableSpine = enableSpine;
    nextProfile.enableCompute = enableCompute;
#if defined(NOVA_SHIPPING) && (NOVA_SHIPPING == 1)
    nextProfile.shippingProfile = true;
#endif

    if (m_impl->livePresentation.bundle) {
        auto& b = *m_impl->livePresentation.bundle;
        if (!enableSpine && b.assemblySession.HasResidentExtensionPools()) {
            return Result<void>::Failure(MakeRuntimeError(
                ErrorCode::InvalidState, "cannot disable Spine while SPN1 assets remain mounted in active catalog", 150u));
        }
        auto configured = b.assemblySession.ConfigureRuntimeProfile(nextProfile);
        if (configured.IsErr()) return configured;
        b.activeProfileConfig = nextProfile;
        b.validationCallbacks = validation;
    }

    m_impl->configuredPresentationProfile = nextProfile;
    m_impl->presentationProfileConfigured = true;
    m_impl->configuredPresentationValidation = validation;
    return Result<void>::Success();
}

Result<void> Runtime2DApp::RegisterProjectMaterialsFromPackage(
    Span<const uint8_t> shaderManifestV2Bytes, Span<const uint8_t> singleShaderBundleBytes,
    Span<const PresentationNamedShaderBundle> shaderBundles,
    Span<const ProjectMaterialMountSpec> explicitMaterials, bool autoDiscoverAll,
    StringView activeSceneId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 151u));
    }
    Result<internal::LivePresentationBundle*> ready = m_impl->EnsureLivePresentationReady();
    if (ready.IsErr()) {
        return ready.GetError();
    }
    auto& b = *ready.Value();

    presentation::MaterialPipelineRegistry stagedRegistry;
    Result<internal::ProjectMaterialRuntimeState*> staged = StageCandidateProjectMaterials(
        b, stagedRegistry, *m_impl, shaderManifestV2Bytes, singleShaderBundleBytes, shaderBundles, explicitMaterials, autoDiscoverAll,
        activeSceneId);
    if (staged.IsErr()) {
        ++b.rejectedMaterialMountCount;
        m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Material"), StringView("rt.material_pkg_rejected"),
                         staged.GetError().message, staged.GetError().code);
        return staged.GetError();
    }

    internal::ProjectMaterialRuntimeState* candidate = staged.Value();
    CommitCandidateProjectMaterials(*m_impl, b, candidate, std::move(stagedRegistry));
    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Material"), StringView("rt.material_pkg_mounted"),
                     StringView("project materials registered"));
    return Result<void>::Success();
}

Result<void> Runtime2DApp::SetPresentationVfxBackend(const LiveVfxBackend& backend) noexcept {
    if (m_impl == nullptr || (!backend.IsEmpty() && !IsInitialized())) {
        return MakeRuntimeError(ErrorCode::InvalidState, "runtime unavailable for GPU binding", 154u);
    }
    if (!backend.IsEmpty() && !backend.IsBound()) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "incomplete VFX backend", 154u);
    }
    if (m_impl->livePresentation.bundle) {
        for (auto& slot : m_impl->livePresentation.bundle->liveVfxSlots.AsSpan()) slot.gpu.Detach();
    }
    m_impl->liveVfxBackend = backend;
    return Result<void>::Success();
}

Result<void> Runtime2DApp::AutoMountPresentationPackage(const PresentationAutoMountRequest& request) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 152u));
    }
    if (request.requireOfficialSpineVendor) {
        if (!request.enableSpine || !OfficialSpineAvailable()) {
            return MakeRuntimeError(ErrorCode::UnsupportedPlatform, "official Spine vendor unavailable", 152u);
        }
        if (!request.mountCatalog || request.catalogBytes.IsEmpty() || request.explicitEmptyCatalog) {
            return MakeRuntimeError(ErrorCode::MissingDependency, "official Spine requires a catalog", 152u);
        }
    }
    if (request.defaultEffectMode > PresentationEffectMode::ForceGpu) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid particle policy", 152u);
    }
    presentation::LayoutDigest32 apiSha{};
    presentation::LayoutDigest32 shaderPkgSha{};
    presentation::LayoutDigest32 opTableSha{};
    bool hasApi = false, hasShaderPkg = false, hasOpTable = false;
    Result<void> p = ParseOptionalHexDigest(request.expectedApiSchemaSha256Hex, apiSha, hasApi,
                                            "invalid expectedApiSchemaSha256Hex");
    if (p.IsOk()) {
        p = ParseOptionalHexDigest(request.expectedShaderPackageSha256Hex, shaderPkgSha, hasShaderPkg,
                                   "invalid expectedShaderPackageSha256Hex");
    }
    if (p.IsOk()) {
        p = ParseOptionalHexDigest(request.expectedOpTableSha256Hex, opTableSha, hasOpTable,
                                   "invalid expectedOpTableSha256Hex");
    }
    if (p.IsErr()) {
        return p;
    }

    presentation::PresentationProfileConfig desiredProfile{};
    desiredProfile.explicitEmptyCatalog = request.explicitEmptyCatalog;
    desiredProfile.enableSpine = request.enableSpine;
    desiredProfile.enableCompute = request.enableCompute;
#if defined(NOVA_SHIPPING) && (NOVA_SHIPPING == 1)
    desiredProfile.shippingProfile = true;
#endif
    desiredProfile.expectedApiSchemaSha256 = apiSha;
    desiredProfile.expectedShaderPackageSha256 = shaderPkgSha;
    desiredProfile.expectedOpTableSha256 = opTableSha;

    // A failed first attempt may allocate the lazy bundle but must never install its candidate profile.
    auto ready = m_impl->EnsureLivePresentationReady();
    if (ready.IsErr()) return ready.GetError();
    auto& b = *ready.Value();

    if (!request.mountCatalog && !request.enableSpine && b.assemblySession.HasResidentExtensionPools()) {
        return Result<void>::Failure(MakeRuntimeError(
            ErrorCode::InvalidState, "cannot disable Spine while SPN1 assets remain mounted in active catalog", 152u));
    }

    // Phase 1a: Stage candidate catalog (without mutating active catalog state).
    StagedCatalogCandidate stagedCat(m_impl->allocator);
    if (request.mountCatalog) {
        Result<void> catStage = StageCatalogCandidate(*m_impl, b, request.catalogBytes, request.payloadBytes,
                                                      desiredProfile, apiSha, shaderPkgSha, opTableSha,
                                                      request.validation, stagedCat);
        if (catStage.IsErr()) {
            ++b.rejectedCatalogMountCount;
            m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Presentation"),
                             StringView("rt.catalog_mount_rejected"), catStage.GetError().message,
                             catStage.GetError().code);
            return catStage;
        }
    }

    // Phase 1b: Stage candidate project material shader pipelines (without mutating active material set).
    presentation::MaterialPipelineRegistry stagedRegistry;
    internal::ProjectMaterialRuntimeState* stagedMaterials = nullptr;
    const bool hasShaderPkgInputs = !request.shaderManifestV2Bytes.IsEmpty();
    if (!hasShaderPkgInputs && (!request.projectMaterials.IsEmpty() ||
                                !request.singleShaderBundleBytes.IsEmpty() || !request.shaderBundles.IsEmpty())) {
        ++b.rejectedMaterialMountCount;
        return MakeRuntimeError(ErrorCode::InvalidArgument, "project material inputs require a shader manifest", 152u);
    }
    if (hasShaderPkgInputs && hasShaderPkg && request.shaderManifestV2Bytes.Data() &&
        request.shaderManifestV2Bytes.Size() <= shader::kMaxShaderPackageBytes &&
        presentation::ComputeSha256(request.shaderManifestV2Bytes) != shaderPkgSha) {
        ++b.rejectedMaterialMountCount;
        return MakeRuntimeError(ErrorCode::VersionMismatch, "project shader manifest digest mismatch", 152u);
    }
    if (hasShaderPkgInputs) {
        Result<internal::ProjectMaterialRuntimeState*> matStage = StageCandidateProjectMaterials(
            b, stagedRegistry, *m_impl, request.shaderManifestV2Bytes, request.singleShaderBundleBytes, request.shaderBundles,
            request.projectMaterials, request.autoDiscoverProjectMaterials, request.activeSceneId);
        if (matStage.IsErr()) {
            ++b.rejectedMaterialMountCount;
            m_impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Material"),
                             StringView("rt.material_auto_mount_rejected"), matStage.GetError().message,
                             matStage.GetError().code);
            return matStage.GetError();
        }
        stagedMaterials = matStage.Value();
    }

    // Phase 2: Atomic commit (both catalog and materials passed full preflight).
    if (request.mountCatalog) {
        Result<void> catCommit =
            CommitStagedCatalogCandidate(*m_impl, b, request.payloadBytes, stagedCat);
        if (catCommit.IsErr()) {
            internal::DestroyProjectMaterialRuntimeState(
                stagedMaterials, m_impl->device != nullptr && !m_impl->device->IsLost());
            ++b.rejectedCatalogMountCount;
            return catCommit;
        }
    } else {
        auto configured = b.assemblySession.ConfigureRuntimeProfile(desiredProfile);
        if (configured.IsErr()) {
            internal::DestroyProjectMaterialRuntimeState(
                stagedMaterials, m_impl->device != nullptr && !m_impl->device->IsLost());
            return configured;
        }
    }

    if (hasShaderPkgInputs) {
        CommitCandidateProjectMaterials(*m_impl, b, stagedMaterials, std::move(stagedRegistry));
    }

    b.activeProfileConfig = desiredProfile;
    b.effectMode = request.defaultEffectMode;
    b.validationCallbacks = request.validation;
    m_impl->configuredPresentationProfile = desiredProfile;
    m_impl->presentationProfileConfigured = true;
    m_impl->configuredPresentationValidation = request.validation;

    m_impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Presentation"),
                     StringView("rt.presentation_auto_mounted"), StringView("presentation package mounted"));
    return Result<void>::Success();
}

Result<PresentationEffectPlan> Runtime2DApp::SelectPresentationEffectPlan(PresentationEffectMode mode,
                                                                          bool hasDependencyGroup,
                                                                          bool hasAnalyticPlan) const noexcept {
    if (!IsInitialized()) {
        return Result<PresentationEffectPlan>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 153u));
    }
    const presentation::PresentationProfileConfig& prof =
        m_impl->livePresentation.bundle ? m_impl->livePresentation.bundle->activeProfileConfig
                                        : m_impl->configuredPresentationProfile;
    const auto mappedMode = static_cast<presentation::EffectExecutionMode>(static_cast<uint8_t>(mode));
    auto result = presentation::ResolveEffectPlan(prof, mappedMode, hasDependencyGroup, hasAnalyticPlan);
    if (result.IsErr()) return result.GetError();
    return static_cast<PresentationEffectPlan>(static_cast<uint8_t>(result.Value()));
}

PresentationAutoMountReport Runtime2DApp::QueryPresentationAutoMountReport() const noexcept {
    PresentationAutoMountReport out{};
    if (!IsInitialized()) {
        return out;
    }
    out.deviceGeneration = m_impl->renderer.DeviceGeneration();
    if (!m_impl->livePresentation.bundle) {
        out.explicitEmptyCatalog = m_impl->configuredPresentationProfile.explicitEmptyCatalog;
        out.spineEnabled = m_impl->configuredPresentationProfile.enableSpine;
        out.computeEnabled = m_impl->configuredPresentationProfile.enableCompute;
        out.hasSpineValidator = m_impl->configuredPresentationValidation.validateSpine != nullptr;
        return out;
    }
    const auto& b = *m_impl->livePresentation.bundle;
    out.initialized = true;
    out.catalogMounted = b.assemblySession.ActiveMountEpoch() > 0u;
    out.explicitEmptyCatalog = b.assemblySession.IsExplicitEmptyCatalog();
    out.spineEnabled = b.activeProfileConfig.enableSpine;
    out.computeEnabled = b.activeProfileConfig.enableCompute;
    out.hasSpineValidator = b.validationCallbacks.validateSpine != nullptr;
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    out.hasSpineValidator = out.hasSpineValidator || static_cast<bool>(b.spineActors);
#endif
    out.catalogMountEpoch =
        b.monotonicCatalogMountEpoch > 0u ? b.monotonicCatalogMountEpoch : b.assemblySession.ActiveMountEpoch();
    out.catalogRecordCount = static_cast<uint32_t>(b.assemblySession.ActiveRecords().Size());
    out.decodedNef1Count = static_cast<uint32_t>(b.decodedNef1Plans.Size());
    out.decodedSpriteMapCount = b.decodedSpriteMapCount;
    out.activeMaterialCount = static_cast<uint32_t>(b.materialRegistry.ActiveCount());
    out.staleMaterialCount = static_cast<uint32_t>(b.materialRegistry.StaleCount());
    out.autoManagedMaterialCount = b.autoManagedMaterialCount;
    out.autoReboundMaterialCount = b.autoReboundMaterialCount;
    out.rejectedCatalogMountCount = b.rejectedCatalogMountCount;
    out.rejectedMaterialMountCount = b.rejectedMaterialMountCount;
    return out;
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

    PresentationProfileConfig desiredProfile = b.activeProfileConfig;
    desiredProfile.explicitEmptyCatalog = options.explicitEmptyCatalog || desiredProfile.explicitEmptyCatalog;
    desiredProfile.enableSpine = options.enableSpine || desiredProfile.enableSpine;
    if (options.requireOfficialSpineVendor && (!desiredProfile.enableSpine || !OfficialSpineAvailable())) {
        ++b.rejectedCatalogMountCount;
        return MakeRuntimeError(ErrorCode::UnsupportedPlatform, "official Spine vendor unavailable", 111u);
    }
    if (options.requireOfficialSpineVendor && (catalogBytes.IsEmpty() || options.explicitEmptyCatalog)) {
        ++b.rejectedCatalogMountCount;
        return MakeRuntimeError(ErrorCode::MissingDependency, "official Spine requires a catalog", 111u);
    }
    desiredProfile.enableCompute = options.enableCompute;
    if (options.defaultEffectExecutionMode > EffectExecutionMode::ForceGpu) {
        return MakeRuntimeError(ErrorCode::InvalidArgument, "invalid particle policy", 111u);
    }
#if defined(NOVA_SHIPPING) && (NOVA_SHIPPING == 1)
    desiredProfile.shippingProfile = true;
#endif

    StagedCatalogCandidate staged(impl->allocator);
    Result<void> stageRes = StageCatalogCandidate(*impl, b, catalogBytes, payloadBytes, desiredProfile,
                                                  options.apiSchemaSha256, options.shaderPackageSha256,
                                                  options.opTableSha256, b.validationCallbacks, staged);
    if (stageRes.IsErr()) {
        ++b.rejectedCatalogMountCount;
        return stageRes;
    }
    Result<void> commitRes = CommitStagedCatalogCandidate(*impl, b, payloadBytes, staged);
    if (commitRes.IsErr()) {
        ++b.rejectedCatalogMountCount;
        return commitRes;
    }
    impl->configuredPresentationProfile = desiredProfile;
    impl->presentationProfileConfigured = true;
    b.effectMode = static_cast<PresentationEffectMode>(options.defaultEffectExecutionMode);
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
    if (IsProjectMaterialSlot(*ready.Value(), effective.materialSlotId)) {
        return MakeRuntimeError(ErrorCode::DuplicateKey, "slot owned by project material", effective.materialSlotId);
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
    if (IsProjectMaterialSlot(*ready.Value(), materialSlotId)) {
        return MakeRuntimeError(ErrorCode::DuplicateKey, "slot owned by project material", materialSlotId);
    }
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
    const uint64_t attempt = b.nextPresentationFrameId++;
    const uint32_t poolEpoch = b.renderTexturePool.CurrentDeviceEpoch();
    if (!impl->device || impl->device->IsLost()) {
        (void)b.renderTexturePool.DestroyTarget(worldKey, handle);
        return MakeRuntimeError(ErrorCode::DeviceLost, "offscreen device unavailable", 118u);
    }
    const auto reserved = impl->ReserveInitialOffscreenBacking(*impl->device, worldKey, handle, attempt);
    if (!reserved) {
        (void)b.renderTexturePool.DestroyTarget(worldKey, handle);
        return reserved.GetError();
    }
    rhi::SubmissionToken initialClear{};
    const auto texture = CreateOffscreenBackingTexture(impl->device, impl->allocator, width, height, initialClear,
                                                      reserved.Value(), b.unpublishedOffscreenTexture);
    if (!texture) {
        (void)b.renderTexturePool.DestroyTarget(worldKey, handle, {poolEpoch, 0u, initialClear.value});
        return texture.GetError();
    }
    const auto gpuTex = texture.Value();
    nova::presentation::targets::SubmissionFenceToken tok{};
    tok.deviceEpoch = poolEpoch;
    tok.queueId = 0u;
    tok.value = initialClear.value;
    Result<nova::presentation::targets::TargetCommandReceipt> pub =
        b.renderTexturePool.PublishCandidate(worldKey, handle, attempt, tok, true, &b.targetFences);
    if (pub.IsErr()) {
        (void)impl->device->RetireOffscreenTexture(gpuTex);
        (void)b.renderTexturePool.DestroyTarget(worldKey, handle, tok);
        return pub.GetError();
    }
    b.targetFences.MarkQueueCompleted(poolEpoch, 0u, tok.value);

    b.unpublishedOffscreenTexture = {};
    impl->CommitInitialOffscreenBacking(reserved.Value());
    auto& rec = b.offscreenTargets[freeIdx];
    rec.active = true;
    rec.handle = handle;
    rec.width = width;
    rec.height = height;
    rec.gpuTexture = gpuTex;
    rec.gpuLastUse = initialClear;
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

Result<UiScriptImageLease> MountRuntimeUiImageSlot(
    Runtime2DApp& app, uint32_t documentSlot, StringView windowId, uint64_t slotKey,
    const UiSlotMountDesc& slot) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (!impl || !impl->uiEnabled) return MakeRuntimeError(ErrorCode::InvalidState, "UI not initialized");
    auto ready = impl->EnsureLivePresentationReady();
    if (ready.IsErr()) return ready.GetError();
    return MountUiImage(*impl, *ready.Value(), documentSlot, windowId, slotKey, slot);
#else
    (void)app; (void)documentSlot; (void)windowId; (void)slotKey; (void)slot;
    return MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time");
#endif
}

bool RuntimeUiImageWasDrawn(const Runtime2DApp& app, UiScriptImageLease lease, uint64_t textureGuid) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    const auto* impl = LookupLivePresentationImpl(app);
    if (!impl || !impl->livePresentation.bundle || textureGuid == 0u) return false;
    const auto& b = *impl->livePresentation.bundle;
    const uint32_t doc = static_cast<uint32_t>(lease.windowLeaseId);
    if (doc == 0u || doc > b.uiMountedDocs.Size() || !b.uiMountedDocActive[doc - 1u]) return false;
    const auto& id = b.uiMountedDocs[doc - 1u];
    const auto& image = b.uiSlotBindings[doc - 1u];
    if (lease.windowLeaseId != ImageWindowLease(id) || lease.bindingGeneration != id.bindingGeneration ||
        lease.slotKey == 0u || lease.slotKey != image.slotKey || !IsImageWindowLive(impl->uiWindowStack, image)) return false;
    if (image.published.documentGeneration != id.documentGeneration ||
        image.published.bindingGeneration != id.bindingGeneration || image.textureGuid != textureGuid) return false;
    const auto texture = impl->ResolveSpriteTexture(textureGuid);
    if (!texture.IsValid() || !b.uiSlotDrawsLastFrame) return false;
    const auto draws = b.uiBridge.LastFrameDraws();
    for (size_t i = 0u; i < draws.Size(); ++i) {
        const auto& draw = draws.Data()[i];
        if (draw.documentSlot == doc && draw.slotIndex == 0u && draw.sampledTexture == texture &&
            draw.deviceEpoch == b.uiBridge.DeviceEpoch()) return true;
    }
#else
    (void)app; (void)lease; (void)textureGuid;
#endif
    return false;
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
    for (size_t i = 0u; i < b.uiMountedDocs.Size(); ++i) {
        const auto& image = b.uiSlotBindings[i];
        if (image.slotKey == 0u) continue;
        if (i + 1u == documentSlot || b.uiMountedDocWindowIds[i].Equals(windowId)) {
            return MakeRuntimeError(ErrorCode::AlreadyExists, "close the script image document before remounting");
        }
        for (size_t j = 0u; j < slots.Size(); ++j) {
            const auto& slot = slots[j];
            const uint64_t source = slot.sourceInstanceId != 0u ? slot.sourceInstanceId : j + 1u;
            if (!slot.targetSlot && !slot.spineActor && source == image.sourceInstanceId) {
                return MakeRuntimeError(ErrorCode::AlreadyExists, "script image source is private to another window");
            }
        }
    }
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
        if (s.spineActor) {
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
            if (!b.spineActors || s.targetSlot != 0u || s.ownedByDocument || !s.worldSpaceSource ||
                !b.spinePreview.HasActor(worldKey, s.sourceInstanceId)) {
                return MakeRuntimeError(ErrorCode::InvalidHandle, "expected a live borrowed world Spine actor");
            }
            dst.sourceKind = ui_presentation::SlotSourceKind::SpineActor;
            dst.renderMode = ui_presentation::SlotRenderMode::Direct;
            dst.sourceInstanceId = s.sourceInstanceId;
#else
            return MakeRuntimeError(ErrorCode::UnsupportedPlatform, "Spine disabled");
#endif
        } else if (s.targetSlot != 0u) {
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
        b.uiSlotBindings[documentSlot - 1u] = {};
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

Result<Vec2> QueryRuntimeVfxAnchor(const Runtime2DApp& app,
                                   const ::nova::presentation::contract::PresentationHandle& handle) noexcept {
    namespace pc = ::nova::presentation::contract;
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (!impl || !impl->livePresentation.bundle) {
        return MakeRuntimeError(ErrorCode::InvalidState, "presentation is not initialized");
    }
    if (handle.kind != pc::ObjectKind::EffectInstance || handle.generation != 1u ||
        !handle.MatchesSessionAndWorld(impl->runtimeSessionId,
                                      pc::WorldKey{impl->activeWorldKey ? impl->activeWorldKey : 1u})) {
        return MakeRuntimeError(ErrorCode::InvalidHandle, "VFX handle does not match this world");
    }
    const auto& b = *impl->livePresentation.bundle;
    for (const auto& slot : b.liveVfxSlots.AsSpan()) {
        if (slot.active && slot.worldKey == handle.world.raw && slot.instanceId == handle.slot &&
            handle.MatchesPlay(slot.playGeneration)) {
            if (slot.gpu.Active() && !slot.gpu.Finished()) return slot.sampledAnchor;
            if (slot.instance.IsInitialized() && !slot.instance.IsFinished()) return slot.instance.CurrentAnchor();
            break;
        }
    }
    return MakeRuntimeError(ErrorCode::InvalidHandle, "VFX play expired");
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
    out.catalogMountEpoch =
        b.monotonicCatalogMountEpoch > 0u ? b.monotonicCatalogMountEpoch : b.assemblySession.ActiveMountEpoch();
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
    out.activeTweenRoots = b.tweenEngine->Stats().liveRoots;
    out.tweenStepsExecuted = b.tweenStepsExecuted;

    uint32_t activeVfx = 0u;
    uint32_t activeParticles = 0u;
    for (size_t i = 0u; i < b.liveVfxSlots.Size(); ++i) {
        const auto& slot = b.liveVfxSlots.Data()[i];
        if (slot.active) out.pendingVfxLocalSteps += slot.clock.pending / slot.clock.kUnitsPerStep;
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
    out.acceptedVfxLocalSteps = b.acceptedVfxLocalSteps;
    out.rejectedVfxAdvances = b.rejectedVfxAdvances;
    out.lastVfxAdvanceError = b.lastVfxAdvanceError;
    out.backlogOnlyVfxLocalSteps = b.backlogOnlyVfxLocalSteps;
    out.activeCpuVfxEffects = activeVfx;
    out.activeCpuVfxParticles = activeParticles;
    out.extractedCpuVfxQuads = b.lastExtractedVfxQuads;
    out.extractedCpuVfxTrails = b.lastExtractedTrails;
    out.extractedComputeVfxImages = b.lastExtractedGpuImages;
    out.computeRoutedEffects = b.computeRouted;
    out.computeRejectedForceGpuCount = b.forceGpuRejected;
    out.computeEnabled = b.activeProfileConfig.enableCompute;
    out.spineEnabled = b.activeProfileConfig.enableSpine;
    out.defaultEffectExecutionMode = static_cast<uint8_t>(b.effectMode);
    out.receiptOverflowRejected = b.receiptOverflowRejected;
    out.activeSpriteDraws = static_cast<uint32_t>(b.activeSpriteDraws.Size());
    out.extractedSpriteSegments = b.lastExtractedSpriteSegments;
    out.extractedSpriteItems = b.lastExtractedSpriteItems;
#if defined(NOVA_ENABLE_SPINE) && NOVA_ENABLE_SPINE
    out.spineWorldDraws = b.lastSpineWorldDraws;
    out.spinePoseEvaluations = b.spineActors ? b.spineActors->PoseEvaluations() : 0u;
#endif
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

// ============================================================================
// Wave 2: Runtime2D UI Theme Bootstrap, Project Theme JSON Mounting,
// Virtualized List, Toast, Tab Group & Confirm-Dialog Component Lifecycle
// (Strictly zero-STL per ADR-0012)
// ============================================================================

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
namespace {

struct TrackedTabGroupRef {
    bool active = false;
    ui::UiFixedText<64> windowId{};
    ui::UiFixedText<64> groupId{};
};

struct TrackedVirtualListSlot {
    bool active = false;
    bool worldScoped = true;
    uint32_t id = 0u;
    ui::UiVirtualizedListController controller{};
};

struct TrackedChatLogSlot {
    bool active = false;
    bool worldScoped = true;
    uint32_t id = 0u;
    ui::UiChatLogController controller{};
};

struct StagedUiHotReloadAtlas {
    ui::UiFixedText<128> path{};
    uint32_t width = 0u;
    uint32_t height = 0u;
    Array<uint8_t> rgba{};

    StagedUiHotReloadAtlas() noexcept = default;
    explicit StagedUiHotReloadAtlas(AllocatorContext alloc) noexcept : rgba(alloc) {}
};

struct StagedUiHotReloadBatch {
    bool active = false;
    uint64_t ticket = 0u;
    bool themePrepared = false;
    ui::UiFixedText<64> targetThemeId{};
    Array<ui::UiFixedText<64>> newlyRegisteredThemes{};
    bool hasActiveThemeReplacement = false;
    uint64_t stagedActiveThemeGeneration = 0u;
    ui::UiFixedText<64> activeReplaceThemeId{};
    Array<ui::UiThemeToken> activeReplaceTokens{};
    String activeReplaceStylesheet{};
    bool activeReplaceApplyStylesheet = false;
    bool activeReplaceIsInlineStylesheet = false;
    bool activeReplaceVerifyCriticalHitTargets = true;
    bool hasFont = false;
    ui::UiFixedText<64> fontFamily{};
    Array<uint8_t> fontBytes{};
    uint16_t fontWeight = 400u;
    bool fontItalic = false;
    bool fontFallback = false;
    ui::IGlyphRasterizer* candidateRasterizer = nullptr;
    Array<StagedUiHotReloadAtlas> atlases{};
    Array<ui::UiFixedText<128>> retireAtlasPaths{};

    void Release() noexcept {
        active = false;
        ticket = 0u;
        themePrepared = false;
        targetThemeId.Clear();
        newlyRegisteredThemes.Reset();
        hasActiveThemeReplacement = false;
        stagedActiveThemeGeneration = 0u;
        activeReplaceThemeId.Clear();
        activeReplaceTokens.Reset();
        activeReplaceStylesheet.Release();
        activeReplaceApplyStylesheet = false;
        activeReplaceIsInlineStylesheet = false;
        activeReplaceVerifyCriticalHitTargets = true;
        hasFont = false;
        fontFamily.Clear();
        fontBytes.Reset();
        fontWeight = 400u;
        fontItalic = false;
        fontFallback = false;
        candidateRasterizer = nullptr;
        for (size_t i = 0u; i < atlases.Size(); ++i) {
            atlases.Data()[i].rgba.Reset();
        }
        atlases.Reset();
        retireAtlasPaths.Reset();
    }
};

struct RuntimeUiComponentSidecar {
    const Runtime2DAppImpl* owner = nullptr;
    bool themesBootstrapped = false;
    uint32_t nextVirtualListId = 1u;
    uint32_t nextChatLogId = 1u;
    uint64_t nextHotReloadTicket = 1u;
    uint64_t hotReloadCommits = 0u;
    StagedUiHotReloadBatch hotReloadBatch{};
    FixedArray<TrackedTabGroupRef, 32u> trackedTabs{};
    FixedArray<TrackedVirtualListSlot, 8u> virtualLists{};
    FixedArray<TrackedChatLogSlot, 8u> chatLogs{};

    void ShutdownVirtualLists(bool worldScopedOnly) noexcept {
        for (size_t i = 0u; i < virtualLists.Size(); ++i) {
            auto& slot = virtualLists[i];
            if (!slot.active) {
                continue;
            }
            if (worldScopedOnly && !slot.worldScoped) {
                continue;
            }
            slot.controller.Shutdown();
            slot.active = false;
            slot.id = 0u;
            slot.worldScoped = true;
        }
    }

    void ShutdownChatLogs(bool worldScopedOnly) noexcept {
        for (size_t i = 0u; i < chatLogs.Size(); ++i) {
            auto& slot = chatLogs[i];
            if (!slot.active) {
                continue;
            }
            if (worldScopedOnly && !slot.worldScoped) {
                continue;
            }
            slot.controller.Shutdown();
            slot.active = false;
            slot.id = 0u;
            slot.worldScoped = true;
        }
    }

    void ClearAll() noexcept {
        hotReloadBatch.Release();
        ShutdownVirtualLists(false);
        ShutdownChatLogs(false);
        for (size_t i = 0u; i < trackedTabs.Size(); ++i) {
            trackedTabs[i] = TrackedTabGroupRef{};
        }
        themesBootstrapped = false;
        nextVirtualListId = 1u;
        nextChatLogId = 1u;
        nextHotReloadTicket = 1u;
        hotReloadCommits = 0u;
        owner = nullptr;
    }
};

RuntimeUiComponentSidecar g_uiComponentSidecars[presentation::kMaxAttachedRuntimeApps]{};

[[nodiscard]] RuntimeUiComponentSidecar* FindUiComponentSidecar(const Runtime2DAppImpl* impl) noexcept {
    if (impl == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < presentation::kMaxAttachedRuntimeApps; ++i) {
        if (g_uiComponentSidecars[i].owner == impl) {
            return &g_uiComponentSidecars[i];
        }
    }
    return nullptr;
}

[[nodiscard]] RuntimeUiComponentSidecar* EnsureUiComponentSidecar(const Runtime2DAppImpl* impl) noexcept {
    if (impl == nullptr) {
        return nullptr;
    }
    if (RuntimeUiComponentSidecar* existing = FindUiComponentSidecar(impl)) {
        return existing;
    }
    for (size_t i = 0u; i < presentation::kMaxAttachedRuntimeApps; ++i) {
        if (g_uiComponentSidecars[i].owner == nullptr) {
            g_uiComponentSidecars[i].ClearAll();
            g_uiComponentSidecars[i].owner = impl;
            return &g_uiComponentSidecars[i];
        }
    }
    return nullptr;
}

void DestroyRuntimeUiComponentSidecar(const Runtime2DAppImpl* impl) noexcept {
    if (RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl)) {
        sidecar->ClearAll();
    }
}

void RegisterBuiltinThemeIfMissing(ui::UiWindowStack& stack, StringView themeId,
                                   Span<const ui::UiThemeToken> tokens) noexcept {
    if (stack.HasTheme(themeId)) {
        return;
    }
    ui::UiThemeDescriptor desc{};
    desc.themeId = themeId;
    desc.tokens = tokens;
    desc.applyStylesheet = false;
    desc.isInlineStylesheet = false;
    desc.verifyCriticalHitTargets = true;
    (void)stack.RegisterTheme(desc);
}

void EnsureRuntimeUiThemesBootstrapped(Runtime2DAppImpl& impl) noexcept {
    if (!impl.uiEnabled || !impl.uiWindowStack.IsInitialized()) {
        return;
    }
    RuntimeUiComponentSidecar* sidecar = EnsureUiComponentSidecar(&impl);
    if (sidecar != nullptr && sidecar->themesBootstrapped) {
        return;
    }

    const ui::UiThemeToken defaultTokens[10] = {
        ui::UiThemeToken::MakeColor(StringView("color.panel.bg"), 0xF4u, 0xF6u, 0xF9u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.surface.bg"), 0xFFu, 0xFFu, 0xFFu, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.text.primary"), 0x11u, 0x18u, 0x27u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.text.secondary"), 0x4Bu, 0x55u, 0x63u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.accent"), 0x25u, 0x63u, 0xEBu, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.border"), 0xCBu, 0xD5u, 0xE1u, 0xFFu),
        ui::UiThemeToken::MakeSpacing(StringView("spacing.panel"), 12.0f),
        ui::UiThemeToken::MakeSpacing(StringView("spacing.gap"), 8.0f),
        ui::UiThemeToken::MakeFontScale(StringView("font.scale.body"), 1.0f),
        ui::UiThemeToken::MakeFontScale(StringView("font.scale.title"), 1.15f),
    };
    const ui::UiThemeToken darkTokens[10] = {
        ui::UiThemeToken::MakeColor(StringView("color.panel.bg"), 0x16u, 0x1Bu, 0x26u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.surface.bg"), 0x0Fu, 0x14u, 0x1Eu, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.text.primary"), 0xE2u, 0xE8u, 0xF0u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.text.secondary"), 0x94u, 0xA3u, 0xB8u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.accent"), 0x38u, 0xBDu, 0xF8u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.border"), 0x33u, 0x41u, 0x55u, 0xFFu),
        ui::UiThemeToken::MakeSpacing(StringView("spacing.panel"), 12.0f),
        ui::UiThemeToken::MakeSpacing(StringView("spacing.gap"), 8.0f),
        ui::UiThemeToken::MakeFontScale(StringView("font.scale.body"), 1.0f),
        ui::UiThemeToken::MakeFontScale(StringView("font.scale.title"), 1.15f),
    };
    const ui::UiThemeToken novaDarkTokens[10] = {
        ui::UiThemeToken::MakeColor(StringView("color.panel.bg"), 0x12u, 0x18u, 0x26u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.surface.bg"), 0x0Bu, 0x0Fu, 0x19u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.text.primary"), 0xF1u, 0xF5u, 0xF9u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.text.secondary"), 0x94u, 0xA3u, 0xB8u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.accent"), 0x60u, 0xA5u, 0xFAu, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.border"), 0x29u, 0x35u, 0x48u, 0xFFu),
        ui::UiThemeToken::MakeSpacing(StringView("spacing.panel"), 14.0f),
        ui::UiThemeToken::MakeSpacing(StringView("spacing.gap"), 8.0f),
        ui::UiThemeToken::MakeFontScale(StringView("font.scale.body"), 1.0f),
        ui::UiThemeToken::MakeFontScale(StringView("font.scale.title"), 1.2f),
    };
    const ui::UiThemeToken highContrastTokens[10] = {
        ui::UiThemeToken::MakeColor(StringView("color.panel.bg"), 0x00u, 0x00u, 0x00u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.surface.bg"), 0x00u, 0x00u, 0x00u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.text.primary"), 0xFFu, 0xFFu, 0xFFu, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.text.secondary"), 0xFFu, 0xEEu, 0x00u, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.accent"), 0x00u, 0xFFu, 0xFFu, 0xFFu),
        ui::UiThemeToken::MakeColor(StringView("color.border"), 0xFFu, 0xFFu, 0xFFu, 0xFFu),
        ui::UiThemeToken::MakeSpacing(StringView("spacing.panel"), 18.0f),
        ui::UiThemeToken::MakeSpacing(StringView("spacing.gap"), 12.0f),
        ui::UiThemeToken::MakeFontScale(StringView("font.scale.body"), 1.2f),
        ui::UiThemeToken::MakeFontScale(StringView("font.scale.title"), 1.35f),
    };

    RegisterBuiltinThemeIfMissing(impl.uiWindowStack, StringView("default"), Span<const ui::UiThemeToken>(defaultTokens, 10u));
    RegisterBuiltinThemeIfMissing(impl.uiWindowStack, StringView("dark"), Span<const ui::UiThemeToken>(darkTokens, 10u));
    RegisterBuiltinThemeIfMissing(impl.uiWindowStack, StringView("nova-dark"),
                                  Span<const ui::UiThemeToken>(novaDarkTokens, 10u));
    RegisterBuiltinThemeIfMissing(impl.uiWindowStack, StringView("high_contrast"),
                                  Span<const ui::UiThemeToken>(highContrastTokens, 10u));

    if (impl.uiWindowStack.GetThemeState().activeThemeId.IsEmpty()) {
        const Result<void> prep = impl.uiWindowStack.PrepareThemeSwitch(StringView("default"));
        if (prep.IsOk()) {
            const Result<void> comm = impl.uiWindowStack.CommitThemeSwitch();
            if (comm.IsErr()) {
                impl.uiWindowStack.RollbackThemeSwitch();
            }
        } else {
            impl.uiWindowStack.RollbackThemeSwitch();
        }
    }

    if (sidecar != nullptr) {
        sidecar->themesBootstrapped = true;
    }
}

void ResetRuntimeUiComponentsForWorldChange(Runtime2DAppImpl& impl) noexcept {
    if (!impl.uiWindowStack.IsInitialized()) {
        return;
    }
    // 1. Discard any staged in-flight theme switch and unified UI hot-reload batch without disturbing live state.
    if (RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(&impl)) {
        if (sidecar->hotReloadBatch.active) {
            if (sidecar->hotReloadBatch.themePrepared) {
                impl.uiWindowStack.RollbackThemeSwitch();
            }
            for (size_t k = sidecar->hotReloadBatch.newlyRegisteredThemes.Size(); k > 0u; --k) {
                (void)impl.uiWindowStack.UnregisterTheme(
                    sidecar->hotReloadBatch.newlyRegisteredThemes.Data()[k - 1u].View());
            }
            sidecar->hotReloadBatch.Release();
        }
    }
    impl.uiWindowStack.RollbackThemeSwitch();

    // 2. Clear transient world toasts so expired/old world banners do not bleed into the new world.
    impl.uiWindowStack.ClearToasts();

    // 3. Close any active pending confirm dialogs (leaving regular HUD & non-confirm windows intact).
    bool closedConfirmDialog = false;
    const uint32_t depth = impl.uiWindowStack.GetStackDepth();
    FixedArray<ui::UiFixedText<64>, ui::UiWindowStack::kMaxWindowStackDepth> confirmIds{};
    uint32_t confirmCount = 0u;
    for (uint32_t i = depth; i > 0u; --i) {
        const StringView winId = impl.uiWindowStack.GetWindowIdAt(i - 1u);
        if (winId.IsEmpty()) {
            continue;
        }
        const Result<ui::UiConfirmDialogResult> res = impl.uiWindowStack.GetConfirmDialogResult(winId);
        if (res.IsOk() && res.Value().outcome == ui::UiConfirmOutcome::Pending &&
            confirmCount < ui::UiWindowStack::kMaxWindowStackDepth) {
            confirmIds[confirmCount++].Assign(winId);
        }
    }
    for (uint32_t i = 0u; i < confirmCount; ++i) {
        if (impl.uiWindowStack.CloseWindow(confirmIds[i].View()).IsOk()) {
            closedConfirmDialog = true;
        }
    }
    if (closedConfirmDialog && impl.renderer.IsInitialized()) {
        impl.renderer.InvalidateAllExternalTextureViews();
    }

    // 4. Reset runtime-tracked tab groups, world-scoped virtualized lists & chat logs,
    //    and prune script-owned virtual lists / chat logs bound to the outgoing world.
    if (RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(&impl)) {
        for (size_t i = 0u; i < sidecar->trackedTabs.Size(); ++i) {
            if (sidecar->trackedTabs[i].active) {
                (void)impl.uiWindowStack.UnregisterTabGroup(sidecar->trackedTabs[i].windowId.View(),
                                                            sidecar->trackedTabs[i].groupId.View());
                sidecar->trackedTabs[i] = TrackedTabGroupRef{};
            }
        }
        sidecar->ShutdownVirtualLists(true);
        sidecar->ShutdownChatLogs(true);
    }
    internal::PruneStaleScriptUiVirtualLists(&impl);
}

// Match tools/project_builder/nova_builder/profiles.py: ^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$ without '..'.
[[nodiscard]] bool IsValidProjectUiThemeId(StringView id) noexcept {
    if (id.IsEmpty() || id.Size() > 63u || id.Data() == nullptr) {
        return false;
    }
    const char first = id.Data()[0];
    const bool firstOk = (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') ||
                         (first >= '0' && first <= '9');
    if (!firstOk) {
        return false;
    }
    for (size_t i = 0u; i < id.Size(); ++i) {
        const char c = id.Data()[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
        if (c == '.' && i + 1u < id.Size() && id.Data()[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool ParseHexNibble(char c, uint8_t& out) noexcept {
    if (c >= '0' && c <= '9') {
        out = static_cast<uint8_t>(c - '0');
        return true;
    }
    if (c >= 'a' && c <= 'f') {
        out = static_cast<uint8_t>(10 + (c - 'a'));
        return true;
    }
    if (c >= 'A' && c <= 'F') {
        out = static_cast<uint8_t>(10 + (c - 'A'));
        return true;
    }
    return false;
}

[[nodiscard]] bool ParseHexColorRgba(StringView s, ui::UiThemeColor& out) noexcept {
    if (s.Data() == nullptr || (s.Size() != 7u && s.Size() != 9u) || s.Data()[0] != '#') {
        return false;
    }
    uint8_t bytes[4] = {0u, 0u, 0u, 255u};
    const size_t pairs = (s.Size() - 1u) / 2u;
    for (size_t i = 0u; i < pairs; ++i) {
        uint8_t hi = 0u;
        uint8_t lo = 0u;
        if (!ParseHexNibble(s.Data()[1u + i * 2u], hi) || !ParseHexNibble(s.Data()[2u + i * 2u], lo)) {
            return false;
        }
        bytes[i] = static_cast<uint8_t>((hi << 4u) | lo);
    }
    out = ui::UiThemeColor{bytes[0], bytes[1], bytes[2], bytes[3]};
    return true;
}

// Minimal, bounded, strictly zero-STL JSON cursor for project UI theme configuration.
struct UiThemeJsonCursor {
    const char* data = nullptr;
    size_t size = 0u;
    size_t pos = 0u;

    void SkipWs() noexcept {
        while (pos < size) {
            const char c = data[pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] bool Eof() noexcept {
        SkipWs();
        return pos >= size;
    }

    [[nodiscard]] char Peek() noexcept {
        SkipWs();
        return pos < size ? data[pos] : '\0';
    }

    [[nodiscard]] bool Consume(char expected) noexcept {
        SkipWs();
        if (pos < size && data[pos] == expected) {
            ++pos;
            return true;
        }
        return false;
    }

    [[nodiscard]] bool ParseString(String& out) noexcept {
        out.Clear();
        if (!Consume('"')) {
            return false;
        }
        while (pos < size) {
            const char c = data[pos++];
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20u) {
                return false;
            }
            if (c == '\\') {
                if (pos >= size) {
                    return false;
                }
                const char esc = data[pos++];
                char decoded = '\0';
                switch (esc) {
                    case '"': decoded = '"'; break;
                    case '\\': decoded = '\\'; break;
                    case '/': decoded = '/'; break;
                    case 'b': decoded = '\b'; break;
                    case 'f': decoded = '\f'; break;
                    case 'n': decoded = '\n'; break;
                    case 'r': decoded = '\r'; break;
                    case 't': decoded = '\t'; break;
                    default: return false;
                }
                if (!out.TryAppend(StringView(&decoded, 1u))) {
                    return false;
                }
            } else {
                if (!out.TryAppend(StringView(&c, 1u))) {
                    return false;
                }
            }
        }
        return false;
    }

    [[nodiscard]] bool ParseBool(bool& out) noexcept {
        SkipWs();
        if (pos + 4u <= size && memcmp(data + pos, "true", 4u) == 0) {
            pos += 4u;
            out = true;
            return true;
        }
        if (pos + 5u <= size && memcmp(data + pos, "false", 5u) == 0) {
            pos += 5u;
            out = false;
            return true;
        }
        return false;
    }

    [[nodiscard]] bool ParseNumber(double& out) noexcept {
        SkipWs();
        if (pos >= size) {
            return false;
        }
        const size_t start = pos;
        if (data[pos] == '-') {
            ++pos;
        }
        size_t digits = 0u;
        while (pos < size && data[pos] >= '0' && data[pos] <= '9') {
            ++pos;
            ++digits;
        }
        if (digits == 0u) {
            return false;
        }
        if (pos < size && data[pos] == '.') {
            ++pos;
            size_t frac = 0u;
            while (pos < size && data[pos] >= '0' && data[pos] <= '9') {
                ++pos;
                ++frac;
            }
            if (frac == 0u) {
                return false;
            }
        }
        if (pos < size && (data[pos] == 'e' || data[pos] == 'E')) {
            ++pos;
            if (pos < size && (data[pos] == '+' || data[pos] == '-')) {
                ++pos;
            }
            size_t expDigits = 0u;
            while (pos < size && data[pos] >= '0' && data[pos] <= '9') {
                ++pos;
                ++expDigits;
            }
            if (expDigits == 0u) {
                return false;
            }
        }
        const size_t len = pos - start;
        if (len == 0u || len >= 64u) {
            return false;
        }
        char buf[64]{};
        memcpy(buf, data + start, len);
        buf[len] = '\0';
        char* endPtr = nullptr;
        const double val = strtod(buf, &endPtr);
        if (endPtr != buf + len || !isfinite(val)) {
            return false;
        }
        out = val;
        return true;
    }

    [[nodiscard]] bool SkipValue(uint32_t depth = 0u) noexcept {
        if (depth > 32u) {
            return false;
        }
        const char ch = Peek();
        if (ch == '"') {
            ++pos;
            while (pos < size) {
                const char c = data[pos++];
                if (c == '"') {
                    return true;
                }
                if (static_cast<unsigned char>(c) < 0x20u) {
                    return false;
                }
                if (c == '\\') {
                    if (pos >= size) {
                        return false;
                    }
                    ++pos;
                }
            }
            return false;
        }
        if (ch == '{') {
            ++pos;
            if (Consume('}')) {
                return true;
            }
            while (true) {
                if (Peek() != '"' || !SkipValue(depth + 1u) || !Consume(':') || !SkipValue(depth + 1u)) {
                    return false;
                }
                if (Consume(',')) {
                    continue;
                }
                return Consume('}');
            }
        }
        if (ch == '[') {
            ++pos;
            if (Consume(']')) {
                return true;
            }
            while (true) {
                if (!SkipValue(depth + 1u)) {
                    return false;
                }
                if (Consume(',')) {
                    continue;
                }
                return Consume(']');
            }
        }
        if (ch == 't' && pos + 4u <= size && memcmp(data + pos, "true", 4u) == 0) {
            pos += 4u;
            return true;
        }
        if (ch == 'f' && pos + 5u <= size && memcmp(data + pos, "false", 5u) == 0) {
            pos += 5u;
            return true;
        }
        if (ch == 'n' && pos + 4u <= size && memcmp(data + pos, "null", 4u) == 0) {
            pos += 4u;
            return true;
        }
        double dummy = 0.0;
        return ParseNumber(dummy);
    }
};

struct ParsedProjectTheme {
    ui::UiFixedText<64> themeId{};
    Array<ui::UiThemeToken> tokens;
    String stylesheet;
    bool applyStylesheet = false;
    bool isInlineStylesheet = false;
    bool verifyCriticalHitTargets = true;

    explicit ParsedProjectTheme(AllocatorContext alloc) noexcept : tokens(alloc), stylesheet(alloc) {}
};

[[nodiscard]] bool ParseThemeTokenObject(UiThemeJsonCursor& cur, AllocatorContext alloc,
                                         ui::UiThemeToken& outTok) noexcept {
    if (!cur.Consume('{')) {
        return false;
    }
    String name(alloc);
    String kindStr(alloc);
    String valStr(alloc);
    bool hasName = false;
    bool hasKind = false;
    bool hasValStr = false;
    bool hasValNum = false;
    double valNum = 0.0;
    bool hasR = false;
    bool hasG = false;
    bool hasB = false;
    double rVal = 0.0;
    double gVal = 0.0;
    double bVal = 0.0;
    double aVal = 255.0;

    if (!cur.Consume('}')) {
        String key(alloc);
        while (true) {
            if (!cur.ParseString(key) || !cur.Consume(':')) {
                return false;
            }
            const StringView kv = key.View();
            if (kv == StringView("name")) {
                if (!cur.ParseString(name)) return false;
                hasName = true;
            } else if (kv == StringView("kind") || kv == StringView("type")) {
                if (!cur.ParseString(kindStr)) return false;
                hasKind = true;
            } else if (kv == StringView("value")) {
                if (cur.Peek() == '"') {
                    if (!cur.ParseString(valStr)) return false;
                    hasValStr = true;
                } else {
                    if (!cur.ParseNumber(valNum)) return false;
                    hasValNum = true;
                }
            } else if (kv == StringView("r")) {
                if (!cur.ParseNumber(rVal)) return false;
                hasR = true;
            } else if (kv == StringView("g")) {
                if (!cur.ParseNumber(gVal)) return false;
                hasG = true;
            } else if (kv == StringView("b")) {
                if (!cur.ParseNumber(bVal)) return false;
                hasB = true;
            } else if (kv == StringView("a")) {
                if (!cur.ParseNumber(aVal)) return false;
            } else {
                if (!cur.SkipValue(1u)) return false;
            }
            if (cur.Consume(',')) {
                continue;
            }
            if (!cur.Consume('}')) {
                return false;
            }
            break;
        }
    }

    if (!hasName || name.View().IsEmpty() || name.View().Size() >= 64u) {
        return false;
    }
    const StringView k = hasKind ? kindStr.View() : (hasValStr || hasR ? StringView("color") : StringView("spacing"));
    if (k == StringView("color")) {
        ui::UiThemeColor c{};
        if (hasValStr) {
            if (!ParseHexColorRgba(valStr.View(), c)) {
                return false;
            }
        } else if (hasR && hasG && hasB) {
            if (rVal < 0.0 || rVal > 255.0 || gVal < 0.0 || gVal > 255.0 || bVal < 0.0 || bVal > 255.0 ||
                aVal < 0.0 || aVal > 255.0) {
                return false;
            }
            c = ui::UiThemeColor{static_cast<uint8_t>(rVal), static_cast<uint8_t>(gVal),
                                 static_cast<uint8_t>(bVal), static_cast<uint8_t>(aVal)};
        } else {
            return false;
        }
        outTok = ui::UiThemeToken::MakeColor(name.View(), c.r, c.g, c.b, c.a);
        return true;
    }
    if (k == StringView("spacing") || k == StringView("spacingPx")) {
        if (!hasValNum) {
            return false;
        }
        outTok = ui::UiThemeToken::MakeSpacing(name.View(), static_cast<float>(valNum));
        return true;
    }
    if (k == StringView("fontScale") || k == StringView("font_scale")) {
        if (!hasValNum) {
            return false;
        }
        outTok = ui::UiThemeToken::MakeFontScale(name.View(), static_cast<float>(valNum));
        return true;
    }
    return false;
}

[[nodiscard]] bool ParseSingleProjectThemeObject(UiThemeJsonCursor& cur, AllocatorContext alloc,
                                                 ParsedProjectTheme& outTheme) noexcept {
    if (!cur.Consume('{')) {
        return false;
    }
    String key(alloc);
    String strVal(alloc);
    if (!cur.Consume('}')) {
        while (true) {
            if (!cur.ParseString(key) || !cur.Consume(':')) {
                return false;
            }
            const StringView kv = key.View();
            if (kv == StringView("id") || kv == StringView("themeId")) {
                if (!cur.ParseString(strVal) || !IsValidProjectUiThemeId(strVal.View())) {
                    return false;
                }
                outTheme.themeId.Assign(strVal.View());
            } else if (kv == StringView("stylesheet") || kv == StringView("rcss")) {
                if (!cur.ParseString(outTheme.stylesheet)) {
                    return false;
                }
                outTheme.applyStylesheet = !outTheme.stylesheet.View().IsEmpty();
            } else if (kv == StringView("inlineStylesheet")) {
                if (!cur.ParseBool(outTheme.isInlineStylesheet)) {
                    return false;
                }
            } else if (kv == StringView("verifyCriticalHitTargets")) {
                if (!cur.ParseBool(outTheme.verifyCriticalHitTargets)) {
                    return false;
                }
            } else if (kv == StringView("tokens")) {
                if (!cur.Consume('[')) {
                    return false;
                }
                if (!cur.Consume(']')) {
                    while (true) {
                        ui::UiThemeToken tok{};
                        if (!ParseThemeTokenObject(cur, alloc, tok)) {
                            return false;
                        }
                        if (outTheme.tokens.Size() >= outTheme.tokens.Capacity()) {
                            const size_t nextCap = outTheme.tokens.Capacity() == 0u ? 8u : outTheme.tokens.Capacity() * 2u;
                            if (!outTheme.tokens.Reserve(nextCap)) {
                                return false;
                            }
                        }
                        if (!outTheme.tokens.TryPushBack(tok)) {
                            return false;
                        }
                        if (cur.Consume(',')) {
                            continue;
                        }
                        if (!cur.Consume(']')) {
                            return false;
                        }
                        break;
                    }
                }
            } else {
                if (!cur.SkipValue(1u)) {
                    return false;
                }
            }
            if (cur.Consume(',')) {
                continue;
            }
            if (!cur.Consume('}')) {
                return false;
            }
            break;
        }
    }
    return !outTheme.themeId.IsEmpty();
}

[[nodiscard]] bool ParseUiThemeSectionFields(UiThemeJsonCursor& cur, AllocatorContext alloc,
                                             ui::UiFixedText<64>& outDefaultTheme, bool& outHasDefaultTheme,
                                             Array<ParsedProjectTheme>& outThemes) noexcept {
    if (!cur.Consume('{')) {
        return false;
    }
    if (cur.Consume('}')) {
        return true;
    }
    String key(alloc);
    String strVal(alloc);
    while (true) {
        if (!cur.ParseString(key) || !cur.Consume(':')) {
            return false;
        }
        const StringView kv = key.View();
        if (kv == StringView("defaultTheme")) {
            if (!cur.ParseString(strVal) || !IsValidProjectUiThemeId(strVal.View())) {
                return false;
            }
            outDefaultTheme.Assign(strVal.View());
            outHasDefaultTheme = true;
        } else if (kv == StringView("themes")) {
            if (!cur.Consume('[')) {
                return false;
            }
            if (!cur.Consume(']')) {
                while (true) {
                    ParsedProjectTheme parsed(alloc);
                    if (!ParseSingleProjectThemeObject(cur, alloc, parsed)) {
                        return false;
                    }
                    if (outThemes.Size() >= outThemes.Capacity()) {
                        const size_t nextCap = outThemes.Capacity() == 0u ? 4u : outThemes.Capacity() * 2u;
                        if (!outThemes.Reserve(nextCap)) {
                            return false;
                        }
                    }
                    if (!outThemes.TryPushBack(std::move(parsed))) {
                        return false;
                    }
                    if (cur.Consume(',')) {
                        continue;
                    }
                    if (!cur.Consume(']')) {
                        return false;
                    }
                    break;
                }
            }
        } else if (kv == StringView("ui")) {
            if (!ParseUiThemeSectionFields(cur, alloc, outDefaultTheme, outHasDefaultTheme, outThemes)) {
                return false;
            }
        } else {
            if (!cur.SkipValue(1u)) {
                return false;
            }
        }
        if (cur.Consume(',')) {
            continue;
        }
        return cur.Consume('}');
    }
}

[[nodiscard]] ui::UiThemeDescriptor BuildThemeDescriptorFromParsed(const ParsedProjectTheme& pt) noexcept {
    ui::UiThemeDescriptor desc{};
    desc.themeId = pt.themeId.View();
    desc.tokens = Span<const ui::UiThemeToken>(pt.tokens.Data(), pt.tokens.Size());
    desc.stylesheetPathOrContent = pt.stylesheet.View();
    desc.applyStylesheet = pt.applyStylesheet;
    desc.isInlineStylesheet = pt.isInlineStylesheet;
    desc.verifyCriticalHitTargets = pt.verifyCriticalHitTargets;
    return desc;
}

[[nodiscard]] Result<void> ValidateParsedThemeBasics(const ParsedProjectTheme& pt) noexcept {
    if (pt.themeId.IsEmpty() || pt.themeId.View().Size() >= 64u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid themeId", 160u));
    }
    if (pt.tokens.Size() > 128u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "theme token count exceeds max 128", 160u));
    }
    for (size_t i = 0u; i < pt.tokens.Size(); ++i) {
        for (size_t j = 0u; j < i; ++j) {
            if (pt.tokens.Data()[j].name.Equals(pt.tokens.Data()[i].name.View())) {
                return Result<void>::Failure(MakeRuntimeError(ErrorCode::DuplicateKey, "duplicate theme token name", 160u));
            }
        }
    }
    if (pt.applyStylesheet) {
        if (pt.stylesheet.View().IsEmpty()) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "empty theme stylesheet", 160u));
        }
        if (!pt.isInlineStylesheet && pt.stylesheet.View().Size() >= 128u) {
            return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "theme stylesheet path too long", 160u));
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] bool MakePreflightProbeThemeId(const ui::UiWindowStack& stack, ui::UiFixedText<64>& outProbeId) noexcept {
    char buf[64]{};
    for (uint32_t i = 0u; i < 64u; ++i) {
        const int n = snprintf(buf, sizeof(buf), "__nova_replace_preflight_%u", static_cast<unsigned>(i));
        if (n <= 0 || static_cast<size_t>(n) >= sizeof(buf)) {
            return false;
        }
        const StringView candidate(buf, static_cast<size_t>(n));
        if (!stack.HasTheme(candidate)) {
            outProbeId.Assign(candidate);
            return true;
        }
    }
    return false;
}

} // namespace

Result<void> MountRuntimeUiThemeConfigJson(Runtime2DApp& app, StringView themeConfigJsonUtf8) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "Runtime2DApp not initialized", 160u));
    }
    if (!impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 160u));
    }
    if (themeConfigJsonUtf8.IsEmpty() || themeConfigJsonUtf8.ContainsEmbeddedNul() ||
        !themeConfigJsonUtf8.CheckUtf8().IsValid()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI theme config JSON", 160u));
    }

    EnsureRuntimeUiThemesBootstrapped(*impl);

    UiThemeJsonCursor cur{themeConfigJsonUtf8.Data(), themeConfigJsonUtf8.Size(), 0u};
    ui::UiFixedText<64> defaultTheme{};
    bool hasDefaultTheme = false;
    Array<ParsedProjectTheme> parsedThemes(impl->uiAllocator);
    if (!ParseUiThemeSectionFields(cur, impl->uiAllocator, defaultTheme, hasDefaultTheme, parsedThemes) || !cur.Eof()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "malformed UI theme config JSON", 160u));
    }

    // Reject duplicate theme IDs within the same batch before touching UiWindowStack.
    for (size_t i = 0u; i < parsedThemes.Size(); ++i) {
        for (size_t j = 0u; j < i; ++j) {
            if (parsedThemes.Data()[i].themeId.Equals(parsedThemes.Data()[j].themeId.View())) {
                return Result<void>::Failure(
                    MakeRuntimeError(ErrorCode::AlreadyExists, "duplicate themeId in UI theme config JSON", 160u));
            }
        }
    }

    // Detect if the batch updates the currently active theme ID in-place (CORE-49 G-01b).
    const ui::UiFixedText<64> activeThemeId = impl->uiWindowStack.GetThemeState().activeThemeId;
    size_t activeReplaceIdx = parsedThemes.Size();
    for (size_t i = 0u; i < parsedThemes.Size(); ++i) {
        if (!activeThemeId.IsEmpty() && parsedThemes.Data()[i].themeId.Equals(activeThemeId.View())) {
            activeReplaceIdx = i;
            break;
        }
    }
    if (activeReplaceIdx < parsedThemes.Size()) {
        const Result<void> basicCheck = ValidateParsedThemeBasics(parsedThemes.Data()[activeReplaceIdx]);
        if (basicCheck.IsErr()) {
            return basicCheck;
        }
    }

    // Atomically register all newly parsed non-active themes; unregister them on ANY registration or activation failure (CORE-49 G-01a).
    Array<ui::UiFixedText<64>> newlyRegistered(impl->uiAllocator);
    if (!parsedThemes.IsEmpty() && !newlyRegistered.Reserve(parsedThemes.Size())) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "theme batch reserve OOM", 160u));
    }
    auto rollbackNewlyRegistered = [&]() noexcept {
        for (size_t k = newlyRegistered.Size(); k > 0u; --k) {
            (void)impl->uiWindowStack.UnregisterTheme(newlyRegistered.Data()[k - 1u].View());
        }
    };
    for (size_t i = 0u; i < parsedThemes.Size(); ++i) {
        if (i == activeReplaceIdx) {
            continue;
        }
        const ParsedProjectTheme& pt = parsedThemes.Data()[i];
        const ui::UiThemeDescriptor desc = BuildThemeDescriptorFromParsed(pt);
        const Result<void> regRes = impl->uiWindowStack.RegisterTheme(desc);
        if (regRes.IsErr()) {
            rollbackNewlyRegistered();
            return regRes;
        }
        (void)newlyRegistered.TryPushBack(pt.themeId);
    }

    const bool inPlaceActiveReplace =
        (activeReplaceIdx < parsedThemes.Size()) && (!hasDefaultTheme || defaultTheme.Equals(activeThemeId.View()));
    if (inPlaceActiveReplace) {
        // Transactional in-place ReplaceTheme on the currently active theme ID:
        // preserves prior active theme atomically on invalid stylesheet/token/hit-target failure!
        const ui::UiThemeDescriptor activeDesc = BuildThemeDescriptorFromParsed(parsedThemes.Data()[activeReplaceIdx]);
        const Result<void> repRes = impl->uiWindowStack.ReplaceTheme(activeDesc);
        if (repRes.IsErr()) {
            rollbackNewlyRegistered();
            impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Ui"), StringView("rt.theme_switch_rejected"),
                           repRes.GetError().message, repRes.GetError().code);
            return repRes;
        }
        if (impl->renderer.IsInitialized()) {
            impl->renderer.InvalidateAllExternalTextureViews();
        }
        impl->CancelHudPress();
        (void)impl->uiWindowStack.Update(0.0);
        impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Ui"), StringView("rt.theme_applied"),
                       activeThemeId.View());
        return Result<void>::Success();
    }

    if (hasDefaultTheme) {
        const Result<void> prep = impl->uiWindowStack.PrepareThemeSwitch(defaultTheme.View());
        if (prep.IsErr()) {
            impl->uiWindowStack.RollbackThemeSwitch();
            rollbackNewlyRegistered();
            impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Ui"), StringView("rt.theme_switch_rejected"),
                           prep.GetError().message, prep.GetError().code);
            return prep;
        }
        const Result<void> comm = impl->uiWindowStack.CommitThemeSwitch();
        if (comm.IsErr()) {
            impl->uiWindowStack.RollbackThemeSwitch();
            rollbackNewlyRegistered();
            impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Ui"), StringView("rt.theme_switch_rejected"),
                           comm.GetError().message, comm.GetError().code);
            return comm;
        }
        if (activeReplaceIdx < parsedThemes.Size()) {
            const ui::UiThemeDescriptor oldActiveDesc =
                BuildThemeDescriptorFromParsed(parsedThemes.Data()[activeReplaceIdx]);
            (void)impl->uiWindowStack.ReplaceTheme(oldActiveDesc);
        }
        if (impl->renderer.IsInitialized()) {
            impl->renderer.InvalidateAllExternalTextureViews();
        }
        impl->CancelHudPress();
        (void)impl->uiWindowStack.Update(0.0);
        impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Ui"), StringView("rt.theme_applied"),
                       defaultTheme.View());
    }
    return Result<void>::Success();
}

namespace {

[[nodiscard]] uint32_t ReadBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24u) | (static_cast<uint32_t>(p[1]) << 16u) |
           (static_cast<uint32_t>(p[2]) << 8u) | static_cast<uint32_t>(p[3]);
}

[[nodiscard]] uint16_t ReadBe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8u) | static_cast<uint16_t>(p[1]));
}

[[nodiscard]] bool HasValidFontContainerHeader(Span<const uint8_t> bytes) noexcept {
    if (bytes.Data() == nullptr || bytes.Size() < 12u) {
        return false;
    }
    const uint32_t tag = ReadBe32(bytes.Data());
    // SFNT TrueType (0x00010000 / 'true') or OpenType CFF ('OTTO').
    if (tag == 0x00010000u || tag == 0x74727565u || tag == 0x4F54544Fu) {
        const uint16_t numTables = ReadBe16(bytes.Data() + 4u);
        if (numTables == 0u) {
            return false;
        }
        const size_t minDirBytes = 12u + static_cast<size_t>(numTables) * 16u;
        return bytes.Size() >= minDirBytes;
    }
    // TrueType Collection ('ttcf').
    if (tag == 0x74746366u) {
        if (bytes.Size() < 16u) {
            return false;
        }
        const uint32_t numFonts = ReadBe32(bytes.Data() + 8u);
        if (numFonts == 0u || numFonts > 1024u) {
            return false;
        }
        return bytes.Size() >= 12u + static_cast<size_t>(numFonts) * 4u;
    }
    // WOFF ('wOFF') or WOFF2 ('wOF2').
    if (tag == 0x774F4646u || tag == 0x774F4632u) {
        const size_t minHdr = (tag == 0x774F4646u) ? 44u : 48u;
        if (bytes.Size() < minHdr) {
            return false;
        }
        const uint32_t declaredLen = ReadBe32(bytes.Data() + 8u);
        const uint16_t numTables = ReadBe16(bytes.Data() + 12u);
        return numTables > 0u && declaredLen >= minHdr && static_cast<size_t>(declaredLen) <= bytes.Size();
    }
    return false;
}

[[nodiscard]] bool IsValidUiHotReloadAssetPath(StringView p) noexcept {
    if (p.IsEmpty() || p.Size() >= 128u || p.Data() == nullptr || p.ContainsEmbeddedNul() ||
        !p.CheckUtf8().IsValid()) {
        return false;
    }
    size_t pos = 0u;
    while (pos < p.Size()) {
        size_t next = pos;
        while (next < p.Size() && p.Data()[next] != '/' && p.Data()[next] != '\\') {
            ++next;
        }
        if (next - pos == 2u && p.Data()[pos] == '.' && p.Data()[pos + 1u] == '.') {
            return false;
        }
        pos = next + 1u;
    }
    return true;
}

} // namespace

// Unified {Theme, Font, Atlas} two-phase atomic UI asset hot-reload coordinator (CORE-49 G-04).
// All theme JSON, font container/rasterizer probes, and atlas RGBA8 bounds are validated & staged
// before ANY live UI state mutates; any failure rolls back cleanly with zero leaks.
Result<uint64_t> BeginRuntimeUiAssetHotReloadBatch(
    Runtime2DApp& app, StringView themeConfigJsonUtf8, StringView targetThemeId, StringView fontFamily,
    Span<const uint8_t> fontBytes, uint16_t fontWeight, bool fontItalic, bool fontFallback,
    ui::IGlyphRasterizer* candidateRasterizer, Span<const StringView> atlasPaths, Span<const uint32_t> atlasWidths,
    Span<const uint32_t> atlasHeights, Span<const Span<const uint8_t>> atlasRgbaSpans,
    Span<const StringView> retireAtlasPaths) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized() || !impl->uiSystem.IsInitialized()) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI system unavailable", 169u));
    }
    EnsureRuntimeUiThemesBootstrapped(*impl);
    RuntimeUiComponentSidecar* sidecar = EnsureUiComponentSidecar(impl);
    if (sidecar == nullptr) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "UI sidecar table full", 169u));
    }
    if (sidecar->hotReloadBatch.active) {
        return Result<uint64_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "UI hot-reload batch already active", 169u));
    }

    // 1. Validate atlas spans & RGBA8 pixel bounds (including tail item) BEFORE touching any live state.
    if (atlasPaths.Size() != atlasWidths.Size() || atlasPaths.Size() != atlasHeights.Size() ||
        atlasPaths.Size() != atlasRgbaSpans.Size()) {
        return Result<uint64_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "mismatched UI atlas batch span lengths", 169u));
    }
    if (atlasPaths.Size() > 16u || retireAtlasPaths.Size() > 16u) {
        return Result<uint64_t>::Failure(
            MakeRuntimeError(ErrorCode::OutOfCapacity, "UI atlas hot-reload batch exceeds max 16 entries", 169u));
    }
    for (size_t i = 0u; i < atlasPaths.Size(); ++i) {
        if (!IsValidUiHotReloadAssetPath(atlasPaths[i])) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI atlas path in hot-reload batch", 169u));
        }
        for (size_t j = 0u; j < i; ++j) {
            if (atlasPaths[i] == atlasPaths[j]) {
                return Result<uint64_t>::Failure(
                    MakeRuntimeError(ErrorCode::DuplicateKey, "duplicate UI atlas path in hot-reload batch", 169u));
            }
        }
        const uint32_t w = atlasWidths[i];
        const uint32_t h = atlasHeights[i];
        if (w == 0u || h == 0u || w > static_cast<uint32_t>(INT32_MAX) || h > static_cast<uint32_t>(INT32_MAX) ||
            w > (SIZE_MAX / 4u) / h) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI atlas dimensions in hot-reload batch", 169u));
        }
        const size_t expected = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
        if (atlasRgbaSpans[i].Data() == nullptr || atlasRgbaSpans[i].Size() < expected) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::BufferTooSmall, "truncated UI atlas RGBA8 bytes in hot-reload batch", 169u));
        }
    }
    for (size_t i = 0u; i < retireAtlasPaths.Size(); ++i) {
        if (!IsValidUiHotReloadAssetPath(retireAtlasPaths[i])) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid retired UI atlas path", 169u));
        }
    }

    // 2. Pre-validate candidate font container header & candidate glyph rasterizer BEFORE touching any live state.
    const bool hasFontPayload = !fontFamily.IsEmpty() || !fontBytes.IsEmpty();
    if (hasFontPayload) {
        if (fontFamily.IsEmpty() || fontFamily.Size() >= 64u || fontFamily.ContainsEmbeddedNul() ||
            !fontFamily.CheckUtf8().IsValid()) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid font family in hot-reload batch", 169u));
        }
        if (!HasValidFontContainerHeader(fontBytes)) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::IncompatibleContent, "corrupt or unsupported font header in hot-reload batch", 169u));
        }
    }
    if (candidateRasterizer != nullptr) {
        ui::GlyphRasterizeRequest probeReq{};
        probeReq.family = !fontFamily.IsEmpty() ? fontFamily : StringView("NovaCJK");
        probeReq.fontFamilyHash =
            static_cast<uint32_t>(Hash64(probeReq.family.Data(), probeReq.family.Size(), UINT64_C(0x5549)));
        probeReq.codepoint = static_cast<uint32_t>('A');
        probeReq.pixelSize = 16u;
        probeReq.weight = fontWeight != 0u ? fontWeight : 400u;
        probeReq.scale = 1.0f;
        probeReq.style = fontItalic ? 1u : 0u;
        uint8_t probePixels[64u * 64u]{};
        ui::RasterizedGlyphInfo probeInfo{};
        if (!candidateRasterizer->RasterizeGlyph(probeReq, Span<uint8_t>(probePixels, sizeof(probePixels)), probeInfo) ||
            probeInfo.hostFailed) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::InvalidState, "candidate font rasterizer failed pre-commit probe", 169u));
        }
    }

    // 3. Parse optional theme JSON & validate targetThemeId BEFORE registering any theme.
    ui::UiFixedText<64> parsedDefaultTheme{};
    bool hasParsedDefaultTheme = false;
    Array<ParsedProjectTheme> parsedThemes(impl->uiAllocator);
    if (!themeConfigJsonUtf8.IsEmpty()) {
        if (themeConfigJsonUtf8.ContainsEmbeddedNul() || !themeConfigJsonUtf8.CheckUtf8().IsValid()) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI theme config JSON", 169u));
        }
        UiThemeJsonCursor cur{themeConfigJsonUtf8.Data(), themeConfigJsonUtf8.Size(), 0u};
        if (!ParseUiThemeSectionFields(cur, impl->uiAllocator, parsedDefaultTheme, hasParsedDefaultTheme,
                                       parsedThemes) ||
            !cur.Eof()) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "malformed UI theme config JSON", 169u));
        }
        for (size_t i = 0u; i < parsedThemes.Size(); ++i) {
            for (size_t j = 0u; j < i; ++j) {
                if (parsedThemes.Data()[i].themeId.Equals(parsedThemes.Data()[j].themeId.View())) {
                    return Result<uint64_t>::Failure(
                        MakeRuntimeError(ErrorCode::AlreadyExists, "duplicate themeId in hot-reload batch", 169u));
                }
            }
        }
    }

    ui::UiFixedText<64> effectiveTargetTheme{};
    if (!targetThemeId.IsEmpty()) {
        if (!IsValidProjectUiThemeId(targetThemeId)) {
            return Result<uint64_t>::Failure(
                MakeRuntimeError(ErrorCode::InvalidArgument, "invalid targetThemeId in hot-reload batch", 169u));
        }
        effectiveTargetTheme.Assign(targetThemeId);
    } else if (hasParsedDefaultTheme) {
        effectiveTargetTheme = parsedDefaultTheme;
    }

    // 4. Stage deep copies of theme replacement, font bytes, atlas RGBA8 payloads, and retirement paths into the batch.
    const ui::UiThemeState initialThemeState = impl->uiWindowStack.GetThemeState();
    const ui::UiFixedText<64> activeThemeId = initialThemeState.activeThemeId;
    size_t activeReplaceIdx = parsedThemes.Size();
    for (size_t i = 0u; i < parsedThemes.Size(); ++i) {
        if (!activeThemeId.IsEmpty() && parsedThemes.Data()[i].themeId.Equals(activeThemeId.View())) {
            activeReplaceIdx = i;
            break;
        }
    }
    if (activeReplaceIdx < parsedThemes.Size()) {
        const Result<void> basicCheck = ValidateParsedThemeBasics(parsedThemes.Data()[activeReplaceIdx]);
        if (basicCheck.IsErr()) {
            return Result<uint64_t>::Failure(basicCheck.GetError());
        }
    }
    const bool isInPlaceActiveReplace =
        (activeReplaceIdx < parsedThemes.Size()) &&
        (effectiveTargetTheme.IsEmpty() || effectiveTargetTheme.Equals(activeThemeId.View()));

    StagedUiHotReloadBatch staged{};
    staged.newlyRegisteredThemes = Array<ui::UiFixedText<64>>(impl->uiAllocator);
    staged.activeReplaceTokens = Array<ui::UiThemeToken>(impl->uiAllocator);
    staged.activeReplaceStylesheet = String(impl->uiAllocator);
    staged.fontBytes = Array<uint8_t>(impl->uiAllocator);
    staged.atlases = Array<StagedUiHotReloadAtlas>(impl->uiAllocator);
    staged.retireAtlasPaths = Array<ui::UiFixedText<128>>(impl->uiAllocator);

    auto abortBatch = [&](Error err) noexcept -> Result<uint64_t> {
        if (staged.themePrepared) {
            impl->uiWindowStack.RollbackThemeSwitch();
        }
        for (size_t k = staged.newlyRegisteredThemes.Size(); k > 0u; --k) {
            (void)impl->uiWindowStack.UnregisterTheme(staged.newlyRegisteredThemes.Data()[k - 1u].View());
        }
        staged.Release();
        return Result<uint64_t>::Failure(err);
    };

    if (!parsedThemes.IsEmpty() && !staged.newlyRegisteredThemes.Reserve(parsedThemes.Size())) {
        return abortBatch(MakeRuntimeError(ErrorCode::OutOfMemory, "hot-reload theme tracking OOM", 169u));
    }
    if (activeReplaceIdx < parsedThemes.Size()) {
        const ParsedProjectTheme& pt = parsedThemes.Data()[activeReplaceIdx];
        staged.hasActiveThemeReplacement = true;
        staged.stagedActiveThemeGeneration = initialThemeState.themeGeneration;
        staged.activeReplaceThemeId = pt.themeId;
        staged.activeReplaceApplyStylesheet = pt.applyStylesheet;
        staged.activeReplaceIsInlineStylesheet = pt.isInlineStylesheet;
        staged.activeReplaceVerifyCriticalHitTargets = pt.verifyCriticalHitTargets;
        if (!pt.tokens.IsEmpty()) {
            if (!staged.activeReplaceTokens.Reserve(pt.tokens.Size())) {
                return abortBatch(MakeRuntimeError(ErrorCode::OutOfMemory, "hot-reload active theme tokens OOM", 169u));
            }
            for (size_t i = 0u; i < pt.tokens.Size(); ++i) {
                (void)staged.activeReplaceTokens.TryPushBack(pt.tokens.Data()[i]);
            }
        }
        if (pt.applyStylesheet && !staged.activeReplaceStylesheet.TryAssign(pt.stylesheet.View())) {
            return abortBatch(MakeRuntimeError(ErrorCode::OutOfMemory, "hot-reload active theme stylesheet OOM", 169u));
        }
    }
    if (hasFontPayload) {
        if (!staged.fontBytes.Reserve(fontBytes.Size())) {
            return abortBatch(MakeRuntimeError(ErrorCode::OutOfMemory, "hot-reload font staging OOM", 169u));
        }
        for (size_t i = 0u; i < fontBytes.Size(); ++i) {
            (void)staged.fontBytes.TryPushBack(fontBytes[i]);
        }
        staged.hasFont = true;
        staged.fontFamily.Assign(fontFamily);
        staged.fontWeight = fontWeight != 0u ? fontWeight : 400u;
        staged.fontItalic = fontItalic;
        staged.fontFallback = fontFallback;
    }
    staged.candidateRasterizer = candidateRasterizer;

    if (!atlasPaths.IsEmpty()) {
        if (!staged.atlases.Reserve(atlasPaths.Size())) {
            return abortBatch(MakeRuntimeError(ErrorCode::OutOfMemory, "hot-reload atlas table OOM", 169u));
        }
        for (size_t i = 0u; i < atlasPaths.Size(); ++i) {
            const size_t expected = static_cast<size_t>(atlasWidths[i]) * static_cast<size_t>(atlasHeights[i]) * 4u;
            StagedUiHotReloadAtlas item(impl->uiAllocator);
            item.path.Assign(atlasPaths[i]);
            item.width = atlasWidths[i];
            item.height = atlasHeights[i];
            if (!item.rgba.Reserve(expected)) {
                return abortBatch(MakeRuntimeError(ErrorCode::OutOfMemory, "hot-reload atlas pixels OOM", 169u));
            }
            for (size_t b = 0u; b < expected; ++b) {
                (void)item.rgba.TryPushBack(atlasRgbaSpans[i][b]);
            }
            if (!staged.atlases.TryPushBack(std::move(item))) {
                return abortBatch(MakeRuntimeError(ErrorCode::OutOfMemory, "hot-reload atlas push OOM", 169u));
            }
        }
    }
    if (!retireAtlasPaths.IsEmpty()) {
        if (!staged.retireAtlasPaths.Reserve(retireAtlasPaths.Size())) {
            return abortBatch(MakeRuntimeError(ErrorCode::OutOfMemory, "hot-reload retire path OOM", 169u));
        }
        for (size_t i = 0u; i < retireAtlasPaths.Size(); ++i) {
            ui::UiFixedText<128> rp{};
            rp.Assign(retireAtlasPaths[i]);
            (void)staged.retireAtlasPaths.TryPushBack(rp);
        }
    }

    // 5. Register candidate non-active themes and validate theme switch/in-place replace (rolls back on ANY error).
    for (size_t i = 0u; i < parsedThemes.Size(); ++i) {
        if (i == activeReplaceIdx) {
            continue;
        }
        const ParsedProjectTheme& pt = parsedThemes.Data()[i];
        const ui::UiThemeDescriptor desc = BuildThemeDescriptorFromParsed(pt);
        const Result<void> regRes = impl->uiWindowStack.RegisterTheme(desc);
        if (regRes.IsErr()) {
            return abortBatch(regRes.GetError());
        }
        (void)staged.newlyRegisteredThemes.TryPushBack(pt.themeId);
    }

    if (isInPlaceActiveReplace) {
        // Preflight in-place active theme replacement via an isolated temporary probe theme so Begin
        // rejects bad stylesheet/token/hit-target without mutating ANY live DOM or theme state (CORE-49 G-01b).
        if (initialThemeState.hasPendingSwitch) {
            return abortBatch(
                MakeRuntimeError(ErrorCode::InvalidState, "cannot replace active theme while switch is pending", 169u));
        }
        ui::UiFixedText<64> probeId{};
        if (!MakePreflightProbeThemeId(impl->uiWindowStack, probeId)) {
            return abortBatch(MakeRuntimeError(ErrorCode::OutOfCapacity, "preflight theme ID unavailable", 169u));
        }
        ui::UiThemeDescriptor probeDesc{};
        probeDesc.themeId = probeId.View();
        probeDesc.tokens =
            Span<const ui::UiThemeToken>(staged.activeReplaceTokens.Data(), staged.activeReplaceTokens.Size());
        probeDesc.stylesheetPathOrContent = staged.activeReplaceStylesheet.View();
        probeDesc.applyStylesheet = staged.activeReplaceApplyStylesheet;
        probeDesc.isInlineStylesheet = staged.activeReplaceIsInlineStylesheet;
        probeDesc.verifyCriticalHitTargets = staged.activeReplaceVerifyCriticalHitTargets;

        const Result<void> probeReg = impl->uiWindowStack.RegisterTheme(probeDesc);
        if (probeReg.IsErr()) {
            return abortBatch(probeReg.GetError());
        }
        const Result<void> probePrep = impl->uiWindowStack.PrepareThemeSwitch(probeId.View());
        impl->uiWindowStack.RollbackThemeSwitch();
        (void)impl->uiWindowStack.UnregisterTheme(probeId.View());
        if (probePrep.IsErr()) {
            return abortBatch(probePrep.GetError());
        }
        staged.themePrepared = false;
        staged.targetThemeId = activeThemeId;
    } else if (!effectiveTargetTheme.IsEmpty()) {
        const Result<void> prep = impl->uiWindowStack.PrepareThemeSwitch(effectiveTargetTheme.View());
        if (prep.IsErr()) {
            impl->uiWindowStack.RollbackThemeSwitch();
            return abortBatch(prep.GetError());
        }
        staged.themePrepared = true;
        staged.targetThemeId = effectiveTargetTheme;
    }

    staged.ticket = sidecar->nextHotReloadTicket++;
    if (staged.ticket == 0u) {
        staged.ticket = sidecar->nextHotReloadTicket++;
    }
    staged.active = true;
    sidecar->hotReloadBatch = std::move(staged);
    return Result<uint64_t>::Success(sidecar->hotReloadBatch.ticket);
}

Result<void> RollbackRuntimeUiAssetHotReloadBatch(Runtime2DApp& app, uint64_t batchTicket) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI system unavailable", 169u));
    }
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || !sidecar->hotReloadBatch.active || batchTicket == 0u ||
        sidecar->hotReloadBatch.ticket != batchTicket) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::StaleLease, "stale or inactive UI hot-reload batch ticket", 169u));
    }
    if (sidecar->hotReloadBatch.themePrepared) {
        impl->uiWindowStack.RollbackThemeSwitch();
    }
    for (size_t k = sidecar->hotReloadBatch.newlyRegisteredThemes.Size(); k > 0u; --k) {
        (void)impl->uiWindowStack.UnregisterTheme(
            sidecar->hotReloadBatch.newlyRegisteredThemes.Data()[k - 1u].View());
    }
    sidecar->hotReloadBatch.Release();
    return Result<void>::Success();
}

Result<void> CommitRuntimeUiAssetHotReloadBatch(Runtime2DApp& app, uint64_t batchTicket) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized() || !impl->uiSystem.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI system unavailable", 169u));
    }
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || !sidecar->hotReloadBatch.active || batchTicket == 0u ||
        sidecar->hotReloadBatch.ticket != batchTicket) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::StaleLease, "stale or inactive UI hot-reload batch ticket", 169u));
    }

    StagedUiHotReloadBatch batch = std::move(sidecar->hotReloadBatch);
    sidecar->hotReloadBatch.Release();

    auto abortCommit = [&](Error err) noexcept -> Result<void> {
        if (batch.themePrepared) {
            impl->uiWindowStack.RollbackThemeSwitch();
        }
        for (size_t k = batch.newlyRegisteredThemes.Size(); k > 0u; --k) {
            (void)impl->uiWindowStack.UnregisterTheme(batch.newlyRegisteredThemes.Data()[k - 1u].View());
        }
        batch.Release();
        return Result<void>::Failure(err);
    };

    auto buildActiveReplaceDesc = [&]() noexcept -> ui::UiThemeDescriptor {
        ui::UiThemeDescriptor desc{};
        desc.themeId = batch.activeReplaceThemeId.View();
        desc.tokens = Span<const ui::UiThemeToken>(batch.activeReplaceTokens.Data(), batch.activeReplaceTokens.Size());
        desc.stylesheetPathOrContent = batch.activeReplaceStylesheet.View();
        desc.applyStylesheet = batch.activeReplaceApplyStylesheet;
        desc.isInlineStylesheet = batch.activeReplaceIsInlineStylesheet;
        desc.verifyCriticalHitTargets = batch.activeReplaceVerifyCriticalHitTargets;
        return desc;
    };

    // 1. Commit theme transition FIRST (before mutating fonts/atlases) so any StaleLease or
    //    in-place ReplaceTheme rejection preserves prior active theme, fonts, and atlases atomically!
    if (batch.hasActiveThemeReplacement && !batch.themePrepared) {
        const ui::UiThemeState curState = impl->uiWindowStack.GetThemeState();
        if (curState.hasPendingSwitch || curState.themeGeneration != batch.stagedActiveThemeGeneration ||
            !curState.activeThemeId.Equals(batch.activeReplaceThemeId.View())) {
            return abortCommit(
                MakeRuntimeError(ErrorCode::StaleLease, "active theme drifted before hot-reload commit", 169u));
        }
        const ui::UiThemeDescriptor replaceDesc = buildActiveReplaceDesc();
        const Result<void> repRes = impl->uiWindowStack.ReplaceTheme(replaceDesc);
        if (repRes.IsErr()) {
            return abortCommit(repRes.GetError());
        }
    } else if (batch.themePrepared) {
        const Result<void> comm = impl->uiWindowStack.CommitThemeSwitch();
        if (comm.IsErr()) {
            return abortCommit(comm.GetError());
        }
        if (batch.hasActiveThemeReplacement) {
            const ui::UiThemeDescriptor oldActiveDesc = buildActiveReplaceDesc();
            (void)impl->uiWindowStack.ReplaceTheme(oldActiveDesc);
        }
    }

    // 2. Apply validated font face & rasterizer (bumping font versions & marking active contexts dirty).
    bool fontChanged = false;
    if (batch.hasFont) {
        const Result<void> fontRes = impl->uiSystem.LoadFontFaceFromMemory(
            batch.fontFamily.View(), batch.fontBytes.AsSpan(), batch.fontWeight, batch.fontItalic, batch.fontFallback);
        if (fontRes.IsErr()) {
            return abortCommit(fontRes.GetError());
        }
        fontChanged = true;
    }
    if (batch.candidateRasterizer != nullptr) {
        impl->uiSystem.SetRasterizer(batch.candidateRasterizer);
        fontChanged = true;
    }
    if (fontChanged) {
        impl->uiSystem.InvalidateCodepointAndBumpFonts(static_cast<uint32_t>('A'));
    }

    // 3. Apply staged UI atlases (in-place RmlUi texture cache release + GPU retirement via G-03) and retire old paths.
    for (size_t i = 0u; i < batch.atlases.Size(); ++i) {
        const StagedUiHotReloadAtlas& a = batch.atlases.Data()[i];
        const Result<void> texRes =
            impl->uiSystem.RegisterTextureAsset(a.path.View(), a.width, a.height, a.rgba.AsSpan());
        if (texRes.IsErr()) {
            return abortCommit(texRes.GetError());
        }
    }
    for (size_t i = 0u; i < batch.retireAtlasPaths.Size(); ++i) {
        impl->uiSystem.UnregisterTextureAsset(batch.retireAtlasPaths.Data()[i].View());
    }

    if (impl->renderer.IsInitialized()) {
        impl->renderer.InvalidateAllExternalTextureViews();
    }
    impl->CancelHudPress();
    (void)impl->uiWindowStack.Update(0.0);
    ++sidecar->hotReloadCommits;
    impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Ui"), StringView("rt.ui_hot_reload_committed"),
                   batch.targetThemeId.View());
    batch.Release();
    return Result<void>::Success();
}

Result<void> ApplyRuntimeUiAssetHotReloadBatch(
    Runtime2DApp& app, StringView themeConfigJsonUtf8, StringView targetThemeId, StringView fontFamily,
    Span<const uint8_t> fontBytes, uint16_t fontWeight, bool fontItalic, bool fontFallback,
    ui::IGlyphRasterizer* candidateRasterizer, Span<const StringView> atlasPaths, Span<const uint32_t> atlasWidths,
    Span<const uint32_t> atlasHeights, Span<const Span<const uint8_t>> atlasRgbaSpans,
    Span<const StringView> retireAtlasPaths) noexcept {
    const Result<uint64_t> begun = BeginRuntimeUiAssetHotReloadBatch(
        app, themeConfigJsonUtf8, targetThemeId, fontFamily, fontBytes, fontWeight, fontItalic, fontFallback,
        candidateRasterizer, atlasPaths, atlasWidths, atlasHeights, atlasRgbaSpans, retireAtlasPaths);
    if (begun.IsErr()) {
        return begun.GetError();
    }
    return CommitRuntimeUiAssetHotReloadBatch(app, begun.Value());
}

ui::UiRenderStats QueryRuntimeUiRenderStats(const Runtime2DApp& app) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiSystem.IsInitialized()) {
        return ui::UiRenderStats{};
    }
    return impl->uiSystem.GetRenderStats();
}

int32_t QueryRuntimeUiPrimaryFontVersion(const Runtime2DApp& app, int32_t pixelSize) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiSystem.IsInitialized()) {
        return 0;
    }
    return impl->uiSystem.GetPrimaryFontVersion(pixelSize);
}

Result<void> RegisterRuntimeUiTextureAsset(Runtime2DApp& app, StringView path, uint32_t width, uint32_t height,
                                           Span<const uint8_t> rgbaPixels) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiSystem.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI system unavailable", 169u));
    }
    return impl->uiSystem.RegisterTextureAsset(path, width, height, rgbaPixels);
}

void UnregisterRuntimeUiTextureAsset(Runtime2DApp& app, StringView path) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl != nullptr && impl->uiEnabled && impl->uiSystem.IsInitialized()) {
        impl->uiSystem.UnregisterTextureAsset(path);
    }
}

uint64_t QueryRuntimeUiLastFrameDrawSignature(const Runtime2DApp& app, uint32_t* outDrawCount,
                                              uint64_t* outFirstImageTexHandle) noexcept {
    if (outDrawCount != nullptr) {
        *outDrawCount = 0u;
    }
    if (outFirstImageTexHandle != nullptr) {
        *outFirstImageTexHandle = 0u;
    }
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiSystem.IsInitialized()) {
        return 0u;
    }
    const Span<const ui::UiDrawRecord> draws = impl->uiSystem.LastFrameDraws();
    if (outDrawCount != nullptr) {
        *outDrawCount = static_cast<uint32_t>(draws.Size());
    }
    HashBuilder hb;
    hb.U32(static_cast<uint32_t>(draws.Size()));
    for (size_t i = 0u; i < draws.Size(); ++i) {
        const ui::UiDrawRecord& d = draws[i];
        hb.U64(d.textureHandle);
        hb.U64(d.rhiTexture.value);
        hb.U32(d.vertexCount);
        hb.U32(d.indexCount);
        hb.F32(d.translationX);
        hb.F32(d.translationY);
        if (outFirstImageTexHandle != nullptr && *outFirstImageTexHandle == 0u && d.textureHandle != 0u &&
            d.vertexCount == 4u && d.indexCount == 6u) {
            *outFirstImageTexHandle = d.textureHandle;
        }
    }
    return hb.Finish();
}

Result<void> RegisterRuntimeUiTheme(Runtime2DApp& app, const ui::UiThemeDescriptor& desc) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 161u));
    }
    EnsureRuntimeUiThemesBootstrapped(*impl);
    return impl->uiWindowStack.RegisterTheme(desc);
}

Result<void> SwitchRuntimeUiTheme(Runtime2DApp& app, StringView themeId) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 162u));
    }
    EnsureRuntimeUiThemesBootstrapped(*impl);
    const Result<void> prep = impl->uiWindowStack.PrepareThemeSwitch(themeId);
    if (prep.IsErr()) {
        impl->uiWindowStack.RollbackThemeSwitch();
        impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Ui"), StringView("rt.theme_switch_rejected"),
                       prep.GetError().message, prep.GetError().code);
        return prep;
    }
    const Result<void> comm = impl->uiWindowStack.CommitThemeSwitch();
    if (comm.IsErr()) {
        impl->uiWindowStack.RollbackThemeSwitch();
        impl->LogEvent(diag::LogLevel::Warn, StringView("Runtime2D.Ui"), StringView("rt.theme_switch_rejected"),
                       comm.GetError().message, comm.GetError().code);
        return comm;
    }
    if (impl->renderer.IsInitialized()) {
        impl->renderer.InvalidateAllExternalTextureViews();
    }
    impl->CancelHudPress();
    (void)impl->uiWindowStack.Update(0.0);
    impl->LogEvent(diag::LogLevel::Info, StringView("Runtime2D.Ui"), StringView("rt.theme_applied"), themeId);
    return Result<void>::Success();
}

ui::UiThemeState QueryRuntimeUiThemeState(const Runtime2DApp& app) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return ui::UiThemeState{};
    }
    return impl->uiWindowStack.GetThemeState();
}

Result<ui::UiThemeColor> QueryRuntimeUiThemeColor(const Runtime2DApp& app, StringView tokenName) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<ui::UiThemeColor>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 162u));
    }
    return impl->uiWindowStack.GetThemeColor(tokenName);
}

Result<float> QueryRuntimeUiThemeSpacing(const Runtime2DApp& app, StringView tokenName) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<float>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 162u));
    }
    return impl->uiWindowStack.GetThemeSpacing(tokenName);
}

Result<float> QueryRuntimeUiThemeFontScale(const Runtime2DApp& app, StringView tokenName) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<float>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 162u));
    }
    return impl->uiWindowStack.GetThemeFontScale(tokenName);
}

Result<void> ConfigureRuntimeUiToastQueue(Runtime2DApp& app, const ui::UiToastConfig& config) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 163u));
    }
    return impl->uiWindowStack.ConfigureToastQueue(config);
}

Result<uint64_t> EnqueueRuntimeUiToast(Runtime2DApp& app, const ui::UiToastDesc& desc) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 163u));
    }
    return impl->uiWindowStack.EnqueueToast(desc);
}

Result<void> DismissRuntimeUiToast(Runtime2DApp& app, uint64_t toastId) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 163u));
    }
    return impl->uiWindowStack.DismissToast(toastId);
}

void ClearRuntimeUiToasts(Runtime2DApp& app) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl != nullptr && impl->uiEnabled && impl->uiWindowStack.IsInitialized()) {
        impl->uiWindowStack.ClearToasts();
    }
}

ui::UiToastStats QueryRuntimeUiToastStats(const Runtime2DApp& app) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return ui::UiToastStats{};
    }
    return impl->uiWindowStack.GetToastStats();
}

size_t QueryRuntimeUiVisibleToasts(const Runtime2DApp& app, Span<ui::UiToastEntry> outEntries) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return 0u;
    }
    return impl->uiWindowStack.GetVisibleToasts(outEntries);
}

Result<void> RegisterRuntimeUiTabGroup(Runtime2DApp& app, const ui::UiTabGroupDesc& desc) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 164u));
    }
    RuntimeUiComponentSidecar* sidecar = EnsureUiComponentSidecar(impl);
    if (sidecar == nullptr) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "UI sidecar table full", 164u));
    }
    size_t freeIdx = sidecar->trackedTabs.Size();
    for (size_t i = 0u; i < sidecar->trackedTabs.Size(); ++i) {
        if (!sidecar->trackedTabs[i].active) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx == sidecar->trackedTabs.Size()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "tracked tab table full", 164u));
    }
    const Result<void> reg = impl->uiWindowStack.RegisterTabGroup(desc);
    if (reg.IsErr()) {
        return reg;
    }
    sidecar->trackedTabs[freeIdx].active = true;
    sidecar->trackedTabs[freeIdx].windowId.Assign(desc.windowId);
    sidecar->trackedTabs[freeIdx].groupId.Assign(desc.groupId);
    return Result<void>::Success();
}

Result<void> SelectRuntimeUiTab(Runtime2DApp& app, StringView windowId, StringView groupId, uint32_t tabIndex,
                                bool restoreFocus) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 164u));
    }
    return impl->uiWindowStack.SelectTab(windowId, groupId, tabIndex, restoreFocus);
}

Result<ui::UiTabGroupState> QueryRuntimeUiTabGroupState(const Runtime2DApp& app, StringView windowId,
                                                        StringView groupId) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<ui::UiTabGroupState>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 164u));
    }
    return impl->uiWindowStack.GetTabGroupState(windowId, groupId);
}

Result<ui::UiWindowHandle> PushRuntimeUiConfirmDialog(Runtime2DApp& app, const ui::UiConfirmDialogDesc& desc) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<ui::UiWindowHandle>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 165u));
    }
    const Result<ui::UiWindowHandle> pushed = impl->uiWindowStack.PushConfirmDialog(desc);
    if (pushed.IsOk()) {
        impl->CancelHudPress();
        (void)impl->uiWindowStack.Update(0.0);
    }
    return pushed;
}

bool IsRuntimeUiConfirmDialogArmed(const Runtime2DApp& app, StringView windowId) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return false;
    }
    return impl->uiWindowStack.IsConfirmDialogArmed(windowId);
}

Result<ui::UiConfirmDialogResult> QueryRuntimeUiConfirmDialogResult(const Runtime2DApp& app,
                                                                    StringView windowId) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<ui::UiConfirmDialogResult>::Failure(
            MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 165u));
    }
    return impl->uiWindowStack.GetConfirmDialogResult(windowId);
}

ui::UiConfirmDialogResult QueryLastRuntimeUiConfirmDialogResult(const Runtime2DApp& app) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return ui::UiConfirmDialogResult{};
    }
    return impl->uiWindowStack.GetLastConfirmDialogResult();
}

Result<uint32_t> CreateRuntimeUiVirtualList(Runtime2DApp& app, StringView modelName, float viewportHeightPx,
                                            float itemStridePx, uint32_t totalItemCount, uint32_t overscanRows,
                                            uint32_t maxPoolRows, ui::UiVirtualListItemProviderFn provider,
                                            void* userData, bool worldScoped) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized() || !impl->uiSystem.IsInitialized()) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI system unavailable", 166u));
    }
    RuntimeUiComponentSidecar* sidecar = EnsureUiComponentSidecar(impl);
    if (sidecar == nullptr) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "UI sidecar table full", 166u));
    }
    size_t freeIdx = sidecar->virtualLists.Size();
    for (size_t i = 0u; i < sidecar->virtualLists.Size(); ++i) {
        if (!sidecar->virtualLists[i].active) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx == sidecar->virtualLists.Size()) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "virtual list table full", 166u));
    }

    TrackedVirtualListSlot& slot = sidecar->virtualLists[freeIdx];
    ui::UiVirtualListConfig cfg{};
    cfg.allocator = impl->uiAllocator;
    cfg.viewportHeightPx = viewportHeightPx;
    cfg.itemStridePx = itemStridePx;
    cfg.overscanRows = overscanRows;
    cfg.maxPoolRows = maxPoolRows;
    cfg.totalItemCount = totalItemCount;

    Result<void> step = slot.controller.Initialize(cfg);
    if (step.IsErr()) {
        return step.GetError();
    }
    if (!modelName.IsEmpty()) {
        ui::UiVirtualListModelBindingConfig bindCfg{};
        bindCfg.uiSystem = &impl->uiSystem;
        bindCfg.context = impl->uiWindowStack.GetContext();
        bindCfg.modelName = modelName;
        bindCfg.itemProvider = provider;
        bindCfg.itemProviderUserData = userData;
        step = slot.controller.BindToDataModel(bindCfg);
        if (step.IsErr()) {
            slot.controller.Shutdown();
            return step.GetError();
        }
        const Result<uint32_t> synced = slot.controller.SyncDataModel();
        if (synced.IsErr()) {
            slot.controller.Shutdown();
            return synced.GetError();
        }
    }
    slot.active = true;
    slot.worldScoped = worldScoped;
    slot.id = sidecar->nextVirtualListId++;
    return Result<uint32_t>::Success(slot.id);
}

Result<uint32_t> ScrollRuntimeUiVirtualList(Runtime2DApp& app, uint32_t listId, float scrollOffsetPx) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI system unavailable", 166u));
    }
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || listId == 0u) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 166u));
    }
    for (size_t i = 0u; i < sidecar->virtualLists.Size(); ++i) {
        auto& slot = sidecar->virtualLists[i];
        if (slot.active && slot.id == listId) {
            const Result<void> scrolled = slot.controller.SetScrollOffset(scrollOffsetPx);
            if (scrolled.IsErr()) {
                return scrolled.GetError();
            }
            if (slot.controller.IsBoundToDataModel()) {
                return slot.controller.SyncDataModel();
            }
            return Result<uint32_t>::Success(0u);
        }
    }
    return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 166u));
}

Result<ui::UiVirtualListRange> QueryRuntimeUiVirtualListRange(const Runtime2DApp& app, uint32_t listId) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    const RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || listId == 0u) {
        return Result<ui::UiVirtualListRange>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 166u));
    }
    for (size_t i = 0u; i < sidecar->virtualLists.Size(); ++i) {
        const auto& slot = sidecar->virtualLists[i];
        if (slot.active && slot.id == listId) {
            return Result<ui::UiVirtualListRange>::Success(slot.controller.GetRange());
        }
    }
    return Result<ui::UiVirtualListRange>::Failure(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 166u));
}

Result<ui::UiVirtualListStats> QueryRuntimeUiVirtualListStats(const Runtime2DApp& app, uint32_t listId) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    const RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || listId == 0u) {
        return Result<ui::UiVirtualListStats>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 166u));
    }
    for (size_t i = 0u; i < sidecar->virtualLists.Size(); ++i) {
        const auto& slot = sidecar->virtualLists[i];
        if (slot.active && slot.id == listId) {
            return Result<ui::UiVirtualListStats>::Success(slot.controller.GetStats());
        }
    }
    return Result<ui::UiVirtualListStats>::Failure(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 166u));
}

Result<void> DestroyRuntimeUiVirtualList(Runtime2DApp& app, uint32_t listId) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || listId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 166u));
    }
    for (size_t i = 0u; i < sidecar->virtualLists.Size(); ++i) {
        auto& slot = sidecar->virtualLists[i];
        if (slot.active && slot.id == listId) {
            slot.controller.Shutdown();
            slot.active = false;
            slot.id = 0u;
            slot.worldScoped = true;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 166u));
}

// ============================================================================
// Wave 5: Safe Rich-Text Facade & Managed Virtualized Chat Log Slots
// (Strictly zero-STL per ADR-0012; automatic world-change & shutdown cleanup)
// ============================================================================

Result<void> SetRuntimeUiRichText(Runtime2DApp& app, StringView windowId, StringView elementId,
                                  StringView markupUtf8,
                                  const ui::UiRichTextParseOptions* options) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized()) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI window stack unavailable", 167u));
    }
    if (windowId.IsEmpty() || windowId.ContainsEmbeddedNul() || elementId.IsEmpty() ||
        elementId.ContainsEmbeddedNul() || markupUtf8.ContainsEmbeddedNul() || !markupUtf8.CheckUtf8().IsValid()) {
        return Result<void>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid rich-text target or UTF-8 markup", 167u));
    }
    return impl->uiWindowStack.SetWindowElementRichText(windowId, elementId, markupUtf8, options);
}

Result<uint32_t> CreateRuntimeUiChatLog(Runtime2DApp& app, StringView modelName, uint32_t maxMessages,
                                        uint32_t maxInputHistory, float viewportHeightPx, float rowStridePx,
                                        uint32_t overscanRows, uint32_t maxPoolRows, uint32_t initialChannelMask,
                                        bool worldScoped) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled || !impl->uiWindowStack.IsInitialized() || !impl->uiSystem.IsInitialized()) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI system unavailable", 168u));
    }
    if (!isfinite(viewportHeightPx) || viewportHeightPx <= 0.0f || !isfinite(rowStridePx) || rowStridePx <= 0.0f) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "invalid chat log viewport or row stride", 168u));
    }
    if (maxMessages == 0u || maxMessages > ui::UiChatLogController::kMaxMessagesHardLimit) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::InvalidArgument, "chat log maxMessages out of bounds", 168u));
    }
    if (maxInputHistory > ui::UiChatLogController::kMaxInputHistoryHardLimit) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::OutOfCapacity, "chat log maxInputHistory exceeds limit", 168u));
    }
    if (overscanRows > ui::UiVirtualizedListController::kMaxOverscanRows ||
        maxPoolRows > ui::UiVirtualizedListController::kMaxPoolRowsHardLimit ||
        (!modelName.IsEmpty() && maxPoolRows > ui::UiVirtualizedListController::kMaxBoundPoolRows)) {
        return Result<uint32_t>::Failure(
            MakeRuntimeError(ErrorCode::OutOfCapacity, "chat log pool or overscan exceeds limit", 168u));
    }
    RuntimeUiComponentSidecar* sidecar = EnsureUiComponentSidecar(impl);
    if (sidecar == nullptr) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "UI sidecar table full", 168u));
    }
    size_t freeIdx = sidecar->chatLogs.Size();
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        if (!sidecar->chatLogs[i].active) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx == sidecar->chatLogs.Size()) {
        return Result<uint32_t>::Failure(MakeRuntimeError(ErrorCode::OutOfCapacity, "chat log table full", 168u));
    }

    TrackedChatLogSlot& slot = sidecar->chatLogs[freeIdx];
    ui::UiChatLogConfig cfg{};
    cfg.allocator = impl->uiAllocator;
    cfg.maxMessages = maxMessages;
    cfg.maxInputHistory = maxInputHistory;
    cfg.viewportHeightPx = viewportHeightPx;
    cfg.rowStridePx = rowStridePx;
    cfg.overscanRows = overscanRows;
    cfg.maxPoolRows = maxPoolRows;
    cfg.initialChannelMask = initialChannelMask;

    Result<void> step = slot.controller.Initialize(cfg);
    if (step.IsErr()) {
        return step.GetError();
    }
    if (!modelName.IsEmpty()) {
        step = slot.controller.BindToDataModel(&impl->uiSystem, impl->uiWindowStack.GetContext(), modelName);
        if (step.IsErr()) {
            slot.controller.Shutdown();
            return step.GetError();
        }
        const Result<uint32_t> synced = slot.controller.SyncDataModel();
        if (synced.IsErr()) {
            slot.controller.Shutdown();
            return synced.GetError();
        }
    }
    slot.active = true;
    slot.worldScoped = worldScoped;
    slot.id = sidecar->nextChatLogId++;
    return Result<uint32_t>::Success(slot.id);
}

Result<void> DestroyRuntimeUiChatLog(Runtime2DApp& app, uint32_t chatLogId) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            slot.controller.Shutdown();
            slot.active = false;
            slot.id = 0u;
            slot.worldScoped = true;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<uint64_t> PushRuntimeUiChatMessage(Runtime2DApp& app, uint32_t chatLogId, uint32_t channelBit,
                                          StringView sender, StringView rawText, uint64_t timestampMs) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    if (impl == nullptr || !impl->uiEnabled) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::InvalidState, "UI system unavailable", 168u));
    }
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            const Result<uint64_t> pushed = slot.controller.PushMessage(channelBit, sender, rawText, timestampMs);
            if (pushed.IsOk() && slot.controller.IsBoundToDataModel()) {
                (void)slot.controller.SyncDataModel();
            }
            return pushed;
        }
    }
    return Result<uint64_t>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<void> ClearRuntimeUiChatLog(Runtime2DApp& app, uint32_t chatLogId) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            slot.controller.ClearMessages();
            if (slot.controller.IsBoundToDataModel()) {
                (void)slot.controller.SyncDataModel();
            }
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<void> SetRuntimeUiChatChannelFilter(Runtime2DApp& app, uint32_t chatLogId, uint32_t channelMask) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            const Result<void> res = slot.controller.SetChannelFilterMask(channelMask);
            if (res.IsOk() && slot.controller.IsBoundToDataModel()) {
                (void)slot.controller.SyncDataModel();
            }
            return res;
        }
    }
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<void> ScrollRuntimeUiChatLog(Runtime2DApp& app, uint32_t chatLogId, float offsetOrDeltaPx,
                                    bool relative) noexcept {
    if (!isfinite(offsetOrDeltaPx)) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite chat scroll", 168u));
    }
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            const Result<void> res = relative ? slot.controller.ScrollBy(offsetOrDeltaPx)
                                              : slot.controller.SetScrollOffset(offsetOrDeltaPx);
            if (res.IsOk() && slot.controller.IsBoundToDataModel()) {
                (void)slot.controller.SyncDataModel();
            }
            return res;
        }
    }
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<void> PinRuntimeUiChatLogBottom(Runtime2DApp& app, uint32_t chatLogId) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            const Result<void> res = slot.controller.ScrollToBottom();
            if (res.IsOk() && slot.controller.IsBoundToDataModel()) {
                (void)slot.controller.SyncDataModel();
            }
            return res;
        }
    }
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<void> PushRuntimeUiChatHistory(Runtime2DApp& app, uint32_t chatLogId, StringView utf8Text) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            return slot.controller.PushInputHistory(utf8Text);
        }
    }
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<bool> RecallRuntimeUiChatHistoryPrev(Runtime2DApp& app, uint32_t chatLogId, StringView currentInput,
                                            ui::UiFixedText<256>& outText) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            return Result<bool>::Success(slot.controller.RecallPrevHistory(currentInput, outText));
        }
    }
    return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<bool> RecallRuntimeUiChatHistoryNext(Runtime2DApp& app, uint32_t chatLogId,
                                            ui::UiFixedText<256>& outText) noexcept {
    Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            return Result<bool>::Success(slot.controller.RecallNextHistory(outText));
        }
    }
    return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<ui::UiChatLogStats> QueryRuntimeUiChatLogStats(const Runtime2DApp& app, uint32_t chatLogId) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    const RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<ui::UiChatLogStats>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        const auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            return Result<ui::UiChatLogStats>::Success(slot.controller.GetStats());
        }
    }
    return Result<ui::UiChatLogStats>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<ui::UiVirtualListRange> QueryRuntimeUiChatLogRange(const Runtime2DApp& app, uint32_t chatLogId) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    const RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<ui::UiVirtualListRange>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        const auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            return Result<ui::UiVirtualListRange>::Success(slot.controller.GetVirtualListRange());
        }
    }
    return Result<ui::UiVirtualListRange>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}

Result<ui::UiChatMessage> QueryRuntimeUiChatMessage(const Runtime2DApp& app, uint32_t chatLogId,
                                                    uint32_t filteredIndex) noexcept {
    const Runtime2DAppImpl* impl = LookupLivePresentationImpl(app);
    const RuntimeUiComponentSidecar* sidecar = FindUiComponentSidecar(impl);
    if (sidecar == nullptr || chatLogId == 0u) {
        return Result<ui::UiChatMessage>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        const auto& slot = sidecar->chatLogs[i];
        if (slot.active && slot.id == chatLogId) {
            const ui::UiChatMessage* msg = slot.controller.GetFilteredMessage(filteredIndex);
            if (msg == nullptr) {
                return Result<ui::UiChatMessage>::Failure(
                    MakeRuntimeError(ErrorCode::NotFound, "chat message index out of range", 168u));
            }
            return Result<ui::UiChatMessage>::Success(*msg);
        }
    }
    return Result<ui::UiChatMessage>::Failure(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 168u));
}
#else
Result<void> MountRuntimeUiThemeConfigJson(Runtime2DApp&, StringView) noexcept {
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 160u));
}
Result<void> SwitchRuntimeUiTheme(Runtime2DApp&, StringView) noexcept {
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 162u));
}
Result<void> DismissRuntimeUiToast(Runtime2DApp&, uint64_t) noexcept {
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 163u));
}
void ClearRuntimeUiToasts(Runtime2DApp&) noexcept {}
Result<void> CommitRuntimeUiAssetHotReloadBatch(Runtime2DApp&, uint64_t) noexcept {
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 169u));
}
Result<void> RollbackRuntimeUiAssetHotReloadBatch(Runtime2DApp&, uint64_t) noexcept {
    return Result<void>::Failure(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "UI disabled at build time", 169u));
}
#endif

} // namespace nova::runtime2d
