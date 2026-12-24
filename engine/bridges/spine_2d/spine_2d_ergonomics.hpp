#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "spine_2d_math.hpp"
#include "spine_2d_types.hpp"

// Wave 11 Spine 2D Runtime Ergonomics (ADR-0012 strictly zero-STL, zero hot-path allocation):
//   1. SpineMixRuleTable         - bounded zero-alloc animation crossfade mix table (fail-closed on NaN/Inf/negative)
//   2. SpineCompositeSkinSpec    - transactional multi-layer named skin composition spec
//   3. SpineAnimationEventQueue  - bounded zero-alloc per-step deterministic named animation event queue
//   4. SpineBoneSocketTransform  - world-space (x, y, rotationRad, scaleX, scaleY) bone socket query output
//   5. SpineAssetNameTable       - bounded zero-alloc JSON skeleton name->key registry matching P03 key mapping

namespace nova::spine_2d {

inline constexpr uint32_t kMaxMixRules = 64u;
inline constexpr uint32_t kMaxCompositeSkinLayers = kMaxSkinsInCombination;
inline constexpr uint32_t kMaxAnimationEventsPerStep = 64u;
inline constexpr uint32_t kMaxAssetNamedBones = 64u;
inline constexpr uint32_t kMaxAssetNamedSkins = 32u;
inline constexpr uint32_t kMaxAssetNamedAnimations = 32u;

// ---------------------------------------------------------------------------
// 1. Animation Mix / Crossfade Rule Table (bounded, zero-alloc, fail-closed)
// ---------------------------------------------------------------------------

struct SpineMixRule {
    SpineBoundedText fromAnim{};
    SpineBoundedText toAnim{};
    float durationSec = 0.0f;
};

class SpineMixRuleTable {
public:
    SpineMixRuleTable() noexcept = default;

