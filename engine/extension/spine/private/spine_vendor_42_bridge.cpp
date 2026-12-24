#include "../spine_private_bridge.hpp"
#include "spine_vendor_42_admission.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <atomic>
#include <new>

#include "memory/capacity.hpp"
#include "sequence/array.hpp"
#include "sequence/fixed_array.hpp"

// Official Esoteric Software spine-cpp 4.2 headers — strictly PRIVATE to this translation unit!
// Never exposed in any public or engine header (ADR-0012, docs/third-party.md §2).
#include <spine/spine.h>

namespace spine {

namespace {

class NovaSpineExtension final : public DefaultSpineExtension {
public:
    NovaSpineExtension() = default;
    ~NovaSpineExtension() override = default;

protected:
    void* _alloc(size_t size, const char* file, int line) override {
        void* ptr = DefaultSpineExtension::_alloc(size, file, line);
        if (ptr != nullptr) {
            m_liveAllocs.fetch_add(1u, std::memory_order_relaxed);
        }
        return ptr;
    }

    void* _calloc(size_t size, const char* file, int line) override {
        void* ptr = DefaultSpineExtension::_calloc(size, file, line);
        if (ptr != nullptr) {
            m_liveAllocs.fetch_add(1u, std::memory_order_relaxed);
        }
        return ptr;
    }

    void* _realloc(void* ptr, size_t size, const char* file, int line) override {
        void* next = DefaultSpineExtension::_realloc(ptr, size, file, line);
        if (ptr == nullptr && next != nullptr) {
            m_liveAllocs.fetch_add(1u, std::memory_order_relaxed);
        }
        return next;
    }

    void _free(void* mem, const char* file, int line) override {
        if (mem != nullptr) {
            m_liveAllocs.fetch_sub(1u, std::memory_order_relaxed);
        }
        DefaultSpineExtension::_free(mem, file, line);
    }

    // Nova feeds memory views strictly via AssetManager; vendor runtime must never open files from disk.
    char* _readFile(const String& /*path*/, int* length) override {
        if (length != nullptr) {
            *length = 0;
        }
        return nullptr;
    }

private:
    std::atomic<int64_t> m_liveAllocs{0};
};

} // namespace

SpineExtension* getDefaultExtension() {
    static NovaSpineExtension s_extension;
    return &s_extension;
}

} // namespace spine

namespace nova::spine {

#if NOVA_ENABLE_SPINE && NOVA_SPINE_VENDOR_RUNTIME

namespace {

inline constexpr uint32_t kMaxPagesPerAsset = 16u;
inline constexpr uint32_t kMaxSkinsPerInstance = 8u;
inline constexpr uint32_t kMaxOverridesPerInstance = 16u;
inline constexpr uint32_t kMaxSlotsPerInstance = 64u;
inline constexpr uint32_t kMaxTrackPlayMappings = 64u;
inline constexpr uint32_t kMaxWorkingDomainsHard = 16u;
inline constexpr uint32_t kMaxStagedEventsPerStep = 256u;
inline constexpr uint32_t kMaxStagedVerticesPerSlot = 2048u;

inline constexpr uint32_t kBoneRootKey = 1u;
inline constexpr uint32_t kBoneHandKey = 2u;
inline constexpr uint32_t kSlotClipKey = 10u;
inline constexpr uint32_t kSlotBodyKey = 20u;
inline constexpr uint32_t kSlotHandKey = 30u;
inline constexpr uint32_t kSlotEndKey = 40u;
inline constexpr uint32_t kSlotWingKey = 50u;

[[nodiscard]] inline Error MakeBridgeError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView::FromBytes("Spine.Vendor42", 14), StringView(msg), pos};
}

[[nodiscard]] inline uint8_t FloatToUnorm8(float v) noexcept {
    float c = v;
    if (!(c > 0.0f)) {
        c = 0.0f;
    } else if (c > 1.0f) {
        c = 1.0f;
    }
    const float scaled = c * 255.0f + 0.5f;
    return scaled >= 255.0f ? 255u : static_cast<uint8_t>(scaled);
}

[[nodiscard]] constexpr uint32_t PackRgba8(uint8_t r, uint8_t g, uint8_t b, uint8_t a) noexcept {
    return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8u) | (static_cast<uint32_t>(b) << 16u) |
           (static_cast<uint32_t>(a) << 24u);
}

[[nodiscard]] inline SpineBlendMode MapVendorBlendMode(::spine::BlendMode mode) noexcept {
    switch (mode) {
        case ::spine::BlendMode_Additive: return SpineBlendMode::Additive;
        case ::spine::BlendMode_Multiply: return SpineBlendMode::Multiply;
        case ::spine::BlendMode_Screen: return SpineBlendMode::Screen;
        case ::spine::BlendMode_Normal:
        default: return SpineBlendMode::Normal;
    }
}

[[nodiscard]] inline uint32_t MapBoneKey(::spine::BoneData& bone, uint32_t boneIndex) noexcept {
    const char* name = bone.getName().buffer();
    if (name != nullptr) {
        if (strcmp(name, "root") == 0) {
            return kBoneRootKey;
        }
        if (strcmp(name, "hand") == 0) {
            return kBoneHandKey;
        }
    }
    return boneIndex + 1u;
}

[[nodiscard]] inline uint32_t MapSlotKey(::spine::SlotData& slot, uint32_t slotIndex) noexcept {
    const char* name = slot.getName().buffer();
    if (name != nullptr) {
        if (strcmp(name, "clip") == 0) {
            return kSlotClipKey;
        }
        if (strcmp(name, "body") == 0) {
            return kSlotBodyKey;
        }
        if (strcmp(name, "hand") == 0) {
            return kSlotHandKey;
        }
        if (strcmp(name, "end") == 0) {
            return kSlotEndKey;
        }
        if (strcmp(name, "wing") == 0) {
            return kSlotWingKey;
        }
    }
    return slotIndex + 1u;
}

[[nodiscard]] inline ::spine::Animation* ResolveAnimation(::spine::SkeletonData* data, uint32_t animKey) noexcept {
    if (data == nullptr || animKey == 0u) {
        return nullptr;
    }
    const char* canonicalName = nullptr;
    switch (animKey) {
        case 1u: canonicalName = "attack"; break;
        case 2u: canonicalName = "idle"; break;
        case 3u: canonicalName = "run"; break;
        case 4u: canonicalName = "sequence_cycle"; break;
        default: break;
    }
    if (canonicalName != nullptr) {
        ::spine::Animation* byName = data->findAnimation(canonicalName);
        if (byName != nullptr) {
            return byName;
        }
    }
    ::spine::Vector<::spine::Animation*>& anims = data->getAnimations();
    if (animKey - 1u < anims.size()) {
        return anims[animKey - 1u];
    }
    return nullptr;
}

[[nodiscard]] inline ::spine::Skin* ResolveSkin(::spine::SkeletonData* data, uint32_t skinKey) noexcept {
    if (data == nullptr || skinKey == 0u) {
        return nullptr;
    }
    const char* canonicalName = nullptr;
    switch (skinKey) {
        case 1u: canonicalName = "base"; break;
        case 2u: canonicalName = "armor.red"; break;
        case 3u: canonicalName = "weapon.iron"; break;
        case 4u: canonicalName = "default"; break;
        default: break;
    }
    if (canonicalName != nullptr) {
        ::spine::Skin* byName = data->findSkin(canonicalName);
        if (byName != nullptr) {
            return byName;
        }
    }
    ::spine::Vector<::spine::Skin*>& skins = data->getSkins();
    if (skinKey - 1u < skins.size()) {
        return skins[skinKey - 1u];
    }
    return nullptr;
}

// Memory-only Spine TextureLoader: maps atlas pages to 1-based page indices without opening files or GPU objects.
class NovaMemoryTextureLoader final : public ::spine::TextureLoader {
public:
    void load(::spine::AtlasPage& page, const ::spine::String& /*path*/) override {
        ++m_loadedPageCount;
        page.texture = reinterpret_cast<void*>(static_cast<uintptr_t>(m_loadedPageCount));
    }

    void unload(void* /*texture*/) override {}

    void Reset() noexcept { m_loadedPageCount = 0u; }

    [[nodiscard]] uint32_t LoadedPageCount() const noexcept { return m_loadedPageCount; }

private:
    uint32_t m_loadedPageCount = 0u;
};

// Independent per-working-domain Atlas + SkeletonData + AnimationStateData copy.
// Guarantees ZERO shared mutable RegionAttachment/MeshAttachment/Sequence state across concurrent domains.
struct VendorDomainAssetCopy {
    NovaMemoryTextureLoader textureLoader{};
    ::spine::Atlas* atlas = nullptr;
    ::spine::SkeletonData* skeletonData = nullptr;
    ::spine::AnimationStateData* animStateData = nullptr;

    void Destroy() noexcept {
        delete animStateData;
        animStateData = nullptr;
        delete skeletonData;
        skeletonData = nullptr;
        delete atlas;
        atlas = nullptr;
        textureLoader.Reset();
    }
};

[[nodiscard]] bool HasAnySequenceAttachment(::spine::SkeletonData* skelData) noexcept {
    if (skelData == nullptr) {
        return false;
    }
    ::spine::Vector<::spine::Skin*>& skins = skelData->getSkins();
    for (size_t s = 0u; s < skins.size(); ++s) {
        ::spine::Skin* skin = skins[s];
        if (skin == nullptr) {
            continue;
        }
        ::spine::Skin::AttachmentMap::Entries entries = skin->getAttachments();
        while (entries.hasNext()) {
            ::spine::Skin::AttachmentMap::Entry& entry = entries.next();
            ::spine::Attachment* att = entry._attachment;
            if (att == nullptr) {
                continue;
            }
            if (att->getRTTI().isExactly(::spine::RegionAttachment::rtti)) {
                if (static_cast<::spine::RegionAttachment*>(att)->getSequence() != nullptr) {
                    return true;
                }
            } else if (att->getRTTI().isExactly(::spine::MeshAttachment::rtti)) {
                if (static_cast<::spine::MeshAttachment*>(att)->getSequence() != nullptr) {
                    return true;
                }
            }
        }
    }
    return false;
}

