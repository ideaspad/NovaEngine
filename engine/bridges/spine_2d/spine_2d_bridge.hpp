#pragma once

#include <cstdint>

#include "graphics2d.hpp"
#include "spine_2d_ergonomics.hpp"
#include "spine_2d_math.hpp"
#include "spine_2d_private_adapter.hpp"
#include "spine_2d_sorting.hpp"
#include "spine_2d_types.hpp"
#include "time_types.hpp"

namespace nova::spine_2d {

// ---------------------------------------------------------------------------
// Configuration, Requests, Viewport Draw Lists & Async Evaluation Jobs
// ---------------------------------------------------------------------------

struct SpineBridge2DConfig {
    uint64_t session = 1u;
    uint32_t maxAssets = 64u;
    uint32_t maxInstances = 256u;
    uint32_t maxEventBufferPerEval = 64u;
    uint32_t maxNextTurnCommands = 128u;
    uint32_t maxVerticesPerPose = 16384u;
    uint32_t maxIndicesPerPose = 49152u;
    uint32_t maxSegmentsPerPose = 128u;
    uint32_t maxBonesPerPose = 128u;
    nova::spine::Spn1BudgetLimits spn1Limits{};
};

struct SpineAssetLoadRequest {
    uint64_t assetGuid = 0u;
    uint32_t assetVersion = 1u;
    Span<const uint8_t> spn1Bytes{};
    bool hasNbl1Envelope = false;
    Span<const nova::spine::Spn1DeclaredDependency> declaredDependencies{};
    Span<const rhi::TextureHandle> pageTextures{};
    float unitsToPixels = 1.0f;
    bool flipYToDown = true;
};

struct SpineInstanceCreateDesc {
    WorldKey worldKey = 0u;
    EntityHandle hostEntity{};
    EntityUUID hostUuid{};
    uint64_t componentLocalKey = 1u;
    uint64_t assetGuid = 0u;
    uint64_t creationOrder = 0u;
    SpineClockDomain clockDomain = SpineClockDomain::WorldPresentation;
    uint32_t hostGeneration = 1u;
};

struct SpineSlotOverrideRequest {
    uint32_t slotKey = 0u;
    uint32_t attachmentKey = 0u; // Use kExplicitClearAttachmentKey when explicitClear == true
    bool explicitClear = false;
    bool clearOverride = false;
};

// Event callback invoked ONLY on owner thread AFTER snapshot publish (spine.md §3.2).
// Mutating Spine commands invoked inside this callback are automatically queued to
// the next turn command page and take effect on the following AdvanceInstance round.
using SpineEventCallbackFn = void (*)(const SpineEventRecord& event, void* userData) noexcept;

// Per-viewport transformed draw segment produced by pure read-only extraction from
// a shared SpineFrameSnapshot (used by P11 Graphics2D and P20 RmlUi in-place rendering).
struct SpineViewportMeshChunk {
    uint32_t segmentIndex = 0u;
    uint32_t firstVertex = 0u;
    uint32_t vertexCount = 0u;
    uint32_t firstIndex = 0u;
    uint32_t indexCount = 0u;
    uint64_t pageTextureGuid = 0u;
    rhi::TextureHandle textureHandle{};
    SpineBlendMode blendMode = SpineBlendMode::Normal;
    bool twoColor = false;
    bool clipped = false;
    bool breaksBatchFromPrevious = false;
    uint32_t batchBreakReasonBits = 0u;
};

struct SpineViewportOrderedCommand {
    SpineOrderedEntryKind kind = SpineOrderedEntryKind::MeshSegment;
    uint32_t meshChunkIndex = 0u;
    uint32_t interleaveBindingId = 0u;
    uint32_t slotKey = 0u;
    SpineSlotSide side = SpineSlotSide::BeforeSlot;
    SpineStableSourceKey sourceOrder{};
    uint64_t externalPayloadTag = 0u;
    bool visible = true;
};

// Pure value draw list for one viewport (camera / mirror / RmlUi element).
// Extracting for multiple viewports never mutates the instance or re-evaluates pose.
struct SpineViewportDrawList {
    uint16_t viewportId = 0u;
    uint16_t canvasId = 0u;
    int32_t canvasOrder = 0;
    uint32_t targetGeneration = 0u;
    uint64_t sourceAdvanceSeq = 0u;
    uint64_t sourcePoseVersion = 0u;
    uint32_t sourceAssetVersion = 0u;
    SpineInstanceHandle sourceInstance{};
    int16_t sortingLayer = 0;
    int16_t orderInLayer = 0;
    uint32_t sortingGroupId = 0u;
    rhi::Rect2D parentClipRect{};
    bool hasParentClip = false;
    bool windingFlipped = false;
    uint32_t batchBreakCount = 0u;
    Rect2 transformedBounds{};
    Array<render::Vertex2D> vertices;
    Array<SpineDarkColor2D> darkColors;
    Array<uint16_t> indices;
    Array<SpineViewportMeshChunk> meshChunks;
    Array<SpineViewportOrderedCommand> orderedCommands;

