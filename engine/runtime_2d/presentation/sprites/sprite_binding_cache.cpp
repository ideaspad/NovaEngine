#include "sprite_binding_cache.hpp"

#include "sprite_geometry.hpp"

namespace nova::presentation::sprites {

namespace {

[[nodiscard]] Error MakeBindError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("P14.Binding"), StringView(msg), pos};
}

template <typename T>
[[nodiscard]] bool EnsureArrayRoom(Array<T>& arr, size_t extra = 1u) noexcept {
    if (arr.Size() + extra <= arr.Capacity()) {
        return true;
    }
    const size_t current = arr.Capacity();
    size_t next = current == 0u ? 16u : current * 2u;
    if (next < arr.Size() + extra) {
        next = arr.Size() + extra;
    }
    return arr.Reserve(next);
}

} // namespace

Result<void> SpriteBindingCache::Initialize(AllocatorContext allocator, uint64_t initialDeviceEpoch) noexcept {
    if (!allocator.IsValid() || initialDeviceEpoch == 0u) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidArgument, "invalid allocator or deviceEpoch", 0u));
    }
    m_allocator = allocator;
    m_deviceEpoch = initialDeviceEpoch;
    m_mapEpoch = 0u;
    m_pageVisualEpoch = 0u;
    m_nextCandidateId = 1u;
    m_nextRequestId = 1u;
    m_staleCompletionsRejected = 0u;
    m_failedCandidatesRolledBack = 0u;

    m_standalone = Array<StandaloneRecord>(allocator);
    m_stagedStandalone = Array<StandaloneRecord>(allocator);
    m_stagingStandalone = false;
    m_committedAtlases = Array<CommittedAtlasRecord>(allocator);
    m_candidates = Array<CandidateAtlasRecord>(allocator);
    m_coalescedPages = Array<CoalescedPageRequest>(allocator);
    m_waiters = Array<WaiterRecord>(allocator);
    m_slotRecords = Array<SlotCommitRecord>(allocator);
    m_initialized = true;
    return Result<void>::Success();
}

void SpriteBindingCache::Reset() noexcept {
    RollbackStandaloneBatch();
    m_standalone.Clear();
    m_committedAtlases.Clear();
    m_candidates.Clear();
    m_coalescedPages.Clear();
    m_waiters.Clear();
    m_slotRecords.Clear();
    m_mapEpoch = 0u;
    m_pageVisualEpoch = 0u;
    m_nextCandidateId = 1u;
    m_nextRequestId = 1u;
    m_staleCompletionsRejected = 0u;
    m_failedCandidatesRolledBack = 0u;
}

Result<void> SpriteBindingCache::RegisterStandaloneTexture(const StandaloneTextureDesc& desc) noexcept {
    if (!m_initialized || m_stagingStandalone) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "direct standalone registration unavailable"));
    }
    return SetStandalone(m_standalone, desc);
}

Result<void> SpriteBindingCache::SetStandalone(Array<StandaloneRecord>& rows,
                                                const StandaloneTextureDesc& desc) noexcept {
    if (desc.textureGuid == 0u || desc.width == 0u || desc.height == 0u || !desc.texture.IsValid()) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidArgument, "invalid standalone texture desc", 0u));
    }
    if (desc.deviceEpoch != m_deviceEpoch) {
        return Result<void>::Failure(
            MakeBindError(ErrorCode::DeviceLost, "standalone texture deviceEpoch mismatch", 1u));
    }

    // Reject GUID collision with a committed sprite GUID on the same variant.
    const BoundSpriteEntry* dummy = nullptr;
    if (FindCommittedBySprite(desc.textureGuid, desc.variant, &dummy) != nullptr) {
        return Result<void>::Failure(
            MakeBindError(ErrorCode::DuplicateKey, "standalone texture GUID collides with registered sub-sprite", 2u));
    }
    for (size_t i = 0u; i < m_committedAtlases.Size(); ++i) {
        const auto& atlas = m_committedAtlases[i].atlas;
        if (atlas.atlasGuid == desc.textureGuid && atlas.variant == desc.variant) {
            return Result<void>::Failure(MakeBindError(ErrorCode::DuplicateKey, "standalone GUID is an atlas page"));
        }
    }

    const size_t index = StandaloneIndex(rows, desc.textureGuid, desc.variant);
    if (index == rows.Size() && (!EnsureArrayRoom(rows) || !rows.TryPushBack(StandaloneRecord{}))) {
        return Result<void>::Failure(MakeBindError(ErrorCode::OutOfMemory, "standalone table allocation failed", 0u));
    }
    // Zero marks a modified row. Reserve its real epoch only at publication,
    // since unrelated atlas commits can still advance the shared visual clock.
    rows[index] = StandaloneRecord{desc, m_stagingStandalone ? 0u : ++m_pageVisualEpoch};
    return Result<void>::Success();
}

bool SpriteBindingCache::UnregisterStandaloneTexture(uint64_t textureGuid, uint32_t variant) noexcept {
    return !m_stagingStandalone && RemoveStandalone(m_standalone, textureGuid, variant);
}

bool SpriteBindingCache::RemoveStandalone(Array<StandaloneRecord>& rows, uint64_t guid, uint32_t variant) noexcept {
    const size_t index = StandaloneIndex(rows, guid, variant);
    if (index == rows.Size()) return false;
    if (index + 1u < rows.Size()) rows[index] = rows[rows.Size() - 1u];
    rows.PopBack();
    return true;
}

Result<void> SpriteBindingCache::BeginStandaloneBatch() noexcept {
    if (!m_initialized || m_stagingStandalone) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "cannot begin standalone batch"));
    }
    for (size_t i = 0u; i < m_standalone.Size(); ++i) {
        const auto& row = m_standalone[i];
        if (row.desc.deviceEpoch != m_deviceEpoch || !row.desc.texture.IsValid()) continue;
        if ((m_stagedStandalone.IsEmpty() && !m_stagedStandalone.Reserve(m_standalone.Size())) ||
            !m_stagedStandalone.TryPushBack(row)) {
            RollbackStandaloneBatch();
            return Result<void>::Failure(MakeBindError(ErrorCode::OutOfMemory, "standalone snapshot allocation failed"));
        }
    }
    m_stagingStandalone = true;
    return Result<void>::Success();
}

