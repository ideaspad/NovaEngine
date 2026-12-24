#pragma once

// P01 Presentation Common Protocol - Frozen Identity, Handles, Time & Fact Keys.
//
// Freezes RFC-0016 §4, components.md, time-events.md, and particle-runtime.md
// value identities in namespace nova::presentation::contract without colliding
// with existing Scene/Asset/Runtime2D symbols. Zero STL (ADR-0012).

#include "primitives.hpp"

namespace nova::presentation::contract {

inline constexpr uint16_t kPresentationProtocolMajor = 1u;
inline constexpr uint16_t kPresentationProtocolMinor = 0u;
inline constexpr uint32_t kPresentationProtocolVersion =
    (static_cast<uint32_t>(kPresentationProtocolMajor) << 16u) | static_cast<uint32_t>(kPresentationProtocolMinor);

// ============================================================================
// AssetGUID (Non-Zero 64-bit, Persisted as 16-char Lowercase Hex)
// ============================================================================

inline constexpr size_t kAssetGuidHexChars = 16u;

struct AssetGUID {
    uint64_t value = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0u; }
    [[nodiscard]] constexpr uint32_t HighWord() const noexcept { return static_cast<uint32_t>(value >> 32u); }
    [[nodiscard]] constexpr uint32_t LowWord() const noexcept { return static_cast<uint32_t>(value & 0xFFFFFFFFu); }

    [[nodiscard]] static constexpr AssetGUID FromHiLo(uint32_t highWord, uint32_t lowWord) noexcept {
        return AssetGUID{(static_cast<uint64_t>(highWord) << 32u) | static_cast<uint64_t>(lowWord)};
    }

    [[nodiscard]] constexpr bool operator==(const AssetGUID& other) const noexcept = default;
    [[nodiscard]] constexpr bool operator<(const AssetGUID& other) const noexcept { return value < other.value; }
};

static_assert(sizeof(AssetGUID) == 8u);
static_assert(alignof(AssetGUID) == 8u);
static_assert(std::is_trivially_copyable_v<AssetGUID>);
static_assert(std::is_standard_layout_v<AssetGUID>);
static_assert(!AssetGUID{}.IsValid());
static_assert(AssetGUID::FromHiLo(0x12345678u, 0x9ABCDEF0u).HighWord() == 0x12345678u);
static_assert(AssetGUID::FromHiLo(0x12345678u, 0x9ABCDEF0u).LowWord() == 0x9ABCDEF0u);

// Strictly parses 16 lowercase hexadecimal characters into a non-zero AssetGUID.
// Rejects uppercase ('A'-'F'), wrong length, prefixes ("0x"), and all-zeros.
[[nodiscard]] constexpr bool ParseAssetGuidHex(const char* text, size_t len, AssetGUID& out) noexcept {
    if (text == nullptr || len != kAssetGuidHexChars) {
        return false;
    }
    uint64_t acc = 0u;
    for (size_t i = 0u; i < kAssetGuidHexChars; ++i) {
        const int nib = HexNibbleLower(text[i]);
        if (nib < 0) {
            return false;
        }
        acc = (acc << 4u) | static_cast<uint64_t>(nib);
    }
    if (acc == 0u) {
        return false;
    }
    out = AssetGUID{acc};
    return true;
}

constexpr void FormatAssetGuidHex(AssetGUID guid, char outBuf[kAssetGuidHexChars + 1u]) noexcept {
    constexpr char kHex[17] = "0123456789abcdef";
    for (size_t i = 0u; i < kAssetGuidHexChars; ++i) {
        const uint32_t shift = static_cast<uint32_t>((kAssetGuidHexChars - 1u - i) * 4u);
        outBuf[i] = kHex[(guid.value >> shift) & 0xFu];
    }
    outBuf[kAssetGuidHexChars] = '\0';
}

struct AssetKey {
    AssetGUID guid{};
    uint32_t variant = 0u;
    uint32_t reserved = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return guid.IsValid() && reserved == 0u; }
    [[nodiscard]] constexpr bool operator==(const AssetKey& other) const noexcept = default;
    [[nodiscard]] constexpr bool Before(const AssetKey& other) const noexcept {
        return guid.value != other.guid.value ? guid.value < other.guid.value : variant < other.variant;
    }
};

