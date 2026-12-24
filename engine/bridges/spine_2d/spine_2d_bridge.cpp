#include "spine_2d_bridge.hpp"

#include <cmath>
#include <cstring>

namespace nova::spine_2d {

namespace {

void CopyEventText(const nova::spine::SpineTrackEvent& src, SpineEventRecord& dst) noexcept {
    static_assert(kMaxEventTextBytes == nova::spine::kMaxSpineEventTextBytes);
    dst.eventNameTruncated = src.eventNameTruncated || src.eventNameLen >= kMaxEventTextBytes;
    dst.eventName.Assign(StringView(src.eventNameBytes, dst.eventNameTruncated ? 0u : src.eventNameLen));
    dst.stringValueTruncated = src.stringValueTruncated || src.stringLen >= kMaxEventTextBytes;
    uint32_t length = src.stringLen;
    if (length >= kMaxEventTextBytes) {
        length = kMaxEventTextBytes - 1u;
        while (length && (static_cast<uint8_t>(src.stringBytes[length]) & 0xc0u) == 0x80u) --length;
    }
    dst.stringValue.Assign(StringView(src.stringBytes, length));
}

[[nodiscard]] SpineRuntimeMode ConvertRuntimeMode(nova::spine::SpineRuntimeBackendKind kind) noexcept {
    switch (kind) {
        case nova::spine::SpineRuntimeBackendKind::Disabled: return SpineRuntimeMode::Disabled;
        case nova::spine::SpineRuntimeBackendKind::ContractMock: return SpineRuntimeMode::MockPrivateBridge;
        case nova::spine::SpineRuntimeBackendKind::OfficialVendor42: return SpineRuntimeMode::OfficialSpineCpp42;
    }
    return SpineRuntimeMode::Disabled;
}

[[nodiscard]] SpineBlendMode ConvertBlendMode(nova::spine::SpineBlendMode mode) noexcept {
    switch (mode) {
        case nova::spine::SpineBlendMode::Normal: return SpineBlendMode::Normal;
        case nova::spine::SpineBlendMode::Additive: return SpineBlendMode::Additive;
        case nova::spine::SpineBlendMode::Multiply: return SpineBlendMode::Multiply;
        case nova::spine::SpineBlendMode::Screen: return SpineBlendMode::Screen;
    }
    return SpineBlendMode::Normal;
}

[[nodiscard]] SpineEventKind ConvertEventKind(nova::spine::SpineTrackEventKind kind) noexcept {
    switch (kind) {
        case nova::spine::SpineTrackEventKind::Start: return SpineEventKind::Start;
        case nova::spine::SpineTrackEventKind::Interrupt: return SpineEventKind::Interrupt;
        case nova::spine::SpineTrackEventKind::End: return SpineEventKind::End;
        case nova::spine::SpineTrackEventKind::Dispose: return SpineEventKind::Dispose;
        case nova::spine::SpineTrackEventKind::Complete: return SpineEventKind::Complete;
        case nova::spine::SpineTrackEventKind::UserEvent: return SpineEventKind::UserEvent;
    }
    return SpineEventKind::Start;
}

[[nodiscard]] uint8_t MapSpineBlendToRenderer2DBlend(SpineBlendMode mode) noexcept {
    switch (mode) {
        case SpineBlendMode::Normal: return static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
        case SpineBlendMode::Additive: return static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
        case SpineBlendMode::Multiply: return static_cast<uint8_t>(render::BlendMode2D::Multiply);
        case SpineBlendMode::Screen: return static_cast<uint8_t>(render::BlendMode2D::Screen);
    }
    return static_cast<uint8_t>(render::BlendMode2D::PremultipliedAlpha);
}

[[nodiscard]] bool ReserveAndFillScratch(Array<nova::spine::SpineVertex20B>& verts,
                                         Array<nova::spine::SpineDarkColor4B>& darks,
                                         Array<uint16_t>& idxs,
                                         Array<nova::spine::SpineMeshSegment>& segs,
                                         Array<nova::spine::SpineBonePose>& bones,
                                         Array<nova::spine::SpineTrackEvent>& events,
                                         uint32_t maxVerts,
                                         uint32_t maxIdxs,
                                         uint32_t maxSegs,
                                         uint32_t maxBones,
                                         uint32_t maxEvents) noexcept {
    if (!verts.Reserve(maxVerts) || !darks.Reserve(maxVerts) || !idxs.Reserve(maxIdxs) || !segs.Reserve(maxSegs) ||
        !bones.Reserve(maxBones) || !events.Reserve(maxEvents)) {
        return false;
    }
    verts.Clear();
    darks.Clear();
    idxs.Clear();
    segs.Clear();
    bones.Clear();
    events.Clear();
    for (uint32_t i = 0u; i < maxVerts; ++i) {
        (void)verts.TryPushBack(nova::spine::SpineVertex20B{});
        (void)darks.TryPushBack(nova::spine::SpineDarkColor4B{});
    }
    for (uint32_t i = 0u; i < maxIdxs; ++i) {
        (void)idxs.TryPushBack(0u);
    }
    for (uint32_t i = 0u; i < maxSegs; ++i) {
        (void)segs.TryPushBack(nova::spine::SpineMeshSegment{});
    }
    for (uint32_t i = 0u; i < maxBones; ++i) {
        (void)bones.TryPushBack(nova::spine::SpineBonePose{});
    }
    for (uint32_t i = 0u; i < maxEvents; ++i) {
        (void)events.TryPushBack(nova::spine::SpineTrackEvent{});
    }
    return true;
}

} // namespace

SpineBridge2D::~SpineBridge2D() noexcept { Shutdown(); }

Result<void> SpineBridge2D::Initialize(AllocatorContext allocator,
                                       ISpinePrivateRuntime* privateRuntime,
                                       const SpineBridge2DConfig& config) noexcept {
    if (m_initialized) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("SpineBridge2D already initialized"), 1));
    }
    if (!allocator.IsValid() || privateRuntime == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid allocator or private runtime"), 2));
    }
    if (config.session == 0u || config.maxAssets == 0u || config.maxInstances == 0u) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid SpineBridge2D config limits"), 3));
    }

    const nova::spine::SpineAdmissionInfo admission = privateRuntime->QueryAdmissionInfo();
    m_allocator = allocator;
    m_privateRuntime = privateRuntime;
    m_config = config;

    m_capabilities = SpineBridgeCapabilities{};
    m_capabilities.runtimeMode = ConvertRuntimeMode(admission.backendKind);
    m_capabilities.supportsTwoColor = admission.compileTimeEnabled;
    m_capabilities.supportsSequence = admission.compileTimeEnabled;
    m_capabilities.supportsClipping = admission.compileTimeEnabled;
    m_capabilities.supportsScreenBlend = privateRuntime->SupportsScreenBlend();
    m_capabilities.verifiedWorkingCopyIsolation =
        admission.compileTimeEnabled && privateRuntime->SupportsParallelWorkingDomains();
    const nova::spine::SpineWorkingDomainStats domainStats = privateRuntime->QueryWorkingDomainStats();
    m_capabilities.maxWorkingCopyDomains = domainStats.configuredMaxDomains;

    m_diagnostics = SpineDiagnostics{};
    m_diagnostics.runtimeMode = m_capabilities.runtimeMode;

    m_assets = Array<AssetSlot>(allocator);
    m_instances = Array<InstanceSlot>(allocator);
    m_nextTurnCommands = Array<DeferredCommand>(allocator);
    m_scratchVertices = Array<nova::spine::SpineVertex20B>(allocator);
    m_scratchDarkColors = Array<nova::spine::SpineDarkColor4B>(allocator);
    m_scratchIndices = Array<uint16_t>(allocator);
    m_scratchSegments = Array<nova::spine::SpineMeshSegment>(allocator);
    m_scratchBones = Array<nova::spine::SpineBonePose>(allocator);
    m_scratchEvents = Array<nova::spine::SpineTrackEvent>(allocator);

    // spine.md §1 & V00: when Spine extension is disabled, allocate ZERO resident pools or scratch buffers.
    if (m_capabilities.runtimeMode == SpineRuntimeMode::Disabled) {
        m_nextPlayId = 1u;
        m_nextAsyncRequestSeq = 1u;
        m_dispatchingCallbacks = false;
        m_initialized = true;
        return Result<void>::Success();
    }

    if (!m_assets.Reserve(config.maxAssets) || !m_instances.Reserve(config.maxInstances) ||
        !m_nextTurnCommands.Reserve(config.maxNextTurnCommands)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to reserve SpineBridge2D pools"), 4));
    }
    for (uint32_t i = 0u; i < config.maxAssets; ++i) {
        (void)m_assets.TryEmplaceBack();
    }
    for (uint32_t i = 0u; i < config.maxInstances; ++i) {
        if (!m_instances.TryEmplaceBack(allocator)) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to construct instance slot"), 5));
        }
    }

    if (!ReserveAndFillScratch(m_scratchVertices, m_scratchDarkColors, m_scratchIndices, m_scratchSegments,
                               m_scratchBones, m_scratchEvents, config.maxVerticesPerPose, config.maxIndicesPerPose,
                               config.maxSegmentsPerPose, config.maxBonesPerPose, config.maxEventBufferPerEval)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to reserve SpineBridge2D scratch buffers"), 6));
    }

    m_nextPlayId = 1u;
    m_nextAsyncRequestSeq = 1u;
    m_dispatchingCallbacks = false;
    m_initialized = true;
    return Result<void>::Success();
}

void SpineBridge2D::Shutdown() noexcept {
    if (!m_initialized) {
        return;
    }
    if (m_privateRuntime != nullptr) {
        for (size_t i = 0u; i < m_instances.Size(); ++i) {
            InstanceSlot& inst = m_instances[i];
            if (inst.alive) {
                if (inst.privateInstance.IsValid()) {
                    m_privateRuntime->DestroyInstance(inst.privateInstance);
                }
                inst.privateInstance = {};
                inst.alive = false;
                inst.publishedSnapshot.ClearData();
                inst.pendingEvents.Clear();
            }
        }
        for (size_t i = 0u; i < m_assets.Size(); ++i) {
            AssetSlot& asset = m_assets[i];
            if (asset.occupied) {
                for (uint32_t r = 0u; r < asset.retiredHandleCount; ++r) {
                    if (asset.retiredHandles[r].handle.IsValid()) {
                        m_privateRuntime->ReleaseAsset(asset.retiredHandles[r].handle);
                    }
                }
                asset.retiredHandleCount = 0u;
                if (asset.current.privateHandle.IsValid()) {
                    m_privateRuntime->ReleaseAsset(asset.current.privateHandle);
                }
                asset.occupied = false;
                asset.current.privateHandle = {};
                asset.activeInstanceRefCount = 0u;
                asset.currentHandleRefCount = 0u;
            }
        }
    }
    m_nextTurnCommands.Reset();
    m_assets.Reset();
    m_instances.Reset();
    m_scratchVertices.Reset();
    m_scratchDarkColors.Reset();
    m_scratchIndices.Reset();
    m_scratchSegments.Reset();
    m_scratchBones.Reset();
    m_scratchEvents.Reset();
    m_diagnostics.activeAssetLeaseCount = 0u;
    m_diagnostics.activePageLeaseCount = 0u;
    m_privateRuntime = nullptr;
    m_initialized = false;
}

SpineBridge2D::AssetSlot* SpineBridge2D::FindAsset(uint64_t assetGuid) noexcept {
    if (assetGuid == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < m_assets.Size(); ++i) {
        if (m_assets[i].occupied && m_assets[i].current.assetGuid == assetGuid) {
            return &m_assets[i];
        }
    }
    return nullptr;
}

const SpineBridge2D::AssetSlot* SpineBridge2D::FindAsset(uint64_t assetGuid) const noexcept {
    if (assetGuid == 0u) {
        return nullptr;
    }
    for (size_t i = 0u; i < m_assets.Size(); ++i) {
        if (m_assets[i].occupied && m_assets[i].current.assetGuid == assetGuid) {
            return &m_assets[i];
        }
    }
    return nullptr;
}

SpineBridge2D::InstanceSlot* SpineBridge2D::ResolveInstance(SpineInstanceHandle handle) noexcept {
    if (!m_initialized || !handle.IsValid() || handle.session != m_config.session ||
        handle.slotIndex >= m_instances.Size()) {
        return nullptr;
    }
    InstanceSlot& slot = m_instances[handle.slotIndex];
    if (!slot.alive || slot.generation != handle.generation || slot.worldKey != handle.worldKey ||
        slot.session != handle.session) {
        return nullptr;
    }
    return &slot;
}

const SpineBridge2D::InstanceSlot* SpineBridge2D::ResolveInstance(SpineInstanceHandle handle) const noexcept {
    if (!m_initialized || !handle.IsValid() || handle.session != m_config.session ||
        handle.slotIndex >= m_instances.Size()) {
        return nullptr;
    }
    const InstanceSlot& slot = m_instances[handle.slotIndex];
    if (!slot.alive || slot.generation != handle.generation || slot.worldKey != handle.worldKey ||
        slot.session != handle.session) {
        return nullptr;
    }
    return &slot;
}

Result<void> SpineBridge2D::LoadAsset(const SpineAssetLoadRequest& request) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidState, StringView("bridge not initialized"), 1));
    }
    if (m_capabilities.runtimeMode == SpineRuntimeMode::Disabled) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::UnsupportedPlatform, StringView("Spine extension disabled at compile time"), 2));
    }
    if (request.assetGuid == 0u || request.assetVersion == 0u) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("assetGuid and assetVersion must be non-zero"), 3));
    }
    if (!IsFiniteFloat(request.unitsToPixels) || !(request.unitsToPixels > 0.0f)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("unitsToPixels must be finite positive"), 4));
    }
    if (FindAsset(request.assetGuid) != nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::AlreadyExists, StringView("Spine asset already loaded; use ReloadAsset"), 5));
    }

    AssetSlot* freeSlot = nullptr;
    for (size_t i = 0u; i < m_assets.Size(); ++i) {
        if (!m_assets[i].occupied) {
            freeSlot = &m_assets[i];
            break;
        }
    }
    if (freeSlot == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfCapacity, StringView("Spine asset table full"), 6));
    }

    // Strip single NBL1 envelope if present, then validate SPN1 + declared dependencies.
    Span<const uint8_t> spn1Body = request.spn1Bytes;
    if (request.hasNbl1Envelope) {
        const Result<Span<const uint8_t>> stripped = nova::spine::StripNbl1Envelope(request.spn1Bytes);
        if (stripped.IsErr()) {
            return Result<void>::Failure(stripped.GetError());
        }
        spn1Body = stripped.Value();
    }

    nova::spine::Spn1ValidationDiagnostic diag{};
    const Result<nova::spine::Spn1ParsedView> parsedRes =
        nova::spine::ValidateSpn1Payload(spn1Body, m_config.spn1Limits, nova::spine::kSpn1Version, request.assetGuid, &diag);
    if (parsedRes.IsErr()) {
        return Result<void>::Failure(parsedRes.GetError());
    }
    const nova::spine::Spn1ParsedView& parsed = parsedRes.Value();

    // Reject unsupported required capability (e.g., Screen blend when backend lacks Screen support).
    if ((parsed.header.requiredCapabilities & nova::spine::kSpn1CapBlendScreen) != 0u &&
        !m_capabilities.supportsScreenBlend) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::UnsupportedPlatform, StringView("Spine asset requires Screen blend unsupported by backend"), 7));
    }

    const Result<void> depRes = nova::spine::ValidateSpn1TextureDependencies(
        parsed, request.declaredDependencies, request.assetGuid, &diag);
    if (depRes.IsErr()) {
        return depRes;
    }

    if (parsed.pageCount > kMaxPagesPerSkeleton) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfCapacity, StringView("SPN1 page count exceeds kMaxPagesPerSkeleton"), 8));
    }
    if (request.pageTextures.Size() < parsed.pageCount) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::MissingDependency, StringView("missing Spine atlas page texture handle"),
                           static_cast<uint32_t>(request.pageTextures.Size())));
    }
    for (uint32_t p = 0u; p < parsed.pageCount; ++p) {
        if (!request.pageTextures[p].IsValid()) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::MissingDependency, StringView("invalid Spine atlas page texture handle"), p));
        }
    }

    nova::spine::SpineAssetDesc desc{};
    const Result<nova::spine::SpineAssetHandle> handleRes = m_privateRuntime->LoadAssetFromSpn1(
        request.assetGuid, request.assetVersion, spn1Body, request.declaredDependencies, desc, &diag);
    if (handleRes.IsErr()) {
        return Result<void>::Failure(handleRes.GetError());
    }

    freeSlot->Clear();
    freeSlot->occupied = true;
    freeSlot->current.assetGuid = request.assetGuid;
    freeSlot->current.assetVersion = request.assetVersion;
    freeSlot->current.privateHandle = handleRes.Value();
    freeSlot->desc = desc;
    freeSlot->current.coordMapping = nova::spine::SpineCoordinateMapping{request.unitsToPixels, request.flipYToDown};
    freeSlot->current.pageCount = parsed.pageCount;
    for (uint32_t p = 0u; p < parsed.pageCount; ++p) {
        nova::spine::Spn1PageEntry entry{};
        (void)nova::spine::ReadSpn1PageEntry(parsed, p, entry);
        freeSlot->current.pageTextureGuids[p] = entry.textureGuid;
        freeSlot->current.pageTextureHandles[p] = request.pageTextures[p];
    }
    freeSlot->current.nameTable.PopulateFromSkeletonBytes(
        parsed.skeletonBytes, parsed.header.format == nova::spine::Spn1Format::Json);
    ++m_diagnostics.activeAssetLeaseCount;
    m_diagnostics.activePageLeaseCount += parsed.pageCount;
    return Result<void>::Success();
}