    [[nodiscard]] Result<void> SetDefaultMixDuration(float durationSec) noexcept {
        if (!IsFiniteFloat(durationSec) || durationSec < 0.0f) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::InvalidArgument, StringView("default mix duration must be finite and non-negative"), 1u));
        }
        m_defaultMixDurationSec = (durationSec == 0.0f) ? 0.0f : durationSec;
        return Result<void>::Success();
    }

    [[nodiscard]] float DefaultMixDuration() const noexcept { return m_defaultMixDurationSec; }

    [[nodiscard]] Result<void> SetMixDuration(StringView fromAnim, StringView toAnim, float durationSec) noexcept {
        if (fromAnim.IsEmpty() || toAnim.IsEmpty() || fromAnim.Size() >= kMaxEventTextBytes ||
            toAnim.Size() >= kMaxEventTextBytes) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::InvalidArgument, StringView("mix rule animation names must be non-empty and bounded"), 1u));
        }
        if (!IsFiniteFloat(durationSec) || durationSec < 0.0f) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::InvalidArgument, StringView("mix duration must be finite and non-negative"), 2u));
        }
        const float normalized = (durationSec == 0.0f) ? 0.0f : durationSec;

        for (uint32_t i = 0u; i < m_ruleCount; ++i) {
            if (m_rules[i].fromAnim.Equals(fromAnim) && m_rules[i].toAnim.Equals(toAnim)) {
                m_rules[i].durationSec = normalized;
                return Result<void>::Success();
            }
        }
        if (m_ruleCount >= kMaxMixRules) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::OutOfCapacity, StringView("SpineMixRuleTable rule capacity exceeded"), m_ruleCount));
        }
        SpineMixRule& dst = m_rules[m_ruleCount++];
        dst.fromAnim.Assign(fromAnim);
        dst.toAnim.Assign(toAnim);
        dst.durationSec = normalized;
        return Result<void>::Success();
    }

    [[nodiscard]] bool RemoveMixDuration(StringView fromAnim, StringView toAnim) noexcept {
        if (fromAnim.IsEmpty() || toAnim.IsEmpty()) {
            return false;
        }
        for (uint32_t i = 0u; i < m_ruleCount; ++i) {
            if (m_rules[i].fromAnim.Equals(fromAnim) && m_rules[i].toAnim.Equals(toAnim)) {
                for (uint32_t j = i + 1u; j < m_ruleCount; ++j) {
                    m_rules[j - 1u] = m_rules[j];
                }
                --m_ruleCount;
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] float QueryMixDuration(StringView fromAnim, StringView toAnim) const noexcept {
        if (!fromAnim.IsEmpty() && !toAnim.IsEmpty() && fromAnim.Size() < kMaxEventTextBytes &&
            toAnim.Size() < kMaxEventTextBytes) {
            for (uint32_t i = 0u; i < m_ruleCount; ++i) {
                if (m_rules[i].fromAnim.Equals(fromAnim) && m_rules[i].toAnim.Equals(toAnim)) {
                    return m_rules[i].durationSec;
                }
            }
        }
        return m_defaultMixDurationSec;
    }

    [[nodiscard]] bool HasExplicitRule(StringView fromAnim, StringView toAnim) const noexcept {
        if (fromAnim.IsEmpty() || toAnim.IsEmpty() || fromAnim.Size() >= kMaxEventTextBytes ||
            toAnim.Size() >= kMaxEventTextBytes) {
            return false;
        }
        for (uint32_t i = 0u; i < m_ruleCount; ++i) {
            if (m_rules[i].fromAnim.Equals(fromAnim) && m_rules[i].toAnim.Equals(toAnim)) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] uint32_t RuleCount() const noexcept { return m_ruleCount; }
    [[nodiscard]] static constexpr uint32_t MaxRules() noexcept { return kMaxMixRules; }

    [[nodiscard]] Span<const SpineMixRule> Rules() const noexcept {
        return Span<const SpineMixRule>(m_rules.Data(), m_ruleCount);
    }

    void ClearRules() noexcept { m_ruleCount = 0u; }

    void Reset() noexcept {
        m_defaultMixDurationSec = 0.0f;
        m_ruleCount = 0u;
    }

private:
    float m_defaultMixDurationSec = 0.0f;
    FixedArray<SpineMixRule, kMaxMixRules> m_rules{};
    uint32_t m_ruleCount = 0u;
};

// ---------------------------------------------------------------------------
// 2. Transactional Composite Equipment Skin Specification
// ---------------------------------------------------------------------------

struct SpineCompositeSkinSpec {
    FixedArray<SpineBoundedText, kMaxCompositeSkinLayers> layers{};
    uint32_t layerCount = 0u;

    void Clear() noexcept { layerCount = 0u; }

    [[nodiscard]] Result<void> AddLayer(StringView skinName) noexcept {
        if (skinName.IsEmpty() || skinName.Size() >= kMaxEventTextBytes) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::InvalidArgument, StringView("composite skin layer name must be non-empty and bounded"),
                layerCount));
        }
        if (layerCount >= kMaxCompositeSkinLayers) {
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::OutOfCapacity, StringView("composite skin layer limit exceeded"), layerCount));
        }
        layers[layerCount].Assign(skinName);
        ++layerCount;
        return Result<void>::Success();
    }

    [[nodiscard]] uint32_t LayerCount() const noexcept { return layerCount; }

    [[nodiscard]] StringView Layer(uint32_t index) const noexcept {
        return index < layerCount ? layers[index].View() : StringView{};
    }

    [[nodiscard]] bool ContainsLayer(StringView skinName) const noexcept {
        for (uint32_t i = 0u; i < layerCount; ++i) {
            if (layers[i].Equals(skinName)) {
                return true;
            }
        }
        return false;
    }
};

// ---------------------------------------------------------------------------
// 3. Deterministic Per-Step Named Animation Event Queue (bounded, zero-alloc)
// ---------------------------------------------------------------------------

struct SpineAnimationEvent {
    SpineBoundedText name{};
    int32_t intValue = 0;
    float floatValue = 0.0f;
    SpineBoundedText stringValue{};
    uint32_t trackIndex = 0u;
    float timeSec = 0.0f;
    uint32_t loopIndex = 0u;
    uint32_t sourceOrder = 0u;
    uint64_t playbackId = 0u;
    uint64_t advanceSeq = 0u;
    bool nameTruncated = false;
    bool stringTruncated = false;
};

class SpineAnimationEventQueue {
public:
    SpineAnimationEventQueue() noexcept = default;

    void Clear() noexcept {
        m_count = 0u;
        m_droppedCount = 0u;
    }

