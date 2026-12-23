#pragma once

#include <cstddef>
#include <cstdint>

#include "sprite_map_format.hpp"

namespace nova::presentation::sprites {

struct StandaloneTextureDesc {
    uint64_t textureGuid = 0u;
    uint32_t variant = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    rhi::TextureHandle texture{};
    uint64_t contentVersion = 1u;
    uint64_t deviceEpoch = 1u;
    bool premultiplied = false;
};

// Unified resolved view consumed by geometry extraction (whole texture, texture region, or NSM1+NAT2 sub-sprite).
struct ResolvedSpriteSource {
    SpriteImageTag tag = SpriteImageTag::None;
    uint64_t guid = 0u;
    uint32_t variant = 0u;

    uint32_t sourceWidth = 0u;
    uint32_t sourceHeight = 0u;
    uint32_t cropX = 0u;
    uint32_t cropY = 0u;
    uint32_t cropW = 0u;
    uint32_t cropH = 0u;
    float pixelsPerUnit = 1.0f;
    Vec2 defaultPivot{0.5f, 0.5f};
    uint16_t borderLeft = 0u;
    uint16_t borderTop = 0u;
    uint16_t borderRight = 0u;
    uint16_t borderBottom = 0u;

    bool hasSubSpriteMeta = false;
    bool rotated90CW = false;
    bool fullyTransparent = false;
    bool premultiplied = false;

    // Physical sampling parameters:
    // - For Sprite: physical tile rect inside atlas page (pageWidth x pageHeight)
    // - For Texture / TextureRegion: normalized UV range [uvMin..uvMax]
    bool usesAtlasPixels = false;
    uint16_t pageIndex = 0u;
    uint16_t pageWidth = 0u;
    uint16_t pageHeight = 0u;
    uint16_t physX = 0u;
    uint16_t physY = 0u;
    uint16_t physW = 0u;
    uint16_t physH = 0u;
    Vec2 uvMin{0.0f, 0.0f};
    Vec2 uvMax{1.0f, 1.0f};

    rhi::TextureHandle texture{};
    uint64_t assetVersion = 0u;
    uint64_t mapEpoch = 0u;
    uint64_t pageVisualEpoch = 0u;
    uint64_t deviceEpoch = 0u;

    Span<const Vec2> contourVertices{};
    Span<const uint32_t> contourIndices{};
};

struct SpriteResolveOutcome {
    SpriteRequestState state = SpriteRequestState::Unbound;
    ResolvedSpriteSource source{};
    Error error{};

    [[nodiscard]] constexpr bool IsReady() const noexcept { return state == SpriteRequestState::Ready && error.IsOk(); }
    [[nodiscard]] constexpr bool IsPending() const noexcept { return state == SpriteRequestState::Pending && error.IsOk(); }
};

struct SpriteSlotKey {
    uint64_t worldKey = 0u;
    uint64_t entityStableId = 0u;
    uint32_t componentGeneration = 0u;

    [[nodiscard]] constexpr bool operator==(const SpriteSlotKey& other) const noexcept {
        return worldKey == other.worldKey && entityStableId == other.entityStableId &&
               componentGeneration == other.componentGeneration;
    }
};

struct SpriteAtlasSwapStats {
    uint32_t activeWaiterCount = 0u;
    uint32_t coalescedPageRequests = 0u;
    uint32_t committedAtlasCount = 0u;
    uint32_t pendingCandidateCount = 0u;
    uint32_t activePageLeaseCount = 0u;
    uint32_t staleCompletionsRejected = 0u;
    uint32_t failedCandidatesRolledBack = 0u;
    uint64_t currentMapEpoch = 0u;
    uint64_t currentPageVisualEpoch = 0u;
    uint64_t currentDeviceEpoch = 1u;
};

// Manages standalone texture registration, NSM1+NAT2 late atlas binding, request coalescing,
// atomic cross-page/repack candidate swap, stale reverse-order ticket rejection, and device-lost recovery
// (sprite.md §1.1, §3, V05).
class SpriteBindingCache {
public:
    SpriteBindingCache() noexcept = default;
    ~SpriteBindingCache() = default;
    SpriteBindingCache(const SpriteBindingCache&) = delete;
    SpriteBindingCache& operator=(const SpriteBindingCache&) = delete;
    SpriteBindingCache(SpriteBindingCache&&) noexcept = default;
    SpriteBindingCache& operator=(SpriteBindingCache&&) noexcept = default;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, uint64_t initialDeviceEpoch = 1u) noexcept;
    void Reset() noexcept;