Result<void> SpriteBindingCache::PrepareStandaloneTexture(const StandaloneTextureDesc& desc) noexcept {
    if (!m_stagingStandalone) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "no standalone batch"));
    }
    auto result = SetStandalone(m_stagedStandalone, desc);
    if (result.IsErr()) RollbackStandaloneBatch();
    return result;
}

Result<void> SpriteBindingCache::PrepareStandaloneRemoval(uint64_t textureGuid, uint32_t variant) noexcept {
    if (!m_stagingStandalone) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "no standalone batch"));
    }
    if (textureGuid == 0u) {
        RollbackStandaloneBatch();
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidArgument, "invalid standalone GUID"));
    }
    RemoveStandalone(m_stagedStandalone, textureGuid, variant);
    return Result<void>::Success();
}

void SpriteBindingCache::CommitStandaloneBatch() noexcept {
    if (!m_stagingStandalone) return;
    for (size_t i = 0u; i < m_stagedStandalone.Size(); ++i) {
        auto& row = m_stagedStandalone[i];
        if (row.visualEpoch == 0u) row.visualEpoch = ++m_pageVisualEpoch;
    }
    auto previous = std::move(m_standalone);
    m_standalone = std::move(m_stagedStandalone);
    m_stagedStandalone = std::move(previous);
    m_stagedStandalone.Clear();
    m_stagingStandalone = false;
}

void SpriteBindingCache::RollbackStandaloneBatch() noexcept {
    m_stagedStandalone.Reset();
    m_stagingStandalone = false;
}

Result<uint64_t> SpriteBindingCache::CommitAtlasDirect(BoundSpriteAtlas&& atlas, uint64_t contentVersion,
                                                       Span<const rhi::TextureHandle> pageTextures,
                                                       uint64_t deviceEpoch) noexcept {
    if (!m_initialized) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::InvalidState, "binding cache not initialized", 0u));
    }
    if (deviceEpoch != m_deviceEpoch) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::DeviceLost, "atlas commit deviceEpoch mismatch", 0u));
    }
    if (pageTextures.Size() != atlas.pageCount) {
        return Result<uint64_t>::Failure(
            MakeBindError(ErrorCode::InvalidArgument, "pageTextures count must match atlas pageCount", 1u));
    }
    for (size_t p = 0u; p < pageTextures.Size(); ++p) {
        if (!pageTextures[p].IsValid()) {
            return Result<uint64_t>::Failure(
                MakeBindError(ErrorCode::InvalidHandle, "invalid page texture handle in CommitAtlasDirect",
                              static_cast<uint32_t>(p)));
        }
    }

    // Check cross-block duplicate (spriteGuid, variant) conflicts with OTHER atlases (sprite.md §2.2).
    if (ConflictsWithStandalone(atlas.atlasGuid, atlas.variant)) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::DuplicateKey, "atlas GUID is a standalone texture"));
    }
    for (size_t e = 0u; e < atlas.entries.Size(); ++e) {
        const uint64_t sGuid = atlas.entries[e].logical.spriteGuid;
        if (ConflictsWithStandalone(sGuid, atlas.variant)) {
            return Result<uint64_t>::Failure(
                MakeBindError(ErrorCode::DuplicateKey, "sub-sprite GUID collides with standalone texture",
                              static_cast<uint32_t>(e)));
        }
        for (size_t a = 0u; a < m_committedAtlases.Size(); ++a) {
            const CommittedAtlasRecord& existing = m_committedAtlases[a];
            if (existing.atlas.atlasGuid == atlas.atlasGuid && existing.atlas.variant == atlas.variant) {
                continue; // Same atlas being replaced cleanly.
            }
            if (existing.atlas.FindEntry(sGuid) != nullptr) {
                return Result<uint64_t>::Failure(
                    MakeBindError(ErrorCode::DuplicateKey, "cross-atlas duplicate sub-sprite GUID for same variant",
                                  static_cast<uint32_t>(e)));
            }
        }
    }

    // Preflight slot/capacity BEFORE mutating epochs or moving atlas.
    size_t replaceIdx = m_committedAtlases.Size();
    for (size_t a = 0u; a < m_committedAtlases.Size(); ++a) {
        if (m_committedAtlases[a].atlas.atlasGuid == atlas.atlasGuid &&
            m_committedAtlases[a].atlas.variant == atlas.variant) {
            replaceIdx = a;
            break;
        }
    }
    if (replaceIdx == m_committedAtlases.Size() && !EnsureArrayRoom(m_committedAtlases, 1u)) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::OutOfMemory, "committed atlas table alloc failed", 0u));
    }

    ++m_mapEpoch;
    ++m_pageVisualEpoch;

    CommittedAtlasRecord rec{};
    rec.atlas = std::move(atlas);
    rec.contentVersion = contentVersion;
    rec.mapEpoch = m_mapEpoch;
    rec.deviceEpoch = deviceEpoch;
    rec.gpuValid = true;
    rec.activePageLeases = rec.atlas.pageCount;
    for (uint32_t p = 0u; p < rec.atlas.pageCount; ++p) {
        rec.pageTextures[p] = pageTextures[p];
        rec.pageVisualEpochs[p] = m_pageVisualEpoch;
        rec.pageReady[p] = true;
    }

    if (replaceIdx < m_committedAtlases.Size()) {
        m_committedAtlases[replaceIdx] = std::move(rec);
    } else {
        (void)m_committedAtlases.TryPushBack(std::move(rec));
    }
    return Result<uint64_t>(m_mapEpoch);
}

Result<uint64_t> SpriteBindingCache::BeginAtlasSwapCandidate(BoundSpriteAtlas&& candidateAtlas, uint64_t contentVersion,
                                                             Span<const uint16_t> requiredPages,
                                                             uint64_t deviceEpoch) noexcept {
    if (!m_initialized) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::InvalidState, "binding cache not initialized", 0u));
    }
    if (deviceEpoch != m_deviceEpoch) {
        return Result<uint64_t>::Failure(
            MakeBindError(ErrorCode::DeviceLost, "candidate swap deviceEpoch mismatch", 0u));
    }
    if (candidateAtlas.pageCount > kMaxAtlasPages) {
        return Result<uint64_t>::Failure(
            MakeBindError(ErrorCode::OutOfCapacity, "candidate page count exceeds limit", 1u));
    }

    CandidateAtlasRecord cand{};
    cand.candidateId = m_nextCandidateId++;
    cand.atlas = std::move(candidateAtlas);
    cand.contentVersion = contentVersion;
    cand.targetMapEpoch = m_mapEpoch + 1u;
    cand.deviceEpoch = deviceEpoch;

    if (requiredPages.IsEmpty()) {
        for (uint32_t p = 0u; p < cand.atlas.pageCount; ++p) {
            cand.pageRequired[p] = true;
        }
    } else {
        for (size_t i = 0u; i < requiredPages.Size(); ++i) {
            const uint16_t p = requiredPages[i];
            if (p >= cand.atlas.pageCount) {
                return Result<uint64_t>::Failure(
                    MakeBindError(ErrorCode::InvalidArgument, "required page index out of bounds",
                                  static_cast<uint32_t>(i)));
            }
            cand.pageRequired[p] = true;
        }
    }

    if (!EnsureArrayRoom(m_candidates, 1u)) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::OutOfMemory, "candidate table alloc failed", 0u));
    }
    const uint64_t id = cand.candidateId;
    (void)m_candidates.TryPushBack(std::move(cand));
    return Result<uint64_t>(id);
}

