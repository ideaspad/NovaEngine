#include "stress_harness.hpp"

#include <math.h>
#include <stdint.h>
#include <string.h>

#include <asset.hpp>
#include <backends/null/null_device.hpp>
#include <hydration.hpp>
#include <snapshot/snapshot.hpp>
#include <vfx.hpp>
#include <world/world.hpp>

namespace nova::stress_oom {
namespace {

void FillTexturePayload(Array<uint8_t>& out, uint16_t width, uint16_t height, uint8_t seedByte) noexcept {
    const size_t pixelBytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    out.Clear();
    if (!out.Reserve(8u + pixelBytes)) {
        return;
    }
    const uint8_t header[8] = {
        'N',
        'R',
        'G',
        '1',
        static_cast<uint8_t>(width & 0xFFu),
        static_cast<uint8_t>((width >> 8u) & 0xFFu),
        static_cast<uint8_t>(height & 0xFFu),
        static_cast<uint8_t>((height >> 8u) & 0xFFu),
    };
    for (size_t i = 0u; i < 8u; ++i) {
        (void)out.TryPushBack(header[i]);
    }
    for (size_t i = 0u; i < pixelBytes; ++i) {
        (void)out.TryPushBack(static_cast<uint8_t>((seedByte + (i * 17u)) & 0xFFu));
    }
}

void FillBlobPayload(Array<uint8_t>& out, size_t payloadBytes, uint8_t tagByte) noexcept {
    out.Clear();
    if (!out.Reserve(4u + payloadBytes)) {
        return;
    }
    const uint8_t header[4] = {'N', 'B', 'L', '1'};
    for (size_t i = 0u; i < 4u; ++i) {
        (void)out.TryPushBack(header[i]);
    }
    for (size_t i = 0u; i < payloadBytes; ++i) {
        (void)out.TryPushBack(static_cast<uint8_t>((tagByte + i * 31u) & 0xFFu));
    }
}

asset::Content MakeContent(asset::AssetVersion version, Span<const uint8_t> bytes) noexcept {
    return asset::Content{version, static_cast<uint32_t>(bytes.Size()), Fnv1a64(bytes.Data(), bytes.Size())};
}

constexpr const char* kManifestA = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"oom.game.a","logicalResolution":[640,480],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://start.json",
"assets":[
{"guid":"0x02","type":"Scene","path":"res://start.json","dependencies":["0x01","0x03"]},
{"guid":"0x01","type":"Script","path":"res://main.das","dependencies":["0x04"]},
{"guid":"0x03","type":"Texture","path":"res://tex","dependencies":["0x04"],"width":4,"height":4},
{"guid":"0x04","type":"Blob","path":"res://data"},
{"guid":"0x05","type":"Blob","path":"res://preload","preload":true}
]})json";

constexpr const char* kManifestB = R"json({
"bundleFormatVersion":1,"engineAbiMajor":1,"engineAbiMinorMin":0,
"scriptMode":"source","requiredFeatures":["scene"],"gameId":"oom.game.b","logicalResolution":[640,480],"fixedTickHz":60,
"entryScript":"res://main.das","initialScene":"res://start.json",
"assets":[
{"guid":"0x02","type":"Scene","path":"res://start.json","dependencies":["0x01","0x03"]},
{"guid":"0x01","type":"Script","path":"res://main.das","dependencies":["0x04"]},
{"guid":"0x03","type":"Texture","path":"res://tex","dependencies":["0x04"],"width":4,"height":4},
{"guid":"0x04","type":"Blob","path":"res://data"},
{"guid":"0x05","type":"Blob","path":"res://preload","preload":true}
]})json";

// WP-06 leaves assembly to the consumer. A discarded candidate releases leases
// before its visual, asset manager and world. The live bundle is never mutated.
struct BundleCandidate {
    asset::Manifest manifest;
    SceneWorld world;
    asset::AssetManager assets;
    asset::Hydration visual;
    Array<asset::ReadLease> leases;

    BundleCandidate(AllocatorContext allocator, asset::Domain domain, asset::Manifest&& parsed) noexcept
        : manifest(std::move(parsed)), world(domain.world, allocator), assets(allocator, domain),
          visual(allocator, assets), leases(allocator) {}
};

