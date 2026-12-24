// N02 Windows x64 MSVC Native Core & Sanitizer Probe (ADR-0024 / ADR-0012 Zero-STL).
// Covers 5 dimensions across Foundation, Memory, Handle, Scene, and VFX:
//   1. Normal   - clean functional paths with deterministic hash and zero leaks
//   2. Boundary - capacity limits, generation wrap quarantine, size/alignment extremes
//   3. Failure  - deterministic negative checks + live crashing/failing sanitizer probes
//   4. Recovery - post-OOM / post-rollback clean allocation, reset, and resumed execution
//   5. Real Perf - high-resolution QPC native x64 execution timing with 0 leaks

#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <new>
#include <type_traits>
#include <utility>

#include "foundation.hpp"
#include "world/world.hpp"
#include "backends/null/null_device.hpp"
#include "vfx_system.hpp"
#include "vfx_cpu_runtime.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace {

using namespace nova;
using namespace nova::vfx;

static_assert(sizeof(EntityHandle) == 8u);
static_assert(std::is_trivially_copyable_v<EntityHandle>);
static_assert(std::is_nothrow_move_constructible_v<Array<uint32_t>>);
static_assert(std::is_nothrow_destructible_v<HeapAllocator>);

#if defined(_MSC_VER)
#define NOVA_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define NOVA_NOINLINE __attribute__((noinline))
#else
#define NOVA_NOINLINE
#endif

struct HashStream {
    uint64_t state = kFnvOffsetBasis64;

    void FeedU8(uint8_t value) noexcept {
        state ^= static_cast<uint64_t>(value);
        state *= kFnvPrime64;
    }

    void FeedU32(uint32_t value) noexcept {
        for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
            FeedU8(static_cast<uint8_t>((value >> shift) & 0xFFu));
        }
    }

    void FeedU64(uint64_t value) noexcept {
        for (uint32_t shift = 0u; shift < 64u; shift += 8u) {
            FeedU8(static_cast<uint8_t>((value >> shift) & 0xFFu));
        }
    }

    void FeedBool(bool value) noexcept { FeedU8(value ? 1u : 0u); }
};

struct DimReport {
    uint64_t checks = 0u;
    uint64_t failures = 0u;
    HashStream hash{};

    void Check(bool condition, const char* expr, int line) noexcept {
        ++checks;
        hash.FeedBool(condition);
        if (!condition) {
            ++failures;
            if (failures <= 20u) {
                fprintf(stderr, "FAIL line=%d expr=%s\n", line, expr);
            }
        }
    }
};

#define PROBE_CHECK(rep, cond) (rep).Check(static_cast<bool>(cond), #cond, __LINE__)

class FaultInjectAllocator final : public IAllocator {
public:
    explicit FaultInjectAllocator(HeapAllocator& backing) noexcept
        : m_backing(backing), m_instanceId(NextAllocatorInstanceId()) {}
    ~FaultInjectAllocator() override = default;

    FaultInjectAllocator(const FaultInjectAllocator&) = delete;
    FaultInjectAllocator& operator=(const FaultInjectAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_failAll) {
            ++m_injectedOom;
            return nullptr;
        }
        if (m_budget > 0u) {
            --m_budget;
            return m_backing.Allocate(sizeBytes, alignment);
        }
        if (m_useBudget) {
            ++m_injectedOom;
            return nullptr;
        }
        return m_backing.Allocate(sizeBytes, alignment);
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_backing.Deallocate(ptr, sizeBytes, alignment);
    }

    void SetFailAll(bool failAll) noexcept { m_failAll = failAll; }
    void SetBudget(uint32_t budget) noexcept {
        m_useBudget = true;
        m_budget = budget;
    }
    void ClearFaults() noexcept {
        m_failAll = false;
        m_useBudget = false;
        m_budget = 0u;
    }
    [[nodiscard]] uint64_t InjectedOomCount() const noexcept { return m_injectedOom; }

private:
    HeapAllocator& m_backing;
    uint64_t m_instanceId = 0u;
    bool m_failAll = false;
    bool m_useBudget = false;
    uint32_t m_budget = 0u;
    uint64_t m_injectedOom = 0u;
};

struct HandlePayload {
    uint32_t id = 0u;
    int32_t value = 0;
};

[[nodiscard]] double NowMicroseconds() noexcept {
#if defined(_WIN32)
    LARGE_INTEGER freq{};
    LARGE_INTEGER counter{};
    if (!QueryPerformanceFrequency(&freq) || !QueryPerformanceCounter(&counter) || freq.QuadPart <= 0) {
        return 0.0;
    }
    return (static_cast<double>(counter.QuadPart) * 1000000.0) / static_cast<double>(freq.QuadPart);
#else
    return 0.0;
#endif
}

[[nodiscard]] double ElapsedMicroseconds(double startUs) noexcept {
    const double delta = NowMicroseconds() - startUs;
    return (isfinite(delta) && delta >= 0.0) ? delta : 0.0;
}

[[nodiscard]] EmitterDesc MakeValidEmitter(uint64_t emitterId, uint64_t seed) noexcept {
    EmitterDesc desc{};
    desc.emitterId = emitterId;
    desc.simulation.maxParticles = 64u;
    desc.simulation.localSpace = false;
    desc.simulation.simMode = SimMode::CpuOnly;
    desc.simulation.dimensionMode = 2u;
    desc.simulation.seed = seed;
    desc.simulation.streamId = 3u;
    desc.attributeMask = Attr_Default2D;
    desc.spawnRate = 120.0f;
    desc.bursts[0] = BurstEntry{0.0f, 6u, 1u, 0.0f};
    desc.burstCount = 1u;
    desc.lifetimeMin = 0.25f;
    desc.lifetimeMax = 0.50f;
    desc.initShape.kind = InitShapeKind::Circle;
    desc.initShape.radius = 8.0f;
    desc.velocityMin = Vec3(-12.0f, -24.0f, 0.0f);
    desc.velocityMax = Vec3(12.0f, -6.0f, 0.0f);
    desc.initialSizeMin = Vec2(4.0f, 4.0f);
    desc.initialSizeMax = Vec2(8.0f, 8.0f);
    desc.gravity = Vec3(0.0f, 98.0f, 0.0f);
    desc.drag = 0.25f;
    desc.outputs[0] = OutputConfig{};
    desc.outputs[0].type = OutputType::CanvasQuad;
    desc.outputs[0].canvasTarget = CanvasTarget::WorldCanvas;
    desc.outputCount = 1u;
    return desc;
}

