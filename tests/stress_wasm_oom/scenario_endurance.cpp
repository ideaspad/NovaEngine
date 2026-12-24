#include "stress_harness.hpp"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <asset.hpp>
#include <backends/null/null_device.hpp>
#include <hydration.hpp>
#include <snapshot/snapshot.hpp>
#include <vfx.hpp>
#include <world/world.hpp>

namespace nova::stress_oom {
namespace {

constexpr uint32_t kEnduranceCycles = 120u;

void MakeTexRgba(Array<uint8_t>& out, uint16_t w, uint16_t h, uint8_t seed) noexcept {
    const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    out.Clear();
    if (!out.Reserve(8u + n)) {
        return;
    }
    const uint8_t header[8] = {
        'N',
        'R',
        'G',
        '1',
        static_cast<uint8_t>(w & 0xFFu),
        static_cast<uint8_t>((w >> 8u) & 0xFFu),
        static_cast<uint8_t>(h & 0xFFu),
        static_cast<uint8_t>((h >> 8u) & 0xFFu),
    };
    for (size_t i = 0u; i < 8u; ++i) {
        (void)out.TryPushBack(header[i]);
    }
    for (size_t i = 0u; i < n; ++i) {
        (void)out.TryPushBack(static_cast<uint8_t>((seed + i * 13u) & 0xFFu));
    }
}

void MakeBlob(Array<uint8_t>& out, size_t payloadLen, uint8_t seed) noexcept {
    out.Clear();
    if (!out.Reserve(4u + payloadLen)) {
        return;
    }
    const uint8_t header[4] = {'N', 'B', 'L', '1'};
    for (size_t i = 0u; i < 4u; ++i) {
        (void)out.TryPushBack(header[i]);
    }
    for (size_t i = 0u; i < payloadLen; ++i) {
        (void)out.TryPushBack(static_cast<uint8_t>((seed + i * 29u) & 0xFFu));
    }
}

vfx::EmitterDesc MakeBurstEmitter(uint64_t id, uint32_t maxP, uint64_t seed) noexcept {
    vfx::EmitterDesc desc{};
    desc.emitterId = id;
    desc.simulation.maxParticles = maxP;
    desc.simulation.simMode = vfx::SimMode::CpuOnly;
    desc.simulation.seed = seed;
    desc.simulation.streamId = 3u;
    desc.attributeMask = vfx::Attr_Default2D;
    desc.spawnRate = 120.0f;
    desc.bursts[0] = vfx::BurstEntry{0.0f, 6u, 1u, 0.0f};
    desc.burstCount = 1u;
    desc.lifetimeMin = 0.2f;
    desc.lifetimeMax = 0.5f;
    desc.velocityMin = vfx::Vec3(-20.0f, -40.0f, 0.0f);
    desc.velocityMax = vfx::Vec3(20.0f, 10.0f, 0.0f);
    desc.gravity = vfx::Vec3(0.0f, 60.0f, 0.0f);
    desc.outputs[0].type = vfx::OutputType::CanvasQuad;
    desc.outputCount = 1u;
    return desc;
}

} // namespace

// ============================================================================
// S7: 120-Cycle Cross-Subsystem OOM Cap & Fault-Injection Endurance Storm
// Simultaneously links Asset + Scene + VFX
// under a shared BudgetFaultAllocator + 3-domain MemoryAccounting ledger.
// ============================================================================
ScenarioReport RunS7CrossSubsystemEndurance() noexcept {
    CheckContext ctx("S7_ENDURANCE");
    StreamHasher hasher;
    uint64_t recoveries = 0u;

    BudgetFaultAllocator masterAlloc;
    const MemoryDomainId domAsset = masterAlloc.CreateSubDomain("Asset");
    const MemoryDomainId domScene = masterAlloc.CreateSubDomain("Scene");
    const MemoryDomainId domVfx = masterAlloc.CreateSubDomain("VFX");

    OOM_CHECK(ctx, domAsset != kInvalidMemoryDomain &&
                       domScene != kInvalidMemoryDomain && domVfx != kInvalidMemoryDomain);

    DomainAllocatorAdapter assetAlloc(masterAlloc, domAsset);
    DomainAllocatorAdapter sceneAlloc(masterAlloc, domScene);
    DomainAllocatorAdapter vfxAlloc(masterAlloc, domVfx);

    {
        HeapAllocator fixtureAlloc;
        Array<uint8_t> smallTex(fixtureAlloc.Context());
        Array<uint8_t> smallBlob(fixtureAlloc.Context());
        Array<uint8_t> smallBlobV2(fixtureAlloc.Context());
        Array<uint8_t> bigBlob(fixtureAlloc.Context());
        MakeTexRgba(smallTex, 4u, 4u, 0x42u);
        MakeBlob(smallBlob, 128u, 0x33u);
        MakeBlob(smallBlobV2, 160u, 0x67u);
        MakeBlob(bigBlob, 16384u, 0xA5u);

        // 1. Initialize Scene + WorldManager.
        WorldManager wm(sceneAlloc.Context(), 9001u, 1u);
        auto wkRes = wm.Create();
        OOM_CHECK(ctx, static_cast<bool>(wkRes));
        WorldKey wk = wkRes.Value();
        SceneWorld* world = wm.Find(wk);
        OOM_CHECK(ctx, world != nullptr);

        EntityHandle actors[6]{};
        for (unsigned i = 0u; i < 6u; ++i) {
            auto h = world->Spawn(EntityUUID{9001u, 1u + i}, Attributes{static_cast<int32_t>(100 + i), {}},
                                  Transform2D::Translation(Vec2(static_cast<float>(i * 24), 40.0f)));
            OOM_CHECK(ctx, static_cast<bool>(h));
            actors[i] = h.Value();
        }
        OOM_CHECK(ctx, static_cast<bool>(world->Refresh()));

        // 2. Initialize Asset + RHI NullDevice + Hydration.
        rhi::DeviceDesc devDesc{};
        devDesc.backend = rhi::BackendType::Null;
        devDesc.uploadRingBytes = 4096u;
        auto devRes = rhi::NullDevice::Create(assetAlloc.Context(), devDesc);
        OOM_CHECK(ctx, static_cast<bool>(devRes));
        rhi::NullDevice& device = *devRes.Value();

        asset::AssetManager assets(assetAlloc.Context(), asset::Domain{9001u, 1u, wk});
        OOM_CHECK(ctx, assets.IsValid());
        asset::Hydration hyd(assetAlloc.Context(), assets);
        OOM_CHECK(ctx, static_cast<bool>(hyd.Rebuild(device)));

        const asset::AssetKey texKey{0xAA01u, asset::AssetType::Texture, 0u};
        auto initTex = hyd.RequestTexture(texKey, asset::Content{1u, static_cast<uint32_t>(smallTex.Size()),
                                                                 Fnv1a64(smallTex.Data(), smallTex.Size())});
        OOM_CHECK(ctx, static_cast<bool>(initTex));
        OOM_CHECK(ctx, static_cast<bool>(assets.Complete(initTex.Value().request.subscription.ticket, smallTex.AsSpan())));
        OOM_CHECK(ctx, static_cast<bool>(assets.Publish(initTex.Value().request.subscription.ticket)));
        auto up0 = hyd.Upload();
        OOM_CHECK(ctx, static_cast<bool>(up0));
        device.CompleteAllSubmissions();
        OOM_CHECK(ctx, static_cast<bool>(hyd.Finish(up0.Value())));
        asset::ReadLease pinnedTex = assets.Acquire(initTex.Value().request.handle).Value();
        OOM_CHECK(ctx, static_cast<bool>(pinnedTex));

        // Seed a live blob handle for transactional hot-reload recovery checks across waves.
        const asset::AssetKey liveBlobKey{0xAA02u, asset::AssetType::Blob, 0u};
        auto initBlob = assets.Load<asset::Blob>(
            liveBlobKey, asset::Content{1u, static_cast<uint32_t>(smallBlob.Size()),
                                        Fnv1a64(smallBlob.Data(), smallBlob.Size())});
        OOM_CHECK(ctx, static_cast<bool>(initBlob));
        OOM_CHECK(ctx, static_cast<bool>(assets.Complete(initBlob.Value().subscription.ticket, smallBlob.AsSpan())));
        OOM_CHECK(ctx, static_cast<bool>(assets.Publish(initBlob.Value().subscription.ticket)));
        const asset::AssetHandle<asset::Blob> liveBlobHandle = initBlob.Value().handle;
        asset::ReadLease pinnedBlob = assets.Acquire(liveBlobHandle).Value();
        OOM_CHECK(ctx, static_cast<bool>(pinnedBlob));

        // 3. Initialize VFX.
        vfx::VfxSystem vfxSys;
        OOM_CHECK(ctx, static_cast<bool>(vfxSys.Initialize(vfxAlloc.Context(), rhi::NullDevice::NullCaps(), 24u)));
        auto smallCompiled = vfx::CompileEmitter(MakeBurstEmitter(1u, 48u, UINT64_C(0xE2E00001)));
        auto bigCompiled = vfx::CompileEmitter(MakeBurstEmitter(2u, 4096u, UINT64_C(0xE2E00002)));
        OOM_CHECK(ctx, static_cast<bool>(smallCompiled) && static_cast<bool>(bigCompiled));

        FixedArray<vfx::EffectInstanceHandle, 8> activeFx{};
        uint32_t fxCursor = 0u;
        uint32_t oomWaveRejects = 0u;
        uint32_t faultStormRejects = 0u;
        uint32_t sceneFaultRejects = 0u;
        uint32_t assetReclaimCount = 0u;
        uint64_t steadyBytesCycle25 = 0u;
        uint64_t steadyBytesCycle120 = 0u;
        bool switchedWorld = false;

        for (uint32_t cycle = 1u; cycle <= kEnduranceCycles; ++cycle) {
            const bool inTightCapWave = (cycle >= 26u && cycle <= 50u);
            const bool inFaultStormWave = (cycle >= 51u && cycle <= 75u);
            const bool isWorldSwitchCycle = (cycle == 76u);

            // Configure wave-specific fault policy.
            masterAlloc.DisarmAllFaults();

            if (isWorldSwitchCycle) {
                // Phase 1 -> 2: Inject OOM on tentative replacement world Create() and verify old world stays intact!
                const AllocatorSnapshot preSwitchSnap = masterAlloc.Snapshot();
                const uint64_t preSwitchVfxFp = vfxSys.ComputeStateFingerprint();
                masterAlloc.ArmFailOnNth(2u);
                auto failedNewWk = wm.Create();
                OOM_CHECK(ctx, masterAlloc.NthFaultTriggered());
                masterAlloc.DisarmFailOnNth();
                OOM_CHECK(ctx, !failedNewWk && failedNewWk.Code() == ErrorCode::OutOfMemory);
                OOM_CHECK(ctx, masterAlloc.MatchesLiveSnapshot(preSwitchSnap));
                OOM_CHECK(ctx, wm.Find(wk) == world && world->Entities().AliveCount() == 6u);
                OOM_CHECK(ctx, vfxSys.ComputeStateFingerprint() == preSwitchVfxFp);
                OOM_CHECK(ctx, pinnedTex.Bytes()[8] == smallTex.Data()[8]);
                ++sceneFaultRejects;

                // Phase 3: Lift fault and perform clean full world-switch + recovery across Scene and VFX!
                OOM_CHECK(ctx, static_cast<bool>(wm.Stop(wk)));
                auto newWkRes = wm.Create();
                OOM_CHECK(ctx, static_cast<bool>(newWkRes));
                wk = newWkRes.Value();
                world = wm.Find(wk);
                OOM_CHECK(ctx, world != nullptr);

                for (unsigned i = 0u; i < 6u; ++i) {
                    auto h = world->Spawn(
                        EntityUUID{9001u, 1u + i},
                        Attributes{static_cast<int32_t>(100 + i), {}},
                        Transform2D::Translation(Vec2(static_cast<float>(i * 24), 40.0f)));
                    OOM_CHECK(ctx, static_cast<bool>(h));
                    actors[i] = h.Value();
                }
                OOM_CHECK(ctx, static_cast<bool>(world->Refresh()));

                vfxSys.SetActiveWorld(wk, true);
                for (unsigned i = 0u; i < 8u; ++i) {
                    activeFx[i] = vfx::EffectInstanceHandle{};
                }
                switchedWorld = true;
                ++recoveries;
            }

            // Step 1: Update the scene hierarchy under each fault policy.
            const Vec2 target(static_cast<float>(cycle), 40.0f);
            OOM_CHECK(ctx, world->SetLocal(actors[0], Transform2D::Translation(target)).IsOk());
            OOM_CHECK(ctx, world->Refresh().IsOk());
            const auto* node = world->Tree().Get(actors[0]);
            OOM_CHECK(ctx, node && node->worldMatrix.m02 == target.x && node->worldMatrix.m12 == target.y);

            // Step 2: Cross-subsystem wave pressure tests (3-phase OOM: pre-state -> rollback -> next legal op).
            if (inTightCapWave) {
                // Phase 1: Capture pre-OOM snapshot & state across VFX, Scene, and Asset.
                const AllocatorSnapshot preCapSnap = masterAlloc.Snapshot();
                const uint64_t preVfxFp = vfxSys.ComputeStateFingerprint();

                // Phase 2A (VFX): Tight cap (+1 KiB) rejects 4K emitter with exact rollback!
                masterAlloc.SetBudgetBytes(masterAlloc.ActiveBytes() + 1024u);
                auto bigSpawn = vfxSys.SpawnEmitter(bigCompiled.Value(), wk, vfx::Vec3(0.0f, 0.0f, 0.0f));
                OOM_CHECK(ctx, !bigSpawn && bigSpawn.Code() == ErrorCode::OutOfMemory);
                OOM_CHECK(ctx, masterAlloc.MatchesLiveSnapshot(preCapSnap));
                OOM_CHECK(ctx, vfxSys.ComputeStateFingerprint() == preVfxFp);
                ++oomWaveRejects;

                // Phase 2B (Scene): Tight cap rejects new 256-entity world Create() with exact rollback!
                auto bigWorld = wm.Create(kMaxEntities);
                OOM_CHECK(ctx, !bigWorld && bigWorld.Code() == ErrorCode::OutOfMemory);
                OOM_CHECK(ctx, masterAlloc.MatchesLiveSnapshot(preCapSnap));
                OOM_CHECK(ctx, world->Entities().AliveCount() == 6u);
                ++oomWaveRejects;
                ++sceneFaultRejects;

                // Phase 2C (Asset): Tight cap rejects oversized 16 KiB blob load cleanly!
                const asset::AssetKey tempKey{0xBB00u + cycle, asset::AssetType::Blob, 0u};
                auto bReq = assets.Load<asset::Blob>(tempKey, asset::Content{1u, static_cast<uint32_t>(bigBlob.Size()),
                                                                             Fnv1a64(bigBlob.Data(), bigBlob.Size())});
                if (bReq) {
                    auto bComp = assets.Complete(bReq.Value().subscription.ticket, bigBlob.AsSpan());
                    OOM_CHECK(ctx, !bComp && bComp.Code() == ErrorCode::OutOfMemory);
                    OOM_CHECK(ctx, assets.PendingBytes() == 0u);
                    ++oomWaveRejects;
                } else {
                    OOM_CHECK(ctx, bReq.Code() == ErrorCode::OutOfMemory);
                    ++oomWaveRejects;
                }
                OOM_CHECK(ctx, pinnedTex.Bytes().Size() == smallTex.Size() &&
                                   pinnedTex.Bytes()[8] == smallTex.Data()[8]);
                masterAlloc.ClearBudget();
                OOM_CHECK(ctx, masterAlloc.VerifyLedgerParity());

                // Phase 3: Every 5th tight-cap cycle, immediately prove legal cross-subsystem ops recover!
                if ((cycle % 5u) == 0u) {
                    auto canCheck = scene::Canonical(*world, sceneAlloc.Context());
                    OOM_CHECK(ctx, static_cast<bool>(canCheck) && !canCheck.Value().IsEmpty());
                    auto reloadTx = assets.BeginAssetReload(liveBlobHandle, smallBlobV2.AsSpan());
                    OOM_CHECK(ctx, static_cast<bool>(reloadTx));
                    if (reloadTx) {
                        OOM_CHECK(ctx, static_cast<bool>(assets.RollbackAssetReload(reloadTx.Value())));
                    }
                    OOM_CHECK(ctx, assets.PendingBytes() == 0u);
                    ++recoveries;
                }
            } else if (inFaultStormWave) {
                // Phase 2: Periodic allocation fault storm (every 3rd alloc fails) across VFX + Scene + Asset!
                masterAlloc.ArmPeriodicFault(3u, cycle % 3u);
                const uint32_t slot = fxCursor++ % 8u;
                if (activeFx[slot].IsValid() && vfxSys.IsAlive(activeFx[slot])) {
                    (void)vfxSys.DestroyEffect(activeFx[slot]);
                }
                auto fxRes = vfxSys.SpawnEmitter(smallCompiled.Value(), wk,
                                                 vfx::Vec3(static_cast<float>(cycle), 5.0f, 0.0f));
                if (fxRes) {
                    activeFx[slot] = fxRes.Value();
                } else {
                    OOM_CHECK(ctx, fxRes.Code() == ErrorCode::OutOfMemory);
                    activeFx[slot] = vfx::EffectInstanceHandle{};
                    ++faultStormRejects;
                }

                auto stormCanon = scene::Canonical(*world, sceneAlloc.Context());
                if (!stormCanon) {
                    OOM_CHECK(ctx, stormCanon.Code() == ErrorCode::OutOfMemory);
                    ++faultStormRejects;
                    ++sceneFaultRejects;
                }
                auto stormSnap = world->ReadSnapshot();
                if (!stormSnap) {
                    OOM_CHECK(ctx, stormSnap.Code() == ErrorCode::OutOfMemory);
                    ++faultStormRejects;
                    ++sceneFaultRejects;
                } else {
                    OOM_CHECK(ctx, stormSnap.Value().Rows().Size() == 6u);
                }

                const asset::AssetKey blobKey{0xCC00u + (cycle % 16u), asset::AssetType::Blob, 0u};
                auto bReq = assets.Load<asset::Blob>(
                    blobKey, asset::Content{cycle, static_cast<uint32_t>(smallBlob.Size()),
                                            Fnv1a64(smallBlob.Data(), smallBlob.Size())});
                if (bReq) {
                    auto bComp = assets.Complete(bReq.Value().subscription.ticket, smallBlob.AsSpan());
                    if (!bComp) {
                        OOM_CHECK(ctx, bComp.Code() == ErrorCode::OutOfMemory);
                        (void)assets.Cancel(bReq.Value().subscription);
                        ++faultStormRejects;
                    } else {
                        (void)assets.Publish(bReq.Value().subscription.ticket);
                    }
                } else {
                    OOM_CHECK(ctx, bReq.Code() == ErrorCode::OutOfMemory);
                    ++faultStormRejects;
                }
                masterAlloc.DisarmPeriodicFault();
                OOM_CHECK(ctx, assets.PendingBytes() == 0u);
                OOM_CHECK(ctx, world->Entities().AliveCount() == 6u);
                OOM_CHECK(ctx, pinnedTex.Bytes()[8] == smallTex.Data()[8]);

                // Phase 3: At end of fault storm wave (cycle 75), prove clean recovery across all 3 subsystems!
                if (cycle == 75u) {
                    auto recCanon = scene::Canonical(*world, sceneAlloc.Context());
                    OOM_CHECK(ctx, static_cast<bool>(recCanon) && !recCanon.Value().IsEmpty());
                    auto recTx = assets.BeginAssetReload(liveBlobHandle, smallBlobV2.AsSpan());
                    OOM_CHECK(ctx, static_cast<bool>(recTx));
                    if (recTx) {
                        auto recVer = assets.CommitAssetReload(recTx.Value());
                        OOM_CHECK(ctx, static_cast<bool>(recVer) && recVer.Value() == 2u);
                        auto newLease = assets.Acquire(liveBlobHandle);
                        OOM_CHECK(ctx, static_cast<bool>(newLease) &&
                                           newLease.Value().Bytes().Size() == smallBlobV2.Size() &&
                                           newLease.Value().Bytes()[4] == smallBlobV2.Data()[4]);
                        // Old pinnedBlob lease MUST still hold v1 bytes until dropped!
                        OOM_CHECK(ctx, pinnedBlob.Bytes().Size() == smallBlob.Size() &&
                                           pinnedBlob.Bytes()[4] == smallBlob.Data()[4]);
                        pinnedBlob = std::move(newLease.Value());
                    }
                    const uint32_t recSlot = fxCursor++ % 8u;
                    if (activeFx[recSlot].IsValid() && vfxSys.IsAlive(activeFx[recSlot])) {
                        OOM_CHECK(ctx, static_cast<bool>(vfxSys.DestroyEffect(activeFx[recSlot])));
                    }
                    auto recFx = vfxSys.SpawnEmitter(smallCompiled.Value(), wk, vfx::Vec3(75.0f, 5.0f, 0.0f));
                    OOM_CHECK(ctx, static_cast<bool>(recFx));
                    if (recFx) {
                        activeFx[recSlot] = recFx.Value();
                    }
                    ++recoveries;
                }
            } else {
                // Normal steady state / post-recovery wave: spawn & recycle small emitter cleanly.
                if ((cycle % 5u) == 0u) {
                    const uint32_t slot = fxCursor++ % 8u;
                    if (activeFx[slot].IsValid() && vfxSys.IsAlive(activeFx[slot])) {
                        OOM_CHECK(ctx, static_cast<bool>(vfxSys.DestroyEffect(activeFx[slot])));
                    }
                    auto fxRes = vfxSys.SpawnEmitter(smallCompiled.Value(), wk,
                                                     vfx::Vec3(static_cast<float>(cycle), 5.0f, 0.0f));
                    OOM_CHECK(ctx, static_cast<bool>(fxRes));
                    if (fxRes) {
                        activeFx[slot] = fxRes.Value();
                    }
                }
                // Reclaim unpinned assets periodically.
                if ((cycle % 10u) == 0u) {
                    if (assets.Reclaim(32u * 1024u) > 0u) {
                        ++assetReclaimCount;
                    }
                }
            }

            // VFX StepFixed is ALWAYS zero-alloc and succeeds even after OOM waves!
            const uint64_t allocsPreVfx = masterAlloc.TotalAllocations();
            OOM_CHECK(ctx, static_cast<bool>(vfxSys.StepFixed(2u, 1.0f / 60.0f)));
            OOM_CHECK(ctx, masterAlloc.TotalAllocations() == allocsPreVfx);
            OOM_CHECK(ctx, masterAlloc.VerifyLedgerParity());

            if (cycle == 25u) {
                (void)assets.Reclaim(64u * 1024u);
                steadyBytesCycle25 = masterAlloc.ActiveBytes();
            } else if (cycle == 120u) {
                (void)assets.Reclaim(64u * 1024u);
                steadyBytesCycle120 = masterAlloc.ActiveBytes();
            }

            // Record periodic deterministic state hash.
            if ((cycle % 20u) == 0u) {
                hasher.MixU32(cycle);
                hasher.MixU64(vfxSys.ComputeStateFingerprint());
            }
        }

        // Verify all 3 subsystems remained healthy after all 120 endurance cycles!
        OOM_CHECK(ctx, switchedWorld);
        OOM_CHECK(ctx, oomWaveRejects >= 65u);
        OOM_CHECK(ctx, faultStormRejects >= 10u);
        OOM_CHECK(ctx, sceneFaultRejects >= 25u);
        OOM_CHECK(ctx, pinnedTex.Bytes().Size() == smallTex.Size());
        OOM_CHECK(ctx, pinnedBlob.Bytes().Size() == smallBlobV2.Size());
        OOM_CHECK(ctx, vfxSys.ActiveInstanceCount() > 0u);
        // Bounded residency check: steady-state live bytes after 120 cycles must not balloon unboundedly.
        OOM_CHECK(ctx, steadyBytesCycle25 > 0u && steadyBytesCycle120 <= steadyBytesCycle25 + 64u * 1024u);

        // Verify per-domain accounting recorded real allocations AND real OOM failures across ALL 3 domains!
        OOM_CHECK(ctx, masterAlloc.Accounting().Stats(domAsset).allocationCount > 0u &&
                           masterAlloc.Accounting().Stats(domAsset).failureCount > 0u);
        OOM_CHECK(ctx, masterAlloc.Accounting().Stats(domScene).allocationCount > 0u &&
                           masterAlloc.Accounting().Stats(domScene).failureCount > 0u);
        OOM_CHECK(ctx, masterAlloc.Accounting().Stats(domVfx).allocationCount > 0u &&
                           masterAlloc.Accounting().Stats(domVfx).failureCount > 0u);

        hasher.MixU32(oomWaveRejects);
        hasher.MixU32(faultStormRejects);
        hasher.MixU32(sceneFaultRejects);
        hasher.MixU32(assetReclaimCount);

        // Clean ordered teardown of all 3 subsystems.
        vfxSys.Shutdown();
        pinnedBlob = asset::ReadLease{};
        pinnedTex = asset::ReadLease{};
        device.CompleteAllSubmissions();
        smallTex.Reset();
        smallBlob.Reset();
        smallBlobV2.Reset();
        bigBlob.Reset();
        OOM_CHECK(ctx, fixtureAlloc.ActiveCount() == 0u && fixtureAlloc.ActiveBytes() == 0u);
    }

    const uint64_t injected = masterAlloc.InjectedFailures();
    OOM_CHECK(ctx, injected > 0u);
    const bool zeroLeak = masterAlloc.IsZeroLeakClean();
    OOM_CHECK(ctx, zeroLeak);

    // Every single subsystem domain must be strictly 0 active, 0 reserved, and balanced alloc/release after teardown!
    const MemoryDomainId allDomains[] = {domAsset, domScene, domVfx};
    for (MemoryDomainId domain : allDomains) {
        const MemoryDomainStats st = masterAlloc.Accounting().Stats(domain);
        OOM_CHECK(ctx, st.activeBytes == 0u && st.reservedBytes == 0u && st.pendingFreeBytes == 0u &&
                           st.requestedBytes == 0u && st.allocationCount == st.releaseCount);
    }

    hasher.MixU64(recoveries);

    return ScenarioReport{"S7_CROSS_SUBSYSTEM_ENDURANCE", ctx.Checks(), ctx.Failures(), injected, recoveries,
                          hasher.Value(), zeroLeak};
}

// ============================================================================
// Real Target Linear-Memory / Heap-Ceiling Non-Trapping OOM Probe
// ============================================================================
static volatile uintptr_t g_capProbeSink = 0u;

LinearCapProbeReport RunLinearMemoryCapProbe() noexcept {
    LinearCapProbeReport report{};
    HeapAllocator heap;

    // 1. Oversized single request exceeding the strict fixed WASM linear memory cap
    //    (or huge 256 MiB / 16 TiB ceiling) MUST return nullptr with 0 traps.
#if defined(__EMSCRIPTEN__)
    volatile size_t hugeSize = static_cast<size_t>(256u) * 1024u * 1024u;
#else
    volatile size_t hugeSize = static_cast<size_t>(1u) << 44u;
#endif
    void* hugePtr = heap.Allocate(hugeSize, 16u);
    g_capProbeSink = reinterpret_cast<uintptr_t>(hugePtr);
    if (hugePtr == nullptr) {
        report.hugeRejected = true;
    } else {
        (void)heap.Deallocate(hugePtr, hugeSize, 16u);
    }

    // 2. On non-ASan fixed-cap WASM (-sALLOW_MEMORY_GROWTH=0 -sABORTING_MALLOC=0),
    //    exhaust REAL Emscripten dlmalloc 1 MiB at a time until malloc returns nullptr,
    //    then free everything and prove Scene + Asset + VFX all allocate & run cleanly!
#if defined(__EMSCRIPTEN__)
#if defined(__has_feature)
#if !__has_feature(address_sanitizer)
    void* blocks[128]{};
    uint32_t count = 0u;
    constexpr size_t kChunkBytes = 1024u * 1024u;
    for (uint32_t i = 0u; i < 128u; ++i) {
        volatile size_t req = kChunkBytes;
        void* p = heap.Allocate(req, 16u);
        if (p == nullptr) {
            break;
        }
        static_cast<volatile uint8_t*>(p)[0] = static_cast<uint8_t>(i & 0xFFu);
        blocks[count++] = p;
    }
    report.exhaustedBlocks = count;
    for (uint32_t i = 0u; i < count; ++i) {
        (void)heap.Deallocate(blocks[i], kChunkBytes, 16u);
    }
#else
    // Under ASan, exhausting 100% of ASan's own internal allocator starves stackdepot metadata;
    // hugeRejected already proves allocator_may_return_null=1 works without trapping.
    report.exhaustedBlocks = 0u;
#endif
#endif
#endif

    // 3. Prove full cross-subsystem engine recovery immediately after real OOM!
    bool sceneOk = false;
    bool assetOk = false;
    bool vfxOk = false;
    {
        WorldManager wm(heap.Context(), 31337u, 1u);
        auto wk = wm.Create();
        if (wk) {
            SceneWorld* w = wm.Find(wk.Value());
            if (w != nullptr) {
                auto e = w->Spawn(EntityUUID{1u, 1u}, Attributes{42, {}}, Transform2D{});
                if (e && w->Refresh()) {
                    sceneOk = true;
                }
            }
        }
    }
    {
        asset::AssetManager am(heap.Context(), asset::Domain{31337u, 1u, 1u});
        const uint8_t payload[8] = {'N', 'B', 'L', '1', 1u, 2u, 3u, 4u};
        const Span<const uint8_t> span(payload, sizeof(payload));
        if (am.IsValid()) {
            const asset::AssetKey k{0xF001u, asset::AssetType::Blob, 0u};
            auto req = am.Load<asset::Blob>(k, asset::Content{1u, 8u, Fnv1a64(span.Data(), span.Size())});
            if (req && am.Complete(req.Value().subscription.ticket, span) &&
                am.Publish(req.Value().subscription.ticket)) {
                auto lease = am.Acquire(req.Value().handle);
                if (lease && lease.Value().Bytes().Size() == 8u) {
                    assetOk = true;
                }
            }
        }
    }
    {
        vfx::VfxSystem vfxSys;
        auto compiled = vfx::CompileEmitter(MakeBurstEmitter(99u, 32u, UINT64_C(0xCAFE0099)));
        if (compiled && vfxSys.Initialize(heap.Context(), rhi::NullDevice::NullCaps(), 4u)) {
            auto h = vfxSys.SpawnEmitter(compiled.Value(), 1u, vfx::Vec3(0.0f, 0.0f, 0.0f));
            if (h && vfxSys.StepFixed(2u, 1.0f / 60.0f)) {
                vfxOk = true;
            }
            vfxSys.Shutdown();
        }
    }
    report.recoveredAfterExhaust = (sceneOk && assetOk && vfxOk);

    report.zeroLeak = (heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u);
    return report;
}

} // namespace nova::stress_oom