    // Registers or updates a standalone texture (for Texture / TextureRegion tags).
    [[nodiscard]] Result<void> RegisterStandaloneTexture(const StandaloneTextureDesc& desc) noexcept;
    bool UnregisterStandaloneTexture(uint64_t textureGuid, uint32_t variant = 0u) noexcept;

    // Owner thread only. Stage borrowed handles independently of atlas candidates.
    // Readers keep seeing the old table until the allocation-free commit. A failed
    // prepare aborts the batch. Removing an absent binding is a successful no-op.
    [[nodiscard]] Result<void> BeginStandaloneBatch() noexcept;
    [[nodiscard]] Result<void> PrepareStandaloneTexture(const StandaloneTextureDesc& desc) noexcept;
    [[nodiscard]] Result<void> PrepareStandaloneRemoval(uint64_t textureGuid, uint32_t variant = 0u) noexcept;
    void CommitStandaloneBatch() noexcept;
    void RollbackStandaloneBatch() noexcept;

    // Commits a fully ready atlas directly (initial bind or synchronous setup).
    // pageTextures must have size == atlas.pageCount (or empty if all rows are transparent).
    [[nodiscard]] Result<uint64_t> CommitAtlasDirect(BoundSpriteAtlas&& atlas, uint64_t contentVersion,
                                                     Span<const rhi::TextureHandle> pageTextures,
                                                     uint64_t deviceEpoch) noexcept;

    // Begins an asynchronous atlas bind/repack candidate transaction (sprite.md §3).
    // Existing committed atlas continues serving draws until CommitCandidateSwap succeeds.
    // Returns candidateId (> 0).
    [[nodiscard]] Result<uint64_t> BeginAtlasSwapCandidate(BoundSpriteAtlas&& candidateAtlas, uint64_t contentVersion,
                                                           Span<const uint16_t> requiredPages,
                                                           uint64_t deviceEpoch) noexcept;

    // Marks one page of a candidate atlas as uploaded with a valid GPU handle & upload token.
    // Rejects invalid/placeholder handles, wrong deviceEpoch, or unknown/already-failed candidates.
    [[nodiscard]] Result<void> NotifyCandidatePageUploaded(uint64_t candidateId, uint16_t pageIndex,
                                                           rhi::TextureHandle pageTexture, uint64_t uploadToken,
                                                           uint64_t deviceEpoch) noexcept;

    // Injects or records upload failure on one candidate page: aborts candidate atomically,
    // releases candidate leases, and keeps the previously committed atlas untouched.
    [[nodiscard]] Result<void> NotifyCandidatePageFailed(uint64_t candidateId, uint16_t pageIndex,
                                                         ErrorCode reason = ErrorCode::IOError) noexcept;

    // Atomically commits a candidate once ALL its required pages are uploaded on the current deviceEpoch.
    // Returns the new mapEpoch on success.
    [[nodiscard]] Result<uint64_t> CommitCandidateSwap(uint64_t candidateId) noexcept;

    // Async sprite request tickets (sprite.md §1.1 & §3):
    // Supports request coalescing per (atlasGuid, contentVersion, variant, pageIndex, deviceEpoch),
    // independent waiter cancellation, and monotonic reverse-order stale rejection.
    [[nodiscard]] Result<SpriteTicket> RequestSprite(const SpriteSlotKey& slot, uint64_t spriteGuid, uint32_t variant,
                                                     uint64_t candidateId, uint64_t sessionId = 1u) noexcept;