Result<void> SpriteBindingCache::NotifyCandidatePageUploaded(uint64_t candidateId, uint16_t pageIndex,
                                                             rhi::TextureHandle pageTexture, uint64_t uploadToken,
                                                             uint64_t deviceEpoch) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "binding cache not initialized", 0u));
    }
    CandidateAtlasRecord* cand = FindCandidateByIdMut(candidateId);
    if (cand == nullptr) {
        return Result<void>::Failure(MakeBindError(ErrorCode::NotFound, "candidateId not found", 0u));
    }
    if (cand->failed || cand->committed) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "candidate is no longer active", 1u));
    }
    if (deviceEpoch != m_deviceEpoch || deviceEpoch != cand->deviceEpoch) {
        return Result<void>::Failure(MakeBindError(ErrorCode::DeviceLost, "page upload deviceEpoch mismatch", 2u));
    }
    if (pageIndex >= cand->atlas.pageCount) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidArgument, "pageIndex out of bounds", pageIndex));
    }
    if (!pageTexture.IsValid() || uploadToken == 0u) {
        return Result<void>::Failure(
            MakeBindError(ErrorCode::InvalidHandle, "invalid texture handle or zero uploadToken", pageIndex));
    }

    if (!cand->pageUploaded[pageIndex]) {
        ++cand->heldPageLeases;
    }
    cand->pageUploaded[pageIndex] = true;
    cand->pageTextures[pageIndex] = pageTexture;
    cand->pageUploadTokens[pageIndex] = uploadToken;
    return Result<void>::Success();
}

Result<void> SpriteBindingCache::NotifyCandidatePageFailed(uint64_t candidateId, uint16_t pageIndex,
                                                           ErrorCode reason) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "binding cache not initialized", 0u));
    }
    CandidateAtlasRecord* cand = FindCandidateByIdMut(candidateId);
    if (cand == nullptr) {
        return Result<void>::Failure(MakeBindError(ErrorCode::NotFound, "candidateId not found", 0u));
    }
    if (cand->committed) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "cannot fail committed candidate", 0u));
    }
    if (pageIndex >= cand->atlas.pageCount && cand->atlas.pageCount > 0u) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidArgument, "pageIndex out of bounds", pageIndex));
    }

    if (!cand->failed) {
        cand->failed = true;
        ReleaseCandidateLeases(*cand);
        ++m_failedCandidatesRolledBack;

        // Release any active waiters tied to this failed candidate without mutating committed bindings.
        for (size_t i = 0u; i < m_waiters.Size(); ++i) {
            if (m_waiters[i].active && m_waiters[i].candidateId == candidateId) {
                m_waiters[i].active = false;
                if (m_waiters[i].hasCoalescedPage) {
                    ReleaseCoalescedPageRef(m_waiters[i].coalescedKey);
                    m_waiters[i].hasCoalescedPage = false;
                }
            }
        }
    }
    (void)reason;
    return Result<void>::Success();
}

Result<uint64_t> SpriteBindingCache::CommitCandidateSwap(uint64_t candidateId) noexcept {
    if (!m_initialized) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::InvalidState, "binding cache not initialized", 0u));
    }
    CandidateAtlasRecord* cand = FindCandidateByIdMut(candidateId);
    if (cand == nullptr) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::NotFound, "candidateId not found", 0u));
    }
    if (cand->failed) {
        return Result<uint64_t>::Failure(
            MakeBindError(ErrorCode::InvalidState, "candidate failed and cannot be committed", 0u));
    }
    if (cand->committed) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::InvalidState, "candidate already committed", 1u));
    }
    if (cand->deviceEpoch != m_deviceEpoch) {
        cand->failed = true;
        ReleaseCandidateLeases(*cand);
        return Result<uint64_t>::Failure(
            MakeBindError(ErrorCode::DeviceLost, "candidate invalidated by deviceEpoch change", 2u));
    }

    // All required pages must be uploaded with valid handles and non-zero upload tokens.
    for (uint32_t p = 0u; p < cand->atlas.pageCount; ++p) {
        if (cand->pageRequired[p] &&
            (!cand->pageUploaded[p] || !cand->pageTextures[p].IsValid() || cand->pageUploadTokens[p] == 0u)) {
            return Result<uint64_t>::Failure(
                MakeBindError(ErrorCode::InvalidState, "not all required candidate pages are ready", p));
        }
    }

    // Preflight standalone GUID collisions, multi-atlas overlap, & capacity BEFORE mutating epochs or moving atlas.
    if (ConflictsWithStandalone(cand->atlas.atlasGuid, cand->atlas.variant)) {
        return Result<uint64_t>::Failure(MakeBindError(ErrorCode::DuplicateKey, "atlas GUID is a standalone texture"));
    }
    for (size_t e = 0u; e < cand->atlas.entries.Size(); ++e) {
        const uint64_t sGuid = cand->atlas.entries[e].logical.spriteGuid;
        if (ConflictsWithStandalone(sGuid, cand->atlas.variant)) {
            return Result<uint64_t>::Failure(
                MakeBindError(ErrorCode::DuplicateKey,
                              "candidate sub-sprite GUID collides with registered standalone texture",
                              static_cast<uint32_t>(e)));
        }
    }

    size_t replaceIdx = m_committedAtlases.Size();
    uint32_t overlapCount = 0u;
    for (size_t a = 0u; a < m_committedAtlases.Size(); ++a) {
        if (m_committedAtlases[a].atlas.variant != cand->atlas.variant) {
            continue;
        }
        bool overlaps = (m_committedAtlases[a].atlas.atlasGuid == cand->atlas.atlasGuid);
        if (!overlaps) {
            for (size_t e = 0u; e < cand->atlas.entries.Size(); ++e) {
                if (m_committedAtlases[a].atlas.FindEntry(cand->atlas.entries[e].logical.spriteGuid) != nullptr) {
                    overlaps = true;
                    break;
                }
            }
        }
        if (overlaps) {
            replaceIdx = a;
            ++overlapCount;
        }
    }
    if (overlapCount > 1u) {
        return Result<uint64_t>::Failure(
            MakeBindError(ErrorCode::DuplicateKey,
                          "candidate atlas overlaps multiple distinct committed atlases on same variant",
                          overlapCount));
    }
    if (replaceIdx == m_committedAtlases.Size() && !EnsureArrayRoom(m_committedAtlases, 1u)) {
        return Result<uint64_t>::Failure(
            MakeBindError(ErrorCode::OutOfMemory, "committed atlas table alloc failed", 0u));
    }

    ++m_mapEpoch;
    ++m_pageVisualEpoch;

    CommittedAtlasRecord rec{};
    rec.atlas = std::move(cand->atlas);
    rec.contentVersion = cand->contentVersion;
    rec.mapEpoch = m_mapEpoch;
    rec.deviceEpoch = m_deviceEpoch;
    rec.gpuValid = true;
    rec.activePageLeases = 0u;
    for (uint32_t p = 0u; p < rec.atlas.pageCount; ++p) {
        if (cand->pageUploaded[p]) {
            rec.pageTextures[p] = cand->pageTextures[p];
            rec.pageVisualEpochs[p] = m_pageVisualEpoch;
            rec.pageReady[p] = true;
            ++rec.activePageLeases;
        }
    }

    if (replaceIdx < m_committedAtlases.Size()) {
        m_committedAtlases[replaceIdx] = std::move(rec);
    } else {
        (void)m_committedAtlases.TryPushBack(std::move(rec));
    }

    cand->committed = true;
    cand->heldPageLeases = 0u;
    return Result<uint64_t>(m_mapEpoch);
}