static_assert(sizeof(AssetKey) == 16u);
static_assert(alignof(AssetKey) == 8u);
static_assert(offsetof(AssetKey, guid) == 0u);
static_assert(offsetof(AssetKey, variant) == 8u);
static_assert(offsetof(AssetKey, reserved) == 12u);
static_assert(std::is_trivially_copyable_v<AssetKey>);
static_assert(std::is_standard_layout_v<AssetKey>);
static_assert(!AssetKey{}.IsValid());

// ============================================================================
// EntityUUID (128-bit Non-Zero Identity + PrefabTree Mix64 v1 Derivation)
// ============================================================================

inline constexpr size_t kEntityUuidTextChars = 36u;

struct EntityUUID {
    uint64_t high = 0u;
    uint64_t low = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return high != 0u || low != 0u; }
    [[nodiscard]] constexpr bool operator==(const EntityUUID& other) const noexcept = default;
    [[nodiscard]] constexpr bool Before(const EntityUUID& other) const noexcept {
        return high != other.high ? high < other.high : low < other.low;
    }
};

static_assert(sizeof(EntityUUID) == 16u);
static_assert(alignof(EntityUUID) == 8u);
static_assert(offsetof(EntityUUID, high) == 0u);
static_assert(offsetof(EntityUUID, low) == 8u);
static_assert(std::is_trivially_copyable_v<EntityUUID>);
static_assert(std::is_standard_layout_v<EntityUUID>);
static_assert(!EntityUUID{}.IsValid());

// Parses canonical lowercase 8-4-4-4-12 UUID text into a non-zero EntityUUID.
[[nodiscard]] constexpr bool ParseEntityUuidText(const char* text, size_t len, EntityUUID& out) noexcept {
    if (text == nullptr || len != kEntityUuidTextChars) {
        return false;
    }
    if (text[8] != '-' || text[13] != '-' || text[18] != '-' || text[23] != '-') {
        return false;
    }
    uint64_t hi = 0u;
    uint64_t lo = 0u;
    size_t digitIdx = 0u;
    for (size_t i = 0u; i < kEntityUuidTextChars; ++i) {
        if (i == 8u || i == 13u || i == 18u || i == 23u) {
            continue;
        }
        const int nib = HexNibbleLower(text[i]);
        if (nib < 0) {
            return false;
        }
        if (digitIdx < 16u) {
            hi = (hi << 4u) | static_cast<uint64_t>(nib);
        } else {
            lo = (lo << 4u) | static_cast<uint64_t>(nib);
        }
        ++digitIdx;
    }
    if (hi == 0u && lo == 0u) {
        return false;
    }
    out = EntityUUID{hi, lo};
    return true;
}

constexpr void FormatEntityUuidText(EntityUUID id, char outBuf[kEntityUuidTextChars + 1u]) noexcept {
    constexpr char kHex[17] = "0123456789abcdef";
    size_t pos = 0u;
    for (size_t d = 0u; d < 32u; ++d) {
        if (d == 8u || d == 12u || d == 16u || d == 20u) {
            outBuf[pos++] = '-';
        }
        const uint64_t word = (d < 16u) ? id.high : id.low;
        const uint32_t shift = static_cast<uint32_t>((15u - (d % 16u)) * 4u);
        outBuf[pos++] = kHex[(word >> shift) & 0xFu];
    }
    outBuf[kEntityUuidTextChars] = '\0';
}

// Deterministic PrefabTree instance UUID derivation (components.md §UUID 推演与引用回填).
// Word stream: [uuidSalt, instanceId, rootAssetGuid, siteCount, sites[i].high, sites[i].low, ..., node.high, node.low]
inline constexpr uint64_t kPrefabUuidSeedHigh = UINT64_C(0x50544631); // "PTF1"
inline constexpr uint64_t kPrefabUuidSeedLow = UINT64_C(0x4e4f5641);  // "NOVA"

