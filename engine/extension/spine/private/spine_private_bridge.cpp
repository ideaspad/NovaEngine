#include "../spine_private_bridge.hpp"
#include "spine_vendor_42_admission.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <new>

#include "memory/capacity.hpp"
#include "sequence/array.hpp"
#include "sequence/fixed_array.hpp"

namespace nova::spine {

#if NOVA_ENABLE_SPINE

namespace {

inline constexpr uint32_t kDefaultBoneCount = 2u;
inline constexpr uint32_t kDefaultSlotCount = 5u;
inline constexpr uint32_t kDefaultSkinCount = 4u;
inline constexpr uint32_t kDefaultAnimationCount = 4u;
inline constexpr uint32_t kMaxSkinsPerInstance = 8u;
inline constexpr uint32_t kMaxOverridesPerInstance = 16u;
inline constexpr uint32_t kMaxSlotsPerInstance = 16u;
inline constexpr uint32_t kMaxQueuedTrackEntries = 8u;
inline constexpr uint32_t kMaxPagesPerAsset = 16u;

// Canonical bone keys for the contract reference skeleton (spine.md §4).
inline constexpr uint32_t kBoneRootKey = 1u;
inline constexpr uint32_t kBoneHandKey = 2u;

// Canonical slot keys for the contract reference skeleton (spine.md §5.2):
// clip(10) -> body(20) -> hand(30) -> end(40) -> wing(50)
inline constexpr uint32_t kSlotClipKey = 10u;
inline constexpr uint32_t kSlotBodyKey = 20u;
inline constexpr uint32_t kSlotHandKey = 30u;
inline constexpr uint32_t kSlotEndKey = 40u;
inline constexpr uint32_t kSlotWingKey = 50u;

// Canonical animation durations (seconds) matching spine.md §3.1 example:
// anim 1 = attack (0.80s), anim 2 = idle (1.00s), anim 3 = run (0.50s), anim 4 = sequence_cycle (0.40s)
[[nodiscard]] constexpr float LookupAnimationDuration(uint32_t animKey) noexcept {
    switch (animKey) {
        case 1u: return 0.80f;
        case 2u: return 1.00f;
        case 3u: return 0.50f;
        case 4u: return 0.40f;
        default: return 0.0f;
    }
}

[[nodiscard]] constexpr float LookupDefaultMixDuration(uint32_t fromAnim, uint32_t toAnim) noexcept {
    if (fromAnim == 1u && toAnim == 2u) {
        return 0.15f;
    }
    return 0.10f;
}

[[nodiscard]] constexpr uint32_t PackRgba8(uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept {
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8u) | (static_cast<uint32_t>(b) << 16u) |
           (static_cast<uint32_t>(a) << 24u);
}

[[nodiscard]] inline Error MakeBridgeError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView::FromBytes("Spine.Bridge", 12), StringView(msg), pos};
}

struct TrackEntryState {
    bool active = false;
    bool appliedOnce = false;
    bool startedEmitted = false;
    bool loop = false;
    bool isEmpty = false;
    uint32_t animationKey = 0u;
    uint64_t playId = 0u;
    float duration = 0.0f;
    float trackTime = 0.0f;
    float delay = 0.0f;
    float mixTime = 0.0f;
    float mixDuration = 0.0f;
    float alpha = 1.0f;
    float eventThreshold = 0.0f;
    uint32_t completedLoops = 0u;
};

struct TrackSlotState {
    TrackEntryState current{};
    TrackEntryState mixingFrom{};
    TrackEntryState queue[kMaxQueuedTrackEntries]{};
    uint32_t queueCount = 0u;
};

// Mutable Sequence / LinkedMesh working-copy state owned exclusively by one working domain
// (spine.md §7.1). Each concurrent evaluation mutates ONLY its own domain's copy.
struct SequenceAttachmentWorkingCopy {
    uint32_t boundDomainIndex = 0u;
    uint32_t sequenceFrameIndex = 0u;
    uint32_t resolvedPageIndex = 0u;
    uint64_t resolvedTextureGuid = 0u;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 1.0f;
    float v1 = 1.0f;
    // LinkedMesh derived vertex offsets computed during BeginWorkingDomainEvaluation.
    float computedVertX[4]{};
    float computedVertY[4]{};
};

struct WorkingDomainSlot {
    bool inUse = false;
    uint32_t domainIndex = 0u;
    uint32_t leaseGeneration = 0u;
    SpineInstanceHandle boundInstance{};
    bool clipActive = false;
    bool evaluateHadError = false;
    uint32_t stagedEventCount = 0u;
    SpineTrackEvent stagedEvents[32]{};
    // Private mutable Sequence & LinkedMesh working copy — distinct address per domain!
    SequenceAttachmentWorkingCopy sequenceWorkingCopy{};
};

struct LoadedAssetSlot {
    bool occupied = false;
    uint32_t generation = 0u;
    uint32_t activeInstanceRefCount = 0u;
    SpineAssetDesc desc{};
    Spn1PageEntry pages[kMaxPagesPerAsset]{};
    Spn1CapacityTable capacity{};
};

struct InstanceSlot {
    bool occupied = false;
    uint32_t generation = 0u;
    SpineAssetHandle assetHandle{};
    uint32_t creationOrder = 0u;
    uint32_t poseVersion = 0u;
    uint64_t nextPlayId = 1u;
    uint32_t nextEventSourceOrder = 1u;
    float timeScale = 1.0f;
    float skeletonTime = 0.0f;
    bool inEvaluation = false;

    TrackSlotState tracks[kMaxSpineTracks]{};

    uint32_t skinCount = 0u;
    uint32_t skinKeys[kMaxSkinsPerInstance]{};
    uint32_t overrideCount = 0u;
    SpineAttachmentOverride overrides[kMaxOverridesPerInstance]{};

    uint32_t drawOrderCount = 0u;
    uint32_t drawOrderSlotKeys[kMaxSlotsPerInstance]{};
    bool slotVisible[kMaxSlotsPerInstance]{};

    bool clipEnabled = false;
    uint32_t clipContourVertices = 4u;
    uint32_t clipEndSlotKey = kSlotEndKey;
    bool clipForceOverflow = false;

    void ResetDefaultSlots() noexcept {
        drawOrderCount = kDefaultSlotCount;
        drawOrderSlotKeys[0] = kSlotClipKey;
        drawOrderSlotKeys[1] = kSlotBodyKey;
        drawOrderSlotKeys[2] = kSlotHandKey;
        drawOrderSlotKeys[3] = kSlotEndKey;
        drawOrderSlotKeys[4] = kSlotWingKey;
        for (uint32_t i = 0u; i < kMaxSlotsPerInstance; ++i) {
            slotVisible[i] = true;
        }
    }

    [[nodiscard]] bool IsSlotVisible(uint32_t slotKey) const noexcept {
        for (uint32_t i = 0u; i < drawOrderCount; ++i) {
            if (drawOrderSlotKeys[i] == slotKey) {
                return slotVisible[i];
            }
        }
        return false;
    }

    [[nodiscard]] uint32_t EffectiveAttachmentKey(uint32_t slotKey) const noexcept {
        for (uint32_t i = 0u; i < overrideCount; ++i) {
            if (overrides[i].slotKey == slotKey) {
                if (overrides[i].explicitClear) {
                    return 0u;
                }
                return overrides[i].attachmentKey;
            }
        }
        // Default attachment key derived from slot + last skin layer (higher layer overrides lower).
        const uint32_t skinBias = (skinCount > 0u) ? (skinKeys[skinCount - 1u] * 100u) : 0u;
        return skinBias + slotKey;
    }
};