Result<SpriteTicket> SpriteBindingCache::RequestSprite(const SpriteSlotKey& slot, uint64_t spriteGuid, uint32_t variant,
                                                       uint64_t candidateId, uint64_t sessionId) noexcept {
    if (!m_initialized) {
        return Result<SpriteTicket>::Failure(MakeBindError(ErrorCode::InvalidState, "binding cache not initialized", 0u));
    }
    if (spriteGuid == 0u || slot.worldKey == 0u || slot.entityStableId == 0u) {
        return Result<SpriteTicket>::Failure(
            MakeBindError(ErrorCode::InvalidArgument, "invalid slot or zero spriteGuid in RequestSprite", 0u));
    }

    const CandidateAtlasRecord* cand = FindCandidateById(candidateId);
    if (cand == nullptr || cand->failed) {
        return Result<SpriteTicket>::Failure(
            MakeBindError(ErrorCode::NotFound, "candidate not found or failed in RequestSprite", 1u));
    }
    if (cand->deviceEpoch != m_deviceEpoch) {
        return Result<SpriteTicket>::Failure(
            MakeBindError(ErrorCode::DeviceLost, "candidate deviceEpoch expired", 2u));
    }
    if (cand->atlas.variant != variant) {
        return Result<SpriteTicket>::Failure(
            MakeBindError(ErrorCode::InvalidArgument, "candidate variant mismatch", 3u));
    }
    const BoundSpriteEntry* entry = cand->atlas.FindEntry(spriteGuid);
    if (entry == nullptr) {
        return Result<SpriteTicket>::Failure(
            MakeBindError(ErrorCode::NotFound, "spriteGuid missing from candidate atlas", 4u));
    }

    SpriteTicket ticket{};
    ticket.requestId = m_nextRequestId++;
    ticket.sessionId = sessionId;
    ticket.worldKey = slot.worldKey;
    ticket.componentGeneration = slot.componentGeneration;
    ticket.spriteGuid = spriteGuid;
    ticket.variant = variant;
    ticket.targetMapEpoch = cand->targetMapEpoch;
    ticket.deviceEpoch = m_deviceEpoch;

    WaiterRecord waiter{};
    waiter.slot = slot;
    waiter.ticket = ticket;
    waiter.candidateId = candidateId;
    waiter.active = true;

    if (entry->hasPhysicalTile) {
        waiter.hasCoalescedPage = true;
        waiter.coalescedKey = CoalescedPageKey{cand->atlas.atlasGuid, cand->contentVersion, variant, entry->pageIndex,
                                               m_deviceEpoch};
        const Result<void> refRes = AddCoalescedPageRef(waiter.coalescedKey);
        if (refRes.IsErr()) {
            return Result<SpriteTicket>::Failure(refRes.GetError());
        }
    }

    if (!EnsureArrayRoom(m_waiters, 1u)) {
        if (waiter.hasCoalescedPage) {
            ReleaseCoalescedPageRef(waiter.coalescedKey);
        }
        return Result<SpriteTicket>::Failure(MakeBindError(ErrorCode::OutOfMemory, "waiter table alloc failed", 0u));
    }
    (void)m_waiters.TryPushBack(waiter);
    return Result<SpriteTicket>(ticket);
}

Result<void> SpriteBindingCache::CancelSpriteRequest(const SpriteTicket& ticket) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "binding cache not initialized", 0u));
    }
    for (size_t i = 0u; i < m_waiters.Size(); ++i) {
        WaiterRecord& w = m_waiters[i];
        if (w.ticket.requestId == ticket.requestId) {
            if (!w.active) {
                return Result<void>::Failure(MakeBindError(ErrorCode::StaleLease, "ticket already inactive", 0u));
            }
            w.active = false;
            if (w.hasCoalescedPage) {
                ReleaseCoalescedPageRef(w.coalescedKey);
                w.hasCoalescedPage = false;
            }
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeBindError(ErrorCode::NotFound, "ticket not found", 0u));
}