// Finds the domain-private attachment matching (slotIndex, attachmentName) inside a domain's isolated SkeletonData.
[[nodiscard]] ::spine::Attachment* FindDomainIsolatedAttachment(
    const VendorDomainAssetCopy& domainCopy, size_t slotIndex, const ::spine::String& attachmentName,
    Span<const uint32_t> activeSkinKeys) noexcept {
    if (domainCopy.skeletonData == nullptr) {
        return nullptr;
    }
    // Search active skin layers in reverse (higher layer overrides lower), then default skin, then all skins.
    for (size_t i = activeSkinKeys.Size(); i > 0u; --i) {
        ::spine::Skin* skin = ResolveSkin(domainCopy.skeletonData, activeSkinKeys[i - 1u]);
        if (skin != nullptr) {
            ::spine::Attachment* att = skin->getAttachment(slotIndex, attachmentName);
            if (att != nullptr) {
                return att;
            }
        }
    }
    ::spine::Skin* defSkin = domainCopy.skeletonData->getDefaultSkin();
    if (defSkin != nullptr) {
        ::spine::Attachment* att = defSkin->getAttachment(slotIndex, attachmentName);
        if (att != nullptr) {
            return att;
        }
    }
    ::spine::Vector<::spine::Skin*>& skins = domainCopy.skeletonData->getSkins();
    for (size_t s = 0u; s < skins.size(); ++s) {
        if (skins[s] != nullptr) {
            ::spine::Attachment* att = skins[s]->getAttachment(slotIndex, attachmentName);
            if (att != nullptr) {
                return att;
            }
        }
    }
    return nullptr;
}

struct PlayIdBinding {
    bool inUse = false;
    ::spine::TrackEntry* entry = nullptr;
    uint64_t playId = 0u;
    uint32_t completedLoops = 0u;
};

struct InstanceSlot;

class NovaAnimListener final : public ::spine::AnimationStateListenerObject {
public:
    InstanceSlot* owner = nullptr;
    Span<SpineTrackEvent> activeSink{};
    uint32_t* activeSinkCount = nullptr;
    uint32_t* activeOverflowCount = nullptr;
    uint64_t pendingStartPlayId = 0u;

    void callback(::spine::AnimationState* state, ::spine::EventType type, ::spine::TrackEntry* entry,
                  ::spine::Event* event) override;
};

struct StagedSlotGeometry {
    bool valid = false;
    bool isClipping = false;
    uint32_t slotIndex = 0u;
    uint32_t slotKey = 0u;
    ::spine::Attachment* domainAttachment = nullptr; // lives strictly inside domainCopies[domainIndex]
    uint32_t vertexCount = 0u;
    uint32_t indexCount = 0u;
    float worldVertices[kMaxStagedVerticesPerSlot * 2u]{};
};

struct WorkingDomainSlot {
    bool inUse = false;
    uint32_t domainIndex = 0u;
    uint32_t leaseGeneration = 0u;
    SpineInstanceHandle boundInstance{};
    ::spine::SkeletonClipping clipper{};
    uint32_t stagedEventCount = 0u;
    uint32_t stagedEventOverflowCount = 0u;
    SpineTrackEvent stagedEvents[kMaxStagedEventsPerStep]{};
    uint32_t stagedSlotCount = 0u;
    StagedSlotGeometry stagedSlots[kMaxSlotsPerInstance]{};
    uintptr_t primarySequenceAttachmentTag = 0u;
};

struct LoadedAssetSlot {
    bool occupied = false;
    uint32_t generation = 0u;
    uint32_t activeInstanceRefCount = 0u;
    SpineAssetDesc desc{};
    Spn1PageEntry pages[kMaxPagesPerAsset]{};
    Spn1CapacityTable capacity{};
    VendorDomainAssetCopy canonicalCopy{};
    uint32_t domainCopyCount = 0u;
    VendorDomainAssetCopy domainCopies[kMaxWorkingDomainsHard]{};

    void ReleaseVendorData() noexcept {
        for (uint32_t i = 0u; i < domainCopyCount; ++i) {
            domainCopies[i].Destroy();
        }
        domainCopyCount = 0u;
        canonicalCopy.Destroy();
    }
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
    bool inEvaluation = false;

    ::spine::Skeleton* skeleton = nullptr;
    ::spine::AnimationState* animState = nullptr;
    ::spine::Skin* combinedSkin = nullptr;
    NovaAnimListener listener{};
    PlayIdBinding playBindings[kMaxTrackPlayMappings]{};

    uint32_t skinCount = 0u;
    uint32_t skinKeys[kMaxSkinsPerInstance]{};
    uint32_t overrideCount = 0u;
    SpineAttachmentOverride overrides[kMaxOverridesPerInstance]{};

    bool hasDrawOrderOverride = false;
    uint32_t drawOrderCount = 0u;
    uint32_t drawOrderSlotKeys[kMaxSlotsPerInstance]{};
    bool slotVisibleBySlotIndex[kMaxSlotsPerInstance]{};

    bool hasClipOverride = false;
    bool clipEnabled = false;
    uint32_t clipContourVertices = 4u;
    uint32_t clipEndSlotKey = kSlotEndKey;
    bool clipForceOverflow = false;

    void ReleaseVendorObjects() noexcept {
        if (animState != nullptr) {
            animState->setListener(static_cast<::spine::AnimationStateListenerObject*>(nullptr));
            delete animState;
            animState = nullptr;
        }
        delete skeleton;
        skeleton = nullptr;
        delete combinedSkin;
        combinedSkin = nullptr;
        for (uint32_t i = 0u; i < kMaxTrackPlayMappings; ++i) {
            playBindings[i] = PlayIdBinding{};
        }
    }

    [[nodiscard]] PlayIdBinding* FindOrBindPlayId(::spine::TrackEntry* entry, uint64_t assignPlayId) noexcept {
        if (entry == nullptr) {
            return nullptr;
        }
        for (uint32_t i = 0u; i < kMaxTrackPlayMappings; ++i) {
            if (playBindings[i].inUse && playBindings[i].entry == entry) {
                return &playBindings[i];
            }
        }
        if (assignPlayId == 0u) {
            return nullptr;
        }
        for (uint32_t i = 0u; i < kMaxTrackPlayMappings; ++i) {
            if (!playBindings[i].inUse) {
                playBindings[i].inUse = true;
                playBindings[i].entry = entry;
                playBindings[i].playId = assignPlayId;
                playBindings[i].completedLoops = 0u;
                return &playBindings[i];
            }
        }
        return nullptr;
    }

    void UnbindPlayId(::spine::TrackEntry* entry) noexcept {
        for (uint32_t i = 0u; i < kMaxTrackPlayMappings; ++i) {
            if (playBindings[i].inUse && playBindings[i].entry == entry) {
                playBindings[i] = PlayIdBinding{};
                return;
            }
        }
    }