[[nodiscard]] constexpr EntityUUID DerivePrefabEntityUuid(uint64_t uuidSalt,
                                                          uint64_t instanceId,
                                                          AssetGUID rootAssetGuid,
                                                          const EntityUUID* siteChain,
                                                          uint32_t siteCount,
                                                          EntityUUID templateNodeUuid) noexcept {
    uint64_t h = kPrefabUuidSeedHigh;
    uint64_t l = kPrefabUuidSeedLow;
    const auto absorb = [&](uint64_t word) noexcept {
        h = Mix64(h ^ word);
        l = Mix64(l + word + h);
    };
    absorb(uuidSalt);
    absorb(instanceId);
    absorb(rootAssetGuid.value);
    absorb(static_cast<uint64_t>(siteCount));
    if (siteChain != nullptr) {
        for (uint32_t i = 0u; i < siteCount; ++i) {
            absorb(siteChain[i].high);
            absorb(siteChain[i].low);
        }
    }
    absorb(templateNodeUuid.high);
    absorb(templateNodeUuid.low);
    if (h == 0u && l == 0u) {
        l = 1u; // Never emit null sentinel UUID
    }
    return EntityUUID{h, l};
}

// ============================================================================
// WorldKey, EntityHandle, ComponentRef & PresentationHandle
// ============================================================================

inline constexpr uint64_t kMaxWorldGeneration = UINT64_MAX >> 16u;

struct WorldKey {
    uint64_t raw = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return raw != 0u && Slot() != 0u && Generation() != 0u; }
    [[nodiscard]] constexpr uint16_t Slot() const noexcept { return static_cast<uint16_t>(raw & 0xFFFFu); }
    [[nodiscard]] constexpr uint64_t Generation() const noexcept { return raw >> 16u; }

    [[nodiscard]] static constexpr WorldKey Pack(uint16_t slot, uint64_t generation) noexcept {
        if (slot == 0u || generation == 0u || generation > kMaxWorldGeneration) {
            return WorldKey{0u};
        }
        return WorldKey{(generation << 16u) | static_cast<uint64_t>(slot)};
    }

    [[nodiscard]] constexpr bool operator==(const WorldKey& other) const noexcept = default;
};

static_assert(sizeof(WorldKey) == 8u);
static_assert(alignof(WorldKey) == 8u);
static_assert(std::is_trivially_copyable_v<WorldKey>);
static_assert(std::is_standard_layout_v<WorldKey>);
static_assert(!WorldKey{}.IsValid());
static_assert(WorldKey::Pack(0u, 1u) == WorldKey{0u} && !WorldKey::Pack(0u, 1u).IsValid());
static_assert(WorldKey::Pack(1u, 0u) == WorldKey{0u} && !WorldKey::Pack(1u, 0u).IsValid());
static_assert(WorldKey::Pack(1u, kMaxWorldGeneration + 1u) == WorldKey{0u});
static_assert(WorldKey::Pack(0xFFFFu, kMaxWorldGeneration).IsValid());
static_assert(WorldKey::Pack(0xFFFFu, kMaxWorldGeneration).Slot() == 0xFFFFu);
static_assert(WorldKey::Pack(0xFFFFu, kMaxWorldGeneration).Generation() == kMaxWorldGeneration);

// Matches engine/scene/world/entity.hpp EntityHandle bit layout:
// [63..56]: 8-bit non-zero type tag, [55..32]: 24-bit non-zero generation, [31..0]: 32-bit slot index.
struct EntityHandle {
    uint64_t raw = 0u;

    static constexpr uint32_t kMaxGeneration = 0x00FFFFFFu;
    static constexpr uint32_t kMaxIndex = UINT32_MAX;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return raw != 0u && Generation() != 0u && TypeTag() != 0u;
    }
    [[nodiscard]] constexpr uint32_t Index() const noexcept { return static_cast<uint32_t>(raw & 0xFFFFFFFFu); }
    [[nodiscard]] constexpr uint32_t Generation() const noexcept {
        return static_cast<uint32_t>((raw >> 32u) & kMaxGeneration);
    }
    [[nodiscard]] constexpr uint8_t TypeTag() const noexcept { return static_cast<uint8_t>(raw >> 56u); }

    [[nodiscard]] static constexpr EntityHandle Pack(uint32_t index, uint32_t generation, uint8_t tag = 1u) noexcept {
        if (generation == 0u || generation > kMaxGeneration || tag == 0u) {
            return EntityHandle{0u};
        }
        return EntityHandle{(static_cast<uint64_t>(tag) << 56u) | (static_cast<uint64_t>(generation) << 32u) |
                            static_cast<uint64_t>(index)};
    }

    [[nodiscard]] constexpr bool operator==(const EntityHandle& other) const noexcept = default;
};