Result<void> SpriteBindingCache::CompleteSpriteRequest(const SpriteTicket& ticket) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "binding cache not initialized", 0u));
    }

    WaiterRecord* waiter = nullptr;
    for (size_t i = 0u; i < m_waiters.Size(); ++i) {
        if (m_waiters[i].ticket.requestId == ticket.requestId) {
            waiter = &m_waiters[i];
            break;
        }
    }
    if (waiter == nullptr || !waiter->active) {
        ++m_staleCompletionsRejected;
        return Result<void>::Failure(MakeBindError(ErrorCode::StaleLease, "ticket not active or already completed", 0u));
    }

    // Release this waiter's coalesced lease regardless of commit vs stale outcome.
    waiter->active = false;
    if (waiter->hasCoalescedPage) {
        ReleaseCoalescedPageRef(waiter->coalescedKey);
        waiter->hasCoalescedPage = false;
    }

    if (ticket.deviceEpoch != m_deviceEpoch || waiter->ticket.sessionId != ticket.sessionId ||
        waiter->ticket.componentGeneration != ticket.componentGeneration || waiter->ticket.worldKey != ticket.worldKey) {
        ++m_staleCompletionsRejected;
        return Result<void>::Failure(
            MakeBindError(ErrorCode::StaleLease, "stale ticket device/session/generation mismatch", 1u));
    }

    // Reverse-order protection (V05): if a newer request for this slot already committed, reject stale arrival!
    SlotCommitRecord* slotRec = FindOrCreateSlotRecord(waiter->slot);
    if (slotRec == nullptr) {
        return Result<void>::Failure(MakeBindError(ErrorCode::OutOfMemory, "slot commit table alloc failed", 0u));
    }
    if (slotRec->hasCommittedBinding && ticket.requestId <= slotRec->lastCommittedRequestId) {
        ++m_staleCompletionsRejected;
        return Result<void>::Failure(
            MakeBindError(ErrorCode::StaleLease, "out-of-order stale ticket rejected after newer request committed", 2u));
    }

    // Ensure the candidate succeeded & committed (or commit it if ready).
    CandidateAtlasRecord* cand = FindCandidateByIdMut(waiter->candidateId);
    if (cand == nullptr || cand->failed) {
        return Result<void>::Failure(
            MakeBindError(ErrorCode::InvalidState, "candidate failed before ticket completion", 3u));
    }
    if (!cand->committed) {
        const Result<uint64_t> commitRes = CommitCandidateSwap(cand->candidateId);
        if (commitRes.IsErr()) {
            return Result<void>::Failure(commitRes.GetError());
        }
    }

    const BoundSpriteEntry* entry = nullptr;
    const CommittedAtlasRecord* committed = FindCommittedBySprite(ticket.spriteGuid, ticket.variant, &entry);
    if (committed == nullptr || entry == nullptr || !committed->gpuValid) {
        return Result<void>::Failure(
            MakeBindError(ErrorCode::InvalidState, "committed atlas unavailable for completed ticket", 4u));
    }
    if (entry->hasPhysicalTile &&
        (!committed->pageReady[entry->pageIndex] || !committed->pageTextures[entry->pageIndex].IsValid())) {
        return Result<void>::Failure(
            MakeBindError(ErrorCode::InvalidState, "required atlas page not ready for completed ticket", 5u));
    }

    slotRec->lastCommittedRequestId = ticket.requestId;
    slotRec->committedSpriteGuid = ticket.spriteGuid;
    slotRec->committedVariant = ticket.variant;
    slotRec->committedMapEpoch = committed->mapEpoch;
    slotRec->committedAtlasGuid = committed->atlas.atlasGuid;
    slotRec->committedPageIndex = entry->pageIndex;
    slotRec->committedTexture = entry->hasPhysicalTile ? committed->pageTextures[entry->pageIndex] : rhi::TextureHandle{};
    slotRec->committedPageVisualEpoch = entry->hasPhysicalTile ? committed->pageVisualEpochs[entry->pageIndex] : 0u;
    slotRec->hasCommittedBinding = true;
    return Result<void>::Success();
}

void SpriteBindingCache::NotifyDeviceLost(uint64_t newDeviceEpoch) noexcept {
    RollbackStandaloneBatch();
    if (newDeviceEpoch <= m_deviceEpoch) {
        ++m_deviceEpoch;
    } else {
        m_deviceEpoch = newDeviceEpoch;
    }
    ++m_pageVisualEpoch;

    // Invalidate all standalone GPU handles belonging to old device.
    for (size_t i = 0u; i < m_standalone.Size(); ++i) {
        m_standalone[i].desc.texture = rhi::TextureHandle{};
    }

    // Invalidate committed atlas GPU handles while preserving logical NSM1/NAT2 catalog for recovery.
    for (size_t i = 0u; i < m_committedAtlases.Size(); ++i) {
        CommittedAtlasRecord& rec = m_committedAtlases[i];
        rec.gpuValid = false;
        rec.activePageLeases = 0u;
        for (uint32_t p = 0u; p < kMaxAtlasPages; ++p) {
            rec.pageTextures[p] = rhi::TextureHandle{};
            rec.pageReady[p] = false;
        }
    }

    // Invalidate all uncommitted candidates and waiters from the lost device.
    for (size_t i = 0u; i < m_candidates.Size(); ++i) {
        if (!m_candidates[i].committed && !m_candidates[i].failed) {
            m_candidates[i].failed = true;
            ReleaseCandidateLeases(m_candidates[i]);
        }
    }
    for (size_t i = 0u; i < m_waiters.Size(); ++i) {
        if (m_waiters[i].active) {
            m_waiters[i].active = false;
            if (m_waiters[i].hasCoalescedPage) {
                ReleaseCoalescedPageRef(m_waiters[i].coalescedKey);
                m_waiters[i].hasCoalescedPage = false;
            }
        }
    }
    for (size_t i = 0u; i < m_slotRecords.Size(); ++i) {
        m_slotRecords[i].committedTexture = rhi::TextureHandle{};
    }
}