    explicit SpineViewportDrawList(AllocatorContext allocator) noexcept
        : vertices(allocator),
          darkColors(allocator),
          indices(allocator),
          meshChunks(allocator),
          orderedCommands(allocator) {}

    SpineViewportDrawList() noexcept = default;

    void Clear() noexcept {
        vertices.Clear();
        darkColors.Clear();
        indices.Clear();
        meshChunks.Clear();
        orderedCommands.Clear();
        batchBreakCount = 0u;
        windingFlipped = false;
        transformedBounds = Rect2{};
    }
};

// Value-only async job descriptor for two-phase parallel Sequence working-copy evaluation (spine.md §7.1).
struct SpineAsyncEvalJob {
    uint64_t session = 0u;
    WorldKey worldKey = 0u;
    SpineInstanceHandle instance{};
    uint32_t assetVersion = 0u;
    uint64_t assetGuid = 0u;
    uint64_t advanceSeq = 0u;
    uint64_t requestSeq = 0u;
    uint32_t skinVersion = 0u;
    uint64_t stateMutationVersion = 0u;
    nova::spine::SpineInstanceHandle privateInstance{};
    nova::spine::SpineWorkingDomainHandle workingDomain{};
    uintptr_t workingAttachmentAddressTag = 0u;
    nova::spine::SpineCoordinateMapping coordinateMapping{};
    FixedArray<nova::spine::SpineSlotBoundaryRule, kMaxInterleaveBindings> boundaryRules{};
    uint32_t boundaryRuleCount = 0u;
    uint32_t maxVertices = 0u;
    uint32_t maxIndices = 0u;
    uint32_t maxSegments = 0u;
    uint32_t maxBones = 0u;
    uint32_t maxEvents = 0u;
    bool valid = false;
};

struct SpineAsyncEvalResult {
    uint64_t session = 0u;
    WorldKey worldKey = 0u;
    SpineInstanceHandle instance{};
    uint32_t assetVersion = 0u;
    uint64_t assetGuid = 0u;
    uint64_t advanceSeq = 0u;
    uint64_t requestSeq = 0u;
    uint32_t skinVersion = 0u;
    uint64_t stateMutationVersion = 0u;
    nova::spine::SpineWorkingDomainHandle workingDomain{};
    bool workingDomainReleased = false;
    Error status{};
    uint32_t workingDomainIndex = 0u;
    uintptr_t workingAttachmentAddressTag = 0u;
    uint32_t poseVersionFromBackend = 0u;
    Rect2 localBounds{};
    bool hasTwoColor = false;
    bool clipActiveLeaked = false;
    Array<SpineBonePose> bonePoses;
    Array<render::Vertex2D> vertices;
    Array<SpineDarkColor2D> darkColors;
    Array<uint16_t> indices;
    Array<SpineMeshSegment> segments;
    Array<SpineOrderedEntry> orderedEntries;
    Array<SpineEventRecord> events;

    explicit SpineAsyncEvalResult(AllocatorContext allocator) noexcept
        : bonePoses(allocator),
          vertices(allocator),
          darkColors(allocator),
          indices(allocator),
          segments(allocator),
          orderedEntries(allocator),
          events(allocator) {}

    SpineAsyncEvalResult() noexcept = default;
};

// ---------------------------------------------------------------------------
// SpineBridge2D: P16 Character Bridge, Attachments, Interleaving & Isolation
// ---------------------------------------------------------------------------

class SpineBridge2D {
public:
    SpineBridge2D() noexcept = default;
    ~SpineBridge2D() noexcept;