Result<void> SpineBridge2D::ReloadAsset(const SpineAssetLoadRequest& request) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidState, StringView("bridge not initialized"), 1));
    }
    AssetSlot* existing = FindAsset(request.assetGuid);
    if (existing == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("cannot reload unloaded Spine asset"), 2));
    }
    if (request.assetVersion == 0u || request.assetVersion == existing->current.assetVersion) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("reload requires a new non-zero assetVersion"), 3));
    }
    if (!IsFiniteFloat(request.unitsToPixels) || !(request.unitsToPixels > 0.0f)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("unitsToPixels must be finite positive"), 4));
    }
    if (existing->currentHandleRefCount > 0u && existing->retiredHandleCount >= kMaxRetiredPrivateHandles) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::OutOfCapacity, StringView("retired private asset handle table full; destroy old instances first"),
            5));
    }

    // Validate candidate COMPLETELY before touching existing asset or page 1 (spine.md §2.2 step 4-5).
    Span<const uint8_t> spn1Body = request.spn1Bytes;
    if (request.hasNbl1Envelope) {
        const Result<Span<const uint8_t>> stripped = nova::spine::StripNbl1Envelope(request.spn1Bytes);
        if (stripped.IsErr()) {
            return Result<void>::Failure(stripped.GetError());
        }
        spn1Body = stripped.Value();
    }

    nova::spine::Spn1ValidationDiagnostic diag{};
    const Result<nova::spine::Spn1ParsedView> parsedRes =
        nova::spine::ValidateSpn1Payload(spn1Body, m_config.spn1Limits, nova::spine::kSpn1Version, request.assetGuid, &diag);
    if (parsedRes.IsErr()) {
        return Result<void>::Failure(parsedRes.GetError());
    }
    const nova::spine::Spn1ParsedView& parsed = parsedRes.Value();

    if ((parsed.header.requiredCapabilities & nova::spine::kSpn1CapBlendScreen) != 0u &&
        !m_capabilities.supportsScreenBlend) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::UnsupportedPlatform, StringView("reload candidate requires unsupported Screen blend"), 4));
    }

    const Result<void> depRes = nova::spine::ValidateSpn1TextureDependencies(
        parsed, request.declaredDependencies, request.assetGuid, &diag);
    if (depRes.IsErr()) {
        return depRes;
    }
    if (parsed.pageCount > kMaxPagesPerSkeleton) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfCapacity, StringView("reload page count exceeds kMaxPagesPerSkeleton"), 5));
    }
    if (request.pageTextures.Size() < parsed.pageCount) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::MissingDependency, StringView("reload missing atlas page texture"),
                           static_cast<uint32_t>(request.pageTextures.Size())));
    }
    for (uint32_t p = 0u; p < parsed.pageCount; ++p) {
        if (!request.pageTextures[p].IsValid()) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::MissingDependency, StringView("reload page texture handle invalid"), p));
        }
    }

    nova::spine::SpineAssetDesc candidateDesc{};
    const Result<nova::spine::SpineAssetHandle> candidateHandleRes = m_privateRuntime->LoadAssetFromSpn1(
        request.assetGuid, request.assetVersion, spn1Body, request.declaredDependencies, candidateDesc, &diag);
    if (candidateHandleRes.IsErr()) {
        return Result<void>::Failure(candidateHandleRes.GetError());
    }

    const nova::spine::SpineAssetHandle oldPrivateHandle = existing->current.privateHandle;
    const uint32_t oldPageCount = existing->current.pageCount;
    const uint32_t oldCurrentHandleRefCount = existing->currentHandleRefCount;

    existing->current.assetVersion = request.assetVersion;
    existing->current.privateHandle = candidateHandleRes.Value();
    existing->desc = candidateDesc;
    existing->current.coordMapping = nova::spine::SpineCoordinateMapping{request.unitsToPixels, request.flipYToDown};
    existing->current.pageCount = parsed.pageCount;
    existing->currentHandleRefCount = 0u;
    for (uint32_t p = 0u; p < parsed.pageCount; ++p) {
        nova::spine::Spn1PageEntry entry{};
        (void)nova::spine::ReadSpn1PageEntry(parsed, p, entry);
        existing->current.pageTextureGuids[p] = entry.textureGuid;
        existing->current.pageTextureHandles[p] = request.pageTextures[p];
    }
    existing->current.nameTable.PopulateFromSkeletonBytes(
        parsed.skeletonBytes, parsed.header.format == nova::spine::Spn1Format::Json);

    m_diagnostics.activePageLeaseCount = m_diagnostics.activePageLeaseCount - oldPageCount + parsed.pageCount;
    if (oldCurrentHandleRefCount == 0u) {
        m_privateRuntime->ReleaseAsset(oldPrivateHandle);
    } else {
        // Retain oldPrivateHandle until every instance bound to it is destroyed, then release in DestroyInstance!
        existing->retiredHandles[existing->retiredHandleCount++] =
            RetiredPrivateAsset{oldPrivateHandle, oldCurrentHandleRefCount};
    }
    return Result<void>::Success();
}

Result<void> SpineBridge2D::UnloadAsset(uint64_t assetGuid) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidState, StringView("bridge not initialized"), 1));
    }
    AssetSlot* slot = FindAsset(assetGuid);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::NotFound, StringView("Spine asset not found"), 2));
    }
    if (slot->activeInstanceRefCount > 0u) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("cannot unload Spine asset with live instances"), 3));
    }
    for (uint32_t r = 0u; r < slot->retiredHandleCount; ++r) {
        if (slot->retiredHandles[r].handle.IsValid()) {
            m_privateRuntime->ReleaseAsset(slot->retiredHandles[r].handle);
        }
    }
    slot->retiredHandleCount = 0u;
    m_privateRuntime->ReleaseAsset(slot->current.privateHandle);
    m_diagnostics.activeAssetLeaseCount -= 1u;
    m_diagnostics.activePageLeaseCount -= slot->current.pageCount;
    slot->Clear();
    return Result<void>::Success();
}

bool SpineBridge2D::HasAsset(uint64_t assetGuid) const noexcept { return FindAsset(assetGuid) != nullptr; }

uint32_t SpineBridge2D::QueryAssetVersion(uint64_t assetGuid) const noexcept {
    const AssetSlot* slot = FindAsset(assetGuid);
    return slot != nullptr ? slot->current.assetVersion : 0u;
}

rhi::TextureHandle SpineBridge2D::QueryAssetPageTexture(uint64_t assetGuid, uint32_t pageIndex) const noexcept {
    const AssetSlot* slot = FindAsset(assetGuid);
    if (slot == nullptr || pageIndex >= slot->current.pageCount) {
        return rhi::TextureHandle{};
    }
    return slot->current.pageTextureHandles[pageIndex];
}

Result<SpineInstanceHandle> SpineBridge2D::CreateInstance(const SpineInstanceCreateDesc& desc) noexcept {
    if (!m_initialized) {
        return Result<SpineInstanceHandle>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("bridge not initialized"), 1));
    }
    if (desc.worldKey == 0u || desc.assetGuid == 0u) {
        return Result<SpineInstanceHandle>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("worldKey and assetGuid must be non-zero"), 2));
    }
    AssetSlot* asset = FindAsset(desc.assetGuid);
    if (asset == nullptr) {
        return Result<SpineInstanceHandle>::Failure(
            MakeSpineError(ErrorCode::MissingDependency, StringView("Spine asset not loaded"), 3));
    }

    uint32_t freeIdx = UINT32_MAX;
    for (uint32_t i = 0u; i < static_cast<uint32_t>(m_instances.Size()); ++i) {
        if (!m_instances[i].alive) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx == UINT32_MAX) {
        return Result<SpineInstanceHandle>::Failure(
            MakeSpineError(ErrorCode::OutOfCapacity, StringView("Spine instance pool full"), 4));
    }

    const Result<nova::spine::SpineInstanceHandle> privRes =
        m_privateRuntime->CreateInstance(asset->current.privateHandle, static_cast<uint32_t>(desc.creationOrder));
    if (privRes.IsErr()) {
        return Result<SpineInstanceHandle>::Failure(privRes.GetError());
    }

    InstanceSlot& slot = m_instances[freeIdx];
    slot.alive = true;
    if (slot.generation == 0u) {
        slot.generation = 1u;
    }
    slot.session = m_config.session;
    slot.worldKey = desc.worldKey;
    slot.hostEntity = desc.hostEntity;
    slot.hostUuid = desc.hostUuid;
    slot.componentLocalKey = desc.componentLocalKey;
    slot.creationOrder = desc.creationOrder;
    slot.clockDomain = desc.clockDomain;
    slot.hostGeneration = desc.hostGeneration;
    slot.boundAsset = asset->current;
    slot.privateInstance = privRes.Value();

    slot.paused = false;
    slot.timeScale = 1.0f;
    slot.skinVersion = 0u;
    slot.stateMutationVersion = 0u;
    slot.isolatedAfterError = false;
    slot.hasPublishedSnapshot = false;
    slot.lastAdvanceSeq = 0u;
    slot.poseVersion = 0u;
    slot.asyncInFlight = false;
    slot.inFlightRequestSeq = 0u;
    slot.activeSkinCount = 0u;
    slot.activeCompositeSkin.Clear();
    slot.activeOverrideCount = 0u;
    slot.hasCustomMixTable = false;
    slot.mixRuleTable.Reset();
    for (uint32_t t = 0u; t < kMaxTracksPerInstance; ++t) {
        slot.trackLastAnimKey[t] = 0u;
        slot.trackLastAnimName[t].Clear();
        slot.trackLastAppliedMix[t] = 0.0f;
    }
    slot.boneAttachmentCount = 0u;
    slot.interleaveBindingCount = 0u;
    slot.publishedSnapshot.ClearData();
    slot.pendingEvents.Clear();
    slot.stepEventQueue.Clear();

    ++asset->activeInstanceRefCount;
    ++asset->currentHandleRefCount;
    ++m_diagnostics.activeAssetLeaseCount;
    m_diagnostics.activePageLeaseCount += slot.boundAsset.pageCount;

    return Result<SpineInstanceHandle>::Success(
        SpineInstanceHandle{slot.session, slot.worldKey, freeIdx, slot.generation});
}

Result<void> SpineBridge2D::DestroyInstance(SpineInstanceHandle handle) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid or stale SpineInstanceHandle"), 1));
    }

    for (size_t i = m_nextTurnCommands.Size(); i > 0u; --i) {
        if (m_nextTurnCommands[i - 1u].target == handle) {
            SwapRemoveResult removed{};
            (void)m_nextTurnCommands.TrySwapRemove(i - 1u, removed);
        }
    }

    // Destroy P03 instance BEFORE potentially releasing a retired P03 private asset handle!
    if (slot->privateInstance.IsValid()) {
        m_privateRuntime->DestroyInstance(slot->privateInstance);
    }

    AssetSlot* asset = FindAsset(slot->boundAsset.assetGuid);
    if (asset != nullptr && asset->activeInstanceRefCount > 0u) {
        --asset->activeInstanceRefCount;
        if (m_diagnostics.activeAssetLeaseCount > 0u) {
            --m_diagnostics.activeAssetLeaseCount;
        }
        if (m_diagnostics.activePageLeaseCount >= slot->boundAsset.pageCount) {
            m_diagnostics.activePageLeaseCount -= slot->boundAsset.pageCount;
        }
        if (slot->boundAsset.privateHandle == asset->current.privateHandle) {
            if (asset->currentHandleRefCount > 0u) {
                --asset->currentHandleRefCount;
            }
        } else if (slot->boundAsset.privateHandle.IsValid()) {
            for (uint32_t r = 0u; r < asset->retiredHandleCount; ++r) {
                if (asset->retiredHandles[r].handle == slot->boundAsset.privateHandle) {
                    if (asset->retiredHandles[r].refCount > 0u) {
                        --asset->retiredHandles[r].refCount;
                    }
                    if (asset->retiredHandles[r].refCount == 0u) {
                        m_privateRuntime->ReleaseAsset(asset->retiredHandles[r].handle);
                        const uint32_t last = asset->retiredHandleCount - 1u;
                        if (r != last) {
                            asset->retiredHandles[r] = asset->retiredHandles[last];
                        }
                        --asset->retiredHandleCount;
                    }
                    break;
                }
            }
        }
    }

    slot->alive = false;
    slot->generation = (slot->generation == UINT32_MAX) ? 1u : (slot->generation + 1u);
    slot->boundAsset.Clear();
    slot->privateInstance = {};
    slot->paused = false;
    slot->timeScale = 1.0f;
    slot->skinVersion = 0u;
    slot->stateMutationVersion = 0u;
    slot->isolatedAfterError = false;
    slot->hasPublishedSnapshot = false;
    slot->lastAdvanceSeq = 0u;
    slot->poseVersion = 0u;
    slot->asyncInFlight = false;
    slot->inFlightRequestSeq = 0u;
    slot->activeSkinCount = 0u;
    slot->activeCompositeSkin.Clear();
    slot->activeOverrideCount = 0u;
    slot->hasCustomMixTable = false;
    slot->mixRuleTable.Reset();
    for (uint32_t t = 0u; t < kMaxTracksPerInstance; ++t) {
        slot->trackLastAnimKey[t] = 0u;
        slot->trackLastAnimName[t].Clear();
        slot->trackLastAppliedMix[t] = 0.0f;
    }
    slot->boneAttachmentCount = 0u;
    slot->interleaveBindingCount = 0u;
    slot->publishedSnapshot.ClearData();
    slot->pendingEvents.Clear();
    slot->stepEventQueue.Clear();
    return Result<void>::Success();
}

bool SpineBridge2D::IsInstanceAlive(SpineInstanceHandle handle) const noexcept {
    return ResolveInstance(handle) != nullptr;
}

Result<void> SpineBridge2D::UpdateHostGeneration(SpineInstanceHandle handle, uint32_t newHostGen) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    slot->hostGeneration = newHostGen;
    return Result<void>::Success();
}

Result<void> SpineBridge2D::AppendBackendEvents(const InstanceSlot& inst,
                                                Span<const nova::spine::SpineTrackEvent> rawEvents,
                                                Array<SpineEventRecord>& dstEvents) const noexcept {
    if (rawEvents.Size() == 0u) {
        return Result<void>::Success();
    }
    const size_t needed = dstEvents.Size() + rawEvents.Size();
    if (needed > dstEvents.Capacity() && !dstEvents.Reserve(needed)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to reserve SpineEventRecord buffer"), 1));
    }
    const SpineInstanceHandle handle{inst.session, inst.worldKey,
                                     static_cast<uint32_t>(&inst - m_instances.Data()), inst.generation};
    for (size_t i = 0u; i < rawEvents.Size(); ++i) {
        const nova::spine::SpineTrackEvent& src = rawEvents[i];
        SpineEventRecord dst{};
        dst.session = inst.session;
        dst.worldKey = inst.worldKey;
        dst.instance = handle;
        dst.playbackId = src.playId;
        dst.trackIndex = src.trackIndex;
        dst.loopIndex = src.loopIndex;
        dst.kind = ConvertEventKind(src.kind);
        dst.localTime = src.localTime;
        dst.sourceOrder = src.sourceOrder;
        dst.intValue = src.intValue;
        dst.floatValue = src.floatValue;
        CopyEventText(src, dst);
        (void)dstEvents.TryPushBack(dst);
    }
    return Result<void>::Success();
}

void SpineBridge2D::PopulateStepEventQueue(InstanceSlot& inst,
                                           uint64_t advanceSeq,
                                           Span<const nova::spine::SpineTrackEvent> rawEvents) const noexcept {
    for (size_t i = 0u; i < rawEvents.Size(); ++i) {
        const nova::spine::SpineTrackEvent& src = rawEvents[i];
        if (src.kind != nova::spine::SpineTrackEventKind::UserEvent) {
            continue;
        }
        SpineEventRecord rec{};
        CopyEventText(src, rec);
        SpineAnimationEvent ev{};
        ev.name = rec.eventName;
        ev.nameTruncated = rec.eventNameTruncated;
        ev.stringValue = rec.stringValue;
        ev.stringTruncated = rec.stringValueTruncated;
        if (m_capabilities.runtimeMode == SpineRuntimeMode::MockPrivateBridge && ev.name.View().IsEmpty() &&
            !ev.nameTruncated && !ev.stringValue.View().IsEmpty()) {
            ev.name = ev.stringValue;
        }
        ev.intValue = src.intValue;
        ev.floatValue = src.floatValue;
        ev.trackIndex = src.trackIndex;
        ev.timeSec = src.localTime;
        ev.loopIndex = src.loopIndex;
        ev.sourceOrder = src.sourceOrder;
        ev.playbackId = src.playId;
        ev.advanceSeq = advanceSeq;
        (void)inst.stepEventQueue.Push(ev);
    }
}