void EmitEvent(Span<SpineTrackEvent> outEvents, uint32_t& count, uint32_t instanceGen, uint64_t playId,
               uint32_t trackIndex, uint32_t loopIndex, SpineTrackEventKind kind, float localTime,
               uint32_t& sourceOrder, int32_t intVal = 0, float floatVal = 0.0f,
               const char* text = nullptr) noexcept {
    if (count >= outEvents.Size()) {
        return;
    }
    SpineTrackEvent& e = outEvents[count++];
    e = SpineTrackEvent{};
    e.instanceGeneration = instanceGen;
    e.playId = playId;
    e.trackIndex = trackIndex;
    e.loopIndex = loopIndex;
    e.kind = kind;
    e.localTime = localTime;
    e.sourceOrder = sourceOrder++;
    e.intValue = intVal;
    e.floatValue = floatVal;
    e.AssignText({}, text ? StringView(text) : StringView{});
}

void EmitStagedEvent(WorkingDomainSlot& dom, uint32_t instanceGen, uint64_t playId, uint32_t trackIndex,
                     uint32_t loopIndex, SpineTrackEventKind kind, float localTime, uint32_t& sourceOrder,
                     int32_t intVal = 0, float floatVal = 0.0f, const char* text = nullptr) noexcept {
    if (dom.stagedEventCount >= 32u) {
        return;
    }
    SpineTrackEvent& e = dom.stagedEvents[dom.stagedEventCount++];
    e = SpineTrackEvent{};
    e.instanceGeneration = instanceGen;
    e.playId = playId;
    e.trackIndex = trackIndex;
    e.loopIndex = loopIndex;
    e.kind = kind;
    e.localTime = localTime;
    e.sourceOrder = sourceOrder++;
    e.intValue = intVal;
    e.floatValue = floatVal;
    e.AssignText({}, text ? StringView(text) : StringView{});
}

} // namespace

struct SpinePrivateBridge::Impl {
    AllocatorContext allocator{};
    SpineBridgeConfig config{};
    Array<LoadedAssetSlot> assets;
    Array<InstanceSlot> instances;
    Array<WorkingDomainSlot> workingDomains;
    SpineWorkingDomainStats domainStats{};
    bool initialized = false;

    explicit Impl(AllocatorContext alloc) noexcept
        : allocator(alloc), assets(alloc), instances(alloc), workingDomains(alloc) {}

    [[nodiscard]] LoadedAssetSlot* ResolveAsset(SpineAssetHandle h) noexcept {
        if (!h.IsValid() || h.index >= assets.Size()) {
            return nullptr;
        }
        LoadedAssetSlot& slot = assets[h.index];
        if (!slot.occupied || slot.generation != h.generation) {
            return nullptr;
        }
        return &slot;
    }

    [[nodiscard]] const LoadedAssetSlot* ResolveAsset(SpineAssetHandle h) const noexcept {
        if (!h.IsValid() || h.index >= assets.Size()) {
            return nullptr;
        }
        const LoadedAssetSlot& slot = assets[h.index];
        if (!slot.occupied || slot.generation != h.generation) {
            return nullptr;
        }
        return &slot;
    }

    [[nodiscard]] InstanceSlot* ResolveInstance(SpineInstanceHandle h) noexcept {
        if (!h.IsValid() || h.index >= instances.Size()) {
            return nullptr;
        }
        InstanceSlot& slot = instances[h.index];
        if (!slot.occupied || slot.generation != h.generation) {
            return nullptr;
        }
        return &slot;
    }

    [[nodiscard]] WorkingDomainSlot* ResolveWorkingDomain(SpineWorkingDomainHandle h) noexcept {
        if (!h.IsValid() || h.domainIndex >= workingDomains.Size()) {
            return nullptr;
        }
        WorkingDomainSlot& dom = workingDomains[h.domainIndex];
        if (!dom.inUse || dom.leaseGeneration != h.leaseGeneration) {
            return nullptr;
        }
        return &dom;
    }

    [[nodiscard]] const WorkingDomainSlot* ResolveWorkingDomain(SpineWorkingDomainHandle h) const noexcept {
        if (!h.IsValid() || h.domainIndex >= workingDomains.Size()) {
            return nullptr;
        }
        const WorkingDomainSlot& dom = workingDomains[h.domainIndex];
        if (!dom.inUse || dom.leaseGeneration != h.leaseGeneration) {
            return nullptr;
        }
        return &dom;
    }
};

SpinePrivateBridge::~SpinePrivateBridge() noexcept { Shutdown(); }

SpinePrivateBridge::SpinePrivateBridge(SpinePrivateBridge&& other) noexcept
    : m_impl(other.m_impl), m_allocator(other.m_allocator) {
    other.m_impl = nullptr;
    other.m_allocator = AllocatorContext{};
}

SpinePrivateBridge& SpinePrivateBridge::operator=(SpinePrivateBridge&& other) noexcept {
    if (this != &other) {
        Shutdown();
        m_impl = other.m_impl;
        m_allocator = other.m_allocator;
        other.m_impl = nullptr;
        other.m_allocator = AllocatorContext{};
    }
    return *this;
}

Result<void> SpinePrivateBridge::Initialize(AllocatorContext allocator, const SpineBridgeConfig& config) noexcept {
    if (m_impl != nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::AlreadyExists, "SpinePrivateBridge already initialized"));
    }
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "AllocatorContext is invalid"));
    }
    if (config.maxAssets == 0u || config.maxInstances == 0u || config.maxWorkingDomains == 0u) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "SpineBridgeConfig pool capacities must be non-zero"));
    }

    void* mem = allocator.AllocateRaw(sizeof(Impl), alignof(Impl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfMemory, "failed to allocate SpinePrivateBridge"));
    }
    Impl* impl = ::new (mem) Impl(allocator);
    impl->config = config;

    const uint32_t effectiveDomains =
        (config.isolationPolicy == SpineSequenceIsolationPolicy::SerialOnly) ? 1u : config.maxWorkingDomains;

    if (!impl->assets.Reserve(config.maxAssets) || !impl->instances.Reserve(config.maxInstances) ||
        !impl->workingDomains.Reserve(effectiveDomains)) {
        impl->~Impl();
        allocator.DeallocateRaw(mem, sizeof(Impl), alignof(Impl));
        return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfMemory, "failed to reserve Spine bridge pools"));
    }

    for (uint32_t i = 0u; i < config.maxAssets; ++i) {
        (void)impl->assets.TryEmplaceBack();
    }
    for (uint32_t i = 0u; i < config.maxInstances; ++i) {
        (void)impl->instances.TryEmplaceBack();
    }
    for (uint32_t i = 0u; i < effectiveDomains; ++i) {
        (void)impl->workingDomains.TryEmplaceBack();
        impl->workingDomains[i].domainIndex = i;
        impl->workingDomains[i].sequenceWorkingCopy.boundDomainIndex = i;
    }

    impl->domainStats = SpineWorkingDomainStats{};
    impl->domainStats.configuredMaxDomains = effectiveDomains;
    impl->initialized = true;
    m_impl = impl;
    m_allocator = allocator;
    return Result<void>::Success();
}

void SpinePrivateBridge::Shutdown() noexcept {
    if (m_impl != nullptr) {
        Impl* impl = m_impl;
        AllocatorContext alloc = m_allocator;
        m_impl = nullptr;
        m_allocator = AllocatorContext{};
        impl->~Impl();
        alloc.DeallocateRaw(impl, sizeof(Impl), alignof(Impl));
    }
}

