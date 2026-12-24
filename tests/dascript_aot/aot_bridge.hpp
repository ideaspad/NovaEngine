#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nova::aot_test {

inline constexpr uint32_t kFrameWidth = 256u;
inline constexpr uint32_t kFrameHeight = 256u;
inline constexpr uint32_t kFrameBytes = kFrameWidth * kFrameHeight * 4u;
inline constexpr uint32_t kMaxEnemies = 6u;
inline constexpr uint32_t kMaxCoins = 5u;
inline constexpr uint32_t kMaxShots = 4u;
inline constexpr uint32_t kMaxParticles = 8u;
inline constexpr uint32_t kMaxSprites = 64u;

inline constexpr uint64_t kDefaultSeed = UINT64_C(0x20261215E02A0701);
inline constexpr uint64_t kDefaultWorldKey = UINT64_C(0x000000070000002A);
inline constexpr uint64_t kDefaultPlayerEntity = UINT64_C(0x0000000100000001);

inline constexpr int32_t kOk = 0;
inline constexpr int32_t kNotReady = -1;
inline constexpr int32_t kBadTick = -2;
inline constexpr int32_t kLayoutMismatch = -10;
inline constexpr int32_t kCompileFailed = -11;
inline constexpr int32_t kPolicyRejected = -12;
inline constexpr int32_t kScriptPanic = -20;
inline constexpr int32_t kMissingBinding = -40;
inline constexpr int32_t kStaleEntityHandle = -41;
inline constexpr int32_t kUnsupported = -50;

inline constexpr uint64_t kDigestOffsetBasis = UINT64_C(14695981039346656037);
inline constexpr uint64_t kDigestPrime = UINT64_C(1099511628211);
inline constexpr uint32_t kMaxRecordedSteps = 256u;

inline constexpr uint32_t kMismatchNone = 0u;
inline constexpr uint32_t kMismatchInitialState = 1u << 0;
inline constexpr uint32_t kMismatchStepCount = 1u << 1;
inline constexpr uint32_t kMismatchTick = 1u << 2;
inline constexpr uint32_t kMismatchRc = 1u << 3;
inline constexpr uint32_t kMismatchCanonicalState = 1u << 4;
inline constexpr uint32_t kMismatchScriptState = 1u << 5;
inline constexpr uint32_t kMismatchCanonicalBatch = 1u << 6;
inline constexpr uint32_t kMismatchScriptBatch = 1u << 7;
inline constexpr uint32_t kMismatchStepDigest = 1u << 8;
inline constexpr uint32_t kMismatchRollingDigest = 1u << 9;

enum class ScriptMode : uint8_t {
    Interpreter = 0,
    StandaloneAot = 1,
};

struct Uuid128 {
    uint64_t hi = 0u;
    uint64_t lo = 0u;

    [[nodiscard]] constexpr bool IsNull() const noexcept {
        return hi == 0u && lo == 0u;
    }

    [[nodiscard]] constexpr bool HasBothHalves() const noexcept {
        return hi != 0u && lo != 0u;
    }

    [[nodiscard]] constexpr bool operator==(const Uuid128& other) const noexcept {
        return hi == other.hi && lo == other.lo;
    }

    [[nodiscard]] constexpr bool operator!=(const Uuid128& other) const noexcept {
        return !(*this == other);
    }
};
static_assert(sizeof(Uuid128) == 16u);

struct EntityHandle {
    uint32_t index = 0u;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool IsNull() const noexcept {
        return index == 0u && generation == 0u;
    }

    [[nodiscard]] constexpr uint64_t ToU64() const noexcept {
        return (static_cast<uint64_t>(generation) << 32u) | static_cast<uint64_t>(index);
    }

    [[nodiscard]] static constexpr EntityHandle FromU64(uint64_t raw) noexcept {
        return EntityHandle{
            static_cast<uint32_t>(raw & UINT64_C(0xFFFFFFFF)),
            static_cast<uint32_t>((raw >> 32u) & UINT64_C(0xFFFFFFFF)),
        };
    }

    [[nodiscard]] constexpr bool operator==(const EntityHandle& other) const noexcept {
        return index == other.index && generation == other.generation;
    }

    [[nodiscard]] constexpr bool operator!=(const EntityHandle& other) const noexcept {
        return !(*this == other);
    }
};
static_assert(sizeof(EntityHandle) == 8u);

inline constexpr EntityHandle kNullEntityHandle{0u, 0u};

struct EnemyState {
    int32_t x = 0;
    int32_t y = 0;
    int32_t vx = 0;
    int32_t vy = 0;
    int32_t hp = 0;
    int32_t alive = 0;
    int32_t kind = 0;
    int32_t respawnTimer = 0;
};
static_assert(sizeof(EnemyState) == 32u);

struct CoinState {
    int32_t x = 0;
    int32_t y = 0;
    int32_t active = 0;
    int32_t value = 0;
};
static_assert(sizeof(CoinState) == 16u);

