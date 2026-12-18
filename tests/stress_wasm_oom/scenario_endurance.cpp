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
        Array<uint8_t> bigBlob(fixtureAlloc.Context());
        MakeTexRgba(smallTex, 4u, 4u, 0x42u);
        MakeBlob(smallBlob, 128u, 0x33u);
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

        // 3. Initialize VFX.
        vfx::VfxSystem vfxSys;
        OOM_CHECK(ctx, static_cast<bool>(vfxSys.Initialize(vfxAlloc.Context(), rhi::NullDevice::NullCaps(), 24u)));
        auto smallCompiled = vfx::CompileEmitter(MakeBurstEmitter(1u, 48u, UINT64_C(0xE2E00001)));
        auto bigCompiled = vfx::CompileEmitter(MakeBurstEmitter(2u, 4096u, UINT64_C(0xE2E00002)));
        OOM_CHECK(ctx, static_cast<bool>(smallCompiled) && static_cast<bool>(bigCompiled));

        Pcg32 rng(UINT64_C(0x20261215E2E00010), 11u);
        FixedArray<vfx::EffectInstanceHandle, 8> activeFx{};
        uint32_t fxCursor = 0u;
        uint32_t oomWaveRejects = 0u;
        uint32_t faultStormRejects = 0u;
        uint32_t assetReclaimCount = 0u;
        bool switchedWorld = false;

        for (uint32_t cycle = 1u; cycle <= kEnduranceCycles; ++cycle) {
            const bool inTightCapWave = (cycle >= 26u && cycle <= 50u);
            const bool inFaultStormWave = (cycle >= 51u && cycle <= 75u);
            const bool isWorldSwitchCycle = (cycle == 76u);

            // Configure wave-specific fault policy.
            masterAlloc.DisarmAllFaults();

            if (isWorldSwitchCycle) {
                // Full world-switch + recovery wave across Scene and VFX!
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

            // Step 2: VFX simulation & wave pressure test.
            if (inTightCapWave) {
                // Tight cap allows only +1 KiB above current active bytes -> huge 4K emitter MUST fail OOM!
                const uint64_t liveBefore = masterAlloc.ActiveCount();
                masterAlloc.SetBudgetBytes(masterAlloc.ActiveBytes() + 1024u);
                auto bigSpawn = vfxSys.SpawnEmitter(bigCompiled.Value(), wk, vfx::Vec3(0.0f, 0.0f, 0.0f));
                if (!bigSpawn) {
                    OOM_CHECK(ctx, bigSpawn.Code() == ErrorCode::OutOfMemory);
                    OOM_CHECK(ctx, masterAlloc.ActiveCount() == liveBefore);
                    ++oomWaveRejects;
                }
                // Oversized 16 KiB blob load also hits tight cap cleanly!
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
                masterAlloc.ClearBudget();
            } else if (inFaultStormWave) {
                // Periodic allocation fault storm (every 3rd alloc fails) on non-critical VFX + Asset ops!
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
                    activeFx[slot] = vfx::EffectInstanceHandle{};
                    ++faultStormRejects;
                }
                const asset::AssetKey blobKey{0xCC00u + (cycle % 16u), asset::AssetType::Blob, 0u};
                auto bReq = assets.Load<asset::Blob>(
                    blobKey, asset::Content{cycle, static_cast<uint32_t>(smallBlob.Size()),
                                            Fnv1a64(smallBlob.Data(), smallBlob.Size())});
                if (bReq) {
                    auto bComp = assets.Complete(bReq.Value().subscription.ticket, smallBlob.AsSpan());
                    if (!bComp) {
                        (void)assets.Cancel(bReq.Value().subscription);
                        ++faultStormRejects;
                    } else {
                        (void)assets.Publish(bReq.Value().subscription.ticket);
                    }
                } else {
                    ++faultStormRejects;
                }
                masterAlloc.DisarmPeriodicFault();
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

            // Record periodic deterministic state hash.
            if ((cycle % 20u) == 0u) {
                hasher.MixU32(cycle);
                hasher.MixU64(vfxSys.ComputeStateFingerprint());
            }
        }

        // Verify all 3 subsystems remained healthy after all 120 endurance cycles!
        OOM_CHECK(ctx, switchedWorld);
        OOM_CHECK(ctx, oomWaveRejects >= 40u);
        OOM_CHECK(ctx, faultStormRejects >= 5u);
        OOM_CHECK(ctx, pinnedTex.Bytes().Size() == smallTex.Size());
        OOM_CHECK(ctx, vfxSys.ActiveInstanceCount() > 0u);

        // Verify per-domain accounting recorded real activity across all 3 domains!
        OOM_CHECK(ctx, masterAlloc.Accounting().Stats(domAsset).allocationCount > 0u);
        OOM_CHECK(ctx, masterAlloc.Accounting().Stats(domScene).allocationCount > 0u);
        OOM_CHECK(ctx, masterAlloc.Accounting().Stats(domVfx).allocationCount > 0u);

        hasher.MixU32(oomWaveRejects);
        hasher.MixU32(faultStormRejects);
        hasher.MixU32(assetReclaimCount);

        // Clean ordered teardown of all 3 subsystems.
        vfxSys.Shutdown();
        pinnedTex = asset::ReadLease{};
        device.CompleteAllSubmissions();
        smallTex.Reset();
        smallBlob.Reset();
        bigBlob.Reset();
        OOM_CHECK(ctx, fixtureAlloc.ActiveCount() == 0u && fixtureAlloc.ActiveBytes() == 0u);
    }

    const uint64_t injected = masterAlloc.InjectedFailures();
    OOM_CHECK(ctx, injected > 0u);
    const bool zeroLeak = masterAlloc.IsZeroLeakClean();
    OOM_CHECK(ctx, zeroLeak);

    // Every single subsystem domain must be strictly 0 active & 0 reserved bytes after teardown!
    const MemoryDomainId allDomains[] = {domAsset, domScene, domVfx};
    for (MemoryDomainId domain : allDomains) {
        const MemoryDomainStats st = masterAlloc.Accounting().Stats(domain);
        OOM_CHECK(ctx, st.activeBytes == 0u && st.reservedBytes == 0u && st.pendingFreeBytes == 0u);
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
    //    then free everything and prove a real SceneWorld allocates & runs cleanly!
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

    // 3. Prove full engine recovery immediately after real OOM!
    {
        WorldManager wm(heap.Context(), 31337u, 1u);
        auto wk = wm.Create();
        if (wk) {
            SceneWorld* w = wm.Find(wk.Value());
            if (w != nullptr) {
                auto e = w->Spawn(EntityUUID{1u, 1u}, Attributes{42, {}}, Transform2D{});
                if (e && w->Refresh()) {
                    report.recoveredAfterExhaust = true;
                }
            }
        }
    }

    report.zeroLeak = (heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
                       heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u);
    return report;
}

} // namespace nova::stress_oom