    SpineBridge2D(const SpineBridge2D&) = delete;
    SpineBridge2D& operator=(const SpineBridge2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator,
                                          ISpinePrivateRuntime* privateRuntime,
                                          const SpineBridge2DConfig& config = SpineBridge2DConfig{}) noexcept;
    void Shutdown() noexcept;

    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] SpineBridgeCapabilities QueryCapabilities() const noexcept { return m_capabilities; }
    [[nodiscard]] SpineDiagnostics QueryDiagnostics() const noexcept { return m_diagnostics; }

    // --- Asset lifecycle & hot reload (spine.md §2.2) ---
    [[nodiscard]] Result<void> LoadAsset(const SpineAssetLoadRequest& request) noexcept;
    [[nodiscard]] Result<void> ReloadAsset(const SpineAssetLoadRequest& request) noexcept;
    [[nodiscard]] Result<void> UnloadAsset(uint64_t assetGuid) noexcept;
    [[nodiscard]] bool HasAsset(uint64_t assetGuid) const noexcept;
    [[nodiscard]] uint32_t QueryAssetVersion(uint64_t assetGuid) const noexcept;
    [[nodiscard]] rhi::TextureHandle QueryAssetPageTexture(uint64_t assetGuid, uint32_t pageIndex) const noexcept;

    // --- Instance lifecycle & pool reuse (spine.md §2.1, §3.3) ---
    [[nodiscard]] Result<SpineInstanceHandle> CreateInstance(const SpineInstanceCreateDesc& desc) noexcept;
    [[nodiscard]] Result<void> DestroyInstance(SpineInstanceHandle handle) noexcept;
    [[nodiscard]] bool IsInstanceAlive(SpineInstanceHandle handle) const noexcept;
    [[nodiscard]] Result<void> UpdateHostGeneration(SpineInstanceHandle handle, uint32_t newHostGen) noexcept;

    // --- Animation tracks, mixing & playback control (spine.md §3.1) ---
    [[nodiscard]] Result<uint64_t> SetAnimation(SpineInstanceHandle handle,
                                                uint32_t trackIndex,
                                                uint32_t animationKey,
                                                bool loop,
                                                float mixDurationOverride = -1.0f) noexcept;
    [[nodiscard]] Result<uint64_t> AddAnimation(SpineInstanceHandle handle,
                                                uint32_t trackIndex,
                                                uint32_t animationKey,
                                                bool loop,
                                                float delaySeconds = 0.0f,
                                                float mixDurationOverride = -1.0f) noexcept;
    [[nodiscard]] Result<uint64_t> SetEmptyAnimation(SpineInstanceHandle handle,
                                                     uint32_t trackIndex,
                                                     float mixDuration) noexcept;
    [[nodiscard]] Result<void> ClearTrack(SpineInstanceHandle handle, uint32_t trackIndex) noexcept;
    [[nodiscard]] Result<void> ClearTracks(SpineInstanceHandle handle) noexcept;
    [[nodiscard]] Result<void> FullReset(SpineInstanceHandle handle) noexcept;
    [[nodiscard]] Result<void> SetPaused(SpineInstanceHandle handle, bool paused) noexcept;
    [[nodiscard]] Result<void> SetTimeScale(SpineInstanceHandle handle, float timeScale) noexcept;

    // --- Animation mix / crossfade rule table (Wave 11) ---
    [[nodiscard]] Result<void> SetMixRuleTable(SpineInstanceHandle handle, const SpineMixRuleTable& table) noexcept;
    [[nodiscard]] Result<void> SetMixDuration(SpineInstanceHandle handle,
                                              StringView fromAnim,
                                              StringView toAnim,
                                              float durationSec) noexcept;
    [[nodiscard]] Result<void> SetMixDurationByKey(SpineInstanceHandle handle,
                                                   uint32_t fromAnimKey,
                                                   uint32_t toAnimKey,
                                                   float durationSec) noexcept;
    [[nodiscard]] Result<void> SetDefaultMixDuration(SpineInstanceHandle handle, float durationSec) noexcept;
    [[nodiscard]] Result<float> QueryMixDuration(SpineInstanceHandle handle,
                                                 StringView fromAnim,
                                                 StringView toAnim) const noexcept;
    [[nodiscard]] Result<float> QueryLastAppliedMixDuration(SpineInstanceHandle handle,
                                                            uint32_t trackIndex = 0u) const noexcept;
    [[nodiscard]] Result<uint64_t> SetAnimationByName(SpineInstanceHandle handle,
                                                      uint32_t trackIndex,
                                                      StringView animationName,
                                                      bool loop,
                                                      float mixDurationOverride = -1.0f) noexcept;
    [[nodiscard]] Result<uint64_t> AddAnimationByName(SpineInstanceHandle handle,
                                                      uint32_t trackIndex,
                                                      StringView animationName,
                                                      bool loop,
                                                      float delaySeconds = 0.0f,
                                                      float mixDurationOverride = -1.0f) noexcept;