void SpineBridge2D::PopulateStepEventQueueFromRecords(InstanceSlot& inst,
                                                      uint64_t advanceSeq,
                                                      Span<const SpineEventRecord> records) const noexcept {
    for (size_t i = 0u; i < records.Size(); ++i) {
        const SpineEventRecord& src = records[i];
        if (src.kind != SpineEventKind::UserEvent) {
            continue;
        }
        SpineAnimationEvent ev{};
        ev.name = src.eventName;
        ev.nameTruncated = src.eventNameTruncated;
        ev.stringValue = src.stringValue;
        ev.stringTruncated = src.stringValueTruncated;
        if (m_capabilities.runtimeMode == SpineRuntimeMode::MockPrivateBridge && ev.name.View().IsEmpty() &&
            !ev.nameTruncated && !ev.stringValue.View().IsEmpty()) {
            ev.name = ev.stringValue;
        }
        ev.intValue = src.intValue;
        ev.floatValue = src.floatValue;
        ev.trackIndex = src.trackIndex;
        ev.timeSec = src.localTime;
        ev.loopIndex = src.loopIndex;
        ev.sourceOrder = src.sourceOrder;
        ev.playbackId = src.playbackId;
        ev.advanceSeq = advanceSeq;
        (void)inst.stepEventQueue.Push(ev);
    }
}

float SpineBridge2D::ResolveEffectiveMixDuration(const InstanceSlot& slot,
                                                 uint32_t trackIndex,
                                                 uint32_t toAnimKey,
                                                 StringView toAnimName,
                                                 float mixDurationOverride) const noexcept {
    if (mixDurationOverride >= 0.0f) {
        return mixDurationOverride == 0.0f ? 0.0f : mixDurationOverride;
    }
    if (!slot.hasCustomMixTable || trackIndex >= kMaxTracksPerInstance) {
        return mixDurationOverride;
    }
    StringView fromName = slot.trackLastAnimName[trackIndex].View();
    if (fromName.IsEmpty() && slot.trackLastAnimKey[trackIndex] != 0u) {
        fromName = slot.boundAsset.nameTable.FindAnimationName(slot.trackLastAnimKey[trackIndex]);
    }
    StringView resolvedToName = toAnimName;
    if (resolvedToName.IsEmpty() && toAnimKey != 0u) {
        resolvedToName = slot.boundAsset.nameTable.FindAnimationName(toAnimKey);
    }
    return slot.mixRuleTable.QueryMixDuration(fromName, resolvedToName);
}

Result<uint64_t> SpineBridge2D::SetAnimation(SpineInstanceHandle handle,
                                             uint32_t trackIndex,
                                             uint32_t animationKey,
                                             bool loop,
                                             float mixDurationOverride) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (trackIndex >= kMaxTracksPerInstance || animationKey == 0u) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid trackIndex or animationKey"), 2));
    }
    if (!IsFiniteFloat(mixDurationOverride)) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite mixDuration"), 3));
    }

    const float effectiveMix =
        ResolveEffectiveMixDuration(*slot, trackIndex, animationKey, StringView{}, mixDurationOverride);

    // Re-entrancy boundary (spine.md §3.2): writes during event callbacks queue to next turn!
    if (m_dispatchingCallbacks) {
        const uint64_t reservedId = m_nextPlayId++;
        DeferredCommand cmd{};
        cmd.target = handle;
        cmd.kind = DeferredCmdKind::SetAnimation;
        cmd.trackIndex = trackIndex;
        cmd.animationKey = animationKey;
        cmd.loop = loop;
        cmd.mixDuration = effectiveMix;
        cmd.preallocatedPlayId = reservedId;
        if (!m_nextTurnCommands.TryPushBack(cmd)) {
            return Result<uint64_t>::Failure(
                MakeSpineError(ErrorCode::OutOfCapacity, StringView("next-turn command queue full"), 4));
        }
        return Result<uint64_t>::Success(reservedId);
    }

    nova::spine::SpineTrackCommand cmd{};
    cmd.trackIndex = trackIndex;
    cmd.animationKey = animationKey;
    cmd.loop = loop;
    cmd.isQueue = false;
    cmd.isEmptyFade = false;
    cmd.mixDurationSeconds = effectiveMix;

    uint32_t immCount = 0u;
    if (!slot->hasPublishedSnapshot) slot->publishedSnapshot.bonePoses.Clear();
    const Result<uint64_t> res = m_privateRuntime->SubmitTrackCommand(
        slot->privateInstance, cmd,
        Span<nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), m_config.maxEventBufferPerEval), immCount);
    if (res.IsErr()) {
        return res;
    }
    slot->trackLastAnimKey[trackIndex] = animationKey;
    slot->trackLastAnimName[trackIndex].Assign(slot->boundAsset.nameTable.FindAnimationName(animationKey));
    slot->trackLastAppliedMix[trackIndex] = (effectiveMix >= 0.0f) ? effectiveMix : 0.0f;
    InvalidateInFlightAsyncState(*slot);
    const Result<void> evRes = AppendBackendEvents(
        *slot, Span<const nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), immCount), slot->pendingEvents);
    if (evRes.IsErr()) {
        return Result<uint64_t>::Failure(evRes.GetError());
    }
    return res;
}

Result<uint64_t> SpineBridge2D::AddAnimation(SpineInstanceHandle handle,
                                             uint32_t trackIndex,
                                             uint32_t animationKey,
                                             bool loop,
                                             float delaySeconds,
                                             float mixDurationOverride) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (trackIndex >= kMaxTracksPerInstance || animationKey == 0u) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid trackIndex or animationKey"), 2));
    }
    if (!IsFiniteFloat(delaySeconds) || !IsFiniteFloat(mixDurationOverride)) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite delay or mixDuration"), 3));
    }

    const float effectiveMix =
        ResolveEffectiveMixDuration(*slot, trackIndex, animationKey, StringView{}, mixDurationOverride);

    if (m_dispatchingCallbacks) {
        const uint64_t reservedId = m_nextPlayId++;
        DeferredCommand cmd{};
        cmd.target = handle;
        cmd.kind = DeferredCmdKind::AddAnimation;
        cmd.trackIndex = trackIndex;
        cmd.animationKey = animationKey;
        cmd.loop = loop;
        cmd.delaySeconds = delaySeconds;
        cmd.mixDuration = effectiveMix;
        cmd.preallocatedPlayId = reservedId;
        if (!m_nextTurnCommands.TryPushBack(cmd)) {
            return Result<uint64_t>::Failure(
                MakeSpineError(ErrorCode::OutOfCapacity, StringView("next-turn command queue full"), 4));
        }
        return Result<uint64_t>::Success(reservedId);
    }

    nova::spine::SpineTrackCommand cmd{};
    cmd.trackIndex = trackIndex;
    cmd.animationKey = animationKey;
    cmd.loop = loop;
    cmd.isQueue = true;
    cmd.isEmptyFade = false;
    cmd.delaySeconds = delaySeconds;
    cmd.mixDurationSeconds = effectiveMix;

    uint32_t immCount = 0u;
    if (!slot->hasPublishedSnapshot) slot->publishedSnapshot.bonePoses.Clear();
    const Result<uint64_t> res = m_privateRuntime->SubmitTrackCommand(
        slot->privateInstance, cmd,
        Span<nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), m_config.maxEventBufferPerEval), immCount);
    if (res.IsErr()) {
        return res;
    }
    slot->trackLastAnimKey[trackIndex] = animationKey;
    slot->trackLastAnimName[trackIndex].Assign(slot->boundAsset.nameTable.FindAnimationName(animationKey));
    slot->trackLastAppliedMix[trackIndex] = (effectiveMix >= 0.0f) ? effectiveMix : 0.0f;
    InvalidateInFlightAsyncState(*slot);
    const Result<void> evRes = AppendBackendEvents(
        *slot, Span<const nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), immCount), slot->pendingEvents);
    if (evRes.IsErr()) {
        return Result<uint64_t>::Failure(evRes.GetError());
    }
    return res;
}

Result<uint64_t> SpineBridge2D::SetEmptyAnimation(SpineInstanceHandle handle,
                                                  uint32_t trackIndex,
                                                  float mixDuration) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (trackIndex >= kMaxTracksPerInstance || !IsFiniteFloat(mixDuration) || mixDuration < 0.0f) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid trackIndex or mixDuration"), 2));
    }

    if (m_dispatchingCallbacks) {
        const uint64_t reservedId = m_nextPlayId++;
        DeferredCommand cmd{};
        cmd.target = handle;
        cmd.kind = DeferredCmdKind::SetEmptyAnimation;
        cmd.trackIndex = trackIndex;
        cmd.mixDuration = mixDuration;
        cmd.preallocatedPlayId = reservedId;
        if (!m_nextTurnCommands.TryPushBack(cmd)) {
            return Result<uint64_t>::Failure(
                MakeSpineError(ErrorCode::OutOfCapacity, StringView("next-turn command queue full"), 3));
        }
        return Result<uint64_t>::Success(reservedId);
    }

    nova::spine::SpineTrackCommand cmd{};
    cmd.trackIndex = trackIndex;
    cmd.animationKey = 0u;
    cmd.loop = false;
    cmd.isQueue = false;
    cmd.isEmptyFade = true;
    cmd.mixDurationSeconds = mixDuration;

    uint32_t immCount = 0u;
    if (!slot->hasPublishedSnapshot) slot->publishedSnapshot.bonePoses.Clear();
    const Result<uint64_t> res = m_privateRuntime->SubmitTrackCommand(
        slot->privateInstance, cmd,
        Span<nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), m_config.maxEventBufferPerEval), immCount);
    if (res.IsErr()) {
        return res;
    }
    slot->trackLastAnimKey[trackIndex] = 0u;
    slot->trackLastAnimName[trackIndex].Clear();
    slot->trackLastAppliedMix[trackIndex] = mixDuration;
    InvalidateInFlightAsyncState(*slot);
    const Result<void> evRes = AppendBackendEvents(
        *slot, Span<const nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), immCount), slot->pendingEvents);
    if (evRes.IsErr()) {
        return Result<uint64_t>::Failure(evRes.GetError());
    }
    return res;
}

Result<void> SpineBridge2D::ClearTrack(SpineInstanceHandle handle, uint32_t trackIndex) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (trackIndex >= kMaxTracksPerInstance) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidArgument, StringView("trackIndex out of range"), 2));
    }
    if (m_dispatchingCallbacks) {
        DeferredCommand cmd{};
        cmd.target = handle;
        cmd.kind = DeferredCmdKind::ClearTrack;
        cmd.trackIndex = trackIndex;
        if (!m_nextTurnCommands.TryPushBack(cmd)) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::OutOfCapacity, StringView("next-turn command queue full"), 3));
        }
        return Result<void>::Success();
    }
    uint32_t immCount = 0u;
    if (!slot->hasPublishedSnapshot) slot->publishedSnapshot.bonePoses.Clear();
    const Result<void> res = m_privateRuntime->ClearTrack(
        slot->privateInstance, trackIndex,
        Span<nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), m_config.maxEventBufferPerEval), immCount);
    if (res.IsErr()) {
        return res;
    }
    slot->trackLastAnimKey[trackIndex] = 0u;
    slot->trackLastAnimName[trackIndex].Clear();
    slot->trackLastAppliedMix[trackIndex] = 0.0f;
    InvalidateInFlightAsyncState(*slot);
    return AppendBackendEvents(
        *slot, Span<const nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), immCount), slot->pendingEvents);
}

Result<void> SpineBridge2D::ClearTracks(SpineInstanceHandle handle) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (m_dispatchingCallbacks) {
        DeferredCommand cmd{};
        cmd.target = handle;
        cmd.kind = DeferredCmdKind::ClearTracks;
        if (!m_nextTurnCommands.TryPushBack(cmd)) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::OutOfCapacity, StringView("next-turn command queue full"), 2));
        }
        return Result<void>::Success();
    }
    for (uint32_t t = 0u; t < kMaxTracksPerInstance; ++t) {
        uint32_t immCount = 0u;
        if (!slot->hasPublishedSnapshot) slot->publishedSnapshot.bonePoses.Clear();
        const Result<void> res = m_privateRuntime->ClearTrack(
            slot->privateInstance, t,
            Span<nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), m_config.maxEventBufferPerEval), immCount);
        if (res.IsErr()) {
            return res;
        }
        slot->trackLastAnimKey[t] = 0u;
        slot->trackLastAnimName[t].Clear();
        slot->trackLastAppliedMix[t] = 0.0f;
        const Result<void> evRes = AppendBackendEvents(
            *slot, Span<const nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), immCount), slot->pendingEvents);
        if (evRes.IsErr()) {
            return evRes;
        }
    }
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

Result<void> SpineBridge2D::FullReset(SpineInstanceHandle handle) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (m_dispatchingCallbacks) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("cannot FullReset re-entrantly inside callback"), 2));
    }
    if (!slot->hasPublishedSnapshot) slot->publishedSnapshot.bonePoses.Clear();
    const Result<void> res = m_privateRuntime->ResetInstance(slot->privateInstance);
    if (res.IsErr()) {
        return res;
    }
    slot->activeSkinCount = 0u;
    slot->activeCompositeSkin.Clear();
    slot->activeOverrideCount = 0u;
    slot->hasCustomMixTable = false;
    slot->mixRuleTable.Reset();
    for (uint32_t t = 0u; t < kMaxTracksPerInstance; ++t) {
        slot->trackLastAnimKey[t] = 0u;
        slot->trackLastAnimName[t].Clear();
        slot->trackLastAppliedMix[t] = 0.0f;
    }
    slot->isolatedAfterError = false;
    slot->pendingEvents.Clear();
    slot->stepEventQueue.Clear();
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

Result<void> SpineBridge2D::SetMixRuleTable(SpineInstanceHandle handle, const SpineMixRuleTable& table) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    slot->mixRuleTable = table;
    slot->hasCustomMixTable = true;
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

Result<void> SpineBridge2D::SetMixDuration(SpineInstanceHandle handle,
                                           StringView fromAnim,
                                           StringView toAnim,
                                           float durationSec) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    const Result<void> res = slot->mixRuleTable.SetMixDuration(fromAnim, toAnim, durationSec);
    if (res.IsOk()) {
        slot->hasCustomMixTable = true;
        InvalidateInFlightAsyncState(*slot);
    }
    return res;
}

Result<void> SpineBridge2D::SetMixDurationByKey(SpineInstanceHandle handle,
                                                uint32_t fromAnimKey,
                                                uint32_t toAnimKey,
                                                float durationSec) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (fromAnimKey == 0u && toAnimKey == 0u) {
        return SetDefaultMixDuration(handle, durationSec);
    }
    if (fromAnimKey == 0u || toAnimKey == 0u) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("both fromAnimKey and toAnimKey must be non-zero"), 2));
    }
    const StringView fromName = slot->boundAsset.nameTable.FindAnimationName(fromAnimKey);
    const StringView toName = slot->boundAsset.nameTable.FindAnimationName(toAnimKey);
    if (fromName.IsEmpty() || toName.IsEmpty()) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("unknown or ambiguous Spine animation key for mix rule"), 3));
    }
    return SetMixDuration(handle, fromName, toName, durationSec);
}

Result<void> SpineBridge2D::SetDefaultMixDuration(SpineInstanceHandle handle, float durationSec) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    const Result<void> res = slot->mixRuleTable.SetDefaultMixDuration(durationSec);
    if (res.IsOk()) {
        slot->hasCustomMixTable = true;
        InvalidateInFlightAsyncState(*slot);
    }
    return res;
}

Result<float> SpineBridge2D::QueryMixDuration(SpineInstanceHandle handle,
                                              StringView fromAnim,
                                              StringView toAnim) const noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<float>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    return Result<float>::Success(slot->mixRuleTable.QueryMixDuration(fromAnim, toAnim));
}

Result<float> SpineBridge2D::QueryLastAppliedMixDuration(SpineInstanceHandle handle,
                                                         uint32_t trackIndex) const noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<float>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (trackIndex >= kMaxTracksPerInstance) {
        return Result<float>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("trackIndex out of range"), 2));
    }
    return Result<float>::Success(slot->trackLastAppliedMix[trackIndex]);
}

Result<uint64_t> SpineBridge2D::SetAnimationByName(SpineInstanceHandle handle,
                                                   uint32_t trackIndex,
                                                   StringView animationName,
                                                   bool loop,
                                                   float mixDurationOverride) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (animationName.IsEmpty() || animationName.Size() >= kMaxEventTextBytes) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid animation name"), 2));
    }
    if (!IsFiniteFloat(mixDurationOverride)) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite mixDuration"), 3));
    }
    const uint32_t animKey = slot->boundAsset.nameTable.FindAnimationKey(animationName);
    if (animKey == 0u) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("unknown or ambiguous Spine animation name"), 4));
    }
    const float effectiveMix =
        ResolveEffectiveMixDuration(*slot, trackIndex, animKey, animationName, mixDurationOverride);
    const Result<uint64_t> res = SetAnimation(handle, trackIndex, animKey, loop, effectiveMix);
    if (res.IsOk() && !m_dispatchingCallbacks && trackIndex < kMaxTracksPerInstance) {
        slot->trackLastAnimName[trackIndex].Assign(animationName);
    }
    return res;
}