[[nodiscard]] rhi::DeviceCaps MakeCpuCaps() noexcept {
    rhi::DeviceCaps caps{};
    caps.backend = rhi::BackendType::Null;
    caps.tier = rhi::DeviceTier::Tier0;
    caps.features = rhi::Feature::None;
    return caps;
}

// ---- Dimension 1: Normal ----
void RunNormalDimension(DimReport& rep, HeapAllocator& heap) noexcept {
    {
        // Foundation containers + SlabAllocator + LinearArena + MemoryAccounting
        AllocatorContext ctx = heap.Context();
        Array<uint32_t> values(ctx);
        PROBE_CHECK(rep, values.Reserve(32u));
        for (uint32_t i = 0u; i < 32u; ++i) {
            PROBE_CHECK(rep, values.TryPushBack(i * 7u + 3u));
        }
        rep.hash.FeedU32(static_cast<uint32_t>(values.Size()));

        using U64Map = FlatHashMap<uint64_t, uint32_t>;
        U64Map map(ctx);
        for (uint32_t i = 0u; i < 24u; ++i) {
            PROBE_CHECK(rep, map.TryInsert(static_cast<uint64_t>(i + 100u), i * 11u) == U64Map::MapStatus::Ok);
        }
        const uint32_t* found = map.Find(UINT64_C(112));
        PROBE_CHECK(rep, found != nullptr && *found == 132u);
        rep.hash.FeedU32(found != nullptr ? *found : 0u);

        String text(ctx);
        PROBE_CHECK(rep, text.TryAssign(StringView("nova-win64-native")));
        PROBE_CHECK(rep, text.TryAppend(StringView("-ok")));
        PROBE_CHECK(rep, text.Size() == 20u);

        SlabAllocator slab(ctx);
        void* p16 = slab.Allocate(16u);
        void* p128 = slab.Allocate(120u);
        PROBE_CHECK(rep, p16 != nullptr && p128 != nullptr && slab.ActiveCount() == 2u);
        memset(p16, 0x3Cu, 16u);
        memset(p128, 0x5Au, 120u);
        PROBE_CHECK(rep, slab.Deallocate(p16, 16u));
        PROBE_CHECK(rep, slab.Deallocate(p128, 120u));
        PROBE_CHECK(rep, slab.ActiveCount() == 0u && slab.ActiveBytes() == 0u);

        MemoryAccounting ledger;
        const MemoryDomainId rootDom = ledger.CreateDomain("native_root");
        const MemoryDomainId vfxDom = ledger.CreateDomain("native_vfx", rootDom);
        PROBE_CHECK(rep, rootDom != kInvalidMemoryDomain && vfxDom != kInvalidMemoryDomain);
        TrackedMemorySession session(ledger, ctx);
        void* tracked = session.Allocate(vfxDom, 256u, 16u, UINT64_C(1000));
        PROBE_CHECK(rep, tracked != nullptr);
        TrackedMemorySnapshot snap{};
        session.CopySnapshot(snap);
        PROBE_CHECK(rep, snap.global.activeBytes == 256u && snap.DomainTrusted(vfxDom));
        PROBE_CHECK(rep, session.Release(vfxDom, tracked, 256u, 16u, UINT64_C(2000)) == TrackedRelease::Released);
        session.CopySnapshot(snap);
        PROBE_CHECK(rep, snap.global.activeBytes == 0u && snap.trust.GlobalTrusted());

        // Handle pool normal lifecycle
        PagedPool<HandlePayload> pool(ctx);
        PagedPool<HandlePayload>::Ticket t0{};
        PagedPool<HandlePayload>::Ticket t1{};
        HandlePayload* obj0 = pool.AcquireWith(t0, HandlePayload{1u, 42});
        HandlePayload* obj1 = pool.AcquireWith(t1, HandlePayload{2u, 99});
        PROBE_CHECK(rep, obj0 != nullptr && obj1 != nullptr && t0.IsValid() && t1.IsValid());
        PROBE_CHECK(rep, pool.Resolve(t0) == obj0 && pool.Resolve(t1)->value == 99);
        PROBE_CHECK(rep, pool.Release(t0) && pool.Release(t1) && pool.LiveCount() == 0u);

        // SceneWorld normal lifecycle
        const WorldKey worldKey = PackWorld(1u, 1u);
        SceneWorld world(worldKey, ctx, 64u);
        PROBE_CHECK(rep, world.Initialize().IsOk());
        const EntityUUID idRoot{UINT64_C(1), UINT64_C(10)};
        const EntityUUID idChild{UINT64_C(1), UINT64_C(11)};
        const auto rootH = world.Spawn(idRoot, Attributes{100, {}}, Transform2D{});
        const auto childH = world.Spawn(idChild, Attributes{200, idRoot}, Transform2D{});
        PROBE_CHECK(rep, rootH.IsOk() && childH.IsOk());
        PROBE_CHECK(rep, world.SetParent(childH.Value(), rootH.Value()).IsOk());
        PROBE_CHECK(rep, world.Refresh().IsOk());
        const auto snapshot = world.ReadSnapshot();
        PROBE_CHECK(rep, snapshot.IsOk() && snapshot.Value().Rows().Size() == 2u);
        rep.hash.FeedU32(static_cast<uint32_t>(snapshot.Value().Rows().Size()));

        // VFX normal simulation + deterministic fingerprint
        VfxSystem vfx;
        PROBE_CHECK(rep, vfx.Initialize(ctx, MakeCpuCaps(), 16u).IsOk());
        vfx.SetActiveWorld(worldKey, false);
        const auto compiled = CompileEmitter(MakeValidEmitter(101u, UINT64_C(0x123456789ABCDEF0)));
        PROBE_CHECK(rep, compiled.IsOk());
        const auto fxHandle = vfx.SpawnEmitter(compiled.Value(), worldKey, Vec3(10.0f, 20.0f, 0.0f));
        PROBE_CHECK(rep, fxHandle.IsOk() && vfx.IsAlive(fxHandle.Value()));
        PROBE_CHECK(rep, vfx.StepFixed(8u, 1.0f / 60.0f).IsOk());
        const ParticleBufferSoA* buf = vfx.TryGetParticleBuffer(fxHandle.Value(), 0u);
        PROBE_CHECK(rep, buf != nullptr && buf->aliveCount > 0u);
        const uint64_t vfxFp = vfx.ComputeStateFingerprint(UINT64_C(0xA11CE));
        PROBE_CHECK(rep, vfxFp != 0u);
        rep.hash.FeedU64(vfxFp);
        PROBE_CHECK(rep, vfx.DestroyEffect(fxHandle.Value()).IsOk());
        vfx.Shutdown();
    }
    PROBE_CHECK(rep, heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
}

// ---- Dimension 2: Boundary ----
void RunBoundaryDimension(DimReport& rep, HeapAllocator& heap) noexcept {
    {
        AllocatorContext ctx = heap.Context();

        // PagedPool generation exhaustion -> permanent slot quarantine (no wraparound)
        PagedPool<HandlePayload, 3u> smallGenPool(ctx);
        PagedPool<HandlePayload, 3u>::Ticket firstSlot{};
        for (uint32_t g = 1u; g <= 3u; ++g) {
            PagedPool<HandlePayload, 3u>::Ticket tk{};
            HandlePayload* p = smallGenPool.AcquireWith(tk, HandlePayload{g, static_cast<int32_t>(g * 10u)});
            PROBE_CHECK(rep, p != nullptr && tk.index == 0u && tk.generation == g);
            if (g == 1u) {
                firstSlot = tk;
            }
            PROBE_CHECK(rep, smallGenPool.Release(tk));
        }
        PROBE_CHECK(rep, smallGenPool.QuarantinedSlotCount() == 1u);
        PagedPool<HandlePayload, 3u>::Ticket nextTk{};
        HandlePayload* nextObj = smallGenPool.Acquire(nextTk);
        PROBE_CHECK(rep, nextObj != nullptr && nextTk.index == 1u && nextTk.generation == 1u);
        PROBE_CHECK(rep, smallGenPool.Resolve(firstSlot) == nullptr);
        PROBE_CHECK(rep, smallGenPool.Release(nextTk));
        rep.hash.FeedU32(static_cast<uint32_t>(smallGenPool.QuarantinedSlotCount()));

        // EntityHandle bit-packing boundaries
        PROBE_CHECK(rep, !EntityHandle::Pack(0u, 0u, 1u).IsValid());
        PROBE_CHECK(rep, !EntityHandle::Pack(0u, EntityHandle::kMaxGeneration + 1u, 1u).IsValid());
        PROBE_CHECK(rep, !EntityHandle::Pack(0u, 1u, 0u).IsValid());
        const EntityHandle maxH = EntityHandle::Pack(EntityHandle::kMaxIndex, EntityHandle::kMaxGeneration, 0xFFu);
        PROBE_CHECK(rep, maxH.IsValid() && maxH.Index() == EntityHandle::kMaxIndex &&
                             maxH.Generation() == EntityHandle::kMaxGeneration && maxH.TypeTag() == 0xFFu);

        // SlabAllocator boundary sizes
        SlabAllocator slab(ctx);
        PROBE_CHECK(rep, slab.Allocate(0u) == nullptr);
        PROBE_CHECK(rep, slab.Allocate(SlabAllocator::kMaxClassBytes + 1u) == nullptr);
        void* pMin = slab.Allocate(1u);
        void* pMax = slab.Allocate(SlabAllocator::kMaxClassBytes);
        PROBE_CHECK(rep, pMin != nullptr && pMax != nullptr);
        PROBE_CHECK(rep, slab.Deallocate(pMin, 1u) && slab.Deallocate(pMax, SlabAllocator::kMaxClassBytes));
        PROBE_CHECK(rep, slab.ActiveCount() == 0u);

        // HeapAllocator alignment & overflow boundaries
        const uint64_t failBefore = heap.FailureCount();
        PROBE_CHECK(rep, ctx.AllocateRaw(16u, 0u) == nullptr);
        PROBE_CHECK(rep, ctx.AllocateRaw(16u, 3u) == nullptr);
        PROBE_CHECK(rep, ctx.AllocateRaw(SIZE_MAX, 16u) == nullptr);
        PROBE_CHECK(rep, heap.FailureCount() == failBefore + 3u);

        // SceneWorld capacity boundary
        SceneWorld tinyWorld(PackWorld(2u, 1u), ctx, 4u);
        PROBE_CHECK(rep, tinyWorld.Initialize().IsOk());
        for (uint32_t i = 0u; i < 4u; ++i) {
            PROBE_CHECK(rep, tinyWorld.Spawn(EntityUUID{UINT64_C(2), static_cast<uint64_t>(i + 1u)}).IsOk());
        }
        const auto overflowSpawn = tinyWorld.Spawn(EntityUUID{UINT64_C(2), UINT64_C(99)});
        PROBE_CHECK(rep, !overflowSpawn.IsOk() && tinyWorld.Entities().AliveCount() == 4u);

        // VFX boundary: zero-step no-op, redraw-only no-op, bounded death event cap (65th dropped)
        VfxSystem vfx;
        PROBE_CHECK(rep, vfx.Initialize(ctx, MakeCpuCaps(), 4u).IsOk());
        const WorldKey vfxWorld = PackWorld(2u, 1u);
        vfx.SetActiveWorld(vfxWorld, false);
        const auto compiled = CompileEmitter(MakeValidEmitter(202u, UINT64_C(0xBEEF)));
        PROBE_CHECK(rep, compiled.IsOk());
        const auto h = vfx.SpawnEmitter(compiled.Value(), vfxWorld);
        PROBE_CHECK(rep, h.IsOk());
        const uint64_t fpBefore = vfx.ComputeStateFingerprint();
        PROBE_CHECK(rep, vfx.StepFixed(0u, 1.0f / 60.0f).IsOk());
        PROBE_CHECK(rep, vfx.ComputeStateFingerprint() == fpBefore);
        uint32_t staged = 0u;
        uint32_t dropped = 0u;
        VfxCpuEffectInstance::TestBoundedDeathQueueCap(70u, staged, dropped);
        PROBE_CHECK(rep, staged == kNef1MaxParentEventsPerStep && dropped == 6u);
        rep.hash.FeedU32(staged);
        rep.hash.FeedU32(dropped);
        vfx.Shutdown();
    }
    PROBE_CHECK(rep, heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
}

// ---- Dimension 3: Failure (non-crashing deterministic negative checks) ----
void RunFailureDimension(DimReport& rep, HeapAllocator& heap) noexcept {
    {
        AllocatorContext ctx = heap.Context();

        // Cross-context and wrong-size/wrong-alignment deallocation rejection
        HeapAllocator otherHeap;
        void* blk = ctx.AllocateRaw(64u, 16u);
        PROBE_CHECK(rep, blk != nullptr);
        const uint64_t invalidBefore = heap.InvalidDeallocationCount();
        PROBE_CHECK(rep, !otherHeap.Deallocate(blk, 64u, 16u));
        PROBE_CHECK(rep, otherHeap.CrossContextDeallocationCount() == 1u);
        PROBE_CHECK(rep, !ctx.DeallocateRaw(blk, 32u, 16u));
        PROBE_CHECK(rep, !ctx.DeallocateRaw(blk, 64u, 32u));
        PROBE_CHECK(rep, heap.InvalidDeallocationCount() >= invalidBefore + 2u);
        PROBE_CHECK(rep, heap.ActiveCount() == 1u);
        PROBE_CHECK(rep, ctx.DeallocateRaw(blk, 64u, 16u));
        PROBE_CHECK(rep, heap.ActiveCount() == 0u);

        // TrackedMemorySession deterministic rejection of invalid domain / null / bad alignment
        MemoryAccounting failLedger;
        const MemoryDomainId validDom = failLedger.CreateDomain("fail_dom");
        PROBE_CHECK(rep, validDom != kInvalidMemoryDomain);
        TrackedMemorySession failSession(failLedger, ctx);
        PROBE_CHECK(rep, failSession.Allocate(kInvalidMemoryDomain, 64u, 16u, UINT64_C(10)) == nullptr);
        PROBE_CHECK(rep, failSession.Allocate(validDom, 64u, 3u, UINT64_C(20)) == nullptr);
        PROBE_CHECK(rep, failSession.Release(validDom, nullptr, 64u, 16u, UINT64_C(30)) == TrackedRelease::Rejected);
        PROBE_CHECK(rep, failSession.Release(kInvalidMemoryDomain, nullptr, 64u, 16u, UINT64_C(40)) ==
                             TrackedRelease::Rejected);
        TrackedMemorySnapshot failSnap{};
        failSession.CopySnapshot(failSnap);
        PROBE_CHECK(rep, failSnap.global.activeBytes == 0u && failSnap.trust.GlobalTrusted());

        // SlabAllocator wrong-size & double-free rejection
        SlabAllocator slab(ctx);
        void* sPtr = slab.Allocate(32u);
        PROBE_CHECK(rep, sPtr != nullptr);
        PROBE_CHECK(rep, !slab.Deallocate(sPtr, 64u));
        PROBE_CHECK(rep, slab.Deallocate(sPtr, 32u));
        PROBE_CHECK(rep, !slab.Deallocate(sPtr, 32u));
        PROBE_CHECK(rep, slab.ActiveCount() == 0u);

        // Stale & cross-pool handle rejection
        PagedPool<HandlePayload> poolA(ctx);
        PagedPool<HandlePayload> poolB(ctx);
        PagedPool<HandlePayload>::Ticket tkA{};
        HandlePayload* pA = poolA.AcquireWith(tkA, HandlePayload{7u, 77});
        PROBE_CHECK(rep, pA != nullptr);
        PROBE_CHECK(rep, poolB.Resolve(tkA) == nullptr && !poolB.Release(tkA));
        PROBE_CHECK(rep, poolA.Release(tkA));
        PROBE_CHECK(rep, poolA.Resolve(tkA) == nullptr && !poolA.Release(tkA));

        // Stale EntityHandle, invalid parent cycles & cross-world rejection
        const WorldKey keyA = PackWorld(3u, 1u);
        const WorldKey keyB = PackWorld(4u, 1u);
        SceneWorld worldA(keyA, ctx, 16u);
        SceneWorld worldB(keyB, ctx, 16u);
        PROBE_CHECK(rep, worldA.Initialize().IsOk() && worldB.Initialize().IsOk());
        const auto ent = worldA.Spawn(EntityUUID{UINT64_C(3), UINT64_C(1)}, Attributes{55, {}});
        const auto entChild = worldA.Spawn(EntityUUID{UINT64_C(3), UINT64_C(2)}, Attributes{66, {}});
        PROBE_CHECK(rep, ent.IsOk() && entChild.IsOk());
        PROBE_CHECK(rep, !worldA.SetParent(ent.Value(), ent.Value()).IsOk());
        PROBE_CHECK(rep, worldA.SetParent(entChild.Value(), ent.Value()).IsOk());
        PROBE_CHECK(rep, !worldA.SetParent(ent.Value(), entChild.Value()).IsOk());
        PROBE_CHECK(rep, !worldB.Destroy(EntityRef{keyA, ent.Value()}).IsOk());
        PROBE_CHECK(rep, worldA.Destroy(EntityRef{keyA, ent.Value()}).IsOk());
        PROBE_CHECK(rep, worldA.Commit().IsOk());
        PROBE_CHECK(rep, !worldA.Entities().IsAlive(ent.Value()) && worldA.Data(ent.Value()) == nullptr);
        PROBE_CHECK(rep, !worldA.Entities().IsAlive(entChild.Value()));

        // Invalid VFX EmitterDesc rejection (zero/negative/NaN lifetime, zero maxParticles)
        EmitterDesc badMax = MakeValidEmitter(301u, 1u);
        badMax.simulation.maxParticles = 0u;
        PROBE_CHECK(rep, !CompileEmitter(badMax).IsOk());
        EmitterDesc badLife = MakeValidEmitter(302u, 2u);
        badLife.lifetimeMin = 2.0f;
        badLife.lifetimeMax = 1.0f;
        PROBE_CHECK(rep, !CompileEmitter(badLife).IsOk());
        EmitterDesc badNan = MakeValidEmitter(303u, 3u);
        badNan.spawnRate = NAN;
        PROBE_CHECK(rep, !CompileEmitter(badNan).IsOk());

        // Forged VFX handle rejection
        VfxSystem vfx;
        PROBE_CHECK(rep, vfx.Initialize(ctx, MakeCpuCaps(), 8u).IsOk());
        const EffectInstanceHandle forged{0u, 999u};
        PROBE_CHECK(rep, !vfx.IsAlive(forged) && !vfx.DestroyEffect(forged).IsOk());
        vfx.Shutdown();
    }
    PROBE_CHECK(rep, heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
}

// ---- Dimension 4: Recovery (post-failure clean alloc/reset/resumed execution) ----
void RunRecoveryDimension(DimReport& rep, HeapAllocator& heap) noexcept {
    {
        FaultInjectAllocator faultAlloc(heap);
        AllocatorContext fctx = faultAlloc.Context();

        // 4A. Container OOM injection + exact budget exhaustion -> preserve content -> lift fault -> resume growth
        Array<uint32_t> arr(fctx);
        PROBE_CHECK(rep, arr.Reserve(4u));
        for (uint32_t i = 0u; i < 4u; ++i) {
            PROBE_CHECK(rep, arr.TryPushBack(i + 10u));
        }
        const uint64_t oomBefore = faultAlloc.InjectedOomCount();
        faultAlloc.SetFailAll(true);
        PROBE_CHECK(rep, !arr.Reserve(32u));
        PROBE_CHECK(rep, faultAlloc.InjectedOomCount() == oomBefore + 1u);
        PROBE_CHECK(rep, arr.Size() == 4u && arr[0] == 10u && arr[3] == 13u);
        faultAlloc.ClearFaults();
        faultAlloc.SetBudget(1u);
        void* b0 = fctx.AllocateRaw(64u, 16u);
        void* b1 = fctx.AllocateRaw(64u, 16u);
        PROBE_CHECK(rep, b0 != nullptr && b1 == nullptr && faultAlloc.InjectedOomCount() == oomBefore + 2u);
        PROBE_CHECK(rep, fctx.DeallocateRaw(b0, 64u, 16u));
        faultAlloc.ClearFaults();
        PROBE_CHECK(rep, arr.Reserve(32u));
        for (uint32_t i = 4u; i < 16u; ++i) {
            PROBE_CHECK(rep, arr.TryPushBack(i + 10u));
        }
        PROBE_CHECK(rep, arr.Size() == 16u && arr[15] == 25u);

        // 4B. SceneWorld pending command rollback/discard -> clean recovery & subsequent valid commit
        const WorldKey wk = PackWorld(5u, 1u);
        SceneWorld world(wk, fctx, 32u);
        PROBE_CHECK(rep, world.Initialize().IsOk());
        const auto e1 = world.Spawn(EntityUUID{UINT64_C(5), UINT64_C(1)}, Attributes{11, {}});
        const auto e2 = world.Spawn(EntityUUID{UINT64_C(5), UINT64_C(2)}, Attributes{22, {}});
        PROBE_CHECK(rep, e1.IsOk() && e2.IsOk());
        PROBE_CHECK(rep, world.Destroy(EntityRef{wk, e1.Value()}).IsOk());
        PROBE_CHECK(rep, world.DiscardPending().IsOk());
        PROBE_CHECK(rep, world.Entities().IsAlive(e1.Value()) && world.Entities().IsAlive(e2.Value()));
        PROBE_CHECK(rep, world.SetParent(e2.Value(), e1.Value()).IsOk());
        PROBE_CHECK(rep, world.Refresh().IsOk());
        PROBE_CHECK(rep, world.Destroy(EntityRef{wk, e2.Value()}).IsOk());
        PROBE_CHECK(rep, world.Commit().IsOk());
        PROBE_CHECK(rep, world.Entities().IsAlive(e1.Value()) && !world.Entities().IsAlive(e2.Value()));

        // 4C. VFX two-phase PrepareFixedStep + DiscardPreparedStep rollback -> subsequent Prepare + Commit
        VfxSystem vfx;
        PROBE_CHECK(rep, vfx.Initialize(fctx, MakeCpuCaps(), 8u).IsOk());
        vfx.SetActiveWorld(wk, false);
        const auto compiled = CompileEmitter(MakeValidEmitter(404u, UINT64_C(0xCAFE)));
        PROBE_CHECK(rep, compiled.IsOk());
        const auto fx = vfx.SpawnEmitter(compiled.Value(), wk, Vec3(1.0f, 2.0f, 0.0f));
        PROBE_CHECK(rep, fx.IsOk());
        const uint64_t fpBefore = vfx.ComputeStateFingerprint();
        PROBE_CHECK(rep, vfx.PrepareFixedStep(1u, 1.0f / 60.0f).IsOk());
        vfx.DiscardPreparedStep();
        PROBE_CHECK(rep, !vfx.HasPreparedStep() && vfx.ComputeStateFingerprint() == fpBefore);
        PROBE_CHECK(rep, vfx.PrepareFixedStep(1u, 1.0f / 60.0f).IsOk());
        PROBE_CHECK(rep, vfx.CommitPreparedStep());
        PROBE_CHECK(rep, vfx.HasPublishedStepTick() && vfx.LastPublishedStepTick() == 1u);
        rep.hash.FeedU64(vfx.ComputeStateFingerprint());
        vfx.Shutdown();
    }
    PROBE_CHECK(rep, heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
}

// ---- Dimension 5: Real Perf (native x64 timing + 0 leaks) ----
struct PerfMetrics {
    uint32_t allocOps = 0u;
    double allocUs = 0.0;
    uint32_t sceneOps = 0u;
    double sceneUs = 0.0;
    uint32_t vfxSteps = 0u;
    double vfxUs = 0.0;
    double totalUs = 0.0;
    uint64_t checksum = kFnvOffsetBasis64;
};

void RunPerfDimension(DimReport& rep, HeapAllocator& heap, PerfMetrics& out) noexcept {
    const double tAll0 = NowMicroseconds();
    {
        AllocatorContext ctx = heap.Context();

        // 5A. Foundation Slab + PagedPool churn
        constexpr uint32_t kAllocIters = 4096u;
        out.allocOps = kAllocIters;
        const double t0 = NowMicroseconds();
        {
            SlabAllocator slab(ctx);
            PagedPool<HandlePayload> pool(ctx);
            for (uint32_t i = 0u; i < kAllocIters; ++i) {
                const size_t sz = static_cast<size_t>(16u << (i & 3u));
                void* p = slab.Allocate(sz);
                PROBE_CHECK(rep, p != nullptr);
                static_cast<uint8_t*>(p)[0] = static_cast<uint8_t>(i & 0xFFu);
                out.checksum ^= static_cast<uint8_t*>(p)[0];
                out.checksum *= kFnvPrime64;
                PROBE_CHECK(rep, slab.Deallocate(p, sz));

                PagedPool<HandlePayload>::Ticket tk{};
                HandlePayload* hp = pool.AcquireWith(tk, HandlePayload{i, static_cast<int32_t>(i)});
                PROBE_CHECK(rep, hp != nullptr);
                out.checksum ^= static_cast<uint64_t>(hp->id);
                out.checksum *= kFnvPrime64;
                PROBE_CHECK(rep, pool.Release(tk));
            }
        }
        out.allocUs = ElapsedMicroseconds(t0);

        // 5B. SceneWorld spawn + transform + refresh + destroy + commit churn
        constexpr uint32_t kSceneCycles = 128u;
        constexpr uint32_t kEntitiesPerCycle = 16u;
        out.sceneOps = kSceneCycles * kEntitiesPerCycle;
        const double t1 = NowMicroseconds();
        {
            const WorldKey wk = PackWorld(6u, 1u);
            SceneWorld world(wk, ctx, 64u);
            PROBE_CHECK(rep, world.Initialize().IsOk());
            FixedArray<EntityHandle, kEntitiesPerCycle> handles{};
            for (uint32_t cycle = 0u; cycle < kSceneCycles; ++cycle) {
                for (uint32_t i = 0u; i < kEntitiesPerCycle; ++i) {
                    const EntityUUID uuid{UINT64_C(0x5CE0) + cycle, static_cast<uint64_t>(i + 1u)};
                    const auto h = world.Spawn(uuid, Attributes{static_cast<int32_t>(cycle + i), {}});
                    PROBE_CHECK(rep, h.IsOk());
                    handles[i] = h.Value();
                    if (i > 0u) {
                        PROBE_CHECK(rep, world.SetParent(handles[i], handles[0]).IsOk());
                    }
                }
                PROBE_CHECK(rep, world.Refresh().IsOk());
                for (uint32_t i = 0u; i < kEntitiesPerCycle; ++i) {
                    PROBE_CHECK(rep, world.Destroy(EntityRef{wk, handles[i]}).IsOk());
                }
                PROBE_CHECK(rep, world.Commit().IsOk());
                out.checksum ^= static_cast<uint64_t>(world.Entities().HighWaterMark());
                out.checksum *= kFnvPrime64;
            }
        }
        out.sceneUs = ElapsedMicroseconds(t1);

        // 5C. VFX fixed-step simulation churn
        constexpr uint32_t kVfxSteps = 240u;
        out.vfxSteps = kVfxSteps;
        const double t2 = NowMicroseconds();
        {
            const WorldKey wk = PackWorld(6u, 1u);
            VfxSystem vfx;
            PROBE_CHECK(rep, vfx.Initialize(ctx, MakeCpuCaps(), 8u).IsOk());
            vfx.SetActiveWorld(wk, false);
            const auto compiled = CompileEmitter(MakeValidEmitter(505u, UINT64_C(0x5150)));
            PROBE_CHECK(rep, compiled.IsOk());
            const auto fx = vfx.SpawnEmitter(compiled.Value(), wk, Vec3(0.0f, 0.0f, 0.0f));
            PROBE_CHECK(rep, fx.IsOk());
            for (uint32_t step = 0u; step < kVfxSteps; ++step) {
                PROBE_CHECK(rep, vfx.StepFixed(1u, 1.0f / 60.0f).IsOk());
            }
            const ParticleBufferSoA* pbuf = vfx.TryGetParticleBuffer(fx.Value(), 0u);
            PROBE_CHECK(rep, pbuf != nullptr && pbuf->totalSpawned > 0u);
            out.checksum ^= vfx.ComputeStateFingerprint(UINT64_C(0x9E37));
            out.checksum *= kFnvPrime64;
            vfx.Shutdown();
        }
        out.vfxUs = ElapsedMicroseconds(t2);
    }
    out.totalUs = ElapsedMicroseconds(tAll0);
    PROBE_CHECK(rep, out.totalUs >= 0.0);
    PROBE_CHECK(rep, heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
    rep.hash.FeedU64(out.checksum);
}

// ---- Intentional negative probe helpers (noinline to defeat /O2 DCE) ----

NOVA_NOINLINE uint8_t TriggerHeapOobWrite(volatile uint8_t* ptr, size_t index) noexcept {
    ptr[index] = 0x5Au;
    return ptr[index];
}

NOVA_NOINLINE uint8_t TriggerStackOobWrite(size_t index) noexcept {
    volatile uint8_t stackBuf[32]{};
    stackBuf[0] = 0x11u;
    stackBuf[index] = 0x7Eu;
    return stackBuf[index];
}

NOVA_NOINLINE void ReleaseRawHeap(void* ptr) noexcept {
    free(ptr);
}

NOVA_NOINLINE uint8_t TriggerUafWrite(volatile uint8_t* ptr) noexcept {
    ptr[0] = 0xA5u;
    return ptr[0];
}

volatile void* g_rawLeakSink = nullptr;

} // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        fprintf(stderr, "NOVA_NATIVE_SAN_PROBE unexpected_args argc=%d\n", argc);
        fflush(stderr);
        return 1;
    }
    const char* mode = (argc > 1 && argv[1] != nullptr) ? argv[1] : "clean";
    if (mode[0] == '\0') {
        fprintf(stderr, "NOVA_NATIVE_SAN_PROBE unknown_mode=<empty>\n");
        fflush(stderr);
        return 1;
    }

    if (strcmp(mode, "clean") == 0) {
#if defined(_MSC_VER) && defined(_DEBUG)
        _CrtMemState crtBefore{};
        _CrtMemState crtAfter{};
        _CrtMemState crtDiff{};
        _CrtMemCheckpoint(&crtBefore);
#endif
        HeapAllocator heap;
        DimReport normalRep{};
        DimReport boundaryRep{};
        DimReport failureRep{};
        DimReport recoveryRep{};
        DimReport perfRep{};
        PerfMetrics perf{};

        RunNormalDimension(normalRep, heap);
        RunBoundaryDimension(boundaryRep, heap);
        RunFailureDimension(failureRep, heap);
        RunRecoveryDimension(recoveryRep, heap);
        RunPerfDimension(perfRep, heap, perf);

        int crtLeaks = 0;
#if defined(_MSC_VER) && defined(_DEBUG)
        _CrtMemCheckpoint(&crtAfter);
        if (_CrtMemDifference(&crtDiff, &crtBefore, &crtAfter) != 0) {
            crtLeaks = 1;
        }
#endif

        const uint64_t totalChecks = normalRep.checks + boundaryRep.checks + failureRep.checks +
                                     recoveryRep.checks + perfRep.checks;
        const uint64_t totalFailures = normalRep.failures + boundaryRep.failures + failureRep.failures +
                                       recoveryRep.failures + perfRep.failures;
        HashStream overall{};
        overall.FeedU64(normalRep.hash.state);
        overall.FeedU64(boundaryRep.hash.state);
        overall.FeedU64(failureRep.hash.state);
        overall.FeedU64(recoveryRep.hash.state);
        overall.FeedU64(perfRep.hash.state);

        printf("DIM_NORMAL checks=%" PRIu64 " failures=%" PRIu64 " hash=%016" PRIx64
               " active_count=%" PRIu64 " active_bytes=%" PRIu64 "\n",
               normalRep.checks, normalRep.failures, normalRep.hash.state,
               heap.ActiveCount(), heap.ActiveBytes());
        printf("DIM_BOUNDARY checks=%" PRIu64 " failures=%" PRIu64 " hash=%016" PRIx64
               " active_count=%" PRIu64 " active_bytes=%" PRIu64 "\n",
               boundaryRep.checks, boundaryRep.failures, boundaryRep.hash.state,
               heap.ActiveCount(), heap.ActiveBytes());
        printf("DIM_FAILURE checks=%" PRIu64 " failures=%" PRIu64 " hash=%016" PRIx64
               " active_count=%" PRIu64 " active_bytes=%" PRIu64 "\n",
               failureRep.checks, failureRep.failures, failureRep.hash.state,
               heap.ActiveCount(), heap.ActiveBytes());
        printf("DIM_RECOVERY checks=%" PRIu64 " failures=%" PRIu64 " hash=%016" PRIx64
               " active_count=%" PRIu64 " active_bytes=%" PRIu64 "\n",
               recoveryRep.checks, recoveryRep.failures, recoveryRep.hash.state,
               heap.ActiveCount(), heap.ActiveBytes());
        printf("DIM_PERF checks=%" PRIu64 " failures=%" PRIu64 " alloc_ops=%u alloc_us=%.2f"
               " scene_ops=%u scene_us=%.2f vfx_steps=%u vfx_us=%.2f total_us=%.2f"
               " checksum=%016" PRIx64 " active_count=%" PRIu64 " active_bytes=%" PRIu64 "\n",
               perfRep.checks, perfRep.failures, perf.allocOps, perf.allocUs,
               perf.sceneOps, perf.sceneUs, perf.vfxSteps, perf.vfxUs, perf.totalUs,
               perf.checksum, heap.ActiveCount(), heap.ActiveBytes());

        const bool ok = (totalFailures == 0u && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && crtLeaks == 0);
        printf("%s mode=clean dims=5 checks=%" PRIu64 " failures=%" PRIu64
               " leaks=%" PRIu64 " crt_leaks=%d overall_hash=%016" PRIx64 "\n",
               ok ? "NATIVE_SAN_PROBE_PASS" : "NATIVE_SAN_PROBE_FAIL",
               totalChecks, totalFailures, heap.ActiveCount(), crtLeaks, overall.state);
        fflush(stdout);
        return ok ? 0 : 1;
    }

    if (strcmp(mode, "oob_heap") == 0) {
        volatile uint8_t* buf = static_cast<uint8_t*>(malloc(32u));
        if (buf == nullptr) {
            return 2;
        }
        const size_t oobIndex = static_cast<size_t>(argc) + 30u; // >= 32 at runtime
        fflush(stdout);
        fflush(stderr);
        const uint8_t val = TriggerHeapOobWrite(buf, oobIndex);
        printf("NOVA_DEFECT_NOT_CAUGHT mode=oob_heap val=%u\n", static_cast<unsigned>(val));
        fflush(stdout);
        ReleaseRawHeap(const_cast<uint8_t*>(buf));
        return 0;
    }

    if (strcmp(mode, "oob_stack") == 0) {
        const size_t oobIndex = static_cast<size_t>(argc) + 30u; // >= 32 at runtime
        fflush(stdout);
        fflush(stderr);
        const uint8_t val = TriggerStackOobWrite(oobIndex);
        printf("NOVA_DEFECT_NOT_CAUGHT mode=oob_stack val=%u\n", static_cast<unsigned>(val));
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "uaf_heap") == 0) {
        volatile uint8_t* buf = static_cast<uint8_t*>(malloc(64u));
        if (buf == nullptr) {
            return 2;
        }
        buf[0] = 0x33u;
        ReleaseRawHeap(const_cast<uint8_t*>(buf));
        fflush(stdout);
        fflush(stderr);
        const uint8_t val = TriggerUafWrite(buf);
        printf("NOVA_DEFECT_NOT_CAUGHT mode=uaf_heap val=%u\n", static_cast<unsigned>(val));
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "uaf_nova") == 0) {
        HeapAllocator heap;
        void* raw = heap.Allocate(64u, 16u);
        if (raw == nullptr) {
            return 2;
        }
        volatile uint8_t* bytes = static_cast<uint8_t*>(raw);
        bytes[0] = 0x44u;
        if (!heap.Deallocate(raw, 64u, 16u)) {
            return 3;
        }
        fflush(stdout);
        fflush(stderr);
        const uint8_t val = TriggerUafWrite(bytes);
        printf("NOVA_DEFECT_NOT_CAUGHT mode=uaf_nova val=%u\n", static_cast<unsigned>(val));
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "invalid_handle") == 0) {
        HeapAllocator heap;
        AllocatorContext ctx = heap.Context();
        uint32_t rejected = 0u;
        {
            PagedPool<HandlePayload> poolA(ctx);
            PagedPool<HandlePayload> poolB(ctx);
            PagedPool<HandlePayload>::Ticket tk{};
            if (poolA.AcquireWith(tk, HandlePayload{1u, 1}) == nullptr) {
                return 2;
            }
            if (poolB.Resolve(tk) == nullptr && !poolB.Release(tk)) {
                ++rejected;
            }
            if (!poolA.Release(tk)) {
                return 3;
            }
            if (poolA.Resolve(tk) == nullptr && !poolA.Release(tk)) {
                ++rejected;
            }

            const WorldKey wk = PackWorld(7u, 1u);
            SceneWorld world(wk, ctx, 8u);
            if (!world.Initialize().IsOk()) {
                return 4;
            }
            const auto ent = world.Spawn(EntityUUID{UINT64_C(7), UINT64_C(1)});
            if (!ent.IsOk() || !world.Destroy(EntityRef{wk, ent.Value()}).IsOk() || !world.Commit().IsOk()) {
                return 5;
            }
            if (!world.Entities().IsAlive(ent.Value()) && world.Data(ent.Value()) == nullptr) {
                ++rejected;
            }

            VfxSystem vfx;
            if (!vfx.Initialize(ctx, MakeCpuCaps(), 4u).IsOk()) {
                return 6;
            }
            const EffectInstanceHandle forged{0u, 777u};
            if (!vfx.IsAlive(forged) && !vfx.DestroyEffect(forged).IsOk()) {
                ++rejected;
            }
            vfx.Shutdown();
        }
        if (rejected == 4u && heap.ActiveCount() == 0u) {
            printf("NOVA_NATIVE_INVALID_HANDLE_REJECTED rejected=%u/4 leaks=0\n", rejected);
            fflush(stdout);
            return 87;
        }
        printf("NOVA_DEFECT_NOT_CAUGHT mode=invalid_handle rejected=%u/4\n", rejected);
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "leak_nova") == 0) {
        HeapAllocator heap;
        void* leaked = heap.Allocate(256u, 16u);
        if (leaked == nullptr) {
            return 2;
        }
        memset(leaked, 0xCC, 256u);
        g_rawLeakSink = leaked;
        const uint64_t activeCount = heap.ActiveCount();
        const uint64_t activeBytes = heap.ActiveBytes();
        if (activeCount > 0u && activeBytes == 256u) {
            printf("NOVA_NATIVE_LEAK_DETECTED kind=nova_heap active_count=%" PRIu64
                   " active_bytes=%" PRIu64 "\n",
                   activeCount, activeBytes);
            fflush(stdout);
            return 88;
        }
        printf("NOVA_DEFECT_NOT_CAUGHT mode=leak_nova\n");
        fflush(stdout);
        return 0;
    }

    if (strcmp(mode, "leak_raw") == 0) {
#if defined(_MSC_VER) && defined(_DEBUG)
        _CrtMemState s0{};
        _CrtMemState s1{};
        _CrtMemState diff{};
        _CrtMemCheckpoint(&s0);
#endif
        volatile uint8_t* raw = static_cast<uint8_t*>(malloc(128u));
        if (raw == nullptr) {
            return 2;
        }
        raw[0] = 0x5Au;
        raw[127] = static_cast<uint8_t>(argc);
        g_rawLeakSink = const_cast<uint8_t*>(raw);
        g_rawLeakSink = nullptr;
        int crtDiffDetected = 0;
#if defined(_MSC_VER) && defined(_DEBUG)
        _CrtMemCheckpoint(&s1);
        if (_CrtMemDifference(&diff, &s0, &s1) != 0) {
            crtDiffDetected = 1;
        }
#endif
        printf("NOVA_NATIVE_RAW_LEAK_PROBE allocated=128 crt_diff_detected=%d\n", crtDiffDetected);
        fflush(stdout);
        return crtDiffDetected ? 89 : 0;
    }

    fprintf(stderr, "NOVA_NATIVE_SAN_PROBE unknown_mode=%s\n", mode);
    fflush(stderr);
    return 1;
}