    // --- Skinning, outfit swap & transactional composite skins (spine.md §3.3, Wave 11) ---
    [[nodiscard]] Result<void> ApplyOutfit(SpineInstanceHandle handle,
                                           Span<const uint32_t> skinKeys,
                                           Span<const SpineSlotOverrideRequest> overrides) noexcept;
    [[nodiscard]] Result<void> ApplyCompositeSkin(SpineInstanceHandle handle,
                                                  const SpineCompositeSkinSpec& spec) noexcept;
    [[nodiscard]] Result<SpineCompositeSkinSpec> QueryActiveCompositeSkin(SpineInstanceHandle handle) const noexcept;
    [[nodiscard]] Result<void> SetSlotAttachmentOverride(SpineInstanceHandle handle,
                                                         uint32_t slotKey,
                                                         uint32_t attachmentKey,
                                                         bool explicitClear = false) noexcept;
    [[nodiscard]] Result<void> ClearSlotAttachmentOverride(SpineInstanceHandle handle, uint32_t slotKey) noexcept;
    [[nodiscard]] Result<uint32_t> QuerySkinVersion(SpineInstanceHandle handle) const noexcept;

    // --- Dynamic draw order, slot visibility & clipping (spine.md §5) ---
    [[nodiscard]] Result<void> SetSlotDrawOrder(SpineInstanceHandle handle,
                                                Span<const uint32_t> slotKeys) noexcept;
    [[nodiscard]] Result<void> SetSlotVisible(SpineInstanceHandle handle,
                                              uint32_t slotKey,
                                              bool visible) noexcept;
    [[nodiscard]] Result<void> SetClipState(SpineInstanceHandle handle,
                                            bool enabled,
                                            uint32_t contourVertices,
                                            uint32_t endSlotKey,
                                            bool forceOverflowForTest = false) noexcept;

    // --- Bone attachment matrices (spine.md §4) ---
    [[nodiscard]] Result<void> BindBoneAttachment(SpineInstanceHandle handle,
                                                  const SpineAttachmentBinding& binding) noexcept;
    [[nodiscard]] Result<void> DetachBoneAttachment(SpineInstanceHandle handle,
                                                    uint32_t bindingId,
                                                    bool preserveWorldPosition,
                                                    const Transform2D& currentHostToTarget,
                                                    const Transform2D& newParentWorld,
                                                    Transform2D& outDetachedLocal) noexcept;
    [[nodiscard]] Result<Transform2D> EvaluateBoneAttachment(SpineInstanceHandle handle,
                                                             uint32_t bindingId,
                                                             const Transform2D& hostToTarget,
                                                             uint32_t currentHostGeneration) noexcept;

    // Explicit command query. Does not replace or expose a frame snapshot.
    [[nodiscard]] Result<Transform2D> EvaluateInitialAttachment(SpineInstanceHandle handle, uint32_t bindingId,
                                                               const Transform2D& hostToTarget,
                                                               uint32_t currentHostGeneration) noexcept;

    // Named bone socket world-space transform query (x, y, rotationRad, scaleX, scaleY) on live published pose.
    [[nodiscard]] Result<void> QueryBoneSocketTransform(
        SpineInstanceHandle handle,
        StringView boneName,
        SpineBoneSocketTransform& outSocket,
        const Transform2D& hostToTarget = Transform2D::Identity()) const noexcept;
    [[nodiscard]] Result<void> QueryBoneSocketTransformByKey(
        SpineInstanceHandle handle,
        uint32_t boneKey,
        SpineBoneSocketTransform& outSocket,
        const Transform2D& hostToTarget = Transform2D::Identity()) const noexcept;

    // --- Slot interleaving bindings (spine.md §5.2) ---
    [[nodiscard]] bool HasSlotKey(SpineInstanceHandle handle, uint32_t slotKey) const noexcept;
    [[nodiscard]] bool HasSlotInterleave(SpineInstanceHandle handle, uint32_t slotKey) const noexcept;
    [[nodiscard]] Result<void> BindSlotInterleave(SpineInstanceHandle handle,
                                                  const SpineSlotInterleaveBinding& binding) noexcept;
    [[nodiscard]] Result<void> UnbindSlotInterleave(SpineInstanceHandle handle, uint32_t bindingId) noexcept;