Result<uint64_t> SpineBridge2D::AddAnimationByName(SpineInstanceHandle handle,
                                                   uint32_t trackIndex,
                                                   StringView animationName,
                                                   bool loop,
                                                   float delaySeconds,
                                                   float mixDurationOverride) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (animationName.IsEmpty() || animationName.Size() >= kMaxEventTextBytes) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid animation name"), 2));
    }
    if (!IsFiniteFloat(delaySeconds) || !IsFiniteFloat(mixDurationOverride)) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite delay or mixDuration"), 3));
    }
    const uint32_t animKey = slot->boundAsset.nameTable.FindAnimationKey(animationName);
    if (animKey == 0u) {
        return Result<uint64_t>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("unknown or ambiguous Spine animation name"), 4));
    }
    const float effectiveMix =
        ResolveEffectiveMixDuration(*slot, trackIndex, animKey, animationName, mixDurationOverride);
    const Result<uint64_t> res = AddAnimation(handle, trackIndex, animKey, loop, delaySeconds, effectiveMix);
    if (res.IsOk() && !m_dispatchingCallbacks && trackIndex < kMaxTracksPerInstance) {
        slot->trackLastAnimName[trackIndex].Assign(animationName);
    }
    return res;
}

Result<void> SpineBridge2D::SetPaused(SpineInstanceHandle handle, bool paused) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    slot->paused = paused;
    return Result<void>::Success();
}

Result<void> SpineBridge2D::SetTimeScale(SpineInstanceHandle handle, float timeScale) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (!IsFiniteFloat(timeScale) || timeScale < 0.0f) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::InvalidArgument, StringView("timeScale must be finite non-negative (reverse playback rejected)"), 2));
    }
    const Result<void> res = m_privateRuntime->SetTimeScale(slot->privateInstance, timeScale);
    if (res.IsErr()) {
        return res;
    }
    slot->timeScale = timeScale;
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

Result<void> SpineBridge2D::ApplyOutfit(SpineInstanceHandle handle,
                                        Span<const uint32_t> skinKeys,
                                        Span<const SpineSlotOverrideRequest> overrides) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (skinKeys.Size() > kMaxSkinsInCombination || overrides.Size() > kMaxSlotOverrides) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfCapacity, StringView("skin combination or slot override exceeds limit"), 2));
    }

    // Prepare skin layers & override candidates; apply skin combination atomically first (P03 validates all skins).
    FixedArray<nova::spine::SpineSkinLayerEntry, kMaxSkinsInCombination> skinEntries{};
    for (size_t i = 0u; i < skinKeys.Size(); ++i) {
        skinEntries[i] = nova::spine::SpineSkinLayerEntry{skinKeys[i]};
    }

    // Pre-validate override syntax before mutating anything so missing/invalid override preserves entire old outfit!
    FixedArray<nova::spine::SpineAttachmentOverride, kMaxSlotOverrides> convertedOverrides{};
    for (size_t i = 0u; i < overrides.Size(); ++i) {
        const SpineSlotOverrideRequest& req = overrides[i];
        if (req.slotKey == 0u) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidArgument, StringView("slotKey cannot be zero"), static_cast<uint32_t>(i)));
        }
        nova::spine::SpineAttachmentOverride ov{};
        ov.slotKey = req.slotKey;
        ov.explicitClear = req.explicitClear || (req.attachmentKey == kExplicitClearAttachmentKey);
        ov.clearOverride = req.clearOverride;
        ov.attachmentKey = ov.explicitClear ? 0u : req.attachmentKey;
        if (!ov.clearOverride && !ov.explicitClear && ov.attachmentKey == 0u) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::NotFound, StringView("missing required attachment key in outfit swap"),
                static_cast<uint32_t>(i)));
        }
        convertedOverrides[i] = ov;
    }

    // Save previous skins so if an override fails on P03 we can roll back skins cleanly.
    FixedArray<nova::spine::SpineSkinLayerEntry, kMaxSkinsInCombination> prevSkinEntries{};
    for (uint32_t i = 0u; i < slot->activeSkinCount; ++i) {
        prevSkinEntries[i] = nova::spine::SpineSkinLayerEntry{slot->activeSkins[i]};
    }

    if (!slot->hasPublishedSnapshot) slot->publishedSnapshot.bonePoses.Clear();
    const Result<void> skinRes = m_privateRuntime->SetSkinCombination(
        slot->privateInstance, Span<const nova::spine::SpineSkinLayerEntry>(skinEntries.Data(), skinKeys.Size()));
    if (skinRes.IsErr()) {
        return skinRes;
    }

    for (size_t i = 0u; i < overrides.Size(); ++i) {
        const Result<void> ovRes = m_privateRuntime->ApplyAttachmentOverride(slot->privateInstance, convertedOverrides[i]);
        if (ovRes.IsErr()) {
            // Roll back any newly applied overrides [0..i-1], then restore previous skins & overrides atomically.
            for (size_t k = 0u; k < i; ++k) {
                nova::spine::SpineAttachmentOverride undo{};
                undo.slotKey = convertedOverrides[k].slotKey;
                undo.clearOverride = true;
                (void)m_privateRuntime->ApplyAttachmentOverride(slot->privateInstance, undo);
            }
            (void)m_privateRuntime->SetSkinCombination(
                slot->privateInstance,
                Span<const nova::spine::SpineSkinLayerEntry>(prevSkinEntries.Data(), slot->activeSkinCount));
            for (uint32_t j = 0u; j < slot->activeOverrideCount; ++j) {
                (void)m_privateRuntime->ApplyAttachmentOverride(slot->privateInstance, slot->activeOverrides[j]);
            }
            return ovRes;
        }
    }

    // Clear any stale prior overrides whose slotKey is omitted from the new outfit so P03 never retains untracked overrides.
    for (uint32_t oldIdx = 0u; oldIdx < slot->activeOverrideCount; ++oldIdx) {
        const uint32_t oldSlotKey = slot->activeOverrides[oldIdx].slotKey;
        bool presentInNew = false;
        for (size_t newIdx = 0u; newIdx < overrides.Size(); ++newIdx) {
            if (convertedOverrides[newIdx].slotKey == oldSlotKey) {
                presentInNew = true;
                break;
            }
        }
        if (!presentInNew) {
            nova::spine::SpineAttachmentOverride clearOld{};
            clearOld.slotKey = oldSlotKey;
            clearOld.clearOverride = true;
            (void)m_privateRuntime->ApplyAttachmentOverride(slot->privateInstance, clearOld);
        }
    }

    slot->activeSkinCount = static_cast<uint32_t>(skinKeys.Size());
    slot->activeCompositeSkin.Clear();
    for (uint32_t i = 0u; i < slot->activeSkinCount; ++i) {
        slot->activeSkins[i] = skinKeys[i];
        const StringView resolvedName = slot->boundAsset.nameTable.FindSkinName(skinKeys[i]);
        if (!resolvedName.IsEmpty()) {
            (void)slot->activeCompositeSkin.AddLayer(resolvedName);
        }
    }
    slot->activeOverrideCount = static_cast<uint32_t>(overrides.Size());
    for (uint32_t i = 0u; i < slot->activeOverrideCount; ++i) {
        slot->activeOverrides[i] = convertedOverrides[i];
    }
    ++slot->skinVersion;
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

Result<void> SpineBridge2D::ApplyCompositeSkin(SpineInstanceHandle handle,
                                               const SpineCompositeSkinSpec& spec) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (spec.layerCount == 0u) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::InvalidArgument, StringView("composite skin spec requires at least one layer"), 2));
    }
    if (spec.layerCount > kMaxCompositeSkinLayers) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfCapacity, StringView("composite skin layer count exceeds limit"), 3));
    }

    // Phase 1: pre-validate ALL layer names before touching P03 or any active skin state!
    FixedArray<nova::spine::SpineSkinLayerEntry, kMaxCompositeSkinLayers> skinEntries{};
    for (uint32_t i = 0u; i < spec.layerCount; ++i) {
        const StringView name = spec.layers[i].View();
        if (name.IsEmpty() || name.Size() >= kMaxEventTextBytes) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid skin layer name in composite spec"), i));
        }
        const uint32_t key = slot->boundAsset.nameTable.FindSkinKey(name);
        if (key == 0u) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::NotFound, StringView("missing or ambiguous skin layer in composite spec"), i));
        }
        skinEntries[i] = nova::spine::SpineSkinLayerEntry{key};
    }

    // Save previous skins so any backend failure rolls back atomically leaving active skin intact.
    FixedArray<nova::spine::SpineSkinLayerEntry, kMaxSkinsInCombination> prevSkinEntries{};
    for (uint32_t i = 0u; i < slot->activeSkinCount; ++i) {
        prevSkinEntries[i] = nova::spine::SpineSkinLayerEntry{slot->activeSkins[i]};
    }

    const Result<void> skinRes = m_privateRuntime->SetSkinCombination(
        slot->privateInstance, Span<const nova::spine::SpineSkinLayerEntry>(skinEntries.Data(), spec.layerCount));
    if (skinRes.IsErr()) {
        return skinRes;
    }

    // Re-apply active slot overrides; roll back to previous skin combination atomically if any fails.
    for (uint32_t i = 0u; i < slot->activeOverrideCount; ++i) {
        const Result<void> ovRes =
            m_privateRuntime->ApplyAttachmentOverride(slot->privateInstance, slot->activeOverrides[i]);
        if (ovRes.IsErr()) {
            (void)m_privateRuntime->SetSkinCombination(
                slot->privateInstance,
                Span<const nova::spine::SpineSkinLayerEntry>(prevSkinEntries.Data(), slot->activeSkinCount));
            for (uint32_t j = 0u; j < slot->activeOverrideCount; ++j) {
                (void)m_privateRuntime->ApplyAttachmentOverride(slot->privateInstance, slot->activeOverrides[j]);
            }
            return ovRes;
        }
    }

    if (!slot->hasPublishedSnapshot) {
        slot->publishedSnapshot.bonePoses.Clear();
    }
    slot->activeSkinCount = spec.layerCount;
    for (uint32_t i = 0u; i < spec.layerCount; ++i) {
        slot->activeSkins[i] = skinEntries[i].skinKey;
    }
    slot->activeCompositeSkin = spec;
    ++slot->skinVersion;
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

Result<SpineCompositeSkinSpec> SpineBridge2D::QueryActiveCompositeSkin(SpineInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<SpineCompositeSkinSpec>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    return Result<SpineCompositeSkinSpec>::Success(slot->activeCompositeSkin);
}

Result<void> SpineBridge2D::SetSlotAttachmentOverride(SpineInstanceHandle handle,
                                                      uint32_t slotKey,
                                                      uint32_t attachmentKey,
                                                      bool explicitClear) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (slotKey == 0u) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidArgument, StringView("slotKey cannot be zero"), 2));
    }

    nova::spine::SpineAttachmentOverride ov{};
    ov.slotKey = slotKey;
    ov.explicitClear = explicitClear || (attachmentKey == kExplicitClearAttachmentKey);
    ov.clearOverride = false;
    ov.attachmentKey = ov.explicitClear ? 0u : attachmentKey;

    const Result<void> applyRes = m_privateRuntime->ApplyAttachmentOverride(slot->privateInstance, ov);
    if (applyRes.IsErr()) {
        return applyRes;
    }

    bool updated = false;
    for (uint32_t i = 0u; i < slot->activeOverrideCount; ++i) {
        if (slot->activeOverrides[i].slotKey == slotKey) {
            slot->activeOverrides[i] = ov;
            updated = true;
            break;
        }
    }
    if (!updated && slot->activeOverrideCount < kMaxSlotOverrides) {
        slot->activeOverrides[slot->activeOverrideCount++] = ov;
    }
    ++slot->skinVersion;
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

Result<void> SpineBridge2D::ClearSlotAttachmentOverride(SpineInstanceHandle handle, uint32_t slotKey) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (slotKey == 0u) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidArgument, StringView("slotKey cannot be zero"), 2));
    }

    nova::spine::SpineAttachmentOverride clearCmd{};
    clearCmd.slotKey = slotKey;
    clearCmd.clearOverride = true;
    const Result<void> applyRes = m_privateRuntime->ApplyAttachmentOverride(slot->privateInstance, clearCmd);
    if (applyRes.IsErr()) {
        return applyRes;
    }

    for (uint32_t i = 0u; i < slot->activeOverrideCount; ++i) {
        if (slot->activeOverrides[i].slotKey == slotKey) {
            for (uint32_t j = i + 1u; j < slot->activeOverrideCount; ++j) {
                slot->activeOverrides[j - 1u] = slot->activeOverrides[j];
            }
            --slot->activeOverrideCount;
            break;
        }
    }
    ++slot->skinVersion;
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

Result<uint32_t> SpineBridge2D::QuerySkinVersion(SpineInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<uint32_t>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    return Result<uint32_t>::Success(slot->skinVersion);
}

Result<void> SpineBridge2D::SetSlotDrawOrder(SpineInstanceHandle handle, Span<const uint32_t> slotKeys) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    const Result<void> res = m_privateRuntime->SetSlotDrawOrder(slot->privateInstance, slotKeys);
    if (res.IsOk()) {
        InvalidateInFlightAsyncState(*slot);
    }
    return res;
}

Result<void> SpineBridge2D::SetSlotVisible(SpineInstanceHandle handle, uint32_t slotKey, bool visible) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    const Result<void> res = m_privateRuntime->SetSlotVisible(slot->privateInstance, slotKey, visible);
    if (res.IsOk()) {
        InvalidateInFlightAsyncState(*slot);
    }
    return res;
}

Result<void> SpineBridge2D::SetClipState(SpineInstanceHandle handle,
                                         bool enabled,
                                         uint32_t contourVertices,
                                         uint32_t endSlotKey,
                                         bool forceOverflowForTest) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    const Result<void> res = m_privateRuntime->SetClipState(slot->privateInstance, enabled, contourVertices, endSlotKey,
                                                            forceOverflowForTest);
    if (res.IsOk()) {
        InvalidateInFlightAsyncState(*slot);
    }
    return res;
}

Result<void> SpineBridge2D::BindBoneAttachment(SpineInstanceHandle handle,
                                               const SpineAttachmentBinding& binding) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (binding.bindingId == 0u || binding.boneKey == 0u || !IsTransformFinite(binding.localOffset) ||
        binding.hostLostPolicy > SpineHostLostPolicy::FreezeLastConfirmed || binding.inheritMask > kSpineInheritAll) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid bone attachment binding"), 2));
    }
    if (binding.hostGeneration != slot->hostGeneration) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::StaleLease, StringView("stale bone attachment host"), binding.hostGeneration));
    }
    for (uint32_t i = 0u; i < slot->boneAttachmentCount; ++i) {
        if (slot->boneAttachments[i].bindingId == binding.bindingId) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::DuplicateKey, StringView("duplicate bone attachment bindingId"), binding.bindingId));
        }
    }
    if (!m_privateRuntime || !m_privateRuntime->HasBoneKey(slot->privateInstance, binding.boneKey)) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::NotFound, StringView("missing or ambiguous Spine attachment bone"), binding.boneKey));
    }
    if (slot->boneAttachmentCount >= kMaxBoneAttachments) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfCapacity, StringView("bone attachment binding table full"), 3));
    }
    const uint32_t idx = slot->boneAttachmentCount++;
    slot->boneAttachments[idx] = binding;
    slot->lastConfirmedAttachmentMatrices[idx] = Transform2D::Identity();
    slot->hasConfirmedAttachmentMatrix[idx] = false;
    return Result<void>::Success();
}

Result<void> SpineBridge2D::DetachBoneAttachment(SpineInstanceHandle handle,
                                                 uint32_t bindingId,
                                                 bool preserveWorldPosition,
                                                 const Transform2D& currentHostToTarget,
                                                 const Transform2D& newParentWorld,
                                                 Transform2D& outDetachedLocal) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    uint32_t found = UINT32_MAX;
    for (uint32_t i = 0u; i < slot->boneAttachmentCount; ++i) {
        if (slot->boneAttachments[i].bindingId == bindingId) {
            found = i;
            break;
        }
    }
    if (found == UINT32_MAX) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("bone attachment binding not found"), bindingId));
    }

    if (preserveWorldPosition) {
        const Result<Transform2D> curWorldRes =
            EvaluateBoneAttachment(handle, bindingId, currentHostToTarget, slot->hostGeneration);
        if (curWorldRes.IsErr()) {
            return Result<void>::Failure(curWorldRes.GetError());
        }
        const Result<Transform2D> localRes = DetachPreservingWorldMatrix(curWorldRes.Value(), newParentWorld);
        if (localRes.IsErr()) {
            return Result<void>::Failure(localRes.GetError());
        }
        outDetachedLocal = localRes.Value();
    } else {
        outDetachedLocal = slot->boneAttachments[found].localOffset;
    }

    const uint32_t last = slot->boneAttachmentCount - 1u;
    if (found != last) {
        slot->boneAttachments[found] = slot->boneAttachments[last];
        slot->lastConfirmedAttachmentMatrices[found] = slot->lastConfirmedAttachmentMatrices[last];
        slot->hasConfirmedAttachmentMatrix[found] = slot->hasConfirmedAttachmentMatrix[last];
    }
    --slot->boneAttachmentCount;
    return Result<void>::Success();
}

Result<Transform2D> SpineBridge2D::EvaluateBoneAttachment(SpineInstanceHandle handle,
                                                          uint32_t bindingId,
                                                          const Transform2D& hostToTarget,
                                                          uint32_t currentHostGeneration) noexcept {
    return ResolveAttachment(handle, bindingId, hostToTarget, currentHostGeneration, false);
}