    // Cancels a single waiter ticket without cancelling other waiters sharing the same coalesced page request.
    [[nodiscard]] Result<void> CancelSpriteRequest(const SpriteTicket& ticket) noexcept;

    // Delivers completion for a ticket. If a newer request for the same slot has already committed,
    // or if the ticket's deviceEpoch/session/generation is stale, returns StaleLease without overwriting!
    [[nodiscard]] Result<void> CompleteSpriteRequest(const SpriteTicket& ticket) noexcept;

    // Marks device lost and advances deviceEpoch: immediately invalidates all old-device GPU texture
    // references and uncommitted candidates while retaining committed logical catalogs for recovery.
    void NotifyDeviceLost(uint64_t newDeviceEpoch) noexcept;

    // Re-binds committed atlas page textures after device recovery on the new deviceEpoch.
    [[nodiscard]] Result<void> RestoreCommittedAtlasPages(uint64_t atlasGuid, uint32_t variant,
                                                          Span<const rhi::TextureHandle> newPageTextures,
                                                          uint64_t deviceEpoch) noexcept;

    // Resolves a tagged SpriteImageRef for rendering:
    // - Enforces strict tag separation (Texture/TextureRegion vs Sprite)
    // - Never draws placeholder or whole atlas page on missing/pending sprite
    // - Returns Ready with committed texture during in-flight repack; Pending on first-bind wait
    [[nodiscard]] SpriteResolveOutcome ResolveImageRef(const SpriteImageRef& ref,
                                                       const SpriteSlotKey* slot = nullptr) const noexcept;

    // Queries component-level metadata and pending state (sprite.md §1.1 QuerySprite).
    [[nodiscard]] SpriteQueryResult QuerySprite(const SpriteImageRef& ref, const SpriteSlotKey* slot,
                                                const SpriteStyle& style, const Transform2D& worldTransform) const noexcept;

    [[nodiscard]] SpriteAtlasSwapStats Stats() const noexcept;
    [[nodiscard]] uint64_t CurrentDeviceEpoch() const noexcept { return m_deviceEpoch; }
    [[nodiscard]] uint64_t CurrentMapEpoch() const noexcept { return m_mapEpoch; }
    [[nodiscard]] uint64_t CurrentPageVisualEpoch() const noexcept { return m_pageVisualEpoch; }

private:
    struct StandaloneRecord {
        StandaloneTextureDesc desc{};
        uint64_t visualEpoch = 0u;
    };

    struct CommittedAtlasRecord {
        BoundSpriteAtlas atlas{};
        uint64_t contentVersion = 0u;
        uint64_t mapEpoch = 0u;
        uint64_t deviceEpoch = 0u;
        bool gpuValid = false;
        FixedArray<rhi::TextureHandle, kMaxAtlasPages> pageTextures{};
        FixedArray<uint64_t, kMaxAtlasPages> pageVisualEpochs{};
        FixedArray<bool, kMaxAtlasPages> pageReady{};
        uint32_t activePageLeases = 0u;
    };

    struct CandidateAtlasRecord {
        uint64_t candidateId = 0u;
        BoundSpriteAtlas atlas{};
        uint64_t contentVersion = 0u;
        uint64_t targetMapEpoch = 0u;
        uint64_t deviceEpoch = 0u;
        bool failed = false;
        bool committed = false;
        FixedArray<bool, kMaxAtlasPages> pageRequired{};
        FixedArray<bool, kMaxAtlasPages> pageUploaded{};
        FixedArray<rhi::TextureHandle, kMaxAtlasPages> pageTextures{};
        FixedArray<uint64_t, kMaxAtlasPages> pageUploadTokens{};
        uint32_t heldPageLeases = 0u;
    };

    struct CoalescedPageKey {
        uint64_t atlasGuid = 0u;
        uint64_t contentVersion = 0u;
        uint32_t variant = 0u;
        uint16_t pageIndex = 0u;
        uint64_t deviceEpoch = 0u;