    [[nodiscard]] int FindSlotIndexByKey(uint32_t slotKey) const noexcept {
        if (skeleton == nullptr) {
            return -1;
        }
        ::spine::Vector<::spine::Slot*>& slots = skeleton->getSlots();
        for (size_t i = 0u; i < slots.size(); ++i) {
            if (MapSlotKey(slots[i]->getData(), static_cast<uint32_t>(i)) == slotKey) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void ApplyPersistentOverridesToSkeleton() noexcept {
        if (skeleton == nullptr) {
            return;
        }
        ::spine::Vector<::spine::Slot*>& slots = skeleton->getSlots();
        for (uint32_t i = 0u; i < overrideCount; ++i) {
            const SpineAttachmentOverride& ov = overrides[i];
            const int slotIdx = FindSlotIndexByKey(ov.slotKey);
            if (slotIdx < 0 || static_cast<size_t>(slotIdx) >= slots.size()) {
                continue;
            }
            ::spine::Slot* slot = slots[static_cast<size_t>(slotIdx)];
            if (ov.explicitClear) {
                slot->setAttachment(nullptr);
            } else if (!ov.clearOverride && ov.attachmentKey != 0u) {
                // Support canonical override names or index lookup within skin.
                ::spine::Attachment* resolved = nullptr;
                if (ov.slotKey == kSlotHandKey) {
                    resolved = skeleton->getAttachment(slotIdx, "blade_gold");
                    if (resolved == nullptr) {
                        resolved = skeleton->getAttachment(slotIdx, "hand_att");
                    }
                }
                if (resolved != nullptr) {
                    slot->setAttachment(resolved);
                }
            }
        }
        if (hasDrawOrderOverride && drawOrderCount > 0u) {
            ::spine::Vector<::spine::Slot*>& drawOrder = skeleton->getDrawOrder();
            drawOrder.clear();
            for (uint32_t i = 0u; i < drawOrderCount; ++i) {
                const int slotIdx = FindSlotIndexByKey(drawOrderSlotKeys[i]);
                if (slotIdx >= 0 && static_cast<size_t>(slotIdx) < slots.size()) {
                    drawOrder.add(slots[static_cast<size_t>(slotIdx)]);
                }
            }
        }
    }
};

void NovaAnimListener::callback(::spine::AnimationState* /*state*/, ::spine::EventType type,
                                ::spine::TrackEntry* entry, ::spine::Event* event) {
    if (owner == nullptr) {
        return;
    }
    PlayIdBinding* binding = owner->FindOrBindPlayId(entry, 0u);
    if (binding == nullptr && type == ::spine::EventType_Start && pendingStartPlayId != 0u) {
        binding = owner->FindOrBindPlayId(entry, pendingStartPlayId);
        pendingStartPlayId = 0u;
    }
    const uint64_t playId = binding != nullptr ? binding->playId : 0u;
    const uint32_t loopIdx = binding != nullptr ? binding->completedLoops : 0u;

    if (activeSinkCount != nullptr) {
        if (*activeSinkCount < activeSink.Size()) {
            SpineTrackEvent& out = activeSink[(*activeSinkCount)++];
            out = SpineTrackEvent{};
            out.instanceGeneration = owner->generation;
            out.playId = playId;
            out.trackIndex = entry != nullptr ? static_cast<uint32_t>(entry->getTrackIndex()) : 0u;
            out.loopIndex = loopIdx;
            out.localTime = entry != nullptr ? entry->getTrackTime() : 0.0f;
            out.sourceOrder = owner->nextEventSourceOrder++;

            switch (type) {
                case ::spine::EventType_Start: out.kind = SpineTrackEventKind::Start; break;
                case ::spine::EventType_Interrupt: out.kind = SpineTrackEventKind::Interrupt; break;
                case ::spine::EventType_End: out.kind = SpineTrackEventKind::End; break;
                case ::spine::EventType_Complete: out.kind = SpineTrackEventKind::Complete; break;
                case ::spine::EventType_Dispose: out.kind = SpineTrackEventKind::Dispose; break;
                case ::spine::EventType_Event:
                    out.kind = SpineTrackEventKind::UserEvent;
                    if (event != nullptr) {
                        out.localTime = event->getTime();
                        out.intValue = event->getIntValue();
                        out.floatValue = event->getFloatValue();
                        const auto& name = event->getData().getName();
                        const auto& value = event->getStringValue();
                        out.AssignText(StringView(name.buffer(), name.length()),
                                       StringView(value.buffer(), value.length()));
                    }
                    break;
            }
        } else {
            ++owner->nextEventSourceOrder;
            if (activeOverflowCount != nullptr) {
                ++(*activeOverflowCount);
            }
        }
    }

    if (type == ::spine::EventType_Complete && binding != nullptr) {
        ++binding->completedLoops;
    } else if (type == ::spine::EventType_Dispose) {
        owner->UnbindPlayId(entry);
    }
}

// Strict bounded JSON preflight before calling official spine::SkeletonJson::readSkeletonData().
// Official spine-cpp 4.2 SkeletonJson dereferences Json::getItem(root, "bones")->_size and
// slot/bone strings without nullptr guards; pre-validating here prevents crashes on malformed JSON.
struct SpineJsonPreflight {
    const char* p = nullptr;
    const char* end = nullptr;
    static constexpr uint32_t kMaxDepth = 64u;

    void SkipWs() noexcept {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
            ++p;
        }
    }

    [[nodiscard]] static bool StrEq(const char* s, size_t len, const char* lit) noexcept {
        const size_t litLen = strlen(lit);
        return len == litLen && (len == 0u || memcmp(s, lit, len) == 0);
    }

    [[nodiscard]] bool ParseString(const char*& outStart, size_t& outLen) noexcept {
        if (p >= end || *p != '"') {
            return false;
        }
        ++p;
        outStart = p;
        while (p < end) {
            const unsigned char c = static_cast<unsigned char>(*p);
            if (c == '"') {
                outLen = static_cast<size_t>(p - outStart);
                ++p;
                return true;
            }
            if (c < 0x20u) {
                return false;
            }
            if (c == '\\') {
                ++p;
                if (p >= end) {
                    return false;
                }
                const char esc = *p++;
                switch (esc) {
                    case '"':
                    case '\\':
                    case '/':
                    case 'b':
                    case 'f':
                    case 'n':
                    case 'r':
                    case 't':
                        break;
                    case 'u':
                        for (int k = 0; k < 4; ++k) {
                            if (p >= end) {
                                return false;
                            }
                            const char h = *p++;
                            const bool hex = (h >= '0' && h <= '9') || (h >= 'a' && h <= 'f') ||
                                             (h >= 'A' && h <= 'F');
                            if (!hex) {
                                return false;
                            }
                        }
                        break;
                    default:
                        return false;
                }
            } else {
                ++p;
            }
        }
        return false;
    }

    [[nodiscard]] bool ParseNumber() noexcept {
        if (p >= end) {
            return false;
        }
        if (*p == '-') {
            ++p;
        }
        if (p >= end) {
            return false;
        }
        if (*p == '0') {
            ++p;
        } else if (*p >= '1' && *p <= '9') {
            while (p < end && *p >= '0' && *p <= '9') {
                ++p;
            }
        } else {
            return false;
        }
        if (p < end && *p == '.') {
            ++p;
            if (p >= end || *p < '0' || *p > '9') {
                return false;
            }
            while (p < end && *p >= '0' && *p <= '9') {
                ++p;
            }
        }
        if (p < end && (*p == 'e' || *p == 'E')) {
            ++p;
            if (p < end && (*p == '+' || *p == '-')) {
                ++p;
            }
            if (p >= end || *p < '0' || *p > '9') {
                return false;
            }
            while (p < end && *p >= '0' && *p <= '9') {
                ++p;
            }
        }
        return true;
    }

    [[nodiscard]] bool ParseValue(uint32_t depth) noexcept {
        if (depth > kMaxDepth) {
            return false;
        }
        SkipWs();
        if (p >= end) {
            return false;
        }
        const char c = *p;
        if (c == '"') {
            const char* s = nullptr;
            size_t len = 0u;
            return ParseString(s, len);
        }
        if (c == '{') {
            ++p;
            SkipWs();
            if (p < end && *p == '}') {
                ++p;
                return true;
            }
            for (;;) {
                SkipWs();
                const char* k = nullptr;
                size_t kLen = 0u;
                if (!ParseString(k, kLen)) {
                    return false;
                }
                SkipWs();
                if (p >= end || *p != ':') {
                    return false;
                }
                ++p;
                if (!ParseValue(depth + 1u)) {
                    return false;
                }
                SkipWs();
                if (p >= end) {
                    return false;
                }
                if (*p == '}') {
                    ++p;
                    return true;
                }
                if (*p != ',') {
                    return false;
                }
                ++p;
            }
        }
        if (c == '[') {
            ++p;
            SkipWs();
            if (p < end && *p == ']') {
                ++p;
                return true;
            }
            for (;;) {
                if (!ParseValue(depth + 1u)) {
                    return false;
                }
                SkipWs();
                if (p >= end) {
                    return false;
                }
                if (*p == ']') {
                    ++p;
                    return true;
                }
                if (*p != ',') {
                    return false;
                }
                ++p;
            }
        }
        if (c == 't') {
            if (static_cast<size_t>(end - p) < 4u || memcmp(p, "true", 4u) != 0) {
                return false;
            }
            p += 4u;
            return true;
        }
        if (c == 'f') {
            if (static_cast<size_t>(end - p) < 5u || memcmp(p, "false", 5u) != 0) {
                return false;
            }
            p += 5u;
            return true;
        }
        if (c == 'n') {
            if (static_cast<size_t>(end - p) < 4u || memcmp(p, "null", 4u) != 0) {
                return false;
            }
            p += 4u;
            return true;
        }
        return ParseNumber();
    }

    [[nodiscard]] bool ValidateSkeletonObject(bool& outHasVersion, bool& outVersionMatches42) noexcept {
        SkipWs();
        if (p >= end || *p != '{') {
            return false;
        }
        ++p;
        SkipWs();
        if (p < end && *p == '}') {
            ++p;
            return true;
        }
        for (;;) {
            SkipWs();
            const char* k = nullptr;
            size_t kLen = 0u;
            if (!ParseString(k, kLen)) {
                return false;
            }
            SkipWs();
            if (p >= end || *p != ':') {
                return false;
            }
            ++p;
            SkipWs();
            if (StrEq(k, kLen, "spine")) {
                const char* v = nullptr;
                size_t vLen = 0u;
                if (!ParseString(v, vLen)) {
                    return false;
                }
                outHasVersion = true;
                outVersionMatches42 = (vLen >= 4u && memcmp(v, "4.2.", 4u) == 0);
            } else if (!ParseValue(2u)) {
                return false;
            }
            SkipWs();
            if (p >= end) {
                return false;
            }
            if (*p == '}') {
                ++p;
                return true;
            }
            if (*p != ',') {
                return false;
            }
            ++p;
        }
    }

    [[nodiscard]] bool ValidateBonesArray(uint32_t& outBoneCount) noexcept {
        SkipWs();
        if (p >= end || *p != '[') {
            return false;
        }
        ++p;
        SkipWs();
        if (p < end && *p == ']') {
            ++p;
            return true;
        }
        for (;;) {
            SkipWs();
            if (p >= end || *p != '{') {
                return false;
            }
            ++p;
            SkipWs();
            bool hasName = false;
            if (p < end && *p == '}') {
                ++p;
            } else {
                for (;;) {
                    SkipWs();
                    const char* k = nullptr;
                    size_t kLen = 0u;
                    if (!ParseString(k, kLen)) {
                        return false;
                    }
                    SkipWs();
                    if (p >= end || *p != ':') {
                        return false;
                    }
                    ++p;
                    SkipWs();
                    if (StrEq(k, kLen, "name")) {
                        const char* v = nullptr;
                        size_t vLen = 0u;
                        if (!ParseString(v, vLen) || vLen == 0u) {
                            return false;
                        }
                        hasName = true;
                    } else if (!ParseValue(3u)) {
                        return false;
                    }
                    SkipWs();
                    if (p >= end) {
                        return false;
                    }
                    if (*p == '}') {
                        ++p;
                        break;
                    }
                    if (*p != ',') {
                        return false;
                    }
                    ++p;
                }
            }
            if (!hasName) {
                return false;
            }
            ++outBoneCount;
            SkipWs();
            if (p >= end) {
                return false;
            }
            if (*p == ']') {
                ++p;
                return true;
            }
            if (*p != ',') {
                return false;
            }
            ++p;
        }
    }

    [[nodiscard]] bool ValidateSlotsArray() noexcept {
        SkipWs();
        if (p >= end || *p != '[') {
            return false;
        }
        ++p;
        SkipWs();
        if (p < end && *p == ']') {
            ++p;
            return true;
        }
        for (;;) {
            SkipWs();
            if (p >= end || *p != '{') {
                return false;
            }
            ++p;
            SkipWs();
            bool hasName = false;
            bool hasBone = false;
            if (p < end && *p == '}') {
                ++p;
            } else {
                for (;;) {
                    SkipWs();
                    const char* k = nullptr;
                    size_t kLen = 0u;
                    if (!ParseString(k, kLen)) {
                        return false;
                    }
                    SkipWs();
                    if (p >= end || *p != ':') {
                        return false;
                    }
                    ++p;
                    SkipWs();
                    if (StrEq(k, kLen, "name")) {
                        const char* v = nullptr;
                        size_t vLen = 0u;
                        if (!ParseString(v, vLen) || vLen == 0u) {
                            return false;
                        }
                        hasName = true;
                    } else if (StrEq(k, kLen, "bone")) {
                        const char* v = nullptr;
                        size_t vLen = 0u;
                        if (!ParseString(v, vLen) || vLen == 0u) {
                            return false;
                        }
                        hasBone = true;
                    } else if (StrEq(k, kLen, "blend")) {
                        const char* v = nullptr;
                        size_t vLen = 0u;
                        if (!ParseString(v, vLen)) {
                            return false;
                        }
                    } else if (!ParseValue(3u)) {
                        return false;
                    }
                    SkipWs();
                    if (p >= end) {
                        return false;
                    }
                    if (*p == '}') {
                        ++p;
                        break;
                    }
                    if (*p != ',') {
                        return false;
                    }
                    ++p;
                }
            }
            if (!hasName || !hasBone) {
                return false;
            }
            SkipWs();
            if (p >= end) {
                return false;
            }
            if (*p == ']') {
                ++p;
                return true;
            }
            if (*p != ',') {
                return false;
            }
            ++p;
        }
    }

    [[nodiscard]] bool ValidateRoot(Error& outErr) noexcept {
        SkipWs();
        if (p >= end || *p != '{') {
            outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "Spine skeleton JSON must be a root object");
            return false;
        }
        ++p;
        SkipWs();
        bool hasSkeletonObj = false;
        bool hasVersion = false;
        bool versionMatches42 = false;
        bool hasBonesArray = false;
        uint32_t boneCount = 0u;
        if (p < end && *p == '}') {
            ++p;
        } else {
            for (;;) {
                SkipWs();
                const char* k = nullptr;
                size_t kLen = 0u;
                if (!ParseString(k, kLen)) {
                    outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "malformed Spine skeleton JSON key");
                    return false;
                }
                SkipWs();
                if (p >= end || *p != ':') {
                    outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "malformed Spine skeleton JSON colon");
                    return false;
                }
                ++p;
                SkipWs();
                if (StrEq(k, kLen, "skeleton")) {
                    if (!ValidateSkeletonObject(hasVersion, versionMatches42)) {
                        outErr = MakeBridgeError(ErrorCode::InvalidEncoding,
                                                 "malformed Spine skeleton metadata object in JSON");
                        return false;
                    }
                    hasSkeletonObj = true;
                } else if (StrEq(k, kLen, "bones")) {
                    if (!ValidateBonesArray(boneCount)) {
                        outErr = MakeBridgeError(ErrorCode::InvalidEncoding,
                                                 "malformed Spine bones array in JSON");
                        return false;
                    }
                    hasBonesArray = true;
                } else if (StrEq(k, kLen, "slots")) {
                    if (!ValidateSlotsArray()) {
                        outErr = MakeBridgeError(ErrorCode::InvalidEncoding,
                                                 "malformed Spine slots array in JSON");
                        return false;
                    }
                } else if (!ParseValue(1u)) {
                    outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "malformed Spine skeleton JSON value");
                    return false;
                }
                SkipWs();
                if (p >= end) {
                    outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "truncated Spine skeleton JSON object");
                    return false;
                }
                if (*p == '}') {
                    ++p;
                    break;
                }
                if (*p != ',') {
                    outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "expected comma in Spine skeleton JSON");
                    return false;
                }
                ++p;
            }
        }
        SkipWs();
        if (p != end) {
            outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "trailing tokens after Spine skeleton JSON");
            return false;
        }
        if (hasVersion && !versionMatches42) {
            outErr = MakeBridgeError(ErrorCode::VersionMismatch,
                                     "parsed Spine skeleton version does not match locked 4.2 runtime");
            return false;
        }
        if (!hasSkeletonObj || !hasVersion) {
            outErr = MakeBridgeError(ErrorCode::InvalidEncoding,
                                     "Spine skeleton JSON missing required skeleton.spine header");
            return false;
        }
        if (!hasBonesArray || boneCount == 0u) {
            outErr = MakeBridgeError(ErrorCode::InvalidEncoding,
                                     "Spine skeleton JSON missing required non-empty bones array");
            return false;
        }
        return true;
    }
};

