#include "stress_support.hpp"

#include <math.h>
#include <new>
#include <prefab/prefab.hpp>
#include <snapshot/snapshot.hpp>
#include <stdio.h>
#include <string.h>
#include <world/world_sync.hpp>

namespace {

using namespace nova;
using namespace nova::stress;

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #__VA_ARGS__);                                     \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

constexpr EntityUUID MakeUuid(uint64_t hi, uint64_t lo) noexcept {
    return EntityUUID{hi == 0 && lo == 0 ? 1ULL : hi, lo};
}

constexpr Transform2D MakeDyadicTransform(uint32_t seed) noexcept {
    const int32_t tx = static_cast<int32_t>(seed % 33u) - 16;
    const int32_t ty = static_cast<int32_t>((seed / 33u) % 33u) - 16;
    const float sx = ((seed & 1u) != 0u) ? 1.0f : 1.5f;
    const float sy = ((seed & 2u) != 0u) ? 1.0f : 0.75f;
    const float sh = ((seed & 4u) != 0u) ? 0.25f : 0.0f;
    return Transform2D(sx, sh, static_cast<float>(tx) * 0.25f, 0.0f, sy, static_cast<float>(ty) * 0.25f);
}

bool TransformBitEqual(const Transform2D& a, const Transform2D& b) noexcept {
    return memcmp(&a, &b, sizeof(Transform2D)) == 0;
}

bool HierarchyNodeEqual(const HierarchyComponent& a, const HierarchyComponent& b) noexcept {
    return a.self == b.self && a.parent == b.parent && a.firstChild == b.firstChild &&
           a.prevSibling == b.prevSibling && a.nextSibling == b.nextSibling && a.depth == b.depth &&
           a.dirty == b.dirty && TransformBitEqual(a.local, b.local) &&
           TransformBitEqual(a.worldMatrix, b.worldMatrix);
}

bool AuditHierarchyInvariants(const SceneWorld& world, uint32_t expectedAlive) {
    const EntityRegistry& reg = world.Entities();
    const Hierarchy& tree = world.Tree();
    CHECK(reg.AliveCount() == expectedAlive);
    uint32_t counted = 0;
    for (unsigned i = 0; i < reg.HighWaterMark(); ++i) {
        const EntityHandle h = reg.At(i);
        if (!h.IsValid()) {
            continue;
        }
        ++counted;
        const HierarchyComponent* node = tree.Get(h);
        CHECK(node != nullptr && node->self == h);
        if (node->parent.IsValid()) {
            const HierarchyComponent* p = tree.Get(node->parent);
            CHECK(p != nullptr && reg.IsAlive(node->parent));
            CHECK(node->depth == static_cast<uint16_t>(p->depth + 1u));
            // Verify child appears in parent's sibling list.
            bool found = false;
            EntityHandle cur = p->firstChild;
            EntityHandle prev{};
            unsigned guard = 0;
            while (cur.IsValid()) {
                CHECK(++guard <= kMaxEntities);
                const HierarchyComponent* cnode = tree.Get(cur);
                CHECK(cnode != nullptr && cnode->parent == node->parent && cnode->prevSibling == prev);
                if (cur == h) {
                    found = true;
                }
                prev = cur;
                cur = cnode->nextSibling;
            }
            CHECK(found);
        } else {
            CHECK(node->depth == 0);
            CHECK(!node->prevSibling.IsValid() && !node->nextSibling.IsValid());
        }
        // Walk ancestors to assert acyclicity.
        EntityHandle anc = node->parent;
        unsigned steps = 0;
        while (anc.IsValid()) {
            CHECK(anc != h);
            CHECK(++steps <= kMaxEntities);
            const HierarchyComponent* anode = tree.Get(anc);
            CHECK(anode != nullptr);
            anc = anode->parent;
        }
    }
    CHECK(counted == expectedAlive);
    return true;
}

// ============================================================================
// SHA256-00: Verify built-in RFC 6234 SHA-256 self-test before hashing worlds
// ============================================================================
bool TestSha256SelfCheck(HeapAllocator&) {
    const uint8_t msg[3] = {'a', 'b', 'c'};
    const Sha256Digest digest = Sha256::Hash(Span<const uint8_t>(msg, 3));
    char hex[65]{};
    digest.ToHex(hex);
    CHECK(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    return true;
}

// ============================================================================
// MULTI-01 (Req 1): 8 Concurrent Independent Worlds Interleaved Create/Destroy
// Zero cross-talk across identical local EntityHandles, cross-world commands,
// completions, SnapshotReader leases across Stop()+reuse, and slot retirement.
// ============================================================================
bool TestMultiWorld8xIsolation(HeapAllocator& heap) {
    constexpr unsigned kWorldCount = 8;
    constexpr unsigned kEntitiesPerWorld = 24;
    constexpr unsigned kChurnRounds = 64;

    uint64_t crossRejects = 0;
    uint64_t worldsCreated = 0;
    uint64_t worldsStopped = 0;
    uint64_t snapshotsVerified = 0;

    {
        WorldManager manager(heap.Context(), 0x51A001ULL);
        WorldKey keys[kWorldCount]{};
        Unique<Timeline> timelines[kWorldCount]{};
        EntityHandle firstHandles[kWorldCount]{};
        EntityHandle childHandles[kWorldCount]{};
        uint32_t expectedTicks[kWorldCount]{};
        int32_t baseScores[kWorldCount]{};

        // 1. Fill all 8 slots concurrently; verify 9th fails with OutOfCapacity.
        for (unsigned w = 0; w < kWorldCount; ++w) {
            auto created = manager.Create();
            CHECK(created);
            keys[w] = created.Value();
            timelines[w] = MakeUnique<Timeline>(heap.Context(), heap.Context());
            CHECK(static_cast<bool>(timelines[w]));
            ++worldsCreated;
            CHECK((keys[w] & 0xFFFFu) == w + 1u);
            CHECK((keys[w] >> 16) == 1u);
        }
        CHECK(manager.Create().Code() == ErrorCode::OutOfCapacity);

        // 2. Spawn identical UUID sets in all 8 worlds so local EntityHandles
        // are bit-for-bit identical across all 8 worlds.
        for (unsigned w = 0; w < kWorldCount; ++w) {
            SceneWorld* world = manager.Find(keys[w]);
            CHECK(world != nullptr);
            baseScores[w] = static_cast<int32_t>(1000 * (w + 1));
            for (unsigned e = 0; e < kEntitiesPerWorld; ++e) {
                const EntityUUID id = MakeUuid(0xABCD0001ULL, static_cast<uint64_t>(e + 1));
                const int32_t score = baseScores[w] + static_cast<int32_t>(e);
                auto h = world->Spawn(id, {score, {}}, MakeDyadicTransform(w * 37u + e));
                CHECK(h);
                if (e == 0) {
                    firstHandles[w] = h.Value();
                } else if (e == 1) {
                    childHandles[w] = h.Value();
                } else {
                    const EntityHandle parent = world->Entities().At(e / 2u);
                    CHECK(world->SetParent(h.Value(), parent));
                }
            }
            CHECK(world->SetParent(childHandles[w], firstHandles[w]));
            CHECK(world->Refresh());
            CHECK(firstHandles[w] == firstHandles[0]);
            CHECK(childHandles[w] == childHandles[0]);

            // Configure distinct ReplayHeader / PRNG seeds & step distinct tick counts.
            ReplayHeader hdr;
            hdr.seed = 100ULL + w;
            hdr.stream = 11ULL + w * 2ULL;
            InputLog log(hdr);
            CHECK(log.Record({1, w + 1u, 1, static_cast<int32_t>(w + 10)}));
            CHECK(timelines[w]->Configure(hdr, log, false));
            timelines[w]->SetVelocity(static_cast<int32_t>(w) - 3);
            const uint32_t steps = w + 1u;
            CHECK(timelines[w]->StepFixedTicks(*world, steps));
            expectedTicks[w] = steps;
        }

        // 3. Exhaustive 8 x 7 = 56 cross-world contamination negative matrix.
        for (unsigned i = 0; i < kWorldCount; ++i) {
            SceneWorld& wi = *manager.Find(keys[i]);
            auto reqI = manager.Request({keys[i], firstHandles[i]}, 1);
            CHECK(reqI);
            for (unsigned j = 0; j < kWorldCount; ++j) {
                if (i == j) {
                    continue;
                }
                SceneWorld& wj = *manager.Find(keys[j]);
                // Cross-world Destroy must fail cleanly.
                CHECK(wi.Destroy({keys[j], firstHandles[j]}).Code() == ErrorCode::InvalidHandle);
                ++crossRejects;
                // Cross-world DeferParent (both directions) must fail cleanly.
                CHECK(wi.DeferParent({keys[i], childHandles[i]}, {keys[j], firstHandles[j]}).Code() ==
                      ErrorCode::InvalidHandle);
                ++crossRejects;
                CHECK(wi.DeferParent({keys[j], childHandles[j]}, {keys[i], firstHandles[i]}).Code() ==
                      ErrorCode::InvalidHandle);
                ++crossRejects;
                // Completion hijacked to target world j must fail cleanly.
                Completion spoof = reqI.Value();
                spoof.ref.world = keys[j];
                spoof.score = -99999;
                CHECK(!manager.Complete(spoof));
                ++crossRejects;
                // Wrong session completion must fail with CrossContext.
                Completion badSession = reqI.Value();
                ++badSession.session;
                CHECK(manager.Complete(badSession).Code() == ErrorCode::CrossContext);
                ++crossRejects;
                CHECK(wj.Data(firstHandles[j])->score == baseScores[j]);
            }
            // Legitimate completion on world i succeeds once and rejects replay.
            Completion valid = reqI.Value();
            valid.score = baseScores[i] + 500;
            CHECK(manager.Complete(valid));
            CHECK(manager.Complete(valid).Code() == ErrorCode::StaleLease);
            baseScores[i] += 500;
            CHECK(wi.Data(firstHandles[i])->score == baseScores[i]);
        }

        // 4. Interleaved create/destroy churn across all 8 slots (64 rounds) while
        // holding SnapshotReaders across Stop() and slot reuse.
        Pcg32 rng(0x88881234ULL, 17);
        for (unsigned round = 0; round < kChurnRounds; ++round) {
            const unsigned victimSlot = rng.NextU32() % kWorldCount;
            const unsigned siblingSlot = (victimSlot + 1u + (rng.NextU32() % (kWorldCount - 1u))) % kWorldCount;
            const WorldKey oldKey = keys[victimSlot];
            const uint64_t oldGen = oldKey >> 16;

            SceneWorld* victim = manager.Find(oldKey);
            CHECK(victim != nullptr);
            auto snapBefore = victim->ReadSnapshot();
            CHECK(snapBefore);
            const int32_t expectedOldScore = baseScores[victimSlot];
            const uint32_t expectedOldCount = victim->Entities().AliveCount();
            auto staleReq = manager.Request({oldKey, firstHandles[victimSlot]}, round + 100ULL);
            CHECK(staleReq);

            // Step sibling BEFORE stopping victim.
            SceneWorld* sibling = manager.Find(keys[siblingSlot]);
            CHECK(sibling != nullptr);
            CHECK(timelines[siblingSlot]->StepFixedTicks(*sibling, 1));
            ++expectedTicks[siblingSlot];

            // Hold reader alive across Stop() and immediate slot recreation.
            {
                SnapshotReader reader = std::move(snapBefore.Value());
                CHECK(manager.Stop(oldKey));
                ++worldsStopped;
                CHECK(manager.Find(oldKey) == nullptr);
                CHECK(manager.Stop(oldKey).Code() == ErrorCode::InvalidHandle);

                // Recreate into the freed slot; verify generation strictly incremented.
                auto recreated = manager.Create();
                CHECK(recreated);
                const WorldKey newKey = recreated.Value();
                ++worldsCreated;
                CHECK((newKey & 0xFFFFu) == (oldKey & 0xFFFFu));
                CHECK((newKey >> 16) == oldGen + 1ULL);
                keys[victimSlot] = newKey;

                SceneWorld* fresh = manager.Find(newKey);
                CHECK(fresh != nullptr && fresh->Entities().AliveCount() == 0);
                baseScores[victimSlot] = static_cast<int32_t>(50000 + round * 13u + victimSlot);
                for (unsigned e = 0; e < 8; ++e) {
                    const EntityUUID id = MakeUuid(0xBEEF0000ULL + round, e + 1u);
                    auto h = fresh->Spawn(id, {baseScores[victimSlot] + static_cast<int32_t>(e), {}},
                                          MakeDyadicTransform(round * 19u + e));
                    CHECK(h);
                    if (e == 0) {
                        firstHandles[victimSlot] = h.Value();
                    } else if (e == 1) {
                        childHandles[victimSlot] = h.Value();
                    }
                }
                CHECK(fresh->SetParent(childHandles[victimSlot], firstHandles[victimSlot]));
                CHECK(fresh->Refresh());
                timelines[victimSlot] = MakeUnique<Timeline>(heap.Context(), heap.Context());
                CHECK(static_cast<bool>(timelines[victimSlot]));
                expectedTicks[victimSlot] = 0;

                // Old completion & old WorldKey Destroy must be rejected on reused slot!
                Completion late = staleReq.Value();
                late.score = -7777;
                CHECK(manager.Complete(late).Code() == ErrorCode::InvalidHandle);
                ++crossRejects;
                CHECK(fresh->Destroy({oldKey, firstHandles[victimSlot]}).Code() == ErrorCode::InvalidHandle);
                ++crossRejects;
                CHECK(fresh->Data(firstHandles[victimSlot])->score == baseScores[victimSlot]);

                // SnapshotReader still sees the immutable pre-Stop snapshot!
                CHECK(reader.Rows().Size() == expectedOldCount);
                CHECK(reader.Rows()[0].data.score == expectedOldScore);
                ++snapshotsVerified;
            }

            // Verify all 8 active worlds remain mutually isolated with exact state.
            for (unsigned w = 0; w < kWorldCount; ++w) {
                SceneWorld* ptr = manager.Find(keys[w]);
                CHECK(ptr != nullptr);
                CHECK(ptr->Key() == keys[w]);
                CHECK(timelines[w]->State().tick == expectedTicks[w]);
                CHECK(ptr->Data(firstHandles[w]) != nullptr);
                CHECK(ptr->Data(firstHandles[w])->score == baseScores[w]);
            }
        }

        // 5. Stop all 8 worlds in scrambled order and verify complete cleanup.
        const unsigned stopOrder[kWorldCount] = {3, 7, 0, 5, 2, 6, 1, 4};
        for (unsigned idx = 0; idx < kWorldCount; ++idx) {
            const unsigned s = stopOrder[idx];
            CHECK(manager.Stop(keys[s]));
            ++worldsStopped;
            CHECK(manager.Find(keys[s]) == nullptr);
            // Remaining worlds stay untouched.
            for (unsigned k = idx + 1; k < kWorldCount; ++k) {
                const unsigned rem = stopOrder[k];
                SceneWorld* alive = manager.Find(keys[rem]);
                CHECK(alive != nullptr && alive->Data(firstHandles[rem])->score == baseScores[rem]);
            }
        }
    }

    // 6. Verify 48-bit kMaxWorldGeneration slot retirement across all 8 slots.
    {
        WorldManager retiring(heap.Context(), 0x51A002ULL, kMaxWorldGeneration);
        WorldKey retiredKeys[kWorldCount]{};
        for (unsigned w = 0; w < kWorldCount; ++w) {
            auto created = retiring.Create();
            CHECK(created);
            retiredKeys[w] = created.Value();
            CHECK((retiredKeys[w] & 0xFFFFu) == w + 1u);
            CHECK((retiredKeys[w] >> 16) == kMaxWorldGeneration);
        }
        for (unsigned w = 0; w < kWorldCount; ++w) {
            CHECK(retiring.Stop(retiredKeys[w]));
        }
        // All 8 slots are permanently retired at generation 2^48 -> OutOfCapacity.
        CHECK(retiring.Create().Code() == ErrorCode::OutOfCapacity);
    }

    printf("METRIC MULTI-01 worlds_created=%llu worlds_stopped=%llu cross_rejects=%llu snapshots=%llu\n",
           static_cast<unsigned long long>(worldsCreated), static_cast<unsigned long long>(worldsStopped),
           static_cast<unsigned long long>(crossRejects), static_cast<unsigned long long>(snapshotsVerified));
    return true;
}

// ============================================================================
// SCALE-01 (Req 2A): 50,000 Concurrently Live Entities Across 196 Real
// SceneWorld Shards (25 WorldManagers, M1 kMaxEntities=256/world).
// High-frequency create / deferred reparent / cascade destroy / respawn churn.
// ============================================================================
bool Test50kConcurrentSceneWorlds(HeapAllocator& heap) {
    constexpr uint32_t kTargetLive = 50000;
    constexpr uint32_t kWorldCount = (kTargetLive + kMaxEntities - 1u) / kMaxEntities; // 196
    constexpr uint32_t kManagerCount = (kWorldCount + 7u) / 8u;                        // 25
    constexpr uint32_t kChurnBatches = 10;

    uint64_t totalSpawns = 0;
    uint64_t totalDestroys = 0;
    uint64_t totalDestroyCallbacks = 0;
    uint64_t totalReparents = 0;
    uint64_t totalRefreshed = 0;
    uint64_t nextUuidLo = 1;

    Array<uint64_t> batchSamplesNs(heap.Context());
    CHECK(batchSamplesNs.Reserve(kWorldCount * kChurnBatches));

    {
        Array<Unique<WorldManager>> managers(heap.Context());
        Array<WorldKey> worldKeys(heap.Context());
        Array<SceneWorld*> worlds(heap.Context());
        Array<uint32_t> targetPerWorld(heap.Context());
        CHECK(managers.Reserve(kManagerCount));
        CHECK(worldKeys.Reserve(kWorldCount));
        CHECK(worlds.Reserve(kWorldCount));
        CHECK(targetPerWorld.Reserve(kWorldCount));

        for (uint32_t m = 0; m < kManagerCount; ++m) {
            auto mgr = MakeUnique<WorldManager>(heap.Context(), heap.Context(), 0x2000ULL + m);
            CHECK(mgr);
            CHECK(managers.TryPushBack(std::move(mgr)));
        }

        uint32_t remaining = kTargetLive;
        for (uint32_t w = 0; w < kWorldCount; ++w) {
            WorldManager& mgr = *managers.Data()[w / 8u];
            auto keyRes = mgr.Create();
            CHECK(keyRes);
            SceneWorld* world = mgr.Find(keyRes.Value());
            CHECK(world != nullptr);
            world->onDestroy = {
                [](void* p, EntityUUID) { ++(*static_cast<uint64_t*>(p)); },
                &totalDestroyCallbacks,
            };
            const uint32_t count = remaining > kMaxEntities ? kMaxEntities : remaining;
            remaining -= count;
            CHECK(worldKeys.TryPushBack(keyRes.Value()));
            CHECK(worlds.TryPushBack(world));
            CHECK(targetPerWorld.TryPushBack(count));
        }
        CHECK(remaining == 0);

        // 1. Populate exactly 50,000 concurrently live entities with multi-level forests.
        uint32_t liveTotal = 0;
        for (uint32_t w = 0; w < kWorldCount; ++w) {
            SceneWorld& world = *worlds.Data()[w];
            const uint32_t count = targetPerWorld.Data()[w];
            FixedArray<EntityHandle, kMaxEntities> handles{};
            for (uint32_t e = 0; e < count; ++e) {
                const EntityUUID id = MakeUuid(0x50000ULL + w, nextUuidLo++);
                const EntityUUID target = (e > 0) ? world.Id(handles[e - 1u]) : EntityUUID{};
                auto spawned = world.Spawn(id, {static_cast<int32_t>(w * 256u + e), target},
                                           MakeDyadicTransform(w * 257u + e));
                CHECK(spawned);
                handles[e] = spawned.Value();
                ++totalSpawns;
                // Build binary forest with 4 roots per world -> depth up to ~6.
                if (e >= 4u) {
                    const uint32_t parentIdx = (e - 4u) / 2u;
                    CHECK(world.SetParent(handles[e], handles[parentIdx]));
                    ++totalReparents;
                }
            }
            auto refreshed = world.Refresh();
            CHECK(refreshed && refreshed.Value() == count);
            totalRefreshed += refreshed.Value();
            liveTotal += world.Entities().AliveCount();
        }
        CHECK(liveTotal == kTargetLive);

        // 2. High-frequency deferred reparent / cascade-destroy / respawn churn
        // across all 196 worlds (50,000 live entities maintained throughout).
        for (uint32_t round = 0; round < kChurnBatches; ++round) {
            uint32_t roundLive = 0;
            for (uint32_t w = 0; w < kWorldCount; ++w) {
                SceneWorld& world = *worlds.Data()[w];
                const WorldKey wk = worldKeys.Data()[w];
                const uint32_t targetCount = targetPerWorld.Data()[w];

                const uint64_t t0 = NowNanoseconds();

                // Queue 4 deferred reparents among leaf/upper nodes without creating cycles.
                // Pick nodes whose current depth >= 2 and attach under root slot (0..3).
                uint32_t queuedReparents = 0;
                for (uint32_t slot = 4; slot < world.Entities().HighWaterMark() && queuedReparents < 4u; ++slot) {
                    const EntityHandle h = world.Entities().At(slot);
                    if (!h.IsValid()) {
                        continue;
                    }
                    const HierarchyComponent* node = world.Tree().Get(h);
                    if (node == nullptr || node->depth < 2u || node->firstChild.IsValid()) {
                        continue;
                    }
                    const uint32_t rootSlot = (round + w + queuedReparents) % 4u;
                    const EntityHandle rootH = world.Entities().At(rootSlot);
                    if (rootH.IsValid() && rootH != h && node->parent != rootH) {
                        CHECK(world.DeferParent({wk, h}, {wk, rootH}));
                        ++queuedReparents;
                        ++totalReparents;
                    }
                }

                // Queue up to 8 deferred destroys (including idempotent duplicate destroy
                // on first victim and verifying PendingDestroy remains readable pre-Commit).
                EntityHandle victims[8]{};
                uint32_t victimCount = 0;
                for (uint32_t probe = 0; probe < world.Entities().HighWaterMark() && victimCount < 8u; ++probe) {
                    const uint32_t slot = (probe + round * 17u + w * 7u) % world.Entities().HighWaterMark();
                    if (slot < 4u) {
                        continue; // Keep the 4 root anchors alive.
                    }
                    const EntityHandle h = world.Entities().At(slot);
                    if (!h.IsValid()) {
                        continue;
                    }
                    const HierarchyComponent* node = world.Tree().Get(h);
                    if (node == nullptr || node->firstChild.IsValid()) {
                        continue; // Leaf destroy for deterministic respawn count.
                    }
                    CHECK(world.Destroy({wk, h}));
                    // Verify idempotent duplicate destroy does not add a second command.
                    if (victimCount == 0) {
                        const size_t pendingBefore = world.Pending().Size();
                        CHECK(world.Destroy({wk, h}));
                        CHECK(world.Pending().Size() == pendingBefore);
                        CHECK(world.Entities().Pending(h));
                        CHECK(world.Data(h) != nullptr); // Readable until Commit!
                    }
                    victims[victimCount++] = h;
                }

                const uint64_t cbBefore = totalDestroyCallbacks;
                CHECK(world.Commit());
                CHECK(totalDestroyCallbacks - cbBefore == victimCount);
                totalDestroys += victimCount;

                // Verify every destroyed handle is dead & rejected, then respawn to keep 50,000 alive.
                for (uint32_t v = 0; v < victimCount; ++v) {
                    CHECK(!world.Entities().IsAlive(victims[v]));
                    CHECK(world.Data(victims[v]) == nullptr);
                    CHECK(world.Tree().Get(victims[v]) == nullptr);
                    CHECK(world.Destroy({wk, victims[v]}).Code() == ErrorCode::InvalidHandle);

                    const EntityUUID newId = MakeUuid(0x60000ULL + round * 1024ULL + w, nextUuidLo++);
                    auto respawned = world.Spawn(newId, {static_cast<int32_t>(round * 1000u + v), {}},
                                                 MakeDyadicTransform(round * 31u + w + v));
                    CHECK(respawned);
                    ++totalSpawns;
                    const EntityHandle anchor = world.Entities().At((round + v) % 4u);
                    CHECK(anchor.IsValid() && world.SetParent(respawned.Value(), anchor));
                    ++totalReparents;
                }

                auto refRes = world.Refresh();
                CHECK(refRes);
                totalRefreshed += refRes.Value();

                const uint64_t t1 = NowNanoseconds();
                CHECK(batchSamplesNs.TryPushBack(t1 >= t0 ? (t1 - t0) : 0ULL));

                CHECK(world.Entities().AliveCount() == targetCount);
                roundLive += world.Entities().AliveCount();
            }
            CHECK(roundLive == kTargetLive);
        }

        // 3. Exhaustive structural invariant audit across all 196 worlds (50,000 live entities).
        uint32_t auditedEntities = 0;
        for (uint32_t w = 0; w < kWorldCount; ++w) {
            CHECK(AuditHierarchyInvariants(*worlds.Data()[w], targetPerWorld.Data()[w]));
            auditedEntities += worlds.Data()[w]->Entities().AliveCount();
        }
        CHECK(auditedEntities == kTargetLive);

        // 4. Clean stop of all 196 worlds.
        for (uint32_t w = 0; w < kWorldCount; ++w) {
            CHECK(managers.Data()[w / 8u]->Stop(worldKeys.Data()[w]));
        }
    }

    const LatencyStats stats = ComputeLatencyStats(batchSamplesNs.AsSpan());
    printf("METRIC SCALE-01 live_entities=%u worlds=%u spawns=%llu destroys=%llu destroy_cbs=%llu reparents=%llu "
           "refreshed=%llu\n",
           kTargetLive, kWorldCount, static_cast<unsigned long long>(totalSpawns),
           static_cast<unsigned long long>(totalDestroys), static_cast<unsigned long long>(totalDestroyCallbacks),
           static_cast<unsigned long long>(totalReparents), static_cast<unsigned long long>(totalRefreshed));
    printf("PERF scale50k_world_churn samples=%llu p50_us=%.3f p95_us=%.3f p99_us=%.3f mean_us=%.3f batches_per_s=%.1f\n",
           static_cast<unsigned long long>(stats.count), stats.p50Us, stats.p95Us, stats.p99Us, stats.meanUs,
           stats.opsPerSec);
    return true;
}

// ============================================================================
// SCALE-02 (Req 2B): 50,000 Concurrently Live ComponentPool Entries
// Exhaustive sparse reverse-lookup verification & nested Borrow() deferred
// commit semantics + Unbind ordering verification.
// ============================================================================
struct UnbindTracker {
    uint64_t unbindCalls = 0;
    uint64_t destroyedCount = 0;
    bool ordered = true;
};

struct StressPayload {
    uint64_t tag = 0;
    int32_t generationStamp = 0;
    UnbindTracker* tracker = nullptr;

    StressPayload() noexcept = default;
    StressPayload(uint64_t t, int32_t g, UnbindTracker* tr) noexcept : tag(t), generationStamp(g), tracker(tr) {}
    StressPayload(StressPayload&& other) noexcept
        : tag(other.tag), generationStamp(other.generationStamp), tracker(other.tracker) {
        other.tracker = nullptr;
    }
    StressPayload& operator=(StressPayload&& other) noexcept {
        if (this != &other) {
            Release();
            tag = other.tag;
            generationStamp = other.generationStamp;
            tracker = other.tracker;
            other.tracker = nullptr;
        }
        return *this;
    }
    ~StressPayload() noexcept { Release(); }

    void Release() noexcept {
        if (tracker != nullptr) {
            ++tracker->destroyedCount;
            tracker->ordered = tracker->ordered && (tracker->unbindCalls == tracker->destroyedCount);
            tracker = nullptr;
        }
    }
};

struct PoolShard {
    EntityRegistry registry;
    ComponentPool<StressPayload> pool;
    FixedArray<uint64_t, kMaxEntities> oracleTag{};
    FixedArray<bool, kMaxEntities> oraclePresent{};

    PoolShard(WorldKey key, AllocatorContext alloc, ComponentPool<StressPayload>::Unbind unbind)
        : registry(kMaxEntities, key), pool(registry, alloc, std::move(unbind)) {}
};

bool Test50kComponentPoolSparseAndBorrow(HeapAllocator& heap) {
    constexpr uint32_t kTargetLive = 50000;
    constexpr uint32_t kShardCount = (kTargetLive + kMaxEntities - 1u) / kMaxEntities; // 196
    constexpr uint32_t kChurnWaves = 4;

    UnbindTracker tracker;
    uint64_t deferredRemoves = 0;
    uint64_t deferredAdds = 0;
    uint64_t sparseChecks = 0;
    uint64_t staleRejects = 0;

    {
        Array<Unique<PoolShard>> shards(heap.Context());
        Array<uint32_t> targetPerShard(heap.Context());
        CHECK(shards.Reserve(kShardCount));
        CHECK(targetPerShard.Reserve(kShardCount));

        uint32_t rem = kTargetLive;
        uint64_t nextTag = 1;
        for (uint32_t s = 0; s < kShardCount; ++s) {
            ComponentPool<StressPayload>::Unbind unbind{
                [](void*, EntityHandle, StressPayload& item) {
                    if (item.tracker != nullptr) {
                        ++item.tracker->unbindCalls;
                    }
                },
                nullptr,
            };
            auto shard = MakeUnique<PoolShard>(heap.Context(), PackWorld(1, s + 1ULL), heap.Context(), std::move(unbind));
            CHECK(shard);
            CHECK(shard->pool.Reserve(kMaxEntities));
            const uint32_t count = rem > kMaxEntities ? kMaxEntities : rem;
            rem -= count;
            for (uint32_t i = 0; i < count; ++i) {
                auto h = shard->registry.Create();
                CHECK(h);
                const uint64_t tag = nextTag++;
                CHECK(shard->pool.Add(h.Value(), StressPayload(tag, static_cast<int32_t>(h.Value().Generation()), &tracker)));
                shard->oracleTag[h.Value().Index()] = tag;
                shard->oraclePresent[h.Value().Index()] = true;
            }
            CHECK(shard->pool.Size() == count);
            CHECK(shards.TryPushBack(std::move(shard)));
            CHECK(targetPerShard.TryPushBack(count));
        }
        CHECK(rem == 0);

        // Run churn waves WITH nested Borrow() active during traversal over all 50,000 components.
        for (uint32_t wave = 0; wave < kChurnWaves; ++wave) {
            uint64_t liveAcrossShards = 0;
            for (uint32_t s = 0; s < kShardCount; ++s) {
                PoolShard& shard = *shards.Data()[s];
                const uint32_t count = targetPerShard.Data()[s];
                const uint32_t churnCount = count >= 32u ? 24u : (count / 2u);

                FixedArray<EntityHandle, 24> removedHandles{};
                uint32_t removedN = 0;

                // Enter OUTER borrow scope.
                {
                    auto outer = shard.pool.Borrow();
                    const StressPayload* const basePtr = outer.Data().Data();
                    const size_t baseSize = outer.Data().Size();
                    CHECK(baseSize == count);
                    CHECK(shard.pool.Borrowed());

                    // Enter INNER nested borrow scope.
                    {
                        auto inner = shard.pool.Borrow();
                        CHECK(inner.Data().Data() == basePtr);
                        CHECK(inner.Entities().Size() == baseSize);

                        // Queue swap-removes at front, middle, and tail indices during traversal.
                        for (uint32_t k = 0; k < churnCount; ++k) {
                            const size_t densePos = ((k * 7u + wave * 13u) % baseSize);
                            const EntityHandle h = inner.Entities()[densePos];
                            bool dup = false;
                            for (uint32_t prev = 0; prev < removedN; ++prev) {
                                if (removedHandles[prev] == h) {
                                    dup = true;
                                    break;
                                }
                            }
                            if (dup) {
                                continue;
                            }
                            CHECK(shard.pool.Remove(h));
                            // Duplicate deferred remove on same handle must fail cleanly.
                            CHECK(shard.pool.Remove(h).Code() == ErrorCode::NotFound);
                            removedHandles[removedN++] = h;
                            ++deferredRemoves;
                        }

                        // During active borrow: pointer, size, and old Get(h) MUST remain intact!
                        CHECK(inner.Data().Data() == basePtr);
                        CHECK(inner.Data().Size() == baseSize);
                        CHECK(shard.pool.Size() == baseSize);
                        for (uint32_t k = 0; k < removedN; ++k) {
                            const StressPayload* p = shard.pool.Get(removedHandles[k]);
                            CHECK(p != nullptr && p->tag == shard.oracleTag[removedHandles[k].Index()]);
                        }

                        // Re-add on the first half of removed handles during same borrow scope
                        // (deferred remove followed by deferred re-add of fresh payload).
                        for (uint32_t k = 0; k < removedN / 2u; ++k) {
                            const EntityHandle h = removedHandles[k];
                            const uint64_t newTag = nextTag++;
                            CHECK(shard.pool.Add(
                                h, StressPayload(newTag, static_cast<int32_t>(h.Generation()), &tracker)));
                            // Duplicate Add must fail with AlreadyExists.
                            CHECK(shard.pool.Add(h, StressPayload(0, 0, nullptr)).Code() == ErrorCode::AlreadyExists);
                            shard.oracleTag[h.Index()] = newTag;
                            shard.oraclePresent[h.Index()] = true;
                            ++deferredAdds;
                        }
                    } // Inner borrow drops -> STILL borrowed by outer!

                    CHECK(shard.pool.Borrowed());
                    CHECK(outer.Data().Data() == basePtr);
                    CHECK(outer.Data().Size() == baseSize);
                    for (uint32_t k = removedN / 2u; k < removedN; ++k) {
                        // Still visible until outer drops!
                        CHECK(shard.pool.Get(removedHandles[k]) != nullptr);
                    }
                } // Outer borrow drops -> atomic Flush() runs here!

                CHECK(!shard.pool.Borrowed());

                // Retire the second half of removed handles in EntityRegistry, verify stale
                // rejection, then create fresh entities (bumped generation) and re-add components.
                for (uint32_t k = removedN / 2u; k < removedN; ++k) {
                    const EntityHandle oldH = removedHandles[k];
                    CHECK(shard.pool.Get(oldH) == nullptr);
                    CHECK(shard.pool.Find(oldH).Code() == ErrorCode::NotFound);
                    shard.oraclePresent[oldH.Index()] = false;

                    CHECK(shard.registry.MarkPendingDestroy(oldH));
                    CHECK(shard.registry.CommitDestroyImmediate(oldH));
                    CHECK(shard.pool.Get(oldH) == nullptr);
                    CHECK(shard.pool.Find(oldH).Code() == ErrorCode::InvalidHandle);
                    CHECK(shard.pool.Remove(oldH).Code() == ErrorCode::InvalidHandle);
                    ++staleRejects;

                    auto fresh = shard.registry.Create();
                    CHECK(fresh);
                    CHECK(fresh.Value().Index() == oldH.Index());
                    CHECK(fresh.Value().Generation() == oldH.Generation() + 1u);
                    const uint64_t freshTag = nextTag++;
                    CHECK(shard.pool.Add(
                        fresh.Value(),
                        StressPayload(freshTag, static_cast<int32_t>(fresh.Value().Generation()), &tracker)));
                    shard.oracleTag[fresh.Value().Index()] = freshTag;
                    shard.oraclePresent[fresh.Value().Index()] = true;
                    ++deferredAdds;

                    // Old generation handle MUST NOT alias new component in same slot!
                    CHECK(shard.pool.Get(oldH) == nullptr);
                    CHECK(shard.pool.Remove(oldH).Code() == ErrorCode::InvalidHandle);
                    ++staleRejects;
                }

                // Exhaustive sparse <-> dense reverse lookup audit for this shard.
                CHECK(shard.pool.Size() == count);
                {
                    auto auditQ = shard.pool.Borrow();
                    const Span<const EntityHandle> denseH = auditQ.Entities();
                    const Span<StressPayload> denseD = auditQ.Data();
                    CHECK(denseH.Size() == count && denseD.Size() == count);
                    for (size_t d = 0; d < count; ++d) {
                        const EntityHandle h = denseH[d];
                        CHECK(shard.registry.IsAlive(h));
                        const StressPayload* viaSparse = shard.pool.Get(h);
                        CHECK(viaSparse == &denseD[d]);
                        CHECK(viaSparse->tag == shard.oracleTag[h.Index()]);
                        CHECK(viaSparse->generationStamp == static_cast<int32_t>(h.Generation()));
                        CHECK(shard.oraclePresent[h.Index()]);
                        ++sparseChecks;
                    }
                }
                liveAcrossShards += shard.pool.Size();
            }
            CHECK(liveAcrossShards == kTargetLive);
        }
    } // All 196 shards destroyed -> every component unbound before destruction.

    CHECK(tracker.ordered);
    CHECK(tracker.unbindCalls == tracker.destroyedCount);
    CHECK(tracker.unbindCalls >= kTargetLive);

    printf("METRIC SCALE-02 live_components=%u shards=%u deferred_removes=%llu deferred_adds=%llu "
           "sparse_checks=%llu stale_rejects=%llu unbind_calls=%llu\n",
           kTargetLive, kShardCount, static_cast<unsigned long long>(deferredRemoves),
           static_cast<unsigned long long>(deferredAdds), static_cast<unsigned long long>(sparseChecks),
           static_cast<unsigned long long>(staleRejects), static_cast<unsigned long long>(tracker.unbindCalls));
    return true;
}

// ============================================================================
// SCALE-03 (Req 2C): Single-World 50,000 Cumulative Entity Lifecycle Churn
// Exercises exact capacity limits (256 entities, 32 deferred cmds), rapid slot
// recycling (~195+ generations per slot), and stale handle rejection.
// ============================================================================
bool Test50kSingleWorldChurn(HeapAllocator& heap) {
    constexpr uint32_t kTotalCycles = 50000;
    constexpr uint32_t kWaveSize = 256;

    WorldManager mgr(heap.Context(), 0x3001ULL);
    auto keyRes = mgr.Create();
    CHECK(keyRes);
    const WorldKey wk = keyRes.Value();
    SceneWorld& world = *mgr.Find(wk);

    uint64_t destroyedCbs = 0;
    world.onDestroy = {[](void* p, EntityUUID) { ++(*static_cast<uint64_t*>(p)); }, &destroyedCbs};

    uint32_t spawnedTotal = 0;
    uint32_t maxObservedGen = 0;
    uint64_t staleChecks = 0;
    FixedArray<EntityHandle, kWaveSize> live{};
    uint64_t nextLo = 1;

    while (spawnedTotal < kTotalCycles) {
        const uint32_t batch = (kTotalCycles - spawnedTotal >= kWaveSize) ? kWaveSize : (kTotalCycles - spawnedTotal);

        for (uint32_t i = 0; i < batch; ++i) {
            auto h = world.Spawn(MakeUuid(0x7777ULL, nextLo++), {static_cast<int32_t>(spawnedTotal + i), {}},
                                 MakeDyadicTransform(spawnedTotal + i));
            CHECK(h);
            live[i] = h.Value();
            if (live[i].Generation() > maxObservedGen) {
                maxObservedGen = live[i].Generation();
            }
            if (i > 0) {
                CHECK(world.SetParent(live[i], live[(i - 1u) / 4u]));
            }
        }
        // On full waves, verify exact 256-entity capacity rejection.
        if (batch == kWaveSize) {
            CHECK(world.Spawn(MakeUuid(0x9999ULL, nextLo)).Code() == ErrorCode::OutOfCapacity);
        }
        CHECK(world.Refresh());

        // Destroy in chunks of 32 (matching DeferredQueue capacity); verify 33rd rejects cleanly.
        for (uint32_t offset = 0; offset < batch; offset += 32u) {
            const uint32_t chunk = (batch - offset > 32u) ? 32u : (batch - offset);
            // Reverse index order so leaves are queued alongside parents, testing cascade + dedup.
            for (uint32_t k = 0; k < chunk; ++k) {
                const uint32_t idx = batch - 1u - (offset + k);
                CHECK(world.Destroy({wk, live[idx]}));
            }
            if (chunk == 32u && offset + 32u < batch) {
                const uint32_t extraIdx = batch - 1u - (offset + 32u);
                CHECK(world.Destroy({wk, live[extraIdx]}).Code() == ErrorCode::OutOfCapacity);
                CHECK(!world.Entities().Pending(live[extraIdx]));
            }
            CHECK(world.Commit());
        }
        CHECK(world.Entities().AliveCount() == 0);

        // Verify all handles from this wave are rejected as stale.
        for (uint32_t i = 0; i < batch; i += 16u) {
            CHECK(!world.Entities().IsAlive(live[i]));
            CHECK(world.Data(live[i]) == nullptr);
            CHECK(world.Destroy({wk, live[i]}).Code() == ErrorCode::InvalidHandle);
            ++staleChecks;
        }
        spawnedTotal += batch;
    }

    CHECK(spawnedTotal == kTotalCycles);
    CHECK(destroyedCbs == kTotalCycles);
    CHECK(maxObservedGen >= 195u);
    CHECK(mgr.Stop(wk));

    printf("METRIC SCALE-03 cumulative_cycles=%u max_slot_generation=%u destroy_cbs=%llu stale_checks=%llu\n",
           spawnedTotal, maxObservedGen, static_cast<unsigned long long>(destroyedCbs),
           static_cast<unsigned long long>(staleChecks));
    return true;
}

// ============================================================================
// CYCLE-01 (Req 3A): Max-Depth 256-Node Chain Cycle Rejection & Zero Damage
// ============================================================================
bool TestDeep256ChainCycleRejection(HeapAllocator& heap) {
    WorldManager mgr(heap.Context(), 0x4001ULL);
    auto keyRes = mgr.Create();
    CHECK(keyRes);
    const WorldKey wk = keyRes.Value();
    SceneWorld& world = *mgr.Find(wk);

    FixedArray<EntityHandle, kMaxEntities> chain{};
    for (unsigned i = 0; i < kMaxEntities; ++i) {
        // Use small invertible translation transforms so world matrices stay finite at depth 255.
        const Transform2D local(1.0f, 0.0f, 0.5f, 0.0f, 1.0f, -0.25f);
        auto h = world.Spawn(MakeUuid(0xC1C10001ULL, i + 1ULL), {static_cast<int32_t>(i), {}}, local);
        CHECK(h);
        chain[i] = h.Value();
        if (i > 0) {
            CHECK(world.SetParent(chain[i], chain[i - 1u]));
        }
    }
    auto refreshed = world.Refresh();
    CHECK(refreshed && refreshed.Value() == kMaxEntities);
    CHECK(world.Tree().Get(chain[0])->depth == 0);
    CHECK(world.Tree().Get(chain[kMaxEntities - 1u])->depth == kMaxEntities - 1u);

    // Capture full canonical snapshot & full 256-node HierarchyComponent mirror.
    auto beforeCanonical = scene::Canonical(world, heap.Context());
    CHECK(beforeCanonical);
    Array<HierarchyComponent> mirror(heap.Context());
    CHECK(mirror.Reserve(kMaxEntities));
    for (unsigned i = 0; i < kMaxEntities; ++i) {
        const HierarchyComponent* n = world.Tree().Get(chain[i]);
        CHECK(n != nullptr);
        CHECK(mirror.TryPushBack(*n));
    }

    struct CycleCase {
        unsigned childIdx;
        unsigned parentIdx;
        bool keepWorld;
    };
    const CycleCase cases[] = {
        {0, 0, false},     // self-loop at root
        {127, 127, false}, // self-loop at middle
        {255, 255, true},  // self-loop at deepest leaf (keepWorld)
        {0, 1, false},     // immediate child cycle
        {0, 255, false},   // full 255-hop root->deepest leaf cycle
        {0, 255, true},    // full 255-hop cycle via ReparentKeepWorld
        {32, 224, false},  // 192-hop interior cycle
        {64, 192, true},   // 128-hop interior cycle via ReparentKeepWorld
        {254, 255, false}, // bottom-of-chain 1-hop cycle
    };

    uint32_t rejected = 0;
    for (const auto& c : cases) {
        const Result<void> res =
            c.keepWorld ? world.ReparentKeepWorld(chain[c.childIdx], chain[c.parentIdx])
                        : world.SetParent(chain[c.childIdx], chain[c.parentIdx]);
        CHECK(res.Code() == ErrorCode::CyclicDependency);
        ++rejected;

        // Assert zero mutation across all 256 HierarchyComponent structs.
        for (unsigned i = 0; i < kMaxEntities; ++i) {
            const HierarchyComponent* after = world.Tree().Get(chain[i]);
            CHECK(after != nullptr && HierarchyNodeEqual(mirror.Data()[i], *after));
        }
        // Assert zero mutation in canonical serialization.
        auto afterCanonical = scene::Canonical(world, heap.Context());
        CHECK(afterCanonical);
        auto diff = scene::Compare(beforeCanonical.Value().AsSpan(), afterCanonical.Value().AsSpan());
        CHECK(diff && !diff.Value().HasValue());
    }

    CHECK(AuditHierarchyInvariants(world, kMaxEntities));
    CHECK(mgr.Stop(wk));

    // Deep hierarchy keepWorld=true accuracy, singular rejection, overflow rejection, and recovery.
    uint32_t keepWorldRecoveries = 0;
    {
        WorldManager kwMgr(heap.Context(), 0x4001AULL);
        auto kwKeyRes = kwMgr.Create();
        CHECK(kwKeyRes);
        const WorldKey kwWk = kwKeyRes.Value();
        SceneWorld& kwWorld = *kwMgr.Find(kwWk);

        // 1. Two 32-node chains with exact invertible dyadic transforms: ReparentKeepWorld preserves worldMatrix.
        constexpr unsigned kBranchLen = 32u;
        FixedArray<EntityHandle, kBranchLen> branchA{};
        FixedArray<EntityHandle, kBranchLen> branchB{};
        for (unsigned i = 0; i < kBranchLen; ++i) {
            const Transform2D localA(1.0f, 0.0f, 0.5f, 0.0f, 1.0f, 0.25f);
            const Transform2D localB(1.0f, 0.0f, -0.25f, 0.0f, 1.0f, 0.75f);
            auto ha = kwWorld.Spawn(MakeUuid(0xC1C20001ULL, i + 1ULL), {static_cast<int32_t>(i), {}}, localA);
            auto hb = kwWorld.Spawn(MakeUuid(0xC1C20002ULL, i + 1ULL), {static_cast<int32_t>(100u + i), {}}, localB);
            CHECK(ha && hb);
            branchA[i] = ha.Value();
            branchB[i] = hb.Value();
            if (i > 0u) {
                CHECK(kwWorld.SetParent(branchA[i], branchA[i - 1u]).IsOk());
                CHECK(kwWorld.SetParent(branchB[i], branchB[i - 1u]).IsOk());
            }
        }
        CHECK(kwWorld.Refresh().IsOk());
        const Transform2D leafWorldBefore = kwWorld.Tree().Get(branchA[kBranchLen - 1u])->worldMatrix;
        CHECK(kwWorld.ReparentKeepWorld(branchA[kBranchLen - 1u], branchB[kBranchLen - 1u]).IsOk());
        CHECK(kwWorld.Refresh().IsOk());
        CHECK(kwWorld.Tree().Get(branchA[kBranchLen - 1u])->depth == kBranchLen);
        CHECK(kwWorld.Tree().Get(branchA[kBranchLen - 1u])->worldMatrix.ApproxEquals(leafWorldBefore, 1e-3f));
        ++keepWorldRecoveries;

        // 2. ReparentKeepWorld onto a singular deep parent (scaleX=0) fails with SingularMatrix, zero tree damage.
        auto singRes = kwWorld.Spawn(MakeUuid(0xC1C20003ULL, 1ULL), {900, {}}, Transform2D(0.0f, 0.0f, 5.0f, 0.0f, 1.0f, 0.0f));
        CHECK(singRes);
        const EntityHandle singH = singRes.Value();
        CHECK(kwWorld.SetParent(singH, branchB[15]).IsOk());
        CHECK(kwWorld.Refresh().IsOk());
        auto beforeSingCanon = scene::Canonical(kwWorld, heap.Context());
        CHECK(beforeSingCanon);
        const HierarchyComponent leafBeforeSing = *kwWorld.Tree().Get(branchA[kBranchLen - 1u]);
        CHECK(kwWorld.ReparentKeepWorld(branchA[kBranchLen - 1u], singH).Code() == ErrorCode::SingularMatrix);
        CHECK(HierarchyNodeEqual(leafBeforeSing, *kwWorld.Tree().Get(branchA[kBranchLen - 1u])));
        auto afterSingCanon = scene::Canonical(kwWorld, heap.Context());
        CHECK(afterSingCanon);
        auto singDiff = scene::Compare(beforeSingCanon.Value().AsSpan(), afterSingCanon.Value().AsSpan());
        CHECK(singDiff && !singDiff.Value().HasValue());
        ++keepWorldRecoveries;

        // 3. ReparentKeepWorld inverse-compose overflow:
        //    tinyChain: 4 nodes * 2^-4 = 2^-16 (det = 2^-32 > 1e-12 -> TryInverse succeeds with scale 65536),
        //    hugeChain: 4 nodes * 1e9  = 1e36  (finite < FLT_MAX) -> inverse * childWorld = 6.55e40 overflows FLT_MAX!
        FixedArray<EntityHandle, 4> tinyChain{};
        FixedArray<EntityHandle, 4> hugeChain{};
        for (unsigned i = 0; i < 4u; ++i) {
            auto ht = kwWorld.Spawn(MakeUuid(0xC1C20004ULL, i + 1ULL), {static_cast<int32_t>(200u + i), {}},
                                    Transform2D(0.0625f, 0.0f, 0.0f, 0.0f, 0.0625f, 0.0f));
            auto hh = kwWorld.Spawn(MakeUuid(0xC1C20005ULL, i + 1ULL), {static_cast<int32_t>(300u + i), {}},
                                    Transform2D(1e9f, 0.0f, 0.0f, 0.0f, 1e9f, 0.0f));
            CHECK(ht && hh);
            tinyChain[i] = ht.Value();
            hugeChain[i] = hh.Value();
            if (i > 0u) {
                CHECK(kwWorld.SetParent(tinyChain[i], tinyChain[i - 1u]).IsOk());
                CHECK(kwWorld.SetParent(hugeChain[i], hugeChain[i - 1u]).IsOk());
            }
        }
        CHECK(kwWorld.Refresh().IsOk());
        const HierarchyComponent hugeLeafBefore = *kwWorld.Tree().Get(hugeChain[3]);
        auto beforeKwOvf = scene::Canonical(kwWorld, heap.Context());
        CHECK(beforeKwOvf);
        CHECK(kwWorld.ReparentKeepWorld(hugeChain[3], tinyChain[3]).Code() == ErrorCode::Overflow);
        CHECK(HierarchyNodeEqual(hugeLeafBefore, *kwWorld.Tree().Get(hugeChain[3])));
        auto afterKwOvf = scene::Canonical(kwWorld, heap.Context());
        CHECK(afterKwOvf);
        auto kwOvfDiff = scene::Compare(beforeKwOvf.Value().AsSpan(), afterKwOvf.Value().AsSpan());
        CHECK(kwOvfDiff && !kwOvfDiff.Value().HasValue());
        // Recovery: reparenting hugeChain[3] onto a normal unit-scale branch succeeds cleanly!
        CHECK(kwWorld.ReparentKeepWorld(hugeChain[3], branchA[0]).IsOk());
        CHECK(kwWorld.Refresh().IsOk());
        CHECK(kwWorld.Tree().Get(hugeChain[3])->parent == branchA[0]);
        ++keepWorldRecoveries;

        // 4. Deep scale accumulation overflow (20 nodes * 100x = 1e40 > FLT_MAX) blocks both Refresh()
        //    and keepWorld=true ReparentKeepWorld; fixing the offending scale recovers cleanly!
        FixedArray<EntityHandle, 20> scaleChain{};
        for (unsigned i = 0; i < 20u; ++i) {
            auto hs = kwWorld.Spawn(MakeUuid(0xC1C20006ULL, i + 1ULL), {static_cast<int32_t>(400u + i), {}},
                                    Transform2D(100.0f, 0.0f, 1.0f, 0.0f, 100.0f, 0.0f));
            CHECK(hs);
            scaleChain[i] = hs.Value();
            if (i > 0u) {
                CHECK(kwWorld.SetParent(scaleChain[i], scaleChain[i - 1u]).IsOk());
            }
        }
        CHECK(kwWorld.Refresh().Code() == ErrorCode::Overflow);
        const EntityHandle savedParent = kwWorld.Tree().Get(branchA[10])->parent;
        CHECK(kwWorld.ReparentKeepWorld(branchA[10], branchB[10]).Code() == ErrorCode::Overflow);
        CHECK(kwWorld.Tree().Get(branchA[10])->parent == savedParent);
        // Recover by reducing scales along scaleChain back to 1.0f.
        for (unsigned i = 0; i < 20u; ++i) {
            CHECK(kwWorld.SetLocal(scaleChain[i], Transform2D::Translation(Vec2(1.0f, 0.0f))).IsOk());
        }
        CHECK(kwWorld.Refresh().IsOk());
        CHECK(kwWorld.ReparentKeepWorld(branchA[10], branchB[10]).IsOk());
        CHECK(kwWorld.Refresh().IsOk());
        CHECK(kwWorld.Tree().Get(branchA[10])->parent == branchB[10]);
        ++keepWorldRecoveries;

        CHECK(AuditHierarchyInvariants(kwWorld, kwWorld.Entities().AliveCount()));
        CHECK(kwMgr.Stop(kwWk).IsOk());
    }

    printf("METRIC CYCLE-01 max_depth=%u rejected_cycles=%u keepworld_recoveries=%u tree_damage=0\n",
           kMaxEntities - 1u, rejected, keepWorldRecoveries);
    return true;
}

// ============================================================================
// CYCLE-02 (Req 3B): Multi-Branch Forest Indirect Deferred Cycle Atomic
// Rollback and JSON Restore Deep Cycle Rejection
// ============================================================================
bool TestComplexForestAndJsonCycles(HeapAllocator& heap) {
    uint32_t deferredCycleRejects = 0;
    uint32_t jsonCycleRejects = 0;

    // Part A: 256-node 4-subtree forest + 12 valid DeferParent moves + 13th indirect cycle
    // (cycle ONLY exists after applying commands 0..11 in dry-run m_candidate).
    {
        WorldManager mgr(heap.Context(), 0x4002ULL);
        auto keyRes = mgr.Create();
        CHECK(keyRes);
        const WorldKey wk = keyRes.Value();
        SceneWorld& world = *mgr.Find(wk);

        FixedArray<EntityHandle, kMaxEntities> nodes{};
        for (unsigned i = 0; i < kMaxEntities; ++i) {
            auto h = world.Spawn(MakeUuid(0xF0FE0001ULL, i + 1ULL), {static_cast<int32_t>(i), {}},
                                 MakeDyadicTransform(i * 5u + 1u));
            CHECK(h);
            nodes[i] = h.Value();
        }
        // Build 4 deep chains of 64 nodes each:
        // Subtree s (0..3): nodes[s*64 + 0] -> ... -> nodes[s*64 + 63]
        for (unsigned s = 0; s < 4u; ++s) {
            for (unsigned d = 1; d < 64u; ++d) {
                CHECK(world.SetParent(nodes[s * 64u + d], nodes[s * 64u + d - 1u]));
            }
        }
        CHECK(world.Refresh());

        auto beforeSnap = world.ReadSnapshot();
        CHECK(beforeSnap);
        Array<HierarchyComponent> mirror(heap.Context());
        CHECK(mirror.Reserve(kMaxEntities));
        for (unsigned i = 0; i < kMaxEntities; ++i) {
            CHECK(mirror.TryPushBack(*world.Tree().Get(nodes[i])));
        }

        // Queue 12 valid reparent commands chaining subtree 0 -> subtree 1 -> subtree 2 -> subtree 3
        // plus sibling reorganizations, then 13th command (index 12) links subtree 0 root under
        // subtree 3 deepest leaf -> 255-hop INDIRECT cycle!
        // Note: on the ORIGINAL tree, nodes[0] and nodes[255] are in completely disjoint subtrees!
        CHECK(world.DeferParent({wk, nodes[64]}, {wk, nodes[63]}));   // 0: sub1 root -> sub0 leaf
        CHECK(world.DeferParent({wk, nodes[128]}, {wk, nodes[127]})); // 1: sub2 root -> sub1 leaf
        CHECK(world.DeferParent({wk, nodes[192]}, {wk, nodes[191]})); // 2: sub3 root -> sub2 leaf
        for (unsigned k = 0; k < 9u; ++k) {
            // 3..11: valid sibling reshuffles inside subtree 0/1/2/3 (reattach leaf-ish nodes)
            const unsigned c = 10u + k * 2u;
            const unsigned p = 5u + k;
            CHECK(world.DeferParent({wk, nodes[c]}, {wk, nodes[p]}));
        }
        // 12: Closes the indirect cycle: nodes[0] -> nodes[255]
        CHECK(world.DeferParent({wk, nodes[0]}, {wk, nodes[255]}));
        CHECK(world.Pending().Size() == 13u);

        auto beforeCommitCanonical = scene::Canonical(world, heap.Context());
        CHECK(beforeCommitCanonical);

        // Dry-run pre-check MUST reject at exact index 12 and leave m_tree 100% untouched!
        const Result<void> commitRes = world.Commit();
        CHECK(commitRes.Code() == ErrorCode::CyclicDependency);
        CHECK(commitRes.GetError().position == 12u);
        ++deferredCycleRejects;

        for (unsigned i = 0; i < kMaxEntities; ++i) {
            CHECK(HierarchyNodeEqual(mirror.Data()[i], *world.Tree().Get(nodes[i])));
        }
        auto afterSnap = world.ReadSnapshot();
        CHECK(afterSnap && afterSnap.Value().Rows().Size() == beforeSnap.Value().Rows().Size());
        for (size_t i = 0; i < beforeSnap.Value().Rows().Size(); ++i) {
            const SnapshotRow& lhs = beforeSnap.Value().Rows()[i];
            const SnapshotRow& rhs = afterSnap.Value().Rows()[i];
            CHECK(lhs.id == rhs.id && lhs.parent == rhs.parent && TransformBitEqual(lhs.local, rhs.local) &&
                  lhs.data.score == rhs.data.score && lhs.data.target == rhs.data.target);
        }
        auto afterCanonical = scene::Canonical(world, heap.Context());
        CHECK(afterCanonical);
        auto diff = scene::Compare(beforeCommitCanonical.Value().AsSpan(), afterCanonical.Value().AsSpan());
        CHECK(diff && !diff.Value().HasValue());

        // StepFixedTicks(1) with that queued indirect cycle MUST fail at tick 1, set FailedTick()==1,
        // stop subsequent ticks, and preserve zero tree damage!
        Unique<Timeline> cycleTimeline = MakeUnique<Timeline>(heap.Context(), heap.Context());
        CHECK(static_cast<bool>(cycleTimeline));
        const Result<void> stepRes = cycleTimeline->StepFixedTicks(world, 1);
        CHECK(stepRes.Code() == ErrorCode::CyclicDependency);
        CHECK(stepRes.GetError().position == 12u);
        CHECK(cycleTimeline->FailedTick() == 1u);
        CHECK(cycleTimeline->StepFixedTicks(world, 1).Code() == ErrorCode::InvalidState);
        ++deferredCycleRejects;

        for (unsigned i = 0; i < kMaxEntities; ++i) {
            CHECK(HierarchyNodeEqual(mirror.Data()[i], *world.Tree().Get(nodes[i])));
        }
        CHECK(AuditHierarchyInvariants(world, kMaxEntities));
        CHECK(mgr.Stop(wk));
    }

    // Part B: JSON WorldManager::Restore deep 64-node cycle rejection leaves live world intact.
    {
        WorldManager mgr(heap.Context(), 0x4003ULL);
        auto keyRes = mgr.Create();
        CHECK(keyRes);
        const WorldKey wk = keyRes.Value();
        SceneWorld& world = *mgr.Find(wk);

        constexpr unsigned kJsonNodes = 64;
        FixedArray<EntityHandle, kJsonNodes> nodes{};
        for (unsigned i = 0; i < kJsonNodes; ++i) {
            auto h = world.Spawn(MakeUuid(0xA0A0A0A000000001ULL, i + 1ULL), {static_cast<int32_t>(i * 3u), {}},
                                 Transform2D::Translation(Vec2(1.0f, 0.0f)));
            CHECK(h);
            nodes[i] = h.Value();
            if (i > 0) {
                CHECK(world.SetParent(nodes[i], nodes[i - 1u]));
            }
        }
        CHECK(world.Refresh());
        auto encoded = scene::Encode(world, heap.Context());
        CHECK(encoded);
        const StringView src = encoded.Value().View();

        // Patch node 0's `"parent":null` to point to node 63's UUID -> 64-node JSON cycle!
        Array<char> mutated(heap.Context());
        CHECK(mutated.Reserve(src.Size() + 64u));
        const char* nullToken = "\"parent\":null";
        const size_t nullLen = strlen(nullToken);
        const char* foundNull = nullptr;
        for (size_t i = 0; i + nullLen <= src.Size(); ++i) {
            if (memcmp(src.Data() + i, nullToken, nullLen) == 0) {
                foundNull = src.Data() + i;
                break;
            }
        }
        CHECK(foundNull != nullptr);
        // Last UUID in sorted JSON is node 63: a0a0a0a0-0000-0001-0000-000000000040
        const char* replacement = "\"parent\":\"a0a0a0a0-0000-0001-0000-000000000040\"";
        const size_t prefixLen = static_cast<size_t>(foundNull - src.Data());
        for (size_t i = 0; i < prefixLen; ++i) {
            CHECK(mutated.TryPushBack(src.Data()[i]));
        }
        for (size_t i = 0; replacement[i] != '\0'; ++i) {
            CHECK(mutated.TryPushBack(replacement[i]));
        }
        for (size_t i = prefixLen + nullLen; i < src.Size(); ++i) {
            CHECK(mutated.TryPushBack(src.Data()[i]));
        }

        const Result<WorldKey> badRestore = mgr.Restore(wk, StringView(mutated.Data(), mutated.Size()));
        CHECK(badRestore.Code() == ErrorCode::CyclicDependency);
        ++jsonCycleRejects;
        // Original world is completely preserved!
        CHECK(mgr.Find(wk) == &world);
        CHECK(world.Entities().AliveCount() == kJsonNodes);
        CHECK(!world.Tree().Get(nodes[0])->parent.IsValid());
        CHECK(world.Tree().Get(nodes[kJsonNodes - 1u])->depth == kJsonNodes - 1u);

        // Additional JSON snapshot truncation, NaN/Inf/overflow, schema, duplicate, and invalid UTF-8 rejections.
        uint32_t jsonExtraRejects = 0;
        const auto checkJsonRejected = [&](StringView badJson, ErrorCode expected) -> bool {
            const Result<WorldKey> r = mgr.Restore(wk, badJson);
            CHECK(r.Code() == expected);
            CHECK(mgr.Find(wk) == &world && world.Entities().AliveCount() == kJsonNodes);
            ++jsonExtraRejects;
            return true;
        };

        // Truncations at key boundaries + trailing garbage.
        const size_t truncLens[] = {0u, 1u, 10u, 32u, src.Size() / 2u, src.Size() - 1u, src.Size() - 2u};
        for (size_t tl : truncLens) {
            CHECK(checkJsonRejected(StringView(src.Data(), tl), ErrorCode::InvalidEncoding));
        }
        {
            String trailing(heap.Context());
            CHECK(trailing.TryAssign(src) && trailing.TryAppend(" trailing"));
            CHECK(checkJsonRejected(trailing.View(), ErrorCode::InvalidEncoding));
        }

        // Embedded NUL & invalid UTF-8 byte sequence.
        {
            const char embeddedNul[] = "{\"schema\":1,\0\"entities\":[]}";
            CHECK(checkJsonRejected(StringView(embeddedNul, sizeof(embeddedNul) - 1u), ErrorCode::InvalidEncoding));
            const char badUtf8[] = "{\"schema\":1,\"entities\":[\xFF]}";
            CHECK(checkJsonRejected(StringView(badUtf8, sizeof(badUtf8) - 1u), ErrorCode::InvalidEncoding));
        }

        // Schema version mismatch, NaN, Infinity, -Infinity, float overflow (1e50), world-matrix Refresh overflow.
        CHECK(checkJsonRejected(StringView("{\"schema\":2,\"entities\":[]}"), ErrorCode::VersionMismatch));
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":[{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\","
                       "\"parent\":null,\"target\":null,\"score\":1,\"local\":[NaN,0,0,0,1,0]}]}"),
            ErrorCode::InvalidEncoding));
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":[{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\","
                       "\"parent\":null,\"target\":null,\"score\":1,\"local\":[Infinity,0,0,0,1,0]}]}"),
            ErrorCode::InvalidEncoding));
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":[{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\","
                       "\"parent\":null,\"target\":null,\"score\":1,\"local\":[-Infinity,0,0,0,1,0]}]}"),
            ErrorCode::InvalidEncoding));
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":[{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\","
                       "\"parent\":null,\"target\":null,\"score\":1,\"local\":[1e50,0,0,0,1,0]}]}"),
            ErrorCode::InvalidEncoding));
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":["
                       "{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\",\"parent\":null,\"target\":null,"
                       "\"score\":1,\"local\":[1e25,0,0,0,1e25,0]},"
                       "{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000002\","
                       "\"parent\":\"a0a0a0a0-0000-0001-0000-000000000001\",\"target\":null,"
                       "\"score\":2,\"local\":[1e25,0,0,0,1e25,0]}]}"),
            ErrorCode::Overflow));

        // Duplicate UUID, missing parent, missing target, self-cycle, 2-node cycle.
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":["
                       "{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\",\"parent\":null,\"target\":null,"
                       "\"score\":1,\"local\":[1,0,0,0,1,0]},"
                       "{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\",\"parent\":null,\"target\":null,"
                       "\"score\":2,\"local\":[1,0,0,0,1,0]}]}"),
            ErrorCode::DuplicateKey));
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":["
                       "{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\","
                       "\"parent\":\"a0a0a0a0-0000-0001-0000-0000000000ff\",\"target\":null,"
                       "\"score\":1,\"local\":[1,0,0,0,1,0]}]}"),
            ErrorCode::MissingDependency));
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":["
                       "{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\",\"parent\":null,"
                       "\"target\":\"a0a0a0a0-0000-0001-0000-0000000000ff\","
                       "\"score\":1,\"local\":[1,0,0,0,1,0]}]}"),
            ErrorCode::MissingDependency));
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":["
                       "{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\","
                       "\"parent\":\"a0a0a0a0-0000-0001-0000-000000000001\",\"target\":null,"
                       "\"score\":1,\"local\":[1,0,0,0,1,0]}]}"),
            ErrorCode::CyclicDependency));
        CHECK(checkJsonRejected(
            StringView("{\"schema\":1,\"entities\":["
                       "{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000001\","
                       "\"parent\":\"a0a0a0a0-0000-0001-0000-000000000002\",\"target\":null,"
                       "\"score\":1,\"local\":[1,0,0,0,1,0]},"
                       "{\"uuid\":\"a0a0a0a0-0000-0001-0000-000000000002\","
                       "\"parent\":\"a0a0a0a0-0000-0001-0000-000000000001\",\"target\":null,"
                       "\"score\":2,\"local\":[1,0,0,0,1,0]}]}"),
            ErrorCode::CyclicDependency));
        jsonCycleRejects += jsonExtraRejects;

        // Valid recovery restore after all rejections succeeds cleanly.
        auto beforeRestoreCanon = scene::Canonical(world, heap.Context());
        CHECK(beforeRestoreCanon);
        auto restoredWk = mgr.Restore(wk, src);
        CHECK(restoredWk);
        SceneWorld* restoredWorld = mgr.Find(restoredWk.Value());
        CHECK(restoredWorld != nullptr && restoredWorld->Entities().AliveCount() == kJsonNodes);
        auto afterRestoreCanon = scene::Canonical(*restoredWorld, heap.Context());
        CHECK(afterRestoreCanon);
        auto restoreDiff = scene::Compare(beforeRestoreCanon.Value().AsSpan(), afterRestoreCanon.Value().AsSpan());
        CHECK(restoreDiff && !restoreDiff.Value().HasValue());
        CHECK(mgr.Stop(restoredWk.Value()));
    }

    // Part C: Binary canonical snapshot & replay truncation, NaN/Inf/-0.0f, and parent cycle rejection.
    uint32_t binaryRejects = 0;
    {
        WorldManager mgr(heap.Context(), 0x4004ULL);
        auto keyRes = mgr.Create(16u);
        CHECK(keyRes);
        SceneWorld& world = *mgr.Find(keyRes.Value());
        EntityHandle chain[4]{};
        for (unsigned i = 0; i < 4u; ++i) {
            auto h = world.Spawn(MakeUuid(0xB1000001ULL, i + 1ULL), {static_cast<int32_t>(i + 10u), {}},
                                 Transform2D(1.0f, 0.0f, static_cast<float>(i), 0.0f, 1.0f, 0.5f));
            CHECK(h);
            chain[i] = h.Value();
            if (i > 0u) {
                CHECK(world.SetParent(chain[i], chain[i - 1u]).IsOk());
            }
        }
        CHECK(world.Refresh().IsOk());

        auto canonRes = scene::Canonical(world, heap.Context());
        CHECK(canonRes);
        const Span<const uint8_t> good = canonRes.Value().AsSpan();
        auto selfCmp = scene::Compare(good, good);
        CHECK(selfCmp && !selfCmp.Value().HasValue());

        // 1. Truncations (non-11B-multiple and 11B-multiple) and trailing record.
        const size_t binTruncs[] = {0u, 1u, scene::kCanonicalRecordBytes - 1u, scene::kCanonicalRecordBytes,
                                    good.Size() - 1u, good.Size() - scene::kCanonicalRecordBytes};
        for (size_t tl : binTruncs) {
            const Span<const uint8_t> cut(good.Data(), tl);
            CHECK(scene::Compare(good, cut).Code() == ErrorCode::InvalidEncoding);
            CHECK(scene::Compare(cut, good).Code() == ErrorCode::InvalidEncoding);
            ++binaryRejects;
        }
        {
            scene::Bytes extra(heap.Context());
            CHECK(extra.Reserve(good.Size() + scene::kCanonicalRecordBytes));
            for (size_t i = 0; i < good.Size(); ++i) {
                CHECK(extra.TryPushBack(good[i]));
            }
            for (size_t i = 0; i < scene::kCanonicalRecordBytes; ++i) {
                CHECK(extra.TryPushBack(0u));
            }
            CHECK(scene::Compare(good, extra.AsSpan()).Code() == ErrorCode::InvalidEncoding);
            ++binaryRejects;
        }

        // Helper to locate a canonical record by (Field, index) and patch its 8-byte little-endian value.
        auto writeU64 = [](uint8_t* p, uint64_t val) noexcept {
            for (unsigned b = 0; b < 8u; ++b) {
                p[b] = static_cast<uint8_t>((val >> (b * 8u)) & 0xFFu);
            }
        };
        auto patchRecord = [&](scene::Bytes& buf, scene::Field field, uint16_t index, uint64_t value) noexcept -> bool {
            for (size_t off = 0; off + scene::kCanonicalRecordBytes <= buf.Size(); off += scene::kCanonicalRecordBytes) {
                const uint8_t f = buf.Data()[off];
                const uint16_t idx =
                    static_cast<uint16_t>(buf.Data()[off + 1u] | (static_cast<uint16_t>(buf.Data()[off + 2u]) << 8u));
                if (f == static_cast<uint8_t>(field) && idx == index) {
                    writeU64(buf.Data() + off + 3u, value);
                    return true;
                }
            }
            return false;
        };
        auto copyGood = [&](scene::Bytes& dst) -> bool {
            dst.Clear();
            if (!dst.Reserve(good.Size())) {
                return false;
            }
            for (size_t i = 0; i < good.Size(); ++i) {
                if (!dst.TryPushBack(good[i])) {
                    return false;
                }
            }
            return true;
        };

        // 2. Non-canonical float payloads (qNaN, +Inf, -Inf, -0.0f, upper-32-bit garbage) in M00..M12.
        const uint64_t badFloatValues[] = {
            0x7FC00000ULL,          // qNaN
            0x7F800000ULL,          // +Inf
            0xFF800000ULL,          // -Inf
            0x80000000ULL,          // non-canonical -0.0f
            0x000000013F800000ULL,  // upper 32 bits non-zero
        };
        for (uint64_t fv : badFloatValues) {
            scene::Bytes bad(heap.Context());
            CHECK(copyGood(bad));
            CHECK(patchRecord(bad, scene::Field::M00, 0u, fv));
            CHECK(scene::Compare(good, bad.AsSpan()).Code() == ErrorCode::InvalidEncoding);
            ++binaryRejects;
        }

        // 3. Binary self-parent cycle, 4-node cycle, dangling parent, and unsorted UUIDs.
        {
            scene::Bytes bad(heap.Context());
            const EntityUUID id0 = MakeUuid(0xB1000001ULL, 1ULL);
            const EntityUUID id3 = MakeUuid(0xB1000001ULL, 4ULL);
            const EntityUUID ghost = MakeUuid(0xB1000001ULL, 999ULL);

            // Self-parent on entity 0
            CHECK(copyGood(bad));
            CHECK(patchRecord(bad, scene::Field::Parent, 0u, id0.high) &&
                  patchRecord(bad, scene::Field::Parent, 1u, id0.low));
            CHECK(scene::Compare(good, bad.AsSpan()).Code() == ErrorCode::InvalidEncoding);
            ++binaryRejects;

            // 4-node cycle: entity 0 -> entity 3 -> entity 2 -> entity 1 -> entity 0
            CHECK(copyGood(bad));
            CHECK(patchRecord(bad, scene::Field::Parent, 0u, id3.high) &&
                  patchRecord(bad, scene::Field::Parent, 1u, id3.low));
            CHECK(scene::Compare(good, bad.AsSpan()).Code() == ErrorCode::InvalidEncoding);
            ++binaryRejects;

            // Dangling parent UUID
            CHECK(copyGood(bad));
            CHECK(patchRecord(bad, scene::Field::Parent, 0u, ghost.high) &&
                  patchRecord(bad, scene::Field::Parent, 1u, ghost.low));
            CHECK(scene::Compare(good, bad.AsSpan()).Code() == ErrorCode::InvalidEncoding);
            ++binaryRejects;

            // Unsorted UUIDs (entity 0 ID > entity 1 ID)
            CHECK(copyGood(bad));
            CHECK(patchRecord(bad, scene::Field::Id, 0u, id3.high) && patchRecord(bad, scene::Field::Id, 1u, id3.low));
            CHECK(scene::Compare(good, bad.AsSpan()).Code() == ErrorCode::InvalidEncoding);
            ++binaryRejects;
        }

        // 4. Binary Replay wire truncation, bad format, and out-of-order commands.
        {
            ReplayHeader hdr{};
            hdr.format = 1;
            hdr.build = 1;
            hdr.scriptMode = 0;
            hdr.inputMap = 1;
            hdr.algorithm = Pcg32::kAlgorithmVersion;
            hdr.hz = 100;
            hdr.seed = 0xC0FFEE123456789AULL;
            hdr.stream = 77ULL;
            hdr.api = 1;
            hdr.bundle = 1;
            hdr.sceneHash = 0x5CE9E1000ULL;
            hdr.floatMode = 0;
            InputLog log(hdr);
            CHECK(log.Record({5u, 0u, 1u, 5}).IsOk());
            CHECK(log.Record({10u, 0u, 2u, -3}).IsOk());
            auto wire = scene::RecordReplay(log, heap.Context());
            CHECK(wire);
            const Span<const uint8_t> rGood = wire.Value().AsSpan();
            CHECK(scene::LoadReplay(rGood, hdr).IsOk());

            CHECK(scene::LoadReplay(Span<const uint8_t>{}, hdr).Code() == ErrorCode::InvalidEncoding);
            CHECK(scene::LoadReplay(Span<const uint8_t>(rGood.Data(), scene::kReplayHeaderBytes - 1u), hdr).Code() ==
                  ErrorCode::InvalidEncoding);
            CHECK(scene::LoadReplay(Span<const uint8_t>(rGood.Data(), rGood.Size() - 1u), hdr).Code() ==
                  ErrorCode::InvalidEncoding);
            binaryRejects += 3u;

            // Corrupt header format -> VersionMismatch
            scene::Bytes badRep(heap.Context());
            CHECK(badRep.Reserve(rGood.Size()));
            for (size_t i = 0; i < rGood.Size(); ++i) {
                CHECK(badRep.TryPushBack(rGood[i]));
            }
            badRep.Data()[0] = 2u;
            CHECK(scene::LoadReplay(badRep.AsSpan(), hdr).Code() == ErrorCode::VersionMismatch);
            ++binaryRejects;

            // Corrupt command 1 targetTick to 0 -> InvalidArgument, and to 2 (< 5 -> out of order) -> InvalidEncoding
            badRep.Data()[0] = 1u;
            writeU64(badRep.Data() + scene::kReplayHeaderBytes + scene::kReplayCommandBytes, 0ULL);
            CHECK(scene::LoadReplay(badRep.AsSpan(), hdr).Code() == ErrorCode::InvalidArgument);
            writeU64(badRep.Data() + scene::kReplayHeaderBytes + scene::kReplayCommandBytes, 2ULL);
            CHECK(scene::LoadReplay(badRep.AsSpan(), hdr).Code() == ErrorCode::InvalidEncoding);
            binaryRejects += 2u;
        }

        CHECK(mgr.Stop(keyRes.Value()).IsOk());
    }

    printf("METRIC CYCLE-02 deferred_indirect_rejects=%u json_deep_rejects=%u binary_rejects=%u tree_damage=0\n",
           deferredCycleRejects, jsonCycleRejects, binaryRejects);
    return true;
}