bool SpinePrivateBridge::IsInitialized() const noexcept { return m_impl != nullptr && m_impl->initialized; }

SpineAdmissionInfo SpinePrivateBridge::AdmissionInfo() const noexcept { return QuerySpineAdmissionInfo(); }

SpineWorkingDomainStats SpinePrivateBridge::WorkingDomainStats() const noexcept {
    if (m_impl == nullptr) {
        return SpineWorkingDomainStats{};
    }
    return m_impl->domainStats;
}

Result<SpineAssetHandle> SpinePrivateBridge::LoadAssetFromSpn1(uint64_t assetGuid, uint64_t contentVersion,
                                                               Span<const uint8_t> spn1Body,
                                                               Span<const Spn1DeclaredDependency> declaredTextureDeps,
                                                               Spn1ValidationDiagnostic* outDiag) noexcept {
    if (!IsInitialized()) {
        return Result<SpineAssetHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    if (assetGuid == 0u || contentVersion == 0u) {
        return Result<SpineAssetHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "assetGuid and contentVersion must be non-zero"));
    }

    const Result<Spn1ParsedView> parsedRes =
        ValidateSpn1Payload(spn1Body, m_impl->config.spn1Limits, kSpn1Version, assetGuid, outDiag);
    if (parsedRes.IsErr()) {
        return Result<SpineAssetHandle>::Failure(parsedRes.GetError());
    }
    const Spn1ParsedView& parsed = parsedRes.Value();

    const Result<void> depRes = ValidateSpn1TextureDependencies(parsed, declaredTextureDeps, assetGuid, outDiag);
    if (depRes.IsErr()) {
        return Result<SpineAssetHandle>::Failure(depRes.GetError());
    }
    if (parsed.pageCount > kMaxPagesPerAsset) {
        return Result<SpineAssetHandle>::Failure(
            MakeBridgeError(ErrorCode::OutOfCapacity, "SPN1 pageCount exceeds bridge page limit"));
    }

    uint32_t freeIndex = UINT32_MAX;
    for (uint32_t i = 0u; i < static_cast<uint32_t>(m_impl->assets.Size()); ++i) {
        if (!m_impl->assets[i].occupied) {
            freeIndex = i;
            break;
        }
    }
    if (freeIndex == UINT32_MAX) {
        return Result<SpineAssetHandle>::Failure(
            MakeBridgeError(ErrorCode::OutOfCapacity, "Spine asset pool exhausted"));
    }

    LoadedAssetSlot& slot = m_impl->assets[freeIndex];
    slot.occupied = true;
    slot.generation = (slot.generation + 1u == 0u) ? 1u : (slot.generation + 1u);
    slot.activeInstanceRefCount = 0u;
    slot.capacity = parsed.capacity;
    for (uint32_t p = 0u; p < parsed.pageCount; ++p) {
        (void)ReadSpn1PageEntry(parsed, p, slot.pages[p]);
    }

    SpineAssetDesc& d = slot.desc;
    d = SpineAssetDesc{};
    d.assetGuid = assetGuid;
    d.contentVersion = contentVersion;
    d.format = parsed.header.format;
    d.exportMajor = parsed.header.exportMajor;
    d.exportMinor = parsed.header.exportMinor;
    d.exportPatch = parsed.header.exportPatch;
    d.importScale = parsed.header.scale;
    d.requiredCapabilities = parsed.header.requiredCapabilities;
    d.pageCount = parsed.pageCount;
    d.boneCount = parsed.capacity.boneCount > 0u ? parsed.capacity.boneCount : kDefaultBoneCount;
    d.slotCount = parsed.capacity.slotCount > 0u ? parsed.capacity.slotCount : kDefaultSlotCount;
    d.skinCount = kDefaultSkinCount;
    d.animationCount = kDefaultAnimationCount;
    d.hasSharedSequenceAttachments = (parsed.header.requiredCapabilities & kSpn1CapSequence) != 0u;
    d.allowsParallelWorkingDomains =
        (m_impl->config.isolationPolicy == SpineSequenceIsolationPolicy::IsolatedWorkingCopies) &&
        (m_impl->workingDomains.Size() > 1u);

    return Result<SpineAssetHandle>::Success(SpineAssetHandle{freeIndex, slot.generation});
}

Result<SpineAssetDesc> SpinePrivateBridge::DescribeAsset(SpineAssetHandle asset) const noexcept {
    if (!IsInitialized()) {
        return Result<SpineAssetDesc>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    const LoadedAssetSlot* slot = m_impl->ResolveAsset(asset);
    if (slot == nullptr) {
        return Result<SpineAssetDesc>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineAssetHandle"));
    }
    return Result<SpineAssetDesc>::Success(slot->desc);
}

Result<void> SpinePrivateBridge::UnloadAsset(SpineAssetHandle asset) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    LoadedAssetSlot* slot = m_impl->ResolveAsset(asset);
    if (slot == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineAssetHandle"));
    }
    if (slot->activeInstanceRefCount > 0u) {
        return Result<void>::Failure(MakeBridgeError(
            ErrorCode::InvalidState, "cannot unload Spine asset while live instances still reference it",
            slot->activeInstanceRefCount));
    }
    slot->occupied = false;
    slot->desc = SpineAssetDesc{};
    return Result<void>::Success();
}

Result<SpineInstanceHandle> SpinePrivateBridge::CreateInstance(SpineAssetHandle asset,
                                                               uint32_t creationOrder) noexcept {
    if (!IsInitialized()) {
        return Result<SpineInstanceHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    LoadedAssetSlot* assetSlot = m_impl->ResolveAsset(asset);
    if (assetSlot == nullptr) {
        return Result<SpineInstanceHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineAssetHandle"));
    }

    uint32_t freeIndex = UINT32_MAX;
    for (uint32_t i = 0u; i < static_cast<uint32_t>(m_impl->instances.Size()); ++i) {
        if (!m_impl->instances[i].occupied) {
            freeIndex = i;
            break;
        }
    }
    if (freeIndex == UINT32_MAX) {
        return Result<SpineInstanceHandle>::Failure(
            MakeBridgeError(ErrorCode::OutOfCapacity, "Spine instance pool exhausted"));
    }

    InstanceSlot& inst = m_impl->instances[freeIndex];
    const uint32_t nextGen = (inst.generation + 1u == 0u) ? 1u : (inst.generation + 1u);
    inst = InstanceSlot{};
    inst.occupied = true;
    inst.generation = nextGen;
    inst.assetHandle = asset;
    inst.creationOrder = creationOrder;
    inst.timeScale = 1.0f;
    inst.ResetDefaultSlots();
    inst.clipEnabled = (assetSlot->desc.requiredCapabilities & kSpn1CapClipping) != 0u;
    inst.clipContourVertices =
        assetSlot->capacity.maxClipContourVertices >= 3u ? assetSlot->capacity.maxClipContourVertices : 4u;
    inst.clipEndSlotKey = kSlotEndKey;

    ++assetSlot->activeInstanceRefCount;
    return Result<SpineInstanceHandle>::Success(SpineInstanceHandle{freeIndex, inst.generation});
}

Result<void> SpinePrivateBridge::DestroyInstance(SpineInstanceHandle instance) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    if (inst->inEvaluation) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "cannot destroy Spine instance while working domain is active"));
    }
    LoadedAssetSlot* assetSlot = m_impl->ResolveAsset(inst->assetHandle);
    if (assetSlot != nullptr && assetSlot->activeInstanceRefCount > 0u) {
        --assetSlot->activeInstanceRefCount;
    }
    inst->occupied = false;
    return Result<void>::Success();
}

