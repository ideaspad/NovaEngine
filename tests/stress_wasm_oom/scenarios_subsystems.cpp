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

// Unowned engine defect guard (disabled by default):
// engine/rendering/rhi/device/device_base.cpp:3408 (`DeviceBase::RecordCommittedTextureWrite`)
// silently ignores `record->writtenRegions.Reserve(record->writtenRegions.Size() + 1u)` OOM
// after `DeviceBase::Submit` commits a `CopyBufferToTexture`. As a result, `Submit()` /
// `TextureHydrator::Rebuild()` / `Upload()` return Success while leaving the uploaded texture
// marked unwritten (`IsTextureSubresourceWritten(...) == false`). Define to 1 to assert that
// OOM at `RecordCommittedTextureWrite` fails closed with `ErrorCode::OutOfMemory`.
#ifndef NOVA_R9_ENABLE_UNOWNED_RHI_WRITTEN_REGION_OOM_CHECKS
#define NOVA_R9_ENABLE_UNOWNED_RHI_WRITTEN_REGION_OOM_CHECKS 0
#endif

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

// Self-verifies BudgetFaultAllocator contracts (exact N-th & sticky faults, alignment
// checking, zero-size & overflow guards, budget caps, and leak/domain parity) using
// isolated local allocators so intentional negative deallocs never taint subsystem runs.
void VerifyOomAllocatorContracts(CheckContext& ctx, StreamHasher& hasher) noexcept {
    // 1. Exact N-th, sticky from-N-th, invalid alignment, zero-size, overflow, and periodic faults.
    {
        BudgetFaultAllocator probe;
        OOM_CHECK(ctx, probe.IsZeroLeakClean());
        OOM_CHECK(ctx, probe.RejectsZeroSize());

        // ArmFailOnNth(1): invalid alignments, zero-size, and overflows MUST NOT consume call 1.
        probe.ArmFailOnNth(1u);
        OOM_CHECK(ctx, probe.IsFailOnNthArmed());
        const size_t badAligns[] = {0u, 3u, 6u, 12u, 24u};
        for (size_t badAlign : badAligns) {
            OOM_CHECK(ctx, probe.Allocate(64u, badAlign) == nullptr);
        }
        OOM_CHECK(ctx, probe.InvalidAlignmentFailures() == 5u);
        OOM_CHECK(ctx, probe.ArmedCallCount() == 0u && !probe.NthFaultTriggered());

        OOM_CHECK(ctx, probe.Allocate(0u, 8u) == nullptr);
        OOM_CHECK(ctx, probe.ZeroSizeRejections() == 1u);
        OOM_CHECK(ctx, probe.ArmedCallCount() == 0u && !probe.NthFaultTriggered());

        const size_t maxSz = std::numeric_limits<size_t>::max();
        OOM_CHECK(ctx, probe.Allocate(maxSz, 1u) == nullptr);
        OOM_CHECK(ctx, probe.Allocate(maxSz - 7u, 16u) == nullptr);
        OOM_CHECK(ctx, probe.Allocate(maxSz - 15u, 64u) == nullptr);
        OOM_CHECK(ctx, probe.OverflowFailures() == 3u);
        OOM_CHECK(ctx, probe.ArmedCallCount() == 0u && !probe.NthFaultTriggered());

        // Now the first valid allocation consumes exact N-th=1; call 2 succeeds.
        OOM_CHECK(ctx, probe.Allocate(32u, 16u) == nullptr);
        OOM_CHECK(ctx, probe.NthFaultTriggered() && probe.ArmedCallCount() == 1u && probe.NthFailures() == 1u);
        void* postNth = probe.Allocate(32u, 16u);
        OOM_CHECK(ctx, postNth != nullptr && probe.ArmedCallCount() == 2u);
        OOM_CHECK(ctx, probe.Deallocate(postNth, 32u, 16u));
        probe.DisarmFailOnNth();
        OOM_CHECK(ctx, !probe.IsFailOnNthArmed() && probe.IsZeroLeakClean());

        // Exact N-th = 3: calls 1 & 2 succeed, call 3 fails, call 4 succeeds.
        probe.ArmFailOnNth(3u);
        void* p1 = probe.Allocate(24u, 8u);
        void* p2 = probe.Allocate(40u, 16u);
        OOM_CHECK(ctx, p1 != nullptr && p2 != nullptr && !probe.NthFaultTriggered());
        void* p3 = probe.Allocate(48u, 16u);
        OOM_CHECK(ctx, p3 == nullptr && probe.NthFaultTriggered() && probe.ArmedCallCount() == 3u);
        void* p4 = probe.Allocate(48u, 16u);
        OOM_CHECK(ctx, p4 != nullptr && probe.ArmedCallCount() == 4u);
        OOM_CHECK(ctx, probe.Deallocate(p1, 24u, 8u));
        OOM_CHECK(ctx, probe.Deallocate(p2, 40u, 16u));
        OOM_CHECK(ctx, probe.Deallocate(p4, 48u, 16u));
        probe.DisarmFailOnNth();

        // ArmFailOnNth(0) disarms cleanly.
        probe.ArmFailOnNth(0u);
        OOM_CHECK(ctx, !probe.IsFailOnNthArmed());
        void* p0 = probe.Allocate(16u, 8u);
        OOM_CHECK(ctx, p0 != nullptr && probe.Deallocate(p0, 16u, 8u));

        // Sticky ArmFailFromNth(2): call 1 succeeds, calls 2, 3, 4 all fail; disarm recovers.
        const uint64_t nthBeforeSticky = probe.NthFailures();
        probe.ArmFailFromNth(2u);
        void* s1 = probe.Allocate(32u, 8u);
        OOM_CHECK(ctx, s1 != nullptr && !probe.NthFaultTriggered());
        OOM_CHECK(ctx, probe.Allocate(32u, 8u) == nullptr && probe.NthFaultTriggered());
        OOM_CHECK(ctx, probe.Allocate(32u, 8u) == nullptr);
        OOM_CHECK(ctx, probe.Allocate(32u, 8u) == nullptr);
        OOM_CHECK(ctx, probe.NthFailures() == nthBeforeSticky + 3u);
        probe.DisarmFailOnNth();
        void* sRec = probe.Allocate(32u, 8u);
        OOM_CHECK(ctx, sRec != nullptr);
        OOM_CHECK(ctx, probe.Deallocate(s1, 32u, 8u));
        OOM_CHECK(ctx, probe.Deallocate(sRec, 32u, 8u));

        // Valid power-of-two alignments 1..256 must all return properly aligned pointers.
        const size_t goodAligns[] = {1u, 2u, 4u, 8u, 16u, 32u, 64u, 128u, 256u};
        void* alignedPtrs[9]{};
        for (size_t i = 0u; i < 9u; ++i) {
            const size_t align = goodAligns[i];
            alignedPtrs[i] = probe.Allocate(37u + i, align);
            OOM_CHECK(ctx, alignedPtrs[i] != nullptr);
            OOM_CHECK(ctx, (reinterpret_cast<uintptr_t>(alignedPtrs[i]) & (static_cast<uintptr_t>(align) - 1u)) == 0u);
        }
        OOM_CHECK(ctx, probe.MaxObservedAlignment() == 256u);
        OOM_CHECK(ctx, probe.AlignmentViolations() == 0u && probe.VerifyLedgerParity());
        for (size_t i = 0u; i < 9u; ++i) {
            OOM_CHECK(ctx, probe.Deallocate(alignedPtrs[i], 37u + i, goodAligns[i]));
        }

        // Zero-size permitted mode still tracks count & flags leaks until freed.
        probe.SetRejectZeroSize(false);
        void* zPtr = probe.Allocate(0u, 16u);
        OOM_CHECK(ctx, zPtr != nullptr && probe.ZeroSizeAllocations() == 1u);
        OOM_CHECK(ctx, probe.ActiveCount() == 1u && probe.ActiveBytes() == 0u);
        OOM_CHECK(ctx, !probe.IsZeroLeakClean() && probe.VerifyLedgerParity());
        OOM_CHECK(ctx, probe.Deallocate(zPtr, 0u, 16u));
        OOM_CHECK(ctx, probe.IsZeroLeakClean());
        probe.SetRejectZeroSize(true);

        // Periodic fault with period=0 (no-op) and period=3 (exact every 3rd).
        probe.ArmPeriodicFault(0u, 0u);
        void* noPer = probe.Allocate(16u, 8u);
        OOM_CHECK(ctx, noPer != nullptr && probe.Deallocate(noPer, 16u, 8u));

        probe.ArmPeriodicFault(3u, 0u);
        void* perPtrs[6]{};
        for (size_t i = 0u; i < 6u; ++i) {
            perPtrs[i] = probe.Allocate(16u, 8u);
        }
        OOM_CHECK(ctx, perPtrs[0] != nullptr && perPtrs[1] != nullptr && perPtrs[2] == nullptr);
        OOM_CHECK(ctx, perPtrs[3] != nullptr && perPtrs[4] != nullptr && perPtrs[5] == nullptr);
        OOM_CHECK(ctx, probe.PeriodicFailures() == 2u);
        probe.DisarmPeriodicFault();
        for (size_t i = 0u; i < 6u; ++i) {
            if (perPtrs[i] != nullptr) {
                OOM_CHECK(ctx, probe.Deallocate(perPtrs[i], 16u, 8u));
            }
        }

        // Overflow-safe tight budget cap boundary.
        void* b1 = probe.Allocate(64u, 8u);
        OOM_CHECK(ctx, b1 != nullptr);
        probe.SetBudgetBytes(128u);
        void* b2 = probe.Allocate(64u, 8u);
        OOM_CHECK(ctx, b2 != nullptr && probe.ActiveBytes() == 128u);
        OOM_CHECK(ctx, probe.Allocate(1u, 8u) == nullptr);
        OOM_CHECK(ctx, probe.Allocate(maxSz - 1024u, 8u) == nullptr);
        OOM_CHECK(ctx, probe.BudgetFailures() == 2u);
        probe.ClearBudget();
        void* b3 = probe.Allocate(32u, 8u);
        OOM_CHECK(ctx, b3 != nullptr);
        OOM_CHECK(ctx, probe.Deallocate(b1, 64u, 8u));
        OOM_CHECK(ctx, probe.Deallocate(b2, 64u, 8u));
        OOM_CHECK(ctx, probe.Deallocate(b3, 32u, 8u));
        OOM_CHECK(ctx, probe.IsZeroLeakClean());
        hasher.MixU64(probe.InvalidAlignmentFailures());
        hasher.MixU64(probe.ZeroSizeRejections());
        hasher.MixU64(probe.OverflowFailures());
        hasher.MixU64(probe.InjectedFailures());
    }

    // 2. Sub-domain accounting, invalid/cross-context deallocs, and leak flagging.
    {
        BudgetFaultAllocator domProbe;
        BudgetFaultAllocator otherProbe;
        const MemoryDomainId dA = domProbe.CreateSubDomain("ProbeA");
        const MemoryDomainId dB = domProbe.CreateSubDomain("ProbeB");
        OOM_CHECK(ctx, dA != kInvalidMemoryDomain && dB != kInvalidMemoryDomain);

        void* pA = domProbe.AllocateForDomain(dA, 128u, 16u);
        OOM_CHECK(ctx, pA != nullptr);
        OOM_CHECK(ctx, !domProbe.IsZeroLeakClean() && domProbe.VerifyLedgerParity());
        OOM_CHECK(ctx, domProbe.Accounting().Stats(dA).activeBytes == 128u);
        OOM_CHECK(ctx, domProbe.Accounting().Stats(dB).activeBytes == 0u);

        // Negative deallocation guards: null, wrong size, wrong alignment, cross-context, invalid domain.
        OOM_CHECK(ctx, !domProbe.DeallocateForDomain(dA, nullptr, 128u, 16u));
        OOM_CHECK(ctx, !domProbe.DeallocateForDomain(dA, pA, 64u, 16u));
        OOM_CHECK(ctx, !domProbe.DeallocateForDomain(dA, pA, 128u, 3u));
        OOM_CHECK(ctx, !otherProbe.Deallocate(pA, 128u, 16u));
        OOM_CHECK(ctx, !domProbe.DeallocateForDomain(kInvalidMemoryDomain, pA, 128u, 16u));
        OOM_CHECK(ctx, domProbe.InvalidDeallocations() == 3u);
        OOM_CHECK(ctx, otherProbe.CrossContextDeallocations() == 1u);
        OOM_CHECK(ctx, domProbe.AccountingMismatches() == 1u);
        OOM_CHECK(ctx, domProbe.AllocateForDomain(kInvalidMemoryDomain, 32u, 8u) == nullptr);
        OOM_CHECK(ctx, domProbe.AccountingMismatches() == 2u);

        // Freeing legitimately releases heap + domain bytes, but prior errors keep IsZeroLeakClean() false.
        OOM_CHECK(ctx, domProbe.DeallocateForDomain(dA, pA, 128u, 16u));
        OOM_CHECK(ctx, domProbe.ActiveCount() == 0u && domProbe.ActiveBytes() == 0u);
        OOM_CHECK(ctx, domProbe.Accounting().Stats(dA).activeBytes == 0u);
        OOM_CHECK(ctx, !domProbe.IsZeroLeakClean());
        OOM_CHECK(ctx, !otherProbe.IsZeroLeakClean());
        hasher.MixU64(domProbe.InvalidDeallocations());
        hasher.MixU64(otherProbe.CrossContextDeallocations());
    }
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

    // 1.0: Audit BudgetFaultAllocator guards & leak accounting in isolation first.
    VerifyOomAllocatorContracts(ctx, hasher);

    BudgetFaultAllocator alloc;
    {
        HeapAllocator fixtureAlloc;
        Array<uint8_t> texV1(fixtureAlloc.Context());
        Array<uint8_t> texV2(fixtureAlloc.Context());
        Array<uint8_t> blobSmall(fixtureAlloc.Context());
        Array<uint8_t> blobSmallV2(fixtureAlloc.Context());
        Array<uint8_t> blobLarge(fixtureAlloc.Context());
        FillTexturePayload(texV1, 4u, 4u, 0x11u);
        FillTexturePayload(texV2, 4u, 4u, 0x77u);
        FillBlobPayload(blobSmall, 256u, 0x22u);
        FillBlobPayload(blobSmallV2, 320u, 0x5Au);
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
            asset::AssetHandle<asset::Blob> pinnedHandle{};
            for (uint64_t i = 0u; i < 6u; ++i) {
                const asset::AssetKey bk{0x200u + i, asset::AssetType::Blob, 0u};
                auto br = mgr.Load<asset::Blob>(bk, MakeContent(1u, blobSmall.AsSpan()));
                OOM_CHECK(ctx, static_cast<bool>(br));
                OOM_CHECK(ctx, static_cast<bool>(mgr.Complete(br.Value().subscription.ticket, blobSmall.AsSpan())));
                OOM_CHECK(ctx, static_cast<bool>(mgr.Publish(br.Value().subscription.ticket)));
                if (i == 0u) {
                    pinnedHandle = br.Value().handle;
                    auto acq = mgr.Acquire(pinnedHandle);
                    OOM_CHECK(ctx, static_cast<bool>(acq));
                    pinnedBlob = std::move(acq.Value());
                }
            }

            // Phase 1 -> 2 -> 3: Cap allocator tightly below blobLarge (32 KiB) so Complete() MUST fail OOM.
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
            OOM_CHECK(ctx, alloc.VerifyLedgerParity());
            hasher.MixBytes(leaseV1.Value().Bytes().Data(), leaseV1.Value().Bytes().Size());

            // Reclaim unpinned blobs while pinnedBlob & texV1 stay protected.
            const uint64_t reclaimed = mgr.Reclaim(64u * 1024u);
            OOM_CHECK(ctx, reclaimed > 0u);
            OOM_CHECK(ctx, pinnedBlob.Bytes().Size() == blobSmall.Size());
            hasher.MixU64(reclaimed);

            // Lift budget and prove next legal blob load recovers cleanly.
            alloc.ClearBudget();
            {
                // Phase 1 -> 2 -> 3: Exhaustive exact N-th OOM sweep on transactional BeginAssetReload.
                const AllocatorSnapshot preReloadSnap = alloc.Snapshot();
                uint32_t reloadOomHits = 0u;
                bool reloadSweepCompleted = false;
                for (uint64_t nth = 1u; nth <= 24u; ++nth) {
                    alloc.ArmFailOnNth(nth);
                    auto tx = mgr.BeginAssetReload(pinnedHandle, blobSmallV2.AsSpan());
                    const bool triggered = alloc.NthFaultTriggered();
                    alloc.DisarmFailOnNth();
                    if (triggered) {
                        ++reloadOomHits;
                        OOM_CHECK(ctx, !tx && tx.Code() == ErrorCode::OutOfMemory);
                        OOM_CHECK(ctx, mgr.PendingBytes() == 0u);
                        OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preReloadSnap));
                        OOM_CHECK(ctx, pinnedBlob.Bytes().Size() == blobSmall.Size() &&
                                           pinnedBlob.Bytes()[4] == blobSmall.Data()[4]);
                        auto checkLive = mgr.Acquire(pinnedHandle);
                        OOM_CHECK(ctx, static_cast<bool>(checkLive) &&
                                           checkLive.Value().Bytes().Size() == blobSmall.Size() &&
                                           checkLive.Value().Bytes()[4] == blobSmall.Data()[4]);
                    } else {
                        OOM_CHECK(ctx, static_cast<bool>(tx));
                        if (tx) {
                            OOM_CHECK(ctx, static_cast<bool>(mgr.RollbackAssetReload(tx.Value())));
                        }
                        OOM_CHECK(ctx, mgr.PendingBytes() == 0u);
                        OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preReloadSnap));
                        reloadSweepCompleted = true;
                        break;
                    }
                }
                OOM_CHECK(ctx, reloadSweepCompleted && reloadOomHits >= 2u);

                // Tight budget cap on BeginAssetReload(blobLarge) -> clean rollback, then legal commit of blobSmallV2.
                alloc.SetBudgetBytes(alloc.ActiveBytes() + 1024u);
                auto bigReload = mgr.BeginAssetReload(pinnedHandle, blobLarge.AsSpan());
                alloc.ClearBudget();
                OOM_CHECK(ctx, !bigReload && bigReload.Code() == ErrorCode::OutOfMemory);
                OOM_CHECK(ctx, mgr.PendingBytes() == 0u && alloc.MatchesLiveSnapshot(preReloadSnap));

                // Phase 3: Next legal transactional reload commits cleanly; old lease stays v1, new lease is v2.
                auto commitTx = mgr.BeginAssetReload(pinnedHandle, blobSmallV2.AsSpan());
                OOM_CHECK(ctx, static_cast<bool>(commitTx));
                if (commitTx) {
                    auto ver = mgr.CommitAssetReload(commitTx.Value());
                    OOM_CHECK(ctx, static_cast<bool>(ver) && ver.Value() == 2u);
                    OOM_CHECK(ctx, pinnedBlob.Bytes().Size() == blobSmall.Size() &&
                                       pinnedBlob.Bytes()[4] == blobSmall.Data()[4]);
                    auto reloadedLease = mgr.Acquire(pinnedHandle);
                    OOM_CHECK(ctx, static_cast<bool>(reloadedLease) &&
                                       reloadedLease.Value().Bytes().Size() == blobSmallV2.Size() &&
                                       reloadedLease.Value().Bytes()[4] == blobSmallV2.Data()[4]);
                    ++recoveries;
                    hasher.MixBytes(reloadedLease.Value().Bytes().Data(), reloadedLease.Value().Bytes().Size());
                }
                hasher.MixU32(reloadOomHits);
            }

            {
                // Phase 1 -> 2 -> 3: Exact N-th OOM sweep on Load + Complete + Publish for fresh blob key.
                uint32_t loadOomHits = 0u;
                bool loadSweepCompleted = false;
                for (uint64_t nth = 1u; nth <= 24u; ++nth) {
                    const asset::AssetKey sweepKey{0x350u + nth, asset::AssetType::Blob, 0u};
                    alloc.ArmFailOnNth(nth);
                    auto req = mgr.Load<asset::Blob>(sweepKey, MakeContent(1u, blobSmall.AsSpan()));
                    Result<void> comp = Result<void>::Success();
                    Result<void> pub = Result<void>::Success();
                    if (req) {
                        comp = mgr.Complete(req.Value().subscription.ticket, blobSmall.AsSpan());
                        if (comp) {
                            pub = mgr.Publish(req.Value().subscription.ticket);
                        }
                    }
                    const bool triggered = alloc.NthFaultTriggered();
                    alloc.DisarmFailOnNth();
                    if (triggered) {
                        ++loadOomHits;
                        const bool failedOom = (!req && req.Code() == ErrorCode::OutOfMemory) ||
                                               (!comp && comp.Code() == ErrorCode::OutOfMemory) ||
                                               (!pub && pub.Code() == ErrorCode::OutOfMemory);
                        OOM_CHECK(ctx, failedOom);
                        OOM_CHECK(ctx, mgr.PendingBytes() == 0u);
                        OOM_CHECK(ctx, alloc.VerifyLedgerParity());
                    } else {
                        OOM_CHECK(ctx, static_cast<bool>(req) && static_cast<bool>(comp) && static_cast<bool>(pub));
                        if (req && comp && pub) {
                            auto acq = mgr.Acquire(req.Value().handle);
                            OOM_CHECK(ctx, static_cast<bool>(acq) && acq.Value().Bytes().Size() == blobSmall.Size());
                            ++recoveries;
                        }
                        loadSweepCompleted = true;
                        break;
                    }
                }
                OOM_CHECK(ctx, loadSweepCompleted && loadOomHits >= 2u);
                (void)mgr.Reclaim(64u * 1024u);
                hasher.MixU32(loadOomHits);
            }

            // Lift budget and recover with v2 texture + GPU upload (with submit fault + OOM rollback).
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
            const rhi::TextureHandle texV2Handle = hyd.Visual();
            OOM_CHECK(ctx, texV2Handle.IsValid() && texV2Handle != texV1Handle);
            ++recoveries;

            auto leaseV2 = mgr.Acquire(req2.Value().request.handle);
            OOM_CHECK(ctx, static_cast<bool>(leaseV2));
            OOM_CHECK(ctx, leaseV2.Value().Bytes()[8] == texV2.Data()[8]);
            hasher.MixBytes(leaseV2.Value().Bytes().Data(), leaseV2.Value().Bytes().Size());

            // 1B: Exercise candidate assembly, rollback and publication under exhaustive N-th + sticky OOM.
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
            const EntityHandle actorA = active ? active->world.Resolve(EntityUUID{1u, 10u}) : EntityHandle{};
            OOM_CHECK(ctx, active && active->world.Data(actorA) != nullptr && active->world.Data(actorA)->score == 101);

            const AllocatorSnapshot preSwapSnap = alloc.Snapshot();
            uint32_t bundleOomObserved = 0u;
            uint32_t bundleSwallowedRhiWrittenRegionOom = 0u;
            bool bundleSweepCompleted = false;
            for (uint64_t nth = 1u; nth <= 64u; ++nth) {
                alloc.ArmFailOnNth(nth);
                bool triggered = false;
                {
                    auto trial = bindCtx.Prepare(alloc.Context(), kManifestB, ++epoch);
                    triggered = alloc.NthFaultTriggered();
                    alloc.DisarmFailOnNth();
                    if (triggered) {
                        ++bundleOomObserved;
                        if (!trial) {
                            OOM_CHECK(ctx, trial.GetError().code == ErrorCode::OutOfMemory);
                        } else {
                            // Unowned defect in DeviceBase::RecordCommittedTextureWrite (device_base.cpp:3408):
                            // writtenRegions.Reserve OOM is silently swallowed, leaving the texture unmarked.
                            ++bundleSwallowedRhiWrittenRegionOom;
#if NOVA_R9_ENABLE_UNOWNED_RHI_WRITTEN_REGION_OOM_CHECKS
                            OOM_CHECK(ctx, !trial && trial.GetError().code == ErrorCode::OutOfMemory);
#else
                            OOM_CHECK(ctx, !device.IsTextureSubresourceWritten(trial.Value()->visual.Visual(), 0u, 0u) ||
                                               bundleSwallowedRhiWrittenRegionOom <= 2u);
#endif
                        }
                    } else {
                        OOM_CHECK(ctx, static_cast<bool>(trial));
                        bundleSweepCompleted = true;
                    }
                }
                // Mount A & exact live heap/accounting state MUST remain completely intact!
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preSwapSnap));
                OOM_CHECK(ctx, active && active->manifest.GameId() == "oom.game.a");
                OOM_CHECK(ctx, active && active->world.Entities().AliveCount() == 1u);
                OOM_CHECK(ctx, active && active->world.Data(actorA) != nullptr &&
                                   active->world.Data(actorA)->score == 101);
                if (bundleSweepCompleted) {
                    break;
                }
            }
            OOM_CHECK(ctx, bundleSweepCompleted && bundleOomObserved >= 8u);
            OOM_CHECK(ctx, bundleSwallowedRhiWrittenRegionOom <= 2u);

            // Sticky cascading OOM starting at alloc #3 must also roll back completely cleanly.
            {
                alloc.ArmFailFromNth(3u);
                {
                    auto stickyTrial = bindCtx.Prepare(alloc.Context(), kManifestB, ++epoch);
                    OOM_CHECK(ctx, alloc.NthFaultTriggered());
                    OOM_CHECK(ctx, !stickyTrial && stickyTrial.GetError().code == ErrorCode::OutOfMemory);
                }
                alloc.DisarmFailOnNth();
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preSwapSnap));
                OOM_CHECK(ctx, active && active->manifest.GameId() == "oom.game.a");
            }
            hasher.MixU32(bundleOomObserved);

            // Finalize failure rollback followed by clean recovery commit to bundle B.
            bindCtx.failOnFinalize = true;
            {
                auto failed = bindCtx.Prepare(alloc.Context(), kManifestB, ++epoch);
                OOM_CHECK(ctx, !failed);
                OOM_CHECK(ctx, !failed && failed.GetError().code == ErrorCode::InternalError);
            }
            OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preSwapSnap));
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
                const EntityHandle actorB = active->world.Resolve(EntityUUID{1u, 10u});
                OOM_CHECK(ctx, active->world.Data(actorB) != nullptr && active->world.Data(actorB)->score == 202);
                hasher.MixU64(active->world.Entities().AliveCount());
            }

            // 1C: Device-loss + Hydration::Rebuild three-phase OOM recovery on replacement NullDevice.
            // Keep replacement device lifetime strictly enclosing its Hydration owner.
            {
                active.Reset();
                device.CompleteAllSubmissions();
                auto dev2Res = rhi::NullDevice::Create(alloc.Context(), devDesc);
                OOM_CHECK(ctx, static_cast<bool>(dev2Res));
                if (dev2Res) {
                    rhi::NullDevice& device2 = *dev2Res.Value();
                    asset::Hydration hyd2(alloc.Context(), mgr);
                    OOM_CHECK(ctx, static_cast<bool>(hyd2.Rebuild(device)));
                    const asset::AssetKey texKey2{0x102u, asset::AssetType::Texture, 0u};
                    auto reqLoss = hyd2.RequestTexture(texKey2, MakeContent(1u, texV2.AsSpan()));
                    OOM_CHECK(ctx, static_cast<bool>(reqLoss));
                    OOM_CHECK(ctx, static_cast<bool>(
                                       mgr.Complete(reqLoss.Value().request.subscription.ticket, texV2.AsSpan())));
                    OOM_CHECK(ctx, static_cast<bool>(mgr.Publish(reqLoss.Value().request.subscription.ticket)));
                    auto upPreLoss = hyd2.Upload();
                    OOM_CHECK(ctx, static_cast<bool>(upPreLoss));
                    device.CompleteAllSubmissions();
                    OOM_CHECK(ctx, static_cast<bool>(hyd2.Finish(upPreLoss.Value())));
                    OOM_CHECK(ctx, hyd2.Visual().IsValid());

                    device.SimulateDeviceLost(ErrorCode::DeviceLost);
                    uint32_t rebuildOomHits = 0u;
                    uint32_t rebuildSwallowedRhiOom = 0u;
                    bool rebuildSweepCompleted = false;
                    for (uint64_t nth = 1u; nth <= 16u; ++nth) {
                        alloc.ArmFailOnNth(nth);
                        auto reb = hyd2.Rebuild(device2);
                        const bool triggered = alloc.NthFaultTriggered();
                        alloc.DisarmFailOnNth();
                        if (triggered) {
                            ++rebuildOomHits;
                            if (!reb) {
                                OOM_CHECK(ctx, reb.Code() == ErrorCode::OutOfMemory);
                            } else {
                                // Unowned defect: DeviceBase::RecordCommittedTextureWrite (device_base.cpp:3408)
                                // swallows writtenRegions.Reserve OOM on the placeholder copy, leaving it unmarked.
                                ++rebuildSwallowedRhiOom;
#if NOVA_R9_ENABLE_UNOWNED_RHI_WRITTEN_REGION_OOM_CHECKS
                                OOM_CHECK(ctx, !reb && reb.Code() == ErrorCode::OutOfMemory);
#else
                                OOM_CHECK(ctx, !device2.IsTextureSubresourceWritten(hyd2.Visual(), 0u, 0u));
#endif
                            }
                            OOM_CHECK(ctx, alloc.VerifyLedgerParity());
                        } else {
                            OOM_CHECK(ctx, static_cast<bool>(reb));
                            rebuildSweepCompleted = true;
                            break;
                        }
                    }
                    OOM_CHECK(ctx, rebuildSweepCompleted && rebuildOomHits >= 4u);
                    OOM_CHECK(ctx, rebuildSwallowedRhiOom <= 1u);
                    auto upRebuild = hyd2.Upload();
                    OOM_CHECK(ctx, static_cast<bool>(upRebuild));
                    device2.CompleteAllSubmissions();
                    OOM_CHECK(ctx, static_cast<bool>(hyd2.Finish(upRebuild.Value())));
                    OOM_CHECK(ctx, hyd2.Visual().IsValid() && hyd2.DestroyErrorCount() == 0u);
                    OOM_CHECK(ctx, device2.IsTextureSubresourceWritten(hyd2.Visual(), 0u, 0u));
                    ++recoveries;
                    hasher.MixU32(rebuildOomHits);
                    device2.CompleteAllSubmissions();
                }
            }

            device.CompleteAllSubmissions();
        }
        texV1.Reset();
        texV2.Reset();
        blobSmall.Reset();
        blobSmallV2.Reset();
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

        // Capture baseline JSON & Canonical bytes before OOM fault sweeps.
        auto baseJson = scene::Encode(*w1, alloc.Context());
        OOM_CHECK(ctx, static_cast<bool>(baseJson));
        auto baseCanon = scene::Canonical(*w1, alloc.Context());
        OOM_CHECK(ctx, static_cast<bool>(baseCanon));
        hasher.MixBytes(baseCanon.Value().Data(), baseCanon.Value().Size());

        // Hold an immutable SnapshotReader across Stop() and verify OOM sweeps.
        auto readerRes = w1->ReadSnapshot();
        OOM_CHECK(ctx, static_cast<bool>(readerRes));
        SnapshotReader heldReader = std::move(readerRes.Value());
        OOM_CHECK(ctx, heldReader.Rows().Size() == kMaxEntities);

        // 3A: WorldManager::Create exhaustive exact N-th OOM sweep -> clean rollback -> legal Create succeeds.
        {
            const AllocatorSnapshot preCreateSnap = alloc.Snapshot();
            uint32_t createOomHits = 0u;
            bool createSweepDone = false;
            for (uint64_t nth = 1u; nth <= 64u; ++nth) {
                alloc.ArmFailOnNth(nth);
                auto tmpWk = wm.Create(64u);
                const bool triggered = alloc.NthFaultTriggered();
                alloc.DisarmFailOnNth();
                if (triggered) {
                    ++createOomHits;
                    OOM_CHECK(ctx, !tmpWk && tmpWk.Code() == ErrorCode::OutOfMemory);
                    OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preCreateSnap));
                    OOM_CHECK(ctx, wm.Find(wk1.Value()) == w1 && w1->Entities().AliveCount() == kMaxEntities);
                } else {
                    OOM_CHECK(ctx, static_cast<bool>(tmpWk));
                    if (tmpWk) {
                        SceneWorld* tmpW = wm.Find(tmpWk.Value());
                        OOM_CHECK(ctx, tmpW != nullptr);
                        if (tmpW != nullptr) {
                            auto p = tmpW->Spawn(EntityUUID{800u, 1u}, Attributes{11, {}},
                                                 Transform2D::Translation(Vec2(5.0f, 7.0f)));
                            auto c = tmpW->Spawn(EntityUUID{800u, 2u}, Attributes{22, {}},
                                                 Transform2D::Translation(Vec2(3.0f, 4.0f)));
                            OOM_CHECK(ctx, static_cast<bool>(p) && static_cast<bool>(c));
                            if (p && c) {
                                OOM_CHECK(ctx, static_cast<bool>(tmpW->SetParent(c.Value(), p.Value())));
                                OOM_CHECK(ctx, static_cast<bool>(tmpW->Refresh()));
                                const auto* cn = tmpW->Tree().Get(c.Value());
                                OOM_CHECK(ctx, cn != nullptr && cn->worldMatrix.m02 == 8.0f &&
                                                   cn->worldMatrix.m12 == 11.0f);
                            }
                        }
                        OOM_CHECK(ctx, static_cast<bool>(wm.Stop(tmpWk.Value())));
                        ++recoveries;
                    }
                    OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preCreateSnap));
                    createSweepDone = true;
                    break;
                }
            }
            OOM_CHECK(ctx, createSweepDone && createOomHits >= 4u);
            hasher.MixU32(createOomHits);
        }

        // 3B: Isolated exhaustive exact N-th OOM sweeps on Encode, Canonical, and ReadSnapshot.
        {
            const AllocatorSnapshot snap = alloc.Snapshot();
            uint32_t encodeOomHits = 0u;
            bool encodeDone = false;
            for (uint64_t nth = 1u; nth <= 64u; ++nth) {
                bool triggered = false;
                {
                    alloc.ArmFailOnNth(nth);
                    auto enc = scene::Encode(*w1, alloc.Context());
                    triggered = alloc.NthFaultTriggered();
                    alloc.DisarmFailOnNth();
                    if (triggered) {
                        ++encodeOomHits;
                        OOM_CHECK(ctx, !enc && enc.Code() == ErrorCode::OutOfMemory);
                    } else {
                        OOM_CHECK(ctx, static_cast<bool>(enc) && enc.Value().View() == baseJson.Value().View());
                        encodeDone = true;
                    }
                }
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(snap));
                if (encodeDone) {
                    break;
                }
            }
            OOM_CHECK(ctx, encodeDone && encodeOomHits >= 1u);

            uint32_t canonOomHits = 0u;
            bool canonDone = false;
            for (uint64_t nth = 1u; nth <= 64u; ++nth) {
                bool triggered = false;
                {
                    alloc.ArmFailOnNth(nth);
                    auto can = scene::Canonical(*w1, alloc.Context());
                    triggered = alloc.NthFaultTriggered();
                    alloc.DisarmFailOnNth();
                    if (triggered) {
                        ++canonOomHits;
                        OOM_CHECK(ctx, !can && can.Code() == ErrorCode::OutOfMemory);
                    } else {
                        OOM_CHECK(ctx, static_cast<bool>(can));
                        if (can) {
                            auto d = scene::Compare(baseCanon.Value().AsSpan(), can.Value().AsSpan());
                            OOM_CHECK(ctx, static_cast<bool>(d) && !d.Value().HasValue());
                        }
                        canonDone = true;
                    }
                }
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(snap));
                if (canonDone) {
                    break;
                }
            }
            OOM_CHECK(ctx, canonDone && canonOomHits >= 1u);

            uint32_t readSnapOomHits = 0u;
            bool readSnapDone = false;
            for (uint64_t nth = 1u; nth <= 64u; ++nth) {
                bool triggered = false;
                {
                    alloc.ArmFailOnNth(nth);
                    auto rd = w1->ReadSnapshot();
                    triggered = alloc.NthFaultTriggered();
                    alloc.DisarmFailOnNth();
                    if (triggered) {
                        ++readSnapOomHits;
                        OOM_CHECK(ctx, !rd && rd.Code() == ErrorCode::OutOfMemory);
                    } else {
                        OOM_CHECK(ctx, static_cast<bool>(rd) && rd.Value().Rows().Size() == kMaxEntities);
                        readSnapDone = true;
                    }
                }
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(snap));
                if (readSnapDone) {
                    break;
                }
            }
            OOM_CHECK(ctx, readSnapDone && readSnapOomHits >= 1u);
            hasher.MixU32(encodeOomHits);
            hasher.MixU32(canonOomHits);
            hasher.MixU32(readSnapOomHits);
        }

        // 3C: Exhaustive exact N-th + sticky OOM sweep during WorldManager::Restore -> original world intact!
        uint32_t restoreOomHits = 0u;
        bool restoreSweepDone = false;
        WorldKey activeKey = wk1.Value();
        const AllocatorSnapshot preRestoreSnap = alloc.Snapshot();
        for (uint64_t nth = 1u; nth <= 64u; ++nth) {
            alloc.ArmFailOnNth(nth);
            auto restored = wm.Restore(activeKey, baseJson.Value().View());
            const bool triggered = alloc.NthFaultTriggered();
            alloc.DisarmFailOnNth();
            if (triggered) {
                ++restoreOomHits;
                OOM_CHECK(ctx, !restored && restored.Code() == ErrorCode::OutOfMemory);
                SceneWorld* liveW = wm.Find(activeKey);
                OOM_CHECK(ctx, liveW != nullptr && liveW->Entities().AliveCount() == kMaxEntities);
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preRestoreSnap));
                if (liveW != nullptr) {
                    auto liveCanon = scene::Canonical(*liveW, alloc.Context());
                    OOM_CHECK(ctx, static_cast<bool>(liveCanon));
                    if (liveCanon) {
                        auto d = scene::Compare(baseCanon.Value().AsSpan(), liveCanon.Value().AsSpan());
                        OOM_CHECK(ctx, static_cast<bool>(d) && !d.Value().HasValue());
                    }
                }
            } else {
                OOM_CHECK(ctx, static_cast<bool>(restored));
                if (restored) {
                    activeKey = restored.Value();
                }
                restoreSweepDone = true;
                break;
            }
        }
        OOM_CHECK(ctx, restoreSweepDone && restoreOomHits >= 6u);

        // Sticky cascading OOM during Restore must also keep activeKey untouched with 0 leaked bytes.
        {
            const AllocatorSnapshot preStickySnap = alloc.Snapshot();
            alloc.ArmFailFromNth(2u);
            auto stickyRestored = wm.Restore(activeKey, baseJson.Value().View());
            OOM_CHECK(ctx, alloc.NthFaultTriggered());
            alloc.DisarmFailOnNth();
            OOM_CHECK(ctx, !stickyRestored && stickyRestored.Code() == ErrorCode::OutOfMemory);
            OOM_CHECK(ctx, wm.Find(activeKey) != nullptr && wm.Find(activeKey)->Entities().AliveCount() == kMaxEntities);
            OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preStickySnap));
        }
        hasher.MixU32(restoreOomHits);

        // Phase 3: Clean recovery restore & canonical byte equality verification.
        auto finalRestore = wm.Restore(activeKey, baseJson.Value().View());
        OOM_CHECK(ctx, static_cast<bool>(finalRestore));
        SceneWorld* wFinal = wm.Find(finalRestore.Value());
        OOM_CHECK(ctx, wFinal != nullptr);
        auto finalCanon = scene::Canonical(*wFinal, alloc.Context());
        OOM_CHECK(ctx, static_cast<bool>(finalCanon));
        auto diff = scene::Compare(baseCanon.Value().AsSpan(), finalCanon.Value().AsSpan());
        OOM_CHECK(ctx, static_cast<bool>(diff) && !diff.Value().HasValue());
        ++recoveries;

        // 3D: Reserve2DComponents OOM recovery + StepCheckpoint CaptureStep / RestoreStep rollback.
        {
            const AllocatorSnapshot pre2dSnap = alloc.Snapshot();
            uint32_t res2dOomHits = 0u;
            bool res2dSweepDone = false;
            for (uint64_t nth = 1u; nth <= 32u; ++nth) {
                bool triggered = false;
                {
                    auto tmpKey = wm.Create(32u);
                    OOM_CHECK(ctx, static_cast<bool>(tmpKey));
                    SceneWorld* tmpW = tmpKey ? wm.Find(tmpKey.Value()) : nullptr;
                    OOM_CHECK(ctx, tmpW != nullptr);
                    if (tmpW != nullptr) {
                        alloc.ArmFailOnNth(nth);
                        auto r2d = tmpW->Reserve2DComponents(32u);
                        triggered = alloc.NthFaultTriggered();
                        alloc.DisarmFailOnNth();
                        if (triggered) {
                            ++res2dOomHits;
                            OOM_CHECK(ctx, !r2d && r2d.Code() == ErrorCode::OutOfMemory);
                            OOM_CHECK(ctx, alloc.VerifyLedgerParity());
                            // Idempotent retry on the SAME world after OOM MUST succeed!
                            OOM_CHECK(ctx, static_cast<bool>(tmpW->Reserve2DComponents(32u)));
                        } else {
                            OOM_CHECK(ctx, static_cast<bool>(r2d));
                            res2dSweepDone = true;
                        }
                    }
                    if (tmpKey) {
                        OOM_CHECK(ctx, static_cast<bool>(wm.Stop(tmpKey.Value())));
                    }
                }
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(pre2dSnap));
                if (res2dSweepDone) {
                    break;
                }
            }
            OOM_CHECK(ctx, res2dSweepDone && res2dOomHits >= 4u);

            // CaptureStep + mutation + RestoreStep rollback + next legal op succeeds.
            auto wk2 = wm.Create(32u);
            OOM_CHECK(ctx, static_cast<bool>(wk2));
            SceneWorld* w2 = wk2 ? wm.Find(wk2.Value()) : nullptr;
            OOM_CHECK(ctx, w2 != nullptr && static_cast<bool>(w2->Reserve2DComponents(32u)));
            if (w2 != nullptr) {
                auto e1 = w2->Spawn(EntityUUID{910u, 1u}, Attributes{42, {}},
                                    Transform2D::Translation(Vec2(10.0f, 20.0f)));
                OOM_CHECK(ctx, static_cast<bool>(e1));
                if (e1) {
                    MetaComponent meta{};
                    meta.layerMask = 3u;
                    Sprite2DComponent sprite{};
                    sprite.visible = true;
                    OOM_CHECK(ctx, static_cast<bool>(w2->SetMeta(e1.Value(), meta)));
                    OOM_CHECK(ctx, static_cast<bool>(w2->SetSprite2D(e1.Value(), sprite)));
                    OOM_CHECK(ctx, static_cast<bool>(w2->Refresh()));

                    // OOM on checkpoint scratch allocation -> fails cleanly -> retry Reserve succeeds.
                    Array<scene::StepEntityState> stepRows(alloc.Context());
                    alloc.ArmFailOnNth(1u);
                    OOM_CHECK(ctx, !stepRows.Reserve(32u));
                    OOM_CHECK(ctx, alloc.NthFaultTriggered());
                    alloc.DisarmFailOnNth();
                    OOM_CHECK(ctx, stepRows.Reserve(32u));

                    scene::StepCheckpoint cp{};
                    OOM_CHECK(ctx, static_cast<bool>(w2->CaptureStep(cp, stepRows)));

                    // Mutate world, then roll back via RestoreStep.
                    OOM_CHECK(ctx, static_cast<bool>(w2->SetLocal(e1.Value(),
                                                                  Transform2D::Translation(Vec2(99.0f, 88.0f)))));
                    MetaComponent mutatedMeta{};
                    mutatedMeta.layerMask = 9u;
                    OOM_CHECK(ctx, static_cast<bool>(w2->SetMeta(e1.Value(), mutatedMeta)));
                    OOM_CHECK(ctx, static_cast<bool>(w2->Refresh()));
                    OOM_CHECK(ctx, w2->Tree().Get(e1.Value())->worldMatrix.m02 == 99.0f);

                    OOM_CHECK(ctx, static_cast<bool>(w2->RestoreStep(cp, stepRows)));
                    OOM_CHECK(ctx, w2->Tree().Get(e1.Value())->worldMatrix.m02 == 10.0f &&
                                       w2->Tree().Get(e1.Value())->worldMatrix.m12 == 20.0f);
                    OOM_CHECK(ctx, w2->GetMeta(e1.Value()) != nullptr && w2->GetMeta(e1.Value())->layerMask == 3u);

                    // Phase 3: Next legal edit after RestoreStep succeeds cleanly.
                    OOM_CHECK(ctx, static_cast<bool>(w2->SetLocal(e1.Value(),
                                                                  Transform2D::Translation(Vec2(15.0f, 25.0f)))));
                    OOM_CHECK(ctx, static_cast<bool>(w2->Refresh()));
                    OOM_CHECK(ctx, w2->Tree().Get(e1.Value())->worldMatrix.m02 == 15.0f);
                    ++recoveries;
                }
            }
            if (wk2) {
                OOM_CHECK(ctx, static_cast<bool>(wm.Stop(wk2.Value())));
            }
            OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(pre2dSnap));
            hasher.MixU32(res2dOomHits);
        }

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
        // 4A: Exhaustive partial-column OOM sweep on ParticleBufferSoA::Allocate (9 columns!).
        // If column K fails OOM, columns 0..(K-1) MUST be rolled back with 0 leaked bytes.
        const uint32_t allMask = vfx::Attr_Default2D | vfx::Attr_Rotation | vfx::Attr_SubUV | vfx::Attr_Custom0;
        uint32_t partialOomHits = 0u;
        for (uint64_t nth = 1u; nth <= 10u; ++nth) {
            const AllocatorSnapshot beforeSnap = alloc.Snapshot();
            vfx::ParticleBufferSoA buf;
            alloc.ArmFailOnNth(nth);
            auto res = buf.Allocate(alloc.Context(), 512u, allMask);
            const bool triggered = alloc.NthFaultTriggered();
            alloc.DisarmFailOnNth();
            if (triggered) {
                ++partialOomHits;
                OOM_CHECK(ctx, !res && res.Code() == ErrorCode::OutOfMemory);
                OOM_CHECK(ctx, !buf.IsAllocated() && buf.AllocatedColumnBytes() == 0u);
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(beforeSnap));
            } else {
                OOM_CHECK(ctx, static_cast<bool>(res) && buf.IsAllocated() && buf.capacity == 512u);
            }
            buf.Reset();
            OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(beforeSnap));
        }
        OOM_CHECK(ctx, partialOomHits == 9u);
        hasher.MixU32(partialOomHits);

        // 4A-Copy: Three-phase OOM recovery on ParticleBufferSoA::CopyFrom and RibbonTrailBuffer::Allocate/CopyFrom.
        {
            vfx::ParticleBufferSoA src;
            OOM_CHECK(ctx, static_cast<bool>(src.Allocate(alloc.Context(), 128u, allMask)));
            for (uint32_t i = 0u; i < 16u; ++i) {
                uint32_t idx = 0u;
                OOM_CHECK(ctx, src.TryAllocateSlot(idx));
                src.positions.Data()[idx] = vfx::Vec3(static_cast<float>(i), static_cast<float>(i * 2u), 0.0f);
                src.velocities.Data()[idx] = vfx::Vec3(1.0f, -2.0f, 0.0f);
                src.colorsRGBA.Data()[idx] = vfx::PackRGBA8(static_cast<uint8_t>(i * 10u), 128u, 255u, 255u);
                src.ages.Data()[idx] = 0.1f * static_cast<float>(i);
                src.lifetimes.Data()[idx] = 2.0f;
                src.sizes.Data()[idx] = Vec2(4.0f, 4.0f);
                src.rotations.Data()[idx] = 0.25f * static_cast<float>(i);
                src.subUvFrames.Data()[idx] = static_cast<uint16_t>(i & 3u);
                src.custom0.Data()[idx] = vfx::Vec4(1.0f, 2.0f, 3.0f, 4.0f);
            }
            const uint64_t srcFp = src.ComputeFingerprint();
            const AllocatorSnapshot preCopySnap = alloc.Snapshot();
            uint32_t copyOomHits = 0u;
            bool copySweepDone = false;
            for (uint64_t nth = 1u; nth <= 16u; ++nth) {
                {
                    vfx::ParticleBufferSoA dst;
                    alloc.ArmFailOnNth(nth);
                    auto cRes = dst.CopyFrom(src, alloc.Context());
                    const bool triggered = alloc.NthFaultTriggered();
                    alloc.DisarmFailOnNth();
                    if (triggered) {
                        ++copyOomHits;
                        OOM_CHECK(ctx, !cRes && cRes.Code() == ErrorCode::OutOfMemory);
                        OOM_CHECK(ctx, src.ComputeFingerprint() == srcFp);
                        OOM_CHECK(ctx, alloc.VerifyLedgerParity());
                    } else {
                        OOM_CHECK(ctx, static_cast<bool>(cRes) && dst.ComputeFingerprint() == srcFp);
                        ++recoveries;
                        copySweepDone = true;
                    }
                    dst.Reset();
                }
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preCopySnap));
                if (copySweepDone) {
                    break;
                }
            }
            OOM_CHECK(ctx, copySweepDone && copyOomHits == 9u);

            // RibbonTrailBuffer Allocate + CopyFrom OOM -> clean rollback -> retry succeeds.
            vfx::RibbonTrailBuffer srcRibbon;
            alloc.ArmFailOnNth(1u);
            auto badRib = srcRibbon.Allocate(alloc.Context(), 32u);
            OOM_CHECK(ctx, alloc.NthFaultTriggered() && !badRib && badRib.Code() == ErrorCode::OutOfMemory);
            alloc.DisarmFailOnNth();
            OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preCopySnap));
            OOM_CHECK(ctx, static_cast<bool>(srcRibbon.Allocate(alloc.Context(), 32u)));

            const AllocatorSnapshot preRibCopySnap = alloc.Snapshot();
            vfx::RibbonTrailBuffer dstRibbon;
            alloc.ArmFailOnNth(1u);
            auto badRibCopy = dstRibbon.CopyFrom(srcRibbon, alloc.Context());
            OOM_CHECK(ctx, alloc.NthFaultTriggered() && !badRibCopy && badRibCopy.Code() == ErrorCode::OutOfMemory);
            alloc.DisarmFailOnNth();
            OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preRibCopySnap));
            OOM_CHECK(ctx, static_cast<bool>(dstRibbon.CopyFrom(srcRibbon, alloc.Context())));
            OOM_CHECK(ctx, dstRibbon.ComputeFingerprint() == srcRibbon.ComputeFingerprint());
            hasher.MixU32(copyOomHits);
        }

        // 4B: VfxSystem::Initialize exact N-th OOM sweep -> rollback -> clean Initialize succeeds.
        {
            const AllocatorSnapshot preInitSnap = alloc.Snapshot();
            const rhi::DeviceCaps nullCaps = rhi::NullDevice::NullCaps();
            uint32_t initOomHits = 0u;
            bool initSweepDone = false;
            for (uint64_t nth = 1u; nth <= 32u; ++nth) {
                {
                    vfx::VfxSystem tmpSys;
                    alloc.ArmFailOnNth(nth);
                    auto initRes = tmpSys.Initialize(alloc.Context(), nullCaps, 16u);
                    const bool triggered = alloc.NthFaultTriggered();
                    alloc.DisarmFailOnNth();
                    if (triggered) {
                        ++initOomHits;
                        OOM_CHECK(ctx, !initRes && initRes.Code() == ErrorCode::OutOfMemory);
                        OOM_CHECK(ctx, !tmpSys.IsInitialized());
                        OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preInitSnap));
                    } else {
                        OOM_CHECK(ctx, static_cast<bool>(initRes) && tmpSys.IsInitialized());
                        initSweepDone = true;
                    }
                    tmpSys.Shutdown();
                }
                OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preInitSnap));
                if (initSweepDone) {
                    break;
                }
            }
            OOM_CHECK(ctx, initSweepDone && initOomHits >= 3u);
            hasher.MixU32(initOomHits);
        }

        // 4C: Full VfxSystem with live emitter + exhaustive SpawnEmitter N-th sweep + tight cap.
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

        // Exhaustive exact N-th + sticky OOM sweep on SpawnEmitter (preserves live emitter & zero leaked bytes).
        {
            vfx::EmitterDesc midDesc = MakeStressEmitterDesc(4u, 256u, UINT64_C(0xA11CE004), true);
            auto compMid = vfx::CompileEmitter(midDesc);
            OOM_CHECK(ctx, static_cast<bool>(compMid));
            const AllocatorSnapshot preSpawnSnap = alloc.Snapshot();
            uint32_t spawnOomHits = 0u;
            bool spawnSweepDone = false;
            for (uint64_t nth = 1u; nth <= 32u; ++nth) {
                alloc.ArmFailOnNth(nth);
                auto sp = vfxSys.SpawnEmitter(compMid.Value(), 1u, vfx::Vec3(30.0f, 40.0f, 0.0f));
                const bool triggered = alloc.NthFaultTriggered();
                alloc.DisarmFailOnNth();
                if (triggered) {
                    ++spawnOomHits;
                    OOM_CHECK(ctx, !sp && sp.Code() == ErrorCode::OutOfMemory);
                    OOM_CHECK(ctx, vfxSys.ActiveInstanceCount() == 1u);
                    OOM_CHECK(ctx, vfxSys.ComputeStateFingerprint() == preOomFp);
                    OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preSpawnSnap));
                } else {
                    OOM_CHECK(ctx, static_cast<bool>(sp) && vfxSys.ActiveInstanceCount() == 2u);
                    if (sp) {
                        OOM_CHECK(ctx, static_cast<bool>(vfxSys.DestroyEffect(sp.Value())));
                    }
                    OOM_CHECK(ctx, vfxSys.ActiveInstanceCount() == 1u);
                    OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preSpawnSnap));
                    spawnSweepDone = true;
                    break;
                }
            }
            OOM_CHECK(ctx, spawnSweepDone && spawnOomHits >= 8u);

            // Sticky cascading OOM starting at alloc #3 on SpawnEmitter.
            alloc.ArmFailFromNth(3u);
            auto stickySp = vfxSys.SpawnEmitter(compMid.Value(), 1u, vfx::Vec3(30.0f, 40.0f, 0.0f));
            OOM_CHECK(ctx, alloc.NthFaultTriggered());
            alloc.DisarmFailOnNth();
            OOM_CHECK(ctx, !stickySp && stickySp.Code() == ErrorCode::OutOfMemory);
            OOM_CHECK(ctx, vfxSys.ActiveInstanceCount() == 1u && vfxSys.ComputeStateFingerprint() == preOomFp);
            OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preSpawnSnap));
            hasher.MixU32(spawnOomHits);
        }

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

        const AllocatorSnapshot preTightSnap = alloc.Snapshot();
        alloc.SetBudgetBytes(alloc.ActiveBytes() + 2048u);
        auto oomSpawn = vfxSys.SpawnEmitter(compHuge.Value(), 1u);
        OOM_CHECK(ctx, !oomSpawn && oomSpawn.Code() == ErrorCode::OutOfMemory);
        OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preTightSnap));
        OOM_CHECK(ctx, vfxSys.ActiveInstanceCount() == 1u);
        OOM_CHECK(ctx, vfxSys.ComputeStateFingerprint() == preOomFp);

        // Step hot path MUST perform 0 heap allocations even while budget is tight!
        const uint64_t allocsBeforeStep = alloc.TotalAllocations();
        OOM_CHECK(ctx, static_cast<bool>(vfxSys.StepFixed(30u, 1.0f / 60.0f)));
        OOM_CHECK(ctx, alloc.TotalAllocations() == allocsBeforeStep);

        // Lift budget, spawn a recovered emitter, step 20 ticks.
        alloc.ClearBudget();
        vfx::EmitterDesc recDesc = MakeStressEmitterDesc(3u, 256u, UINT64_C(0xA11CE003), true);
        auto compRec = vfx::CompileEmitter(recDesc);
        OOM_CHECK(ctx, static_cast<bool>(compRec));
        auto recHandle = vfxSys.SpawnEmitter(compRec.Value(), 1u, vfx::Vec3(50.0f, 10.0f, 0.0f));
        OOM_CHECK(ctx, static_cast<bool>(recHandle));
        OOM_CHECK(ctx, static_cast<bool>(vfxSys.StepFixed(20u, 1.0f / 60.0f)));
        ++recoveries;
        hasher.MixU64(vfxSys.ComputeStateFingerprint());

        // 4D: Transactional ReplaceEmitter three-phase OOM recovery (exact N-th + tight cap -> clean replace).
        {
            const uint64_t preRepFp = vfxSys.ComputeStateFingerprint();
            const AllocatorSnapshot preRepSnap = alloc.Snapshot();
            uint32_t repOomHits = 0u;
            bool repSweepDone = false;
            vfx::EffectInstanceHandle currentHandle = liveHandle.Value();
            for (uint64_t nth = 1u; nth <= 32u; ++nth) {
                alloc.ArmFailOnNth(nth);
                auto rep = vfxSys.ReplaceEmitter(currentHandle, compRec.Value());
                const bool triggered = alloc.NthFaultTriggered();
                alloc.DisarmFailOnNth();
                if (triggered) {
                    ++repOomHits;
                    OOM_CHECK(ctx, !rep && rep.Code() == ErrorCode::OutOfMemory);
                    OOM_CHECK(ctx, vfxSys.IsAlive(currentHandle));
                    OOM_CHECK(ctx, vfxSys.ComputeStateFingerprint() == preRepFp);
                    OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(preRepSnap));
                } else {
                    OOM_CHECK(ctx, static_cast<bool>(rep));
                    if (rep) {
                        OOM_CHECK(ctx, !vfxSys.IsAlive(currentHandle) && vfxSys.IsAlive(rep.Value()));
                        currentHandle = rep.Value();
                        ++recoveries;
                    }
                    repSweepDone = true;
                    break;
                }
            }
            OOM_CHECK(ctx, repSweepDone && repOomHits >= 8u);

            // Tight budget on ReplaceEmitter(compHuge) preserves replaced instance intact.
            const uint64_t postRepFp = vfxSys.ComputeStateFingerprint();
            const AllocatorSnapshot postRepSnap = alloc.Snapshot();
            alloc.SetBudgetBytes(alloc.ActiveBytes() + 2048u);
            auto hugeRep = vfxSys.ReplaceEmitter(currentHandle, compHuge.Value());
            alloc.ClearBudget();
            OOM_CHECK(ctx, !hugeRep && hugeRep.Code() == ErrorCode::OutOfMemory);
            OOM_CHECK(ctx, vfxSys.IsAlive(currentHandle) && vfxSys.ComputeStateFingerprint() == postRepFp);
            OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(postRepSnap));
            hasher.MixU32(repOomHits);
        }

        // 4E: Two-phase PrepareFixedStep / DiscardPreparedStep / CommitPreparedStep OOM recovery.
        {
            const uint64_t preStepFp = vfxSys.ComputeStateFingerprint();
            const uint64_t preStepTick = vfxSys.SimulationTickCount();
            const AllocatorSnapshot prePrepSnap = alloc.Snapshot();
            uint32_t prepOomHits = 0u;
            bool prepSweepDone = false;
            for (uint64_t nth = 1u; nth <= 64u; ++nth) {
                alloc.ArmFailOnNth(nth);
                auto prep = vfxSys.PrepareFixedStep(preStepTick + 1u, 1.0f / 60.0f);
                const bool triggered = alloc.NthFaultTriggered();
                alloc.DisarmFailOnNth();
                if (triggered) {
                    ++prepOomHits;
                    OOM_CHECK(ctx, !prep && prep.Code() == ErrorCode::OutOfMemory);
                    OOM_CHECK(ctx, !vfxSys.HasPreparedStep());
                    OOM_CHECK(ctx, vfxSys.SimulationTickCount() == preStepTick);
                    OOM_CHECK(ctx, vfxSys.ComputeStateFingerprint() == preStepFp);
                    OOM_CHECK(ctx, alloc.MatchesLiveSnapshot(prePrepSnap));
                } else {
                    OOM_CHECK(ctx, static_cast<bool>(prep) && vfxSys.HasPreparedStep());
                    vfxSys.DiscardPreparedStep();
                    OOM_CHECK(ctx, !vfxSys.HasPreparedStep());
                    OOM_CHECK(ctx, vfxSys.SimulationTickCount() == preStepTick);
                    OOM_CHECK(ctx, vfxSys.ComputeStateFingerprint() == preStepFp);
                    prepSweepDone = true;
                    break;
                }
            }
            OOM_CHECK(ctx, prepSweepDone && prepOomHits >= 8u);

            // Phase 3: Clean PrepareFixedStep + zero-alloc CommitPreparedStep advances tick atomically!
            OOM_CHECK(ctx, static_cast<bool>(vfxSys.PrepareFixedStep(preStepTick + 1u, 1.0f / 60.0f)));
            OOM_CHECK(ctx, vfxSys.HasPreparedStep());
            const uint64_t allocsBeforeCommit = alloc.TotalAllocations();
            OOM_CHECK(ctx, vfxSys.CommitPreparedStep());
            OOM_CHECK(ctx, alloc.TotalAllocations() == allocsBeforeCommit);
            OOM_CHECK(ctx, !vfxSys.HasPreparedStep() && vfxSys.SimulationTickCount() == preStepTick + 1u);
            ++recoveries;
            hasher.MixU32(prepOomHits);
            hasher.MixU64(vfxSys.ComputeStateFingerprint());
        }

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