Result<void> SpriteBindingCache::RestoreCommittedAtlasPages(uint64_t atlasGuid, uint32_t variant,
                                                            Span<const rhi::TextureHandle> newPageTextures,
                                                            uint64_t deviceEpoch) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeBindError(ErrorCode::InvalidState, "binding cache not initialized", 0u));
    }
    if (deviceEpoch != m_deviceEpoch) {
        return Result<void>::Failure(
            MakeBindError(ErrorCode::DeviceLost, "restore page deviceEpoch mismatch", 0u));
    }
    for (size_t i = 0u; i < m_committedAtlases.Size(); ++i) {
        CommittedAtlasRecord& rec = m_committedAtlases[i];
        if (rec.atlas.atlasGuid == atlasGuid && rec.atlas.variant == variant) {
            if (newPageTextures.Size() != rec.atlas.pageCount) {
                return Result<void>::Failure(
                    MakeBindError(ErrorCode::InvalidArgument, "restore page count mismatch", 1u));
            }
            for (size_t p = 0u; p < newPageTextures.Size(); ++p) {
                if (!newPageTextures[p].IsValid()) {
                    return Result<void>::Failure(
                        MakeBindError(ErrorCode::InvalidHandle, "invalid restored page texture handle",
                                      static_cast<uint32_t>(p)));
                }
            }
            ++m_pageVisualEpoch;
            rec.deviceEpoch = deviceEpoch;
            rec.gpuValid = true;
            rec.activePageLeases = rec.atlas.pageCount;
            for (uint32_t p = 0u; p < rec.atlas.pageCount; ++p) {
                rec.pageTextures[p] = newPageTextures[p];
                rec.pageVisualEpochs[p] = m_pageVisualEpoch;
                rec.pageReady[p] = true;
            }
            // Refresh any slot bindings referencing this atlas.
            for (size_t s = 0u; s < m_slotRecords.Size(); ++s) {
                SlotCommitRecord& slotRec = m_slotRecords[s];
                if (slotRec.hasCommittedBinding && slotRec.committedAtlasGuid == atlasGuid &&
                    slotRec.committedVariant == variant && slotRec.committedPageIndex < rec.atlas.pageCount) {
                    slotRec.committedTexture = rec.pageTextures[slotRec.committedPageIndex];
                    slotRec.committedPageVisualEpoch = rec.pageVisualEpochs[slotRec.committedPageIndex];
                }
            }
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeBindError(ErrorCode::NotFound, "committed atlas not found for recovery", 0u));
}

SpriteResolveOutcome SpriteBindingCache::ResolveImageRef(const SpriteImageRef& ref,
                                                         const SpriteSlotKey* slot) const noexcept {
    SpriteResolveOutcome out{};
    const Result<void> valid = ValidateSpriteImageRef(ref);
    if (valid.IsErr()) {
        out.state = SpriteRequestState::Failed;
        out.error = valid.GetError();
        return out;
    }

    if (ref.tag == SpriteImageTag::Texture || ref.tag == SpriteImageTag::TextureRegion) {
        // Reject querying an atlas/sub-sprite GUID through Texture/TextureRegion (sprite.md §1.1).
        const BoundSpriteEntry* dummy = nullptr;
        if (FindCommittedBySprite(ref.guid, ref.variant, &dummy) != nullptr) {
            out.state = SpriteRequestState::Failed;
            out.error = MakeBindError(ErrorCode::InvalidArgument,
                                      "atlas sub-sprite cannot be sampled via Texture or TextureRegion tag", 1u);
            return out;
        }
        for (size_t a = 0u; a < m_committedAtlases.Size(); ++a) {
            if (m_committedAtlases[a].atlas.atlasGuid == ref.guid && m_committedAtlases[a].atlas.variant == ref.variant) {
                out.state = SpriteRequestState::Failed;
                out.error = MakeBindError(ErrorCode::InvalidArgument,
                                          "atlas page GUID cannot be sampled directly as standalone Texture", 2u);
                return out;
            }
        }

        const StandaloneRecord* rec = FindStandalone(ref.guid, ref.variant);
        if (rec == nullptr) {
            out.state = SpriteRequestState::Failed;
            out.error = MakeBindError(ErrorCode::NotFound, "standalone texture GUID not registered", 3u);
            return out;
        }
        if (rec->desc.deviceEpoch != m_deviceEpoch || !rec->desc.texture.IsValid()) {
            out.state = SpriteRequestState::Failed;
            out.error = MakeBindError(ErrorCode::DeviceLost, "standalone texture GPU handle invalidated", 4u);
            return out;
        }

        ResolvedSpriteSource src{};
        src.tag = ref.tag;
        src.guid = ref.guid;
        src.variant = ref.variant;
        src.hasSubSpriteMeta = false;
        src.rotated90CW = false;
        src.fullyTransparent = false;
        src.premultiplied = rec->desc.premultiplied;
        src.usesAtlasPixels = false;
        src.pixelsPerUnit = 1.0f;
        src.defaultPivot = Vec2(0.5f, 0.5f);
        src.texture = rec->desc.texture;
        src.assetVersion = rec->desc.contentVersion;
        src.mapEpoch = 0u;
        src.pageVisualEpoch = rec->visualEpoch;
        src.deviceEpoch = rec->desc.deviceEpoch;

        if (ref.tag == SpriteImageTag::Texture) {
            src.sourceWidth = rec->desc.width;
            src.sourceHeight = rec->desc.height;
            src.cropX = 0u;
            src.cropY = 0u;
            src.cropW = rec->desc.width;
            src.cropH = rec->desc.height;
            src.uvMin = Vec2(0.0f, 0.0f);
            src.uvMax = Vec2(1.0f, 1.0f);
        } else {
            // TextureRegion: natural size = texture size * UV span (sprite.md §1.1).
            const float natW = static_cast<float>(rec->desc.width) * (ref.u1 - ref.u0);
            const float natH = static_cast<float>(rec->desc.height) * (ref.v1 - ref.v0);
            const uint32_t wPx = static_cast<uint32_t>(natW + 0.5f);
            const uint32_t hPx = static_cast<uint32_t>(natH + 0.5f);
            src.sourceWidth = wPx > 0u ? wPx : 1u;
            src.sourceHeight = hPx > 0u ? hPx : 1u;
            src.cropX = 0u;
            src.cropY = 0u;
            src.cropW = src.sourceWidth;
            src.cropH = src.sourceHeight;
            src.uvMin = Vec2(ref.u0, ref.v0);
            src.uvMax = Vec2(ref.u1, ref.v1);
        }

        out.state = SpriteRequestState::Ready;
        out.source = src;
        return out;
    }

    // SpriteImageTag::Sprite
    if (FindStandalone(ref.guid, ref.variant) != nullptr) {
        out.state = SpriteRequestState::Failed;
        out.error = MakeBindError(ErrorCode::InvalidArgument,
                                  "standalone texture cannot be resolved via Sprite tag", 5u);
        return out;
    }

    const BoundSpriteEntry* entry = nullptr;
    const CommittedAtlasRecord* committed = FindCommittedBySprite(ref.guid, ref.variant, &entry);
    if (committed == nullptr || entry == nullptr) {
        // Check if first-bind is pending in an active candidate.
        for (size_t i = 0u; i < m_candidates.Size(); ++i) {
            const CandidateAtlasRecord& cand = m_candidates[i];
            if (!cand.failed && !cand.committed && cand.atlas.variant == ref.variant &&
                cand.atlas.FindEntry(ref.guid) != nullptr) {
                out.state = SpriteRequestState::Pending;
                return out;
            }
        }
        if (slot != nullptr && HasActiveWaiterForSlot(*slot)) {
            out.state = SpriteRequestState::Pending;
            return out;
        }
        out.state = SpriteRequestState::Failed;
        out.error = MakeBindError(ErrorCode::NotFound, "sub-sprite GUID not found in committed or pending atlas", 6u);
        return out;
    }

    if (!entry->logical.IsFullyTransparent()) {
        if (!committed->gpuValid || committed->deviceEpoch != m_deviceEpoch) {
            out.state = SpriteRequestState::Failed;
            out.error = MakeBindError(ErrorCode::DeviceLost, "committed atlas invalidated by device lost", 7u);
            return out;
        }
        if (!entry->hasPhysicalTile || entry->pageIndex >= committed->atlas.pageCount ||
            !committed->pageReady[entry->pageIndex] || !committed->pageTextures[entry->pageIndex].IsValid()) {
            out.state = SpriteRequestState::Pending;
            return out;
        }
    }

    ResolvedSpriteSource src{};
    src.tag = SpriteImageTag::Sprite;
    src.guid = ref.guid;
    src.variant = ref.variant;
    src.sourceWidth = entry->logical.sliceW;
    src.sourceHeight = entry->logical.sliceH;
    src.cropX = entry->logical.cropX;
    src.cropY = entry->logical.cropY;
    src.cropW = entry->logical.cropW;
    src.cropH = entry->logical.cropH;
    src.pixelsPerUnit = entry->logical.pixelsPerUnit;
    src.defaultPivot = Vec2(entry->logical.pivotX, entry->logical.pivotY);
    src.borderLeft = entry->logical.borderLeft;
    src.borderTop = entry->logical.borderTop;
    src.borderRight = entry->logical.borderRight;
    src.borderBottom = entry->logical.borderBottom;
    src.hasSubSpriteMeta = true;
    src.rotated90CW = entry->logical.IsRotated90CW();
    src.fullyTransparent = entry->logical.IsFullyTransparent();
    src.premultiplied = (committed->atlas.nat2Flags & kNat2FlagPremultiplied) != 0u;
    src.usesAtlasPixels = !src.fullyTransparent;
    src.pageIndex = entry->pageIndex;
    src.pageWidth = entry->pageWidth;
    src.pageHeight = entry->pageHeight;
    src.physX = entry->physX;
    src.physY = entry->physY;
    src.physW = entry->physW;
    src.physH = entry->physH;
    src.texture = entry->hasPhysicalTile ? committed->pageTextures[entry->pageIndex] : rhi::TextureHandle{};
    src.assetVersion = committed->contentVersion;
    src.mapEpoch = committed->mapEpoch;
    src.pageVisualEpoch = entry->hasPhysicalTile ? committed->pageVisualEpochs[entry->pageIndex] : 0u;
    src.deviceEpoch = committed->deviceEpoch;
    src.contourVertices = committed->atlas.ContourVertices(*entry);
    src.contourIndices = committed->atlas.ContourIndices(*entry);

    // If a slot has its own committed texture binding from a completed ticket, reflect its committed texture
    // when epochs match; otherwise committed atlas serves as the authoritative committed state.
    if (slot != nullptr) {
        const SlotCommitRecord* slotRec = FindSlotRecord(*slot);
        if (slotRec != nullptr && slotRec->hasCommittedBinding && slotRec->committedSpriteGuid == ref.guid &&
            slotRec->committedVariant == ref.variant && slotRec->committedMapEpoch == committed->mapEpoch &&
            slotRec->committedTexture.IsValid()) {
            src.texture = slotRec->committedTexture;
            src.pageVisualEpoch = slotRec->committedPageVisualEpoch;
        }
    }

    out.state = SpriteRequestState::Ready;
    out.source = src;
    return out;
}