struct ShotState {
    int32_t x = 0;
    int32_t y = 0;
    int32_t vx = 0;
    int32_t vy = 0;
    int32_t active = 0;
    int32_t ttl = 0;
};
static_assert(sizeof(ShotState) == 24u);

struct ParticleState {
    int32_t x = 0;
    int32_t y = 0;
    int32_t vx = 0;
    int32_t vy = 0;
    int32_t ttl = 0;
    uint32_t colorRGBA = 0u;
};
static_assert(sizeof(ParticleState) == 24u);

struct alignas(8) GameState {
    uint64_t worldKey = 0u;
    uint64_t playerEntity = 0u;
    uint64_t rngState = 0u;
    uint64_t stateChecksum = 0u;
    int32_t tick = 0;
    int32_t score = 0;
    int32_t hp = 0;
    int32_t stamina = 0;
    int32_t dashCooldown = 0;
    int32_t shotCooldown = 0;
    int32_t combo = 0;
    int32_t coinsCollected = 0;
    int32_t enemiesHit = 0;
    int32_t status = 0;
    int32_t playerX = 0;
    int32_t playerY = 0;
    int32_t playerVx = 0;
    int32_t playerVy = 0;
    int32_t playerFacing = 0;
    int32_t flashTimer = 0;
    EnemyState enemies[kMaxEnemies]{};
    CoinState coins[kMaxCoins]{};
    ShotState shots[kMaxShots]{};
    ParticleState particles[kMaxParticles]{};
};
static_assert(sizeof(GameState) == 656u);
static_assert(alignof(GameState) == 8u);
static_assert(offsetof(GameState, worldKey) == 0u);
static_assert(offsetof(GameState, playerEntity) == 8u);
static_assert(offsetof(GameState, rngState) == 16u);
static_assert(offsetof(GameState, stateChecksum) == 24u);
static_assert(offsetof(GameState, tick) == 32u);
static_assert(offsetof(GameState, enemies) == 96u);
static_assert(offsetof(GameState, coins) == 288u);
static_assert(offsetof(GameState, shots) == 368u);
static_assert(offsetof(GameState, particles) == 464u);

struct RenderSpriteCmd {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float zDepth = 0.0f;
    float cornerRadius = 0.0f;
    uint32_t colorRGBA = 0u;
    int32_t sortingLayer = 0;
    int32_t zIndex = 0;
    int32_t blendMode = 0;
    uint32_t entityId = 0u;
    uint32_t reserved = 0u;
};
static_assert(sizeof(RenderSpriteCmd) == 48u);

struct alignas(8) RenderBatch {
    uint64_t batchChecksum = 0u;
    int32_t count = 0;
    uint32_t clearColorRGBA = 0u;
    RenderSpriteCmd items[kMaxSprites]{};
};
static_assert(sizeof(RenderBatch) == 3088u);
static_assert(alignof(RenderBatch) == 8u);
static_assert(offsetof(RenderBatch, batchChecksum) == 0u);
static_assert(offsetof(RenderBatch, count) == 8u);
static_assert(offsetof(RenderBatch, clearColorRGBA) == 12u);
static_assert(offsetof(RenderBatch, items) == 16u);

struct InputSample {
    int32_t moveX = 0;
    int32_t moveY = 0;
    int32_t action = 0;
};

struct BridgeInfo {
    ScriptMode mode = ScriptMode::Interpreter;
    const char* modeName = "";
    uint32_t gameStateSize = 0u;
    uint32_t renderBatchSize = 0u;
    uint32_t pointerSize = 0u;
    bool runtimeCompilerPresent = false;
};

struct StepDigest {
    int32_t tick = 0;
    int32_t rc = 0;
    uint64_t canonicalStateDigest = 0u;
    uint64_t scriptStateChecksum = 0u;
    uint64_t canonicalBatchDigest = 0u;
    uint64_t scriptBatchChecksum = 0u;
    uint64_t stepDigest = 0u;
    uint64_t rollingDigest = 0u;
};

struct StepDigestTrace {
    uint64_t initialStateDigest = 0u;
    uint64_t rollingDigest = kDigestOffsetBasis;
    uint32_t count = 0u;
    uint32_t totalRecorded = 0u;
    StepDigest steps[kMaxRecordedSteps]{};
};

struct StepDivergenceReport {
    bool identical = true;
    int32_t firstDivergentStepIndex = -1;
    int32_t firstDivergentTick = -1;
    uint32_t mismatchFlags = kMismatchNone;
    uint64_t lhsInitialStateDigest = 0u;
    uint64_t rhsInitialStateDigest = 0u;
    uint32_t lhsStepCount = 0u;
    uint32_t rhsStepCount = 0u;
    StepDigest lhs{};
    StepDigest rhs{};
};

struct BridgeEdgeCaseReport {
    bool passed = false;
    bool uuid128RoundTripOk = false;
    bool uuid128HighBitSensitiveOk = false;
    bool nullHandleRejectedOk = false;
    bool staleHandleRejectedOk = false;
    bool emptyWorldStepOk = false;
    bool unboundWorldRejectedOk = false;
    bool errorRollbackParityOk = false;
    uint64_t uuid128StepDigest = 0u;
    uint64_t emptyWorldRollingDigest = 0u;
    uint64_t summaryDigest = 0u;
};

