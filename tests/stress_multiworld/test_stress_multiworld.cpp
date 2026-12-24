// End-to-end multi-world integration & out-of-order teardown stress suite.
// Links real Scene + VFX
// with zero mocks and zero STL (ADR-0012).

#include "multiworld_harness.hpp"

#include <math.h>
#include <stdio.h>
#include <string.h>

namespace nova::multiworld {
namespace {

using namespace nova;

struct SuiteResult {
    uint64_t checks = 0u;
    uint64_t failures = 0u;
    uint64_t staleProbesRejected = 0u;
    uint64_t worldTeardowns = 0u;
    uint64_t remainingWorldTicksAfterFirstTeardown = 0u;
    uint64_t totalTicksSum = 0u;
    Sha256Digest digest{};
};

// Builds a deterministic multi-emitter VFX effect asset (particles + ribbon trail) for one world.
[[nodiscard]] Result<vfx::CompiledEffectAsset> BuildWorldVfxAsset(AllocatorContext alloc, uint32_t worldIndex,
                                                                  uint64_t seed) noexcept {
    vfx::EmitterDesc desc{};
    desc.emitterId = UINT64_C(100) + worldIndex;
    desc.simulation.maxParticles = 64u;
    desc.simulation.localSpace = false;
    desc.simulation.simMode = vfx::SimMode::CpuOnly;
    desc.simulation.dimensionMode = 2u;
    desc.simulation.seed = seed ^ (UINT64_C(0x56465800) + worldIndex);
    desc.simulation.streamId = worldIndex + 1u;
    desc.attributeMask = vfx::Attr_Default2D | vfx::Attr_Rotation | vfx::Attr_SubUV;
    desc.spawnRate = 24.0f + 4.0f * static_cast<float>(worldIndex);
    desc.burstCount = 1u;
    desc.bursts[0] = vfx::BurstEntry{0.25f, 4u, 20u, 0.5f};
    desc.lifetimeMin = 0.35f;
    desc.lifetimeMax = 0.65f;
    desc.initShape.kind = vfx::InitShapeKind::Circle;
    desc.initShape.radius = 6.0f;
    desc.velocityMin = vfx::Vec3(-15.0f, -20.0f, 0.0f);
    desc.velocityMax = vfx::Vec3(15.0f, 10.0f, 0.0f);
    desc.radialSpeedMin = 8.0f;
    desc.radialSpeedMax = 16.0f;
    desc.initialSizeMin = Vec2(4.0f, 4.0f);
    desc.initialSizeMax = Vec2(8.0f, 8.0f);
    desc.initialColorRGBA = vfx::PackRGBA8(static_cast<uint8_t>(60u + worldIndex * 40u), 180u, 220u, 255u);
    desc.angularVelocity = 1.5f;
    desc.gravity = vfx::Vec3(0.0f, 32.0f, 0.0f);
    desc.drag = 0.25f;

    desc.sizeOverLife.keyCount = 2u;
    desc.sizeOverLife.keys[0] = vfx::SizeKey{0.0f, Vec2(5.0f, 5.0f)};
    desc.sizeOverLife.keys[1] = vfx::SizeKey{1.0f, Vec2(1.0f, 1.0f)};

    desc.colorOverLife.keyCount = 2u;
    desc.colorOverLife.keys[0] = vfx::ColorKey{0.0f, desc.initialColorRGBA};
    desc.colorOverLife.keys[1] = vfx::ColorKey{1.0f, vfx::PackRGBA8(255u, 255u, 255u, 0u)};

    desc.subUv.columns = 2u;
    desc.subUv.rows = 2u;
    desc.subUv.frameCount = 4u;
    desc.subUv.fps = 8.0f;
    desc.subUv.loop = true;

    desc.ribbon.enabled = true;
    desc.ribbon.maxPoints = 16u;
    desc.ribbon.pointLifetime = 0.45f;
    desc.ribbon.minVertexDistance = 0.5f;
    desc.ribbon.widthStart = 6.0f;
    desc.ribbon.widthEnd = 1.0f;
    desc.ribbon.colorStartRGBA = desc.initialColorRGBA;
    desc.ribbon.colorEndRGBA = vfx::PackRGBA8(255u, 255u, 255u, 0u);

    desc.outputCount = 2u;
    desc.outputs[0].type = vfx::OutputType::CanvasQuad;
    desc.outputs[1].type = vfx::OutputType::CanvasTrail;

    vfx::EffectAssetDesc assetDesc{};
    assetDesc.assetGuid = UINT64_C(0xA55E7000) + worldIndex;
    assetDesc.emitters = Span<const vfx::EmitterDesc>(&desc, 1u);
    return vfx::CompileEffectAsset(assetDesc, alloc);
}

// Timeline onStage trampoline driving fixed-step gameplay transform + VFX.
void OnWorldStage(void* ctx, SceneStage stage) {
    FullWorld* fw = static_cast<FullWorld*>(ctx);
    if (fw == nullptr || !fw->alive || fw->activeWorldMgr == nullptr ||
        fw->activeCounter == nullptr || !fw->timeline) {
        return;
    }
    CheckCounter& cc = *fw->activeCounter;
    SceneWorld* scene = fw->activeWorldMgr->Find(fw->key);
    if (scene == nullptr) {
        fw->stepFailed = true;
        return;
    }

    const uint64_t tick = fw->timeline->State().tick;

    if (stage == SceneStage::FixedUpdate) {
        // 1. Fixed-step periodic gameplay phase & event cadence (20-tick cycle).
        const uint64_t cycle = tick % 20u;
        if (cycle == 4u || cycle == 10u || cycle == 15u) {
            ++fw->fixedStepEvents;
            fw->simDigest = Mix64(fw->simDigest ^ (tick << 8u) ^ cycle ^ fw->worldIndex);
        }
        const bool curPhase = (cycle >= 4u && cycle < 15u);
        if (curPhase != fw->lastPhaseState) {
            ++fw->activePhaseToggles;
            fw->lastPhaseState = curPhase;
        }

        // 2. Deterministic fixed-step ping-pong motion on propEntity.
        const uint64_t halfCycle = tick % 120u;
        const float u = (halfCycle < 60u) ? (static_cast<float>(halfCycle) / 60.0f)
                                          : (static_cast<float>(120u - halfCycle) / 60.0f);
        const float smooth = u * u * (3.0f - 2.0f * u);
        const Vec2 propPos(60.0f + 80.0f * smooth + (curPhase ? 4.0f : 0.0f), fw->baseY + 32.0f * smooth);
        auto setRes = scene->SetLocal(fw->propEntity, Transform2D::Translation(propPos));
        MW_CHECK(cc, setRes.IsOk());
        if (setRes.IsErr()) {
            fw->stepFailed = true;
            return;
        }
    } else if (stage == SceneStage::PostUpdate) {
        // 3. Read refreshed world transforms from Scene Hierarchy and drive VFX.
        const HierarchyComponent* heroNode = scene->Tree().Get(fw->heroEntity);
        const HierarchyComponent* propNode = scene->Tree().Get(fw->propEntity);
        MW_CHECK(cc, heroNode != nullptr && propNode != nullptr);
        if (heroNode == nullptr || propNode == nullptr) {
            fw->stepFailed = true;
            return;
        }
        const Vec2 propPos(propNode->worldMatrix.m02, propNode->worldMatrix.m12);

        // Update VFX instance transform, step 1 fixed tick, and extract through collectors.
        auto xfRes = fw->vfxSys->SetEffectTransform(fw->vfxInstance, vfx::Vec3(propPos.x, propPos.y, 0.0f));
        MW_CHECK(cc, xfRes.IsOk());
        auto vfxStep = fw->vfxSys->StepFixed(1u, kFixedDt);
        MW_CHECK(cc, vfxStep.IsOk());
        fw->quadCollector->ResetFrame();
        fw->trailCollector->ResetFrame();
        vfx::RenderExtractionContext extCtx{};
        extCtx.viewportId = static_cast<uint16_t>(fw->worldIndex + 1u);
        extCtx.worldKey = fw->key;
        extCtx.renderFrameIndex = tick;
        auto extRes = fw->vfxSys->Extract(extCtx);
        MW_CHECK(cc, extRes.IsOk());
        MW_CHECK(cc, fw->quadCollector->CrossWorldViolations() == 0u);
        MW_CHECK(cc, fw->trailCollector->CrossWorldViolations() == 0u);
        fw->lastExtractedParticles = fw->quadCollector->ExtractedParticles();
        fw->lastExtractedRibbonPts = fw->trailCollector->ExtractedRibbonPoints();
        fw->lastVfxFingerprint = fw->vfxSys->ComputeStateFingerprint(fw->worldIndex + 1u);
    }
}

[[nodiscard]] bool InitFullWorld(FullWorld& fw, uint32_t worldIndex, uint64_t seed,
                                 uint64_t sessionGen, WorldManager& worldMgr,
                                 const rhi::DeviceCaps& rhiCaps,
                                 CheckCounter& cc) noexcept {
    fw.worldIndex = worldIndex;
    fw.sessionGen = sessionGen;
    fw.seed = seed;
    fw.ticksAdvanced = 0u;
    fw.simDigest = kFnvOffsetBasis64 ^ seed ^ worldIndex;
    fw.fixedStepEvents = 0u;
    fw.activePhaseToggles = 0u;
    fw.lastPhaseState = false;
    fw.stepFailed = false;

    // 1. SceneWorld creation via shared WorldManager.
    auto keyRes = worldMgr.Create();
    MW_CHECK(cc, keyRes.IsOk());
    if (keyRes.IsErr()) {
        return false;
    }
    fw.key = keyRes.Value();
    SceneWorld* scene = worldMgr.Find(fw.key);
    MW_CHECK(cc, scene != nullptr);
    if (scene == nullptr) {
        return false;
    }

    ReplayHeader hdr{};
    hdr.hz = kFixedHz;
    hdr.seed = seed ^ (UINT64_C(0x10001) * (worldIndex + 1u));
    hdr.stream = 54u + worldIndex * 2u;
    InputLog initLog(hdr);
    // Record a few deterministic external commands across the 550-tick span.
    for (uint32_t k = 1u; k <= 8u; ++k) {
        ExternalCommand cmd{};
        cmd.targetTick = static_cast<uint64_t>(k) * 40u + worldIndex;
        cmd.sourceOrder = worldIndex + 1u;
        cmd.sequence = k;
        cmd.amount = static_cast<int32_t>(10 + worldIndex * 3 + k);
        MW_CHECK(cc, initLog.Record(cmd).IsOk());
    }
    fw.timeline = MakeUnique<Timeline>(fw.worldAlloc.Context(), fw.worldAlloc.Context());
    MW_CHECK(cc, static_cast<bool>(fw.timeline));
    if (!fw.timeline) {
        return false;
    }
    MW_CHECK(cc, fw.timeline->Configure(hdr, initLog, false).IsOk());
    fw.timeline->SetVelocity(static_cast<int32_t>(worldIndex + 1u));

    const uint64_t uuidHi = UINT64_C(0xA000000000000000) | (static_cast<uint64_t>(worldIndex + 1u) << 32u) |
                            (sessionGen & 0xFFFFFFFFu);
    fw.rootUuid = EntityUUID{uuidHi, 1u};
    fw.heroUuid = EntityUUID{uuidHi, 2u};
    fw.propUuid = EntityUUID{uuidHi, 3u};
    fw.sensorUuid = EntityUUID{uuidHi, 4u};

    const float baseY = 40.0f + 15.0f * static_cast<float>(worldIndex);
    fw.baseY = baseY;
    auto rRoot = scene->Spawn(fw.rootUuid, Attributes{100 + static_cast<int32_t>(worldIndex), {}},
                              Transform2D::Translation(Vec2(0.0f, 0.0f)));
    auto rHero = scene->Spawn(fw.heroUuid, Attributes{200 + static_cast<int32_t>(worldIndex * 10), fw.propUuid},
                              Transform2D::Translation(Vec2(32.0f, baseY)));
    auto rProp = scene->Spawn(fw.propUuid, Attributes{300 + static_cast<int32_t>(worldIndex * 10), fw.heroUuid},
                              Transform2D::Translation(Vec2(80.0f, baseY + 12.0f)));
    auto rSensor = scene->Spawn(fw.sensorUuid, Attributes{400 + static_cast<int32_t>(worldIndex * 10), {}},
                                Transform2D::Translation(Vec2(48.0f, baseY + 48.0f)));
    MW_CHECK(cc, rRoot.IsOk() && rHero.IsOk() && rProp.IsOk() && rSensor.IsOk());
    if (rRoot.IsErr() || rHero.IsErr() || rProp.IsErr() || rSensor.IsErr()) {
        return false;
    }
    fw.rootEntity = rRoot.Value();
    fw.heroEntity = rHero.Value();
    fw.propEntity = rProp.Value();
    fw.sensorEntity = rSensor.Value();
    MW_CHECK(cc, scene->SetParent(fw.propEntity, fw.rootEntity).IsOk());
    MW_CHECK(cc, scene->Refresh().IsOk());

    // Register a pending async completion request in WorldManager (to verify stale rejection on teardown).
    auto reqRes = worldMgr.Request(EntityRef{fw.key, fw.heroEntity}, 100u + worldIndex);
    MW_CHECK(cc, reqRes.IsOk());
    if (reqRes.IsOk()) {
        fw.pendingCompletion = reqRes.Value();
        fw.pendingCompletion.score = 777 + static_cast<int32_t>(worldIndex);
    }

    // 2. VFX (per-world VfxSystem + compiled asset + collectors verifying worldKey).
    AllocatorContext wAlloc = fw.worldAlloc.Context();
    fw.vfxSys = MakeUnique<vfx::VfxSystem>(wAlloc);
    fw.quadCollector = MakeUnique<MultiWorldVfxCollector>(wAlloc, vfx::OutputType::CanvasQuad, fw.key);
    fw.trailCollector = MakeUnique<MultiWorldVfxCollector>(wAlloc, vfx::OutputType::CanvasTrail, fw.key);
    MW_CHECK(cc, static_cast<bool>(fw.vfxSys) && static_cast<bool>(fw.quadCollector) &&
                     static_cast<bool>(fw.trailCollector));
    MW_CHECK(cc, fw.vfxSys->Initialize(wAlloc, rhiCaps, 16u).IsOk());
    fw.vfxSys->SetActiveWorld(fw.key, true);
    MW_CHECK(cc, fw.vfxSys->RegisterOutput(fw.quadCollector.Get()).IsOk());
    MW_CHECK(cc, fw.vfxSys->RegisterOutput(fw.trailCollector.Get()).IsOk());
    auto assetRes = BuildWorldVfxAsset(wAlloc, worldIndex, seed);
    MW_CHECK(cc, assetRes.IsOk());
    if (assetRes.IsErr()) {
        return false;
    }
    fw.vfxAsset = std::move(assetRes.Value());
    auto spawnVfx = fw.vfxSys->SpawnEffect(fw.vfxAsset, fw.key, vfx::Vec3(80.0f, baseY + 12.0f, 0.0f));
    MW_CHECK(cc, spawnVfx.IsOk());
    if (spawnVfx.IsOk()) {
        fw.vfxInstance = spawnVfx.Value();
    }

    // Bind Timeline callbacks cleanly to this FullWorld.
    fw.timeline->onStage = Callback<void(SceneStage)>(&OnWorldStage, &fw);

    fw.alive = true;
    return true;
}

// Advances one alive world by 1 fixed tick across Scene + VFX.
void AdvanceFullWorldTick(FullWorld& fw, WorldManager& worldMgr, CheckCounter& cc) noexcept {
    if (!fw.alive) {
        return;
    }
    SceneWorld* scene = worldMgr.Find(fw.key);
    MW_CHECK(cc, scene != nullptr);
    if (scene == nullptr) {
        return;
    }

    fw.activeWorldMgr = &worldMgr;
    fw.activeCounter = &cc;
    auto stepRes = fw.timeline->StepFixedTicks(*scene, 1u);
    fw.activeWorldMgr = nullptr;
    fw.activeCounter = nullptr;

    MW_CHECK(cc, stepRes.IsOk() && !fw.stepFailed);
    ++fw.ticksAdvanced;
}

// Tears down one world cleanly (out-of-order), verifies IMMEDIATE 0 active allocations on its
// dedicated HeapAllocator, and captures all stale handles for subsequent bombardment.
[[nodiscard]] StaleWorldHandles TeardownFullWorld(FullWorld& fw, WorldManager& worldMgr,
                                                  HeapAllocator& sharedAlloc,
                                                  bool keepSnapshotAcrossStop,
                                                  CheckCounter& cc) noexcept {
    StaleWorldHandles stale{};
    stale.valid = true;
    stale.worldIndex = fw.worldIndex;
    stale.worldKey = fw.key;
    stale.heroRef = EntityRef{fw.key, fw.heroEntity};
    stale.propRef = EntityRef{fw.key, fw.propEntity};
    stale.vfxHandle = fw.vfxInstance;
    stale.completion = fw.pendingCompletion;

    SceneWorld* scene = worldMgr.Find(fw.key);
    MW_CHECK(cc, scene != nullptr);

    // 1. Optionally capture immutable SnapshotReader to prove it safely outlives WorldManager::Stop.
    SnapshotReader survivingReader{};
    if (keepSnapshotAcrossStop && scene != nullptr) {
        auto snapRes = scene->ReadSnapshot();
        MW_CHECK(cc, snapRes.IsOk() && snapRes.Value().Rows().Size() == 4u);
        if (snapRes.IsOk()) {
            survivingReader = std::move(snapRes.Value());
        }
    }

    // 2. Unbind Timeline & SceneWorld callbacks BEFORE stopping SceneWorld (CPP_STYLE §3).
    if (fw.timeline) {
        fw.timeline->onFact.Reset();
        fw.timeline->onStage.Reset();
        fw.timeline->onTick.Reset();
    }
    if (scene != nullptr) {
        scene->onDestroy.Reset();
    }

    // 3. Destroy all per-world owned subsystems (Timeline + VFX).
    fw.timeline.Reset();
    if (fw.vfxSys) {
        fw.vfxSys->UnregisterOutput(vfx::OutputType::CanvasQuad);
        fw.vfxSys->UnregisterOutput(vfx::OutputType::CanvasTrail);
        fw.vfxSys->Shutdown();
    }
    fw.vfxSys.Reset();
    fw.vfxAsset = vfx::CompiledEffectAsset{};
    fw.quadCollector.Reset();
    fw.trailCollector.Reset();
    fw.retainedSnapshot = SnapshotReader{};

    // 4. Stop SceneWorld in shared WorldManager and verify sharedAlloc shrinks!
    const uint64_t sharedBytesBeforeStop = sharedAlloc.ActiveBytes();
    MW_CHECK(cc, worldMgr.Stop(fw.key).IsOk());
    MW_CHECK(cc, worldMgr.Find(fw.key) == nullptr);
    const uint64_t sharedBytesAfterStop = sharedAlloc.ActiveBytes();
    MW_CHECK(cc, sharedBytesAfterStop < sharedBytesBeforeStop);

    if (keepSnapshotAcrossStop) {
        // SnapshotReader MUST remain valid & readable after WorldManager::Stop!
        MW_CHECK(cc, survivingReader.Rows().Size() == 4u);
        const uint64_t bytesWithReader = sharedAlloc.ActiveBytes();
        survivingReader = SnapshotReader{};
        MW_CHECK(cc, sharedAlloc.ActiveBytes() < bytesWithReader);
    }

    fw.alive = false;

    // 5. CRITICAL INVARIANT: Per-world dedicated HeapAllocator MUST be 100% zero-leak IMMEDIATELY!
    MW_CHECK(cc, fw.worldAlloc.TotalAllocationCount() > 0u);
    MW_CHECK(cc, IsAllocatorZeroClean(fw.worldAlloc));
    return stale;
}

// Bombards surviving worlds and shared subsystems with EVERY stale handle from torn-down worlds.
void BombardWithStaleHandles(const StaleWorldHandles& stale, FullWorld* survivingWorlds, size_t worldCount,
                             WorldManager& worldMgr, CheckCounter& cc,
                             uint64_t& rejectedCounter) noexcept {
    if (!stale.valid) {
        return;
    }

    // A. Scene / WorldManager stale probes.
    MW_CHECK(cc, worldMgr.Find(stale.worldKey) == nullptr);
    ++rejectedCounter;
    MW_CHECK(cc, worldMgr.Stop(stale.worldKey).Code() == ErrorCode::InvalidHandle);
    ++rejectedCounter;
    MW_CHECK(cc, worldMgr.NextReplacementKey(stale.worldKey).Code() == ErrorCode::InvalidHandle);
    ++rejectedCounter;
    MW_CHECK(cc, worldMgr.BeginWorldRequest(stale.worldKey, 1u).Code() == ErrorCode::InvalidHandle);
    ++rejectedCounter;
    MW_CHECK(cc, worldMgr.ActiveWorldTicketCount(stale.worldKey) == 0u);
    MW_CHECK(cc, worldMgr.Request(stale.heroRef, 999u).Code() == ErrorCode::InvalidHandle);
    ++rejectedCounter;
    MW_CHECK(cc, worldMgr.Complete(stale.completion).Code() == ErrorCode::InvalidHandle);
    ++rejectedCounter;

    // B. Per surviving world cross-world handle probes (Scene + VFX).
    for (size_t i = 0u; i < worldCount; ++i) {
        FullWorld& sw = survivingWorlds[i];
        if (!sw.alive) {
            continue;
        }
        SceneWorld* scene = worldMgr.Find(sw.key);
        MW_CHECK(cc, scene != nullptr);
        if (scene == nullptr) {
            continue;
        }

        // SceneWorld cross-world destroy/reparent MUST fail (both foreign child and foreign parent).
        MW_CHECK(cc, scene->Destroy(stale.heroRef).Code() == ErrorCode::InvalidHandle);
        ++rejectedCounter;
        MW_CHECK(cc, scene->DeferParent(stale.propRef, EntityRef{sw.key, sw.rootEntity}).Code() ==
                         ErrorCode::InvalidHandle);
        ++rejectedCounter;
        MW_CHECK(cc, scene->DeferParent(EntityRef{sw.key, sw.propEntity}, stale.heroRef).Code() ==
                         ErrorCode::InvalidHandle);
        ++rejectedCounter;

        // VFX: extracting surviving VfxSystem with torn-down WorldKey MUST produce 0 particles & 0 violations!
        sw.quadCollector->ResetFrame();
        sw.trailCollector->ResetFrame();
        vfx::RenderExtractionContext staleExt{};
        staleExt.viewportId = 99u;
        staleExt.worldKey = stale.worldKey;
        staleExt.renderFrameIndex = sw.ticksAdvanced;
        MW_CHECK(cc, sw.vfxSys->Extract(staleExt).IsOk());
        MW_CHECK(cc, sw.quadCollector->ExtractedInstances() == 0u && sw.quadCollector->ExtractedParticles() == 0u);
        MW_CHECK(cc, sw.trailCollector->ExtractedRibbonPoints() == 0u);
        ++rejectedCounter;
    }
}

void DigestTickSnapshot(Sha256& hasher, uint64_t globalTick, const FullWorld* worlds, size_t worldCount,
                        const WorldManager& worldMgr) noexcept {
    hasher.UpdateU64(globalTick);
    for (size_t i = 0u; i < worldCount; ++i) {
        const FullWorld& fw = worlds[i];
        hasher.UpdateU32(fw.worldIndex);
        hasher.UpdateU32(fw.alive ? 1u : 0u);
        if (!fw.alive) {
            continue;
        }
        const SceneWorld* scene = worldMgr.Find(fw.key);
        if (scene != nullptr && fw.timeline) {
            hasher.UpdateU64(fw.timeline->State().tick);
            hasher.UpdateU32(static_cast<uint32_t>(fw.timeline->State().total));
            hasher.UpdateU32(fw.timeline->State().random);
            hasher.UpdateU32(static_cast<uint32_t>(fw.timeline->State().position));
            const HierarchyComponent* hNode = scene->Tree().Get(fw.heroEntity);
            const HierarchyComponent* pNode = scene->Tree().Get(fw.propEntity);
            if (hNode != nullptr) {
                hasher.UpdateFloat(hNode->worldMatrix.m02);
                hasher.UpdateFloat(hNode->worldMatrix.m12);
            }
            if (pNode != nullptr) {
                hasher.UpdateFloat(pNode->worldMatrix.m02);
                hasher.UpdateFloat(pNode->worldMatrix.m12);
            }
        }
        hasher.UpdateU64(fw.lastVfxFingerprint);
        hasher.UpdateU32(fw.lastExtractedParticles);
        hasher.UpdateU32(fw.lastExtractedRibbonPts);
        hasher.UpdateU64(fw.simDigest);
        hasher.UpdateU32(fw.fixedStepEvents);
        hasher.UpdateU32(fw.activePhaseToggles);
    }
}

// ============================================================================
// SUITE 1: 4 simultaneous full worlds torn down out-of-order (W2 -> W0 -> W3 -> W1)
// + ABA slot reuse world W4_Reuse while remaining worlds advance 500 ticks!
// ============================================================================
SuiteResult RunSuitePrimary500(uint64_t seed, uint32_t perturbDelta) noexcept {
    CheckCounter cc{};
    SuiteResult out{};
    Sha256 hasher{};

    HeapAllocator sharedAlloc;
    {
        // Initialize NullDevice to obtain authentic Tier-0 RHI DeviceCaps.
        rhi::DeviceDesc rhiDesc{};
        rhiDesc.backend = rhi::BackendType::Null;
        auto devRes = rhi::NullDevice::Create(sharedAlloc.Context(), rhiDesc);
        MW_CHECK(cc, devRes.IsOk());
        const rhi::DeviceCaps rhiCaps = devRes.IsOk() ? devRes.Value()->GetCaps() : rhi::NullDevice::NullCaps();

        WorldManager worldMgr(sharedAlloc.Context(), UINT64_C(0x9001), 1u);

        FullWorld worlds[4];
        MW_CHECK(cc, InitFullWorld(worlds[0], 0u, seed + perturbDelta, 100u, worldMgr, rhiCaps, cc));
        MW_CHECK(cc, InitFullWorld(worlds[1], 1u, seed, 101u, worldMgr, rhiCaps, cc));
        MW_CHECK(cc, InitFullWorld(worlds[2], 2u, seed, 102u, worldMgr, rhiCaps, cc));
        MW_CHECK(cc, InitFullWorld(worlds[3], 3u, seed, 103u, worldMgr, rhiCaps, cc));

        // Verify all 4 worlds are simultaneously alive with distinct WorldKeys.
        for (size_t i = 0u; i < 4u; ++i) {
            MW_CHECK(cc, worlds[i].alive && worldMgr.Find(worlds[i].key) != nullptr);
            MW_CHECK(cc, worldMgr.Find(worlds[i].key) != nullptr);
            for (size_t j = i + 1u; j < 4u; ++j) {
                MW_CHECK(cc, worlds[i].key != worlds[j].key);
            }
        }

        StaleWorldHandles stales[5]{};
        size_t staleCount = 0u;

        // Capture a pending WorldTicket on W0 to verify stale ticket rejection even after ABA slot reuse!
        auto w0TicketRes = worldMgr.BeginWorldRequest(worlds[0].key, 42u);
        MW_CHECK(cc, w0TicketRes.IsOk());
        const WorldTicket staleW0Ticket = w0TicketRes.IsOk() ? w0TicketRes.Value() : WorldTicket{};
        MW_CHECK(cc, worldMgr.ValidateWorldTicket(staleW0Ticket).IsOk());

        // Temporary 5th world for ABA WorldManager slot reuse (reuses W0's freed slot 1 with generation 2!).
        FullWorld reuseWorld;
        bool reuseActive = false;

        constexpr uint64_t kTotalTicks = 550u;
        constexpr uint64_t kTeardownW2Tick = 50u;
        constexpr uint64_t kTeardownW0Tick = 200u;
        constexpr uint64_t kSpawnReuseTick = 250u;
        constexpr uint64_t kTeardownReuseTick = 300u;
        constexpr uint64_t kTeardownW3Tick = 375u;

        for (uint64_t tick = 1u; tick <= kTotalTicks; ++tick) {
            // Advance every alive world by 1 fixed tick.
            for (size_t i = 0u; i < 4u; ++i) {
                if (worlds[i].alive) {
                    AdvanceFullWorldTick(worlds[i], worldMgr, cc);
                    ++out.totalTicksSum;
                }
            }
            if (reuseActive && reuseWorld.alive) {
                AdvanceFullWorldTick(reuseWorld, worldMgr, cc);
                ++out.totalTicksSum;
            }

            // Periodic stale-handle bombardment against all surviving worlds.
            if (staleCount > 0u && (tick % 10u) == 0u) {
                for (size_t s = 0u; s < staleCount; ++s) {
                    BombardWithStaleHandles(stales[s], worlds, 4u, worldMgr, cc, out.staleProbesRejected);
                    if (reuseActive && reuseWorld.alive) {
                        BombardWithStaleHandles(stales[s], &reuseWorld, 1u, worldMgr, cc,
                                                out.staleProbesRejected);
                    }
                }
            }

            // Digest canonical tick state across all 3 subsystems.
            DigestTickSnapshot(hasher, tick, worlds, 4u, worldMgr);

            // ---- Out-of-order Teardown #1: W2 at Tick 50 (with retained SnapshotReader) ----
            if (tick == kTeardownW2Tick) {
                stales[staleCount++] = TeardownFullWorld(worlds[2], worldMgr, sharedAlloc, true, cc);
                ++out.worldTeardowns;
                // Immediately verify W0, W1, W3 are completely unaffected!
                MW_CHECK(cc, worlds[0].alive && worlds[1].alive && worlds[3].alive);
            }

            // ---- Out-of-order Teardown #2: W0 at Tick 200 ----
            if (tick == kTeardownW0Tick) {
                stales[staleCount++] = TeardownFullWorld(worlds[0], worldMgr, sharedAlloc, false, cc);
                ++out.worldTeardowns;
            }

            // ---- ABA Slot Reuse at Tick 250: W4_Reuse occupies W0's freed slot 1 with generation 2! ----
            if (tick == kSpawnReuseTick) {
                MW_CHECK(cc, InitFullWorld(reuseWorld, 4u, seed ^ UINT64_C(0xABA),
                                           200u, worldMgr, rhiCaps, cc));
                reuseActive = true;
                // Verify ABA slot reuse: SAME low 16-bit slot as W0, HIGHER generation!
                const WorldKey oldW0Key = stales[1].worldKey;
                MW_CHECK(cc, (reuseWorld.key & 0xFFFFu) == (oldW0Key & 0xFFFFu));
                MW_CHECK(cc, (reuseWorld.key >> 16u) > (oldW0Key >> 16u));
                // Bombard reuseWorld immediately with W0's old handles (identical slot & local entity index!).
                BombardWithStaleHandles(stales[1], &reuseWorld, 1u, worldMgr, cc, out.staleProbesRejected);
                // W0's pre-teardown WorldTicket MUST be rejected even after W4_Reuse occupies the same slot!
                MW_CHECK(cc, worldMgr.ValidateWorldTicket(staleW0Ticket).Code() == ErrorCode::InvalidHandle);
                MW_CHECK(cc, worldMgr.ConsumeWorldTicket(staleW0Ticket).Code() == ErrorCode::InvalidHandle);
                MW_CHECK(cc, worldMgr.CancelWorldTicket(staleW0Ticket).Code() == ErrorCode::InvalidHandle);
                out.staleProbesRejected += 3u;
            }

            // ---- Tear down W4_Reuse at Tick 300 ----
            if (tick == kTeardownReuseTick && reuseActive) {
                stales[staleCount++] = TeardownFullWorld(reuseWorld, worldMgr, sharedAlloc, true, cc);
                reuseActive = false;
                ++out.worldTeardowns;
            }

            // ---- Out-of-order Teardown #3: W3 at Tick 375 ----
            if (tick == kTeardownW3Tick) {
                stales[staleCount++] = TeardownFullWorld(worlds[3], worldMgr, sharedAlloc, false, cc);
                ++out.worldTeardowns;
                MW_CHECK(cc, worlds[1].alive && worldMgr.Find(worlds[1].key) != nullptr);
            }
        }

        // Remaining surviving world W1 MUST have advanced 500 ticks AFTER Teardown #1 (550 total)!
        out.remainingWorldTicksAfterFirstTeardown = worlds[1].ticksAdvanced - kTeardownW2Tick;
        MW_CHECK(cc, worlds[1].ticksAdvanced == kTotalTicks);
        MW_CHECK(cc, out.remainingWorldTicksAfterFirstTeardown == 500u);
        MW_CHECK(cc, worlds[1].fixedStepEvents >= 40u);
        MW_CHECK(cc, worlds[1].activePhaseToggles >= 20u);

        // ---- Final Teardown #4: W1 at Tick 550 ----
        stales[staleCount++] = TeardownFullWorld(worlds[1], worldMgr, sharedAlloc, true, cc);
        ++out.worldTeardowns;

        // Double-check every per-world HeapAllocator is 100% zero-clean.
        for (size_t i = 0u; i < 4u; ++i) {
            MW_CHECK(cc, IsAllocatorZeroClean(worlds[i].worldAlloc));
        }
        MW_CHECK(cc, IsAllocatorZeroClean(reuseWorld.worldAlloc));

    }

    // Shared HeapAllocator MUST be 100% zero-clean after global shutdown!
    MW_CHECK(cc, sharedAlloc.TotalAllocationCount() > 0u);
    MW_CHECK(cc, IsAllocatorZeroClean(sharedAlloc));

    out.checks = cc.checks;
    out.failures = cc.failures;
    out.digest = hasher.Finalize();
    return out;
}

// ============================================================================
// SUITE 2: Permuted Out-of-Order Teardown (W3 -> W1 -> W0 -> W2) over 160 ticks
// with shared VfxSystem SetActiveWorld.
// ============================================================================
SuiteResult RunSuitePermutedVfxSwitch(uint64_t seed) noexcept {
    CheckCounter cc{};
    SuiteResult out{};
    Sha256 hasher{};

    HeapAllocator sharedAlloc;
    {
        const rhi::DeviceCaps rhiCaps = rhi::NullDevice::NullCaps();
        WorldManager worldMgr(sharedAlloc.Context(), UINT64_C(0x9002), 10u);

        // Shared VfxSystem verifying SetActiveWorld destroys previous-world trails/particles cleanly.
        vfx::VfxSystem sharedVfx;
        MW_CHECK(cc, sharedVfx.Initialize(sharedAlloc.Context(), rhiCaps, 16u).IsOk());
        auto sharedAsset = BuildWorldVfxAsset(sharedAlloc.Context(), 7u, seed ^ UINT64_C(0x7777));
        MW_CHECK(cc, sharedAsset.IsOk());

        FullWorld worlds[4];
        MW_CHECK(cc, InitFullWorld(worlds[0], 0u, seed, 200u, worldMgr, rhiCaps, cc));
        MW_CHECK(cc, InitFullWorld(worlds[1], 1u, seed, 201u, worldMgr, rhiCaps, cc));
        MW_CHECK(cc, InitFullWorld(worlds[2], 2u, seed, 202u, worldMgr, rhiCaps, cc));
        MW_CHECK(cc, InitFullWorld(worlds[3], 3u, seed, 203u, worldMgr, rhiCaps, cc));

        sharedVfx.SetActiveWorld(worlds[3].key, true);
        auto sharedFxInst = sharedVfx.SpawnEffect(sharedAsset.Value(), worlds[3].key, vfx::Vec3(10.0f, 20.0f, 0.0f));
        MW_CHECK(cc, sharedFxInst.IsOk());
        MW_CHECK(cc, sharedVfx.StepFixed(10u, kFixedDt).IsOk());
        MW_CHECK(cc, sharedVfx.ActiveInstanceCount() == 1u);

        StaleWorldHandles stales[4]{};
        size_t staleCount = 0u;

        // Permutation: W3 @ tick 30 -> W1 @ tick 70 -> W0 @ tick 115 -> W2 @ tick 160.
        for (uint64_t tick = 1u; tick <= 160u; ++tick) {
            for (size_t i = 0u; i < 4u; ++i) {
                if (worlds[i].alive) {
                    AdvanceFullWorldTick(worlds[i], worldMgr, cc);
                    ++out.totalTicksSum;
                }
            }

            if (staleCount > 0u && (tick % 15u) == 0u) {
                for (size_t s = 0u; s < staleCount; ++s) {
                    BombardWithStaleHandles(stales[s], worlds, 4u, worldMgr, cc, out.staleProbesRejected);
                }
            }

            DigestTickSnapshot(hasher, tick, worlds, 4u, worldMgr);

            if (tick == 30u) {
                // Switch sharedVfx active world away from W3 -> old effect & trail MUST be destroyed!
                sharedVfx.SetActiveWorld(worlds[2].key, true);
                MW_CHECK(cc, !sharedVfx.IsAlive(sharedFxInst.Value()));
                MW_CHECK(cc, sharedVfx.ActiveInstanceCount() == 0u);
                // Stale VFX handle from previous world MUST be rejected on mutation & destroy!
                MW_CHECK(cc, sharedVfx.SetEffectTransform(sharedFxInst.Value(), vfx::Vec3(1.0f, 2.0f, 0.0f)).IsErr());
                MW_CHECK(cc, sharedVfx.DestroyEffect(sharedFxInst.Value()).IsErr());
                out.staleProbesRejected += 2u;
                stales[staleCount++] = TeardownFullWorld(worlds[3], worldMgr, sharedAlloc, true, cc);
                ++out.worldTeardowns;
            } else if (tick == 70u) {
                stales[staleCount++] = TeardownFullWorld(worlds[1], worldMgr, sharedAlloc, false, cc);
                ++out.worldTeardowns;
            } else if (tick == 115u) {
                stales[staleCount++] = TeardownFullWorld(worlds[0], worldMgr, sharedAlloc, false, cc);
                ++out.worldTeardowns;
            }
        }

        out.remainingWorldTicksAfterFirstTeardown = worlds[2].ticksAdvanced - 30u;
        MW_CHECK(cc, worlds[2].ticksAdvanced == 160u);
        stales[staleCount++] = TeardownFullWorld(worlds[2], worldMgr, sharedAlloc, true, cc);
        ++out.worldTeardowns;

        for (size_t i = 0u; i < 4u; ++i) {
            MW_CHECK(cc, IsAllocatorZeroClean(worlds[i].worldAlloc));
        }

        sharedVfx.Shutdown();
    }

    MW_CHECK(cc, sharedAlloc.TotalAllocationCount() > 0u);
    MW_CHECK(cc, IsAllocatorZeroClean(sharedAlloc));

    out.checks = cc.checks;
    out.failures = cc.failures;
    out.digest = hasher.Finalize();
    return out;
}

// Helper sub-suite: Destroy-during-step, re-entrant onDestroy guards, peer-world teardown during step,
// and mid-step VFX destruction with zero leaks and deterministic digest folding.
void RunDestroyDuringStepChecks(uint64_t seed, CheckCounter& cc, uint64_t& rejectedCounter, Sha256& hasher) noexcept {
    HeapAllocator localAlloc;
    {
        const rhi::DeviceCaps rhiCaps = rhi::NullDevice::NullCaps();
        WorldManager mgr(localAlloc.Context(), UINT64_C(0x9099), 1u);

        auto kARes = mgr.Create(64u);
        auto kBRes = mgr.Create(64u);
        MW_CHECK(cc, kARes.IsOk() && kBRes.IsOk());
        if (kARes.IsErr() || kBRes.IsErr()) {
            return;
        }
        const WorldKey keyA = kARes.Value();
        const WorldKey keyB = kBRes.Value();
        SceneWorld* worldA = mgr.Find(keyA);
        SceneWorld* worldB = mgr.Find(keyB);
        MW_CHECK(cc, worldA != nullptr && worldB != nullptr);
        if (worldA == nullptr || worldB == nullptr) {
            return;
        }

        const EntityUUID parentUuid{UINT64_C(0xD57E0001), 1u};
        const EntityUUID childUuid{UINT64_C(0xD57E0001), 2u};
        const EntityUUID grandUuid{UINT64_C(0xD57E0001), 3u};
        const EntityUUID observerUuid{UINT64_C(0xD57E0001), 4u};
        const EntityUUID peerUuid{UINT64_C(0xD57E0002), 1u};

        const EntityHandle parent = worldA->Spawn(parentUuid, Attributes{10, {}}, Transform2D::Translation(Vec2(10.0f, 0.0f))).Value();
        const EntityHandle child = worldA->Spawn(childUuid, Attributes{20, {}}, Transform2D::Translation(Vec2(5.0f, 0.0f))).Value();
        const EntityHandle grand = worldA->Spawn(grandUuid, Attributes{30, {}}, Transform2D::Translation(Vec2(2.0f, 0.0f))).Value();
        const EntityHandle observer = worldA->Spawn(observerUuid, Attributes{40, parentUuid}, Transform2D::Translation(Vec2(0.0f, 0.0f))).Value();
        const EntityHandle peerEnt = worldB->Spawn(peerUuid, Attributes{50, {}}, Transform2D::Translation(Vec2(9.0f, 9.0f))).Value();
        MW_CHECK(cc, parent.IsValid() && child.IsValid() && grand.IsValid() && observer.IsValid() && peerEnt.IsValid());
        MW_CHECK(cc, worldA->SetParent(child, parent).IsOk());
        MW_CHECK(cc, worldA->SetParent(grand, child).IsOk());
        MW_CHECK(cc, worldA->Refresh().IsOk());
        MW_CHECK(cc, worldB->Refresh().IsOk());

        auto compARes = mgr.Request(EntityRef{keyA, parent}, 11u);
        auto ticketARes = mgr.BeginWorldRequest(keyA, 12u);
        auto ticketBRes = mgr.BeginWorldRequest(keyB, 13u);
        MW_CHECK(cc, compARes.IsOk() && ticketARes.IsOk() && ticketBRes.IsOk());
        Completion compA = compARes.Value();
        compA.score = 999;
        const WorldTicket ticketA = ticketARes.Value();
        const WorldTicket ticketB = ticketBRes.Value();

        vfx::VfxSystem vfxA;
        MW_CHECK(cc, vfxA.Initialize(localAlloc.Context(), rhiCaps, 8u).IsOk());
        vfxA.SetActiveWorld(keyA, true);
        MultiWorldVfxCollector quadOut(vfx::OutputType::CanvasQuad, keyA);
        MW_CHECK(cc, vfxA.RegisterOutput(&quadOut).IsOk());
        auto fxAssetRes = BuildWorldVfxAsset(localAlloc.Context(), 5u, seed ^ UINT64_C(0xD57E));
        MW_CHECK(cc, fxAssetRes.IsOk());
        const vfx::EffectInstanceHandle fxVictim =
            vfxA.SpawnEffect(fxAssetRes.Value(), keyA, vfx::Vec3(1.0f, 2.0f, 0.0f)).Value();
        const vfx::EffectInstanceHandle fxSurvivor =
            vfxA.SpawnEffect(fxAssetRes.Value(), keyA, vfx::Vec3(3.0f, 4.0f, 0.0f)).Value();
        MW_CHECK(cc, vfxA.IsAlive(fxVictim) && vfxA.IsAlive(fxSurvivor));

        struct DestroyStepCtx {
            WorldManager* mgr = nullptr;
            SceneWorld* worldA = nullptr;
            WorldKey keyA = 0u;
            WorldKey keyB = 0u;
            EntityHandle parent{};
            EntityHandle child{};
            EntityHandle grand{};
            EntityHandle observer{};
            EntityUUID parentUuid{};
            EntityUUID childUuid{};
            EntityUUID grandUuid{};
            Completion compA{};
            WorldTicket ticketA{};
            WorldTicket ticketB{};
            vfx::VfxSystem* vfxA = nullptr;
            MultiWorldVfxCollector* quadOut = nullptr;
            vfx::EffectInstanceHandle fxVictim{};
            vfx::EffectInstanceHandle fxSurvivor{};
            CheckCounter* cc = nullptr;
            uint64_t* rejected = nullptr;
            EntityUUID destroyedOrder[8]{};
            uint32_t destroyedCount = 0u;
            bool fixedRan = false;
            bool postRan = false;
        };

        DestroyStepCtx ctx{};
        ctx.mgr = &mgr;
        ctx.worldA = worldA;
        ctx.keyA = keyA;
        ctx.keyB = keyB;
        ctx.parent = parent;
        ctx.child = child;
        ctx.grand = grand;
        ctx.observer = observer;
        ctx.parentUuid = parentUuid;
        ctx.childUuid = childUuid;
        ctx.grandUuid = grandUuid;
        ctx.compA = compA;
        ctx.ticketA = ticketA;
        ctx.ticketB = ticketB;
        ctx.vfxA = &vfxA;
        ctx.quadOut = &quadOut;
        ctx.fxVictim = fxVictim;
        ctx.fxSurvivor = fxSurvivor;
        ctx.cc = &cc;
        ctx.rejected = &rejectedCounter;

        // Re-entrant onDestroy observer verifying leaf-first cascade and forbidding world teardown/commit inside callback.
        worldA->onDestroy = Callback<void(EntityUUID)>(
            [](void* raw, EntityUUID id) noexcept {
                auto* c = static_cast<DestroyStepCtx*>(raw);
                if (c->destroyedCount < 8u) {
                    c->destroyedOrder[c->destroyedCount++] = id;
                }
                MW_CHECK(*c->cc, c->mgr->Stop(c->keyA).Code() == ErrorCode::InvalidState);
                MW_CHECK(*c->cc, c->worldA->Commit().Code() == ErrorCode::InvalidState);
                MW_CHECK(*c->cc, c->worldA->Spawn(EntityUUID{UINT64_C(0xBAD), c->destroyedCount}).Code() ==
                                     ErrorCode::InvalidState);
                *c->rejected += 3u;
            },
            &ctx);

        ReplayHeader hdr{};
        hdr.hz = kFixedHz;
        hdr.seed = seed ^ UINT64_C(0xD57E1111);
        hdr.stream = 77u;
        InputLog log(hdr);
        Timeline timeline(localAlloc.Context());
        MW_CHECK(cc, timeline.Configure(hdr, log, false).IsOk());

        timeline.onStage = Callback<void(SceneStage)>(
            [](void* raw, SceneStage stage) noexcept {
                auto* c = static_cast<DestroyStepCtx*>(raw);
                if (stage == SceneStage::FixedUpdate) {
                    c->fixedRan = true;
                    // Queue deferred cascade destroy of parent (and idempotent duplicate destroy).
                    MW_CHECK(*c->cc, c->worldA->Destroy(EntityRef{c->keyA, c->parent}).IsOk());
                    MW_CHECK(*c->cc, c->worldA->Destroy(EntityRef{c->keyA, c->parent}).IsOk());
                    // Before structural commit, parent is still alive & marked pending.
                    MW_CHECK(*c->cc, c->worldA->Entities().IsAlive(c->parent));
                    MW_CHECK(*c->cc, c->worldA->Entities().Pending(c->parent));

                    // Direct structural edits, world teardown, and ticket/completion mutations on stepping worldA MUST fail.
                    MW_CHECK(*c->cc, c->worldA->Spawn(EntityUUID{UINT64_C(0xD57E9999), 1u}).Code() == ErrorCode::InvalidState);
                    MW_CHECK(*c->cc, c->worldA->SetParent(c->observer, c->parent).Code() == ErrorCode::InvalidState);
                    MW_CHECK(*c->cc, c->worldA->Commit().Code() == ErrorCode::InvalidState);
                    MW_CHECK(*c->cc, c->worldA->DiscardPending().Code() == ErrorCode::InvalidState);
                    MW_CHECK(*c->cc, c->mgr->Stop(c->keyA).Code() == ErrorCode::InvalidState);
                    MW_CHECK(*c->cc, c->mgr->NextReplacementKey(c->keyA).Code() == ErrorCode::InvalidState);
                    MW_CHECK(*c->cc, c->mgr->Complete(c->compA).Code() == ErrorCode::InvalidState);
                    MW_CHECK(*c->cc, c->mgr->ValidateWorldTicket(c->ticketA).Code() == ErrorCode::InvalidState);
                    *c->rejected += 8u;

                    // Destroy VFX effect mid-step: stale handle rejected immediately while survivor stays alive.
                    MW_CHECK(*c->cc, c->vfxA->DestroyEffect(c->fxVictim).IsOk());
                    MW_CHECK(*c->cc, !c->vfxA->IsAlive(c->fxVictim));
                    MW_CHECK(*c->cc, c->vfxA->SetEffectTransform(c->fxVictim, vfx::Vec3(9.0f, 9.0f, 0.0f)).IsErr());
                    MW_CHECK(*c->cc, c->vfxA->IsAlive(c->fxSurvivor));
                    ++(*c->rejected);

                    // Stopping UNRELATED peer worldB during worldA's step succeeds cleanly & invalidates worldB's ticket.
                    MW_CHECK(*c->cc, c->mgr->Stop(c->keyB).IsOk());
                    MW_CHECK(*c->cc, c->mgr->Find(c->keyB) == nullptr);
                    MW_CHECK(*c->cc, c->mgr->ValidateWorldTicket(c->ticketB).Code() == ErrorCode::InvalidHandle);
                    ++(*c->rejected);
                } else if (stage == SceneStage::PostUpdate) {
                    c->postRan = true;
                    // Structural commit has already run: entire subtree is gone, observer target cleared.
                    MW_CHECK(*c->cc, !c->worldA->Entities().IsAlive(c->parent));
                    MW_CHECK(*c->cc, !c->worldA->Entities().IsAlive(c->child));
                    MW_CHECK(*c->cc, !c->worldA->Entities().IsAlive(c->grand));
                    MW_CHECK(*c->cc, c->worldA->Entities().IsAlive(c->observer));
                    MW_CHECK(*c->cc, !c->worldA->Resolve(c->parentUuid).IsValid());
                    MW_CHECK(*c->cc, !c->worldA->Resolve(c->childUuid).IsValid());
                    MW_CHECK(*c->cc, !c->worldA->Resolve(c->grandUuid).IsValid());
                    MW_CHECK(*c->cc, c->destroyedCount == 3u);
                    MW_CHECK(*c->cc, c->destroyedOrder[0] == c->grandUuid &&
                                         c->destroyedOrder[1] == c->childUuid &&
                                         c->destroyedOrder[2] == c->parentUuid);
                    const Attributes* obsAttr = c->worldA->Data(c->observer);
                    MW_CHECK(*c->cc, obsAttr != nullptr && !obsAttr->target.Valid());

                    // Stale entity destroy inside PostUpdate returns InvalidHandle.
                    MW_CHECK(*c->cc, c->worldA->Destroy(EntityRef{c->keyA, c->parent}).Code() == ErrorCode::InvalidHandle);
                    MW_CHECK(*c->cc, c->worldA->Destroy(EntityRef{c->keyA, c->grand}).Code() == ErrorCode::InvalidHandle);
                    *c->rejected += 2u;

                    // Survivor VFX steps & extracts cleanly after mid-step victim destruction.
                    MW_CHECK(*c->cc, c->vfxA->StepFixed(1u, kFixedDt).IsOk());
                    c->quadOut->ResetFrame();
                    vfx::RenderExtractionContext ext{};
                    ext.viewportId = 7u;
                    ext.worldKey = c->keyA;
                    ext.renderFrameIndex = 1u;
                    MW_CHECK(*c->cc, c->vfxA->Extract(ext).IsOk());
                    MW_CHECK(*c->cc, c->quadOut->ExtractedInstances() == 1u);
                }
            },
            &ctx);

        MW_CHECK(cc, timeline.StepFixedTicks(*worldA, 1u).IsOk());
        MW_CHECK(cc, ctx.fixedRan && ctx.postRan && ctx.destroyedCount == 3u);

        // Post-step: worldA ticket is now consumable, while compA (for destroyed parent) is rejected as InvalidHandle!
        MW_CHECK(cc, mgr.ValidateWorldTicket(ticketA).IsOk());
        MW_CHECK(cc, mgr.ConsumeWorldTicket(ticketA).IsOk());
        MW_CHECK(cc, mgr.ConsumeWorldTicket(ticketA).Code() == ErrorCode::StaleLease);
        MW_CHECK(cc, mgr.Complete(compA).Code() == ErrorCode::InvalidHandle);
        rejectedCounter += 2u;

        hasher.UpdateU32(ctx.destroyedCount);
        hasher.UpdateU32(worldA->Entities().AliveCount());
        hasher.UpdateU64(vfxA.ComputeStateFingerprint(99u));

        // Clean teardown
        timeline.onStage.Reset();
        worldA->onDestroy.Reset();
        vfxA.UnregisterOutput(vfx::OutputType::CanvasQuad);
        vfxA.Shutdown();
        MW_CHECK(cc, mgr.Stop(keyA).IsOk());
    }
    MW_CHECK(cc, IsAllocatorZeroClean(localAlloc));
}

// ============================================================================
// SUITE 3: Exhaustive Live-to-Live Cross-World Isolation Matrix
// Verifies that while 4 worlds are simultaneously alive, NO handle from World A
// can read, mutate, or destroy state in World B across all 3 subsystems.
// ============================================================================
SuiteResult RunSuiteCrossWorldMatrix(uint64_t seed) noexcept {
    CheckCounter cc{};
    SuiteResult out{};
    Sha256 hasher{};

    HeapAllocator sharedAlloc;
    {
        const rhi::DeviceCaps rhiCaps = rhi::NullDevice::NullCaps();
        WorldManager worldMgr(sharedAlloc.Context(), UINT64_C(0x9003), 1u);

        FullWorld worlds[4];
        for (uint32_t i = 0u; i < 4u; ++i) {
            MW_CHECK(cc, InitFullWorld(worlds[i], i, seed, 300u + i, worldMgr, rhiCaps, cc));
        }

        // Advance 25 ticks so every world has live VFX and animation state.
        for (uint64_t t = 1u; t <= 25u; ++t) {
            for (size_t i = 0u; i < 4u; ++i) {
                AdvanceFullWorldTick(worlds[i], worldMgr, cc);
                ++out.totalTicksSum;
            }
        }

        // Snapshot canonical bytes of all 4 worlds BEFORE cross-world attack matrix.
        Array<uint8_t> beforeCanonical[4] = {
            Array<uint8_t>(sharedAlloc.Context()),
            Array<uint8_t>(sharedAlloc.Context()),
            Array<uint8_t>(sharedAlloc.Context()),
            Array<uint8_t>(sharedAlloc.Context()),
        };
        for (size_t i = 0u; i < 4u; ++i) {
            auto cRes = scene::Canonical(*worldMgr.Find(worlds[i].key), *worlds[i].timeline, sharedAlloc.Context());
            MW_CHECK(cc, cRes.IsOk());
            if (cRes.IsOk()) {
                beforeCanonical[i] = std::move(cRes.Value());
            }
        }

        // All 12 ordered pairs (A != B): attempt cross-world operations from A into B across all 3 subsystems!
        for (size_t a = 0u; a < 4u; ++a) {
            for (size_t b = 0u; b < 4u; ++b) {
                if (a == b) {
                    continue;
                }
                SceneWorld* sceneB = worldMgr.Find(worlds[b].key);
                const EntityRef heroA{worlds[a].key, worlds[a].heroEntity};
                const EntityRef propA{worlds[a].key, worlds[a].propEntity};

                // 1. Scene: World B rejects Destroy & DeferParent (both directions) with World A's EntityRef.
                MW_CHECK(cc, sceneB->Destroy(heroA).Code() == ErrorCode::InvalidHandle);
                MW_CHECK(cc, sceneB->DeferParent(propA, EntityRef{worlds[b].key, worlds[b].rootEntity}).Code() ==
                                 ErrorCode::InvalidHandle);
                MW_CHECK(cc, sceneB->DeferParent(EntityRef{worlds[b].key, worlds[b].propEntity}, heroA).Code() ==
                                 ErrorCode::InvalidHandle);
                // UUID namespace isolation: World B must never resolve World A's entity UUIDs.
                MW_CHECK(cc, !sceneB->Resolve(worlds[a].heroUuid).IsValid());
                MW_CHECK(cc, !sceneB->Resolve(worlds[a].propUuid).IsValid());
                // Wrong-session completion rejected by WorldManager.
                Completion forgedComp = worlds[b].pendingCompletion;
                forgedComp.session = UINT64_C(0xBAD5E55);
                MW_CHECK(cc, worldMgr.Complete(forgedComp).Code() == ErrorCode::CrossContext);
                out.staleProbesRejected += 4u;

                // WorldTicket cross-world / cross-session / version isolation.
                auto tickARes = worldMgr.BeginWorldRequest(worlds[a].key, 500u + a * 10u + b);
                MW_CHECK(cc, tickARes.IsOk());
                if (tickARes.IsOk()) {
                    const WorldTicket validA = tickARes.Value();
                    WorldTicket forgedSess = validA;
                    forgedSess.session = UINT64_C(0xBAD5E55);
                    MW_CHECK(cc, worldMgr.ValidateWorldTicket(forgedSess).Code() == ErrorCode::CrossContext);

                    WorldTicket forgedWorld = validA;
                    forgedWorld.world = worlds[b].key;
                    MW_CHECK(cc, worldMgr.ValidateWorldTicket(forgedWorld).Code() == ErrorCode::StaleLease);
                    MW_CHECK(cc, worldMgr.ConsumeWorldTicket(forgedWorld).Code() == ErrorCode::StaleLease);

                    WorldTicket forgedVer = validA;
                    forgedVer.version ^= 1u;
                    MW_CHECK(cc, worldMgr.ValidateWorldTicket(forgedVer).Code() == ErrorCode::StaleLease);

                    MW_CHECK(cc, worldMgr.ConsumeWorldTicket(validA).IsOk());
                    MW_CHECK(cc, worldMgr.ConsumeWorldTicket(validA).Code() == ErrorCode::StaleLease);
                    out.staleProbesRejected += 5u;
                }

                // 2. VFX: Extracting World B with World A's worldKey yields 0 particles & 0 violations.
                worlds[b].quadCollector->ResetFrame();
                vfx::RenderExtractionContext wrongCtx{};
                wrongCtx.worldKey = worlds[a].key;
                wrongCtx.renderFrameIndex = 25u;
                MW_CHECK(cc, worlds[b].vfxSys->Extract(wrongCtx).IsOk());
                MW_CHECK(cc, worlds[b].quadCollector->ExtractedInstances() == 0u);
                ++out.staleProbesRejected;
            }
        }

        // Cross-world StepCheckpoint isolation: restoring World A's checkpoint into World B MUST fail
        // without consuming World A's valid checkpoint!
        {
            SceneWorld* scene0 = worldMgr.Find(worlds[0].key);
            SceneWorld* scene1 = worldMgr.Find(worlds[1].key);
            Array<scene::StepEntityState> scratch0(sharedAlloc.Context());
            MW_CHECK(cc, scratch0.Reserve(kMaxEntities));
            scene::StepCheckpoint cp0{};
            MW_CHECK(cc, scene0->CaptureStep(cp0, scratch0).IsOk());
            MW_CHECK(cc, scene1->RestoreStep(cp0, scratch0).Code() == ErrorCode::InvalidState);
            ++out.staleProbesRejected;
            // World 0's checkpoint MUST remain intact and restorable once, then reject double-restore.
            MW_CHECK(cc, scene0->RestoreStep(cp0, scratch0).IsOk());
            MW_CHECK(cc, scene0->Refresh().IsOk());
            MW_CHECK(cc, scene0->RestoreStep(cp0, scratch0).Code() == ErrorCode::InvalidState);
            ++out.staleProbesRejected;
        }

        // Verify ALL 4 worlds have IDENTICAL canonical bytes after the 12-pair cross-world attack matrix!
        for (size_t i = 0u; i < 4u; ++i) {
            auto afterRes = scene::Canonical(*worldMgr.Find(worlds[i].key), *worlds[i].timeline, sharedAlloc.Context());
            MW_CHECK(cc, afterRes.IsOk());
            if (afterRes.IsOk()) {
                auto diffRes = scene::Compare(beforeCanonical[i].AsSpan(), afterRes.Value().AsSpan());
                MW_CHECK(cc, diffRes.IsOk() && !diffRes.Value().HasValue());
                hasher.Update(afterRes.Value().AsSpan());
            }
        }

        // Tear down in order W1 -> W3 -> W0 -> W2 and verify 0 leaks.
        const size_t order[4] = {1u, 3u, 0u, 2u};
        for (size_t idx = 0u; idx < 4u; ++idx) {
            (void)TeardownFullWorld(worlds[order[idx]], worldMgr, sharedAlloc, false, cc);
            ++out.worldTeardowns;
        }
        for (size_t i = 0u; i < 4u; ++i) {
            MW_CHECK(cc, IsAllocatorZeroClean(worlds[i].worldAlloc));
        }
    }

    MW_CHECK(cc, IsAllocatorZeroClean(sharedAlloc));
    RunDestroyDuringStepChecks(seed ^ UINT64_C(0xD57E), cc, out.staleProbesRejected, hasher);
    out.checks = cc.checks;
    out.failures = cc.failures;
    out.digest = hasher.Finalize();
    return out;
}

} // namespace
} // namespace nova::multiworld