struct BundleBindCtx {
    rhi::NullDevice* device = nullptr;
    Span<const uint8_t> texBytes{};
    Span<const uint8_t> blobBytes{};
    bool failOnFinalize = false;

    template <class T>
    static Result<asset::ReadLease> LoadAndPublish(BundleCandidate& mount, const asset::BundleEntry& entry,
                                                   Span<const uint8_t> data) noexcept {
        auto req = mount.assets.Load<T>(entry.key, MakeContent(1u, data));
        if (!req) {
            return req.GetError();
        }
        auto comp = mount.assets.Complete(req.Value().subscription.ticket, data);
        if (!comp) {
            return comp.GetError();
        }
        auto pub = mount.assets.Publish(req.Value().subscription.ticket);
        if (!pub) {
            return pub.GetError();
        }
        return mount.assets.Acquire(req.Value().handle);
    }

    Result<asset::ReadLease> Bind(BundleCandidate& mount, const asset::BundleEntry& entry) noexcept {
        const uint8_t scriptBytes[] = {'N', 'S', 'R', '1', 0x11, 0x22};
        const uint8_t sceneBytes[] = {'N', 'S', 'C', '1', 0x33, 0x44};
        if (entry.key.type == asset::AssetType::Script) {
            return LoadAndPublish<asset::Script>(mount, entry, {scriptBytes, sizeof(scriptBytes)});
        }
        if (entry.key.type == asset::AssetType::Scene) {
            const int32_t score = mount.manifest.GameId() == "oom.game.a" ? 101 : 202;
            auto spawned = mount.world.Spawn(EntityUUID{1u, 10u}, Attributes{score, {}}, Transform2D{});
            if (!spawned) {
                return spawned.GetError();
            }
            return LoadAndPublish<asset::Scene>(mount, entry, {sceneBytes, sizeof(sceneBytes)});
        }
        if (entry.key.type == asset::AssetType::Texture) {
            auto reb = mount.visual.Rebuild(*device);
            if (!reb) {
                return reb.GetError();
            }
            auto req = mount.visual.RequestTexture(entry.key, MakeContent(1u, texBytes));
            if (!req) {
                return req.GetError();
            }
            auto comp = mount.assets.Complete(req.Value().request.subscription.ticket, texBytes);
            if (!comp) {
                return comp.GetError();
            }
            auto pub = mount.assets.Publish(req.Value().request.subscription.ticket);
            if (!pub) {
                return pub.GetError();
            }
            return mount.assets.Acquire(req.Value().request.handle);
        }
        return LoadAndPublish<asset::Blob>(mount, entry, blobBytes);
    }

    Result<Unique<BundleCandidate>> Prepare(AllocatorContext allocator, StringView json, uint32_t epoch) noexcept {
        auto parsed = asset::Manifest::Parse(allocator, json);
        if (!parsed) {
            return parsed.GetError();
        }
        const asset::Domain domain{42u, epoch, PackWorld(epoch, 1u)};
        auto candidate = MakeUnique<BundleCandidate>(allocator, allocator, domain, std::move(parsed.Value()));
        if (!candidate || !candidate->assets.IsValid()) {
            return Error{ErrorCode::OutOfMemory, "OOM", "candidate"};
        }
        auto init = candidate->world.Initialize();
        if (!init) {
            return init.GetError();
        }
        auto closure = candidate->manifest.Closure();
        if (!candidate->leases.Reserve(closure.Size())) {
            return Error{ErrorCode::OutOfMemory, "OOM", "leases"};
        }
        for (size_t i = 0; i < closure.Size(); ++i) {
            auto lease = Bind(*candidate, candidate->manifest.Entries()[closure[i]]);
            if (!lease) {
                return lease.GetError();
            }
            if (!candidate->leases.TryPushBack(std::move(lease.Value()))) {
                return Error{ErrorCode::OutOfMemory, "OOM", "binding"};
            }
        }
        if (failOnFinalize) {
            device->SimulateNextSubmitFailure(ErrorCode::InternalError);
        }
        auto up = candidate->visual.Upload();
        if (!up) {
            return up.GetError();
        }
        device->CompleteAllSubmissions();
        auto finish = candidate->visual.Finish(up.Value());
        if (!finish) {
            return finish.GetError();
        }
        return candidate;
    }
};