    [[nodiscard]] Result<void> Push(const SpineAnimationEvent& ev) noexcept {
        if (m_count >= kMaxAnimationEventsPerStep) {
            ++m_droppedCount;
            return Result<void>::Failure(MakeSpineError(
                ErrorCode::OutOfCapacity, StringView("SpineAnimationEventQueue capacity exceeded"), m_count));
        }
        m_events[m_count++] = ev;
        return Result<void>::Success();
    }

    [[nodiscard]] uint32_t Count() const noexcept { return m_count; }
    [[nodiscard]] uint32_t DroppedCount() const noexcept { return m_droppedCount; }
    [[nodiscard]] bool IsEmpty() const noexcept { return m_count == 0u; }
    [[nodiscard]] static constexpr uint32_t Capacity() noexcept { return kMaxAnimationEventsPerStep; }

    [[nodiscard]] Span<const SpineAnimationEvent> Events() const noexcept {
        return Span<const SpineAnimationEvent>(m_events.Data(), m_count);
    }

    [[nodiscard]] const SpineAnimationEvent& operator[](uint32_t index) const noexcept { return m_events[index]; }

    // Deterministic FIFO drain into caller-owned span; shifts any uncopied tail forward.
    [[nodiscard]] uint32_t Drain(Span<SpineAnimationEvent> outEvents) noexcept {
        const uint32_t toCopy = (static_cast<size_t>(m_count) < outEvents.Size())
                                    ? m_count
                                    : static_cast<uint32_t>(outEvents.Size());
        for (uint32_t i = 0u; i < toCopy; ++i) {
            outEvents[i] = m_events[i];
        }
        if (toCopy < m_count) {
            const uint32_t remaining = m_count - toCopy;
            for (uint32_t i = 0u; i < remaining; ++i) {
                m_events[i] = m_events[toCopy + i];
            }
            m_count = remaining;
        } else {
            m_count = 0u;
        }
        return toCopy;
    }

private:
    FixedArray<SpineAnimationEvent, kMaxAnimationEventsPerStep> m_events{};
    uint32_t m_count = 0u;
    uint32_t m_droppedCount = 0u;
};

// ---------------------------------------------------------------------------
// 4. Bone Socket World-Space Transform Query Output & Decomposition
// ---------------------------------------------------------------------------

struct SpineBoneSocketTransform {
    float x = 0.0f;
    float y = 0.0f;
    float rotationRad = 0.0f;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    bool active = false;
};

// Decomposes a live Spine bone's world transform (H * C * B * F) into Nova world-space
// (x, y, rotationRad, scaleX, scaleY). When flipYToDown is true, conjugating by F=diag(1,-1)
// maps an upright Spine Y-up bone frame cleanly to an upright Nova Y-down socket frame
// (so unflipped bones have scaleY > 0 and CCW Spine rotations negate to Y-down screen angles).
[[nodiscard]] inline Result<void> DecomposeBoneSocketTransform(const Transform2D& hostToTarget,
                                                               const Transform2D& spineToNova,
                                                               const Transform2D& boneSkeleton,
                                                               bool flipYToDown,
                                                               bool boneActive,
                                                               SpineBoneSocketTransform& outSocket) noexcept {
    if (!IsTransformFinite(hostToTarget) || !IsTransformFinite(spineToNova) || !IsTransformFinite(boneSkeleton)) {
        return Result<void>::Failure(MakeSpineError(
            ErrorCode::InvalidArgument, StringView("non-finite transform in bone socket query"), 1u));
    }

    const Transform2D frameAdjust =
        flipYToDown ? Transform2D(1.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f) : Transform2D::Identity();
    const Transform2D world = hostToTarget.Compose(spineToNova).Compose(boneSkeleton).Compose(frameAdjust);
    if (!IsTransformFinite(world)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::Overflow, StringView("non-finite composed bone socket transform"), 2u));
    }

    const Vec2 ex(world.m00, world.m10);
    const Vec2 ey(world.m01, world.m11);
    const float lenX = ex.Length();
    const float lenY = ey.Length();
    const float det = world.m00 * world.m11 - world.m10 * world.m01;

    float rot = 0.0f;
    if (lenX > 1e-6f) {
        rot = std::atan2(ex.y, ex.x);
    } else if (lenY > 1e-6f) {
        rot = std::atan2(-ey.x, ey.y);
    }
    if (!IsFiniteFloat(rot) || !IsFiniteFloat(lenX) || !IsFiniteFloat(lenY)) {
        return Result<void>::Failure(
            MakeSpineError(ErrorCode::Overflow, StringView("non-finite bone socket decomposition"), 3u));
    }

    outSocket.x = (world.m02 == 0.0f) ? 0.0f : world.m02;
    outSocket.y = (world.m12 == 0.0f) ? 0.0f : world.m12;
    outSocket.rotationRad = (rot == 0.0f) ? 0.0f : rot;
    outSocket.scaleX = (lenX == 0.0f) ? 0.0f : lenX;
    outSocket.scaleY = (det < 0.0f) ? -lenY : ((lenY == 0.0f) ? 0.0f : lenY);
    outSocket.active = boneActive;
    return Result<void>::Success();
}