[[nodiscard]] bool ParseVendorAssetCopy(VendorDomainAssetCopy& outCopy, const Spn1ParsedView& parsed,
                                        AllocatorContext alloc, Error& outErr) noexcept {
    outCopy.Destroy();

    if (parsed.atlasBytes.Data() == nullptr || parsed.atlasBytes.Size() == 0u ||
        parsed.atlasBytes.Size() > static_cast<size_t>(INT32_MAX)) {
        outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "invalid or empty SPN1 atlas payload");
        return false;
    }
    if (parsed.skeletonBytes.Data() == nullptr || parsed.skeletonBytes.Size() == 0u ||
        parsed.skeletonBytes.Size() > static_cast<size_t>(INT32_MAX)) {
        outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "invalid or empty SPN1 skeleton payload");
        return false;
    }

    // Parse Atlas strictly from memory view (no file system I/O).
    outCopy.atlas = new ::spine::Atlas(reinterpret_cast<const char*>(parsed.atlasBytes.Data()),
                                       static_cast<int>(parsed.atlasBytes.Size()), "", &outCopy.textureLoader, true);
    if (outCopy.atlas == nullptr || outCopy.atlas->getPages().size() != parsed.pageCount ||
        outCopy.textureLoader.LoadedPageCount() != parsed.pageCount) {
        outCopy.Destroy();
        outErr = MakeBridgeError(ErrorCode::InvalidEncoding,
                                 "official spine-cpp Atlas parse failed or page count mismatches SPN1");
        return false;
    }

    ::spine::SkeletonData* skelData = nullptr;
    if (parsed.header.format == Spn1Format::Json) {
        // SPN1 skeleton bytes are not required to be NUL-terminated; reject embedded NULs and
        // strictly pre-validate JSON structure before calling vendor SkeletonJson::readSkeletonData().
        const size_t rawLen = parsed.skeletonBytes.Size();
        if (memchr(parsed.skeletonBytes.Data(), '\0', rawLen) != nullptr) {
            outCopy.Destroy();
            outErr = MakeBridgeError(ErrorCode::InvalidEncoding, "SPN1 JSON skeleton contains embedded NUL byte");
            return false;
        }
        SpineJsonPreflight preflight{};
        preflight.p = reinterpret_cast<const char*>(parsed.skeletonBytes.Data());
        preflight.end = preflight.p + rawLen;
        if (!preflight.ValidateRoot(outErr)) {
            outCopy.Destroy();
            return false;
        }

        size_t allocBytes = 0u;
        if (!CheckAddSize(rawLen, 1u, allocBytes)) {
            outCopy.Destroy();
            outErr = MakeBridgeError(ErrorCode::SizeOverflow, "JSON buffer size overflow");
            return false;
        }
        char* jsonBuf = static_cast<char*>(alloc.AllocateRaw(allocBytes, alignof(char)));
        if (jsonBuf == nullptr) {
            outCopy.Destroy();
            outErr = MakeBridgeError(ErrorCode::OutOfMemory, "failed to allocate temporary JSON buffer");
            return false;
        }
        memcpy(jsonBuf, parsed.skeletonBytes.Data(), rawLen);
        jsonBuf[rawLen] = '\0';

        ::spine::SkeletonJson jsonReader(outCopy.atlas);
        jsonReader.setScale(parsed.header.scale);
        skelData = jsonReader.readSkeletonData(jsonBuf);
        alloc.DeallocateRaw(jsonBuf, allocBytes, alignof(char));
        if (skelData == nullptr) {
            outCopy.Destroy();
            outErr = MakeBridgeError(ErrorCode::InvalidEncoding,
                                     "official spine-cpp SkeletonJson failed to parse SPN1 skeleton bytes");
            return false;
        }
    } else {
        ::spine::SkeletonBinary binReader(outCopy.atlas);
        binReader.setScale(parsed.header.scale);
        skelData = binReader.readSkeletonData(parsed.skeletonBytes.Data(),
                                              static_cast<int>(parsed.skeletonBytes.Size()));
        if (skelData == nullptr) {
            outCopy.Destroy();
            outErr = MakeBridgeError(ErrorCode::InvalidEncoding,
                                     "official spine-cpp SkeletonBinary failed to parse SPN1 skeleton bytes");
            return false;
        }
    }

    // Strict 4.2 major.minor check on actual parsed skeleton version string.
    if (!skelData->getVersion().startsWith("4.2.")) {
        delete skelData;
        outCopy.Destroy();
        outErr = MakeBridgeError(ErrorCode::VersionMismatch,
                                 "parsed Spine skeleton version does not match locked 4.2 runtime");
        return false;
    }

    outCopy.skeletonData = skelData;
    outCopy.animStateData = new ::spine::AnimationStateData(skelData);
    if (outCopy.animStateData == nullptr) {
        outCopy.Destroy();
        outErr = MakeBridgeError(ErrorCode::OutOfMemory, "failed to allocate Spine AnimationStateData");
        return false;
    }
    outCopy.animStateData->setDefaultMix(0.10f);
    if (skelData->findAnimation("attack") != nullptr && skelData->findAnimation("idle") != nullptr) {
        outCopy.animStateData->setMix("attack", "idle", 0.15f);
    }
    return true;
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

    ~Impl() noexcept {
        for (size_t i = 0u; i < instances.Size(); ++i) {
            if (instances[i].occupied) {
                instances[i].ReleaseVendorObjects();
                instances[i].occupied = false;
            }
        }
        for (size_t i = 0u; i < assets.Size(); ++i) {
            if (assets[i].occupied) {
                assets[i].ReleaseVendorData();
                assets[i].occupied = false;
            }
        }
    }

    [[nodiscard]] LoadedAssetSlot* ResolveAsset(SpineAssetHandle h) noexcept {
        if (!h.IsValid() || h.index >= assets.Size()) {
            return nullptr;
        }
        LoadedAssetSlot& slot = assets[h.index];
        return (slot.occupied && slot.generation == h.generation) ? &slot : nullptr;
    }

    [[nodiscard]] const LoadedAssetSlot* ResolveAsset(SpineAssetHandle h) const noexcept {
        if (!h.IsValid() || h.index >= assets.Size()) {
            return nullptr;
        }
        const LoadedAssetSlot& slot = assets[h.index];
        return (slot.occupied && slot.generation == h.generation) ? &slot : nullptr;
    }

    [[nodiscard]] InstanceSlot* ResolveInstance(SpineInstanceHandle h) noexcept {
        if (!h.IsValid() || h.index >= instances.Size()) {
            return nullptr;
        }
        InstanceSlot& slot = instances[h.index];
        return (slot.occupied && slot.generation == h.generation) ? &slot : nullptr;
    }

    [[nodiscard]] WorkingDomainSlot* ResolveWorkingDomain(SpineWorkingDomainHandle h) noexcept {
        if (!h.IsValid() || h.domainIndex >= workingDomains.Size()) {
            return nullptr;
        }
        WorkingDomainSlot& dom = workingDomains[h.domainIndex];
        return (dom.inUse && dom.leaseGeneration == h.leaseGeneration) ? &dom : nullptr;
    }

    [[nodiscard]] const WorkingDomainSlot* ResolveWorkingDomain(SpineWorkingDomainHandle h) const noexcept {
        if (!h.IsValid() || h.domainIndex >= workingDomains.Size()) {
            return nullptr;
        }
        const WorkingDomainSlot& dom = workingDomains[h.domainIndex];
        return (dom.inUse && dom.leaseGeneration == h.leaseGeneration) ? &dom : nullptr;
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

    // Ensure Spine Y-up coordinate space so Nova's SpineCoordinateMapping C handles Y-up -> Y-down explicitly.
    ::spine::Bone::setYDown(false);

    const uint32_t requestedDomains =
        (config.isolationPolicy == SpineSequenceIsolationPolicy::SerialOnly) ? 1u : config.maxWorkingDomains;
    const uint32_t effectiveDomains =
        requestedDomains > kMaxWorkingDomainsHard ? kMaxWorkingDomainsHard : requestedDomains;

    void* mem = allocator.AllocateRaw(sizeof(Impl), alignof(Impl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfMemory, "failed to allocate SpinePrivateBridge"));
    }
    Impl* impl = ::new (mem) Impl(allocator);
    impl->config = config;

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
    return m_impl != nullptr ? m_impl->domainStats : SpineWorkingDomainStats{};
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
    slot.ReleaseVendorData();

    Error parseErr{};
    if (!ParseVendorAssetCopy(slot.canonicalCopy, parsed, m_impl->allocator, parseErr)) {
        if (outDiag != nullptr) {
            outDiag->error = parseErr;
            outDiag->skeletonGuid = assetGuid;
        }
        return Result<SpineAssetHandle>::Failure(parseErr);
    }

    // Construct an independent Atlas + SkeletonData copy per working domain to guarantee
    // ZERO shared mutable Sequence/RegionAttachment/MeshAttachment state across concurrent domains.
    const uint32_t numDomains = static_cast<uint32_t>(m_impl->workingDomains.Size());
    for (uint32_t d = 0u; d < numDomains; ++d) {
        if (!ParseVendorAssetCopy(slot.domainCopies[d], parsed, m_impl->allocator, parseErr)) {
            slot.domainCopyCount = d;
            slot.ReleaseVendorData();
            if (outDiag != nullptr) {
                outDiag->error = parseErr;
                outDiag->skeletonGuid = assetGuid;
            }
            return Result<SpineAssetHandle>::Failure(parseErr);
        }
    }
    slot.domainCopyCount = numDomains;

    slot.occupied = true;
    slot.generation = (slot.generation + 1u == 0u) ? 1u : (slot.generation + 1u);
    slot.activeInstanceRefCount = 0u;
    slot.capacity = parsed.capacity;
    for (uint32_t p = 0u; p < parsed.pageCount; ++p) {
        (void)ReadSpn1PageEntry(parsed, p, slot.pages[p]);
    }

    ::spine::SkeletonData* skelData = slot.canonicalCopy.skeletonData;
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
    d.boneCount = static_cast<uint32_t>(skelData->getBones().size());
    d.slotCount = static_cast<uint32_t>(skelData->getSlots().size());
    d.skinCount = static_cast<uint32_t>(skelData->getSkins().size());
    d.animationCount = static_cast<uint32_t>(skelData->getAnimations().size());
    d.hasSharedSequenceAttachments =
        HasAnySequenceAttachment(skelData) || ((parsed.header.requiredCapabilities & kSpn1CapSequence) != 0u);
    d.allowsParallelWorkingDomains =
        (m_impl->config.isolationPolicy == SpineSequenceIsolationPolicy::IsolatedWorkingCopies) && (numDomains > 1u);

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
    slot->ReleaseVendorData();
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
    if (assetSlot->canonicalCopy.skeletonData == nullptr || assetSlot->canonicalCopy.animStateData == nullptr) {
        return Result<SpineInstanceHandle>::Failure(
            MakeBridgeError(ErrorCode::InvalidState, "Spine asset missing parsed SkeletonData"));
    }
    if (assetSlot->canonicalCopy.skeletonData->getSlots().size() > kMaxSlotsPerInstance) {
        return Result<SpineInstanceHandle>::Failure(
            MakeBridgeError(ErrorCode::OutOfCapacity, "skeleton slot count exceeds bridge limit"));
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
    inst.ReleaseVendorObjects();
    const uint32_t nextGen = (inst.generation + 1u == 0u) ? 1u : (inst.generation + 1u);
    inst = InstanceSlot{};
    inst.occupied = true;
    inst.generation = nextGen;
    inst.assetHandle = asset;
    inst.creationOrder = creationOrder;
    inst.timeScale = 1.0f;

    inst.skeleton = new ::spine::Skeleton(assetSlot->canonicalCopy.skeletonData);
    inst.animState = new ::spine::AnimationState(assetSlot->canonicalCopy.animStateData);
    if (inst.skeleton == nullptr || inst.animState == nullptr) {
        inst.ReleaseVendorObjects();
        inst.occupied = false;
        return Result<SpineInstanceHandle>::Failure(
            MakeBridgeError(ErrorCode::OutOfMemory, "failed to allocate Spine Skeleton or AnimationState"));
    }
    inst.listener.owner = &inst;
    inst.animState->setListener(&inst.listener);
    inst.skeleton->setToSetupPose();
    inst.skeleton->updateWorldTransform(::spine::Physics_Reset);

    for (uint32_t i = 0u; i < kMaxSlotsPerInstance; ++i) {
        inst.slotVisibleBySlotIndex[i] = true;
    }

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
    inst->ReleaseVendorObjects();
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

    inst->listener.activeSink = Span<SpineTrackEvent>{};
    inst->listener.activeSinkCount = nullptr;
    inst->listener.activeOverflowCount = nullptr;
    inst->animState->clearTracks();
    for (uint32_t i = 0u; i < kMaxTrackPlayMappings; ++i) {
        inst->playBindings[i] = PlayIdBinding{};
    }
    inst->skinCount = 0u;
    inst->overrideCount = 0u;
    inst->hasDrawOrderOverride = false;
    inst->drawOrderCount = 0u;
    inst->hasClipOverride = false;
    inst->clipForceOverflow = false;
    inst->timeScale = 1.0f;
    inst->poseVersion = 0u;
    inst->nextPlayId = 1u;
    inst->nextEventSourceOrder = 1u;
    for (uint32_t i = 0u; i < kMaxSlotsPerInstance; ++i) {
        inst->slotVisibleBySlotIndex[i] = true;
    }
    inst->skeleton->setSkin(static_cast<::spine::Skin*>(nullptr));
    inst->skeleton->setToSetupPose();
    delete inst->combinedSkin;
    inst->combinedSkin = nullptr;
    inst->skeleton->setTime(0.0f);
    inst->skeleton->updateWorldTransform(::spine::Physics_Reset);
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

    ::spine::SkeletonData* skelData = inst->skeleton->getData();
    ::spine::Animation* anim = nullptr;
    if (!cmd.isEmptyFade) {
        anim = ResolveAnimation(skelData, cmd.animationKey);
        if (anim == nullptr) {
            return Result<uint64_t>::Failure(MakeBridgeError(ErrorCode::NotFound, "unknown Spine animation key"));
        }
    }

    uint32_t immOverflow = 0u;
    const uint64_t newPlayId = inst->nextPlayId++;
    inst->listener.activeSink = outImmediateEvents;
    inst->listener.activeSinkCount = &outImmediateEventCount;
    inst->listener.activeOverflowCount = &immOverflow;
    inst->listener.pendingStartPlayId = newPlayId;

    ::spine::TrackEntry* entry = nullptr;
    if (!cmd.isQueue) {
        if (cmd.isEmptyFade) {
            const float mixDur = cmd.mixDurationSeconds >= 0.0f ? cmd.mixDurationSeconds : 0.10f;
            entry = inst->animState->setEmptyAnimation(static_cast<size_t>(cmd.trackIndex), mixDur);
        } else {
            entry = inst->animState->setAnimation(static_cast<size_t>(cmd.trackIndex), anim, cmd.loop);
            if (entry != nullptr && cmd.mixDurationSeconds >= 0.0f) {
                entry->setMixDuration(cmd.mixDurationSeconds);
            }
        }
    } else {
        ::spine::TrackEntry* lastEntry = inst->animState->getCurrent(static_cast<size_t>(cmd.trackIndex));
        while (lastEntry != nullptr && lastEntry->getNext() != nullptr) {
            lastEntry = lastEntry->getNext();
        }
        if (cmd.isEmptyFade) {
            const float mixDur = cmd.mixDurationSeconds >= 0.0f ? cmd.mixDurationSeconds : 0.10f;
            entry = inst->animState->addEmptyAnimation(static_cast<size_t>(cmd.trackIndex), mixDur, cmd.delaySeconds);
        } else {
            entry = inst->animState->addAnimation(static_cast<size_t>(cmd.trackIndex), anim, cmd.loop,
                                                  cmd.delaySeconds);
            if (entry != nullptr && cmd.mixDurationSeconds >= 0.0f) {
                entry->setMixDuration(cmd.mixDurationSeconds);
                if (cmd.delaySeconds <= 0.0f && lastEntry != nullptr && lastEntry->getAnimation() != nullptr) {
                    const float autoDelay =
                        lastEntry->getAnimation()->getDuration() - cmd.mixDurationSeconds + cmd.delaySeconds;
                    entry->setDelay(autoDelay > 0.0f ? autoDelay : 0.0f);
                }
            }
        }
    }

    if (entry != nullptr) {
        (void)inst->FindOrBindPlayId(entry, newPlayId);
        entry->setAlpha(cmd.alpha);
        entry->setEventThreshold(cmd.eventThreshold);
    }

    inst->listener.pendingStartPlayId = 0u;
    inst->listener.activeSink = Span<SpineTrackEvent>{};
    inst->listener.activeSinkCount = nullptr;
    inst->listener.activeOverflowCount = nullptr;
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

    uint32_t immOverflow = 0u;
    inst->listener.activeSink = outImmediateEvents;
    inst->listener.activeSinkCount = &outImmediateEventCount;
    inst->listener.activeOverflowCount = &immOverflow;
    inst->animState->clearTrack(static_cast<size_t>(trackIndex));
    inst->listener.activeSink = Span<SpineTrackEvent>{};
    inst->listener.activeSinkCount = nullptr;
    inst->listener.activeOverflowCount = nullptr;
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

    ::spine::SkeletonData* skelData = inst->skeleton->getData();
    // Atomic pre-validation: reject missing skin keys before mutating instance state (spine.md §3.3).
    for (size_t i = 0u; i < skinLayers.Size(); ++i) {
        if (ResolveSkin(skelData, skinLayers[i].skinKey) == nullptr) {
            return Result<void>::Failure(
                MakeBridgeError(ErrorCode::NotFound, "unknown skin key in combination", static_cast<uint32_t>(i)));
        }
    }

    ::spine::Skin* nextSkin = new ::spine::Skin("nova_combined_skin");
    if (nextSkin == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfMemory, "failed to allocate Spine combined skin"));
    }
    if (skelData->getDefaultSkin() != nullptr) {
        nextSkin->addSkin(skelData->getDefaultSkin());
    }
    for (size_t i = 0u; i < skinLayers.Size(); ++i) {
        ::spine::Skin* layer = ResolveSkin(skelData, skinLayers[i].skinKey);
        if (layer != nullptr) {
            nextSkin->addSkin(layer);
        }
    }

    // Skeleton::setSkin consults the old skin to transfer its attached slots.
    ::spine::Skin* previousSkin = inst->combinedSkin;
    inst->combinedSkin = nextSkin;
    inst->skinCount = static_cast<uint32_t>(skinLayers.Size());
    for (uint32_t i = 0u; i < inst->skinCount; ++i) {
        inst->skinKeys[i] = skinLayers[i].skinKey;
    }

    // spine.md §3.3 step 2: setSkin then setSlotsToSetupPose before next track application.
    inst->skeleton->setSkin(inst->combinedSkin);
    inst->skeleton->setSlotsToSetupPose();
    delete previousSkin;
    inst->ApplyPersistentOverridesToSkeleton();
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
    const int slotIdx = inst->FindSlotIndexByKey(ov.slotKey);
    if (slotIdx < 0) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::NotFound, "attachment override slot key not found"));
    }
    if (!ov.clearOverride && !ov.explicitClear && ov.attachmentKey == 0u) {
        return Result<void>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "attachmentKey 0 requires explicitClear or clearOverride"));
    }

    bool updated = false;
    for (uint32_t i = 0u; i < inst->overrideCount; ++i) {
        if (inst->overrides[i].slotKey == ov.slotKey) {
            if (ov.clearOverride) {
                for (uint32_t j = i + 1u; j < inst->overrideCount; ++j) {
                    inst->overrides[j - 1u] = inst->overrides[j];
                }
                --inst->overrideCount;
                // Restore setup pose attachment for this slot when clearing override.
                inst->skeleton->getSlots()[static_cast<size_t>(slotIdx)]->setToSetupPose();
            } else {
                inst->overrides[i] = ov;
            }
            updated = true;
            break;
        }
    }
    if (!updated && !ov.clearOverride) {
        if (inst->overrideCount >= kMaxOverridesPerInstance) {
            return Result<void>::Failure(MakeBridgeError(ErrorCode::OutOfCapacity, "attachment override table full"));
        }
        inst->overrides[inst->overrideCount++] = ov;
    }

    inst->ApplyPersistentOverridesToSkeleton();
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
    for (size_t i = 0u; i < slotKeys.Size(); ++i) {
        if (inst->FindSlotIndexByKey(slotKeys[i]) < 0) {
            return Result<void>::Failure(MakeBridgeError(ErrorCode::NotFound, "draw order slot key not found"));
        }
    }
    inst->hasDrawOrderOverride = true;
    inst->drawOrderCount = static_cast<uint32_t>(slotKeys.Size());
    for (uint32_t i = 0u; i < inst->drawOrderCount; ++i) {
        inst->drawOrderSlotKeys[i] = slotKeys[i];
    }
    inst->ApplyPersistentOverridesToSkeleton();
    return Result<void>::Success();
}