SpriteQueryResult SpriteBindingCache::QuerySprite(const SpriteImageRef& ref, const SpriteSlotKey* slot,
                                                  const SpriteStyle& style,
                                                  const Transform2D& worldTransform) const noexcept {
    SpriteQueryResult q{};
    q.visible = style.visible;

    const SpriteResolveOutcome resolved = ResolveImageRef(ref, slot);
    q.pendingState = resolved.state;
    if (slot != nullptr && HasActiveWaiterForSlot(*slot)) {
        // Expose independent pending state even while committed atlas continues rendering.
        q.pendingState = SpriteRequestState::Pending;
    }

    if (!resolved.IsReady()) {
        return q;
    }

    const ResolvedSpriteSource& src = resolved.source;
    q.assetVersion = src.assetVersion;
    q.mapEpoch = src.mapEpoch;
    q.sourceSize = Vec2(static_cast<float>(src.sourceWidth), static_cast<float>(src.sourceHeight));
    q.pivot = style.usePivotOverride ? style.pivotOverride : src.defaultPivot;
    q.committedTexture = src.texture;
    q.committedPageIndex = src.pageIndex;
    q.committedPageVisualEpoch = src.pageVisualEpoch;

    if (style.useExplicitSize) {
        q.actualSize = style.explicitSize;
    } else {
        q.actualSize = Vec2(static_cast<float>(src.sourceWidth) / src.pixelsPerUnit,
                            static_cast<float>(src.sourceHeight) / src.pixelsPerUnit);
    }

    if (!src.fullyTransparent && q.actualSize.x > 0.0f && q.actualSize.y > 0.0f) {
        Rect2 aabb{};
        if (ComputeSpriteWorldBounds(src, worldTransform, style, aabb).IsOk()) {
            q.worldBounds = aabb;
            q.hasValidWorldBounds = true;
        }
    }
    return q;
}