Result<Transform2D> SpineBridge2D::EvaluateInitialAttachment(SpineInstanceHandle handle, uint32_t bindingId,
                                                          const Transform2D& hostToTarget,
                                                          uint32_t currentHostGeneration) noexcept {
    return ResolveAttachment(handle, bindingId, hostToTarget, currentHostGeneration, true);
}

Result<void> SpineBridge2D::QueryBoneSocketTransform(SpineInstanceHandle handle,
                                                     StringView boneName,
                                                     SpineBoneSocketTransform& outSocket,
                                                     const Transform2D& hostToTarget) const noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (boneName.IsEmpty() || boneName.Size() >= kMaxEventTextBytes) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid bone socket name"), 2));
    }
    if (!IsTransformFinite(hostToTarget)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite hostToTarget in bone socket query"), 3));
    }
    if (!slot->boundAsset.privateHandle.IsValid()) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::MissingDependency, StringView("Spine asset missing"), 4));
    }
    if (!slot->hasPublishedSnapshot || !slot->publishedSnapshot.valid) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("instance has no published pose snapshot"), 5));
    }

    const uint32_t boneKey = slot->boundAsset.nameTable.FindBoneKey(boneName);
    if (boneKey == 0u) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("unknown or ambiguous bone socket name"), 6));
    }

    const SpineBonePose* foundBone = nullptr;
    for (size_t i = 0u; i < slot->publishedSnapshot.bonePoses.Size(); ++i) {
        if (slot->publishedSnapshot.bonePoses[i].boneKey == boneKey) {
            if (foundBone != nullptr) {
                return Result<void>::Failure(
                    MakeSpineError(ErrorCode::NotFound, StringView("ambiguous bone key in published pose"), boneKey));
            }
            foundBone = &slot->publishedSnapshot.bonePoses[i];
        }
    }
    if (foundBone == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("bone socket not found in published pose"), boneKey));
    }

    return DecomposeBoneSocketTransform(hostToTarget, slot->boundAsset.coordMapping.ToTransform2D(),
                                        foundBone->skeletonTransform, slot->boundAsset.coordMapping.flipYToDown,
                                        foundBone->active, outSocket);
}

Result<void> SpineBridge2D::QueryBoneSocketTransformByKey(SpineInstanceHandle handle,
                                                          uint32_t boneKey,
                                                          SpineBoneSocketTransform& outSocket,
                                                          const Transform2D& hostToTarget) const noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (boneKey == 0u) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid bone socket key"), 2));
    }
    if (!IsTransformFinite(hostToTarget)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite hostToTarget in bone socket query"), 3));
    }
    if (!slot->boundAsset.privateHandle.IsValid()) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::MissingDependency, StringView("Spine asset missing"), 4));
    }
    if (!slot->hasPublishedSnapshot || !slot->publishedSnapshot.valid) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("instance has no published pose snapshot"), 5));
    }
    const SpineBonePose* foundBone = nullptr;
    for (size_t i = 0u; i < slot->publishedSnapshot.bonePoses.Size(); ++i) {
        if (slot->publishedSnapshot.bonePoses[i].boneKey == boneKey) {
            if (foundBone != nullptr) {
                return Result<void>::Failure(
                    MakeSpineError(ErrorCode::NotFound, StringView("ambiguous bone key in published pose"), boneKey));
            }
            foundBone = &slot->publishedSnapshot.bonePoses[i];
        }
    }
    if (foundBone == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("bone socket not found in published pose"), boneKey));
    }
    return DecomposeBoneSocketTransform(hostToTarget, slot->boundAsset.coordMapping.ToTransform2D(),
                                        foundBone->skeletonTransform, slot->boundAsset.coordMapping.flipYToDown,
                                        foundBone->active, outSocket);
}

void SpineBridge2D::InvalidateInFlightAsyncState(InstanceSlot& slot) noexcept {
    ++slot.stateMutationVersion;
    if (slot.asyncInFlight) {
        slot.asyncInFlight = false;
        slot.inFlightRequestSeq = 0u;
    }
}

nova::spine::SpineEvaluationBuffers SpineBridge2D::ScratchBuffers(uint32_t effectiveEventCap) noexcept {
    nova::spine::SpineEvaluationBuffers buffers{};
    buffers.vertices = Span<nova::spine::SpineVertex20B>(m_scratchVertices.Data(), m_config.maxVerticesPerPose);
    buffers.darkColors = Span<nova::spine::SpineDarkColor4B>(m_scratchDarkColors.Data(), m_config.maxVerticesPerPose);
    buffers.indices = Span<uint16_t>(m_scratchIndices.Data(), m_config.maxIndicesPerPose);
    buffers.segments = Span<nova::spine::SpineMeshSegment>(m_scratchSegments.Data(), m_config.maxSegmentsPerPose);
    buffers.bonePoses = Span<nova::spine::SpineBonePose>(m_scratchBones.Data(), m_config.maxBonesPerPose);
    buffers.events = Span<nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), effectiveEventCap);
    return buffers;
}

Result<void> SpineBridge2D::CacheInitialBones(InstanceSlot& slot) noexcept {
    if (m_dispatchingCallbacks || slot.isolatedAfterError || slot.asyncInFlight)
        return MakeSpineError(ErrorCode::InvalidState, StringView("cannot sample command attachment"), 1);
    // Reuse the unpublished bone array only. No pose version, next tick or mesh is published.
    // A first visual Advance replaces this scratch state regardless of the sequence it receives.
    auto& bones = slot.publishedSnapshot.bonePoses;
    if (!bones.IsEmpty())
        return Result<void>::Success();
    if (!bones.Reserve(m_config.maxBonesPerPose))
        return MakeSpineError(ErrorCode::OutOfMemory, StringView("initial bone cache"), 2);
    auto buffers = ScratchBuffers(m_config.maxEventBufferPerEval);
    const auto sample =
        m_privateRuntime->StepAndEvaluate(slot.privateInstance, 0.0f, slot.boundAsset.coordMapping, {}, buffers);
    if (sample.IsErr())
        return sample.GetError();
    const uint32_t count = sample.Value().bonePoseCount;
    const auto events = sample.Value().eventCount;
    if (count > buffers.bonePoses.Size() || events > buffers.events.Size()) {
        slot.isolatedAfterError = true;
        return MakeSpineError(ErrorCode::BufferTooSmall, StringView("initial attachment output overflow"), count);
    }
    // AnimationState::apply may visit time-zero keys even with update(0). Keep those
    // events after SetAnimation's Start and before the first positive step's notifications.
    // Only the normal visual Advance dispatches the queue.
    const auto queued = AppendBackendEvents(slot, {buffers.events.Data(), events}, slot.pendingEvents);
    if (queued.IsErr()) {
        slot.isolatedAfterError = true;
        return queued;
    }
    for (uint32_t i = 0u; i < count; ++i) {
        const auto& b = buffers.bonePoses[i];
        (void)bones.TryPushBack(SpineBonePose{b.boneKey, b.skeletonAffine, b.active});
    }
    ++m_diagnostics.totalPoseEvaluations;
    m_diagnostics.totalBonesEvaluated += count;
    return Result<void>::Success();
}

Result<Transform2D> SpineBridge2D::ResolveAttachment(SpineInstanceHandle handle, uint32_t bindingId,
                                                    const Transform2D& hostToTarget,
                                                    uint32_t currentHostGeneration, bool allowInitial) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    const AssetBinding& asset = slot->boundAsset;
    if (!asset.privateHandle.IsValid()) {
        return Result<Transform2D>::Failure(MakeSpineError(ErrorCode::MissingDependency, StringView("asset missing"), 2));
    }

    uint32_t found = UINT32_MAX;
    for (uint32_t i = 0u; i < slot->boneAttachmentCount; ++i) {
        if (slot->boneAttachments[i].bindingId == bindingId) {
            found = i;
            break;
        }
    }
    if (found == UINT32_MAX) {
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("bone attachment binding not found"), bindingId));
    }

    const SpineAttachmentBinding& binding = slot->boneAttachments[found];
    if (currentHostGeneration != binding.hostGeneration || slot->hostGeneration != binding.hostGeneration) {
        if (binding.hostLostPolicy == SpineHostLostPolicy::FreezeLastConfirmed &&
            slot->hasConfirmedAttachmentMatrix[found]) {
            return Result<Transform2D>::Success(slot->lastConfirmedAttachmentMatrices[found]);
        }
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::StaleLease, StringView("host generation mismatch for bone attachment"), bindingId));
    }

    if (!slot->hasPublishedSnapshot) {
        if (!allowInitial)
            return MakeSpineError(ErrorCode::InvalidState, StringView("instance has no published pose snapshot"), bindingId);
        const auto primed = CacheInitialBones(*slot);
        if (primed.IsErr())
            return primed.GetError();
    }

    const SpineBonePose* foundBone = nullptr;
    for (size_t i = 0u; i < slot->publishedSnapshot.bonePoses.Size(); ++i) {
        if (slot->publishedSnapshot.bonePoses[i].boneKey == binding.boneKey) {
            foundBone = &slot->publishedSnapshot.bonePoses[i];
            break;
        }
    }
    if (foundBone == nullptr) {
        return Result<Transform2D>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("boneKey not found in published pose"), binding.boneKey));
    }

    const Transform2D spineToNova = asset.coordMapping.ToTransform2D();
    const Result<Transform2D> res = ComputeBoneAttachmentMatrix(
        hostToTarget, spineToNova, foundBone->skeletonTransform, binding.localOffset, binding.inheritMask);
    if (res.IsOk()) {
        slot->lastConfirmedAttachmentMatrices[found] = res.Value();
        slot->hasConfirmedAttachmentMatrix[found] = true;
    }
    return res;
}

bool SpineBridge2D::HasSlotKey(SpineInstanceHandle handle, uint32_t slotKey) const noexcept {
    const auto* slot = ResolveInstance(handle);
    return slot && m_privateRuntime && m_privateRuntime->HasSlotKey(slot->privateInstance, slotKey);
}

bool SpineBridge2D::HasSlotInterleave(SpineInstanceHandle handle, uint32_t slotKey) const noexcept {
    const auto* slot = ResolveInstance(handle);
    if (slot) {
        for (uint32_t i = 0u; i < slot->interleaveBindingCount; ++i) {
            if (slot->interleaveBindings[i].slotKey == slotKey)
                return true;
        }
    }
    return false;
}

Result<void> SpineBridge2D::BindSlotInterleave(SpineInstanceHandle handle,
                                               const SpineSlotInterleaveBinding& binding) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (binding.bindingId == 0u || binding.slotKey == 0u) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("bindingId and slotKey must be non-zero"), 2));
    }
    if (!HasSlotKey(handle, binding.slotKey)) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::NotFound, StringView("missing or ambiguous Spine interleave slot"), binding.slotKey));
    }
    if (binding.inheritSkeletonClip) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::InvalidArgument, StringView("external slot interleave cannot inherit internal skeleton clip"),
            binding.bindingId));
    }
    for (uint32_t i = 0u; i < slot->interleaveBindingCount; ++i) {
        if (slot->interleaveBindings[i].bindingId == binding.bindingId) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::DuplicateKey, StringView("duplicate slot interleave bindingId"), binding.bindingId));
        }
    }
    if (slot->interleaveBindingCount >= kMaxInterleaveBindings) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfCapacity, StringView("slot interleave binding table full"), 3));
    }

    uint32_t pos = slot->interleaveBindingCount;
    slot->interleaveBindings[pos] = binding;
    ++slot->interleaveBindingCount;
    while (pos > 0u) {
        const SpineSlotInterleaveBinding& prev = slot->interleaveBindings[pos - 1u];
        const SpineSlotInterleaveBinding& cur = slot->interleaveBindings[pos];
        const bool curBeforePrev =
            (cur.slotKey != prev.slotKey)
                ? (cur.slotKey < prev.slotKey)
                : ((cur.side != prev.side) ? (static_cast<uint8_t>(cur.side) < static_cast<uint8_t>(prev.side))
                                           : (cur.sourceOrder < prev.sourceOrder));
        if (!curBeforePrev) {
            break;
        }
        const SpineSlotInterleaveBinding tmp = prev;
        slot->interleaveBindings[pos - 1u] = cur;
        slot->interleaveBindings[pos] = tmp;
        --pos;
    }
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

Result<void> SpineBridge2D::UnbindSlotInterleave(SpineInstanceHandle handle, uint32_t bindingId) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    uint32_t found = UINT32_MAX;
    for (uint32_t i = 0u; i < slot->interleaveBindingCount; ++i) {
        if (slot->interleaveBindings[i].bindingId == bindingId) {
            found = i;
            break;
        }
    }
    if (found == UINT32_MAX) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::NotFound, StringView("slot interleave binding not found"), bindingId));
    }
    for (uint32_t i = found; i + 1u < slot->interleaveBindingCount; ++i) {
        slot->interleaveBindings[i] = slot->interleaveBindings[i + 1u];
    }
    --slot->interleaveBindingCount;
    InvalidateInFlightAsyncState(*slot);
    return Result<void>::Success();
}

void SpineBridge2D::BuildBoundaryRules(
    const InstanceSlot& slot,
    FixedArray<nova::spine::SpineSlotBoundaryRule, kMaxInterleaveBindings>& outRules,
    uint32_t& outCount) const noexcept {
    outCount = slot.interleaveBindingCount;
    for (uint32_t i = 0u; i < slot.interleaveBindingCount; ++i) {
        const SpineSlotInterleaveBinding& b = slot.interleaveBindings[i];
        nova::spine::SpineSlotBoundaryRule rule{};
        rule.slotKey = b.slotKey;
        rule.bindingId = b.bindingId;
        rule.emitBefore = (b.side == SpineSlotSide::BeforeSlot);
        rule.emitAfter = (b.side == SpineSlotSide::AfterSlot);
        rule.followSlotVisibility = b.followSlotVisibility;
        outRules[i] = rule;
    }
}

Result<void> SpineBridge2D::FlushDeferredCommandsForInstance(InstanceSlot& slot) noexcept {
    for (size_t i = 0u; i < m_nextTurnCommands.Size();) {
        const DeferredCommand& cmd = m_nextTurnCommands[i];
        if (cmd.target.session == slot.session && cmd.target.worldKey == slot.worldKey &&
            cmd.target.generation == slot.generation && m_instances.Data() + cmd.target.slotIndex == &slot) {
            Result<void> res = Result<void>::Success();
            uint32_t immCount = 0u;
            Span<nova::spine::SpineTrackEvent> evSpan(m_scratchEvents.Data(), m_config.maxEventBufferPerEval);

            switch (cmd.kind) {
                case DeferredCmdKind::SetAnimation: {
                    nova::spine::SpineTrackCommand tc{};
                    tc.trackIndex = cmd.trackIndex;
                    tc.animationKey = cmd.animationKey;
                    tc.loop = cmd.loop;
                    tc.isQueue = false;
                    tc.isEmptyFade = false;
                    tc.mixDurationSeconds = cmd.mixDuration;
                    const Result<uint64_t> r =
                        m_privateRuntime->SubmitTrackCommand(slot.privateInstance, tc, evSpan, immCount);
                    if (r.IsErr()) {
                        res = Result<void>::Failure(r.GetError());
                    } else if (cmd.trackIndex < kMaxTracksPerInstance) {
                        slot.trackLastAnimKey[cmd.trackIndex] = cmd.animationKey;
                        slot.trackLastAnimName[cmd.trackIndex].Assign(
                            slot.boundAsset.nameTable.FindAnimationName(cmd.animationKey));
                        slot.trackLastAppliedMix[cmd.trackIndex] = (cmd.mixDuration >= 0.0f) ? cmd.mixDuration : 0.0f;
                    }
                    break;
                }
                case DeferredCmdKind::AddAnimation: {
                    nova::spine::SpineTrackCommand tc{};
                    tc.trackIndex = cmd.trackIndex;
                    tc.animationKey = cmd.animationKey;
                    tc.loop = cmd.loop;
                    tc.isQueue = true;
                    tc.isEmptyFade = false;
                    tc.delaySeconds = cmd.delaySeconds;
                    tc.mixDurationSeconds = cmd.mixDuration;
                    const Result<uint64_t> r =
                        m_privateRuntime->SubmitTrackCommand(slot.privateInstance, tc, evSpan, immCount);
                    if (r.IsErr()) {
                        res = Result<void>::Failure(r.GetError());
                    } else if (cmd.trackIndex < kMaxTracksPerInstance) {
                        slot.trackLastAnimKey[cmd.trackIndex] = cmd.animationKey;
                        slot.trackLastAnimName[cmd.trackIndex].Assign(
                            slot.boundAsset.nameTable.FindAnimationName(cmd.animationKey));
                        slot.trackLastAppliedMix[cmd.trackIndex] = (cmd.mixDuration >= 0.0f) ? cmd.mixDuration : 0.0f;
                    }
                    break;
                }
                case DeferredCmdKind::SetEmptyAnimation: {
                    nova::spine::SpineTrackCommand tc{};
                    tc.trackIndex = cmd.trackIndex;
                    tc.isEmptyFade = true;
                    tc.mixDurationSeconds = cmd.mixDuration;
                    const Result<uint64_t> r =
                        m_privateRuntime->SubmitTrackCommand(slot.privateInstance, tc, evSpan, immCount);
                    if (r.IsErr()) {
                        res = Result<void>::Failure(r.GetError());
                    } else if (cmd.trackIndex < kMaxTracksPerInstance) {
                        slot.trackLastAnimKey[cmd.trackIndex] = 0u;
                        slot.trackLastAnimName[cmd.trackIndex].Clear();
                        slot.trackLastAppliedMix[cmd.trackIndex] = cmd.mixDuration;
                    }
                    break;
                }
                case DeferredCmdKind::ClearTrack:
                    res = m_privateRuntime->ClearTrack(slot.privateInstance, cmd.trackIndex, evSpan, immCount);
                    if (res.IsOk() && cmd.trackIndex < kMaxTracksPerInstance) {
                        slot.trackLastAnimKey[cmd.trackIndex] = 0u;
                        slot.trackLastAnimName[cmd.trackIndex].Clear();
                        slot.trackLastAppliedMix[cmd.trackIndex] = 0.0f;
                    }
                    break;
                case DeferredCmdKind::ClearTracks:
                    for (uint32_t t = 0u; t < kMaxTracksPerInstance; ++t) {
                        uint32_t c = 0u;
                        const Result<void> tr = m_privateRuntime->ClearTrack(slot.privateInstance, t, evSpan, c);
                        if (tr.IsErr()) {
                            res = tr;
                            break;
                        }
                        slot.trackLastAnimKey[t] = 0u;
                        slot.trackLastAnimName[t].Clear();
                        slot.trackLastAppliedMix[t] = 0.0f;
                        if (c > 0u) {
                            (void)AppendBackendEvents(
                                slot, Span<const nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), c),
                                slot.pendingEvents);
                        }
                    }
                    immCount = 0u;
                    break;
            }
            if (res.IsOk() && immCount > 0u) {
                res = AppendBackendEvents(
                    slot, Span<const nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), immCount),
                    slot.pendingEvents);
            }

            for (size_t j = i; j + 1u < m_nextTurnCommands.Size(); ++j) {
                m_nextTurnCommands[j] = m_nextTurnCommands[j + 1u];
            }
            m_nextTurnCommands.PopBack();
            if (res.IsErr()) {
                return res;
            }
        } else {
            ++i;
        }
    }
    return Result<void>::Success();
}