bool SpinePrivateBridge::HasBoneKey(SpineInstanceHandle instance, uint32_t boneKey) const noexcept {
    const auto* inst = IsInitialized() && boneKey != 0u ? m_impl->ResolveInstance(instance) : nullptr;
    if (!inst || !inst->skeleton) {
        return false;
    }
    // Use the exact pose mapping. A named bone may collide with another bone's one-based index.
    auto& bones = inst->skeleton->getBones();
    bool found = false;
    for (size_t i = 0u; i < bones.size(); ++i) {
        if (MapBoneKey(bones[i]->getData(), static_cast<uint32_t>(i)) != boneKey) {
            continue;
        }
        if (found) {
            return false;
        }
        found = true;
    }
    return found;
}

bool SpinePrivateBridge::HasSlotKey(SpineInstanceHandle instance, uint32_t slotKey) const noexcept {
    const auto* inst = IsInitialized() && slotKey != 0u ? m_impl->ResolveInstance(instance) : nullptr;
    if (!inst || !inst->skeleton)
        return false;
    // Preserve the legacy mapping but never admit a slot that can emit the same marker twice.
    auto& slots = inst->skeleton->getSlots();
    bool found = false;
    for (size_t i = 0u; i < slots.size(); ++i) {
        if (MapSlotKey(slots[i]->getData(), static_cast<uint32_t>(i)) != slotKey)
            continue;
        if (found)
            return false;
        found = true;
    }
    return found;
}