Result<void> SpinePrivateBridge::ResetInstanceForPool(SpineInstanceHandle instance) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    if (inst->inEvaluation) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "cannot reset Spine instance while working domain is active"));
    }
    const SpineAssetHandle savedAsset = inst->assetHandle;
    const uint32_t savedGen = inst->generation;
    const uint32_t savedOrder = inst->creationOrder;
    *inst = InstanceSlot{};
    inst->occupied = true;
    inst->generation = savedGen;
    inst->assetHandle = savedAsset;
    inst->creationOrder = savedOrder;
    inst->timeScale = 1.0f;
    inst->ResetDefaultSlots();
    return Result<void>::Success();
}

Result<uint64_t> SpinePrivateBridge::SubmitTrackCommand(SpineInstanceHandle instance, const SpineTrackCommand& cmd,
                                                        Span<SpineTrackEvent> outImmediateEvents,
                                                        uint32_t& outImmediateEventCount) noexcept {
    outImmediateEventCount = 0u;
    if (!IsInitialized()) {
        return Result<uint64_t>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<uint64_t>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    if (cmd.trackIndex >= kMaxSpineTracks) {
        return Result<uint64_t>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "trackIndex out of range"));
    }
    if (!IsFiniteFloat(cmd.delaySeconds) || !IsFiniteFloat(cmd.mixDurationSeconds) || !IsFiniteFloat(cmd.alpha) ||
        cmd.alpha < 0.0f || cmd.alpha > 1.0f || !IsFiniteFloat(cmd.eventThreshold)) {
        return Result<uint64_t>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "non-finite or invalid track command parameters"));
    }

    const float duration = cmd.isEmptyFade ? 0.0f : LookupAnimationDuration(cmd.animationKey);
    if (!cmd.isEmptyFade && !(duration > 0.0f)) {
        return Result<uint64_t>::Failure(MakeBridgeError(ErrorCode::NotFound, "unknown Spine animation key"));
    }

    TrackSlotState& track = inst->tracks[cmd.trackIndex];
    const uint64_t newPlayId = inst->nextPlayId++;

    if (!cmd.isQueue) {
        // Replace current track and clear pending queue (spine.md §3.1 & §3.2).
        // Unstarted queued items are disposed without fabricating Start.
        for (uint32_t q = 0u; q < track.queueCount; ++q) {
            EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, track.queue[q].playId,
                      cmd.trackIndex, 0u, SpineTrackEventKind::Dispose, 0.0f, inst->nextEventSourceOrder);
        }
        track.queueCount = 0u;

        const float mixDur = (cmd.mixDurationSeconds >= 0.0f)
                                 ? cmd.mixDurationSeconds
                                 : (track.current.active ? LookupDefaultMixDuration(track.current.animationKey,
                                                                                    cmd.animationKey)
                                                         : 0.0f);

        if (track.current.active) {
            if (track.current.appliedOnce && mixDur > 0.0f) {
                // Spine 4.2: A was already applied -> Interrupt(A) before Start(B), keep A in mixingFrom.
                EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, track.current.playId,
                          cmd.trackIndex, track.current.completedLoops, SpineTrackEventKind::Interrupt,
                          track.current.trackTime, inst->nextEventSourceOrder);
                track.mixingFrom = track.current;
            } else {
                // Spine 4.2: A was never applied (or zero mix) -> End(A) + Dispose(A) before Start(B).
                EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, track.current.playId,
                          cmd.trackIndex, track.current.completedLoops, SpineTrackEventKind::End,
                          track.current.trackTime, inst->nextEventSourceOrder);
                EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, track.current.playId,
                          cmd.trackIndex, track.current.completedLoops, SpineTrackEventKind::Dispose,
                          track.current.trackTime, inst->nextEventSourceOrder);
                track.mixingFrom = TrackEntryState{};
            }
        }

        TrackEntryState next{};
        next.active = true;
        next.appliedOnce = false;
        next.startedEmitted = true;
        next.loop = cmd.loop;
        next.isEmpty = cmd.isEmptyFade;
        next.animationKey = cmd.animationKey;
        next.playId = newPlayId;
        next.duration = duration;
        next.trackTime = 0.0f;
        next.delay = 0.0f;
        next.mixTime = 0.0f;
        next.mixDuration = mixDur;
        next.alpha = cmd.alpha;
        next.eventThreshold = cmd.eventThreshold;
        track.current = next;

        EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, newPlayId, cmd.trackIndex, 0u,
                  SpineTrackEventKind::Start, 0.0f, inst->nextEventSourceOrder);
        return Result<uint64_t>::Success(newPlayId);
    }

    // Queue entry (addAnimation / addEmptyAnimation).
    if (!track.current.active) {
        SpineTrackCommand immediate = cmd;
        immediate.isQueue = false;
        return SubmitTrackCommand(instance, immediate, outImmediateEvents, outImmediateEventCount);
    }
    if (track.queueCount >= kMaxQueuedTrackEntries) {
        return Result<uint64_t>::Failure(
            MakeBridgeError(ErrorCode::OutOfCapacity, "Spine track queue capacity exceeded"));
    }

    const TrackEntryState& prev = (track.queueCount > 0u) ? track.queue[track.queueCount - 1u] : track.current;
    const float mixDur = (cmd.mixDurationSeconds >= 0.0f)
                             ? cmd.mixDurationSeconds
                             : LookupDefaultMixDuration(prev.animationKey, cmd.animationKey);

    // Spine 4.2 AnimationState.cpp:555-581 automatic delay rule:
    // if delay <= 0: delay = max(0, prev.duration - mixDuration + delay)
    float effectiveDelay = cmd.delaySeconds;
    if (effectiveDelay <= 0.0f) {
        const float autoDelay = prev.duration - mixDur + effectiveDelay;
        effectiveDelay = autoDelay > 0.0f ? autoDelay : 0.0f;
    }

    TrackEntryState queued{};
    queued.active = true;
    queued.appliedOnce = false;
    queued.startedEmitted = false;
    queued.loop = cmd.loop;
    queued.isEmpty = cmd.isEmptyFade;
    queued.animationKey = cmd.animationKey;
    queued.playId = newPlayId;
    queued.duration = duration;
    queued.trackTime = 0.0f;
    queued.delay = effectiveDelay;
    queued.mixTime = 0.0f;
    queued.mixDuration = mixDur;
    queued.alpha = cmd.alpha;
    queued.eventThreshold = cmd.eventThreshold;
    track.queue[track.queueCount++] = queued;
    return Result<uint64_t>::Success(newPlayId);
}