// ============================================================================
// DET-01 (Req 4): 1,000-Tick Deterministic Multi-Entity Simulation
// Byte-for-byte cross-target canonical fingerprint + replay parity + mutant
// single-bit fault localization + Native/WASM throughput & P95 measurement.
// ============================================================================
struct DetRunResult {
    Sha256Digest streamDigest{};
    uint64_t totalCanonicalBytes = 0;
    Array<Sha256Digest> perTickDigests;
    Array<uint32_t> perTickBytes;
    Array<Optional<scene::Bytes>> checkpoints; // ticks 1, 250, 500, 750, 1000
    Array<uint64_t> pureStepNs;
    Array<uint64_t> fullTickNs;
    uint64_t totalEventsEmitted = 0;
    uint64_t totalReparentsQueued = 0;
    uint64_t totalRespawns = 0;

    explicit DetRunResult(AllocatorContext alloc)
        : perTickDigests(alloc), perTickBytes(alloc), checkpoints(alloc), pureStepNs(alloc), fullTickNs(alloc) {}
};

constexpr uint32_t kDetTicks = 1000;
constexpr uint32_t kDetInitialEntities = 64;
constexpr uint32_t kCheckpointTicks[5] = {1, 250, 500, 750, 1000};

int FindCheckpointSlot(uint64_t tick) noexcept {
    for (int i = 0; i < 5; ++i) {
        if (tick == kCheckpointTicks[i]) {
            return i;
        }
    }
    return -1;
}