Result<void> SpinePrivateBridge::SetSlotVisible(SpineInstanceHandle instance, uint32_t slotKey, bool visible) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidState, "SpinePrivateBridge is not initialized"));
    }
    InstanceSlot* inst = m_impl->ResolveInstance(instance);
    if (inst == nullptr) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::InvalidHandle, "invalid SpineInstanceHandle"));
    }
    const int slotIdx = inst->FindSlotIndexByKey(slotKey);
    if (slotIdx < 0 || static_cast<uint32_t>(slotIdx) >= kMaxSlotsPerInstance) {
        return Result<void>::Failure(MakeBridgeError(ErrorCode::NotFound, "slot key not found"));
    }
    inst->slotVisibleBySlotIndex[static_cast<uint32_t>(slotIdx)] = visible;
    return Result<void>::Success();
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
    inst->hasClipOverride = true;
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

    // Acquire exclusive working domain (never alias on exhaustion!).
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
    dom->stagedEventCount = 0u;
    dom->stagedEventOverflowCount = 0u;
    dom->stagedSlotCount = 0u;
    dom->primarySequenceAttachmentTag = 0u;
    dom->clipper.clipEnd();
    inst->inEvaluation = true;
    ++m_impl->domainStats.activeDomainLeases;
    ++m_impl->domainStats.totalAcquisitions;

    // Step official spine-cpp 4.2 Skeleton + AnimationState, capturing callbacks into dom->stagedEvents.
    // Per spine.md §3.2: when dt spans multiple loops of an active looping animation, substep at half-loop
    // boundaries so every loop gets an apply() pass and emits distinct per-loop events/Complete callbacks.
    const float dt = deltaSeconds * inst->timeScale;
    inst->listener.activeSink = Span<SpineTrackEvent>(dom->stagedEvents, kMaxStagedEventsPerStep);
    inst->listener.activeSinkCount = &dom->stagedEventCount;
    inst->listener.activeOverflowCount = &dom->stagedEventOverflowCount;

    float minLoopStep = 0.0f;
    if (dt > 0.0f) {
        const ::spine::Vector<::spine::TrackEntry*>& tracks = inst->animState->getTracks();
        for (size_t t = 0u; t < tracks.size(); ++t) {
            ::spine::TrackEntry* te = tracks[t];
            if (te != nullptr && te->getLoop() && te->getAnimation() != nullptr) {
                const float dur = te->getAnimation()->getDuration();
                const float ts = te->getTimeScale();
                if (dur > 1e-4f && ts > 1e-4f) {
                    const float halfLoop = 0.5f * (dur / ts);
                    if (minLoopStep <= 0.0f || halfLoop < minLoopStep) {
                        minLoopStep = halfLoop;
                    }
                }
            }
        }
    }

    if (minLoopStep > 0.0f && dt > minLoopStep * 1.5f) {
        float remaining = dt;
        constexpr uint32_t kMaxSubsteps = 128u;
        for (uint32_t stepIdx = 0u; remaining > 1e-7f && stepIdx < kMaxSubsteps; ++stepIdx) {
            const float subDt = (remaining > minLoopStep && stepIdx + 1u < kMaxSubsteps) ? minLoopStep : remaining;
            remaining -= subDt;
            inst->skeleton->update(subDt);
            inst->animState->update(subDt);
            inst->animState->apply(*inst->skeleton);
        }
    } else {
        inst->skeleton->update(dt);
        inst->animState->update(dt);
        inst->animState->apply(*inst->skeleton);
    }
    inst->ApplyPersistentOverridesToSkeleton();
    inst->skeleton->updateWorldTransform(::spine::Physics_Update);

    inst->listener.activeSink = Span<SpineTrackEvent>{};
    inst->listener.activeSinkCount = nullptr;
    inst->listener.activeOverflowCount = nullptr;

    // Stage world vertices using THIS working domain's isolated spine::Atlas + spine::SkeletonData copy.
    // Real official spine::Sequence::apply() runs inside RegionAttachment/MeshAttachment::computeWorldVertices()
    // and mutates ONLY domainCopies[dom->domainIndex]'s private attachment objects (zero cross-domain aliasing!).
    const VendorDomainAssetCopy& domainCopy = asset->domainCopies[dom->domainIndex];
    const Span<const uint32_t> activeSkins(inst->skinKeys, inst->skinCount);

    ::spine::Vector<::spine::Slot*>& drawOrder = inst->skeleton->getDrawOrder();
    for (size_t s = 0u; s < drawOrder.size() && dom->stagedSlotCount < kMaxSlotsPerInstance; ++s) {
        ::spine::Slot* slot = drawOrder[s];
        if (slot == nullptr) {
            continue;
        }
        const uint32_t slotIdx = static_cast<uint32_t>(slot->getData().getIndex());
        const uint32_t slotKey = MapSlotKey(slot->getData(), slotIdx);
        const bool visible =
            (slotIdx < kMaxSlotsPerInstance ? inst->slotVisibleBySlotIndex[slotIdx] : true) && slot->getBone().isActive();

        StagedSlotGeometry& staged = dom->stagedSlots[dom->stagedSlotCount++];
        staged = StagedSlotGeometry{};
        staged.slotIndex = slotIdx;
        staged.slotKey = slotKey;

        ::spine::Attachment* slotAtt = slot->getAttachment();
        if (!visible || slotAtt == nullptr) {
            continue;
        }

        if (slotAtt->getRTTI().isExactly(::spine::ClippingAttachment::rtti)) {
            staged.valid = true;
            staged.isClipping = true;
            staged.domainAttachment = slotAtt;
            continue;
        }

        // Resolve the isolated working-domain attachment owned strictly by domainCopies[dom->domainIndex].
        ::spine::Attachment* domainAtt =
            FindDomainIsolatedAttachment(domainCopy, static_cast<size_t>(slotIdx), slotAtt->getName(), activeSkins);
        if (domainAtt == nullptr) {
            domainAtt = slotAtt;
        }

        if (domainAtt->getRTTI().isExactly(::spine::RegionAttachment::rtti)) {
            ::spine::RegionAttachment* reg = static_cast<::spine::RegionAttachment*>(domainAtt);
            if (reg->getColor().a <= 0.0f || slot->getColor().a <= 0.0f) {
                continue;
            }
            // Invokes REAL official spine::Sequence::apply(slot, reg) on THIS domain's private RegionAttachment!
            reg->computeWorldVertices(*slot, staged.worldVertices, 0u, 2u);
            staged.valid = true;
            staged.domainAttachment = reg;
            staged.vertexCount = 4u;
            staged.indexCount = 6u;
            if (reg->getSequence() != nullptr && dom->primarySequenceAttachmentTag == 0u) {
                dom->primarySequenceAttachmentTag = reinterpret_cast<uintptr_t>(reg);
            }
        } else if (domainAtt->getRTTI().isExactly(::spine::MeshAttachment::rtti)) {
            ::spine::MeshAttachment* mesh = static_cast<::spine::MeshAttachment*>(domainAtt);
            const size_t wvLen = mesh->getWorldVerticesLength();
            const uint32_t vCount = static_cast<uint32_t>(wvLen >> 1u);
            if (mesh->getColor().a <= 0.0f || slot->getColor().a <= 0.0f || vCount == 0u ||
                vCount > kMaxStagedVerticesPerSlot) {
                continue;
            }
            // Invokes REAL official spine::Sequence::apply(slot, mesh) on THIS domain's private MeshAttachment!
            mesh->computeWorldVertices(*slot, 0u, wvLen, staged.worldVertices, 0u, 2u);
            staged.valid = true;
            staged.domainAttachment = mesh;
            staged.vertexCount = vCount;
            staged.indexCount = static_cast<uint32_t>(mesh->getTriangles().size());
            if (mesh->getSequence() != nullptr && dom->primarySequenceAttachmentTag == 0u) {
                dom->primarySequenceAttachmentTag = reinterpret_cast<uintptr_t>(mesh);
            }
        }
    }

    if (dom->primarySequenceAttachmentTag == 0u) {
        // Fallback tag for non-Sequence skeletons: address of this domain's isolated SkeletonData.
        dom->primarySequenceAttachmentTag = reinterpret_cast<uintptr_t>(domainCopy.skeletonData);
    }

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
    return Result<uintptr_t>::Success(dom->primarySequenceAttachmentTag);
}