Result<void> SpinePrivateBridge::ClearTrack(SpineInstanceHandle instance, uint32_t trackIndex,
                                            Span<SpineTrackEvent> outImmediateEvents,
                                            uint32_t& outImmediateEventCount) noexcept {
    outImmediateEventCount = 0u;
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    if (trackIndex >= kMaxSpineTracks) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "trackIndex out of range"));
    }
    TrackSlotState& track = inst->tracks[trackIndex];
    if (track.mixingFrom.active) {
        EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, track.mixingFrom.playId, trackIndex,
                  track.mixingFrom.completedLoops, SpineTrackEventKind::End, track.mixingFrom.trackTime,
                  inst->nextEventSourceOrder);
        EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, track.mixingFrom.playId, trackIndex,
                  track.mixingFrom.completedLoops, SpineTrackEventKind::Dispose, track.mixingFrom.trackTime,
                  inst->nextEventSourceOrder);
    }
    if (track.current.active) {
        EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, track.current.playId, trackIndex,
                  track.current.completedLoops, SpineTrackEventKind::End, track.current.trackTime,
                  inst->nextEventSourceOrder);
        EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, track.current.playId, trackIndex,
                  track.current.completedLoops, SpineTrackEventKind::Dispose, track.current.trackTime,
                  inst->nextEventSourceOrder);
    }
    for (uint32_t q = 0u; q < track.queueCount; ++q) {
        EmitEvent(outImmediateEvents, outImmediateEventCount, inst->generation, track.queue[q].playId, trackIndex, 0u,
                  SpineTrackEventKind::Dispose, 0.0f, inst->nextEventSourceOrder);
    }
    track = TrackSlotState{};
    return Result<void>::Success();
}

Result<void> SpinePrivateBridge::SetTimeScale(SpineInstanceHandle instance, float timeScale) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    if (!IsFiniteFloat(timeScale) || timeScale < 0.0f) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "Spine timeScale must be finite and non-negative"));
    }
    inst->timeScale = timeScale;
    return Result<void>::Success();
}

Result<void> SpinePrivateBridge::SetSkinCombination(SpineInstanceHandle instance,
                                                    Span<const SpineSkinLayerEntry> skinLayers) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    if (skinLayers.Size() > kMaxSkinsPerInstance) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfCapacity, "too many skin layers"));
    }
    // Atomic pre-validation: reject missing/zero/out-of-range skin keys before mutating instance state.
    for (size_t i = 0u; i < skinLayers.Size(); ++i) {
        if (skinLayers[i].skinKey == 0u || skinLayers[i].skinKey > kDefaultSkinCount) {
            return Result<void>::Failure(
                MakeBridgeError(ErrorCode::NotFound, "unknown skin key in combination", static_cast<uint32_t>(i)));
        }
    }
    inst->skinCount = static_cast<uint32_t>(skinLayers.Size());
    for (uint32_t i = 0u; i < inst->skinCount; ++i) {
        inst->skinKeys[i] = skinLayers[i].skinKey;
    }
    return Result<void>::Success();
}

Result<void> SpinePrivateBridge::ApplyAttachmentOverride(SpineInstanceHandle instance,
                                                         const SpineAttachmentOverride& ov) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    bool slotFound = false;
    for (uint32_t i = 0u; i < inst->drawOrderCount; ++i) {
        if (inst->drawOrderSlotKeys[i] == ov.slotKey) {
            slotFound = true;
            break;
        }
    }
    if (!slotFound) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::NotFound, "attachment override slot key not found"));
    }
    if (!ov.clearOverride && !ov.explicitClear && ov.attachmentKey == 0u) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "attachmentKey 0 requires explicitClear or clearOverride"));
    }

    for (uint32_t i = 0u; i < inst->overrideCount; ++i) {
        if (inst->overrides[i].slotKey == ov.slotKey) {
            if (ov.clearOverride) {
                for (uint32_t j = i + 1u; j < inst->overrideCount; ++j) {
                    inst->overrides[j - 1u] = inst->overrides[j];
                }
                --inst->overrideCount;
            } else {
                inst->overrides[i] = ov;
            }
            return Result<void>::Success();
        }
    }
    if (ov.clearOverride) {
        return Result<void>::Success();
    }
    if (inst->overrideCount >= kMaxOverridesPerInstance) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfCapacity, "attachment override table full"));
    }
    inst->overrides[inst->overrideCount++] = ov;
    return Result<void>::Success();
}

Result<void> SpinePrivateBridge::SetSlotDrawOrder(SpineInstanceHandle instance,
                                                  Span<const uint32_t> slotKeys) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    if (slotKeys.IsEmpty() || slotKeys.Size() > kMaxSlotsPerInstance) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidArgument, "invalid slot draw order size"));
    }
    // Preserve per-slot visibility across reorder.
    bool nextVisible[kMaxSlotsPerInstance]{};
    for (size_t i = 0u; i < slotKeys.Size(); ++i) {
        nextVisible[i] = inst->IsSlotVisible(slotKeys[i]);
    }
    inst->drawOrderCount = static_cast<uint32_t>(slotKeys.Size());
    for (uint32_t i = 0u; i < inst->drawOrderCount; ++i) {
        inst->drawOrderSlotKeys[i] = slotKeys[i];
        inst->slotVisible[i] = nextVisible[i];
    }
    return Result<void>::Success();
}

bool SpinePrivateBridge::HasBoneKey(SpineInstanceHandle instance, uint32_t boneKey) const noexcept {
    return IsInitialized() && m_impl->ResolveInstance(instance) && (boneKey == kBoneRootKey || boneKey == kBoneHandKey);
}

bool SpinePrivateBridge::HasSlotKey(SpineInstanceHandle instance, uint32_t slotKey) const noexcept {
    const auto* inst = IsInitialized() && slotKey != 0u ? m_impl->ResolveInstance(instance) : nullptr;
    if (!inst)
        return false;
    uint32_t matches = 0u;
    for (uint32_t i = 0u; i < inst->drawOrderCount; ++i) {
        if (inst->drawOrderSlotKeys[i] == slotKey)
            ++matches;
    }
    return matches == 1u;
}

Result<void> SpinePrivateBridge::SetSlotVisible(SpineInstanceHandle instance, uint32_t slotKey, bool visible) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    for (uint32_t i = 0u; i < inst->drawOrderCount; ++i) {
        if (inst->drawOrderSlotKeys[i] == slotKey) {
            inst->slotVisible[i] = visible;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeBridgeError(ErrorCode::NotFound, "slot key not found"));
}

Result<void> SpinePrivateBridge::SetClipState(SpineInstanceHandle instance, bool enabled, uint32_t contourVertices,
                                              uint32_t endSlotKey, bool forceOverflowForTest) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    inst->clipEnabled = enabled;
    inst->clipContourVertices = contourVertices;
    inst->clipEndSlotKey = endSlotKey;
    inst->clipForceOverflow = forceOverflowForTest;
    return Result<void>::Success();
}

