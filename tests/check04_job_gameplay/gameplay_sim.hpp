#pragma once

#include <foundation.hpp>
#include <graph.hpp>
#include <jobs.hpp>
#include <snapshot/snapshot.hpp>
#include <tick/timeline.hpp>
#include <world/world.hpp>

#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#if !defined(__EMSCRIPTEN__) && !NOVA_SINGLE_THREADED
#include <thread>
#define NOVA_CHECK04_MT 1
#else
#define NOVA_CHECK04_MT 0
#endif

namespace nova::check04 {

inline constexpr uint32_t kActorCount = 513u; // 1 hero + 512 arena actors (odd boundary: 16*32 + 1)
inline constexpr uint32_t kWorldCapacity = 1024u;
inline constexpr uint32_t kChunkGrain = 32u;
inline constexpr uint32_t kChunkCount = (kActorCount - 1u) / kChunkGrain + 1u; // 17 chunks
inline constexpr uint32_t kTotalTicks = 60u;
inline constexpr uint32_t kPauseStartAfterTick = 30u;
inline constexpr uint32_t kPausedFrameCount = 5u;
inline constexpr uint32_t kResumeGuardFrames = 1u; // Timeline::Frame clears m_paused on the first unpaused frame.
inline constexpr uint32_t kTotalFrames = kTotalTicks + kPausedFrameCount + kResumeGuardFrames; // 66 frames
inline constexpr uint32_t kArenaHalfExtent = 4000u;
inline constexpr uint32_t kCollisionNeighborSpan = 48u;
inline constexpr uint32_t kDagNodeCount = 8u;
inline constexpr uint64_t kSessionId = UINT64_C(0xC404202612150001);
inline constexpr uint64_t kSimSeed = UINT64_C(0x5A17C404B17E0099);

inline constexpr uint32_t kSentinelValue = 0xDEADBEEFu;
inline constexpr jobs::Fact kSentinelFact{
    UINT64_C(0xCAFEBABE), 99u, 88u, UINT64_C(0x123456789ABCDEF0), 77u
};

// Component access masks for the 8-system gameplay DAG.
inline constexpr uint64_t kCompBins = UINT64_C(1) << 0;
inline constexpr uint64_t kCompHazard = UINT64_C(1) << 1;
inline constexpr uint64_t kCompPickup = UINT64_C(1) << 2;
inline constexpr uint64_t kCompSquad = UINT64_C(1) << 3;
inline constexpr uint64_t kCompThreat = UINT64_C(1) << 4;
inline constexpr uint64_t kCompScore = UINT64_C(1) << 5;
inline constexpr uint64_t kCompSummary = UINT64_C(1) << 6;

enum class ActorKind : uint8_t {
    Hero = 0,
    Hazard = 1,
    Chaser = 2,
    Pickup = 3,
    Drone = 4,
};

struct ActorState {
    uint32_t id = 0;
    int32_t x = 0;
    int32_t y = 0;
    int32_t vx = 0;
    int32_t vy = 0;
    int32_t hp = 100;
    int32_t energy = 50;
    uint32_t hits = 0;
    uint32_t pickups = 0;
    uint8_t kind = 0;
    uint8_t squad = 0;
    uint8_t alive = 1;
    uint8_t pad = 0;
};

struct StepDigest {
    uint64_t tick = 0;
    uint64_t sceneHash = 0;
    uint64_t simHash = 0;
    uint64_t combinedHash = 0;
    int32_t heroScore = 0;
    uint32_t aliveCount = 0;
    uint32_t canonicalBytes = 0;
};

struct TimingStats {
    uint64_t p50Us = 0;
    uint64_t p95Us = 0;
    uint64_t maxUs = 0;
    uint64_t meanUs = 0;
    uint64_t totalUs = 0;
};

struct RunReport {
    bool useScheduler = true;
    unsigned requestedWorkers = 0;
    unsigned actualWorkers = 0;
    uint64_t schedulerDispatches = 0;
    uint64_t totalClaimed = 0;
    uint64_t totalReturned = 0;
    uint64_t totalStolen = 0;
    uint64_t totalSleeps = 0;
    unsigned peakReady = 0;
    uint64_t totalControlPumps = 0;
    uint64_t totalConfirmedInputs = 0;
    uint32_t structuralDestroys = 0;
    uint32_t structuralReparents = 0;
    int32_t finalHeroScore = 0;
    uint32_t finalAliveCount = 0;
    uint64_t trajectoryHash = 0;
    uint64_t allocTotal = 0;
    uint64_t freeTotal = 0;
    uint64_t leakCount = 0;
    uint64_t leakBytes = 0;
    TimingStats frameTiming{};
    FixedArray<StepDigest, kTotalTicks> steps;
};

[[nodiscard]] inline uint64_t NowMicros() noexcept {
    timespec ts{};
#if defined(_MSC_VER)
    (void)timespec_get(&ts, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return static_cast<uint64_t>(ts.tv_sec) * UINT64_C(1000000) + static_cast<uint64_t>(ts.tv_nsec) / UINT64_C(1000);
}

inline void YieldWorker() noexcept {
#if NOVA_CHECK04_MT
    std::this_thread::yield();
#endif
}

inline void BusyWaitMicros(uint64_t durationUs) noexcept {
    const uint64_t start = NowMicros();
    while (NowMicros() - start < durationUs) {
        YieldWorker();
    }
}

[[nodiscard]] inline unsigned HardwareThreads() noexcept {
#if NOVA_CHECK04_MT
    return std::thread::hardware_concurrency();
#else
    return 1u;
#endif
}

[[nodiscard]] inline unsigned ExpectedWorkerCount(unsigned requested) noexcept {
#if NOVA_CHECK04_MT
    const unsigned hw = std::thread::hardware_concurrency();
    const unsigned avail = hw > 1u ? hw - 1u : 0u;
    unsigned capped = requested < avail ? requested : avail;
    if (capped > 8u) {
        capped = 8u;
    }
    return capped;
#else
    (void)requested;
    return 0u;
#endif
}

inline void FeedU32Le(uint64_t& hash, uint32_t v) noexcept {
    for (unsigned i = 0; i < 4u; ++i) {
        hash ^= static_cast<uint64_t>((v >> (i * 8u)) & 0xFFu);
        hash *= kFnvPrime64;
    }
}

inline void FeedU64Le(uint64_t& hash, uint64_t v) noexcept {
    for (unsigned i = 0; i < 8u; ++i) {
        hash ^= static_cast<uint64_t>((v >> (i * 8u)) & 0xFFu);
        hash *= kFnvPrime64;
    }
}

inline void SortU64Ascending(uint64_t* values, size_t count) noexcept {
    for (size_t i = 1; i < count; ++i) {
        const uint64_t key = values[i];
        size_t j = i;
        while (j > 0 && values[j - 1] > key) {
            values[j] = values[j - 1];
            --j;
        }
        values[j] = key;
    }
}

[[nodiscard]] inline TimingStats ComputeTimingStats(const uint64_t* samples, size_t count, AllocatorContext alloc) noexcept {
    TimingStats stats{};
    if (count == 0) {
        return stats;
    }
    Array<uint64_t> sorted(alloc);
    if (!sorted.Reserve(count)) {
        return stats;
    }
    uint64_t sum = 0;
    for (size_t i = 0; i < count; ++i) {
        (void)sorted.TryPushBack(samples[i]);
        sum += samples[i];
    }
    SortU64Ascending(sorted.Data(), sorted.Size());
    const size_t p50Idx = (count - 1u) * 50u / 100u;
    const size_t p95Idx = (count - 1u) * 95u / 100u;
    stats.p50Us = sorted.Data()[p50Idx];
    stats.p95Us = sorted.Data()[p95Idx];
    stats.maxUs = sorted.Data()[count - 1u];
    stats.totalUs = sum;
    stats.meanUs = sum / count;
    return stats;
}

[[nodiscard]] inline int32_t ClampI32(int32_t v, int32_t lo, int32_t hi) noexcept {
    return v < lo ? lo : (v > hi ? hi : v);
}

[[nodiscard]] inline EntityUUID MakeActorUuid(uint32_t actorIndex) noexcept {
    return EntityUUID{UINT64_C(0x0000000100000004), UINT64_C(1000) + static_cast<uint64_t>(actorIndex)};
}

[[nodiscard]] inline ReplayHeader MakeReplayHeader() noexcept {
    ReplayHeader h{};
    h.format = 1u;
    h.build = 4u;
    h.scriptMode = 0u;
    h.inputMap = 1u;
    h.algorithm = Pcg32::kAlgorithmVersion;
    h.hz = 100u;
    h.seed = UINT64_C(0x4E4F564100000004);
    h.stream = UINT64_C(0x5404000100000007);
    h.api = 1u;
    h.bundle = 1u;
    h.sceneHash = UINT64_C(0xC404100000000001);
    h.floatMode = 0u;
    return h;
}

[[nodiscard]] inline Result<InputLog> BuildDeterministicTrajectory() noexcept {
    InputLog log(MakeReplayHeader());
    // Submit out-of-order commands so InputLog canonical ordering is also exercised.
    for (uint32_t k = 0; k < 48u; ++k) {
        const uint32_t perm = (k * 17u + 5u) % 48u;
        const uint64_t targetTick = 1u + (perm * 59u) / 47u;
        const uint32_t sourceOrder = (perm % 3u) + 1u;
        const uint64_t sequence = static_cast<uint64_t>(perm) + 1u;
        const int32_t signedMag = ((perm & 1u) == 0u ? 1 : -1) * static_cast<int32_t>(7 + (perm % 19u));
        Result<void> rec = log.Record(ExternalCommand{targetTick, sourceOrder, sequence, signedMag});
        if (!rec) {
            return rec.GetError();
        }
    }
    return log;
}

inline void InitializeActors(Span<ActorState> actors) noexcept {
    Pcg32 rng(kSimSeed, UINT64_C(0x1111222233334445));
    for (uint32_t i = 0; i < actors.Size(); ++i) {
        ActorState& a = actors[i];
        a.id = i;
        a.alive = 1u;
        a.hits = 0u;
        a.pickups = 0u;
        a.pad = 0u;
        if (i == 0u) {
            a.kind = static_cast<uint8_t>(ActorKind::Hero);
            a.squad = 0u;
            a.x = 0;
            a.y = 0;
            a.vx = 12;
            a.vy = -8;
            a.hp = 500;
            a.energy = 100;
        } else {
            const uint32_t r0 = rng.NextU32();
            const uint32_t r1 = rng.NextU32();
            const uint32_t r2 = rng.NextU32();
            a.kind = static_cast<uint8_t>(1u + (i % 4u));
            a.squad = static_cast<uint8_t>(i % 8u);
            a.x = static_cast<int32_t>(r0 % 7001u) - 3500;
            a.y = static_cast<int32_t>(r1 % 7001u) - 3500;
            a.vx = static_cast<int32_t>((r2 & 0x3Fu)) - 32;
            a.vy = static_cast<int32_t>(((r2 >> 8u) & 0x3Fu)) - 32;
            a.hp = 80 + static_cast<int32_t>(i % 41u);
            a.energy = 20 + static_cast<int32_t>(i % 31u);
        }
    }
}

struct GameplayBatchContext {
    const ActorState* frozen = nullptr;
    ActorState* candidate = nullptr;
    uint32_t actorCount = 0;
    uint64_t tick = 0;
    int32_t inputImpulse = 0;
    uint32_t tickRandom = 0;
};

// Pure deterministic chunk kernel: reads only frozen snapshot, writes only to chunk-owned
// candidate[start..start+count) and outputs[0..count). No shared mutable RNG or side effects.
[[nodiscard]] inline Result<void> GameplayChunkTransform(void* rawCtx, unsigned /*chunkIndex*/, jobs::Chunk chunk,
                                                         Span<const uint32_t> indices, Span<jobs::Output> out) noexcept {
    const GameplayBatchContext& ctx = *static_cast<const GameplayBatchContext*>(rawCtx);
    const ActorState& hero = ctx.frozen[0];
    const int32_t bound = static_cast<int32_t>(kArenaHalfExtent);

    for (unsigned local = 0; local < chunk.count; ++local) {
        const uint32_t idx = indices[local];
        const ActorState& src = ctx.frozen[idx];
        ActorState dst = src;

        if (!src.alive) {
            ctx.candidate[idx] = dst;
            out[local].value = 0u;
            out[local].fact = jobs::Fact{ctx.tick, 1u, 1u, MakeActorUuid(idx).low, 0u};
            continue;
        }

        // Deterministic per-entity RNG bound strictly to (tick, entityId).
        Pcg32 localRng(kSimSeed ^ (ctx.tick * UINT64_C(0x9E3779B97F4A7C15)) ^ static_cast<uint64_t>(idx),
                       (static_cast<uint64_t>(idx) << 1u) | UINT64_C(1));
        const uint32_t jitter = localRng.NextU32();
        int32_t ax = static_cast<int32_t>(jitter % 9u) - 4;
        int32_t ay = static_cast<int32_t>((jitter >> 6u) % 9u) - 4;

        if (idx == 0u) {
            ax += ctx.inputImpulse * 2;
            ay -= ctx.inputImpulse;
        } else if (src.kind == static_cast<uint8_t>(ActorKind::Chaser)) {
            ax += (hero.x > src.x) ? 5 : -5;
            ay += (hero.y > src.y) ? 5 : -5;
        } else if (src.kind == static_cast<uint8_t>(ActorKind::Drone)) {
            const uint32_t leaderIdx = 1u + static_cast<uint32_t>(src.squad);
            const ActorState& leader = ctx.frozen[leaderIdx];
            ax += (leader.x > src.x) ? 3 : -3;
            ay += (leader.y > src.y) ? 3 : -3;
        } else if (src.kind == static_cast<uint8_t>(ActorKind::Hazard)) {
            ax += static_cast<int32_t>((ctx.tickRandom ^ idx) & 7u) - 3;
            ay += static_cast<int32_t>(((ctx.tickRandom >> 4u) ^ idx) & 7u) - 3;
        }

        dst.vx = ClampI32(src.vx + ax, -96, 96);
        dst.vy = ClampI32(src.vy + ay, -96, 96);
        dst.x = src.x + dst.vx;
        dst.y = src.y + dst.vy;

        if (dst.x < -bound) {
            dst.x = -bound + (-bound - dst.x);
            dst.vx = -dst.vx;
        } else if (dst.x > bound) {
            dst.x = bound - (dst.x - bound);
            dst.vx = -dst.vx;
        }
        if (dst.y < -bound) {
            dst.y = -bound + (-bound - dst.y);
            dst.vy = -dst.vy;
        } else if (dst.y > bound) {
            dst.y = bound - (dst.y - bound);
            dst.vy = -dst.vy;
        }

        // Spatial neighborhood collision, separation impulse, and 8-step LOS/raycast threat check.
        uint32_t hitCount = 0u;
        uint32_t pickupCount = 0u;
        int32_t sepX = 0;
        int32_t sepY = 0;
        uint32_t threatAccum = 0u;
        const uint32_t startNeighbor = (idx * 13u + static_cast<uint32_t>(ctx.tick) * 7u) % ctx.actorCount;
        for (uint32_t step = 0; step < kCollisionNeighborSpan; ++step) {
            const uint32_t otherIdx = (startNeighbor + step) % ctx.actorCount;
            if (otherIdx == idx) {
                continue;
            }
            const ActorState& other = ctx.frozen[otherIdx];
            if (!other.alive) {
                continue;
            }
            const int64_t dx = static_cast<int64_t>(dst.x) - static_cast<int64_t>(other.x);
            const int64_t dy = static_cast<int64_t>(dst.y) - static_cast<int64_t>(other.y);
            const int64_t distSq = dx * dx + dy * dy;
            if (distSq < INT64_C(260000)) {
                if (other.kind == static_cast<uint8_t>(ActorKind::Pickup)) {
                    ++pickupCount;
                } else {
                    ++hitCount;
                    sepX += (dx >= 0) ? 2 : -2;
                    sepY += (dy >= 0) ? 2 : -2;
                }
            }
            // Deterministic 6-step quantized segment threat probe against moving arena actors.
            for (int32_t ray = 1; ray <= 6; ++ray) {
                const int64_t px = static_cast<int64_t>(dst.x) + static_cast<int64_t>(dst.vx) * ray;
                const int64_t py = static_cast<int64_t>(dst.y) + static_cast<int64_t>(dst.vy) * ray;
                const int64_t rx = px - static_cast<int64_t>(other.x);
                const int64_t ry = py - static_cast<int64_t>(other.y);
                const int64_t rsq = rx * rx + ry * ry;
                if (rsq < INT64_C(180000)) {
                    threatAccum += static_cast<uint32_t>(7 - ray);
                }
            }
        }

        dst.x = ClampI32(dst.x + sepX, -bound, bound);
        dst.y = ClampI32(dst.y + sepY, -bound, bound);
        dst.hits = src.hits + hitCount;
        dst.pickups = src.pickups + pickupCount;
        dst.hp = ClampI32(src.hp - static_cast<int32_t>(hitCount) + static_cast<int32_t>(pickupCount * 2u), 1, 999);
        dst.energy = ClampI32(src.energy + static_cast<int32_t>((threatAccum & 7u)) - 2, 0, 250);

        ctx.candidate[idx] = dst;

        uint64_t packed = kFnvOffsetBasis64;
        FeedU32Le(packed, static_cast<uint32_t>(dst.x));
        FeedU32Le(packed, static_cast<uint32_t>(dst.y));
        FeedU32Le(packed, static_cast<uint32_t>(dst.hp));
        FeedU32Le(packed, dst.hits);
        FeedU32Le(packed, dst.pickups);
        FeedU32Le(packed, threatAccum);

        out[local].value = static_cast<uint32_t>(packed ^ (packed >> 32u));
        out[local].fact = jobs::Fact{ctx.tick, 1u, 1u, MakeActorUuid(idx).low, 0u};
    }
    return {};
}

struct GameplayDagContext {
    const ActorState* actors = nullptr;
    uint32_t actorCount = 0;
    uint64_t tick = 0;
    // Per-node isolated outputs (each DAG node writes ONLY to its own fields).
    uint32_t quadrantCounts[4]{};
    int32_t hazardDamage = 0;
    int32_t pickupBonus = 0;
    int32_t squadCohesion = 0;
    uint32_t threatDigest = 0;
    int32_t scorePhaseA = 0;
    int32_t scorePhaseB = 0;
    int32_t finalTickScoreDelta = 0;
    std::atomic<uint32_t> releaseCounts[jobs::kMaxNodes]{};
};

[[nodiscard]] inline Result<jobs::Plan> CompileGameplayDag(jobs::Chain& diag) noexcept {
    static const StringView kAfterBins[] = {"BroadphaseBin"};
    static const StringView kAfterHazardPickup[] = {"HazardCollision", "PickupCollision"};
    static const StringView kAfterScoreThreat[] = {"ScoreAccumB", "ThreatHeatmap"};

    // Note: ScoreAccumA (stableId=60) and ScoreAccumB (stableId=70) both write kCompScore
    // without an explicit after edge -> Compile must deterministically serialize 60 -> 70.
    const jobs::System systems[kDagNodeCount] = {
        {"BroadphaseBin", 10u, Stage::FixedUpdate, 0u, {0u, kCompBins, 0u, 0u}, {}},
        {"HazardCollision", 20u, Stage::FixedUpdate, 0u, {kCompBins, kCompHazard, 0u, 0u}, Span<const StringView>(kAfterBins, 1u)},
        {"PickupCollision", 30u, Stage::FixedUpdate, 0u, {kCompBins, kCompPickup, 0u, 0u}, Span<const StringView>(kAfterBins, 1u)},
        {"SquadFlocking", 40u, Stage::FixedUpdate, 0u, {kCompBins, kCompSquad, 0u, 0u}, Span<const StringView>(kAfterBins, 1u)},
        {"ThreatHeatmap", 50u, Stage::FixedUpdate, 0u, {kCompBins, kCompThreat, 0u, 0u}, Span<const StringView>(kAfterBins, 1u)},
        {"ScoreAccumA", 60u, Stage::FixedUpdate, 0u, {kCompHazard | kCompPickup, kCompScore, 0u, 0u}, Span<const StringView>(kAfterHazardPickup, 2u)},
        {"ScoreAccumB", 70u, Stage::FixedUpdate, 0u, {kCompSquad, kCompScore, 0u, 0u}, {}},
        {"CommitDigestPrep", 80u, Stage::FixedUpdate, 0u, {kCompScore | kCompThreat, kCompSummary, 0u, 0u}, Span<const StringView>(kAfterScoreThreat, 2u)},
    };
    return jobs::Compile(Span<const jobs::System>(systems, kDagNodeCount), diag, false);
}

[[nodiscard]] inline Result<void> GameplayDagWork(void* rawCtx, unsigned node) noexcept {
    GameplayDagContext& ctx = *static_cast<GameplayDagContext*>(rawCtx);
    switch (node) {
        case 0u: { // BroadphaseBin
            uint32_t q[4] = {0u, 0u, 0u, 0u};
            for (uint32_t i = 0; i < ctx.actorCount; ++i) {
                const ActorState& a = ctx.actors[i];
                if (!a.alive) {
                    continue;
                }
                const unsigned idx = (a.x >= 0 ? 1u : 0u) | (a.y >= 0 ? 2u : 0u);
                ++q[idx];
            }
            for (unsigned i = 0; i < 4u; ++i) {
                ctx.quadrantCounts[i] = q[i];
            }
            break;
        }
        case 1u: { // HazardCollision
            int32_t dmg = 0;
            for (uint32_t i = 1; i < ctx.actorCount; ++i) {
                const ActorState& a = ctx.actors[i];
                if (a.alive && a.kind == static_cast<uint8_t>(ActorKind::Hazard)) {
                    dmg += static_cast<int32_t>(a.hits & 7u);
                }
            }
            ctx.hazardDamage = dmg + static_cast<int32_t>(ctx.quadrantCounts[0] & 15u);
            break;
        }
        case 2u: { // PickupCollision
            int32_t bonus = 0;
            for (uint32_t i = 0; i < ctx.actorCount; ++i) {
                const ActorState& a = ctx.actors[i];
                if (a.alive) {
                    bonus += static_cast<int32_t>(a.pickups & 7u) * 3;
                }
            }
            ctx.pickupBonus = bonus + static_cast<int32_t>(ctx.quadrantCounts[1] & 15u);
            break;
        }
        case 3u: { // SquadFlocking
            int32_t coh = 0;
            for (uint32_t i = 1; i < ctx.actorCount; ++i) {
                const ActorState& a = ctx.actors[i];
                if (a.alive && a.kind == static_cast<uint8_t>(ActorKind::Drone)) {
                    coh += ((a.x + a.y) & 15);
                }
            }
            ctx.squadCohesion = coh + static_cast<int32_t>(ctx.quadrantCounts[2] & 15u);
            break;
        }
        case 4u: { // ThreatHeatmap
            uint64_t h = kFnvOffsetBasis64;
            for (unsigned q = 0; q < 4u; ++q) {
                FeedU32Le(h, ctx.quadrantCounts[q]);
            }
            for (uint32_t i = 0; i < ctx.actorCount; ++i) {
                if (ctx.actors[i].alive) {
                    FeedU32Le(h, static_cast<uint32_t>(ctx.actors[i].energy));
                }
            }
            ctx.threatDigest = static_cast<uint32_t>(h ^ (h >> 32u));
            break;
        }
        case 5u: { // ScoreAccumA
            ctx.scorePhaseA = ctx.pickupBonus * 2 - ctx.hazardDamage;
            break;
        }
        case 6u: { // ScoreAccumB (runs strictly after ScoreAccumA due to kCompScore write conflict)
            ctx.scorePhaseB = ctx.scorePhaseA + (ctx.squadCohesion / 4);
            break;
        }
        case 7u: { // CommitDigestPrep
            ctx.finalTickScoreDelta = ctx.scorePhaseB + static_cast<int32_t>(ctx.threatDigest & 31u);
            break;
        }
        default:
            return Error{ErrorCode::InvalidArgument, "Check04", "bad dag node", node};
    }
    return {};
}

inline void GameplayDagRelease(void* rawCtx, unsigned node) noexcept {
    GameplayDagContext& ctx = *static_cast<GameplayDagContext*>(rawCtx);
    ctx.releaseCounts[node].fetch_add(1u, std::memory_order_relaxed);
}

inline void SortFactsInPlace(Span<jobs::Fact> facts) noexcept {
    // Heap sort using exact Fact::Before order, zero allocations.
    const size_t n = facts.Size();
    auto sift = [&](size_t parent, size_t count) {
        const jobs::Fact root = facts[parent];
        while (parent < count / 2u) {
            size_t child = 2u * parent + 1u;
            if (child + 1u < count && facts[child].Before(facts[child + 1u])) {
                ++child;
            }
            if (!root.Before(facts[child])) {
                break;
            }
            facts[parent] = facts[child];
            parent = child;
        }
        facts[parent] = root;
    };
    for (size_t i = n / 2u; i > 0u; --i) {
        sift(i - 1u, n);
    }
    for (size_t end = n; end > 1u; --end) {
        const jobs::Fact top = facts[0];
        facts[0] = facts[end - 1u];
        facts[end - 1u] = top;
        sift(0u, end - 1u);
    }
}

[[nodiscard]] inline bool VerifyFactsSorted(Span<const jobs::Fact> facts) noexcept {
    for (size_t i = 1u; i < facts.Size(); ++i) {
        if (facts[i].Before(facts[i - 1u])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool ActorStatesEqual(const ActorState& a, const ActorState& b) noexcept {
    return a.id == b.id && a.x == b.x && a.y == b.y && a.vx == b.vx && a.vy == b.vy && a.hp == b.hp &&
           a.energy == b.energy && a.hits == b.hits && a.pickups == b.pickups && a.kind == b.kind &&
           a.squad == b.squad && a.alive == b.alive;
}

[[nodiscard]] inline bool VerifyActorArraysEqual(Span<const ActorState> a, Span<const ActorState> b) noexcept {
    if (a.Size() != b.Size()) {
        return false;
    }
    for (size_t i = 0u; i < a.Size(); ++i) {
        if (!ActorStatesEqual(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool VerifyU32ArraysEqual(Span<const uint32_t> a, Span<const uint32_t> b) noexcept {
    if (a.Size() != b.Size()) {
        return false;
    }
    for (size_t i = 0u; i < a.Size(); ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool VerifyFactArraysEqual(Span<const jobs::Fact> a, Span<const jobs::Fact> b) noexcept {
    if (a.Size() != b.Size()) {
        return false;
    }
    for (size_t i = 0u; i < a.Size(); ++i) {
        if (!(a[i] == b[i])) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] inline bool VerifyDagOutputsEqual(const GameplayDagContext& a, const GameplayDagContext& b) noexcept {
    for (unsigned i = 0u; i < 4u; ++i) {
        if (a.quadrantCounts[i] != b.quadrantCounts[i]) {
            return false;
        }
    }
    return a.hazardDamage == b.hazardDamage && a.pickupBonus == b.pickupBonus &&
           a.squadCohesion == b.squadCohesion && a.threatDigest == b.threatDigest &&
           a.scorePhaseA == b.scorePhaseA && a.scorePhaseB == b.scorePhaseB &&
           a.finalTickScoreDelta == b.finalTickScoreDelta;
}

[[nodiscard]] inline uint64_t HashSimulationState(Span<const ActorState> actors, Span<const uint32_t> batchValues,
                                                  Span<const jobs::Fact> sortedFacts, int32_t tickScoreDelta,
                                                  uint32_t threatDigest) noexcept {
    uint64_t h = kFnvOffsetBasis64;
    for (size_t i = 0; i < actors.Size(); ++i) {
        const ActorState& a = actors[i];
        FeedU32Le(h, a.id);
        FeedU32Le(h, static_cast<uint32_t>(a.x));
        FeedU32Le(h, static_cast<uint32_t>(a.y));
        FeedU32Le(h, static_cast<uint32_t>(a.vx));
        FeedU32Le(h, static_cast<uint32_t>(a.vy));
        FeedU32Le(h, static_cast<uint32_t>(a.hp));
        FeedU32Le(h, static_cast<uint32_t>(a.energy));
        FeedU32Le(h, a.hits);
        FeedU32Le(h, a.pickups);
        FeedU32Le(h, static_cast<uint32_t>(a.kind) | (static_cast<uint32_t>(a.squad) << 8u) |
                         (static_cast<uint32_t>(a.alive) << 16u));
    }
    for (size_t i = 0; i < batchValues.Size(); ++i) {
        FeedU32Le(h, batchValues[i]);
    }
    for (size_t i = 0; i < sortedFacts.Size(); ++i) {
        const jobs::Fact& f = sortedFacts[i];
        FeedU64Le(h, f.tick);
        FeedU32Le(h, f.phase);
        FeedU32Le(h, f.producerOrder);
        FeedU64Le(h, f.sourceKey);
        FeedU32Le(h, f.ordinal);
    }
    FeedU32Le(h, static_cast<uint32_t>(tickScoreDelta));
    FeedU32Le(h, threatDigest);
    return h;
}

} // namespace nova::check04