void SpinePrivateBridge::AbortWorkingDomainEvaluation(SpineWorkingDomainHandle domain) noexcept {
    if (!IsInitialized()) {
        return;
    }
    WorkingDomainSlot* dom = m_impl->ResolveWorkingDomain(domain);
    if (dom == nullptr) {
        return;
    }
    // Unconditional official spine::SkeletonClipping::clipEnd() cleanup on abort (spine.md §5.1).
    dom->clipper.clipEnd();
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

    if (!IsFiniteFloat(coordMap.unitsToPixels) || coordMap.unitsToPixels <= 0.0f) {
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::InvalidArgument, "coordMap.unitsToPixels must be finite and positive"));
    }

    const bool twoColor = (asset->desc.requiredCapabilities & kSpn1CapTwoColorTint) != 0u;
    const Transform2D cMat = coordMap.ToTransform2D();
    ::spine::Vector<::spine::Bone*>& bones = inst->skeleton->getBones();
    ::spine::Vector<::spine::Slot*>& allSlots = inst->skeleton->getSlots();
    const uint32_t reqBones = static_cast<uint32_t>(bones.size());
    const uint32_t reqEvents = dom->stagedEventCount;
    const uint32_t overflowEvents = dom->stagedEventOverflowCount;
    const uint32_t totalReqEvents =
        (overflowEvents <= UINT32_MAX - reqEvents) ? (reqEvents + overflowEvents) : UINT32_MAX;

    if (outBuffers.bonePoses.Size() < reqBones) {
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::BufferTooSmall, "bone output buffer too small", reqBones));
    }
    if (overflowEvents > 0u) {
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::BufferTooSmall, "staged Spine event buffer overflow", totalReqEvents));
    }
    if (outBuffers.events.Size() < totalReqEvents) {
        AbortWorkingDomainEvaluation(domain);
        return Result<SpineEvaluationOutput>::Failure(
            MakeBridgeError(ErrorCode::BufferTooSmall, "event output buffer too small", totalReqEvents));
    }

    // Traverse staged drawOrder slots, running REAL spine::SkeletonClipping + interleave markers.
    static constexpr uint16_t kQuadIndices[6] = {0u, 1u, 2u, 2u, 3u, 0u};

    uint32_t vCursor = 0u;
    uint32_t iCursor = 0u;
    uint32_t segCursor = 0u;
    bool hasBounds = false;
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;

    dom->clipper.clipEnd();
    uint32_t activeClipContourVerts = 0u;

    for (uint32_t s = 0u; s < dom->stagedSlotCount; ++s) {
        const StagedSlotGeometry& staged = dom->stagedSlots[s];
        ::spine::Slot* slot = allSlots[staged.slotIndex];
        const bool slotVis =
            (staged.slotIndex < kMaxSlotsPerInstance ? inst->slotVisibleBySlotIndex[staged.slotIndex] : true) &&
            slot->getBone().isActive();

        // 1. Before-slot interleave markers.
        for (size_t b = 0u; b < slotBoundaries.Size(); ++b) {
            if (slotBoundaries[b].slotKey == staged.slotKey && slotBoundaries[b].emitBefore) {
                if (!slotBoundaries[b].followSlotVisibility || slotVis) {
                    if (segCursor >= outBuffers.segments.Size()) {
                        AbortWorkingDomainEvaluation(domain);
                        return Result<SpineEvaluationOutput>::Failure(
                            MakeBridgeError(ErrorCode::BufferTooSmall, "segment buffer too small", segCursor + 1u));
                    }
                    SpineMeshSegment& seg = outBuffers.segments[segCursor];
                    seg = SpineMeshSegment{};
                    seg.segmentOrder = segCursor;
                    seg.kind = SpineSegmentKind::InterleaveBefore;
                    seg.slotKey = staged.slotKey;
                    seg.bindingId = slotBoundaries[b].bindingId;
                    ++segCursor;
                }
            }
        }

        // 2. Clipping start or Mesh/Region emission.
        if (staged.valid && staged.isClipping) {
            const bool allowClip = !inst->hasClipOverride || inst->clipEnabled;
            if (allowClip) {
                // Per spine.md §5.3 ("首版拒绝嵌套轮廓"): nested ClippingAttachment is rejected explicitly.
                if (dom->clipper.isClipping()) {
                    AbortWorkingDomainEvaluation(domain);
                    return Result<SpineEvaluationOutput>::Failure(
                        MakeBridgeError(ErrorCode::InvalidState, "nested Spine ClippingAttachment is not supported"));
                }
                ::spine::ClippingAttachment* clipAtt =
                    static_cast<::spine::ClippingAttachment*>(staged.domainAttachment);
                const uint32_t contourVerts =
                    inst->hasClipOverride ? inst->clipContourVertices
                                          : static_cast<uint32_t>(clipAtt->getWorldVerticesLength() >> 1u);
                const uint32_t simTris = inst->clipForceOverflow ? 100000u : 2u;
                const Result<SpineClipPreflightResult> clipCheck =
                    PreflightSpineClipBounds(simTris, contourVerts, contourVerts == 4u ? 1u : 0u);
                if (clipCheck.IsErr()) {
                    AbortWorkingDomainEvaluation(domain);
                    return Result<SpineEvaluationOutput>::Failure(clipCheck.GetError());
                }
                (void)dom->clipper.clipStart(*slot, clipAtt);
                if (dom->clipper.isClipping()) {
                    activeClipContourVerts = contourVerts;
                }
            }
        } else if (staged.valid && staged.domainAttachment != nullptr) {
            const float* srcVerts = staged.worldVertices;
            uint32_t srcVertCount = staged.vertexCount;
            const float* srcUvs = nullptr;
            const uint16_t* srcIndices = nullptr;
            uint32_t srcIndexCount = 0u;
            ::spine::Color attColor(1.0f, 1.0f, 1.0f, 1.0f);
            ::spine::TextureRegion* texRegion = nullptr;

            if (staged.domainAttachment->getRTTI().isExactly(::spine::RegionAttachment::rtti)) {
                ::spine::RegionAttachment* reg = static_cast<::spine::RegionAttachment*>(staged.domainAttachment);
                srcUvs = reg->getUVs().buffer();
                srcIndices = kQuadIndices;
                srcIndexCount = 6u;
                attColor = reg->getColor();
                texRegion = reg->getRegion();
            } else if (staged.domainAttachment->getRTTI().isExactly(::spine::MeshAttachment::rtti)) {
                ::spine::MeshAttachment* mesh = static_cast<::spine::MeshAttachment*>(staged.domainAttachment);
                srcUvs = mesh->getUVs().buffer();
                srcIndices = mesh->getTriangles().buffer();
                srcIndexCount = static_cast<uint32_t>(mesh->getTriangles().size());
                attColor = mesh->getColor();
                texRegion = mesh->getRegion();
            }

            if (srcUvs != nullptr && srcIndices != nullptr && srcIndexCount > 0u && texRegion != nullptr) {
                uint32_t pageIdx = 0u;
                if (texRegion->rendererObject != nullptr) {
                    const uintptr_t tag = reinterpret_cast<uintptr_t>(texRegion->rendererObject);
                    if (tag > 0u && tag - 1u < asset->desc.pageCount) {
                        pageIdx = static_cast<uint32_t>(tag - 1u);
                    }
                }
                const uint64_t texGuid = asset->pages[pageIdx].textureGuid;

                const float* emitVerts = srcVerts;
                const float* emitUvs = srcUvs;
                const uint16_t* emitIndices = srcIndices;
                uint32_t emitVertCount = srcVertCount;
                uint32_t emitIndexCount = srcIndexCount;
                const bool clipped = dom->clipper.isClipping();

                if (clipped) {
                    const uint32_t triCount = srcIndexCount / 3u;
                    const uint32_t contourVerts =
                        activeClipContourVerts > 0u ? activeClipContourVerts
                                                    : (inst->hasClipOverride ? inst->clipContourVertices : 4u);
                    const Result<SpineClipPreflightResult> clipCheck =
                        PreflightSpineClipBounds(triCount, contourVerts, contourVerts == 4u ? 1u : 0u);
                    if (clipCheck.IsErr()) {
                        AbortWorkingDomainEvaluation(domain);
                        return Result<SpineEvaluationOutput>::Failure(clipCheck.GetError());
                    }
                    dom->clipper.clipTriangles(const_cast<float*>(srcVerts), const_cast<unsigned short*>(srcIndices),
                                               static_cast<size_t>(srcIndexCount), const_cast<float*>(srcUvs), 2u);
                    emitVerts = dom->clipper.getClippedVertices().buffer();
                    emitUvs = dom->clipper.getClippedUVs().buffer();
                    emitIndices = dom->clipper.getClippedTriangles().buffer();
                    emitVertCount = static_cast<uint32_t>(dom->clipper.getClippedVertices().size() >> 1u);
                    emitIndexCount = static_cast<uint32_t>(dom->clipper.getClippedTriangles().size());
                }

                if (emitVertCount > 0u && emitIndexCount > 0u) {
                    if (vCursor + emitVertCount > outBuffers.vertices.Size() ||
                        iCursor + emitIndexCount > outBuffers.indices.Size() ||
                        segCursor >= outBuffers.segments.Size() ||
                        (twoColor && vCursor + emitVertCount > outBuffers.darkColors.Size())) {
                        AbortWorkingDomainEvaluation(domain);
                        return Result<SpineEvaluationOutput>::Failure(MakeBridgeError(
                            ErrorCode::BufferTooSmall, "caller output buffers insufficient for Spine evaluation",
                            vCursor + emitVertCount));
                    }

                    const ::spine::Color& skelC = inst->skeleton->getColor();
                    const ::spine::Color& slotC = slot->getColor();
                    const uint32_t lightRgba =
                        PackRgba8(FloatToUnorm8(skelC.r * slotC.r * attColor.r),
                                  FloatToUnorm8(skelC.g * slotC.g * attColor.g),
                                  FloatToUnorm8(skelC.b * slotC.b * attColor.b),
                                  FloatToUnorm8(skelC.a * slotC.a * attColor.a));
                    uint32_t darkRgb0 = 0u;
                    if (twoColor && slot->hasDarkColor()) {
                        const ::spine::Color& dc = slot->getDarkColor();
                        darkRgb0 = PackRgba8(FloatToUnorm8(dc.r), FloatToUnorm8(dc.g), FloatToUnorm8(dc.b), 0u);
                    }

                    for (uint32_t k = 0u; k < emitVertCount; ++k) {
                        const float rawX = emitVerts[k * 2u];
                        const float rawY = emitVerts[k * 2u + 1u];
                        const float u = emitUvs[k * 2u];
                        const float vTex = emitUvs[k * 2u + 1u];
                        const Vec2 mapped = cMat.Apply(Vec2(rawX, rawY));
                        if (!IsFiniteFloat(rawX) || !IsFiniteFloat(rawY) || !IsFiniteFloat(mapped.x) ||
                            !IsFiniteFloat(mapped.y) || !IsFiniteFloat(u) || !IsFiniteFloat(vTex)) {
                            AbortWorkingDomainEvaluation(domain);
                            return Result<SpineEvaluationOutput>::Failure(
                                MakeBridgeError(ErrorCode::InvalidArgument,
                                                "Spine evaluated vertex or UV is non-finite", k));
                        }
                        SpineVertex20B v{};
                        v.x = mapped.x;
                        v.y = mapped.y;
                        v.lightColorRGBA = lightRgba;
                        v.u = u;
                        v.v = vTex;
                        outBuffers.vertices[vCursor + k] = v;
                        if (twoColor) {
                            outBuffers.darkColors[vCursor + k] = SpineDarkColor4B{darkRgb0};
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

                    for (uint32_t idx = 0u; idx < emitIndexCount; ++idx) {
                        const uint32_t localIdx = emitIndices[idx];
                        if (localIdx >= emitVertCount || vCursor + localIdx > 65535u) {
                            AbortWorkingDomainEvaluation(domain);
                            return Result<SpineEvaluationOutput>::Failure(
                                MakeBridgeError(ErrorCode::Overflow, "Spine clipped index out of 16-bit range", idx));
                        }
                        outBuffers.indices[iCursor + idx] = static_cast<uint16_t>(vCursor + localIdx);
                    }

                    SpineMeshSegment& seg = outBuffers.segments[segCursor];
                    seg = SpineMeshSegment{};
                    seg.segmentOrder = segCursor;
                    seg.kind = SpineSegmentKind::Mesh;
                    seg.slotKey = staged.slotKey;
                    seg.pageIndex = pageIdx;
                    seg.textureGuid = texGuid;
                    seg.blendMode = MapVendorBlendMode(slot->getData().getBlendMode());
                    seg.usesTwoColorTint = twoColor;
                    seg.isClipped = clipped;
                    seg.vertexOffset = vCursor;
                    seg.vertexCount = emitVertCount;
                    seg.indexOffset = iCursor;
                    seg.indexCount = emitIndexCount;

                    vCursor += emitVertCount;
                    iCursor += emitIndexCount;
                    ++segCursor;
                }
            }
        }

        // 3. Official clipEnd(slot) on EVERY slot (empty, invisible, or inactive; spine.md §5.1).
        dom->clipper.clipEnd(*slot);
        if (dom->clipper.isClipping() && inst->hasClipOverride && inst->clipEndSlotKey != 0u &&
            staged.slotKey == inst->clipEndSlotKey) {
            dom->clipper.clipEnd();
        }
        if (!dom->clipper.isClipping()) {
            activeClipContourVerts = 0u;
        }

        // 4. After-slot interleave markers.
        for (size_t b = 0u; b < slotBoundaries.Size(); ++b) {
            if (slotBoundaries[b].slotKey == staged.slotKey && slotBoundaries[b].emitAfter) {
                if (!slotBoundaries[b].followSlotVisibility || slotVis) {
                    if (segCursor >= outBuffers.segments.Size()) {
                        AbortWorkingDomainEvaluation(domain);
                        return Result<SpineEvaluationOutput>::Failure(
                            MakeBridgeError(ErrorCode::BufferTooSmall, "segment buffer too small", segCursor + 1u));
                    }
                    SpineMeshSegment& seg = outBuffers.segments[segCursor];
                    seg = SpineMeshSegment{};
                    seg.segmentOrder = segCursor;
                    seg.kind = SpineSegmentKind::InterleaveAfter;
                    seg.slotKey = staged.slotKey;
                    seg.bindingId = slotBoundaries[b].bindingId;
                    ++segCursor;
                }
            }
        }
    }

    // Unconditional final clipEnd() at end of task (spine.md §5.1).
    dom->clipper.clipEnd();

    // Copy real official spine::Bone world affine transforms (B in skeleton space).
    for (uint32_t b = 0u; b < reqBones; ++b) {
        ::spine::Bone* bone = bones[b];
        outBuffers.bonePoses[b] = SpineBonePose{
            MapBoneKey(bone->getData(), b),
            Transform2D(bone->getA(), bone->getB(), bone->getWorldX(), bone->getC(), bone->getD(), bone->getWorldY()),
            bone->isActive(),
        };
    }

    // Copy staged track events by value.
    for (uint32_t e = 0u; e < reqEvents; ++e) {
        outBuffers.events[e] = dom->stagedEvents[e];
    }

    SpineEvaluationOutput out{};
    out.poseVersion = inst->poseVersion;
    out.vertexCount = vCursor;
    out.darkColorCount = twoColor ? vCursor : 0u;
    out.indexCount = iCursor;
    out.segmentCount = segCursor;
    out.bonePoseCount = reqBones;
    out.eventCount = reqEvents;
    out.requiredVertices = vCursor;
    out.requiredIndices = iCursor;
    out.requiredSegments = segCursor;
    out.requiredBonePoses = reqBones;
    out.requiredEvents = reqEvents;
    out.workingDomainIndex = dom->domainIndex;
    out.workingAttachmentAddressTag = dom->primarySequenceAttachmentTag;
    out.localBounds = hasBounds ? Rect2::FromMinMax(Vec2(minX, minY), Vec2(maxX, maxY)) : Rect2{};
    out.clipActiveLeaked = dom->clipper.isClipping();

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

#endif // NOVA_ENABLE_SPINE && NOVA_SPINE_VENDOR_RUNTIME

} // namespace nova::spine