// Explicit expected-divergence catalog for known upstream engine defects in unowned
// runtime_2d/template files (CORE-05/06/27/28). Kept disabled by default so default
// bridge runs verify the standalone bridge contract without mutating unowned files.
struct KnownEngineDivergence {
    const char* id;
    const char* upstreamRef;
    const char* engineLocation;
    const char* summary;
    bool enabledByDefault;
};

inline constexpr KnownEngineDivergence kKnownUpstreamDivergences[3] = {
    {
        "LINK-28-05",
        "CORE-05/CORE-06/CORE-28",
        "engine/runtime_2d/script_bridge_das.cpp:2295 & templates/web/runtime2d_nano_aot_module.das:2874",
        "world_find_nearest_entity truncates 128-bit entity Uuid to low 64 bits (uuid.low), losing high 64 bits and colliding when uuid.low==0",
        false,
    },
    {
        "DIV-28-01",
        "CORE-27/CORE-28",
        "engine/runtime_2d/script_bridge_das.cpp:1080 vs templates/web/runtime2d_nano_aot_module.das:936",
        "entity_custom(slot>=4) returns 0 silently in Interpreter while NanoAOT latches InvalidArgument world fault",
        false,
    },
    {
        "DIV-28-02..04",
        "CORE-06/CORE-28",
        "engine/runtime_2d/script_bridge_das.cpp:806 vs templates/web/runtime2d_nano_aot_module.das:2819",
        "ScriptEntitySnapshot omits meta.active, meta.layerMask, and Sprite2D pivot/extents compared to SceneWorld",
        false,
    },
};

[[nodiscard]] inline constexpr uint64_t DigestMixU8(uint64_t h, uint8_t v) noexcept {
    return (h ^ static_cast<uint64_t>(v)) * kDigestPrime;
}

[[nodiscard]] inline constexpr uint64_t DigestMixU32(uint64_t h, uint32_t v) noexcept {
    h = DigestMixU8(h, static_cast<uint8_t>(v & 0xFFu));
    h = DigestMixU8(h, static_cast<uint8_t>((v >> 8u) & 0xFFu));
    h = DigestMixU8(h, static_cast<uint8_t>((v >> 16u) & 0xFFu));
    h = DigestMixU8(h, static_cast<uint8_t>((v >> 24u) & 0xFFu));
    return h;
}

[[nodiscard]] inline constexpr uint64_t DigestMixI32(uint64_t h, int32_t v) noexcept {
    return DigestMixU32(h, static_cast<uint32_t>(v));
}

[[nodiscard]] inline constexpr uint64_t DigestMixU64(uint64_t h, uint64_t v) noexcept {
    h = DigestMixU32(h, static_cast<uint32_t>(v & UINT64_C(0xFFFFFFFF)));
    h = DigestMixU32(h, static_cast<uint32_t>((v >> 32u) & UINT64_C(0xFFFFFFFF)));
    return h;
}

[[nodiscard]] inline constexpr uint64_t DigestMixF32(uint64_t h, float v) noexcept {
    const uint32_t bits = __builtin_bit_cast(uint32_t, v);
    return DigestMixU32(h, bits);
}