ReplayHeader MakeDetHeader() noexcept {
    ReplayHeader hdr;
    hdr.format = 1;
    hdr.build = 1;
    hdr.scriptMode = 0;
    hdr.inputMap = 1;
    hdr.algorithm = Pcg32::kAlgorithmVersion;
    hdr.hz = 100;
    hdr.seed = 0xC0FFEE123456789AULL;
    hdr.stream = 77ULL;
    hdr.api = 1;
    hdr.bundle = 1;
    hdr.sceneHash = 0x5CE9E1000ULL;
    hdr.floatMode = 0;
    return hdr;
}

Result<InputLog> BuildDetInputLog(bool mutantAt500) {
    InputLog log(MakeDetHeader());
    uint64_t seqBySource[4] = {1, 1, 1, 1};
    // Schedule 120 deterministic external commands across ticks 1..999 (including ties on tick 500).
    for (uint32_t i = 0; i < 120u; ++i) {
        uint64_t tick = static_cast<uint64_t>((i * 8u) + 1u);
        uint32_t src = i % 4u;
        int32_t amount = static_cast<int32_t>((i % 19u) - 9);
        if (i == 62u) {
            tick = 500;
            src = 2;
            amount = mutantAt500 ? 18 : 17;
        } else if (i == 63u) {
            tick = 500;
            src = 1;
            amount = -4;
        } else if (tick > 999u) {
            tick = 999u;
        }
        ExternalCommand cmd{tick, src, seqBySource[src]++, amount};
        auto rec = log.Record(cmd);
        if (!rec) {
            return rec.GetError();
        }
    }
    return log;
}