// ---------------------------------------------------------------------------
// 5. Bounded Zero-Alloc Asset Name Table (Skeleton JSON -> P03 Key Mapping)
// ---------------------------------------------------------------------------

struct SpineNamedKeyEntry {
    SpineBoundedText name{};
    uint32_t key = 0u;
    bool ambiguous = false;
};

struct SpineAssetNameTable {
    FixedArray<SpineNamedKeyEntry, kMaxAssetNamedBones> bones{};
    uint32_t boneCount = 0u;
    FixedArray<SpineNamedKeyEntry, kMaxAssetNamedSkins> skins{};
    uint32_t skinCount = 0u;
    FixedArray<SpineNamedKeyEntry, kMaxAssetNamedAnimations> animations{};
    uint32_t animationCount = 0u;

    void Clear() noexcept {
        boneCount = 0u;
        skinCount = 0u;
        animationCount = 0u;
    }

    void SeedCanonicalDefaults() noexcept {
        Clear();
        AddEntry(bones, boneCount, kMaxAssetNamedBones, StringView("root"), 1u);
        AddEntry(bones, boneCount, kMaxAssetNamedBones, StringView("hand"), 2u);

        AddEntry(skins, skinCount, kMaxAssetNamedSkins, StringView("base"), 1u);
        AddEntry(skins, skinCount, kMaxAssetNamedSkins, StringView("armor.red"), 2u);
        AddEntry(skins, skinCount, kMaxAssetNamedSkins, StringView("weapon.iron"), 3u);
        AddEntry(skins, skinCount, kMaxAssetNamedSkins, StringView("default"), 4u);

        AddEntry(animations, animationCount, kMaxAssetNamedAnimations, StringView("attack"), 1u);
        AddEntry(animations, animationCount, kMaxAssetNamedAnimations, StringView("idle"), 2u);
        AddEntry(animations, animationCount, kMaxAssetNamedAnimations, StringView("run"), 3u);
        AddEntry(animations, animationCount, kMaxAssetNamedAnimations, StringView("sequence_cycle"), 4u);
    }

    [[nodiscard]] uint32_t FindBoneKey(StringView name) const noexcept {
        return FindUniqueKey(bones.Data(), boneCount, name);
    }
    [[nodiscard]] uint32_t FindSkinKey(StringView name) const noexcept {
        return FindUniqueKey(skins.Data(), skinCount, name);
    }
    [[nodiscard]] uint32_t FindAnimationKey(StringView name) const noexcept {
        return FindUniqueKey(animations.Data(), animationCount, name);
    }

    [[nodiscard]] StringView FindBoneName(uint32_t key) const noexcept {
        return FindUniqueName(bones.Data(), boneCount, key);
    }
    [[nodiscard]] StringView FindSkinName(uint32_t key) const noexcept {
        return FindUniqueName(skins.Data(), skinCount, key);
    }
    [[nodiscard]] StringView FindAnimationName(uint32_t key) const noexcept {
        return FindUniqueName(animations.Data(), animationCount, key);
    }