        [[nodiscard]] constexpr bool operator==(const CoalescedPageKey& other) const noexcept {
            return atlasGuid == other.atlasGuid && contentVersion == other.contentVersion && variant == other.variant &&
                   pageIndex == other.pageIndex && deviceEpoch == other.deviceEpoch;
        }
    };

    struct CoalescedPageRequest {
        CoalescedPageKey key{};
        uint32_t refCount = 0u;
    };

    struct WaiterRecord {
        SpriteSlotKey slot{};
        SpriteTicket ticket{};
        uint64_t candidateId = 0u;
        CoalescedPageKey coalescedKey{};
        bool hasCoalescedPage = false;
        bool active = true;
    };

    struct SlotCommitRecord {
        SpriteSlotKey slot{};
        uint64_t lastCommittedRequestId = 0u;
        uint64_t committedSpriteGuid = 0u;
        uint32_t committedVariant = 0u;
        uint64_t committedMapEpoch = 0u;
        uint64_t committedAtlasGuid = 0u;
        uint16_t committedPageIndex = 0u;
        rhi::TextureHandle committedTexture{};
        uint64_t committedPageVisualEpoch = 0u;
        bool hasCommittedBinding = false;
    };

    [[nodiscard]] const StandaloneRecord* FindStandalone(uint64_t guid, uint32_t variant) const noexcept;
    [[nodiscard]] static size_t StandaloneIndex(const Array<StandaloneRecord>& rows, uint64_t guid,
                                                uint32_t variant) noexcept;
    [[nodiscard]] bool ConflictsWithStandalone(uint64_t guid, uint32_t variant) const noexcept;
    [[nodiscard]] Result<void> SetStandalone(Array<StandaloneRecord>& rows,
                                             const StandaloneTextureDesc& desc) noexcept;
    static bool RemoveStandalone(Array<StandaloneRecord>& rows, uint64_t guid, uint32_t variant) noexcept;
    [[nodiscard]] const CommittedAtlasRecord* FindCommittedBySprite(uint64_t spriteGuid, uint32_t variant,
                                                                    const BoundSpriteEntry** outEntry) const noexcept;
    [[nodiscard]] const CandidateAtlasRecord* FindCandidateById(uint64_t candidateId) const noexcept;
    [[nodiscard]] CandidateAtlasRecord* FindCandidateByIdMut(uint64_t candidateId) noexcept;
    [[nodiscard]] const SlotCommitRecord* FindSlotRecord(const SpriteSlotKey& slot) const noexcept;
    [[nodiscard]] SlotCommitRecord* FindOrCreateSlotRecord(const SpriteSlotKey& slot) noexcept;
    [[nodiscard]] Result<void> AddCoalescedPageRef(const CoalescedPageKey& key) noexcept;
    void ReleaseCoalescedPageRef(const CoalescedPageKey& key) noexcept;
    void ReleaseCandidateLeases(CandidateAtlasRecord& cand) noexcept;
    [[nodiscard]] bool HasActiveWaiterForSlot(const SpriteSlotKey& slot) const noexcept;

    AllocatorContext m_allocator{};
    bool m_initialized = false;
    bool m_stagingStandalone = false;
    uint64_t m_deviceEpoch = 1u;
    uint64_t m_mapEpoch = 0u;
    uint64_t m_pageVisualEpoch = 0u;
    uint64_t m_nextCandidateId = 1u;
    uint64_t m_nextRequestId = 1u;
    uint32_t m_staleCompletionsRejected = 0u;
    uint32_t m_failedCandidatesRolledBack = 0u;

    Array<StandaloneRecord> m_standalone;
    Array<StandaloneRecord> m_stagedStandalone;
    Array<CommittedAtlasRecord> m_committedAtlases;
    Array<CandidateAtlasRecord> m_candidates;
    Array<CoalescedPageRequest> m_coalescedPages;
    Array<WaiterRecord> m_waiters;
    Array<SlotCommitRecord> m_slotRecords;
};

} // namespace nova::presentation::sprites