struct DetSimContext {
    SceneWorld* world = nullptr;
    Timeline* timeline = nullptr;
    AllocatorContext alloc{};
    DetRunResult* result = nullptr;
    Pcg32 simRng{0x123456789ABCDEF0ULL, 99};
    Sha256 streamHasher{};
    uint64_t tickStartNs = 0;
    // Stable logical entity table by UUID (independent of local EntityHandle slot order!).
    // Tier 0: indices 0..3 (roots)
    // Tier 1: indices 4..15 (mid-branch)
    // Tier 2: indices 16..31 (sub-branch)
    // Tier 3: indices 32..63 (leaves, rotated via destroy+respawn)
    FixedArray<EntityUUID, kDetInitialEntities> slotUuids{};
    uint64_t nextRespawnLo = 10000;
    bool pendingRespawnPair = false;
    uint32_t respawnSlotA = 0;
    uint32_t respawnSlotB = 0;
};

void DetStageCallback(void* state, SceneStage stage) {
    auto& ctx = *static_cast<DetSimContext*>(state);
    SceneWorld& world = *ctx.world;
    Timeline& timeline = *ctx.timeline;
    const uint64_t tick = timeline.State().tick;
    if (stage != SceneStage::FixedUpdate) {
        return;
    }

    // 1. Emit 2 deterministic SceneEvents per tick (phases 1 and 2).
    const uint32_t r0 = ctx.simRng.NextU32();
    const uint32_t r1 = ctx.simRng.NextU32();
    (void)timeline.Emit({{tick, 1, 10, static_cast<uint64_t>(r0 & 0xFFu), 0}, static_cast<int32_t>(r0 % 23u) - 11});
    (void)timeline.Emit({{tick, 2, 20, static_cast<uint64_t>(r1 & 0xFFu), 1}, static_cast<int32_t>(r1 % 17u) - 8});
    ctx.result->totalEventsEmitted += 2;

    // 2. Mutate 8 entities' local transforms with exact dyadic affine values.
    for (uint32_t k = 0; k < 8u; ++k) {
        const uint32_t idx = (static_cast<uint32_t>(tick) * 7u + k * 5u) % kDetInitialEntities;
        const EntityHandle h = world.Resolve(ctx.slotUuids[idx]);
        if (h.IsValid()) {
            const uint32_t mseed = ctx.simRng.NextU32();
            (void)world.SetLocal(h, MakeDyadicTransform(mseed));
        }
    }

    // 3. Every 5 ticks, queue 2 acyclic DeferParent moves (tier 2 -> tier 1, tier 3 -> tier 2).
    if (tick % 5u == 0u) {
        const uint32_t t2ChildIdx = 16u + (ctx.simRng.NextU32() % 16u);
        const uint32_t t1ParentIdx = 4u + (ctx.simRng.NextU32() % 12u);
        const EntityHandle c1 = world.Resolve(ctx.slotUuids[t2ChildIdx]);
        const EntityHandle p1 = world.Resolve(ctx.slotUuids[t1ParentIdx]);
        if (c1.IsValid() && p1.IsValid()) {
            if (world.DeferParent({world.Key(), c1}, {world.Key(), p1})) {
                ++ctx.result->totalReparentsQueued;
            }
        }
        const uint32_t t3ChildIdx = 32u + (ctx.simRng.NextU32() % 32u);
        const uint32_t t2ParentIdx = 16u + (ctx.simRng.NextU32() % 16u);
        const EntityHandle c2 = world.Resolve(ctx.slotUuids[t3ChildIdx]);
        const EntityHandle p2 = world.Resolve(ctx.slotUuids[t2ParentIdx]);
        if (c2.IsValid() && p2.IsValid()) {
            if (world.DeferParent({world.Key(), c2}, {world.Key(), p2})) {
                ++ctx.result->totalReparentsQueued;
            }
        }
    }

    // 4. Every 20 ticks (on tick 19, 39, ...), queue Destroy on 2 leaf-tier entities
    // so the structural boundary before tick+1 respawns fresh replacements.
    if (tick % 20u == 19u && tick < kDetTicks) {
        const uint32_t aIdx = 32u + static_cast<uint32_t>((tick / 20u) * 2u) % 32u;
        const uint32_t bIdx = 32u + static_cast<uint32_t>((tick / 20u) * 2u + 1u) % 32u;
        const EntityHandle ha = world.Resolve(ctx.slotUuids[aIdx]);
        const EntityHandle hb = world.Resolve(ctx.slotUuids[bIdx]);
        if (ha.IsValid() && hb.IsValid()) {
            if (world.Destroy({world.Key(), ha}) && world.Destroy({world.Key(), hb})) {
                ctx.pendingRespawnPair = true;
                ctx.respawnSlotA = aIdx;
                ctx.respawnSlotB = bIdx;
            }
        }
    }
}