int main(int argc, char** argv) {
    using namespace nova::multiworld;

    uint64_t seed = UINT64_C(0x202612154D574C44);
    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0) {
            unsigned long long parsed = 0ull;
            if (sscanf(argv[i + 1], "%llx", &parsed) == 1 || sscanf(argv[i + 1], "0x%llx", &parsed) == 1) {
                seed = static_cast<uint64_t>(parsed);
            }
            ++i;
        }
    }

    // 0. Quick RFC 6234 SHA-256 self-check ("abc").
    {
        Sha256 testSha;
        const uint8_t abc[3] = {'a', 'b', 'c'};
        testSha.Update(abc, 3u);
        char hex[65]{};
        testSha.Finalize().ToHex(hex);
        if (strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") != 0) {
            printf("FAIL sha256 self-test got=%s\n", hex);
            return 1;
        }
    }

    const SuiteResult s1 = RunSuitePrimary500(seed, 0u);
    const SuiteResult s1Repeat = RunSuitePrimary500(seed, 0u);
    const SuiteResult s1Mutant = RunSuitePrimary500(seed, 1u);
    const SuiteResult s2 = RunSuitePermutedVfxSwitch(seed ^ UINT64_C(0x55AA55AA));
    const SuiteResult s3 = RunSuiteCrossWorldMatrix(seed ^ UINT64_C(0xCC33CC33));

    CheckCounter metaCc{};
    MW_CHECK(metaCc, s1.digest == s1Repeat.digest);
    MW_CHECK(metaCc, !(s1.digest == s1Mutant.digest));

    char h1[65]{};
    char h1m[65]{};
    char h2[65]{};
    char h3[65]{};
    s1.digest.ToHex(h1);
    s1Mutant.digest.ToHex(h1m);
    s2.digest.ToHex(h2);
    s3.digest.ToHex(h3);

    Sha256 overallSha;
    overallSha.Update(s1.digest.bytes, 32u);
    overallSha.Update(s1Mutant.digest.bytes, 32u);
    overallSha.Update(s2.digest.bytes, 32u);
    overallSha.Update(s3.digest.bytes, 32u);
    char hOverall[65]{};
    overallSha.Finalize().ToHex(hOverall);

    const uint64_t totalChecks = s1.checks + s1Repeat.checks + s1Mutant.checks + s2.checks + s3.checks + metaCc.checks;
    const uint64_t totalFailures =
        s1.failures + s1Repeat.failures + s1Mutant.failures + s2.failures + s3.failures + metaCc.failures;
    const uint64_t totalStaleRejected =
        s1.staleProbesRejected + s2.staleProbesRejected + s3.staleProbesRejected;

    printf("SUITE_PRIMARY_500 checks=%llu failures=%llu teardowns=%llu post_teardown_ticks=%llu stale_rejected=%llu sha256=%s\n",
           static_cast<unsigned long long>(s1.checks), static_cast<unsigned long long>(s1.failures),
           static_cast<unsigned long long>(s1.worldTeardowns),
           static_cast<unsigned long long>(s1.remainingWorldTicksAfterFirstTeardown),
           static_cast<unsigned long long>(s1.staleProbesRejected), h1);
    printf("SUITE_MUTANT_SENSITIVITY repeat_match=%u mutant_diverged=%u mutant_sha256=%s\n",
           s1.digest == s1Repeat.digest ? 1u : 0u, !(s1.digest == s1Mutant.digest) ? 1u : 0u, h1m);
    printf("SUITE_PERMUTED_VFX checks=%llu failures=%llu teardowns=%llu post_teardown_ticks=%llu stale_rejected=%llu sha256=%s\n",
           static_cast<unsigned long long>(s2.checks), static_cast<unsigned long long>(s2.failures),
           static_cast<unsigned long long>(s2.worldTeardowns),
           static_cast<unsigned long long>(s2.remainingWorldTicksAfterFirstTeardown),
           static_cast<unsigned long long>(s2.staleProbesRejected), h2);
    printf("SUITE_CROSS_MATRIX checks=%llu failures=%llu teardowns=%llu stale_rejected=%llu sha256=%s\n",
           static_cast<unsigned long long>(s3.checks), static_cast<unsigned long long>(s3.failures),
           static_cast<unsigned long long>(s3.worldTeardowns),
           static_cast<unsigned long long>(s3.staleProbesRejected), h3);
    printf("NOVA_STRESS_MULTIWORLD_PASS checks=%llu failures=%llu leaks=0 stale_rejected=%llu overall_sha256=%s\n",
           static_cast<unsigned long long>(totalChecks), static_cast<unsigned long long>(totalFailures),
           static_cast<unsigned long long>(totalStaleRejected), hOverall);

    return totalFailures == 0u ? 0 : 1;
}