vfx::EmitterDesc MakeStressEmitterDesc(uint64_t id, uint32_t maxParticles, uint64_t seed, bool withRibbon) noexcept {
    vfx::EmitterDesc desc{};
    desc.emitterId = id;
    desc.simulation.maxParticles = maxParticles;
    desc.simulation.simMode = vfx::SimMode::Auto;
    desc.simulation.seed = seed;
    desc.simulation.streamId = 17u;
    desc.attributeMask = vfx::Attr_Default2D | vfx::Attr_Rotation | vfx::Attr_SubUV;
    desc.spawnRate = 180.0f;
    desc.bursts[0] = vfx::BurstEntry{0.0f, 8u, 2u, 0.05f};
    desc.burstCount = 1u;
    desc.lifetimeMin = 0.25f;
    desc.lifetimeMax = 0.65f;
    desc.initShape.kind = vfx::InitShapeKind::Circle;
    desc.initShape.radius = 12.0f;
    desc.velocityMin = vfx::Vec3(-25.0f, -60.0f, 0.0f);
    desc.velocityMax = vfx::Vec3(25.0f, -10.0f, 0.0f);
    desc.gravity = vfx::Vec3(0.0f, 98.0f, 0.0f);
    desc.drag = 0.1f;
    desc.ribbon.enabled = withRibbon;
    desc.ribbon.maxPoints = 32u;
    desc.ribbon.pointLifetime = 0.5f;
    desc.ribbon.minVertexDistance = 0.5f;
    desc.outputs[0].type = vfx::OutputType::CanvasQuad;
    desc.outputCount = 1u;
    return desc;
}

} // namespace