Result<void> DetTickObserver(void* state, const SceneWorld& world) {
    auto& ctx = *static_cast<DetSimContext*>(state);
    const uint64_t pureEndNs = NowNanoseconds();
    const uint64_t pureNs = pureEndNs >= ctx.tickStartNs ? (pureEndNs - ctx.tickStartNs) : 0ULL;

    const uint64_t tick = ctx.timeline->State().tick;
    if (tick == 0 || tick > kDetTicks) {
        return scene::Fail(ErrorCode::InvalidState, "det tick range");
    }

    auto canonical = scene::Canonical(world, *ctx.timeline, ctx.alloc);
    if (!canonical) {
        return canonical.GetError();
    }
    const Span<const uint8_t> bytes = canonical.Value().AsSpan();
    const Sha256Digest tickDigest = Sha256::Hash(bytes);
    ctx.streamHasher.Update(bytes);
    ctx.result->totalCanonicalBytes += bytes.Size();

    if (!ctx.result->perTickDigests.TryPushBack(tickDigest) ||
        !ctx.result->perTickBytes.TryPushBack(static_cast<uint32_t>(bytes.Size()))) {
        return scene::Fail(ErrorCode::OutOfCapacity, "det digest store");
    }

    const int cpSlot = FindCheckpointSlot(tick);
    if (cpSlot >= 0) {
        ctx.result->checkpoints.Data()[static_cast<size_t>(cpSlot)] = Optional<scene::Bytes>(std::move(canonical.Value()));
    }

    const uint64_t fullEndNs = NowNanoseconds();
    const uint64_t fullNs = fullEndNs >= ctx.tickStartNs ? (fullEndNs - ctx.tickStartNs) : 0ULL;
    if (!ctx.result->pureStepNs.TryPushBack(pureNs) || !ctx.result->fullTickNs.TryPushBack(fullNs)) {
        return scene::Fail(ErrorCode::OutOfCapacity, "det timing store");
    }
    return {};
}