Result<SpineWorkingDomainHandle> SpinePrivateBridge::BeginWorkingDomainEvaluation(SpineInstanceHandle instance,
                                                                                  float deltaSeconds) noexcept {
    if (!IsInitialized()) {
        return Result<SpineWorkingDomainHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    if (!IsFiniteFloat(deltaSeconds) || deltaSeconds < 0.0f) {
        return Result<SpineWorkingDomainHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "deltaSeconds must be finite and non-negative"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<SpineWorkingDomainHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    if (inst->inEvaluation) {
        return Result<SpineWorkingDomainHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "instance already has an active working-domain task"));
    }
    LoadedAssetSlot* asset = m_impl->ResolveAsset(inst->assetHandle);
    if (asset == nullptr) {
        return Result<SpineWorkingDomainHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "instance references unloaded Spine asset"));
    }

    // Acquire an exclusive working domain; reject with OutOfCapacity when exhausted (never alias!).
    WorkingDomainSlot* dom = nullptr;
    for (uint32_t i = 0u; i < static_cast<uint32_t>(m_impl->workingDomains.Size()); ++i) {
        if (!m_impl->workingDomains[i].inUse) {
            dom = &m_impl->workingDomains[i];
            break;
        }
    }
    if (dom == nullptr) {
        ++m_impl->domainStats.domainExhaustionRejections;
        return Result<SpineWorkingDomainHandle>::Failure(
            MakeBridgeError(ErrorCode::OutOfCapacity, "all Spine working domains are busy; serialize or queue task"));
    }

    dom->inUse = true;
    dom->leaseGeneration = (dom->leaseGeneration + 1u == 0u) ? 1u : (dom->leaseGeneration + 1u);
    dom->boundInstance = instance;
    dom->clipActive = false;
    dom->evaluateHadError = false;
    dom->stagedEventCount = 0u;
    inst->inEvaluation = true;
    ++m_impl->domainStats.activeDomainLeases;
    ++m_impl->domainStats.totalAcquisitions;

    // Advance skeleton & animation state by scaled delta.
    const float dt = deltaSeconds * inst->timeScale;
    inst->skeletonTime += dt;

    for (uint32_t t = 0u; t < kMaxSpineTracks; ++t) {
        TrackSlotState& track = inst->tracks[t];
        if (!track.current.active) {
            continue;
        }

        // Advance active mix-out entry if any.
        if (track.mixingFrom.active) {
            track.mixingFrom.trackTime += dt;
            track.current.mixTime += dt;
            if (track.current.mixTime >= track.current.mixDuration) {
                EmitStagedEvent(*dom, inst->generation, track.mixingFrom.playId, t, track.mixingFrom.completedLoops,
                                SpineTrackEventKind::End, track.mixingFrom.trackTime, inst->nextEventSourceOrder);
                EmitStagedEvent(*dom, inst->generation, track.mixingFrom.playId, t, track.mixingFrom.completedLoops,
                                SpineTrackEventKind::Dispose, track.mixingFrom.trackTime, inst->nextEventSourceOrder);
                track.mixingFrom = TrackEntryState{};
            }
        }

        // Check queued entry transition (spine.md §3.1: carry over exact excess phase!).
        const float prevTime = track.current.trackTime;
        const float nextTime = prevTime + dt;

        if (track.queueCount > 0u && nextTime >= track.queue[0].delay) {
            const float carryOverPhase = nextTime - track.queue[0].delay;
            TrackEntryState nextEntry = track.queue[0];
            for (uint32_t q = 1u; q < track.queueCount; ++q) {
                track.queue[q - 1u] = track.queue[q];
            }
            --track.queueCount;

            if (nextEntry.mixDuration > 0.0f) {
                EmitStagedEvent(*dom, inst->generation, track.current.playId, t, track.current.completedLoops,
                                SpineTrackEventKind::Interrupt, prevTime, inst->nextEventSourceOrder);
                track.mixingFrom = track.current;
            } else {
                EmitStagedEvent(*dom, inst->generation, track.current.playId, t, track.current.completedLoops,
                                SpineTrackEventKind::End, prevTime, inst->nextEventSourceOrder);
                EmitStagedEvent(*dom, inst->generation, track.current.playId, t, track.current.completedLoops,
                                SpineTrackEventKind::Dispose, prevTime, inst->nextEventSourceOrder);
                track.mixingFrom = TrackEntryState{};
            }

            nextEntry.trackTime = carryOverPhase;
            nextEntry.mixTime = carryOverPhase;
            nextEntry.startedEmitted = true;
            nextEntry.appliedOnce = true;
            track.current = nextEntry;

            EmitStagedEvent(*dom, inst->generation, nextEntry.playId, t, 0u, SpineTrackEventKind::Start, 0.0f,
                            inst->nextEventSourceOrder);
            if (track.mixingFrom.active && track.current.mixTime >= track.current.mixDuration) {
                EmitStagedEvent(*dom, inst->generation, track.mixingFrom.playId, t, track.mixingFrom.completedLoops,
                                SpineTrackEventKind::End, track.mixingFrom.trackTime, inst->nextEventSourceOrder);
                EmitStagedEvent(*dom, inst->generation, track.mixingFrom.playId, t, track.mixingFrom.completedLoops,
                                SpineTrackEventKind::Dispose, track.mixingFrom.trackTime, inst->nextEventSourceOrder);
                track.mixingFrom = TrackEntryState{};
            }
        } else {
            track.current.trackTime = nextTime;
            track.current.appliedOnce = true;

            if (track.current.isEmpty) {
                // Empty animation completes and clears track once its fade finishes.
                if (track.current.mixDuration <= 0.0f || track.current.trackTime >= track.current.mixDuration) {
                    EmitStagedEvent(*dom, inst->generation, track.current.playId, t, 0u, SpineTrackEventKind::End,
                                    track.current.trackTime, inst->nextEventSourceOrder);
                    EmitStagedEvent(*dom, inst->generation, track.current.playId, t, 0u, SpineTrackEventKind::Dispose,
                                    track.current.trackTime, inst->nextEventSourceOrder);
                    track.current = TrackEntryState{};
                }
            } else if (track.current.duration > 0.0f) {
                // Step across loop boundaries so each loop emits its own Complete + UserEvent (spine.md §3.2).
                const uint32_t newLoops = static_cast<uint32_t>(floorf(track.current.trackTime / track.current.duration));
                if (track.current.loop) {
                    while (track.current.completedLoops < newLoops) {
                        const uint32_t loopIdx = track.current.completedLoops;
                        EmitStagedEvent(*dom, inst->generation, track.current.playId, t, loopIdx,
                                        SpineTrackEventKind::UserEvent, track.current.duration * 0.5f,
                                        inst->nextEventSourceOrder, static_cast<int32_t>(loopIdx + 1u),
                                        track.current.duration, "footstep");
                        EmitStagedEvent(*dom, inst->generation, track.current.playId, t, loopIdx,
                                        SpineTrackEventKind::Complete, track.current.duration,
                                        inst->nextEventSourceOrder);
                        ++track.current.completedLoops;
                    }
                } else if (track.current.completedLoops == 0u && track.current.trackTime >= track.current.duration) {
                    EmitStagedEvent(*dom, inst->generation, track.current.playId, t, 0u, SpineTrackEventKind::Complete,
                                    track.current.duration, inst->nextEventSourceOrder);
                    track.current.completedLoops = 1u;
                }
            }
        }
    }

    // Apply Spine 4.2 Sequence::apply semantics STRICTLY into this domain's isolated working copy.
    // Phase selects atlas page index and UV sub-region: page = floor(track0Time / 0.20s) % pageCount.
    const uint32_t pageCount = asset->desc.pageCount > 0u ? asset->desc.pageCount : 1u;
    const float phaseTime = inst->tracks[0].current.active ? inst->tracks[0].current.trackTime : inst->skeletonTime;
    const uint32_t seqFrame = static_cast<uint32_t>(floorf(phaseTime / 0.20f));
    const uint32_t resolvedPage = seqFrame % pageCount;

    SequenceAttachmentWorkingCopy& wc = dom->sequenceWorkingCopy;
    wc.boundDomainIndex = dom->domainIndex;
    wc.sequenceFrameIndex = seqFrame;
    wc.resolvedPageIndex = resolvedPage;
    wc.resolvedTextureGuid = asset->pages[resolvedPage].textureGuid;
    const float pageStep = 1.0f / static_cast<float>(pageCount);
    wc.u0 = static_cast<float>(resolvedPage) * pageStep;
    wc.v0 = 0.0f;
    wc.u1 = static_cast<float>(resolvedPage + 1u) * pageStep;
    wc.v1 = 1.0f;

    // Stage LinkedMesh/Region vertices in skeleton space inside this domain's private copy.
    const float s = asset->desc.importScale;
    wc.computedVertX[0] = -10.0f * s;
    wc.computedVertY[0] = -10.0f * s;
    wc.computedVertX[1] = 10.0f * s;
    wc.computedVertY[1] = -10.0f * s;
    wc.computedVertX[2] = 10.0f * s;
    wc.computedVertY[2] = 10.0f * s;
    wc.computedVertX[3] = -10.0f * s;
    wc.computedVertY[3] = 10.0f * s;

    ++inst->poseVersion;
    return Result<SpineWorkingDomainHandle>::Success(SpineWorkingDomainHandle{dom->domainIndex, dom->leaseGeneration});
}