    // --- Single-pose-per-frame advance & P05 Time integration (spine.md §3.2, §5.1) ---
    [[nodiscard]] Result<void> AdvanceInstance(SpineInstanceHandle handle,
                                               uint64_t advanceSeq,
                                               float deltaSeconds,
                                               uint32_t eventCapacityOverride = 0u) noexcept;

    // Consumes P05 WorldTimeObservation directly:
    //   - WorldPresentation instances read visualDeltaUnits (paused when world paused).
    //   - UiUnscaled instances read uiUnscaledDeltaUnits (continue during world pause).
    //   - Redraw-only observations reuse the published snapshot with zero re-evaluation.
    [[nodiscard]] Result<void> AdvanceInstanceFromTimeObservation(
        SpineInstanceHandle handle,
        const nova::presentation::time::WorldTimeObservation& obs,
        uint32_t eventCapacityOverride = 0u) noexcept;

    [[nodiscard]] Result<uint32_t> DispatchPendingEvents(SpineInstanceHandle handle,
                                                         SpineEventCallbackFn callback,
                                                         void* userData) noexcept;

    [[nodiscard]] const SpineFrameSnapshot* TryGetPublishedSnapshot(SpineInstanceHandle handle) const noexcept;
    [[nodiscard]] Span<const SpineEventRecord> PendingEvents(SpineInstanceHandle handle) const noexcept;

    // --- Bounded per-step deterministic named animation event queue (zero-step redraw invariant) ---
    [[nodiscard]] const SpineAnimationEventQueue* AnimationEventQueue(SpineInstanceHandle handle) const noexcept;
    [[nodiscard]] uint32_t DrainAnimationEvents(SpineInstanceHandle handle,
                                                Span<SpineAnimationEvent> outEvents) noexcept;
    void ClearAnimationEvents(SpineInstanceHandle handle) noexcept;

    // --- Working-copy isolation parallel evaluation (spine.md §7.1, V15) ---
    // Phase 1 (owner thread): acquires an exclusive P03 working-copy domain and steps sequence phase.
    // Explicitly forbidden when !capabilities.verifiedWorkingCopyIsolation!
    [[nodiscard]] Result<SpineAsyncEvalJob> PrepareAsyncEvalJob(SpineInstanceHandle handle,
                                                                uint64_t advanceSeq,
                                                                float deltaSeconds) noexcept;
    // Phase 2 (worker or interleaved task): finishes evaluation against the exclusive working-copy domain
    // into caller-owned outResult (zero owner-thread InstanceSlot mutation).
    [[nodiscard]] Result<void> ExecuteAsyncEvalJob(const SpineAsyncEvalJob& job,
                                                   SpineAsyncEvalResult& outResult) const noexcept;
    // Phase 3 (owner thread): validates session/world/slot/gen/assetVersion/requestSeq;
    // drops stale results safely without touching reused slots.
    [[nodiscard]] Result<bool> CommitAsyncEvalResult(SpineAsyncEvalResult&& result) noexcept;

    // --- Multi-camera & RmlUi pure read-only extraction (spine.md §5.2, §7.2) ---
    [[nodiscard]] Result<void> ExtractForViewport(SpineInstanceHandle handle,
                                                  const SpineViewportExtractParams& params,
                                                  SpineViewportDrawList& outDrawList) noexcept;

    // Atomic submission of a SpineViewportDrawList's mesh chunks into P11 Graphics2D.
    // Preflights remaining Graphics2D capacity so a mid-character failure emits zero segments.
    [[nodiscard]] Result<uint32_t> SubmitViewportDrawListToGraphics2D(
        const SpineViewportDrawList& drawList,
        render::Graphics2D& graphics2D,
        rhi::RenderPipelineHandle singleColorPipeline,
        rhi::RenderPipelineHandle twoColorPipeline,
        rhi::SamplerHandle sampler,
        uint32_t maxMeshItemsBudget = UINT32_MAX) const noexcept;

private:
    static constexpr uint32_t kMaxRetiredPrivateHandles = 16u;