bool ExecuteDet1000Run(HeapAllocator& heap, bool replayMode, bool mutantAt500, DetRunResult& out) {
    CHECK(out.perTickDigests.Reserve(kDetTicks));
    CHECK(out.perTickBytes.Reserve(kDetTicks));
    CHECK(out.checkpoints.Reserve(5));
    for (int i = 0; i < 5; ++i) {
        CHECK(out.checkpoints.TryPushBack(Optional<scene::Bytes>{}));
    }
    CHECK(out.pureStepNs.Reserve(kDetTicks));
    CHECK(out.fullTickNs.Reserve(kDetTicks));

    auto logRes = BuildDetInputLog(mutantAt500);
    CHECK(logRes);
    const InputLog& fullLog = logRes.Value();
    const ReplayHeader header = MakeDetHeader();

    // Use distinct session and generation between baseline and replay to prove
    // canonical fingerprints are completely invariant to WorldKey/session/handle order.
    WorldManager mgr(heap.Context(), replayMode ? 202ULL : 101ULL, replayMode ? 0x30000ULL : 1ULL);
    auto keyRes = mgr.Create();
    CHECK(keyRes);
    const WorldKey wk = keyRes.Value();
    SceneWorld& world = *mgr.Find(wk);

    Unique<Timeline> timelinePtr = MakeUnique<Timeline>(heap.Context(), heap.Context());
    CHECK(static_cast<bool>(timelinePtr));
    Timeline& timeline = *timelinePtr;

    DetSimContext ctx;
    ctx.world = &world;
    ctx.timeline = &timeline;
    ctx.alloc = heap.Context();
    ctx.result = &out;

    for (uint32_t i = 0; i < kDetInitialEntities; ++i) {
        ctx.slotUuids[i] = MakeUuid(0xDE701000ULL, i + 1ULL);
    }

    // Spawn entities in forward order for baseline, REVERSED order for replay!
    for (uint32_t step = 0; step < kDetInitialEntities; ++step) {
        const uint32_t idx = replayMode ? (kDetInitialEntities - 1u - step) : step;
        const EntityUUID target = idx > 0 ? ctx.slotUuids[idx - 1u] : EntityUUID{};
        auto spawned = world.Spawn(ctx.slotUuids[idx], {static_cast<int32_t>(idx * 11u), target},
                                   MakeDyadicTransform(idx * 13u + 7u));
        CHECK(spawned);
    }
    // Build identical 4-tier logical hierarchy by UUID resolution.
    for (uint32_t idx = 4u; idx < kDetInitialEntities; ++idx) {
        uint32_t parentIdx = 0;
        if (idx < 16u) {
            parentIdx = (idx - 4u) / 3u; // tier 1 -> tier 0 (0..3)
        } else if (idx < 32u) {
            parentIdx = 4u + ((idx - 16u) * 12u) / 16u; // tier 2 -> tier 1 (4..15)
        } else {
            parentIdx = 16u + (idx - 32u) / 2u; // tier 3 -> tier 2 (16..31)
        }
        CHECK(world.SetParent(world.Resolve(ctx.slotUuids[idx]), world.Resolve(ctx.slotUuids[parentIdx])));
    }
    CHECK(world.Refresh());

    timeline.onStage = {DetStageCallback, &ctx};
    timeline.onTick = {DetTickObserver, &ctx};

    if (replayMode) {
        auto wire = scene::RecordReplay(fullLog, heap.Context());
        CHECK(wire);
        auto loaded = scene::LoadReplay(wire.Value().AsSpan(), header);
        CHECK(loaded);
        CHECK(timeline.Configure(header, loaded.Value(), true));
    } else {
        InputLog emptyLog(header);
        CHECK(timeline.Configure(header, emptyLog, false));
    }

    const TimelineConfig frameCfg{0.01, 0.25, 4, true};
    size_t nextCmd = 0;
    const Span<const ExternalCommand> allCmds = fullLog.Commands();

    for (uint32_t tick = 1; tick <= kDetTicks; ++tick) {
        // Structural boundary respawn for the 2 leaves destroyed at end of tick-1.
        if (ctx.pendingRespawnPair) {
            ctx.pendingRespawnPair = false;
            const uint32_t slots[2] = {ctx.respawnSlotA, ctx.respawnSlotB};
            for (int k = 0; k < 2; ++k) {
                const uint32_t slotIdx = slots[k];
                const EntityUUID freshUuid = MakeUuid(0xDE702000ULL + tick, ctx.nextRespawnLo++);
                ctx.slotUuids[slotIdx] = freshUuid;
                const uint32_t parentIdx = 16u + (slotIdx - 32u) / 2u;
                auto spawned = world.Spawn(freshUuid, {static_cast<int32_t>(tick * 3u + k), ctx.slotUuids[parentIdx]},
                                           MakeDyadicTransform(tick * 17u + slotIdx));
                CHECK(spawned);
                CHECK(world.SetParent(spawned.Value(), world.Resolve(ctx.slotUuids[parentIdx])));
                ++out.totalRespawns;
            }
        }

        if (!replayMode) {
            while (nextCmd < allCmds.Size() && allCmds[nextCmd].targetTick == tick) {
                CHECK(timeline.Submit(allCmds[nextCmd]));
                ++nextCmd;
            }
            ctx.tickStartNs = NowNanoseconds();
            CHECK(timeline.StepFixedTicks(world, 1));
        } else {
            // Exercise Frame() with split sub-frame delta (0.004 + 0.006 = 0.01s -> 1 tick)
            // to prove Frame() and StepFixedTicks() produce identical canonical states.
            CHECK(timeline.Frame(world, 0.004, false, frameCfg));
            ctx.tickStartNs = NowNanoseconds();
            CHECK(timeline.Frame(world, 0.006, false, frameCfg));
        }
        CHECK(timeline.State().tick == tick);
    }

    CHECK(timeline.State().tick == kDetTicks);
    CHECK(timeline.Confirmations() == (replayMode ? 0ULL : static_cast<uint64_t>(allCmds.Size())));
    CHECK(out.perTickDigests.Size() == kDetTicks);
    out.streamDigest = ctx.streamHasher.Finalize();

    CHECK(mgr.Stop(wk));
    return true;
}

bool TestDeterministic1000TicksAndP95(HeapAllocator& heap) {
    DetRunResult baseline(heap.Context());
    DetRunResult replay(heap.Context());
    DetRunResult mutant(heap.Context());

    CHECK(ExecuteDet1000Run(heap, false, false, baseline));
    CHECK(ExecuteDet1000Run(heap, true, false, replay));
    CHECK(ExecuteDet1000Run(heap, true, true, mutant));

    // 1. Baseline vs Reversed-Handle Frame() Replay: ALL 1,000 ticks MUST match bit-for-bit!
    CHECK(baseline.streamDigest == replay.streamDigest);
    CHECK(baseline.totalCanonicalBytes == replay.totalCanonicalBytes);
    for (uint32_t i = 0; i < kDetTicks; ++i) {
        CHECK(baseline.perTickDigests.Data()[i] == replay.perTickDigests.Data()[i]);
        CHECK(baseline.perTickBytes.Data()[i] == replay.perTickBytes.Data()[i]);
    }
    for (int cp = 0; cp < 5; ++cp) {
        CHECK(baseline.checkpoints.Data()[static_cast<size_t>(cp)].HasValue());
        CHECK(replay.checkpoints.Data()[static_cast<size_t>(cp)].HasValue());
        auto diff = scene::Compare(baseline.checkpoints.Data()[static_cast<size_t>(cp)].Value().AsSpan(),
                                   replay.checkpoints.Data()[static_cast<size_t>(cp)].Value().AsSpan());
        CHECK(diff && !diff.Value().HasValue());
    }

    // 2. Mutant at tick 500: ticks 1..499 identical, tick 500 diverges at Field::Total!
    for (uint32_t i = 0; i < 499u; ++i) {
        CHECK(baseline.perTickDigests.Data()[i] == mutant.perTickDigests.Data()[i]);
    }
    CHECK(!(baseline.perTickDigests.Data()[499] == mutant.perTickDigests.Data()[499]));
    // Checkpoint index 2 is tick 500.
    auto mutantDiff = scene::Compare(baseline.checkpoints.Data()[2].Value().AsSpan(),
                                     mutant.checkpoints.Data()[2].Value().AsSpan());
    CHECK(mutantDiff && mutantDiff.Value().HasValue());
    CHECK(mutantDiff.Value().Value().tick == 500u);
    CHECK(mutantDiff.Value().Value().field == scene::Field::Total);

    // 3. Emit deterministic per-tick SHA-256 stream & checkpoints for cross-target verification.
    for (uint32_t i = 0; i < kDetTicks; ++i) {
        char hex[65]{};
        baseline.perTickDigests.Data()[i].ToHex(hex);
        printf("TICK_HASH %u %u %s\n", i + 1u, baseline.perTickBytes.Data()[i], hex);
    }
    char streamHex[65]{};
    baseline.streamDigest.ToHex(streamHex);
    printf("DET1000_STREAM_SHA256 %llu %s\n", static_cast<unsigned long long>(baseline.totalCanonicalBytes), streamHex);

    char mutantStreamHex[65]{};
    mutant.streamDigest.ToHex(mutantStreamHex);
    printf("DET1000_MUTANT_SHA256 %llu %s\n", static_cast<unsigned long long>(mutant.totalCanonicalBytes),
           mutantStreamHex);

    for (int cp = 0; cp < 5; ++cp) {
        const auto& bytes = baseline.checkpoints.Data()[static_cast<size_t>(cp)].Value();
        printf("CHECKPOINT_HEX %u ", kCheckpointTicks[cp]);
        for (size_t b = 0; b < bytes.Size(); ++b) {
            printf("%02x", static_cast<unsigned>(bytes.Data()[b]));
        }
        printf("\n");
    }

    const LatencyStats pureStats = ComputeLatencyStats(baseline.pureStepNs.AsSpan());
    const LatencyStats fullStats = ComputeLatencyStats(baseline.fullTickNs.AsSpan());
    printf("METRIC DET-01 ticks=%u canonical_bytes=%llu events=%llu reparents=%llu respawns=%llu "
           "mutant_first_tick=%llu mutant_field=%u\n",
           kDetTicks, static_cast<unsigned long long>(baseline.totalCanonicalBytes),
           static_cast<unsigned long long>(baseline.totalEventsEmitted),
           static_cast<unsigned long long>(baseline.totalReparentsQueued),
           static_cast<unsigned long long>(baseline.totalRespawns),
           static_cast<unsigned long long>(mutantDiff.Value().Value().tick),
           static_cast<unsigned>(mutantDiff.Value().Value().field));
    printf("PERF det1000_pure_step samples=%llu p50_us=%.3f p95_us=%.3f p99_us=%.3f mean_us=%.3f ticks_per_s=%.1f\n",
           static_cast<unsigned long long>(pureStats.count), pureStats.p50Us, pureStats.p95Us, pureStats.p99Us,
           pureStats.meanUs, pureStats.opsPerSec);
    printf("PERF det1000_full_tick samples=%llu p50_us=%.3f p95_us=%.3f p99_us=%.3f mean_us=%.3f ticks_per_s=%.1f\n",
           static_cast<unsigned long long>(fullStats.count), fullStats.p50Us, fullStats.p95Us, fullStats.p99Us,
           fullStats.meanUs, fullStats.opsPerSec);
    return true;
}