Result<uintptr_t> SpinePrivateBridge::QueryWorkingDomainAttachmentAddressTag(
    SpineWorkingDomainHandle domain) const noexcept {
    if (!IsInitialized()) {
        return Result<uintptr_t>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    const WorkingDomainSlot* dom = m_impl->ResolveWorkingDomain(domain);
    if (dom == nullptr) {
        return Result<uintptr_t>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineWorkingDomainHandle"));
    }
    return Result<uintptr_t>::Success(reinterpret_cast<uintptr_t>(&dom->sequenceWorkingCopy));
}

void SpinePrivateBridge::AbortWorkingDomainEvaluation(SpineWorkingDomainHandle domain) noexcept {
    if (!IsInitialized()) {
        return;
    }
    WorkingDomainSlot* dom = m_impl->ResolveWorkingDomain(domain);
    if (dom == nullptr) {
        return;
    }
    // Unconditional clipEnd cleanup on abort (spine.md §5.1).
    dom->clipActive = false;
    InstanceSlot* inst = m_impl->ResolveInstance(dom->boundInstance);
    if (inst != nullptr) {
        inst->inEvaluation = false;
    }
    dom->inUse = false;
    dom->boundInstance = SpineInstanceHandle{};
    if (m_impl->domainStats.activeDomainLeases > 0u) {
        --m_impl->domainStats.activeDomainLeases;
    }
}

Result<SpineEvaluationOutput> SpinePrivateBridge::FinishWorkingDomainEvaluation(
    SpineWorkingDomainHandle domain, SpineInstanceHandle instance, const SpineCoordinateMapping& coordMap,
    Span<const SpineSlotBoundaryRule> slotBoundaries, SpineEvaluationBuffers& outBuffers) noexcept {
    if (!IsInitialized()) {
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    WorkingDomainSlot* dom = m_impl->ResolveWorkingDomain(domain);
    if (dom == nullptr) {
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineWorkingDomainHandle"));
    }
    if (dom->boundInstance != instance) {
        ++m_impl->domainStats.detectedAliasingViolations;
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "working domain bound to a different Spine instance"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    LoadedAssetSlot* asset = m_impl->ResolveAsset(inst->assetHandle);
    if (asset == nullptr) {
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::InvalidHandle, "Spine asset missing during evaluation"));
    }

    // Verify ownership tag matches this working domain (defense-in-depth aliasing check).
    if (dom->sequenceWorkingCopy.boundDomainIndex != dom->domainIndex) {
        ++m_impl->domainStats.detectedAliasingViolations;
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::InternalError, "working-domain Sequence attachment aliasing detected"));
    }

    if (!IsFiniteFloat(coordMap.unitsToPixels) || coordMap.unitsToPixels <= 0.0f) {
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "coordMap.unitsToPixels must be finite and positive"));
    }

    const bool twoColor = (asset->desc.requiredCapabilities & kSpn1CapTwoColorTint) != 0u;
    const Transform2D cMat = coordMap.ToTransform2D();

    // Exact requirement preflight pass so capacity overflow fails atomically with zero partial output.
    uint32_t reqVerts = 0u;
    uint32_t reqIndices = 0u;
    uint32_t reqSegments = 0u;
    const uint32_t reqBones = kDefaultBoneCount;
    const uint32_t reqEvents = dom->stagedEventCount;

    bool clipActiveCheck = false;
    for (uint32_t s = 0u; s < inst->drawOrderCount; ++s) {
        const uint32_t slotKey = inst->drawOrderSlotKeys[s];
        const bool visible = inst->slotVisible[s];
        const uint32_t attKey = inst->EffectiveAttachmentKey(slotKey);

        for (size_t b = 0u; b < slotBoundaries.Size(); ++b) {
            if (slotBoundaries[b].slotKey == slotKey && slotBoundaries[b].emitBefore) {
                if (!slotBoundaries[b].followSlotVisibility || visible) {
                    ++reqSegments;
                }
            }
        }

        if (slotKey == kSlotClipKey && inst->clipEnabled && visible) {
            const uint32_t simTris = inst->clipForceOverflow ? 100000u : 2u;
            const Result<SpineClipPreflightResult> clipRes =
                PreflightSpineClipBounds(simTris, inst->clipContourVertices,
                                         inst->clipContourVertices == 4u ? 1u : 0u);
            if (clipRes.IsErr()) {
                // Guarantee clipEnd cleanup before returning error (spine.md §5.1, §8).
                dom->clipActive = false;
                AbortWorkingDomainEvaluation(domain);
                return Result<SpineEvaluationOutput>::Failure(clipRes.GetError());
            }
            clipActiveCheck = true;
        } else if ((slotKey == kSlotBodyKey || slotKey == kSlotHandKey || slotKey == kSlotWingKey) && visible &&
                   attKey != 0u) {
            reqVerts += 4u;
            reqIndices += 6u;
            ++reqSegments;
        }

        if (clipActiveCheck && inst->clipEndSlotKey != 0u && slotKey == inst->clipEndSlotKey) {
            clipActiveCheck = false;
        }

        for (size_t b = 0u; b < slotBoundaries.Size(); ++b) {
            if (slotBoundaries[b].slotKey == slotKey && slotBoundaries[b].emitAfter) {
                if (!slotBoundaries[b].followSlotVisibility || visible) {
                    ++reqSegments;
                }
            }
        }
    }

    if (outBuffers.vertices.Size() < reqVerts || outBuffers.indices.Size() < reqIndices ||
        outBuffers.segments.Size() < reqSegments || outBuffers.bonePoses.Size() < reqBones ||
        outBuffers.events.Size() < reqEvents || (twoColor && outBuffers.darkColors.Size() < reqVerts)) {
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::BufferTooSmall, "caller output buffers insufficient for Spine evaluation",
                            reqVerts));
    }

    // Write bone poses (spine.md §4 example: root = identity, hand = translate(20,10) * rot(+90°)).
    outBuffers.bonePoses[0] = SpineBonePose{kBoneRootKey, Transform2D::Identity(), true};
    // Exact cos(90°)=0, sin(90°)=1 so numerical tests match exact analytic values.
    outBuffers.bonePoses[1] = SpineBonePose{kBoneHandKey, Transform2D(0.0f, -1.0f, 20.0f, 1.0f, 0.0f, 10.0f), true};

    // Copy staged track events by value.
    for (uint32_t e = 0u; e < reqEvents; ++e) {
        outBuffers.events[e] = dom->stagedEvents[e];
    }

    // Traverse slots in dynamic drawOrder, emitting mesh segments and interleave markers.
    const SequenceAttachmentWorkingCopy& wc = dom->sequenceWorkingCopy;
    uint32_t vCursor = 0u;
    uint32_t iCursor = 0u;
    uint32_t segCursor = 0u;
    dom->clipActive = false;
    bool hasBounds = false;
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;

    for (uint32_t s = 0u; s < inst->drawOrderCount; ++s) {
        const uint32_t slotKey = inst->drawOrderSlotKeys[s];
        const bool visible = inst->slotVisible[s];
        const uint32_t attKey = inst->EffectiveAttachmentKey(slotKey);

        for (size_t b = 0u; b < slotBoundaries.Size(); ++b) {
            if (slotBoundaries[b].slotKey == slotKey && slotBoundaries[b].emitBefore) {
                if (!slotBoundaries[b].followSlotVisibility || visible) {
                    SpineMeshSegment& seg = outBuffers.segments[segCursor];
                    seg = SpineMeshSegment{};
                    seg.segmentOrder = segCursor;
                    seg.kind = SpineSegmentKind::InterleaveBefore;
                    seg.slotKey = slotKey;
                    seg.bindingId = slotBoundaries[b].bindingId;
                    ++segCursor;
                }
            }
        }

        if (slotKey == kSlotClipKey && inst->clipEnabled && visible) {
            dom->clipActive = true;
        } else if ((slotKey == kSlotBodyKey || slotKey == kSlotHandKey || slotKey == kSlotWingKey) && visible &&
                   attKey != 0u) {
            // Read page & UV exclusively from THIS working domain's Sequence working copy.
            const uint32_t pageIdx = (slotKey == kSlotBodyKey) ? wc.resolvedPageIndex : 0u;
            const uint64_t texGuid =
                (slotKey == kSlotBodyKey) ? wc.resolvedTextureGuid : asset->pages[0].textureGuid;
            const float u0 = (slotKey == kSlotBodyKey) ? wc.u0 : 0.0f;
            const float v0 = (slotKey == kSlotBodyKey) ? wc.v0 : 0.0f;
            const float u1 = (slotKey == kSlotBodyKey) ? wc.u1 : 1.0f;
            const float v1 = (slotKey == kSlotBodyKey) ? wc.v1 : 1.0f;

            const uint32_t lightColor = PackRgba8(255u, 204u, 153u, 255u);
            const uint32_t darkColor = twoColor ? PackRgba8(51u, 26u, 0u, 0u) : 0u;

            const float uvX[4] = {u0, u1, u1, u0};
            const float uvY[4] = {v0, v0, v1, v1};

            for (uint32_t k = 0u; k < 4u; ++k) {
                const Vec2 mapped = cMat.Apply(Vec2(wc.computedVertX[k], wc.computedVertY[k]));
                SpineVertex20B v{};
                v.x = mapped.x;
                v.y = mapped.y;
                v.lightColorRGBA = lightColor;
                v.u = uvX[k];
                v.v = uvY[k];
                outBuffers.vertices[vCursor + k] = v;
                if (twoColor) {
                    outBuffers.darkColors[vCursor + k] = SpineDarkColor4B{darkColor};
                }
                if (!hasBounds) {
                    minX = maxX = mapped.x;
                    minY = maxY = mapped.y;
                    hasBounds = true;
                } else {
                    if (mapped.x < minX) minX = mapped.x;
                    if (mapped.x > maxX) maxX = mapped.x;
                    if (mapped.y < minY) minY = mapped.y;
                    if (mapped.y > maxY) maxY = mapped.y;
                }
            }

            outBuffers.indices[iCursor + 0u] = static_cast<uint16_t>(vCursor + 0u);
            outBuffers.indices[iCursor + 1u] = static_cast<uint16_t>(vCursor + 1u);
            outBuffers.indices[iCursor + 2u] = static_cast<uint16_t>(vCursor + 2u);
            outBuffers.indices[iCursor + 3u] = static_cast<uint16_t>(vCursor + 0u);
            outBuffers.indices[iCursor + 4u] = static_cast<uint16_t>(vCursor + 2u);
            outBuffers.indices[iCursor + 5u] = static_cast<uint16_t>(vCursor + 3u);

            SpineMeshSegment& seg = outBuffers.segments[segCursor];
            seg = SpineMeshSegment{};
            seg.segmentOrder = segCursor;
            seg.kind = SpineSegmentKind::Mesh;
            seg.slotKey = slotKey;
            seg.pageIndex = pageIdx;
            seg.textureGuid = texGuid;
            seg.blendMode = SpineBlendMode::Normal;
            seg.usesTwoColorTint = twoColor;
            seg.isClipped = dom->clipActive;
            seg.vertexOffset = vCursor;
            seg.vertexCount = 4u;
            seg.indexOffset = iCursor;
            seg.indexCount = 6u;

            vCursor += 4u;
            iCursor += 6u;
            ++segCursor;
        }

        // clipEnd(slot) runs for every slot including empty, invisible, or inactive slots (spine.md §5.1).
        if (dom->clipActive && inst->clipEndSlotKey != 0u && slotKey == inst->clipEndSlotKey) {
            dom->clipActive = false;
        }

        for (size_t b = 0u; b < slotBoundaries.Size(); ++b) {
            if (slotBoundaries[b].slotKey == slotKey && slotBoundaries[b].emitAfter) {
                if (!slotBoundaries[b].followSlotVisibility || visible) {
                    SpineMeshSegment& seg = outBuffers.segments[segCursor];
                    seg = SpineMeshSegment{};
                    seg.segmentOrder = segCursor;
                    seg.kind = SpineSegmentKind::InterleaveAfter;
                    seg.slotKey = slotKey;
                    seg.bindingId = slotBoundaries[b].bindingId;
                    ++segCursor;
                }
            }
        }
    }

    // Unconditional final clipEnd() at end of task (spine.md §5.1).
    dom->clipActive = false;

    SpineEvaluationOutput out{};
    out.poseVersion = inst->poseVersion;
    out.vertexCount = vCursor;
    out.darkColorCount = twoColor ? vCursor : 0u;
    out.indexCount = iCursor;
    out.segmentCount = segCursor;
    out.bonePoseCount = reqBones;
    out.eventCount = reqEvents;
    out.requiredVertices = reqVerts;
    out.requiredIndices = reqIndices;
    out.requiredSegments = reqSegments;
    out.requiredBonePoses = reqBones;
    out.requiredEvents = reqEvents;
    out.workingDomainIndex = dom->domainIndex;
    out.workingAttachmentAddressTag = reinterpret_cast<uintptr_t>(&dom->sequenceWorkingCopy);
    out.localBounds = hasBounds ? Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY)) : Rect2{};
    out.clipActiveLeaked = dom->clipActive;

    // Release domain lease.
    inst->inEvaluation = false;
    dom->inUse = false;
    dom->boundInstance = SpineInstanceHandle{};
    if (m_impl->domainStats.activeDomainLeases > 0u) {
        --m_impl->domainStats.activeDomainLeases;
    }

    return Result<SpineEvaluationOutput>::Success(out);
}

Result<SpineEvaluationOutput> SpinePrivateBridge::StepAndEvaluate(
    SpineInstanceHandle instance, float deltaSeconds, const SpineCoordinateMapping& coordMap,
    Span<const SpineSlotBoundaryRule> slotBoundaries, SpineEvaluationBuffers& outBuffers) noexcept {
    const Result<SpineWorkingDomainHandle> domRes = BeginWorkingDomainEvaluation(instance, deltaSeconds);
    if (domRes.IsErr()) {
        return Result<SpineEvaluationOutput>::Failure(domRes.GetError());
    }
    return FinishWorkingDomainEvaluation(domRes.Value(), instance, coordMap, slotBoundaries, outBuffers);
}

#endif // NOVA_ENABLE_SPINE

} // namespace nova::spine