static_assert(sizeof(EntityHandle) == 8u);
static_assert(alignof(EntityHandle) == 8u);
static_assert(std::is_trivially_copyable_v<EntityHandle>);
static_assert(std::is_standard_layout_v<EntityHandle>);
static_assert(!EntityHandle{}.IsValid());
static_assert(EntityHandle::Pack(0u, 0u, 1u) == EntityHandle{0u});
static_assert(EntityHandle::Pack(0u, 1u, 0u) == EntityHandle{0u});
static_assert(EntityHandle::Pack(0u, EntityHandle::kMaxGeneration + 1u, 1u) == EntityHandle{0u});
static_assert(EntityHandle::Pack(UINT32_MAX, EntityHandle::kMaxGeneration, 0xFFu).IsValid());
static_assert(EntityHandle::Pack(UINT32_MAX, EntityHandle::kMaxGeneration, 0xFFu).Index() == UINT32_MAX);
static_assert(EntityHandle::Pack(UINT32_MAX, EntityHandle::kMaxGeneration, 0xFFu).Generation() ==
              EntityHandle::kMaxGeneration);
static_assert(EntityHandle::Pack(UINT32_MAX, EntityHandle::kMaxGeneration, 0xFFu).TypeTag() == 0xFFu);

struct EntityRef {
    WorldKey world{};
    EntityHandle local{};

    [[nodiscard]] constexpr bool IsValid() const noexcept { return world.IsValid() && local.IsValid(); }
    [[nodiscard]] constexpr bool MatchesWorld(WorldKey expectedWorld) const noexcept {
        return IsValid() && world == expectedWorld;
    }
    [[nodiscard]] constexpr bool operator==(const EntityRef& other) const noexcept = default;
};

static_assert(sizeof(EntityRef) == 16u);
static_assert(alignof(EntityRef) == 8u);
static_assert(offsetof(EntityRef, world) == 0u);
static_assert(offsetof(EntityRef, local) == 8u);
static_assert(std::is_trivially_copyable_v<EntityRef>);
static_assert(std::is_standard_layout_v<EntityRef>);
static_assert(!EntityRef{}.IsValid());

// Component stable identifiers & generation-checked slot reference (components.md §04).
using ComponentStableKey = uint64_t;
using TypeGUID = uint64_t;
using StableFieldId = uint64_t;

struct ComponentRef {
    EntityRef entity{};
    TypeGUID typeGuid = 0u;
    uint32_t slot = UINT32_MAX;
    uint32_t slotGeneration = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return entity.IsValid() && typeGuid != 0u && slot != UINT32_MAX && slotGeneration != 0u;
    }
    [[nodiscard]] constexpr bool MatchesWorld(WorldKey expectedWorld) const noexcept {
        return IsValid() && entity.world == expectedWorld;
    }
    [[nodiscard]] constexpr bool operator==(const ComponentRef& other) const noexcept = default;
};

static_assert(sizeof(ComponentRef) == 32u);
static_assert(alignof(ComponentRef) == 8u);
static_assert(offsetof(ComponentRef, entity) == 0u);
static_assert(offsetof(ComponentRef, typeGuid) == 16u);
static_assert(offsetof(ComponentRef, slot) == 24u);
static_assert(offsetof(ComponentRef, slotGeneration) == 28u);
static_assert(std::is_trivially_copyable_v<ComponentRef>);
static_assert(std::is_standard_layout_v<ComponentRef>);
static_assert(!ComponentRef{}.IsValid());
static_assert(ComponentRef{}.slot == UINT32_MAX);

enum class ObjectKind : uint16_t {
    Invalid = 0u,
    Entity = 1u,
    Component = 2u,
    EffectInstance = 3u,
    TweenInstance = 4u,
    SpineInstance = 5u,
    TrailInstance = 6u,
    Camera = 7u,
    RenderTarget = 8u,
    UiDocumentSlot = 9u,
    VisualOverlay = 10u,
    MaterialOverride = 11u,
    MaskScope = 12u,
    SocketBinding = 13u,
};