Result<void> SpineBridge2D::ConvertBackendOutputToSnapshot(
    const InstanceSlot& inst,
    uint64_t advanceSeq,
    uint64_t nextPoseVersion,
    const nova::spine::SpineEvaluationOutput& backendOut,
    Span<const nova::spine::SpineVertex20B> verts,
    Span<const nova::spine::SpineDarkColor4B> darks,
    Span<const uint16_t> idxs,
    Span<const nova::spine::SpineMeshSegment> segs,
    Span<const nova::spine::SpineBonePose> bones,
    SpineFrameSnapshot& outSnapshot) const noexcept {
    if (backendOut.clipActiveLeaked) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InternalError, StringView("private bridge leaked active clipper state"), 1));
    }

    if (!outSnapshot.bonePoses.Reserve(backendOut.bonePoseCount) ||
        !outSnapshot.vertices.Reserve(backendOut.vertexCount) ||
        !outSnapshot.darkColors.Reserve(backendOut.darkColorCount) ||
        !outSnapshot.indices.Reserve(backendOut.indexCount) ||
        !outSnapshot.segments.Reserve(backendOut.segmentCount) ||
        !outSnapshot.orderedEntries.Reserve(backendOut.segmentCount)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to reserve SpineFrameSnapshot"), 2));
    }

    outSnapshot.ClearData();
    outSnapshot.advanceSeq = advanceSeq;
    outSnapshot.poseVersion = nextPoseVersion;
    outSnapshot.skinVersion = inst.skinVersion;
    const AssetBinding& asset = inst.boundAsset;
    outSnapshot.assetVersion = asset.assetVersion;
    outSnapshot.assetGuid = asset.assetGuid;
    outSnapshot.instance = SpineInstanceHandle{inst.session, inst.worldKey,
                                               static_cast<uint32_t>(&inst - m_instances.Data()), inst.generation};
    outSnapshot.localBounds = backendOut.localBounds;

    for (uint32_t i = 0u; i < backendOut.bonePoseCount; ++i) {
        (void)outSnapshot.bonePoses.TryPushBack(
            SpineBonePose{bones[i].boneKey, bones[i].skeletonAffine, bones[i].active});
    }

    for (uint32_t i = 0u; i < backendOut.vertexCount; ++i) {
        if (!IsFiniteFloat(verts[i].x) || !IsFiniteFloat(verts[i].y) || !IsFiniteFloat(verts[i].u) ||
            !IsFiniteFloat(verts[i].v)) {
            outSnapshot.ClearData();
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::InvalidArgument, StringView("non-finite vertex produced by Spine eval"), i));
        }
        (void)outSnapshot.vertices.TryPushBack(
            render::Vertex2D{verts[i].x, verts[i].y, verts[i].lightColorRGBA, verts[i].u, verts[i].v});
    }

    const bool hasTwoColor = backendOut.darkColorCount > 0u;
    if (hasTwoColor && backendOut.darkColorCount != backendOut.vertexCount) {
        outSnapshot.ClearData();
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::InternalError, StringView("dark-color stream count mismatch with base vertex stream"), 3));
    }
    for (uint32_t i = 0u; i < backendOut.darkColorCount; ++i) {
        (void)outSnapshot.darkColors.TryPushBack(SpineDarkColor2D{darks[i].darkColorRGB0 & 0x00FFFFFFu});
    }
    outSnapshot.hasTwoColor = hasTwoColor;

    for (uint32_t i = 0u; i < backendOut.indexCount; ++i) {
        if (idxs[i] >= backendOut.vertexCount) {
            outSnapshot.ClearData();
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::Overflow, StringView("Spine index out of vertex bounds"), i));
        }
        (void)outSnapshot.indices.TryPushBack(idxs[i]);
    }

    uint32_t meshSegIdx = 0u;
    for (uint32_t i = 0u; i < backendOut.segmentCount; ++i) {
        const nova::spine::SpineMeshSegment& src = segs[i];
        if (src.kind == nova::spine::SpineSegmentKind::Mesh) {
            if (src.blendMode == nova::spine::SpineBlendMode::Screen && !m_capabilities.supportsScreenBlend) {
                outSnapshot.ClearData();
                return Result<void>::Failure(MakeSpineError(
                    ErrorCode::UnsupportedPlatform, StringView("segment requests unsupported Screen blend"), i));
            }
            if (src.pageIndex >= asset.pageCount) {
                outSnapshot.ClearData();
                return Result<void>::Failure(
                    MakeSpineError(ErrorCode::MissingDependency, StringView("segment references out-of-range page"), i));
            }
            SpineMeshSegment seg{};
            seg.segmentIndex = meshSegIdx;
            seg.firstVertex = src.vertexOffset;
            seg.vertexCount = src.vertexCount;
            seg.firstIndex = src.indexOffset;
            seg.indexCount = src.indexCount;
            seg.pageIndex = src.pageIndex;
            seg.pageTextureGuid = asset.pageTextureGuids[src.pageIndex];
            seg.pageTextureHandle = asset.pageTextureHandles[src.pageIndex];
            seg.blendMode = ConvertBlendMode(src.blendMode);
            seg.twoColor = src.usesTwoColorTint;
            seg.clipped = src.isClipped;
            seg.clipStartSlotKey = src.slotKey;
            (void)outSnapshot.segments.TryPushBack(seg);

            SpineOrderedEntry entry{};
            entry.kind = SpineOrderedEntryKind::MeshSegment;
            entry.segmentIndex = meshSegIdx;
            entry.slotKey = src.slotKey;
            entry.visible = true;
            (void)outSnapshot.orderedEntries.TryPushBack(entry);
            ++meshSegIdx;
        } else {
            SpineOrderedEntry entry{};
            entry.kind = SpineOrderedEntryKind::InterleaveMarker;
            entry.interleaveBindingId = src.bindingId;
            entry.slotKey = src.slotKey;
            entry.side = (src.kind == nova::spine::SpineSegmentKind::InterleaveBefore) ? SpineSlotSide::BeforeSlot
                                                                                       : SpineSlotSide::AfterSlot;
            entry.visible = true;
            for (uint32_t b = 0u; b < inst.interleaveBindingCount; ++b) {
                if (inst.interleaveBindings[b].bindingId == src.bindingId) {
                    entry.sourceOrder = inst.interleaveBindings[b].sourceOrder;
                    entry.externalPayloadTag = inst.interleaveBindings[b].externalPayloadTag;
                    break;
                }
            }
            (void)outSnapshot.orderedEntries.TryPushBack(entry);
        }
    }

    outSnapshot.valid = true;
    return Result<void>::Success();
}

Result<void> SpineBridge2D::AdvanceInstance(SpineInstanceHandle handle,
                                            uint64_t advanceSeq,
                                            float deltaSeconds,
                                            uint32_t eventCapacityOverride) noexcept {
    if (m_dispatchingCallbacks) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("recursive AdvanceInstance inside event callback"), 1));
    }
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 2));
    }
    if (slot->isolatedAfterError) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::InvalidState, StringView("instance isolated after mid-eval error; FullReset required"), 3));
    }
    if (slot->asyncInFlight) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::InvalidState, StringView("instance already has an in-flight async evaluation"), 4));
    }
    if (advanceSeq == 0u || !IsFiniteFloat(deltaSeconds) || deltaSeconds < 0.0f) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid advanceSeq or negative/non-finite delta"), 5));
    }

    // Single pose evaluation per advanceSeq (spine.md §5.1, §7.2, V15):
    if (slot->hasPublishedSnapshot && slot->lastAdvanceSeq == advanceSeq) {
        return Result<void>::Success();
    }
    // Reject non-monotonic lower advanceSeq so stale frames can never roll back a newer pose (CORE-37 D2).
    if (slot->hasPublishedSnapshot && advanceSeq < slot->lastAdvanceSeq) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::StaleLease, StringView("non-monotonic lower advanceSeq rejected"), 5));
    }

    const AssetBinding& asset = slot->boundAsset;
    if (!asset.privateHandle.IsValid()) {
        return Result<void>::Failure(MakeSpineError(ErrorCode::MissingDependency, StringView("Spine asset missing"), 6));
    }

    const Result<void> flushRes = FlushDeferredCommandsForInstance(*slot);
    if (flushRes.IsErr()) {
        return flushRes;
    }

    const float effectiveDelta = slot->paused ? 0.0f : deltaSeconds;

    FixedArray<nova::spine::SpineSlotBoundaryRule, kMaxInterleaveBindings> rules{};
    uint32_t ruleCount = 0u;
    BuildBoundaryRules(*slot, rules, ruleCount);

    const uint32_t effectiveEventCap =
        (eventCapacityOverride > 0u && eventCapacityOverride < m_config.maxEventBufferPerEval)
            ? eventCapacityOverride
            : m_config.maxEventBufferPerEval;

    auto buffers = ScratchBuffers(effectiveEventCap);

    const Result<nova::spine::SpineEvaluationOutput> evalRes = m_privateRuntime->StepAndEvaluate(
        slot->privateInstance, effectiveDelta, asset.coordMapping,
        Span<const nova::spine::SpineSlotBoundaryRule>(rules.Data(), ruleCount), buffers);
    if (evalRes.IsErr()) {
        // Keep last published snapshot intact on any error (clip overflow, BufferTooSmall, etc.)!
        return Result<void>::Failure(evalRes.GetError());
    }
    const nova::spine::SpineEvaluationOutput& out = evalRes.Value();

    // Stage candidate snapshot & events before publishing.
    SpineFrameSnapshot candidateSnapshot(m_allocator);
    const uint64_t nextPoseVersion = slot->poseVersion + 1u;
    const Result<void> convRes = ConvertBackendOutputToSnapshot(
        *slot, advanceSeq, nextPoseVersion, out,
        Span<const nova::spine::SpineVertex20B>(m_scratchVertices.Data(), out.vertexCount),
        Span<const nova::spine::SpineDarkColor4B>(m_scratchDarkColors.Data(), out.darkColorCount),
        Span<const uint16_t>(m_scratchIndices.Data(), out.indexCount),
        Span<const nova::spine::SpineMeshSegment>(m_scratchSegments.Data(), out.segmentCount),
        Span<const nova::spine::SpineBonePose>(m_scratchBones.Data(), out.bonePoseCount), candidateSnapshot);
    if (convRes.IsErr()) {
        slot->isolatedAfterError = true;
        return convRes;
    }

    // Preserve any immediate events queued before AdvanceInstance (e.g., Interrupt/Start from SetAnimation),
    // then append step events in exact order.
    const bool wasPublished = slot->hasPublishedSnapshot;
    const Result<void> evRes = AppendBackendEvents(
        *slot, Span<const nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), out.eventCount), slot->pendingEvents);
    if (evRes.IsErr()) {
        slot->isolatedAfterError = true;
        return evRes;
    }

    slot->stepEventQueue.Clear();
    if (effectiveDelta > 0.0f || !wasPublished) {
        PopulateStepEventQueue(*slot, advanceSeq,
                               Span<const nova::spine::SpineTrackEvent>(m_scratchEvents.Data(), out.eventCount));
    }

    slot->publishedSnapshot = std::move(candidateSnapshot);
    slot->hasPublishedSnapshot = true;
    slot->lastAdvanceSeq = advanceSeq;
    slot->poseVersion = nextPoseVersion;

    ++m_diagnostics.totalPoseEvaluations;
    m_diagnostics.totalBonesEvaluated += out.bonePoseCount;
    m_diagnostics.baseStreamBytes = static_cast<uint64_t>(out.vertexCount) * sizeof(render::Vertex2D);
    m_diagnostics.darkStreamBytes = static_cast<uint64_t>(out.darkColorCount) * sizeof(SpineDarkColor2D);
    m_diagnostics.indexStreamBytes = static_cast<uint64_t>(out.indexCount) * sizeof(uint16_t);
    if (slot->pendingEvents.Size() > m_diagnostics.peakEventsInBatch) {
        m_diagnostics.peakEventsInBatch = static_cast<uint32_t>(slot->pendingEvents.Size());
    }

    return Result<void>::Success();
}

Result<void> SpineBridge2D::AdvanceInstanceFromTimeObservation(
    SpineInstanceHandle handle,
    const nova::presentation::time::WorldTimeObservation& obs,
    uint32_t eventCapacityOverride) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (obs.isRedrawOnly) {
        // Pure redraw never re-evaluates pose or emits duplicate events (time-events.md §2, V11, V15).
        slot->stepEventQueue.Clear();
        return Result<void>::Success();
    }
    int64_t domainUnits = 0;
    switch (slot->clockDomain) {
        case SpineClockDomain::WorldPresentation:
            domainUnits = obs.worldPaused ? 0 : obs.visualDeltaUnits;
            break;
        case SpineClockDomain::UiUnscaled:
            domainUnits = obs.hostBlocked ? 0 : obs.uiUnscaledDeltaUnits;
            break;
        case SpineClockDomain::Manual:
            domainUnits = 0;
            break;
    }
    const float deltaSec = static_cast<float>(nova::presentation::time::TimeUnitsToSeconds(domainUnits));
    return AdvanceInstance(handle, obs.presentationUpdateSeq, deltaSec, eventCapacityOverride);
}

Result<uint32_t> SpineBridge2D::DispatchPendingEvents(SpineInstanceHandle handle,
                                                      SpineEventCallbackFn callback,
                                                      void* userData) noexcept {
    if (m_dispatchingCallbacks) {
        return Result<uint32_t>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("recursive DispatchPendingEvents rejected"), 1));
    }
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<uint32_t>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 2));
    }

    Array<SpineEventRecord> frozenBatch = std::move(slot->pendingEvents);
    slot->pendingEvents = Array<SpineEventRecord>(m_allocator);

    const uint32_t count = static_cast<uint32_t>(frozenBatch.Size());
    if (count == 0u || callback == nullptr) {
        return Result<uint32_t>::Success(0u);
    }

    m_dispatchingCallbacks = true;
    for (uint32_t i = 0u; i < count; ++i) {
        callback(frozenBatch[i], userData);
    }
    m_dispatchingCallbacks = false;
    m_diagnostics.totalEventsDispatched += count;
    return Result<uint32_t>::Success(count);
}

const SpineFrameSnapshot* SpineBridge2D::TryGetPublishedSnapshot(SpineInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr || !slot->hasPublishedSnapshot) {
        return nullptr;
    }
    return &slot->publishedSnapshot;
}

Span<const SpineEventRecord> SpineBridge2D::PendingEvents(SpineInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Span<const SpineEventRecord>{};
    }
    return slot->pendingEvents.AsSpan();
}

const SpineAnimationEventQueue* SpineBridge2D::AnimationEventQueue(SpineInstanceHandle handle) const noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return nullptr;
    }
    return &slot->stepEventQueue;
}

uint32_t SpineBridge2D::DrainAnimationEvents(SpineInstanceHandle handle,
                                             Span<SpineAnimationEvent> outEvents) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return 0u;
    }
    return slot->stepEventQueue.Drain(outEvents);
}

void SpineBridge2D::ClearAnimationEvents(SpineInstanceHandle handle) noexcept {
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot != nullptr) {
        slot->stepEventQueue.Clear();
    }
}