    // Extracts bone, skin, and animation names from Spine 4.2 JSON skeleton bytes
    // and computes exact P03 key mappings (marking collisions/shadowed entries fail-closed).
    void PopulateFromSkeletonBytes(Span<const uint8_t> skeletonBytes, bool isJson) noexcept {
        Clear();
        if (!isJson || skeletonBytes.IsEmpty()) {
            SeedCanonicalDefaults();
            return;
        }
        const char* cur = reinterpret_cast<const char*>(skeletonBytes.Data());
        const char* end = cur + skeletonBytes.Size();
        SkipWs(cur, end);
        if (cur >= end || *cur != '{') {
            // Synthetic placeholder JSON (e.g. ContractMock structural vectors).
            SeedCanonicalDefaults();
            return;
        }
        ++cur; // consume '{'

        while (cur < end) {
            SkipWs(cur, end);
            if (cur >= end || *cur == '}') {
                break;
            }
            if (*cur == ',') {
                ++cur;
                continue;
            }
            SpineBoundedText topKey{};
            bool keyTrunc = false;
            if (!ParseJsonString(cur, end, topKey, keyTrunc)) {
                break;
            }
            SkipWs(cur, end);
            if (cur >= end || *cur != ':') {
                break;
            }
            ++cur;
            SkipWs(cur, end);
            if (cur >= end) {
                break;
            }

            if (!keyTrunc && topKey.Equals(StringView("bones")) && *cur == '[') {
                ParseNamedObjectArray(cur, end, bones.Data(), boneCount, kMaxAssetNamedBones);
            } else if (!keyTrunc && topKey.Equals(StringView("skins"))) {
                if (*cur == '[') {
                    ParseNamedObjectArray(cur, end, skins.Data(), skinCount, kMaxAssetNamedSkins);
                } else if (*cur == '{') {
                    ParseObjectKeys(cur, end, skins.Data(), skinCount, kMaxAssetNamedSkins);
                } else {
                    SkipJsonValue(cur, end);
                }
            } else if (!keyTrunc && topKey.Equals(StringView("animations")) && *cur == '{') {
                ParseObjectKeys(cur, end, animations.Data(), animationCount, kMaxAssetNamedAnimations);
            } else {
                SkipJsonValue(cur, end);
            }
        }

        // Compute P03 bone keys matching MapBoneKey (spine_vendor_42_bridge.cpp):
        // "root"->1, "hand"->2, else boneIndex+1. Mark any key collision ambiguous.
        for (uint32_t i = 0u; i < boneCount; ++i) {
            if (bones[i].name.Equals(StringView("root"))) {
                bones[i].key = 1u;
            } else if (bones[i].name.Equals(StringView("hand"))) {
                bones[i].key = 2u;
            } else {
                bones[i].key = i + 1u;
            }
        }
        MarkDuplicateKeysAmbiguous(bones.Data(), boneCount);

        // Compute P03 skin keys matching ResolveSkin (spine_vendor_42_bridge.cpp):
        // "base"->1, "armor.red"->2, "weapon.iron"->3, "default"->4, else skinIndex+1 if not shadowed.
        bool hasBase = false;
        bool hasArmorRed = false;
        bool hasWeaponIron = false;
        bool hasDefault = false;
        for (uint32_t i = 0u; i < skinCount; ++i) {
            if (skins[i].name.Equals(StringView("base"))) hasBase = true;
            if (skins[i].name.Equals(StringView("armor.red"))) hasArmorRed = true;
            if (skins[i].name.Equals(StringView("weapon.iron"))) hasWeaponIron = true;
            if (skins[i].name.Equals(StringView("default"))) hasDefault = true;
        }
        for (uint32_t i = 0u; i < skinCount; ++i) {
            if (skins[i].name.Equals(StringView("base"))) {
                skins[i].key = 1u;
            } else if (skins[i].name.Equals(StringView("armor.red"))) {
                skins[i].key = 2u;
            } else if (skins[i].name.Equals(StringView("weapon.iron"))) {
                skins[i].key = 3u;
            } else if (skins[i].name.Equals(StringView("default"))) {
                skins[i].key = 4u;
            } else {
                const uint32_t candidate = i + 1u;
                const bool shadowed = (candidate == 1u && hasBase) || (candidate == 2u && hasArmorRed) ||
                                      (candidate == 3u && hasWeaponIron) || (candidate == 4u && hasDefault);
                if (shadowed) {
                    skins[i].key = 0u;
                    skins[i].ambiguous = true;
                } else {
                    skins[i].key = candidate;
                }
            }
        }
        MarkDuplicateKeysAmbiguous(skins.Data(), skinCount);

        // Compute P03 animation keys matching ResolveAnimation (spine_vendor_42_bridge.cpp):
        // "attack"->1, "idle"->2, "run"->3, "sequence_cycle"->4, else animIndex+1 if not shadowed.
        bool hasAttack = false;
        bool hasIdle = false;
        bool hasRun = false;
        bool hasSeq = false;
        for (uint32_t i = 0u; i < animationCount; ++i) {
            if (animations[i].name.Equals(StringView("attack"))) hasAttack = true;
            if (animations[i].name.Equals(StringView("idle"))) hasIdle = true;
            if (animations[i].name.Equals(StringView("run"))) hasRun = true;
            if (animations[i].name.Equals(StringView("sequence_cycle"))) hasSeq = true;
        }
        for (uint32_t i = 0u; i < animationCount; ++i) {
            if (animations[i].name.Equals(StringView("attack"))) {
                animations[i].key = 1u;
            } else if (animations[i].name.Equals(StringView("idle"))) {
                animations[i].key = 2u;
            } else if (animations[i].name.Equals(StringView("run"))) {
                animations[i].key = 3u;
            } else if (animations[i].name.Equals(StringView("sequence_cycle"))) {
                animations[i].key = 4u;
            } else {
                const uint32_t candidate = i + 1u;
                const bool shadowed = (candidate == 1u && hasAttack) || (candidate == 2u && hasIdle) ||
                                      (candidate == 3u && hasRun) || (candidate == 4u && hasSeq);
                if (shadowed) {
                    animations[i].key = 0u;
                    animations[i].ambiguous = true;
                } else {
                    animations[i].key = candidate;
                }
            }
        }
        MarkDuplicateKeysAmbiguous(animations.Data(), animationCount);
    }

private:
    template <size_t N>
    static void AddEntry(FixedArray<SpineNamedKeyEntry, N>& arr, uint32_t& count, uint32_t cap, StringView name,
                         uint32_t key) noexcept {
        if (count >= cap) {
            return;
        }
        SpineNamedKeyEntry& e = arr[count++];
        e.name.Assign(name);
        e.key = key;
        e.ambiguous = false;
    }