// ============================================================================
// S1: Asset + Hydration + bundle swap OOM & Fault Recovery
// ============================================================================
ScenarioReport RunS1AssetOomHydration() noexcept {
    CheckContext ctx("S1_ASSET");
    StreamHasher hasher;
    uint64_t recoveries = 0u;
    uint64_t injected = 0u;

    BudgetFaultAllocator alloc;
    {
        HeapAllocator fixtureAlloc;
        Array<uint8_t> texV1(fixtureAlloc.Context());
        Array<uint8_t> texV2(fixtureAlloc.Context());
        Array<uint8_t> blobSmall(fixtureAlloc.Context());
        Array<uint8_t> blobLarge(fixtureAlloc.Context());
        FillTexturePayload(texV1, 4u, 4u, 0x11u);
        FillTexturePayload(texV2, 4u, 4u, 0x77u);
        FillBlobPayload(blobSmall, 256u, 0x22u);
        FillBlobPayload(blobLarge, 32768u, 0x99u);

        // 1A: Establish live v1 texture + Hydration on NullDevice, then inject OOM on v2.
        rhi::DeviceDesc devDesc{};
        devDesc.backend = rhi::BackendType::Null;
        devDesc.uploadRingBytes = 4096u;
        auto devRes = rhi::NullDevice::Create(alloc.Context(), devDesc);
        OOM_CHECK(ctx, static_cast<bool>(devRes));

        if (devRes) {
            rhi::NullDevice& device = *devRes.Value();
            asset::Limits limits{};
            limits.maxBytes = 64u * 1024u;
            limits.pendingBytes = 64u * 1024u;
            asset::AssetManager mgr(alloc.Context(), asset::Domain{1u, 1u, 100u}, {}, limits);
            OOM_CHECK(ctx, mgr.IsValid());

            asset::Hydration hyd(alloc.Context(), mgr);
            OOM_CHECK(ctx, static_cast<bool>(hyd.Rebuild(device)));
            const rhi::TextureHandle placeholder = hyd.Visual();
            OOM_CHECK(ctx, placeholder.IsValid());

            const asset::AssetKey texKey{0x101u, asset::AssetType::Texture, 0u};
            auto req1 = hyd.RequestTexture(texKey, MakeContent(1u, texV1.AsSpan()));
            OOM_CHECK(ctx, static_cast<bool>(req1));
            OOM_CHECK(ctx, static_cast<bool>(mgr.Complete(req1.Value().request.subscription.ticket, texV1.AsSpan())));
            OOM_CHECK(ctx, static_cast<bool>(mgr.Publish(req1.Value().request.subscription.ticket)));

            auto leaseV1 = mgr.Acquire(req1.Value().request.handle);
            OOM_CHECK(ctx, static_cast<bool>(leaseV1));
            OOM_CHECK(ctx, leaseV1.Value().Bytes().Size() == texV1.Size());

            auto up1 = hyd.Upload();
            OOM_CHECK(ctx, static_cast<bool>(up1));
            device.CompleteAllSubmissions();
            OOM_CHECK(ctx, static_cast<bool>(hyd.Finish(up1.Value())));
            const rhi::TextureHandle texV1Handle = hyd.Visual();
            OOM_CHECK(ctx, texV1Handle.IsValid() && texV1Handle != placeholder);

            // Load 6 unpinned blobs and 1 pinned blob, then hit tight budget on blobLarge.
            asset::ReadLease pinnedBlob;
            for (uint64_t i = 0u; i < 6u; ++i) {
                const asset::AssetKey bk{0x200u + i, asset::AssetType::Blob, 0u};
                auto br = mgr.Load<asset::Blob>(bk, MakeContent(1u, blobSmall.AsSpan()));
                OOM_CHECK(ctx, static_cast<bool>(br));
                OOM_CHECK(ctx, static_cast<bool>(mgr.Complete(br.Value().subscription.ticket, blobSmall.AsSpan())));
                OOM_CHECK(ctx, static_cast<bool>(mgr.Publish(br.Value().subscription.ticket)));
                if (i == 0u) {
                    auto acq = mgr.Acquire(br.Value().handle);
                    OOM_CHECK(ctx, static_cast<bool>(acq));
                    pinnedBlob = std::move(acq.Value());
                }
            }

            // Cap allocator tightly below blobLarge (32 KiB) so Complete() MUST fail OOM.
            const uint64_t tightCap = alloc.ActiveBytes() + 1024u;
            alloc.SetBudgetBytes(tightCap);
            const asset::AssetKey bigKey{0x300u, asset::AssetType::Blob, 0u};
            auto bigReq = mgr.Load<asset::Blob>(bigKey, MakeContent(1u, blobLarge.AsSpan()));
            if (bigReq) {
                auto bigComp = mgr.Complete(bigReq.Value().subscription.ticket, blobLarge.AsSpan());
                OOM_CHECK(ctx, !bigComp && bigComp.Code() == ErrorCode::OutOfMemory);
                // On Complete() OOM, AssetManager stops the load and transitions slot to Failed.
                auto st = mgr.Inspect(bigReq.Value().handle);
                OOM_CHECK(ctx, static_cast<bool>(st) && st.Value().state == asset::State::Failed &&
                                   st.Value().lastError == ErrorCode::OutOfMemory);
                OOM_CHECK(ctx, mgr.PendingBytes() == 0u);
            } else {
                OOM_CHECK(ctx, bigReq.Code() == ErrorCode::OutOfMemory);
            }
            // Existing pinned leases MUST remain completely intact!
            OOM_CHECK(ctx, leaseV1.Value().Bytes().Size() == texV1.Size() &&
                               leaseV1.Value().Bytes()[8] == texV1.Data()[8]);
            OOM_CHECK(ctx, pinnedBlob.Bytes().Size() == blobSmall.Size() &&
                               pinnedBlob.Bytes()[4] == blobSmall.Data()[4]);
            hasher.MixBytes(leaseV1.Value().Bytes().Data(), leaseV1.Value().Bytes().Size());

            // Reclaim unpinned blobs while pinnedBlob & texV1 stay protected.
            const uint64_t reclaimed = mgr.Reclaim(64u * 1024u);
            OOM_CHECK(ctx, reclaimed > 0u);
            OOM_CHECK(ctx, pinnedBlob.Bytes().Size() == blobSmall.Size());
            hasher.MixU64(reclaimed);

            // Lift budget and recover with v2 texture + GPU upload + blobLarge.
            alloc.ClearBudget();
            auto req2 = hyd.RequestTexture(texKey, MakeContent(2u, texV2.AsSpan()));
            OOM_CHECK(ctx, static_cast<bool>(req2));
            OOM_CHECK(ctx, static_cast<bool>(mgr.Complete(req2.Value().request.subscription.ticket, texV2.AsSpan())));
            OOM_CHECK(ctx, static_cast<bool>(mgr.Publish(req2.Value().request.subscription.ticket)));

            // Inject GPU submit failure once, confirm v1 visual stays active, then retry and succeed.
            device.SimulateNextSubmitFailure(ErrorCode::InternalError);
            auto failedUp = hyd.Upload();
            OOM_CHECK(ctx, !failedUp);
            OOM_CHECK(ctx, hyd.Visual() == texV1Handle);
            auto up2 = hyd.Upload();
            OOM_CHECK(ctx, static_cast<bool>(up2));
            device.CompleteAllSubmissions();
            OOM_CHECK(ctx, static_cast<bool>(hyd.Finish(up2.Value())));
            OOM_CHECK(ctx, hyd.Visual().IsValid() && hyd.Visual() != texV1Handle);
            ++recoveries;

            auto leaseV2 = mgr.Acquire(req2.Value().request.handle);
            OOM_CHECK(ctx, static_cast<bool>(leaseV2));
            OOM_CHECK(ctx, leaseV2.Value().Bytes()[8] == texV2.Data()[8]);
            hasher.MixBytes(leaseV2.Value().Bytes().Data(), leaseV2.Value().Bytes().Size());

            // 1B: Exercise candidate assembly, rollback and publication under allocation faults.
            BundleBindCtx bindCtx{&device, texV1.AsSpan(), blobSmall.AsSpan(), false};
            uint32_t epoch = 0;
            auto first = bindCtx.Prepare(alloc.Context(), kManifestA, ++epoch);
            OOM_CHECK(ctx, first);
            Unique<BundleCandidate> active;
            if (first) {
                active = std::move(first.Value());
            }
            OOM_CHECK(ctx, active && active->manifest.GameId() == "oom.game.a");
            OOM_CHECK(ctx, active && active->leases.Size() == active->manifest.Closure().Size());
            OOM_CHECK(ctx, active && active->visual.Visual().IsValid());

            uint32_t bundleOomObserved = 0u;
            for (uint64_t nth = 1u; nth <= 12u; ++nth) {
                alloc.ArmFailOnNth(nth);
                {
                    auto trial = bindCtx.Prepare(alloc.Context(), kManifestB, ++epoch);
                    alloc.DisarmFailOnNth();
                    if (!trial) {
                        ++bundleOomObserved;
                    }
                }
                // Mount A MUST remain completely unaffected after every failed candidate swap!
                OOM_CHECK(ctx, active && active->manifest.GameId() == "oom.game.a");
                OOM_CHECK(ctx, active && active->world.Entities().AliveCount() == 1u);
            }
            OOM_CHECK(ctx, bundleOomObserved >= 4u);
            hasher.MixU32(bundleOomObserved);

            // Finalize failure rollback followed by clean recovery commit to bundle B.
            bindCtx.failOnFinalize = true;
            auto failed = bindCtx.Prepare(alloc.Context(), kManifestB, ++epoch);
            OOM_CHECK(ctx, !failed);
            OOM_CHECK(ctx, !failed && failed.GetError().code == ErrorCode::InternalError);
            OOM_CHECK(ctx, active && active->manifest.GameId() == "oom.game.a");

            bindCtx.failOnFinalize = false;
            auto retry = bindCtx.Prepare(alloc.Context(), kManifestB, ++epoch);
            OOM_CHECK(ctx, retry);
            if (retry) {
                active = std::move(retry.Value());
                ++recoveries;
            }
            OOM_CHECK(ctx, active && active->manifest.GameId() == "oom.game.b");
            OOM_CHECK(ctx, active && active->leases.Size() == active->manifest.Closure().Size());
            OOM_CHECK(ctx, active && active->visual.Visual().IsValid());
            if (active) {
                hasher.MixU64(active->world.Entities().AliveCount());
            }

            device.CompleteAllSubmissions();
        }
        texV1.Reset();
        texV2.Reset();
        blobSmall.Reset();
        blobLarge.Reset();
        OOM_CHECK(ctx, fixtureAlloc.ActiveCount() == 0u && fixtureAlloc.ActiveBytes() == 0u);
    }

    injected = alloc.InjectedFailures();
    OOM_CHECK(ctx, injected > 0u);
    const bool zeroLeak = alloc.IsZeroLeakClean();
    OOM_CHECK(ctx, zeroLeak);
    hasher.MixU64(recoveries);

    return ScenarioReport{"S1_ASSET_OOM_HYDRATION", ctx.Checks(), ctx.Failures(), injected, recoveries, hasher.Value(),
                          zeroLeak};
}