// ---------------------------------------------------------------------------
// Working-Copy Isolation Parallel Evaluation (spine.md §7.1, V15)
// ---------------------------------------------------------------------------

Result<SpineAsyncEvalJob> SpineBridge2D::PrepareAsyncEvalJob(SpineInstanceHandle handle,
                                                             uint64_t advanceSeq,
                                                             float deltaSeconds) noexcept {
    if (!m_initialized) {
        return Result<SpineAsyncEvalJob>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("bridge not initialized"), 1));
    }
    // V15 & spine.md §7.1: unverified working-copy isolation FORBIDS parallel evaluation!
    if (!m_capabilities.verifiedWorkingCopyIsolation) {
        return Result<SpineAsyncEvalJob>::Failure(MakeSpineError(
            ErrorCode::UnsupportedPlatform,
            StringView("parallel Spine evaluation forbidden without verified working-copy isolation"), 2));
    }
    InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<SpineAsyncEvalJob>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 3));
    }
    if (slot->isolatedAfterError || slot->asyncInFlight) {
        return Result<SpineAsyncEvalJob>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("instance isolated or already has in-flight job"), 4));
    }
    if (advanceSeq == 0u || !IsFiniteFloat(deltaSeconds) || deltaSeconds < 0.0f) {
        return Result<SpineAsyncEvalJob>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid advanceSeq or deltaSeconds"), 5));
    }
    if (slot->hasPublishedSnapshot && advanceSeq < slot->lastAdvanceSeq) {
        return Result<SpineAsyncEvalJob>::Failure(
            MakeSpineError(ErrorCode::StaleLease, StringView("non-monotonic lower advanceSeq rejected"), 5));
    }

    const AssetBinding& asset = slot->boundAsset;
    if (!asset.privateHandle.IsValid()) {
        return Result<SpineAsyncEvalJob>::Failure(
            MakeSpineError(ErrorCode::MissingDependency, StringView("Spine asset missing"), 6));
    }

    const Result<void> flushRes = FlushDeferredCommandsForInstance(*slot);
    if (flushRes.IsErr()) {
        return Result<SpineAsyncEvalJob>::Failure(flushRes.GetError());
    }

    const float effectiveDelta = slot->paused ? 0.0f : deltaSeconds;
    const Result<nova::spine::SpineWorkingDomainHandle> domainRes =
        m_privateRuntime->BeginWorkingDomainEvaluation(slot->privateInstance, effectiveDelta);
    if (domainRes.IsErr()) {
        if (domainRes.Code() == ErrorCode::OutOfCapacity) {
            ++m_diagnostics.workingDomainWaitCount;
        }
        return Result<SpineAsyncEvalJob>::Failure(domainRes.GetError());
    }

    const Result<uintptr_t> tagRes = m_privateRuntime->QueryWorkingDomainAttachmentAddressTag(domainRes.Value());
    const uintptr_t addrTag = tagRes.IsOk() ? tagRes.Value() : 0u;

    const uint64_t requestSeq = m_nextAsyncRequestSeq++;
    slot->asyncInFlight = true;
    slot->inFlightRequestSeq = requestSeq;
    ++m_diagnostics.workingDomainActiveCount;

    SpineAsyncEvalJob job{};
    job.session = slot->session;
    job.worldKey = slot->worldKey;
    job.instance = handle;
    job.assetVersion = asset.assetVersion;
    job.assetGuid = asset.assetGuid;
    job.advanceSeq = advanceSeq;
    job.requestSeq = requestSeq;
    job.skinVersion = slot->skinVersion;
    job.stateMutationVersion = slot->stateMutationVersion;
    job.privateInstance = slot->privateInstance;
    job.workingDomain = domainRes.Value();
    job.workingAttachmentAddressTag = addrTag;
    job.coordinateMapping = asset.coordMapping;
    BuildBoundaryRules(*slot, job.boundaryRules, job.boundaryRuleCount);
    job.maxVertices = m_config.maxVerticesPerPose;
    job.maxIndices = m_config.maxIndicesPerPose;
    job.maxSegments = m_config.maxSegmentsPerPose;
    job.maxBones = m_config.maxBonesPerPose;
    job.maxEvents = m_config.maxEventBufferPerEval;
    job.valid = true;
    return Result<SpineAsyncEvalJob>::Success(job);
}

Result<void> SpineBridge2D::ExecuteAsyncEvalJob(const SpineAsyncEvalJob& job,
                                                SpineAsyncEvalResult& outResult) const noexcept {
    if (!m_initialized || !job.valid || !job.workingDomain.IsValid()) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid SpineAsyncEvalJob"), 1));
    }

    outResult.session = job.session;
    outResult.worldKey = job.worldKey;
    outResult.instance = job.instance;
    outResult.assetVersion = job.assetVersion;
    outResult.assetGuid = job.assetGuid;
    outResult.advanceSeq = job.advanceSeq;
    outResult.requestSeq = job.requestSeq;
    outResult.skinVersion = job.skinVersion;
    outResult.stateMutationVersion = job.stateMutationVersion;
    outResult.workingDomain = job.workingDomain;
    outResult.workingDomainReleased = false;
    outResult.status = Error{};
    outResult.bonePoses.Clear();
    outResult.vertices.Clear();
    outResult.darkColors.Clear();
    outResult.indices.Clear();
    outResult.segments.Clear();
    outResult.orderedEntries.Clear();
    outResult.events.Clear();

    Array<nova::spine::SpineVertex20B> localVerts(m_allocator);
    Array<nova::spine::SpineDarkColor4B> localDarks(m_allocator);
    Array<uint16_t> localIdxs(m_allocator);
    Array<nova::spine::SpineMeshSegment> localSegs(m_allocator);
    Array<nova::spine::SpineBonePose> localBones(m_allocator);
    Array<nova::spine::SpineTrackEvent> localEvents(m_allocator);

    if (!ReserveAndFillScratch(localVerts, localDarks, localIdxs, localSegs, localBones, localEvents,
                               job.maxVertices, job.maxIndices, job.maxSegments, job.maxBones, job.maxEvents)) {
        m_privateRuntime->AbortWorkingDomainEvaluation(job.workingDomain);
        outResult.workingDomainReleased = true;
        outResult.status = MakeSpineError(ErrorCode::OutOfMemory, StringView("worker scratch allocation failed"), 2);
        return Result<void>::Failure(outResult.status);
    }

    nova::spine::SpineEvaluationBuffers buffers{};
    buffers.vertices = Span<nova::spine::SpineVertex20B>(localVerts.Data(), job.maxVertices);
    buffers.darkColors = Span<nova::spine::SpineDarkColor4B>(localDarks.Data(), job.maxVertices);
    buffers.indices = Span<uint16_t>(localIdxs.Data(), job.maxIndices);
    buffers.segments = Span<nova::spine::SpineMeshSegment>(localSegs.Data(), job.maxSegments);
    buffers.bonePoses = Span<nova::spine::SpineBonePose>(localBones.Data(), job.maxBones);
    buffers.events = Span<nova::spine::SpineTrackEvent>(localEvents.Data(), job.maxEvents);

    // P03 FinishWorkingDomainEvaluation copies from this domain's isolated Sequence working copy
    // and releases the domain lease atomically!
    const Result<nova::spine::SpineEvaluationOutput> evalRes = m_privateRuntime->FinishWorkingDomainEvaluation(
        job.workingDomain, job.privateInstance, job.coordinateMapping,
        Span<const nova::spine::SpineSlotBoundaryRule>(job.boundaryRules.Data(), job.boundaryRuleCount), buffers);
    outResult.workingDomainReleased = true;
    if (evalRes.IsErr()) {
        outResult.status = evalRes.GetError();
        return Result<void>::Failure(outResult.status);
    }
    const nova::spine::SpineEvaluationOutput& out = evalRes.Value();
    outResult.workingDomainIndex = out.workingDomainIndex;
    outResult.workingAttachmentAddressTag =
        out.workingAttachmentAddressTag != 0u ? out.workingAttachmentAddressTag : job.workingAttachmentAddressTag;
    outResult.poseVersionFromBackend = out.poseVersion;
    outResult.localBounds = out.localBounds;
    outResult.clipActiveLeaked = out.clipActiveLeaked;
    outResult.hasTwoColor = out.darkColorCount > 0u;

    if (!outResult.bonePoses.Reserve(out.bonePoseCount) || !outResult.vertices.Reserve(out.vertexCount) ||
        !outResult.darkColors.Reserve(out.darkColorCount) || !outResult.indices.Reserve(out.indexCount) ||
        !outResult.segments.Reserve(out.segmentCount) || !outResult.orderedEntries.Reserve(out.segmentCount) ||
        !outResult.events.Reserve(out.eventCount)) {
        outResult.status = MakeSpineError(ErrorCode::OutOfMemory, StringView("async result reserve failed"), 3);
        return Result<void>::Failure(outResult.status);
    }

    for (uint32_t i = 0u; i < out.bonePoseCount; ++i) {
        (void)outResult.bonePoses.TryPushBack(
            SpineBonePose{localBones[i].boneKey, localBones[i].skeletonAffine, localBones[i].active});
    }
    for (uint32_t i = 0u; i < out.vertexCount; ++i) {
        if (!IsFiniteFloat(localVerts[i].x) || !IsFiniteFloat(localVerts[i].y) || !IsFiniteFloat(localVerts[i].u) ||
            !IsFiniteFloat(localVerts[i].v)) {
            outResult.status = MakeSpineError(ErrorCode::InvalidArgument,
                                              StringView("non-finite vertex produced by async Spine eval"), i);
            return Result<void>::Failure(outResult.status);
        }
        (void)outResult.vertices.TryPushBack(render::Vertex2D{
            localVerts[i].x, localVerts[i].y, localVerts[i].lightColorRGBA, localVerts[i].u, localVerts[i].v});
    }
    if (outResult.hasTwoColor && out.darkColorCount != out.vertexCount) {
        outResult.status = MakeSpineError(
            ErrorCode::InternalError, StringView("async dark-color stream count mismatch with base vertex stream"), 4);
        return Result<void>::Failure(outResult.status);
    }
    for (uint32_t i = 0u; i < out.darkColorCount; ++i) {
        (void)outResult.darkColors.TryPushBack(SpineDarkColor2D{localDarks[i].darkColorRGB0 & 0x00FFFFFFu});
    }
    for (uint32_t i = 0u; i < out.indexCount; ++i) {
        if (localIdxs[i] >= out.vertexCount) {
            outResult.status = MakeSpineError(ErrorCode::Overflow, StringView("async Spine index out of vertex bounds"), i);
            return Result<void>::Failure(outResult.status);
        }
        (void)outResult.indices.TryPushBack(localIdxs[i]);
    }

    uint32_t meshSegIdx = 0u;
    for (uint32_t i = 0u; i < out.segmentCount; ++i) {
        const nova::spine::SpineMeshSegment& src = localSegs[i];
        if (src.kind == nova::spine::SpineSegmentKind::Mesh) {
            if (src.blendMode == nova::spine::SpineBlendMode::Screen && !m_capabilities.supportsScreenBlend) {
                outResult.status = MakeSpineError(
                    ErrorCode::UnsupportedPlatform, StringView("async segment requests unsupported Screen blend"), i);
                return Result<void>::Failure(outResult.status);
            }
            SpineMeshSegment seg{};
            seg.segmentIndex = meshSegIdx;
            seg.firstVertex = src.vertexOffset;
            seg.vertexCount = src.vertexCount;
            seg.firstIndex = src.indexOffset;
            seg.indexCount = src.indexCount;
            seg.pageIndex = src.pageIndex;
            seg.pageTextureGuid = src.textureGuid;
            seg.blendMode = ConvertBlendMode(src.blendMode);
            seg.twoColor = src.usesTwoColorTint;
            seg.clipped = src.isClipped;
            seg.clipStartSlotKey = src.slotKey;
            (void)outResult.segments.TryPushBack(seg);

            SpineOrderedEntry entry{};
            entry.kind = SpineOrderedEntryKind::MeshSegment;
            entry.segmentIndex = meshSegIdx;
            entry.slotKey = src.slotKey;
            entry.visible = true;
            (void)outResult.orderedEntries.TryPushBack(entry);
            ++meshSegIdx;
        } else {
            SpineOrderedEntry entry{};
            entry.kind = SpineOrderedEntryKind::InterleaveMarker;
            entry.interleaveBindingId = src.bindingId;
            entry.slotKey = src.slotKey;
            entry.side = (src.kind == nova::spine::SpineSegmentKind::InterleaveBefore) ? SpineSlotSide::BeforeSlot
                                                                                       : SpineSlotSide::AfterSlot;
            entry.visible = true;
            (void)outResult.orderedEntries.TryPushBack(entry);
        }
    }

    for (uint32_t i = 0u; i < out.eventCount; ++i) {
        const nova::spine::SpineTrackEvent& src = localEvents[i];
        SpineEventRecord dst{};
        dst.session = job.session;
        dst.worldKey = job.worldKey;
        dst.instance = job.instance;
        dst.playbackId = src.playId;
        dst.trackIndex = src.trackIndex;
        dst.loopIndex = src.loopIndex;
        dst.kind = ConvertEventKind(src.kind);
        dst.localTime = src.localTime;
        dst.sourceOrder = src.sourceOrder;
        dst.intValue = src.intValue;
        dst.floatValue = src.floatValue;
        CopyEventText(src, dst);
        (void)outResult.events.TryPushBack(dst);
    }

    return Result<void>::Success();
}