// Ephemeral presentation/runtime handle carrying full session + WorldKey + slot + generation + playGeneration.
// Never identified by name, raw pointer, or bare pool index alone (RFC-0016 §4).
struct PresentationHandle {
    uint64_t session = 0u;
    WorldKey world{};
    uint32_t slot = UINT32_MAX;
    uint32_t generation = 0u;
    uint32_t playGeneration = 0u;
    ObjectKind kind = ObjectKind::Invalid;
    uint16_t reserved = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return session != 0u && world.IsValid() && slot != UINT32_MAX && generation != 0u &&
               kind != ObjectKind::Invalid && reserved == 0u;
    }

    [[nodiscard]] constexpr bool MatchesSessionAndWorld(uint64_t expectedSession,
                                                        WorldKey expectedWorld) const noexcept {
        return IsValid() && session == expectedSession && world == expectedWorld;
    }

    [[nodiscard]] constexpr bool MatchesPlay(uint32_t expectedPlayGen) const noexcept {
        return IsValid() && playGeneration != 0u && playGeneration == expectedPlayGen;
    }

    [[nodiscard]] constexpr bool operator==(const PresentationHandle& other) const noexcept = default;
};

static_assert(sizeof(PresentationHandle) == 32u);
static_assert(alignof(PresentationHandle) == 8u);
static_assert(offsetof(PresentationHandle, session) == 0u);
static_assert(offsetof(PresentationHandle, world) == 8u);
static_assert(offsetof(PresentationHandle, slot) == 16u);
static_assert(offsetof(PresentationHandle, generation) == 20u);
static_assert(offsetof(PresentationHandle, playGeneration) == 24u);
static_assert(offsetof(PresentationHandle, kind) == 28u);
static_assert(offsetof(PresentationHandle, reserved) == 30u);
static_assert(std::is_trivially_copyable_v<PresentationHandle>);
static_assert(std::is_standard_layout_v<PresentationHandle>);
static_assert(!PresentationHandle{}.IsValid());
static_assert(PresentationHandle{}.slot == UINT32_MAX);

// Intra-batch temporary reference referring to an earlier creator command in the same batch.
// Must never be stored across frames or resolved across batches.
struct LocalTempRef {
    uint32_t batchOrdinal = UINT32_MAX;
    uint32_t reserved = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return batchOrdinal != UINT32_MAX && reserved == 0u; }
    [[nodiscard]] constexpr bool operator==(const LocalTempRef& other) const noexcept = default;
};

static_assert(sizeof(LocalTempRef) == 8u);
static_assert(alignof(LocalTempRef) == 4u);
static_assert(offsetof(LocalTempRef, batchOrdinal) == 0u);
static_assert(offsetof(LocalTempRef, reserved) == 4u);
static_assert(std::is_trivially_copyable_v<LocalTempRef>);
static_assert(std::is_standard_layout_v<LocalTempRef>);
static_assert(!LocalTempRef{}.IsValid());
static_assert(LocalTempRef{}.batchOrdinal == UINT32_MAX);

// ============================================================================
// Four Time Domains, Integer Substep Quantization & Fact Identity Keys
// ============================================================================

enum class ClockDomain : uint8_t {
    MonotonicWall = 0u,
    SimulationFixed = 1u,
    VisualFrame = 2u,
    UiUnscaled = 3u,
    InstanceLocal = 4u,
};

inline constexpr uint64_t kNsPerSecond = UINT64_C(1000000000);
inline constexpr uint32_t kFixedRateScaleDen = 1000000u; // 1.0x = 1,000,000 ppm (exact integer rate scaling)

struct StepDivModResult {
    uint64_t quotient = 0u;
    uint64_t remainder = 0u; // Remainder in [0, kNsPerSecond - 1]
    uint64_t expiryStepDelta = 0u;
    bool overflow = false;
};

// Exact integer time-to-step conversion (effect-cook.md §3.2):
// q, r = divmod(timeNs * stepHz, 1_000_000_000); expiryDelta = q + (r != 0 ? 1 : 0).
[[nodiscard]] constexpr StepDivModResult ComputeStepDivMod(uint64_t timeNs, uint16_t stepHz) noexcept {
    StepDivModResult out{};
    if (stepHz == 0u) {
        out.overflow = true;
        return out;
    }
    uint64_t prod = 0u;
    if (!CheckedMulU64(timeNs, static_cast<uint64_t>(stepHz), prod)) {
        out.overflow = true;
        return out;
    }
    out.quotient = prod / kNsPerSecond;
    out.remainder = prod % kNsPerSecond;
    const uint64_t extra = out.remainder != 0u ? 1u : 0u;
    if (!CheckedAddU64(out.quotient, extra, out.expiryStepDelta)) {
        out.overflow = true;
        return out;
    }
    return out;
}