    struct RetiredPrivateAsset {
        nova::spine::SpineAssetHandle handle{};
        uint32_t refCount = 0u;
    };

    // Frozen at instance creation. No pointers into the reloadable slot or its retired table.
    struct AssetBinding {
        uint64_t assetGuid = 0u;
        uint32_t assetVersion = 0u;
        nova::spine::SpineAssetHandle privateHandle{};
        nova::spine::SpineCoordinateMapping coordMapping{};
        FixedArray<uint64_t, kMaxPagesPerSkeleton> pageTextureGuids{};
        FixedArray<rhi::TextureHandle, kMaxPagesPerSkeleton> pageTextureHandles{};
        uint32_t pageCount = 0u;
        SpineAssetNameTable nameTable{};

        void Clear() noexcept {
            assetGuid = 0u;
            assetVersion = 0u;
            privateHandle = {};
            coordMapping = {};
            pageCount = 0u;
            nameTable.Clear();
        }
    };

    struct AssetSlot {
        bool occupied = false;
        AssetBinding current{};
        nova::spine::SpineAssetDesc desc{};
        uint32_t activeInstanceRefCount = 0u;
        uint32_t currentHandleRefCount = 0u;
        FixedArray<RetiredPrivateAsset, kMaxRetiredPrivateHandles> retiredHandles{};
        uint32_t retiredHandleCount = 0u;

        void Clear() noexcept {
            occupied = false;
            current.Clear();
            desc = {};
            activeInstanceRefCount = 0u;
            currentHandleRefCount = 0u;
            retiredHandleCount = 0u;
        }
    };

    enum class DeferredCmdKind : uint8_t {
        SetAnimation = 0,
        AddAnimation = 1,
        SetEmptyAnimation = 2,
        ClearTrack = 3,
        ClearTracks = 4,
    };

    struct DeferredCommand {
        SpineInstanceHandle target{};
        DeferredCmdKind kind = DeferredCmdKind::SetAnimation;
        uint32_t trackIndex = 0u;
        uint32_t animationKey = 0u;
        bool loop = false;
        float delaySeconds = 0.0f;
        float mixDuration = -1.0f;
        uint64_t preallocatedPlayId = 0u;
    };

    struct InstanceSlot {
        bool alive = false;
        uint32_t generation = 1u;
        uint64_t session = 0u;
        WorldKey worldKey = 0u;
        EntityHandle hostEntity{};
        EntityUUID hostUuid{};
        uint64_t componentLocalKey = 0u;
        uint64_t creationOrder = 0u;
        SpineClockDomain clockDomain = SpineClockDomain::WorldPresentation;
        uint32_t hostGeneration = 1u;

        AssetBinding boundAsset{};
        nova::spine::SpineInstanceHandle privateInstance{};

        bool paused = false;
        float timeScale = 1.0f;
        uint32_t skinVersion = 0u;
        uint64_t stateMutationVersion = 0u;
        bool isolatedAfterError = false;
        bool hasPublishedSnapshot = false;
        uint64_t lastAdvanceSeq = 0u;
        uint64_t poseVersion = 0u;

        bool asyncInFlight = false;
        uint64_t inFlightRequestSeq = 0u;

        FixedArray<uint32_t, kMaxSkinsInCombination> activeSkins{};
        uint32_t activeSkinCount = 0u;
        SpineCompositeSkinSpec activeCompositeSkin{};
        FixedArray<nova::spine::SpineAttachmentOverride, kMaxSlotOverrides> activeOverrides{};
        uint32_t activeOverrideCount = 0u;

        bool hasCustomMixTable = false;
        SpineMixRuleTable mixRuleTable{};
        FixedArray<uint32_t, kMaxTracksPerInstance> trackLastAnimKey{};
        FixedArray<SpineBoundedText, kMaxTracksPerInstance> trackLastAnimName{};
        FixedArray<float, kMaxTracksPerInstance> trackLastAppliedMix{};

        FixedArray<SpineAttachmentBinding, kMaxBoneAttachments> boneAttachments{};
        FixedArray<Transform2D, kMaxBoneAttachments> lastConfirmedAttachmentMatrices{};
        FixedArray<bool, kMaxBoneAttachments> hasConfirmedAttachmentMatrix{};
        uint32_t boneAttachmentCount = 0u;

        FixedArray<SpineSlotInterleaveBinding, kMaxInterleaveBindings> interleaveBindings{};
        uint32_t interleaveBindingCount = 0u;