Result<bool> SpineBridge2D::CommitAsyncEvalResult(SpineAsyncEvalResult&& result) noexcept {
    if (!m_initialized) {
        return Result<bool>::Failure(MakeSpineError(ErrorCode::InvalidState, StringView("bridge not initialized"), 1));
    }

    if (result.workingDomain.IsValid()) {
        if (!result.workingDomainReleased) {
            m_privateRuntime->AbortWorkingDomainEvaluation(result.workingDomain);
            result.workingDomainReleased = true;
        }
        result.workingDomain = {};
        if (m_diagnostics.workingDomainActiveCount > 0u) {
            --m_diagnostics.workingDomainActiveCount;
        }
    }

    // Validate session, world, slot, generation, requestSeq, skinVersion, stateMutationVersion,
    // and monotonic advanceSeq (spine.md §7.1, CORE-37 D1/D2).
    InstanceSlot* slot = ResolveInstance(result.instance);
    if (slot == nullptr || slot->session != result.session || slot->worldKey != result.worldKey ||
        !slot->asyncInFlight || slot->inFlightRequestSeq != result.requestSeq ||
        slot->skinVersion != result.skinVersion ||
        slot->stateMutationVersion != result.stateMutationVersion ||
        (slot->hasPublishedSnapshot && result.advanceSeq < slot->lastAdvanceSeq)) {
        if (slot != nullptr && slot->asyncInFlight && slot->inFlightRequestSeq == result.requestSeq) {
            slot->asyncInFlight = false;
            slot->inFlightRequestSeq = 0u;
        }
        ++m_diagnostics.staleAsyncResultsDropped;
        return Result<bool>::Success(false);
    }

    slot->asyncInFlight = false;
    slot->inFlightRequestSeq = 0u;

    const AssetBinding& asset = slot->boundAsset;
    if (asset.assetGuid != result.assetGuid || asset.assetVersion != result.assetVersion) {
        ++m_diagnostics.staleAsyncResultsDropped;
        return Result<bool>::Success(false);
    }
    if (!result.status.IsOk() || result.clipActiveLeaked) {
        return Result<bool>::Failure(
            result.status.IsOk()
                ? MakeSpineError(ErrorCode::InternalError, StringView("async eval leaked clipper"), 2)
                : result.status);
    }

    // Parity validation with synchronous ConvertBackendOutputToSnapshot before publishing.
    for (size_t i = 0u; i < result.vertices.Size(); ++i) {
        const render::Vertex2D& v = result.vertices[i];
        if (!IsFiniteFloat(v.x) || !IsFiniteFloat(v.y) || !IsFiniteFloat(v.u) || !IsFiniteFloat(v.v)) {
            return Result<bool>::Failure(MakeSpineError(
                ErrorCode::InvalidArgument, StringView("non-finite vertex in async commit"), static_cast<uint32_t>(i)));
        }
    }
    if (result.hasTwoColor && result.darkColors.Size() != result.vertices.Size()) {
        return Result<bool>::Failure(MakeSpineError(
            ErrorCode::InternalError, StringView("async commit dark-color stream count mismatch"), 2));
    }
    for (size_t i = 0u; i < result.indices.Size(); ++i) {
        if (result.indices[i] >= result.vertices.Size()) {
            return Result<bool>::Failure(MakeSpineError(
                ErrorCode::Overflow, StringView("async commit index out of vertex bounds"), static_cast<uint32_t>(i)));
        }
    }

    for (size_t i = 0u; i < result.segments.Size(); ++i) {
        SpineMeshSegment& seg = result.segments[i];
        if (seg.blendMode == SpineBlendMode::Screen && !m_capabilities.supportsScreenBlend) {
            return Result<bool>::Failure(MakeSpineError(
                ErrorCode::UnsupportedPlatform, StringView("async commit segment requests unsupported Screen blend"),
                static_cast<uint32_t>(i)));
        }
        if (seg.pageIndex >= asset.pageCount) {
            return Result<bool>::Failure(
                MakeSpineError(ErrorCode::MissingDependency, StringView("async segment page out of range"),
                               static_cast<uint32_t>(i)));
        }
        seg.pageTextureGuid = asset.pageTextureGuids[seg.pageIndex];
        seg.pageTextureHandle = asset.pageTextureHandles[seg.pageIndex];
    }
    for (size_t i = 0u; i < result.orderedEntries.Size(); ++i) {
        SpineOrderedEntry& entry = result.orderedEntries[i];
        if (entry.kind == SpineOrderedEntryKind::InterleaveMarker) {
            for (uint32_t b = 0u; b < slot->interleaveBindingCount; ++b) {
                if (slot->interleaveBindings[b].bindingId == entry.interleaveBindingId) {
                    entry.sourceOrder = slot->interleaveBindings[b].sourceOrder;
                    entry.externalPayloadTag = slot->interleaveBindings[b].externalPayloadTag;
                    break;
                }
            }
        }
    }

    // Preflight pendingEvents capacity BEFORE mutating slot->publishedSnapshot.
    if (result.events.Size() > 0u) {
        const size_t neededEvents = slot->pendingEvents.Size() + result.events.Size();
        if (neededEvents > slot->pendingEvents.Capacity() && !slot->pendingEvents.Reserve(neededEvents)) {
            return Result<bool>::Failure(
                MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to reserve pendingEvents on async commit"), 3));
        }
    }

    const uint64_t nextPoseVersion = slot->poseVersion + 1u;
    SpineFrameSnapshot published(m_allocator);
    published.advanceSeq = result.advanceSeq;
    published.poseVersion = nextPoseVersion;
    published.skinVersion = result.skinVersion;
    published.assetVersion = result.assetVersion;
    published.assetGuid = result.assetGuid;
    published.instance = result.instance;
    published.localBounds = result.localBounds;
    published.bonePoses = std::move(result.bonePoses);
    published.vertices = std::move(result.vertices);
    published.darkColors = std::move(result.darkColors);
    published.indices = std::move(result.indices);
    published.segments = std::move(result.segments);
    published.orderedEntries = std::move(result.orderedEntries);
    published.hasTwoColor = result.hasTwoColor;
    published.valid = true;

    slot->publishedSnapshot = std::move(published);
    slot->stepEventQueue.Clear();
    PopulateStepEventQueueFromRecords(*slot, result.advanceSeq, result.events.AsSpan());
    for (size_t i = 0u; i < result.events.Size(); ++i) {
        (void)slot->pendingEvents.TryPushBack(result.events[i]);
    }
    slot->hasPublishedSnapshot = true;
    slot->lastAdvanceSeq = result.advanceSeq;
    slot->poseVersion = nextPoseVersion;
    ++m_diagnostics.totalPoseEvaluations;
    return Result<bool>::Success(true);
}

// ---------------------------------------------------------------------------
// Multi-Camera & RmlUi Pure Read-Only Extraction (spine.md §5.2, §7.2)
// ---------------------------------------------------------------------------

Result<void> SpineBridge2D::ExtractForViewport(SpineInstanceHandle handle,
                                               const SpineViewportExtractParams& params,
                                               SpineViewportDrawList& outDrawList) noexcept {
    const InstanceSlot* slot = ResolveInstance(handle);
    if (slot == nullptr) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidHandle, StringView("invalid SpineInstanceHandle"), 1));
    }
    if (!slot->hasPublishedSnapshot || !slot->publishedSnapshot.valid) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("instance has no published snapshot to extract"), 2));
    }
    if (!IsTransformFinite(params.hostToTarget) || !IsFiniteFloat(params.parentOpacity) || params.parentOpacity < 0.0f) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::InvalidArgument, StringView("invalid viewport transform or opacity"), 3));
    }

    const SpineFrameSnapshot& snap = slot->publishedSnapshot;
    outDrawList.Clear();

    if (!outDrawList.vertices.Reserve(snap.vertices.Size()) ||
        !outDrawList.darkColors.Reserve(snap.darkColors.Size()) ||
        !outDrawList.indices.Reserve(snap.indices.Size()) ||
        !outDrawList.meshChunks.Reserve(snap.segments.Size()) ||
        !outDrawList.orderedCommands.Reserve(snap.orderedEntries.Size())) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to reserve SpineViewportDrawList"), 4));
    }

    outDrawList.viewportId = params.viewportId;
    outDrawList.canvasId = params.canvasId;
    outDrawList.canvasOrder = params.canvasOrder;
    outDrawList.targetGeneration = params.targetGeneration;
    outDrawList.sourceAdvanceSeq = snap.advanceSeq;
    outDrawList.sourcePoseVersion = snap.poseVersion;
    outDrawList.sourceAssetVersion = snap.assetVersion;
    outDrawList.sourceInstance = handle;
    outDrawList.sortingLayer = params.sortingLayer;
    outDrawList.orderInLayer = params.orderInLayer;
    outDrawList.sortingGroupId = params.sortingGroupId;
    outDrawList.parentClipRect = params.parentClipRect;
    outDrawList.hasParentClip = params.hasParentClip;

    const bool isReflected = params.hostToTarget.Determinant() < 0.0f;
    const bool doFlipWinding = isReflected && params.flipWindingOnReflection && !params.doubleSidedPipeline;
    outDrawList.windingFlipped = doFlipWinding;

    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
    bool haveBounds = false;

    for (size_t i = 0u; i < snap.vertices.Size(); ++i) {
        render::Vertex2D v = snap.vertices[i];
        const Vec2 p = params.hostToTarget.Apply(Vec2(v.x, v.y));
        v.x = p.x;
        v.y = p.y;
        v.colorRGBA = render::ApplyOpacityToRGBA8(v.colorRGBA, params.parentOpacity);
        (void)outDrawList.vertices.TryPushBack(v);
        if (!haveBounds) {
            minX = maxX = p.x;
            minY = maxY = p.y;
            haveBounds = true;
        } else {
            if (p.x < minX) minX = p.x;
            if (p.y < minY) minY = p.y;
            if (p.x > maxX) maxX = p.x;
            if (p.y > maxY) maxY = p.y;
        }
    }
    if (haveBounds) {
        outDrawList.transformedBounds = Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY));
    }

    for (size_t i = 0u; i < snap.darkColors.Size(); ++i) {
        (void)outDrawList.darkColors.TryPushBack(snap.darkColors[i]);
    }

    for (size_t i = 0u; i < snap.indices.Size();) {
        if (doFlipWinding && (i + 2u) < snap.indices.Size()) {
            (void)outDrawList.indices.TryPushBack(snap.indices[i]);
            (void)outDrawList.indices.TryPushBack(snap.indices[i + 2u]);
            (void)outDrawList.indices.TryPushBack(snap.indices[i + 1u]);
            i += 3u;
        } else {
            (void)outDrawList.indices.TryPushBack(snap.indices[i]);
            ++i;
        }
    }

    bool havePrevChunk = false;
    SpineViewportMeshChunk prevChunk{};
    bool interleaveSincePrevChunk = false;
    uint32_t breakCount = 0u;

    for (size_t i = 0u; i < snap.orderedEntries.Size(); ++i) {
        const SpineOrderedEntry& entry = snap.orderedEntries[i];
        if (entry.kind == SpineOrderedEntryKind::MeshSegment) {
            const SpineMeshSegment& seg = snap.segments[entry.segmentIndex];
            SpineViewportMeshChunk chunk{};
            chunk.segmentIndex = seg.segmentIndex;
            chunk.firstVertex = seg.firstVertex;
            chunk.vertexCount = seg.vertexCount;
            chunk.firstIndex = seg.firstIndex;
            chunk.indexCount = seg.indexCount;
            chunk.pageTextureGuid = seg.pageTextureGuid;
            chunk.textureHandle = seg.pageTextureHandle;
            chunk.blendMode = seg.blendMode;
            chunk.twoColor = seg.twoColor;
            chunk.clipped = seg.clipped;

            if (havePrevChunk) {
                uint32_t diffBits = 0u;
                if (interleaveSincePrevChunk) {
                    diffBits |= render::BatchBreakBit(render::BatchBreakReason::GroupBoundary);
                }
                if (chunk.pageTextureGuid != prevChunk.pageTextureGuid ||
                    chunk.textureHandle != prevChunk.textureHandle) {
                    diffBits |= render::BatchBreakBit(render::BatchBreakReason::Texture);
                }
                if (chunk.blendMode != prevChunk.blendMode) {
                    diffBits |= render::BatchBreakBit(render::BatchBreakReason::Blend);
                }
                if (chunk.twoColor != prevChunk.twoColor) {
                    diffBits |= render::BatchBreakBit(render::BatchBreakReason::VertexLayout);
                }
                if (diffBits != 0u) {
                    chunk.breaksBatchFromPrevious = true;
                    chunk.batchBreakReasonBits = diffBits;
                    ++breakCount;
                }
            }
            const uint32_t chunkIdx = static_cast<uint32_t>(outDrawList.meshChunks.Size());
            (void)outDrawList.meshChunks.TryPushBack(chunk);
            prevChunk = chunk;
            havePrevChunk = true;
            interleaveSincePrevChunk = false;

            SpineViewportOrderedCommand cmd{};
            cmd.kind = SpineOrderedEntryKind::MeshSegment;
            cmd.meshChunkIndex = chunkIdx;
            cmd.slotKey = entry.slotKey;
            cmd.sourceOrder = params.baseSourceOrder;
            cmd.sourceOrder.partOrder = static_cast<uint32_t>(i);
            cmd.visible = entry.visible;
            (void)outDrawList.orderedCommands.TryPushBack(cmd);
        } else {
            interleaveSincePrevChunk = true;
            SpineViewportOrderedCommand cmd{};
            cmd.kind = SpineOrderedEntryKind::InterleaveMarker;
            cmd.interleaveBindingId = entry.interleaveBindingId;
            cmd.slotKey = entry.slotKey;
            cmd.side = entry.side;
            cmd.sourceOrder = entry.sourceOrder;
            cmd.externalPayloadTag = entry.externalPayloadTag;
            cmd.visible = entry.visible;
            (void)outDrawList.orderedCommands.TryPushBack(cmd);
        }
    }

    outDrawList.batchBreakCount = breakCount;
    ++m_diagnostics.totalViewportExtractions;
    m_diagnostics.batchBreakCount += breakCount;
    return Result<void>::Success();
}

Result<uint32_t> SpineBridge2D::SubmitViewportDrawListToGraphics2D(
    const SpineViewportDrawList& drawList,
    render::Graphics2D& graphics2D,
    rhi::RenderPipelineHandle singleColorPipeline,
    rhi::RenderPipelineHandle twoColorPipeline,
    rhi::SamplerHandle sampler,
    uint32_t maxMeshItemsBudget) const noexcept {
    if (!graphics2D.IsInitialized()) {
        return Result<uint32_t>::Failure(
            MakeSpineError(ErrorCode::InvalidState, StringView("Graphics2D is not initialized"), 1));
    }

    uint32_t requiredChunks = 0u;
    uint32_t totalVertices = 0u;
    uint32_t totalIndices16 = 0u;
    for (size_t i = 0u; i < drawList.meshChunks.Size(); ++i) {
        const SpineViewportMeshChunk& chunk = drawList.meshChunks[i];
        if (chunk.vertexCount == 0u || chunk.indexCount == 0u) {
            continue;
        }
        if (chunk.firstVertex > drawList.vertices.Size() ||
            chunk.vertexCount > drawList.vertices.Size() - chunk.firstVertex ||
            chunk.firstIndex > drawList.indices.Size() ||
            chunk.indexCount > drawList.indices.Size() - chunk.firstIndex) {
            return Result<uint32_t>::Failure(
                MakeSpineError(ErrorCode::Overflow, StringView("mesh chunk range out of bounds"),
                               static_cast<uint32_t>(i)));
        }
        // Validate every chunk index BEFORE rebasing or reserving to prevent uint16_t underflow or OOB!
        for (uint32_t k = 0u; k < chunk.indexCount; ++k) {
            const uint16_t rawIdx = drawList.indices[chunk.firstIndex + k];
            if (static_cast<uint32_t>(rawIdx) < chunk.firstVertex ||
                (static_cast<uint32_t>(rawIdx) - chunk.firstVertex) >= chunk.vertexCount) {
                return Result<uint32_t>::Failure(MakeSpineError(
                    ErrorCode::Overflow, StringView("mesh chunk index out of chunk vertex range"),
                    static_cast<uint32_t>(i)));
            }
        }
        if (chunk.twoColor && !twoColorPipeline.IsValid()) {
            return Result<uint32_t>::Failure(
                MakeSpineError(ErrorCode::MissingDependency, StringView("two-color pipeline missing"),
                               static_cast<uint32_t>(i)));
        }
        if (!chunk.twoColor && !singleColorPipeline.IsValid()) {
            return Result<uint32_t>::Failure(
                MakeSpineError(ErrorCode::MissingDependency, StringView("single-color pipeline missing"),
                               static_cast<uint32_t>(i)));
        }
        if (chunk.vertexCount > UINT32_MAX - totalVertices || chunk.indexCount > UINT32_MAX - totalIndices16) {
            return Result<uint32_t>::Failure(
                MakeSpineError(ErrorCode::Overflow, StringView("mesh chunk totals overflow u32"),
                               static_cast<uint32_t>(i)));
        }
        ++requiredChunks;
        totalVertices += chunk.vertexCount;
        totalIndices16 += chunk.indexCount;
    }

    if (requiredChunks > maxMeshItemsBudget) {
        return Result<uint32_t>::Failure(MakeSpineError(
            ErrorCode::OutOfCapacity, StringView("character mesh segments exceed Graphics2D atomic budget"),
            requiredChunks));
    }

    // Reserve exact multi-segment budget atomically via P11 Graphics2D::ReserveMultiSegment.
    render::MultiSegmentBudget2D budget{};
    budget.itemCount = requiredChunks;
    budget.meshPayloadCount = requiredChunks;
    budget.vertexCount = totalVertices;
    budget.index16Count = totalIndices16;
    Result<render::MultiSegmentReservation2D> resvRes = graphics2D.ReserveMultiSegment(budget);
    if (resvRes.IsErr()) {
        return Result<uint32_t>::Failure(resvRes.GetError());
    }
    render::MultiSegmentReservation2D reservation = resvRes.Value();

    bool pushedClip = false;
    if (drawList.hasParentClip) {
        const Result<void> clipRes = graphics2D.PushClipRect(drawList.parentClipRect);
        if (clipRes.IsErr()) {
            graphics2D.RollbackMultiSegment(reservation);
            return Result<uint32_t>::Failure(clipRes.GetError());
        }
        pushedClip = true;
    }

    uint32_t submitted = 0u;
    for (size_t i = 0u; i < drawList.meshChunks.Size(); ++i) {
        const SpineViewportMeshChunk& chunk = drawList.meshChunks[i];
        if (chunk.vertexCount == 0u || chunk.indexCount == 0u) {
            continue;
        }
        render::Mesh2DData mesh{};
        mesh.vertices = Span<const render::Vertex2D>(drawList.vertices.Data() + chunk.firstVertex, chunk.vertexCount);
        mesh.indices16 = Span<const uint16_t>(drawList.indices.Data() + chunk.firstIndex, chunk.indexCount);
        mesh.indexFormat = rhi::IndexFormat::Uint16;
        mesh.texture = chunk.textureHandle;
        mesh.sampler = sampler;
        mesh.pipeline = chunk.twoColor ? twoColorPipeline : singleColorPipeline;
        mesh.blendMode = MapSpineBlendToRenderer2DBlend(chunk.blendMode);
        mesh.transform = Mat3::Identity();

        Array<uint16_t> localIndices(m_allocator);
        if (chunk.firstVertex > 0u) {
            if (!localIndices.Reserve(chunk.indexCount)) {
                if (pushedClip) {
                    (void)graphics2D.PopClipRect();
                }
                graphics2D.RollbackMultiSegment(reservation);
                return Result<uint32_t>::Failure(
                    MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to rebase chunk indices"),
                                   static_cast<uint32_t>(i)));
            }
            for (uint32_t k = 0u; k < chunk.indexCount; ++k) {
                const uint16_t rawIdx = drawList.indices[chunk.firstIndex + k];
                (void)localIndices.TryPushBack(static_cast<uint16_t>(rawIdx - chunk.firstVertex));
            }
            mesh.indices16 = localIndices.AsSpan();
        }

        render::DrawSubmitOptions opts{};
        opts.pipeline = mesh.pipeline;
        opts.sampler = sampler;
        opts.blendMode = mesh.blendMode;
        opts.sortingLayer = drawList.sortingLayer;
        opts.zIndex = drawList.orderInLayer;
        opts.sortingGroupId = drawList.sortingGroupId;
        opts.groupOrder = drawList.sortingGroupId;
        opts.partOrder = static_cast<uint32_t>(i);

        const Result<void> drawRes = graphics2D.DrawMeshWithOptions(mesh, opts);
        if (drawRes.IsErr()) {
            if (pushedClip) {
                (void)graphics2D.PopClipRect();
            }
            graphics2D.RollbackMultiSegment(reservation);
            return Result<uint32_t>::Failure(drawRes.GetError());
        }
        ++submitted;
    }

    if (pushedClip) {
        (void)graphics2D.PopClipRect();
    }
    graphics2D.CommitMultiSegment(reservation);
    return Result<uint32_t>::Success(submitted);
}

} // namespace nova::spine_2d