struct SubstepPlanResult {
    uint64_t firstStep = 0u;      // Inclusive when executedSteps > 0
    uint64_t lastStep = 0u;       // Inclusive when executedSteps > 0
    uint64_t newRemainderNs = 0u; // Carried remainder (may hold backlog)
    uint32_t executedSteps = 0u;
    uint32_t pendingBacklogSteps = 0u;
    bool overflow = false;
    bool backlogExceeded = false;
};

// Shared deterministic local substep accumulator (time-events.md §3.3).
// stepDurationNs = h (> 0), maxSubstepsPerRound = M (> 0), maxBacklogSteps = cap (0 = unlimited).
[[nodiscard]] constexpr SubstepPlanResult ComputeLocalSubstepPlan(uint64_t prevRemainderNs,
                                                                  uint64_t scaledDeltaNs,
                                                                  uint64_t stepDurationNs,
                                                                  uint32_t maxSubstepsPerRound,
                                                                  uint64_t lastCompletedStep,
                                                                  uint32_t maxBacklogSteps = 0u) noexcept {
    SubstepPlanResult out{};
    if (stepDurationNs == 0u || maxSubstepsPerRound == 0u) {
        out.overflow = true;
        return out;
    }
    uint64_t totalNs = 0u;
    if (!CheckedAddU64(prevRemainderNs, scaledDeltaNs, totalNs)) {
        out.overflow = true;
        return out;
    }
    const uint64_t dueSteps = totalNs / stepDurationNs;
    const uint64_t exec64 =
        dueSteps < static_cast<uint64_t>(maxSubstepsPerRound) ? dueSteps : static_cast<uint64_t>(maxSubstepsPerRound);
    const uint64_t backlog64 = dueSteps - exec64;
    if (maxBacklogSteps != 0u && backlog64 > static_cast<uint64_t>(maxBacklogSteps)) {
        out.backlogExceeded = true;
        out.pendingBacklogSteps =
            backlog64 > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(backlog64);
        return out;
    }
    uint64_t consumedNs = 0u;
    if (!CheckedMulU64(exec64, stepDurationNs, consumedNs)) {
        out.overflow = true;
        return out;
    }
    uint64_t nextFirst = 0u;
    uint64_t nextLast = 0u;
    if (exec64 > 0u) {
        if (!CheckedAddU64(lastCompletedStep, 1u, nextFirst) ||
            !CheckedAddU64(lastCompletedStep, exec64, nextLast)) {
            out.overflow = true;
            return out;
        }
    }
    out.newRemainderNs = totalNs - consumedNs;
    out.executedSteps = static_cast<uint32_t>(exec64);
    out.pendingBacklogSteps = backlog64 > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(backlog64);
    out.firstStep = nextFirst;
    out.lastStep = nextLast;
    return out;
}

// Complete deterministic fact identity key (particle-runtime.md §2 & script-bridge.md §4).
// Tuple: (session, worldKey, tick, phase, producerOrder, sourceKey, ordinal, channel, subIndex).
struct FactKey {
    uint64_t session = 0u;
    WorldKey world{};
    uint64_t tick = 0u;
    uint64_t sourceKey = 0u;
    uint32_t producerOrder = 0u;
    uint32_t ordinal = 0u;
    uint16_t phase = 0u;
    uint16_t channel = 0u;
    uint32_t subIndex = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return session != 0u && world.IsValid(); }
    [[nodiscard]] constexpr bool operator==(const FactKey& other) const noexcept = default;

    [[nodiscard]] constexpr bool Before(const FactKey& other) const noexcept {
        if (session != other.session) return session < other.session;
        if (world.raw != other.world.raw) return world.raw < other.world.raw;
        if (tick != other.tick) return tick < other.tick;
        if (phase != other.phase) return phase < other.phase;
        if (producerOrder != other.producerOrder) return producerOrder < other.producerOrder;
        if (sourceKey != other.sourceKey) return sourceKey < other.sourceKey;
        if (ordinal != other.ordinal) return ordinal < other.ordinal;
        if (channel != other.channel) return channel < other.channel;
        return subIndex < other.subIndex;
    }
};