    [[nodiscard]] static uint32_t FindUniqueKey(const SpineNamedKeyEntry* entries, uint32_t count,
                                                StringView name) noexcept {
        if (name.IsEmpty() || name.Size() >= kMaxEventTextBytes) {
            return 0u;
        }
        for (uint32_t i = 0u; i < count; ++i) {
            if (entries[i].name.Equals(name)) {
                return entries[i].ambiguous ? 0u : entries[i].key;
            }
        }
        return 0u;
    }

    [[nodiscard]] static StringView FindUniqueName(const SpineNamedKeyEntry* entries, uint32_t count,
                                                   uint32_t key) noexcept {
        if (key == 0u) {
            return StringView{};
        }
        for (uint32_t i = 0u; i < count; ++i) {
            if (!entries[i].ambiguous && entries[i].key == key) {
                return entries[i].name.View();
            }
        }
        return StringView{};
    }

    static void MarkDuplicateKeysAmbiguous(SpineNamedKeyEntry* entries, uint32_t count) noexcept {
        for (uint32_t i = 0u; i < count; ++i) {
            if (entries[i].key == 0u) {
                continue;
            }
            for (uint32_t j = i + 1u; j < count; ++j) {
                if (entries[j].key == entries[i].key) {
                    entries[i].ambiguous = true;
                    entries[j].ambiguous = true;
                }
            }
        }
    }