        SpineFrameSnapshot publishedSnapshot;
        Array<SpineEventRecord> pendingEvents;
        SpineAnimationEventQueue stepEventQueue{};

        explicit InstanceSlot(AllocatorContext allocator) noexcept
            : publishedSnapshot(allocator), pendingEvents(allocator) {}
        InstanceSlot() noexcept = default;
    };

    [[nodiscard]] AssetSlot* FindAsset(uint64_t assetGuid) noexcept;
    [[nodiscard]] const AssetSlot* FindAsset(uint64_t assetGuid) const noexcept;
    [[nodiscard]] InstanceSlot* ResolveInstance(SpineInstanceHandle handle) noexcept;
    [[nodiscard]] const InstanceSlot* ResolveInstance(SpineInstanceHandle handle) const noexcept;
    [[nodiscard]] Result<Transform2D> ResolveAttachment(SpineInstanceHandle handle, uint32_t bindingId,
                                                       const Transform2D& hostToTarget,
                                                       uint32_t currentHostGeneration, bool allowInitial) noexcept;
    [[nodiscard]] Result<void> CacheInitialBones(InstanceSlot& slot) noexcept;
    void InvalidateInFlightAsyncState(InstanceSlot& slot) noexcept;
    [[nodiscard]] nova::spine::SpineEvaluationBuffers ScratchBuffers(uint32_t eventCapacity) noexcept;
    [[nodiscard]] Result<void> FlushDeferredCommandsForInstance(InstanceSlot& slot) noexcept;
    [[nodiscard]] Result<void> AppendBackendEvents(const InstanceSlot& inst,
                                                   Span<const nova::spine::SpineTrackEvent> rawEvents,
                                                   Array<SpineEventRecord>& dstEvents) const noexcept;
    void PopulateStepEventQueue(InstanceSlot& inst,
                                uint64_t advanceSeq,
                                Span<const nova::spine::SpineTrackEvent> rawEvents) const noexcept;
    void PopulateStepEventQueueFromRecords(InstanceSlot& inst,
                                           uint64_t advanceSeq,
                                           Span<const SpineEventRecord> records) const noexcept;
    [[nodiscard]] float ResolveEffectiveMixDuration(const InstanceSlot& slot,
                                                    uint32_t trackIndex,
                                                    uint32_t toAnimKey,
                                                    StringView toAnimName,
                                                    float mixDurationOverride) const noexcept;
    void BuildBoundaryRules(const InstanceSlot& slot,
                            FixedArray<nova::spine::SpineSlotBoundaryRule, kMaxInterleaveBindings>& outRules,
                            uint32_t& outCount) const noexcept;
    [[nodiscard]] Result<void> ConvertBackendOutputToSnapshot(
        const InstanceSlot& inst,
        uint64_t advanceSeq,
        uint64_t nextPoseVersion,
        const nova::spine::SpineEvaluationOutput& backendOut,
        Span<const nova::spine::SpineVertex20B> verts,
        Span<const nova::spine::SpineDarkColor4B> darks,
        Span<const uint16_t> idxs,
        Span<const nova::spine::SpineMeshSegment> segs,
        Span<const nova::spine::SpineBonePose> bones,
        SpineFrameSnapshot& outSnapshot) const noexcept;

    AllocatorContext m_allocator{};
    ISpinePrivateRuntime* m_privateRuntime = nullptr;
    SpineBridge2DConfig m_config{};
    SpineBridgeCapabilities m_capabilities{};
    SpineDiagnostics m_diagnostics{};
    bool m_initialized = false;
    bool m_dispatchingCallbacks = false;
    uint64_t m_nextPlayId = 1u;
    uint64_t m_nextAsyncRequestSeq = 1u;

    Array<AssetSlot> m_assets;
    Array<InstanceSlot> m_instances;
    Array<DeferredCommand> m_nextTurnCommands;

    // Reusable scratch buffers for synchronous owner-thread evaluations.
    Array<nova::spine::SpineVertex20B> m_scratchVertices;
    Array<nova::spine::SpineDarkColor4B> m_scratchDarkColors;
    Array<uint16_t> m_scratchIndices;
    Array<nova::spine::SpineMeshSegment> m_scratchSegments;
    Array<nova::spine::SpineBonePose> m_scratchBones;
    Array<nova::spine::SpineTrackEvent> m_scratchEvents;
};

} // namespace nova::spine_2d