static_assert(sizeof(FactKey) == 48u);
static_assert(alignof(FactKey) == 8u);
static_assert(offsetof(FactKey, session) == 0u);
static_assert(offsetof(FactKey, world) == 8u);
static_assert(offsetof(FactKey, tick) == 16u);
static_assert(offsetof(FactKey, sourceKey) == 24u);
static_assert(offsetof(FactKey, producerOrder) == 32u);
static_assert(offsetof(FactKey, ordinal) == 36u);
static_assert(offsetof(FactKey, phase) == 40u);
static_assert(offsetof(FactKey, channel) == 42u);
static_assert(offsetof(FactKey, subIndex) == 44u);
static_assert(std::is_trivially_copyable_v<FactKey>);
static_assert(std::is_standard_layout_v<FactKey>);
static_assert(!FactKey{}.IsValid());

// World observation snapshot for presentation update rounds (time-events.md §2).
struct WorldObservation {
    uint64_t session = 0u;
    WorldKey world{};
    uint64_t lastCommittedTick = 0u;
    uint64_t kernelLifecycleGen = 0u;
    uint64_t presentationUpdateSeq = 0u;
    uint64_t monotonicWallDtNs = 0u;
    uint64_t fixedDtNs = 0u;
    uint64_t visualDtNs = 0u;
    uint64_t uiUnscaledDtNs = 0u;
    uint32_t flags = 0u; // bit 0: worldPaused, bit 1: resetBaseline, bit 2: exactStep
    uint32_t reserved = 0u;
};

static_assert(sizeof(WorldObservation) == 80u);
static_assert(alignof(WorldObservation) == 8u);
static_assert(offsetof(WorldObservation, session) == 0u);
static_assert(offsetof(WorldObservation, world) == 8u);
static_assert(offsetof(WorldObservation, lastCommittedTick) == 16u);
static_assert(offsetof(WorldObservation, kernelLifecycleGen) == 24u);
static_assert(offsetof(WorldObservation, presentationUpdateSeq) == 32u);
static_assert(offsetof(WorldObservation, monotonicWallDtNs) == 40u);
static_assert(offsetof(WorldObservation, fixedDtNs) == 48u);
static_assert(offsetof(WorldObservation, visualDtNs) == 56u);
static_assert(offsetof(WorldObservation, uiUnscaledDtNs) == 64u);
static_assert(offsetof(WorldObservation, flags) == 72u);
static_assert(offsetof(WorldObservation, reserved) == 76u);
static_assert(std::is_trivially_copyable_v<WorldObservation>);
static_assert(std::is_standard_layout_v<WorldObservation>);

// Stateful GPU/device advance identity key (time-events.md §5).
struct DeviceAdvanceKey {
    uint64_t deviceGeneration = 0u;
    WorldKey world{};
    uint32_t instanceSlot = UINT32_MAX;
    uint32_t instanceGeneration = 0u;
    uint32_t playGeneration = 0u;
    uint32_t emitterGroup = 0u;
    uint64_t firstStep = 0u;
    uint64_t lastStep = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return deviceGeneration != 0u && world.IsValid() && instanceSlot != UINT32_MAX && instanceGeneration != 0u &&
               playGeneration != 0u && firstStep <= lastStep;
    }
    [[nodiscard]] constexpr bool operator==(const DeviceAdvanceKey& other) const noexcept = default;
};

static_assert(sizeof(DeviceAdvanceKey) == 48u);
static_assert(alignof(DeviceAdvanceKey) == 8u);
static_assert(offsetof(DeviceAdvanceKey, deviceGeneration) == 0u);
static_assert(offsetof(DeviceAdvanceKey, world) == 8u);
static_assert(offsetof(DeviceAdvanceKey, instanceSlot) == 16u);
static_assert(offsetof(DeviceAdvanceKey, instanceGeneration) == 20u);
static_assert(offsetof(DeviceAdvanceKey, playGeneration) == 24u);
static_assert(offsetof(DeviceAdvanceKey, emitterGroup) == 28u);
static_assert(offsetof(DeviceAdvanceKey, firstStep) == 32u);
static_assert(offsetof(DeviceAdvanceKey, lastStep) == 40u);
static_assert(std::is_trivially_copyable_v<DeviceAdvanceKey>);
static_assert(std::is_standard_layout_v<DeviceAdvanceKey>);
static_assert(!DeviceAdvanceKey{}.IsValid());
static_assert(DeviceAdvanceKey{}.instanceSlot == UINT32_MAX);

} // namespace nova::presentation::contract