// ============================================================================
// S3: Scene + WorldManager + Canonical Snapshot OOM & Capacity Rollback
// ============================================================================
ScenarioReport RunS3SceneOomRollback() noexcept {
    CheckContext ctx("S3_SCENE");
    StreamHasher hasher;
    uint64_t recoveries = 0u;

    BudgetFaultAllocator alloc;
    {
        WorldManager wm(alloc.Context(), 77u, 1u);
        auto wk1 = wm.Create();
        OOM_CHECK(ctx, static_cast<bool>(wk1));
        SceneWorld* w1 = wm.Find(wk1.Value());
        OOM_CHECK(ctx, w1 != nullptr);

        // Fill up to kMaxEntities (256) and verify 257th fails cleanly without corrupting world.
        EntityHandle lastHandle{};
        for (unsigned i = 0u; i < kMaxEntities; ++i) {
            auto h = w1->Spawn(EntityUUID{500u, 1u + i}, Attributes{static_cast<int32_t>(i), {}},
                               Transform2D::Translation(Vec2(static_cast<float>(i), 2.0f)));
            OOM_CHECK(ctx, static_cast<bool>(h));
            lastHandle = h.Value();
        }
        auto overflow = w1->Spawn(EntityUUID{500u, 9999u}, Attributes{99, {}}, Transform2D{});
        OOM_CHECK(ctx, !overflow && overflow.Code() == ErrorCode::OutOfCapacity);
        OOM_CHECK(ctx, w1->Entities().AliveCount() == kMaxEntities);

        // Destroy one entity, commit, verify slot recovery.
        OOM_CHECK(ctx, static_cast<bool>(w1->Destroy(EntityRef{wk1.Value(), lastHandle})));
        OOM_CHECK(ctx, static_cast<bool>(w1->Commit()));
        OOM_CHECK(ctx, w1->Entities().AliveCount() == kMaxEntities - 1u);
        auto respawn = w1->Spawn(EntityUUID{500u, 10000u}, Attributes{777, {}}, Transform2D{});
        OOM_CHECK(ctx, static_cast<bool>(respawn));
        OOM_CHECK(ctx, static_cast<bool>(w1->Refresh()));
        ++recoveries;

        // Capture baseline JSON & Canonical bytes before OOM fault sweep.
        auto baseJson = scene::Encode(*w1, alloc.Context());
        OOM_CHECK(ctx, static_cast<bool>(baseJson));
        auto baseCanon = scene::Canonical(*w1, alloc.Context());
        OOM_CHECK(ctx, static_cast<bool>(baseCanon));
        hasher.MixBytes(baseCanon.Value().Data(), baseCanon.Value().Size());

        // Hold an immutable SnapshotReader across Stop() and verify OOM sweep on Restore / Encode / Canonical.
        auto readerRes = w1->ReadSnapshot();
        OOM_CHECK(ctx, static_cast<bool>(readerRes));
        SnapshotReader heldReader = std::move(readerRes.Value());
        OOM_CHECK(ctx, heldReader.Rows().Size() == kMaxEntities);

        uint32_t sceneOomHits = 0u;
        for (uint64_t nth = 1u; nth <= 8u; ++nth) {
            alloc.ArmFailOnNth(nth);
            auto enc = scene::Encode(*w1, alloc.Context());
            auto can = scene::Canonical(*w1, alloc.Context());
            auto snap = w1->ReadSnapshot();
            alloc.DisarmFailOnNth();
            if (!enc || !can || !snap) {
                ++sceneOomHits;
            }
        }
        OOM_CHECK(ctx, sceneOomHits >= 3u);

        // OOM sweep during WorldManager::Restore -> original world MUST remain intact on failure!
        uint32_t restoreOomHits = 0u;
        WorldKey activeKey = wk1.Value();
        for (uint64_t nth = 1u; nth <= 6u; ++nth) {
            alloc.ArmFailOnNth(nth);
            auto restored = wm.Restore(activeKey, baseJson.Value().View());
            alloc.DisarmFailOnNth();
            if (!restored) {
                ++restoreOomHits;
                OOM_CHECK(ctx, wm.Find(activeKey) != nullptr);
            } else {
                activeKey = restored.Value();
            }
        }
        OOM_CHECK(ctx, restoreOomHits >= 2u);

        // Clean recovery restore & canonical byte equality verification.
        auto finalRestore = wm.Restore(activeKey, baseJson.Value().View());
        OOM_CHECK(ctx, static_cast<bool>(finalRestore));
        SceneWorld* wFinal = wm.Find(finalRestore.Value());
        OOM_CHECK(ctx, wFinal != nullptr);
        auto finalCanon = scene::Canonical(*wFinal, alloc.Context());
        OOM_CHECK(ctx, static_cast<bool>(finalCanon));
        auto diff = scene::Compare(baseCanon.Value().AsSpan(), finalCanon.Value().AsSpan());
        OOM_CHECK(ctx, static_cast<bool>(diff) && !diff.Value().HasValue());
        ++recoveries;

        // Stop active world while heldReader stays alive, verify reader still readable, then drop.
        OOM_CHECK(ctx, static_cast<bool>(wm.Stop(finalRestore.Value())));
        OOM_CHECK(ctx, heldReader.Rows().Size() == kMaxEntities);
        hasher.MixU64(heldReader.Rows().Size());
    }

    const uint64_t injected = alloc.InjectedFailures();
    OOM_CHECK(ctx, injected > 0u);
    const bool zeroLeak = alloc.IsZeroLeakClean();
    OOM_CHECK(ctx, zeroLeak);
    hasher.MixU64(recoveries);

    return ScenarioReport{"S3_SCENE_OOM_ROLLBACK", ctx.Checks(), ctx.Failures(), injected, recoveries, hasher.Value(),
                          zeroLeak};
}