// ============================================================================
// TX-01 (C06-01): Full-Capacity Turnover + Second-Batch / Refresh Failure
// Rollback, O(N) UUID Preflight, Parent-Deleted/Child-Retained, Inversion,
// Extended 257/1024 Sync, ComponentPool Mid-OOM Cleanup, Destruction Late
// Callbacks, and Last-Reader Snapshot Residency Zeroing.
// ============================================================================
struct StressAllocGate final : IAllocator {
    explicit StressAllocGate(HeapAllocator& backing) noexcept : heap(backing) {}
    uint64_t InstanceId() const noexcept override { return id; }
    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (remaining == 0u) {
            return nullptr;
        }
        --remaining;
        return heap.Allocate(bytes, alignment);
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        return heap.Deallocate(ptr, bytes, alignment);
    }
    HeapAllocator& heap;
    const uint64_t id = NextAllocatorInstanceId();
    uint32_t remaining = UINT32_MAX;
};

bool TestTransactionalPreflightAndRollback(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    uint64_t negativeRejects = 0;
    uint64_t steadyAllocs = 0;
    uint64_t peakPoolOomBytes = 0;

    // 1. Full-capacity (64/64) cumulative turnover (> capacity: 5 waves = 320 entities) +
    //    multi-batch (2x32) second-half failure rollback preserving handles, hierarchy,
    //    WorldKey, ComponentPool reverse index, and SnapshotReader.
    {
        constexpr uint32_t kCap = 64u;
        WorldManager mgr(alloc, 0xC06101ULL);
        auto wkRes = mgr.Create(kCap);
        CHECK(wkRes);
        const WorldKey wk = wkRes.Value();
        SceneWorld& world = *mgr.Find(wk);
        uint64_t destroyCbs = 0;
        world.onDestroy = {[](void* p, EntityUUID) { ++(*static_cast<uint64_t*>(p)); }, &destroyCbs};

        scene::SyncPlanner planner(alloc);
        CHECK(planner.Reserve(kCap).IsOk());
        Array<scene::EntitySpec> roster(alloc);
        CHECK(roster.Reserve(kCap + 1u));

        const uint64_t allocsBeforeWaves = heap.TotalAllocationCount();
        for (uint32_t wave = 1u; wave <= 5u; ++wave) {
            roster.Clear();
            for (uint32_t i = 0u; i < kCap; ++i) {
                const uint32_t idx = kCap - 1u - i; // reverse child-before-parent order!
                const EntityUUID id = MakeUuid(0x7100ULL + wave, idx + 1u);
                const EntityUUID parent = (idx >= 4u) ? MakeUuid(0x7100ULL + wave, (idx - 4u) / 2u + 1u) : EntityUUID{};
                CHECK(roster.TryPushBack({id, parent, Transform2D::Translation(Vec2(1.0f, 0.25f)),
                                          {static_cast<int32_t>(wave * 1000u + idx), {}}}));
            }
            auto st = planner.Sync(world, roster.AsSpan());
            CHECK(st && world.Entities().AliveCount() == kCap);
            if (wave > 1u) {
                CHECK(st.Value().destroyBatches == 2u && st.Value().removedCount == kCap);
            }
        }
        steadyAllocs = heap.TotalAllocationCount() - allocsBeforeWaves;
        CHECK(steadyAllocs == 0u);
        CHECK(destroyCbs == 4u * kCap);

        // Normal move reuses handle and only updates the single moved entity.
        const EntityHandle beforeMoveH = world.Resolve(MakeUuid(0x7105ULL, 64u));
        roster.Data()[0].local = Transform2D::Translation(Vec2(9.0f, 0.25f));
        auto moveSt = planner.Sync(world, roster.AsSpan());
        CHECK(moveSt && moveSt.Value().localUpdatedCount == 1u && moveSt.Value().refreshedCount == 1u &&
              world.Resolve(MakeUuid(0x7105ULL, 64u)) == beforeMoveH);
        // No-op sync does 0 refreshes.
        auto noopSt = planner.Sync(world, roster.AsSpan());
        CHECK(noopSt && noopSt.Value().localUpdatedCount == 0u && noopSt.Value().refreshedCount == 0u);

        // Attach ComponentPool + SnapshotReader before injecting failures.
        ComponentPool<int32_t> extPool(world.Entities(), alloc);
        CHECK(extPool.Reserve(kCap).IsOk());
        Array<EntityHandle> oldHandles(alloc);
        CHECK(oldHandles.Reserve(kCap));
        for (uint32_t i = 0u; i < kCap; ++i) {
            const EntityHandle h = world.Resolve(MakeUuid(0x7105ULL, i + 1u));
            CHECK(h.IsValid() && h.Generation() == 5u);
            CHECK(oldHandles.TryPushBack(h));
            CHECK(extPool.Add(h, static_cast<int32_t>(9000 + i)).IsOk());
        }
        auto snapBefore = world.ReadSnapshot();
        CHECK(snapBefore);
        SnapshotReader reader = std::move(snapBefore.Value());
        auto canonBefore = scene::Canonical(world, alloc);
        CHECK(canonBefore);

        // Inject 5 distinct second-batch/preflight failures: duplicate UUID, deep cycle,
        // non-finite local, finite-local world overflow, and 65th entity over capacity.
        Array<scene::EntitySpec> bad(alloc);
        CHECK(bad.Reserve(kCap + 1u));
        for (uint32_t i = 0u; i < kCap; ++i) {
            CHECK(bad.TryPushBack({MakeUuid(0x7200ULL, i + 1u), {}, Transform2D::Translation(Vec2(1.0f, 0.0f)),
                                   {static_cast<int32_t>(i), {}}}));
        }

        // a) Duplicate UUID at index 63
        bad.Data()[63].id = bad.Data()[0].id;
        CHECK(planner.Sync(world, bad.AsSpan()).Code() == ErrorCode::DuplicateKey);
        ++negativeRejects;
        bad.Data()[63].id = MakeUuid(0x7200ULL, 64u);

        // b) Deep 64-node cycle
        for (uint32_t i = 0u; i < kCap; ++i) {
            bad.Data()[i].parent = MakeUuid(0x7200ULL, ((i + 1u) % kCap) + 1u);
        }
        CHECK(planner.Sync(world, bad.AsSpan()).Code() == ErrorCode::CyclicDependency);
        ++negativeRejects;
        for (uint32_t i = 0u; i < kCap; ++i) {
            bad.Data()[i].parent = {};
        }

        // c) Non-finite local transform at index 63
        bad.Data()[63].local = Transform2D(INFINITY, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f);
        CHECK(planner.Sync(world, bad.AsSpan()).Code() == ErrorCode::InvalidArgument);
        ++negativeRejects;

        // d) Finite locals causing Refresh() overflow on item 63
        bad.Data()[62].local = Transform2D(1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f);
        bad.Data()[63].local = Transform2D(1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f);
        bad.Data()[63].parent = bad.Data()[62].id;
        CHECK(planner.Sync(world, bad.AsSpan()).Code() == ErrorCode::Overflow);
        ++negativeRejects;

        // e) 65th entity over capacity
        bad.Data()[62].local = Transform2D::Translation(Vec2(1.0f, 0.0f));
        bad.Data()[63].local = Transform2D::Translation(Vec2(1.0f, 0.0f));
        bad.Data()[63].parent = {};
        CHECK(bad.TryPushBack({MakeUuid(0x7200ULL, 65u), {}, {}, {}}));
        CHECK(planner.Sync(world, bad.AsSpan()).Code() == ErrorCode::OutOfCapacity);
        ++negativeRejects;

        // Assert ZERO damage: 0 destroys, all 64 handles + parents + WorldKey + ComponentPool + Reader intact!
        CHECK(destroyCbs == 4u * kCap);
        CHECK(world.Key() == wk && mgr.Find(wk) == &world);
        CHECK(world.Entities().AliveCount() == kCap);
        for (uint32_t i = 0u; i < kCap; ++i) {
            const EntityHandle h = oldHandles.Data()[i];
            CHECK(world.Entities().IsAlive(h));
            CHECK(extPool.Get(h) != nullptr && *extPool.Get(h) == static_cast<int32_t>(9000 + i));
            if (i >= 4u) {
                CHECK(world.Tree().Get(h)->parent == oldHandles.Data()[(i - 4u) / 2u]);
            }
        }
        CHECK(reader.Rows().Size() == kCap && reader.Rows()[0].data.score == 5000);
        auto canonAfter = scene::Canonical(world, alloc);
        CHECK(canonAfter);
        auto diff = scene::Compare(canonBefore.Value().AsSpan(), canonAfter.Value().AsSpan());
        CHECK(diff && !diff.Value().HasValue());

        // Retire extPool, trim 65th entity, and verify immediate recovery + parent-child inversion!
        for (uint32_t i = 0u; i < kCap; ++i) {
            CHECK(extPool.Remove(oldHandles.Data()[i]).IsOk());
        }
        bad.PopBack();
        // Set up parent-deleted / child-retained + parent-child inversion on next two syncs.
        CHECK(planner.Sync(world, bad.AsSpan()).IsOk());
        CHECK(destroyCbs == 5u * kCap);
        const EntityHandle keepA = world.Resolve(MakeUuid(0x7200ULL, 1u));
        const EntityHandle keepB = world.Resolve(MakeUuid(0x7200ULL, 2u));
        const EntityHandle keepC = world.Resolve(MakeUuid(0x7200ULL, 3u));
        CHECK(world.SetParent(keepB, keepA).IsOk() && world.SetParent(keepC, keepB).IsOk() && world.Refresh().IsOk());

        // Delete keepA while keepB & keepC survive AND invert keepB -> keepC into keepC -> keepB!
        Array<scene::EntitySpec> invert(alloc);
        CHECK(invert.Reserve(2u));
        CHECK(invert.TryPushBack({MakeUuid(0x7200ULL, 3u), {}, Transform2D::Translation(Vec2(10.0f, 0.0f)), {3, {}}}));
        CHECK(invert.TryPushBack({MakeUuid(0x7200ULL, 2u), MakeUuid(0x7200ULL, 3u),
                                  Transform2D::Translation(Vec2(4.0f, 0.0f)), {2, {}}}));
        auto invRes = planner.Sync(world, invert.AsSpan());
        CHECK(invRes && invRes.Value().detachedBeforeRemoveCount == 1u && world.Resolve(MakeUuid(0x7200ULL, 2u)) == keepB &&
              world.Resolve(MakeUuid(0x7200ULL, 3u)) == keepC && !world.Entities().IsAlive(keepA));
        CHECK(world.Tree().Get(keepB)->parent == keepC &&
              world.Tree().Get(keepB)->worldMatrix.ApproxEquals(Transform2D::Translation(Vec2(14.0f, 0.0f))));

        // Low-level CommitInternal dry-run overflow + DiscardPending + RefreshAtomic rollback.
        const EntityHandle ovfA = world.Spawn(MakeUuid(0x7300ULL, 1u), {1}, Transform2D(1e25f, 0, 0, 0, 1e25f, 0)).Value();
        const EntityHandle ovfB = world.Spawn(MakeUuid(0x7300ULL, 2u), {2}, Transform2D(1e25f, 0, 0, 0, 1e25f, 0)).Value();
        CHECK(world.Refresh().IsOk());
        CHECK(world.Destroy({wk, keepB}).IsOk());
        CHECK(world.DeferParent({wk, ovfB}, {wk, ovfA}).IsOk());
        CHECK(world.Commit().Code() == ErrorCode::Overflow);
        ++negativeRejects;
        CHECK(world.Entities().IsAlive(keepB) && world.Entities().Pending(keepB));
        CHECK(world.DiscardPending().IsOk() && !world.Entities().Pending(keepB));

        // Hold reader across Stop() and verify residency returns to 0 on last reader exit!
        CHECK(mgr.Stop(wk).IsOk());
        CHECK(reader.IsValid() && reader.Rows().Size() == kCap);
    }

    // 2. Single-world extended capacities (257 and 1024 entities) via SyncPlanner + WorldManager::Replace.
    for (uint32_t extCap : {257u, 1024u}) {
        WorldManager mgr(alloc, 0xC06200ULL + extCap);
        auto wk1 = mgr.Create(extCap);
        CHECK(wk1);
        scene::SyncPlanner planner(alloc);
        CHECK(planner.Reserve(extCap).IsOk());
        Array<scene::EntitySpec> specs(alloc);
        CHECK(specs.Reserve(extCap));
        for (uint32_t i = 0u; i < extCap; ++i) {
            const uint32_t idx = extCap - 1u - i;
            const EntityUUID parent = (idx == 0u) ? EntityUUID{} : MakeUuid(0x8000ULL + extCap, (idx - 1u) / 4u + 1u);
            CHECK(specs.TryPushBack({MakeUuid(0x8000ULL + extCap, idx + 1u), parent,
                                     Transform2D::Translation(Vec2(0.5f, 0.25f)), {static_cast<int32_t>(idx), {}}}));
        }
        auto nextKey = mgr.NextReplacementKey(wk1.Value());
        CHECK(nextKey);
        Unique<SceneWorld> cand = MakeUnique<SceneWorld>(alloc, nextKey.Value(), alloc, extCap);
        CHECK(cand && cand->Initialize().IsOk());
        auto pop = planner.PopulateCandidate(*cand, specs.AsSpan());
        CHECK(pop && pop.Value().spawnedCount == extCap && cand->Entities().AliveCount() == extCap);
        auto ticketOld = mgr.BeginWorldRequest(wk1.Value(), 1u);
        CHECK(ticketOld);
        auto wk2 = mgr.Replace(wk1.Value(), cand);
        CHECK(wk2 && !cand && mgr.Find(wk1.Value()) == nullptr && mgr.Find(wk2.Value()) != nullptr);
        CHECK(mgr.ConsumeWorldTicket(ticketOld.Value()).Code() == ErrorCode::InvalidHandle);
        ++negativeRejects;
        auto ticketNew = mgr.BeginWorldRequest(wk2.Value(), 2u);
        CHECK(ticketNew && mgr.ConsumeWorldTicket(ticketNew.Value()).IsOk());
        CHECK(mgr.ConsumeWorldTicket(ticketNew.Value()).Code() == ErrorCode::StaleLease);
        ++negativeRejects;
        CHECK(mgr.Stop(wk2.Value()).IsOk());
    }

    // 3. ComponentPool::Reserve mid-OOM (steps 0..3) leaves 0 retained bytes immediately.
    {
        HeapAllocator localHeap;
        StressAllocGate gate(localHeap);
        EntityRegistry reg(16u, PackWorld(1, 1));
        EntityHandle h0 = reg.Create().Value();
        EntityHandle h1 = reg.Create().Value();
        for (uint32_t failStep = 0u; failStep < 4u; ++failStep) {
            ComponentPool<int32_t> pool(reg, MakeAllocatorContext(gate));
            gate.remaining = failStep;
            CHECK(pool.Reserve(8u).Code() == ErrorCode::OutOfMemory);
            gate.remaining = UINT32_MAX;
            if (localHeap.ActiveBytes() > peakPoolOomBytes) {
                peakPoolOomBytes = localHeap.ActiveBytes();
            }
            CHECK(localHeap.ActiveBytes() == 0u && localHeap.ActiveCount() == 0u);
            CHECK(pool.Reserve(8u).IsOk() && pool.Add(h0, 11).IsOk() && pool.Add(h1, 22).IsOk());
            CHECK(pool.Remove(h0).IsOk() && pool.Get(h0) == nullptr && *pool.Get(h1) == 22);
            ++negativeRejects;
        }
    }

    // 4. Multi-reader SnapshotReader residency drops to exact 0 only when last reader exits.
    {
        HeapAllocator localHeap;
        SnapshotReader r1;
        SnapshotReader r2;
        {
            WorldManager mgr(localHeap.Context(), 0xC06300ULL);
            const WorldKey wk = mgr.Create(32u).Value();
            SceneWorld& w = *mgr.Find(wk);
            for (uint32_t i = 0u; i < 32u; ++i) {
                CHECK(w.Spawn(MakeUuid(0x9100ULL, i + 1u), {static_cast<int32_t>(i), {}}).IsOk());
            }
            auto snap = w.ReadSnapshot();
            CHECK(snap);
            r1 = std::move(snap.Value());
            r2 = r1;
            CHECK(mgr.Stop(wk).IsOk());
        }
        const uint64_t bytesWithReaders = localHeap.ActiveBytes();
        CHECK(bytesWithReaders > 0u && r1.UseCount() == 2u && r1.ResidentBytes() > 0u);
        r1.Reset();
        CHECK(localHeap.ActiveBytes() == bytesWithReaders && r2.UseCount() == 1u && r2.Rows().Size() == 32u);
        r2.Reset();
        CHECK(localHeap.ActiveBytes() == 0u && localHeap.ActiveCount() == 0u);
    }

    // 5. Prefab SwitchScene & SpawnPrefabBatch UUID conflict rollback + mid-switch overflow recovery.
    uint64_t prefabRollbacks = 0;
    {
        WorldManager mgr(alloc, 0xC06400ULL);
        auto wkRes = mgr.Create(16u);
        CHECK(wkRes);
        SceneWorld& world = *mgr.Find(wkRes.Value());
        uint64_t destroyCbs = 0;
        world.onDestroy = {[](void* p, EntityUUID) { ++(*static_cast<uint64_t*>(p)); }, &destroyCbs};

        scene::PrefabLibrary lib(alloc);
        // Nested prefab 101: Shield (1 node)
        {
            scene::PrefabAsset shield(alloc, 101u, 1u);
            CHECK(shield.name.TryAssign("Shield"));
            scene::PrefabNode plate(alloc);
            plate.nodeId = 1u;
            CHECK(plate.name.TryAssign("plate"));
            plate.local = Transform2D::Translation(Vec2(2.0f, 0.0f));
            plate.score = 15;
            CHECK(shield.AddNode(std::move(plate)).IsOk());
            CHECK(lib.Register(std::move(shield)).IsOk());
        }
        // Main prefab 100: HeroUnit (root + child + nested Shield = 3 nodes)
        {
            scene::PrefabAsset hero(alloc, 100u, 1u);
            CHECK(hero.name.TryAssign("HeroUnit"));
            scene::PrefabNode root(alloc);
            root.nodeId = 1u;
            CHECK(root.name.TryAssign("root"));
            root.local = Transform2D::Translation(Vec2(1.0f, 2.0f));
            root.score = 100;
            root.nestedPrefabId = 101u;
            CHECK(hero.AddNode(std::move(root)).IsOk());
            scene::PrefabNode weapon(alloc);
            weapon.nodeId = 2u;
            weapon.parentNodeId = 1u;
            weapon.targetNodeId = 1u;
            CHECK(weapon.name.TryAssign("weapon"));
            weapon.local = Transform2D::Translation(Vec2(0.0f, 3.0f));
            weapon.score = 50;
            CHECK(hero.AddNode(std::move(weapon)).IsOk());
            CHECK(lib.Register(std::move(hero)).IsOk());
        }
        // Prefab 102: OverflowTrap (2 finite locals whose parent*child world matrix overflows FLT_MAX in Refresh)
        {
            scene::PrefabAsset trap(alloc, 102u, 1u);
            CHECK(trap.name.TryAssign("OverflowTrap"));
            scene::PrefabNode p(alloc);
            p.nodeId = 1u;
            CHECK(p.name.TryAssign("p"));
            p.local = Transform2D(1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f);
            CHECK(trap.AddNode(std::move(p)).IsOk());
            scene::PrefabNode c(alloc);
            c.nodeId = 2u;
            c.parentNodeId = 1u;
            CHECK(c.name.TryAssign("c"));
            c.local = Transform2D(1e25f, 0.0f, 0.0f, 0.0f, 1e25f, 0.0f);
            CHECK(trap.AddNode(std::move(c)).IsOk());
            CHECK(lib.Register(std::move(trap)).IsOk());
        }

        // Load initial Scene A (2 HeroUnit instances = 6 entities) via SwitchScene.
        scene::SceneAsset sceneA(alloc, 10u);
        CHECK(sceneA.name.TryAssign("SceneA"));
        {
            scene::ScenePrefabEntry e1(alloc);
            e1.prefabId = 100u;
            e1.instanceId = 1u;
            e1.uuidSalt = 0x1111ULL;
            CHECK(sceneA.AddEntry(std::move(e1)).IsOk());
            scene::ScenePrefabEntry e2(alloc);
            e2.prefabId = 100u;
            e2.instanceId = 2u;
            e2.uuidSalt = 0x2222ULL;
            CHECK(sceneA.AddEntry(std::move(e2)).IsOk());
        }
        scene::PrefabReport report(alloc);
        auto instA = scene::SwitchScene(world, lib, sceneA, &report);
        CHECK(instA && instA.Value().TotalSpawned() == 6u && world.Entities().AliveCount() == 6u);
        const EntityHandle hero1Root = instA.Value().Instances()[0].RootHandle();
        CHECK(hero1Root.IsValid());
        auto snapA = world.ReadSnapshot();
        CHECK(snapA);
        auto canonA = scene::Canonical(world, alloc);
        CHECK(canonA);

        // Helper verifying Scene A is 100% untouched.
        auto verifySceneAIntact = [&]() -> bool {
            CHECK(destroyCbs == 0u);
            CHECK(world.Entities().AliveCount() == 6u);
            CHECK(world.Entities().IsAlive(hero1Root));
            auto curCanon = scene::Canonical(world, alloc);
            CHECK(curCanon);
            auto d = scene::Compare(canonA.Value().AsSpan(), curCanon.Value().AsSpan());
            CHECK(d && !d.Value().HasValue());
            return true;
        };

        // 5a) SwitchScene duplicate instanceId conflict preserves Scene A untouched!
        {
            scene::SceneAsset dupScene(alloc, 20u);
            CHECK(dupScene.name.TryAssign("DupInstanceScene"));
            scene::ScenePrefabEntry e1(alloc);
            e1.prefabId = 100u;
            e1.instanceId = 7u;
            CHECK(dupScene.AddEntry(std::move(e1)).IsOk());
            scene::ScenePrefabEntry e2(alloc);
            e2.prefabId = 100u;
            e2.instanceId = 7u;
            CHECK(dupScene.AddEntry(std::move(e2)).IsOk());
            auto swRes = scene::SwitchScene(world, lib, dupScene, &report);
            CHECK(swRes.Code() == ErrorCode::DuplicateKey);
            CHECK(report.oldScenePreserved && !report.oldSceneCleared && !report.rolledBack);
            CHECK(verifySceneAIntact());
            ++prefabRollbacks;
            ++negativeRejects;
        }

        // 5b) SwitchScene over-capacity (>16 entities) and missing prefab preserve Scene A untouched!
        {
            scene::SceneAsset bigScene(alloc, 21u);
            CHECK(bigScene.name.TryAssign("OverCapScene"));
            for (uint64_t k = 1u; k <= 6u; ++k) { // 6 * 3 = 18 > 16
                scene::ScenePrefabEntry e(alloc);
                e.prefabId = 100u;
                e.instanceId = k;
                CHECK(bigScene.AddEntry(std::move(e)).IsOk());
            }
            auto swCap = scene::SwitchScene(world, lib, bigScene, &report);
            CHECK(swCap.Code() == ErrorCode::OutOfCapacity && report.oldScenePreserved && !report.oldSceneCleared);
            CHECK(verifySceneAIntact());
            ++prefabRollbacks;
            ++negativeRejects;

            scene::SceneAsset missScene(alloc, 22u);
            CHECK(missScene.name.TryAssign("MissingPrefabScene"));
            scene::ScenePrefabEntry em(alloc);
            em.prefabId = 9999u;
            em.instanceId = 1u;
            CHECK(missScene.AddEntry(std::move(em)).IsOk());
            auto swMiss = scene::SwitchScene(world, lib, missScene, &report);
            CHECK(swMiss.Code() == ErrorCode::MissingDependency && report.oldScenePreserved);
            CHECK(verifySceneAIntact());
            ++prefabRollbacks;
            ++negativeRejects;
        }

        // 5c) InstantiatePrefab & SpawnPrefabBatch DuplicateUuid rollback (vs live world & intra-batch) +
        //     SpawnPrefabBatch mid-commit Refresh() overflow rollback with zero leaked slots/generations!
        {
            // Effective salt used by SwitchScene for Scene A entry 0:
            const uint64_t liveSalt = 0x1111ULL ^ Mix64(10ULL + UINT64_C(0x517CC1B727220A95));
            scene::PrefabInstantiateOptions dupOpt{};
            dupOpt.instanceId = 1u;
            dupOpt.uuidSalt = liveSalt;
            auto instDup = scene::InstantiatePrefab(world, lib, 100u, dupOpt, &report);
            CHECK(instDup.Code() == ErrorCode::DuplicateKey);
            CHECK(!report.conflicts.IsEmpty() &&
                  report.conflicts.Data()[0].reason == scene::PrefabConflictReason::DuplicateUuid);
            CHECK(verifySceneAIntact());
            ++prefabRollbacks;
            ++negativeRejects;

            // Intra-batch duplicate UUID: item 0 fresh, item 1 duplicates item 0 -> neither spawned!
            const scene::PrefabBatchSpawnItem dupBatch[2] = {
                {100u, 55u, 0xAAAAULL, {}, {}, {}},
                {100u, 55u, 0xAAAAULL, {}, {}, {}},
            };
            auto batchDup = scene::SpawnPrefabBatch(world, lib, Span<const scene::PrefabBatchSpawnItem>(dupBatch, 2u), &report);
            CHECK(batchDup.Code() == ErrorCode::DuplicateKey);
            CHECK(!report.conflicts.IsEmpty() &&
                  report.conflicts.Data()[0].reason == scene::PrefabConflictReason::DuplicateUuid);
            CHECK(verifySceneAIntact());
            ++prefabRollbacks;
            ++negativeRejects;

            // Mid-commit Refresh() overflow rollback in SpawnPrefabBatch:
            // item 0 (HeroUnit, 3 nodes) + item 1 (OverflowTrap, 2 nodes) -> rolls back all 5, 0 gen bumps!
            const uint32_t highBefore = world.Entities().HighWaterMark();
            const scene::PrefabBatchSpawnItem ovfBatch[2] = {
                {100u, 77u, 0xBBBBULL, {}, {}, {}},
                {102u, 78u, 0xCCCCULL, {}, {}, {}},
            };
            auto batchOvf = scene::SpawnPrefabBatch(world, lib, Span<const scene::PrefabBatchSpawnItem>(ovfBatch, 2u), &report);
            CHECK(batchOvf.Code() == ErrorCode::Overflow);
            CHECK(report.rolledBack && report.rolledBackEntities == 5u);
            CHECK(world.Entities().HighWaterMark() == highBefore);
            CHECK(verifySceneAIntact());
            ++prefabRollbacks;
            ++negativeRejects;
        }

        // 5d) SwitchScene mid-instantiation Refresh() overflow rollback (after Scene A unload) + clean recovery!
        {
            scene::SceneAsset trapScene(alloc, 30u);
            CHECK(trapScene.name.TryAssign("TrapScene"));
            scene::ScenePrefabEntry okEntry(alloc);
            okEntry.prefabId = 100u;
            okEntry.instanceId = 1u;
            CHECK(trapScene.AddEntry(std::move(okEntry)).IsOk());
            scene::ScenePrefabEntry badEntry(alloc);
            badEntry.prefabId = 102u;
            badEntry.instanceId = 2u;
            CHECK(trapScene.AddEntry(std::move(badEntry)).IsOk());

            auto swFail = scene::SwitchScene(world, lib, trapScene, &report);
            CHECK(swFail.Code() == ErrorCode::Overflow);
            CHECK(report.oldSceneCleared && !report.oldScenePreserved && report.rolledBack &&
                  report.rolledBackEntities == 5u);
            CHECK(destroyCbs == 6u);
            CHECK(world.Entities().AliveCount() == 0u);
            ++prefabRollbacks;
            ++negativeRejects;

            // Immediate recovery: SwitchScene to valid Scene D succeeds cleanly!
            scene::SceneAsset sceneD(alloc, 40u);
            CHECK(sceneD.name.TryAssign("RecoverySceneD"));
            scene::ScenePrefabEntry d1(alloc);
            d1.prefabId = 100u;
            d1.instanceId = 10u;
            CHECK(sceneD.AddEntry(std::move(d1)).IsOk());
            auto swRec = scene::SwitchScene(world, lib, sceneD, &report);
            CHECK(swRec && swRec.Value().TotalSpawned() == 3u && world.Entities().AliveCount() == 3u);
            CHECK(AuditHierarchyInvariants(world, 3u));
        }

        // SnapshotReader from Scene A stays readable even after Scene A was unloaded & world stopped.
        CHECK(mgr.Stop(wkRes.Value()).IsOk());
        CHECK(snapA.Value().Rows().Size() == 6u);
    }

    printf("METRIC TX-01 negative_rejects=%llu steady_allocs=%llu pool_oom_retained_bytes=%llu prefab_rollbacks=%llu\n",
           static_cast<unsigned long long>(negativeRejects), static_cast<unsigned long long>(steadyAllocs),
           static_cast<unsigned long long>(peakPoolOomBytes), static_cast<unsigned long long>(prefabRollbacks));
    return true;
}

} // namespace