SpriteAtlasSwapStats SpriteBindingCache::Stats() const noexcept {
    SpriteAtlasSwapStats s{};
    for (size_t i = 0u; i < m_waiters.Size(); ++i) {
        if (m_waiters[i].active) {
            ++s.activeWaiterCount;
        }
    }
    for (size_t i = 0u; i < m_coalescedPages.Size(); ++i) {
        if (m_coalescedPages[i].refCount > 0u) {
            ++s.coalescedPageRequests;
        }
    }
    s.committedAtlasCount = static_cast<uint32_t>(m_committedAtlases.Size());
    for (size_t i = 0u; i < m_committedAtlases.Size(); ++i) {
        s.activePageLeaseCount += m_committedAtlases[i].activePageLeases;
    }
    for (size_t i = 0u; i < m_candidates.Size(); ++i) {
        if (!m_candidates[i].failed && !m_candidates[i].committed) {
            ++s.pendingCandidateCount;
            s.activePageLeaseCount += m_candidates[i].heldPageLeases;
        }
    }
    s.staleCompletionsRejected = m_staleCompletionsRejected;
    s.failedCandidatesRolledBack = m_failedCandidatesRolledBack;
    s.currentMapEpoch = m_mapEpoch;
    s.currentPageVisualEpoch = m_pageVisualEpoch;
    s.currentDeviceEpoch = m_deviceEpoch;
    return s;
}

const SpriteBindingCache::StandaloneRecord* SpriteBindingCache::FindStandalone(uint64_t guid,
                                                                               uint32_t variant) const noexcept {
    const size_t index = StandaloneIndex(m_standalone, guid, variant);
    return index == m_standalone.Size() ? nullptr : &m_standalone[index];
}

size_t SpriteBindingCache::StandaloneIndex(const Array<StandaloneRecord>& rows, uint64_t guid, uint32_t variant) noexcept {
    for (size_t i = 0u; i < rows.Size(); ++i) {
        if (rows[i].desc.textureGuid == guid && rows[i].desc.variant == variant) return i;
    }
    return rows.Size();
}

bool SpriteBindingCache::ConflictsWithStandalone(uint64_t guid, uint32_t variant) const noexcept {
    return FindStandalone(guid, variant) != nullptr ||
           (m_stagingStandalone && StandaloneIndex(m_stagedStandalone, guid, variant) != m_stagedStandalone.Size());
}

const SpriteBindingCache::CommittedAtlasRecord* SpriteBindingCache::FindCommittedBySprite(
    uint64_t spriteGuid, uint32_t variant, const BoundSpriteEntry** outEntry) const noexcept {
    for (size_t i = 0u; i < m_committedAtlases.Size(); ++i) {
        if (m_committedAtlases[i].atlas.variant != variant) {
            continue;
        }
        const BoundSpriteEntry* e = m_committedAtlases[i].atlas.FindEntry(spriteGuid);
        if (e != nullptr) {
            if (outEntry != nullptr) {
                *outEntry = e;
            }
            return &m_committedAtlases[i];
        }
    }
    return nullptr;
}

const SpriteBindingCache::CandidateAtlasRecord* SpriteBindingCache::FindCandidateById(
    uint64_t candidateId) const noexcept {
    for (size_t i = 0u; i < m_candidates.Size(); ++i) {
        if (m_candidates[i].candidateId == candidateId) {
            return &m_candidates[i];
        }
    }
    return nullptr;
}

SpriteBindingCache::CandidateAtlasRecord* SpriteBindingCache::FindCandidateByIdMut(uint64_t candidateId) noexcept {
    for (size_t i = 0u; i < m_candidates.Size(); ++i) {
        if (m_candidates[i].candidateId == candidateId) {
            return &m_candidates[i];
        }
    }
    return nullptr;
}

const SpriteBindingCache::SlotCommitRecord* SpriteBindingCache::FindSlotRecord(
    const SpriteSlotKey& slot) const noexcept {
    for (size_t i = 0u; i < m_slotRecords.Size(); ++i) {
        if (m_slotRecords[i].slot == slot) {
            return &m_slotRecords[i];
        }
    }
    return nullptr;
}

SpriteBindingCache::SlotCommitRecord* SpriteBindingCache::FindOrCreateSlotRecord(const SpriteSlotKey& slot) noexcept {
    for (size_t i = 0u; i < m_slotRecords.Size(); ++i) {
        if (m_slotRecords[i].slot == slot) {
            return &m_slotRecords[i];
        }
    }
    if (!EnsureArrayRoom(m_slotRecords, 1u)) {
        return nullptr;
    }
    SlotCommitRecord rec{};
    rec.slot = slot;
    (void)m_slotRecords.TryPushBack(rec);
    return &m_slotRecords[m_slotRecords.Size() - 1u];
}

Result<void> SpriteBindingCache::AddCoalescedPageRef(const CoalescedPageKey& key) noexcept {
    for (size_t i = 0u; i < m_coalescedPages.Size(); ++i) {
        if (m_coalescedPages[i].key == key) {
            ++m_coalescedPages[i].refCount;
            return Result<void>::Success();
        }
    }
    if (!EnsureArrayRoom(m_coalescedPages, 1u)) {
        return Result<void>::Failure(MakeBindError(ErrorCode::OutOfMemory, "coalesced page table alloc failed", 0u));
    }
    CoalescedPageRequest req{};
    req.key = key;
    req.refCount = 1u;
    (void)m_coalescedPages.TryPushBack(req);
    return Result<void>::Success();
}

void SpriteBindingCache::ReleaseCoalescedPageRef(const CoalescedPageKey& key) noexcept {
    for (size_t i = 0u; i < m_coalescedPages.Size(); ++i) {
        if (m_coalescedPages[i].key == key) {
            if (m_coalescedPages[i].refCount > 0u) {
                --m_coalescedPages[i].refCount;
            }
            if (m_coalescedPages[i].refCount == 0u) {
                if (i + 1u < m_coalescedPages.Size()) {
                    m_coalescedPages[i] = m_coalescedPages[m_coalescedPages.Size() - 1u];
                }
                m_coalescedPages.PopBack();
            }
            return;
        }
    }
}

void SpriteBindingCache::ReleaseCandidateLeases(CandidateAtlasRecord& cand) noexcept {
    for (uint32_t p = 0u; p < kMaxAtlasPages; ++p) {
        cand.pageUploaded[p] = false;
        cand.pageTextures[p] = rhi::TextureHandle{};
        cand.pageUploadTokens[p] = 0u;
    }
    cand.heldPageLeases = 0u;
}

bool SpriteBindingCache::HasActiveWaiterForSlot(const SpriteSlotKey& slot) const noexcept {
    for (size_t i = 0u; i < m_waiters.Size(); ++i) {
        if (m_waiters[i].active && m_waiters[i].slot == slot) {
            return true;
        }
    }
    return false;
}

} // namespace nova::presentation::sprites