    static void SkipWs(const char*& p, const char* end) noexcept {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
            ++p;
        }
    }

    [[nodiscard]] static bool ParseJsonString(const char*& p, const char* end, SpineBoundedText& out,
                                              bool& outTruncated) noexcept {
        out.Clear();
        outTruncated = false;
        if (p >= end || *p != '"') {
            return false;
        }
        ++p;
        char buf[kMaxEventTextBytes]{};
        uint32_t len = 0u;
        while (p < end) {
            const char c = *p++;
            if (c == '"') {
                buf[len] = '\0';
                out.Assign(StringView(buf, len));
                return true;
            }
            char emit = c;
            if (c == '\\') {
                if (p >= end) {
                    return false;
                }
                const char esc = *p++;
                switch (esc) {
                    case '"': emit = '"'; break;
                    case '\\': emit = '\\'; break;
                    case '/': emit = '/'; break;
                    case 'b': emit = '\b'; break;
                    case 'f': emit = '\f'; break;
                    case 'n': emit = '\n'; break;
                    case 'r': emit = '\r'; break;
                    case 't': emit = '\t'; break;
                    case 'u':
                        for (int k = 0; k < 4 && p < end; ++k) {
                            ++p;
                        }
                        emit = '?';
                        break;
                    default: emit = esc; break;
                }
            }
            if (len + 1u < kMaxEventTextBytes) {
                buf[len++] = emit;
            } else {
                outTruncated = true;
            }
        }
        return false;
    }

    static void SkipJsonString(const char*& p, const char* end) noexcept {
        if (p >= end || *p != '"') {
            return;
        }
        ++p;
        while (p < end) {
            const char c = *p++;
            if (c == '\\') {
                if (p < end) {
                    ++p;
                }
            } else if (c == '"') {
                return;
            }
        }
    }

    static void SkipJsonValue(const char*& p, const char* end) noexcept {
        SkipWs(p, end);
        if (p >= end) {
            return;
        }
        if (*p == '"') {
            SkipJsonString(p, end);
            return;
        }
        if (*p == '{' || *p == '[') {
            uint32_t depth = 0u;
            while (p < end) {
                const char c = *p;
                if (c == '"') {
                    SkipJsonString(p, end);
                    continue;
                }
                ++p;
                if (c == '{' || c == '[') {
                    ++depth;
                } else if (c == '}' || c == ']') {
                    if (depth > 0u) {
                        --depth;
                    }
                    if (depth == 0u) {
                        return;
                    }
                }
            }
            return;
        }
        while (p < end && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            ++p;
        }
    }

    static void ParseNamedObjectArray(const char*& p, const char* end, SpineNamedKeyEntry* outEntries,
                                      uint32_t& outCount, uint32_t maxEntries) noexcept {
        if (p >= end || *p != '[') {
            return;
        }
        ++p;
        while (p < end) {
            SkipWs(p, end);
            if (p >= end || *p == ']') {
                if (p < end) ++p;
                return;
            }
            if (*p == ',') {
                ++p;
                continue;
            }
            if (*p != '{') {
                SkipJsonValue(p, end);
                continue;
            }
            ++p; // consume '{'
            SpineBoundedText foundName{};
            bool hasName = false;
            bool nameTrunc = false;
            while (p < end) {
                SkipWs(p, end);
                if (p >= end || *p == '}') {
                    if (p < end) ++p;
                    break;
                }
                if (*p == ',') {
                    ++p;
                    continue;
                }
                SpineBoundedText field{};
                bool fieldTrunc = false;
                if (!ParseJsonString(p, end, field, fieldTrunc)) {
                    break;
                }
                SkipWs(p, end);
                if (p >= end || *p != ':') {
                    break;
                }
                ++p;
                SkipWs(p, end);
                if (!fieldTrunc && field.Equals(StringView("name")) && p < end && *p == '"') {
                    hasName = ParseJsonString(p, end, foundName, nameTrunc);
                } else {
                    SkipJsonValue(p, end);
                }
            }
            if (outCount < maxEntries) {
                SpineNamedKeyEntry& entry = outEntries[outCount++];
                entry = SpineNamedKeyEntry{};
                if (hasName && !nameTrunc) {
                    entry.name = foundName;
                } else {
                    entry.ambiguous = true;
                }
            }
        }
    }

    static void ParseObjectKeys(const char*& p, const char* end, SpineNamedKeyEntry* outEntries, uint32_t& outCount,
                                uint32_t maxEntries) noexcept {
        if (p >= end || *p != '{') {
            return;
        }
        ++p;
        while (p < end) {
            SkipWs(p, end);
            if (p >= end || *p == '}') {
                if (p < end) ++p;
                return;
            }
            if (*p == ',') {
                ++p;
                continue;
            }
            SpineBoundedText keyName{};
            bool keyTrunc = false;
            if (!ParseJsonString(p, end, keyName, keyTrunc)) {
                return;
            }
            SkipWs(p, end);
            if (p >= end || *p != ':') {
                return;
            }
            ++p;
            SkipJsonValue(p, end);
            if (outCount < maxEntries) {
                SpineNamedKeyEntry& entry = outEntries[outCount++];
                entry = SpineNamedKeyEntry{};
                if (!keyTrunc) {
                    entry.name = keyName;
                } else {
                    entry.ambiguous = true;
                }
            }
        }
    }
};

} // namespace nova::spine_2d