// ============================================================================
// S4: VFX SoA Multi-Column Partial OOM Rollback & Budget Endurance
// ============================================================================
ScenarioReport RunS4VfxOomPressure() noexcept {
    CheckContext ctx("S4_VFX");
    StreamHasher hasher;
    uint64_t recoveries = 0u;

    BudgetFaultAllocator alloc;
    {
        // 4A: Exhaustive partial-column OOM sweep on ParticleBufferSoA::Allocate (8 columns!).
        // If column 4 fails OOM, columns 0..3 MUST be rolled back with 0 leaks.
        const uint32_t allMask = vfx::Attr_Default2D | vfx::Attr_Rotation | vfx::Attr_SubUV | vfx::Attr_Custom0;
        uint32_t partialOomHits = 0u;
        for (uint64_t nth = 1u; nth <= 10u; ++nth) {
            const uint64_t beforeCount = alloc.ActiveCount();
            vfx::ParticleBufferSoA buf;
            alloc.ArmFailOnNth(nth);
            auto res = buf.Allocate(alloc.Context(), 512u, allMask);
            alloc.DisarmFailOnNth();
            if (!res) {
                ++partialOomHits;
                OOM_CHECK(ctx, !buf.IsAllocated());
                OOM_CHECK(ctx, alloc.ActiveCount() == beforeCount);
            } else {
                OOM_CHECK(ctx, buf.IsAllocated() && buf.capacity == 512u);
            }
            buf.Reset();
            OOM_CHECK(ctx, alloc.ActiveCount() == beforeCount);
        }
        OOM_CHECK(ctx, partialOomHits == 9u);
        hasher.MixU32(partialOomHits);

        // 4B: Full VfxSystem with live emitter + tight byte budget rejecting huge 16K emitter.
        vfx::VfxSystem vfxSys;
        const rhi::DeviceCaps nullCaps = rhi::NullDevice::NullCaps();
        OOM_CHECK(ctx, static_cast<bool>(vfxSys.Initialize(alloc.Context(), nullCaps, 16u)));

        vfx::EmitterDesc baseDesc = MakeStressEmitterDesc(1u, 128u, UINT64_C(0xA11CE001), true);
        auto compBase = vfx::CompileEmitter(baseDesc);
        OOM_CHECK(ctx, static_cast<bool>(compBase));

        auto liveHandle = vfxSys.SpawnEmitter(compBase.Value(), 1u, vfx::Vec3(10.0f, 20.0f, 0.0f));
        OOM_CHECK(ctx, static_cast<bool>(liveHandle));
        OOM_CHECK(ctx, static_cast<bool>(vfxSys.StepFixed(10u, 1.0f / 60.0f)));
        const uint64_t preOomFp = vfxSys.ComputeStateFingerprint();
        hasher.MixU64(preOomFp);

        // Reject ForceGpu cleanly on Tier 0 NullCaps (capability fault without leak).
        vfx::EmitterDesc gpuDesc = baseDesc;
        gpuDesc.simulation.simMode = vfx::SimMode::ForceGpu;
        auto compGpu = vfx::CompileEmitter(gpuDesc);
        OOM_CHECK(ctx, static_cast<bool>(compGpu));
        auto gpuSpawn = vfxSys.SpawnEmitter(compGpu.Value(), 1u);
        OOM_CHECK(ctx, !gpuSpawn && gpuSpawn.Code() == ErrorCode::UnsupportedPlatform);
        OOM_CHECK(ctx, vfxSys.ComputeStateFingerprint() == preOomFp);

        // Tight budget rejects 16,384-particle emitter (~512 KiB SoA) cleanly with 0 leaks.
        vfx::EmitterDesc hugeDesc = MakeStressEmitterDesc(2u, 16384u, UINT64_C(0xA11CE002), true);
        auto compHuge = vfx::CompileEmitter(hugeDesc);
        OOM_CHECK(ctx, static_cast<bool>(compHuge));

        const uint64_t liveBefore = alloc.ActiveCount();
        alloc.SetBudgetBytes(alloc.ActiveBytes() + 2048u);
        auto oomSpawn = vfxSys.SpawnEmitter(compHuge.Value(), 1u);
        OOM_CHECK(ctx, !oomSpawn && oomSpawn.Code() == ErrorCode::OutOfMemory);
        OOM_CHECK(ctx, alloc.ActiveCount() == liveBefore);
        OOM_CHECK(ctx, vfxSys.ActiveInstanceCount() == 1u);
        OOM_CHECK(ctx, vfxSys.ComputeStateFingerprint() == preOomFp);

        // Step hot path MUST perform 0 heap allocations even while budget is tight!
        const uint64_t allocsBeforeStep = alloc.TotalAllocations();
        OOM_CHECK(ctx, static_cast<bool>(vfxSys.StepFixed(30u, 1.0f / 60.0f)));
        OOM_CHECK(ctx, alloc.TotalAllocations() == allocsBeforeStep);

        // Lift budget, spawn a recovered emitter, step 20 ticks, verify valid state & teardown.
        alloc.ClearBudget();
        vfx::EmitterDesc recDesc = MakeStressEmitterDesc(3u, 256u, UINT64_C(0xA11CE003), true);
        auto compRec = vfx::CompileEmitter(recDesc);
        OOM_CHECK(ctx, static_cast<bool>(compRec));
        auto recHandle = vfxSys.SpawnEmitter(compRec.Value(), 1u, vfx::Vec3(50.0f, 10.0f, 0.0f));
        OOM_CHECK(ctx, static_cast<bool>(recHandle));
        OOM_CHECK(ctx, static_cast<bool>(vfxSys.StepFixed(20u, 1.0f / 60.0f)));
        ++recoveries;
        hasher.MixU64(vfxSys.ComputeStateFingerprint());

        vfxSys.SetActiveWorld(2u, true);
        OOM_CHECK(ctx, vfxSys.ActiveInstanceCount() == 0u);
        vfxSys.Shutdown();
    }

    const uint64_t injected = alloc.InjectedFailures();
    OOM_CHECK(ctx, injected > 0u);
    const bool zeroLeak = alloc.IsZeroLeakClean();
    OOM_CHECK(ctx, zeroLeak);
    hasher.MixU64(recoveries);

    return ScenarioReport{"S4_VFX_OOM_PRESSURE", ctx.Checks(), ctx.Failures(), injected, recoveries, hasher.Value(),
                          zeroLeak};
}

} // namespace nova::stress_oom