int main() {
    struct Case {
        const char* name;
        bool (*fn)(nova::HeapAllocator&);
    };
    const Case cases[] = {
        {"SHA256-00", TestSha256SelfCheck},
        {"MULTI-01", TestMultiWorld8xIsolation},
        {"SCALE-01", Test50kConcurrentSceneWorlds},
        {"SCALE-02", Test50kComponentPoolSparseAndBorrow},
        {"SCALE-03", Test50kSingleWorldChurn},
        {"CYCLE-01", TestDeep256ChainCycleRejection},
        {"CYCLE-02", TestComplexForestAndJsonCycles},
        {"DET-01", TestDeterministic1000TicksAndP95},
        {"TX-01", TestTransactionalPreflightAndRollback},
    };

    constexpr unsigned kCaseCount = sizeof(cases) / sizeof(cases[0]);
    unsigned passed = 0;
    for (unsigned i = 0; i < kCaseCount; ++i) {
        nova::HeapAllocator heap;
        const bool ok = cases[i].fn(heap);
        const uint64_t activeCount = heap.ActiveCount();
        const uint64_t activeBytes = heap.ActiveBytes();
        const uint64_t invalidFree = heap.InvalidDeallocationCount();
        const uint64_t crossFree = heap.CrossContextDeallocationCount();
        if (!ok || activeCount != 0 || activeBytes != 0 || invalidFree != 0 || crossFree != 0) {
            fprintf(stderr, "FAIL %s ok=%d active=%llu bytes=%llu invalid_free=%llu cross_free=%llu\n", cases[i].name,
                    ok ? 1 : 0, static_cast<unsigned long long>(activeCount),
                    static_cast<unsigned long long>(activeBytes), static_cast<unsigned long long>(invalidFree),
                    static_cast<unsigned long long>(crossFree));
            return 1;
        }
        printf("CASE_PASS %s allocs=%llu frees=%llu active=0 bytes=0\n", cases[i].name,
               static_cast<unsigned long long>(heap.TotalAllocationCount()),
               static_cast<unsigned long long>(heap.TotalDeallocationCount()));
        ++passed;
    }

    printf("SCENE_STRESS_SUMMARY passed=%u total=%u leaks=0\n", passed, kCaseCount);
    return passed == kCaseCount ? 0 : 1;
}