[[nodiscard]] inline bool BytesEqual(const void* lhs, const void* rhs, size_t sizeBytes) noexcept {
    const uint8_t* a = static_cast<const uint8_t*>(lhs);
    const uint8_t* b = static_cast<const uint8_t*>(rhs);
    for (size_t i = 0u; i < sizeBytes; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

// Endian-independent, padding-free canonical digest across every GameState field.
[[nodiscard]] inline uint64_t ComputeCanonicalGameStateDigest(const GameState& state) noexcept {
    uint64_t h = kDigestOffsetBasis;
    h = DigestMixU64(h, state.worldKey);
    h = DigestMixU64(h, state.playerEntity);
    h = DigestMixU64(h, state.rngState);
    h = DigestMixU64(h, state.stateChecksum);
    h = DigestMixI32(h, state.tick);
    h = DigestMixI32(h, state.score);
    h = DigestMixI32(h, state.hp);
    h = DigestMixI32(h, state.stamina);
    h = DigestMixI32(h, state.dashCooldown);
    h = DigestMixI32(h, state.shotCooldown);
    h = DigestMixI32(h, state.combo);
    h = DigestMixI32(h, state.coinsCollected);
    h = DigestMixI32(h, state.enemiesHit);
    h = DigestMixI32(h, state.status);
    h = DigestMixI32(h, state.playerX);
    h = DigestMixI32(h, state.playerY);
    h = DigestMixI32(h, state.playerVx);
    h = DigestMixI32(h, state.playerVy);
    h = DigestMixI32(h, state.playerFacing);
    h = DigestMixI32(h, state.flashTimer);
    for (uint32_t i = 0u; i < kMaxEnemies; ++i) {
        const EnemyState& e = state.enemies[i];
        h = DigestMixI32(h, e.x);
        h = DigestMixI32(h, e.y);
        h = DigestMixI32(h, e.vx);
        h = DigestMixI32(h, e.vy);
        h = DigestMixI32(h, e.hp);
        h = DigestMixI32(h, e.alive);
        h = DigestMixI32(h, e.kind);
        h = DigestMixI32(h, e.respawnTimer);
    }
    for (uint32_t i = 0u; i < kMaxCoins; ++i) {
        const CoinState& c = state.coins[i];
        h = DigestMixI32(h, c.x);
        h = DigestMixI32(h, c.y);
        h = DigestMixI32(h, c.active);
        h = DigestMixI32(h, c.value);
    }
    for (uint32_t i = 0u; i < kMaxShots; ++i) {
        const ShotState& s = state.shots[i];
        h = DigestMixI32(h, s.x);
        h = DigestMixI32(h, s.y);
        h = DigestMixI32(h, s.vx);
        h = DigestMixI32(h, s.vy);
        h = DigestMixI32(h, s.active);
        h = DigestMixI32(h, s.ttl);
    }
    for (uint32_t i = 0u; i < kMaxParticles; ++i) {
        const ParticleState& p = state.particles[i];
        h = DigestMixI32(h, p.x);
        h = DigestMixI32(h, p.y);
        h = DigestMixI32(h, p.vx);
        h = DigestMixI32(h, p.vy);
        h = DigestMixI32(h, p.ttl);
        h = DigestMixU32(h, p.colorRGBA);
    }
    return h;
}

// Endian-independent, padding-free canonical digest across RenderBatch header + active sprites.
[[nodiscard]] inline uint64_t ComputeCanonicalRenderBatchDigest(const RenderBatch& batch) noexcept {
    uint64_t h = kDigestOffsetBasis;
    h = DigestMixU64(h, batch.batchChecksum);
    h = DigestMixI32(h, batch.count);
    h = DigestMixU32(h, batch.clearColorRGBA);
    const int32_t clampedCount =
        (batch.count > 0 && batch.count <= static_cast<int32_t>(kMaxSprites)) ? batch.count : 0;
    for (int32_t i = 0; i < clampedCount; ++i) {
        const RenderSpriteCmd& cmd = batch.items[i];
        h = DigestMixF32(h, cmd.x);
        h = DigestMixF32(h, cmd.y);
        h = DigestMixF32(h, cmd.w);
        h = DigestMixF32(h, cmd.h);
        h = DigestMixF32(h, cmd.zDepth);
        h = DigestMixF32(h, cmd.cornerRadius);
        h = DigestMixU32(h, cmd.colorRGBA);
        h = DigestMixI32(h, cmd.sortingLayer);
        h = DigestMixI32(h, cmd.zIndex);
        h = DigestMixI32(h, cmd.blendMode);
        h = DigestMixU32(h, cmd.entityId);
        h = DigestMixU32(h, cmd.reserved);
    }
    return h;
}

[[nodiscard]] inline StepDigest ComputeStepDigest(int32_t tick,
                                                  int32_t rc,
                                                  const GameState& state,
                                                  const RenderBatch& batch,
                                                  uint64_t prevRolling) noexcept {
    StepDigest d{};
    d.tick = tick;
    d.rc = rc;
    d.canonicalStateDigest = ComputeCanonicalGameStateDigest(state);
    d.scriptStateChecksum = state.stateChecksum;
    d.canonicalBatchDigest = ComputeCanonicalRenderBatchDigest(batch);
    d.scriptBatchChecksum = batch.batchChecksum;

    uint64_t sh = kDigestOffsetBasis;
    sh = DigestMixI32(sh, d.tick);
    sh = DigestMixI32(sh, d.rc);
    sh = DigestMixU64(sh, d.canonicalStateDigest);
    sh = DigestMixU64(sh, d.scriptStateChecksum);
    sh = DigestMixU64(sh, d.canonicalBatchDigest);
    sh = DigestMixU64(sh, d.scriptBatchChecksum);
    d.stepDigest = sh;
    d.rollingDigest = DigestMixU64(prevRolling, sh);
    return d;
}

inline void ResetTrace(StepDigestTrace& trace, uint64_t initialStateDigest) noexcept {
    trace.initialStateDigest = initialStateDigest;
    trace.rollingDigest = DigestMixU64(kDigestOffsetBasis, initialStateDigest);
    trace.count = 0u;
    trace.totalRecorded = 0u;
}

inline StepDigest RecordTraceStep(StepDigestTrace& trace,
                                  int32_t tick,
                                  int32_t rc,
                                  const GameState& state,
                                  const RenderBatch& batch) noexcept {
    const StepDigest digest = ComputeStepDigest(tick, rc, state, batch, trace.rollingDigest);
    trace.rollingDigest = digest.rollingDigest;
    if (trace.count < kMaxRecordedSteps) {
        trace.steps[trace.count] = digest;
        ++trace.count;
    }
    ++trace.totalRecorded;
    return digest;
}

// Compare two per-step traces (e.g. Interpreter vs Standalone AOT) and report the exact first divergent step.
[[nodiscard]] inline StepDivergenceReport CompareStepTraces(const StepDigestTrace& lhs,
                                                            const StepDigestTrace& rhs) noexcept {
    StepDivergenceReport report{};
    report.lhsInitialStateDigest = lhs.initialStateDigest;
    report.rhsInitialStateDigest = rhs.initialStateDigest;
    report.lhsStepCount = lhs.totalRecorded;
    report.rhsStepCount = rhs.totalRecorded;

    if (lhs.initialStateDigest != rhs.initialStateDigest) {
        report.identical = false;
        report.firstDivergentStepIndex = -2;
        report.firstDivergentTick = 0;
        report.mismatchFlags |= kMismatchInitialState;
        return report;
    }

    const uint32_t common = (lhs.count < rhs.count) ? lhs.count : rhs.count;
    for (uint32_t i = 0u; i < common; ++i) {
        const StepDigest& a = lhs.steps[i];
        const StepDigest& b = rhs.steps[i];
        uint32_t flags = kMismatchNone;
        if (a.tick != b.tick) {
            flags |= kMismatchTick;
        }
        if (a.rc != b.rc) {
            flags |= kMismatchRc;
        }
        if (a.canonicalStateDigest != b.canonicalStateDigest) {
            flags |= kMismatchCanonicalState;
        }
        if (a.scriptStateChecksum != b.scriptStateChecksum) {
            flags |= kMismatchScriptState;
        }
        if (a.canonicalBatchDigest != b.canonicalBatchDigest) {
            flags |= kMismatchCanonicalBatch;
        }
        if (a.scriptBatchChecksum != b.scriptBatchChecksum) {
            flags |= kMismatchScriptBatch;
        }
        if (a.stepDigest != b.stepDigest) {
            flags |= kMismatchStepDigest;
        }
        if (a.rollingDigest != b.rollingDigest) {
            flags |= kMismatchRollingDigest;
        }
        if (flags != kMismatchNone) {
            report.identical = false;
            report.firstDivergentStepIndex = static_cast<int32_t>(i);
            report.firstDivergentTick = a.tick;
            report.mismatchFlags = flags;
            report.lhs = a;
            report.rhs = b;
            return report;
        }
    }

    if (lhs.totalRecorded != rhs.totalRecorded || lhs.count != rhs.count) {
        report.identical = false;
        report.firstDivergentStepIndex = static_cast<int32_t>(common);
        report.firstDivergentTick =
            (common < lhs.count) ? lhs.steps[common].tick
                                 : ((common < rhs.count) ? rhs.steps[common].tick : -1);
        report.mismatchFlags |= kMismatchStepCount;
        if (common < lhs.count) {
            report.lhs = lhs.steps[common];
        }
        if (common < rhs.count) {
            report.rhs = rhs.steps[common];
        }
        return report;
    }

    if (lhs.rollingDigest != rhs.rollingDigest) {
        report.identical = false;
        report.firstDivergentStepIndex = static_cast<int32_t>(common);
        report.mismatchFlags |= kMismatchRollingDigest;
        return report;
    }

    report.identical = true;
    return report;
}

[[nodiscard]] inline int32_t ValidateActiveEntityHandle(const GameState& state,
                                                        EntityHandle expectedHandle) noexcept {
    if (state.worldKey == 0u || state.playerEntity == 0u || expectedHandle.IsNull()) {
        return kMissingBinding;
    }
    if (state.playerEntity != expectedHandle.ToU64()) {
        return kStaleEntityHandle;
    }
    return kOk;
}

inline void ClearDynamicWorldEntities(GameState& state) noexcept {
    for (uint32_t i = 0u; i < kMaxEnemies; ++i) {
        state.enemies[i] = EnemyState{};
    }
    for (uint32_t i = 0u; i < kMaxCoins; ++i) {
        state.coins[i] = CoinState{};
    }
    for (uint32_t i = 0u; i < kMaxShots; ++i) {
        state.shots[i] = ShotState{};
    }
    for (uint32_t i = 0u; i < kMaxParticles; ++i) {
        state.particles[i] = ParticleState{};
    }
}

namespace detail {

inline void AppendLiteral(char* buf, size_t cap, size_t& pos, const char* text) noexcept {
    if (!buf || cap == 0u || !text) {
        return;
    }
    while (*text != '\0' && pos + 1u < cap) {
        buf[pos++] = *text++;
    }
    buf[pos] = '\0';
}

inline void AppendI32(char* buf, size_t cap, size_t& pos, int32_t value) noexcept {
    if (!buf || cap == 0u) {
        return;
    }
    char tmp[16];
    size_t len = 0u;
    uint32_t mag = 0u;
    if (value < 0) {
        if (pos + 1u < cap) {
            buf[pos++] = '-';
        }
        mag = static_cast<uint32_t>(-(value + 1)) + 1u;
    } else {
        mag = static_cast<uint32_t>(value);
    }
    do {
        tmp[len++] = static_cast<char>('0' + (mag % 10u));
        mag /= 10u;
    } while (mag > 0u && len < sizeof(tmp));
    while (len > 0u && pos + 1u < cap) {
        buf[pos++] = tmp[--len];
    }
    buf[pos] = '\0';
}

inline void AppendHex64(char* buf, size_t cap, size_t& pos, uint64_t value) noexcept {
    static constexpr char kHex[16] = {'0', '1', '2', '3', '4', '5', '6', '7',
                                      '8', '9', 'a', 'b', 'c', 'd', 'e', 'f'};
    if (!buf || cap == 0u) {
        return;
    }
    for (int shift = 60; shift >= 0 && pos + 1u < cap; shift -= 4) {
        buf[pos++] = kHex[(value >> static_cast<unsigned>(shift)) & 0xFu];
    }
    buf[pos] = '\0';
}

} // namespace detail

// Zero-STL, zero-stdio formatter reporting exact first divergent step and digest pair.
[[nodiscard]] inline size_t FormatDivergenceSummary(const StepDivergenceReport& report,
                                                    char* outBuf,
                                                    size_t outBufSize) noexcept {
    if (!outBuf || outBufSize == 0u) {
        return 0u;
    }
    size_t pos = 0u;
    outBuf[0] = '\0';
    if (report.identical) {
        detail::AppendLiteral(outBuf, outBufSize, pos, "MATCH steps=");
        detail::AppendI32(outBuf, outBufSize, pos, static_cast<int32_t>(report.lhsStepCount));
        return pos;
    }
    detail::AppendLiteral(outBuf, outBufSize, pos, "DIVERGED step=");
    detail::AppendI32(outBuf, outBufSize, pos, report.firstDivergentStepIndex);
    detail::AppendLiteral(outBuf, outBufSize, pos, " tick=");
    detail::AppendI32(outBuf, outBufSize, pos, report.firstDivergentTick);
    detail::AppendLiteral(outBuf, outBufSize, pos, " flags=0x");
    detail::AppendHex64(outBuf, outBufSize, pos, static_cast<uint64_t>(report.mismatchFlags));
    detail::AppendLiteral(outBuf, outBufSize, pos, " lhsState=0x");
    detail::AppendHex64(outBuf, outBufSize, pos, report.lhs.canonicalStateDigest);
    detail::AppendLiteral(outBuf, outBufSize, pos, " rhsState=0x");
    detail::AppendHex64(outBuf, outBufSize, pos, report.rhs.canonicalStateDigest);
    detail::AppendLiteral(outBuf, outBufSize, pos, " lhsBatch=0x");
    detail::AppendHex64(outBuf, outBufSize, pos, report.lhs.canonicalBatchDigest);
    detail::AppendLiteral(outBuf, outBufSize, pos, " rhsBatch=0x");
    detail::AppendHex64(outBuf, outBufSize, pos, report.rhs.canonicalBatchDigest);
    return pos;
}

// Public C++ bridge interface implemented separately by:
//   - bridge_interp.cpp (daScript 0.6.6 full interpreter, libnova_das_full)
//   - bridge_aot.cpp    (daScript 0.6.6 Standalone AOT + libnova_das_nano)
// Public header carries ZERO daScript or STL includes (ADR-0012).
[[nodiscard]] BridgeInfo QueryScriptBridgeInfo() noexcept;
[[nodiscard]] int32_t InitializeScriptBridge(const char* scriptSource, uint32_t scriptLength) noexcept;
[[nodiscard]] int32_t ResetGameplay(GameState& state, uint64_t seed, uint64_t worldKey, uint64_t playerEntity) noexcept;
[[nodiscard]] int32_t ResetGameplayUuid128(GameState& state, uint64_t seed, Uuid128 worldAndPlayerUuid) noexcept;
[[nodiscard]] int32_t StepGameplay(GameState& state, int32_t tick, const InputSample& input, RenderBatch& batch) noexcept;
[[nodiscard]] int32_t StepGameplayWithHandleCheck(GameState& state,
                                                  int32_t tick,
                                                  const InputSample& input,
                                                  RenderBatch& batch,
                                                  EntityHandle expectedHandle) noexcept;
[[nodiscard]] int32_t TriggerScriptPanic(GameState& state) noexcept;
[[nodiscard]] int32_t VerifyPolicyGuard() noexcept;
[[nodiscard]] const StepDigestTrace& GetLastStepTrace() noexcept;
[[nodiscard]] StepDigest GetLastStepDigest() noexcept;
void ResetStepTrace() noexcept;
[[nodiscard]] BridgeEdgeCaseReport RunBridgeEdgeCaseSelfChecks() noexcept;
[[nodiscard]] BridgeEdgeCaseReport GetLastEdgeCaseReport() noexcept;
void ShutdownScriptBridge() noexcept;

// Shared deterministic edge-case battery executed identically by BOTH bridge_interp.cpp and bridge_aot.cpp.
[[nodiscard]] inline BridgeEdgeCaseReport ExecuteStandardBridgeEdgeCases() noexcept {
    BridgeEdgeCaseReport report{};
    uint64_t acc = kDigestOffsetBasis;

    // 1. 128-bit UUID round-trip with bit 63 set in BOTH halves + high-bit sensitivity check.
    {
        const Uuid128 uuidA{UINT64_C(0xFEDCBA9876543210), UINT64_C(0x89ABCDEF01234567)};
        const Uuid128 uuidB{uuidA.hi ^ (UINT64_C(1) << 63u), uuidA.lo};
        const Uuid128 uuidC{uuidA.hi, uuidA.lo ^ (UINT64_C(1) << 63u)};

        GameState stA{};
        GameState stB{};
        GameState stC{};
        RenderBatch bA{};
        RenderBatch bB{};
        RenderBatch bC{};
        const InputSample in{1, 0, 1};

        const int32_t rcResetA = ResetGameplayUuid128(stA, kDefaultSeed, uuidA);
        const int32_t rcStepA = (rcResetA == kOk) ? StepGameplay(stA, 1, in, bA) : rcResetA;
        const StepDigest digA = GetLastStepDigest();

        const int32_t rcResetB = ResetGameplayUuid128(stB, kDefaultSeed, uuidB);
        const int32_t rcStepB = (rcResetB == kOk) ? StepGameplay(stB, 1, in, bB) : rcResetB;
        const StepDigest digB = GetLastStepDigest();

        const int32_t rcResetC = ResetGameplayUuid128(stC, kDefaultSeed, uuidC);
        const int32_t rcStepC = (rcResetC == kOk) ? StepGameplay(stC, 1, in, bC) : rcResetC;
        const StepDigest digC = GetLastStepDigest();

        const bool preservedA = (rcResetA == kOk && rcStepA == kOk &&
                                 stA.worldKey == uuidA.hi && stA.playerEntity == uuidA.lo);
        const bool preservedB = (rcResetB == kOk && rcStepB == kOk &&
                                 stB.worldKey == uuidB.hi && stB.playerEntity == uuidB.lo);
        const bool preservedC = (rcResetC == kOk && rcStepC == kOk &&
                                 stC.worldKey == uuidC.hi && stC.playerEntity == uuidC.lo);

        // Null-half 128-bit UUIDs must be rejected with kMissingBinding without mutating state.
        GameState sentinel = stA;
        const int32_t rcZeroAll = ResetGameplayUuid128(sentinel, kDefaultSeed, Uuid128{0u, 0u});
        const int32_t rcZeroHi = ResetGameplayUuid128(sentinel, kDefaultSeed, Uuid128{0u, uuidA.lo});
        const int32_t rcZeroLo = ResetGameplayUuid128(sentinel, kDefaultSeed, Uuid128{uuidA.hi, 0u});
        const bool sentinelIntact = BytesEqual(&sentinel, &stA, sizeof(GameState));

        report.uuid128RoundTripOk = preservedA && preservedB && preservedC &&
                                    (rcZeroAll == kMissingBinding) &&
                                    (rcZeroHi == kMissingBinding) &&
                                    (rcZeroLo == kMissingBinding) &&
                                    sentinelIntact;
        report.uuid128HighBitSensitiveOk = preservedA && preservedB && preservedC &&
                                           (stA.stateChecksum != stB.stateChecksum) &&
                                           (stA.stateChecksum != stC.stateChecksum) &&
                                           (digA.canonicalStateDigest != digB.canonicalStateDigest) &&
                                           (digA.canonicalStateDigest != digC.canonicalStateDigest);
        report.uuid128StepDigest = digA.stepDigest;
        acc = DigestMixU64(acc, digA.stepDigest);
        acc = DigestMixU64(acc, digB.stepDigest);
        acc = DigestMixU64(acc, digC.stepDigest);
    }

    // 2. Null & stale entity handle checks + error rollback parity.
    {
        const EntityHandle liveHandle{17u, 3u};
        const EntityHandle staleGenLow{17u, 2u};
        const EntityHandle staleGenHigh{17u, 4u};
        const EntityHandle wrongIndex{18u, 3u};

        GameState st{};
        GameState sentinel{};
        sentinel.score = 777;
        const int32_t rcNullEntity = ResetGameplay(sentinel, kDefaultSeed, kDefaultWorldKey, kNullEntityHandle.ToU64());
        const int32_t rcNullWorld = ResetGameplay(sentinel, kDefaultSeed, 0u, liveHandle.ToU64());
        report.nullHandleRejectedOk = (rcNullEntity == kMissingBinding) &&
                                      (rcNullWorld == kMissingBinding) &&
                                      (sentinel.score == 777);

        bool staleOk = (ResetGameplay(st, kDefaultSeed, kDefaultWorldKey, liveHandle.ToU64()) == kOk);
        RenderBatch batch{};
        const InputSample moveIn{1, 0, 0};
        staleOk = staleOk && (StepGameplayWithHandleCheck(st, 1, moveIn, batch, liveHandle) == kOk);

        const GameState snap = st;
        const int32_t rcStaleLow = StepGameplayWithHandleCheck(st, 2, moveIn, batch, staleGenLow);
        const int32_t rcStaleHigh = StepGameplayWithHandleCheck(st, 2, moveIn, batch, staleGenHigh);
        const int32_t rcWrongIdx = StepGameplayWithHandleCheck(st, 2, moveIn, batch, wrongIndex);
        const int32_t rcNullCheck = StepGameplayWithHandleCheck(st, 2, moveIn, batch, kNullEntityHandle);
        const bool snapUnchanged = BytesEqual(&st, &snap, sizeof(GameState));
        staleOk = staleOk &&
                  (rcStaleLow == kStaleEntityHandle) &&
                  (rcStaleHigh == kStaleEntityHandle) &&
                  (rcWrongIdx == kStaleEntityHandle) &&
                  (rcNullCheck == kMissingBinding) &&
                  snapUnchanged;

        // Live handle must still advance cleanly after rejected stale-handle calls.
        staleOk = staleOk && (StepGameplayWithHandleCheck(st, 2, moveIn, batch, liveHandle) == kOk) && (st.tick == 2);
        report.staleHandleRejectedOk = staleOk;

        // Error rollback parity on kBadTick and mid-run cleared playerEntity.
        const GameState preBadTick = st;
        const int32_t rcBadTick = StepGameplay(st, 99, moveIn, batch);
        const bool badTickRollback = (rcBadTick == kBadTick) &&
                                     BytesEqual(&st, &preBadTick, sizeof(GameState)) &&
                                     (batch.count == 0) && (batch.batchChecksum == 0u);

        GameState revoked = st;
        revoked.playerEntity = 0u;
        const GameState preRevoked = revoked;
        const int32_t rcRevoked = StepGameplay(revoked, 3, moveIn, batch);
        const bool revokedRollback = (rcRevoked == kMissingBinding) &&
                                     BytesEqual(&revoked, &preRevoked, sizeof(GameState)) &&
                                     (batch.count == 0) && (batch.batchChecksum == 0u);
        report.errorRollbackParityOk = badTickRollback && revokedRollback;

        acc = DigestMixI32(acc, rcNullEntity);
        acc = DigestMixI32(acc, rcStaleLow);
        acc = DigestMixI32(acc, rcBadTick);
        acc = DigestMixI32(acc, rcRevoked);
        acc = DigestMixU64(acc, ComputeCanonicalGameStateDigest(st));
    }

    // 3. Empty world (zero active enemies/coins/shots/particles) + unbound zeroed world check.
    {
        GameState unbound{};
        RenderBatch unboundBatch{};
        const int32_t rcUnbound = StepGameplay(unbound, 1, InputSample{}, unboundBatch);
        const GameState zeroRef{};
        report.unboundWorldRejectedOk = (rcUnbound == kMissingBinding) &&
                                        BytesEqual(&unbound, &zeroRef, sizeof(GameState)) &&
                                        (unboundBatch.count == 0);

        GameState emptyState{};
        bool emptyOk = (ResetGameplay(emptyState, kDefaultSeed, kDefaultWorldKey, kDefaultPlayerEntity) == kOk);
        ClearDynamicWorldEntities(emptyState);
        ResetStepTrace();
        for (int32_t tick = 1; emptyOk && tick <= 4; ++tick) {
            RenderBatch emptyBatch{};
            const InputSample in{(tick % 2 == 0) ? 1 : -1, 0, 0};
            const int32_t rc = StepGameplay(emptyState, tick, in, emptyBatch);
            emptyOk = (rc == kOk) &&
                      (emptyState.tick == tick) &&
                      (emptyState.score == 0) &&
                      (emptyState.coinsCollected == 0) &&
                      (emptyState.enemiesHit == 0) &&
                      (emptyBatch.count > 0 && emptyBatch.count <= static_cast<int32_t>(kMaxSprites));
            for (uint32_t e = 0u; emptyOk && e < kMaxEnemies; ++e) {
                emptyOk = (emptyState.enemies[e].alive == 0);
            }
            for (uint32_t c = 0u; emptyOk && c < kMaxCoins; ++c) {
                emptyOk = (emptyState.coins[c].active == 0);
            }
        }
        const StepDigestTrace& emptyTrace = GetLastStepTrace();
        report.emptyWorldStepOk = emptyOk && (emptyTrace.count == 4u);
        report.emptyWorldRollingDigest = emptyTrace.rollingDigest;
        acc = DigestMixU64(acc, emptyTrace.rollingDigest);
    }

    report.summaryDigest = acc;
    report.passed = report.uuid128RoundTripOk &&
                    report.uuid128HighBitSensitiveOk &&
                    report.nullHandleRejectedOk &&
                    report.staleHandleRejectedOk &&
                    report.emptyWorldStepOk &&
                    report.unboundWorldRejectedOk &&
                    report.errorRollbackParityOk;
    return report;
}

} // namespace nova::aot_test
