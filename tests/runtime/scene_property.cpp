// FUZZ-02: Deterministic PCG32 property fuzzer, independent reference oracle,
// and delta-debugging (ddmin) sequence minimizer for NovaEngine Scene Runtime.
// Strict ADR-0012 no-STL compliance.

#include <snapshot/snapshot.hpp>
#include <world/world.hpp>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace nova::runtime_fuzz {
namespace {

constexpr unsigned kTrackedWorlds = 4;
constexpr unsigned kMaxRetiredRefs = 64;
constexpr uint64_t kSessionId = UINT64_C(0x5A01E20261215);
constexpr uint64_t kHighWorldGenStart = UINT64_C(0x100000001); // > 32-bit generation
constexpr unsigned kMaxLivePerWorld = 160;
constexpr unsigned kDeferredCap = 32;

struct ExtraComponent {
    int32_t tag = 0;
    uint32_t generationStamp = 0;
    uint64_t payload = 0;
    bool operator==(const ExtraComponent&) const = default;
};

enum class OpKind : uint8_t {
    Spawn = 0,
    QueueDestroy = 1,
    DuplicateDestroy = 2,
    Commit = 3,
    AddExtra = 4,
    RemoveExtra = 5,
    BorrowMutateExtra = 6,
    SetLocal = 7,
    SetParent = 8,
    InjectCycle = 9,
    ReparentKeepWorld = 10,
    ReparentSingular = 11,
    ProbeStale = 12,
    CrossWorldProbe = 13,
    RecycleWorld = 14,
    SnapshotCheck = 15,
};

struct FuzzOp {
    OpKind kind = OpKind::Spawn;
    uint8_t worldSlot = 0;
    uint16_t a = 0;
    uint16_t b = 0;
    int32_t param = 0;
};

struct OpCounters {
    uint64_t total = 0;
    uint64_t byKind[16]{};
    uint64_t cyclesRejected = 0;
    uint64_t singularRejected = 0;
    uint64_t staleRejected = 0;
    uint64_t crossWorldRejected = 0;
    uint64_t duplicateDestroysMerged = 0;
    uint64_t queueFullRejections = 0;
    uint64_t worldRecycles = 0;
    uint64_t cascadeDestroyed = 0;
    uint64_t snapshotsVerified = 0;
    uint64_t factoryFailuresRejected = 0;
};

struct OracleEntity {
    bool alive = false;
    bool pendingDestroy = false;
    EntityHandle handle{};
    EntityUUID uuid{};
    int32_t score = 0;
    EntityUUID target{};
    EntityHandle parent{};
    Transform2D local{};
    bool hasExtra = false;
    ExtraComponent extra{};
};

struct OracleWorld {
    WorldKey key = 0;
    FixedArray<OracleEntity, kMaxEntities> entities;
    unsigned aliveCount = 0;
    unsigned pendingCount = 0;
    unsigned extraCount = 0;
    uint64_t expectedDestroys = 0;
    uint64_t expectedUnbinds = 0;

    void Reset(WorldKey newKey) {
        key = newKey;
        for (unsigned i = 0; i < kMaxEntities; ++i) {
            entities[i] = {};
        }
        aliveCount = 0;
        pendingCount = 0;
        extraCount = 0;
        expectedDestroys = 0;
        expectedUnbinds = 0;
    }

    EntityHandle PickAlive(uint16_t selector) const {
        if (!aliveCount) {
            return {};
        }
        const unsigned targetOrd = selector % aliveCount;
        unsigned seen = 0;
        for (unsigned i = 0; i < kMaxEntities; ++i) {
            if (entities[i].alive) {
                if (seen == targetOrd) {
                    return entities[i].handle;
                }
                ++seen;
            }
        }
        return {};
    }

    bool IsAncestorOrSelf(EntityHandle candidateAncestor, EntityHandle node) const {
        EntityHandle cur = node;
        for (unsigned hops = 0; hops <= kMaxEntities && cur.IsValid(); ++hops) {
            if (cur == candidateAncestor) {
                return true;
            }
            const OracleEntity& e = entities[cur.Index()];
            if (!e.alive || e.handle != cur) {
                return false;
            }
            cur = e.parent;
        }
        return false;
    }

    uint16_t DepthOf(EntityHandle h) const {
        uint16_t depth = 0;
        EntityHandle cur = h;
        while (cur.IsValid() && depth < kMaxEntities) {
            const OracleEntity& e = entities[cur.Index()];
            if (!e.alive || e.handle != cur) {
                break;
            }
            if (!e.parent.IsValid()) {
                break;
            }
            cur = e.parent;
            ++depth;
        }
        return depth;
    }

    Transform2D ComputeWorldMatrix(EntityHandle h) const {
        FixedArray<EntityHandle, kMaxEntities> chain;
        unsigned len = 0;
        EntityHandle cur = h;
        while (cur.IsValid() && len < kMaxEntities) {
            chain[len++] = cur;
            cur = entities[cur.Index()].parent;
        }
        Transform2D world = Transform2D::Identity();
        for (unsigned i = len; i > 0; --i) {
            world = world.Compose(entities[chain[i - 1].Index()].local);
        }
        return world;
    }
};

struct FailureInfo {
    bool failed = false;
    uint32_t step = 0;
    char reason[160]{};
};

void SetFailure(FailureInfo& fail, uint32_t step, const char* msg) {
    if (fail.failed) {
        return;
    }
    fail.failed = true;
    fail.step = step;
    size_t i = 0;
    while (msg && msg[i] && i + 1 < sizeof(fail.reason)) {
        fail.reason[i] = msg[i];
        ++i;
    }
    fail.reason[i] = '\0';
}

bool ApproxTransform(const Transform2D& a, const Transform2D& b, float eps) {
    return fabsf(a.m00 - b.m00) <= eps && fabsf(a.m01 - b.m01) <= eps && fabsf(a.m02 - b.m02) <= eps &&
           fabsf(a.m10 - b.m10) <= eps && fabsf(a.m11 - b.m11) <= eps && fabsf(a.m12 - b.m12) <= eps;
}

// Well-conditioned, exact dyadic affine transform so deep compositions never drift
// into NaN/Inf and remain deterministic across Native x64 and Emscripten wasm32.
Transform2D MakeInvertibleTransform(int32_t param) {
    const uint32_t u = static_cast<uint32_t>(param);
    static constexpr float kAngles[4][2] = {
        {1.0f, 0.0f},   // 0 deg
        {0.0f, 1.0f},   // 90 deg
        {-1.0f, 0.0f},  // 180 deg
        {0.0f, -1.0f},  // 270 deg
    };
    const unsigned rot = u & 3u;
    const float c = kAngles[rot][0];
    const float s = kAngles[rot][1];
    // Keep scale = +-1 so arbitrary-depth parent chains never overflow float32.
    const float sx = ((u >> 2) & 1u) ? 1.0f : -1.0f;
    const float sy = ((u >> 3) & 1u) ? 1.0f : -1.0f;
    const float tx = static_cast<float>(static_cast<int32_t>((u >> 4) & 31u) - 16);
    const float ty = static_cast<float>(static_cast<int32_t>((u >> 9) & 31u) - 16);
    return Transform2D(c * sx, -s * sy, tx, s * sx, c * sy, ty);
}

Result<ExtraComponent> FailingExtraFactory(void*) {
    return scene::Fail(ErrorCode::InternalError, "injected factory failure");
}

struct WorldSlot {
    WorldKey key = 0;
    Unique<ComponentPool<ExtraComponent>> extraPool;
    uint64_t destroyCallbacks = 0;
    uint64_t unbindCallbacks = 0;
    OracleWorld oracle;
};

struct RetiredRecord {
    EntityRef ref{};
    Completion completion{};
    bool hasCompletion = false;
    bool worldRetired = false;
};

class FuzzRunner {
public:
    explicit FuzzRunner(bool injectSyntheticFault)
        : m_manager(m_alloc.Context(), kSessionId, kHighWorldGenStart), m_injectFault(injectSyntheticFault) {}

    ~FuzzRunner() {
        TearDown();
    }

    FuzzRunner(const FuzzRunner&) = delete;
    FuzzRunner& operator=(const FuzzRunner&) = delete;

    void TearDown() {
        for (unsigned i = 0; i < kTrackedWorlds; ++i) {
            ReleaseSlot(i);
        }
    }

    bool VerifyZeroLeaks(FailureInfo& fail, uint32_t step) const {
        if (m_alloc.ActiveCount() != 0 || m_alloc.ActiveBytes() != 0) {
            SetFailure(fail, step, "memory leak detected in HeapAllocator after teardown");
            return false;
        }
        if (m_alloc.InvalidDeallocationCount() != 0 || m_alloc.CrossContextDeallocationCount() != 0) {
            SetFailure(fail, step, "invalid or cross-context deallocation detected");
            return false;
        }
        return true;
    }

    uint64_t AllocTotal() const {
        return m_alloc.TotalAllocationCount();
    }
    uint64_t FreeTotal() const {
        return m_alloc.TotalDeallocationCount();
    }
    const OpCounters& Counters() const {
        return m_counters;
    }

    uint64_t ComputeFingerprint() const {
        uint64_t h = UINT64_C(14695981039346656037);
        auto mix = [&h](uint64_t v) {
            h ^= v;
            h *= UINT64_C(1099511628211);
        };
        mix(m_counters.total);
        mix(m_counters.cyclesRejected);
        mix(m_counters.singularRejected);
        mix(m_counters.staleRejected);
        mix(m_counters.crossWorldRejected);
        mix(m_counters.duplicateDestroysMerged);
        mix(m_counters.queueFullRejections);
        mix(m_counters.worldRecycles);
        mix(m_counters.cascadeDestroyed);
        mix(m_counters.snapshotsVerified);
        for (unsigned k = 0; k < 16; ++k) {
            mix(m_counters.byKind[k]);
        }
        for (unsigned s = 0; s < kTrackedWorlds; ++s) {
            const OracleWorld& o = m_slots[s].oracle;
            mix(o.key);
            mix(o.aliveCount);
            mix(o.extraCount);
            mix(o.expectedDestroys);
            mix(o.expectedUnbinds);
            for (unsigned i = 0; i < kMaxEntities; ++i) {
                if (o.entities[i].alive) {
                    mix(o.entities[i].handle.raw);
                    mix(o.entities[i].uuid.low);
                    mix(static_cast<uint64_t>(o.entities[i].score));
                    mix(o.entities[i].parent.raw);
                    mix(o.entities[i].hasExtra ? o.entities[i].extra.payload : 0u);
                }
            }
        }
        return h;
    }

    void Execute(const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        if (fail.failed) {
            return;
        }
        const unsigned ws = op.worldSlot % kTrackedWorlds;
        ++m_counters.total;
        ++m_counters.byKind[static_cast<unsigned>(op.kind) & 15u];

        switch (op.kind) {
        case OpKind::Spawn:
            DoSpawn(ws, op, step, fail);
            break;
        case OpKind::QueueDestroy:
            DoQueueDestroy(ws, op, step, fail);
            break;
        case OpKind::DuplicateDestroy:
            DoDuplicateDestroy(ws, op, step, fail);
            break;
        case OpKind::Commit:
            DoCommit(ws, step, fail);
            break;
        case OpKind::AddExtra:
            DoAddExtra(ws, op, step, fail);
            break;
        case OpKind::RemoveExtra:
            DoRemoveExtra(ws, op, step, fail);
            break;
        case OpKind::BorrowMutateExtra:
            DoBorrowMutateExtra(ws, op, step, fail);
            break;
        case OpKind::SetLocal:
            DoSetLocal(ws, op, step, fail);
            break;
        case OpKind::SetParent:
            DoSetParent(ws, op, step, fail);
            break;
        case OpKind::InjectCycle:
            DoInjectCycle(ws, op, step, fail);
            break;
        case OpKind::ReparentKeepWorld:
            DoReparentKeepWorld(ws, op, step, fail);
            break;
        case OpKind::ReparentSingular:
            DoReparentSingular(ws, op, step, fail);
            break;
        case OpKind::ProbeStale:
            DoProbeStale(ws, op, step, fail);
            break;
        case OpKind::CrossWorldProbe:
            DoCrossWorldProbe(ws, op, step, fail);
            break;
        case OpKind::RecycleWorld:
            DoRecycleWorld(ws, step, fail);
            break;
        case OpKind::SnapshotCheck:
            DoSnapshotCheck(ws, step, fail);
            break;
        }

        if (!fail.failed && m_slots[ws].key != 0) {
            const bool checkMatrices = (step % 16u == 0u) || op.kind == OpKind::ReparentKeepWorld ||
                                       op.kind == OpKind::Commit || op.kind == OpKind::SetLocal;
            VerifyWorldInvariants(ws, step, checkMatrices, fail);
        }
        if (!fail.failed && m_injectFault) {
            CheckSyntheticFault(step, fail);
        }
    }

private:
    static void OnWorldDestroy(void* ctx, EntityUUID) {
        ++static_cast<WorldSlot*>(ctx)->destroyCallbacks;
    }

    static void OnExtraUnbind(void* ctx, EntityHandle, ExtraComponent&) {
        ++static_cast<WorldSlot*>(ctx)->unbindCallbacks;
    }

    void PushRetired(EntityRef ref, bool worldRetired = false, bool hasComp = false, Completion comp = {}) {
        m_retired[m_retiredCursor % kMaxRetiredRefs] = RetiredRecord{ref, comp, hasComp, worldRetired};
        ++m_retiredCursor;
        if (m_retiredCount < kMaxRetiredRefs) {
            ++m_retiredCount;
        }
    }

    bool EnsureWorld(unsigned ws, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key != 0) {
            return true;
        }
        Result<WorldKey> created = m_manager.Create();
        if (!created) {
            SetFailure(fail, step, "WorldManager::Create failed");
            return false;
        }
        slot.key = created.Value();
        if ((slot.key >> 16) <= UINT64_C(0xFFFFFFFF)) {
            SetFailure(fail, step, "WorldKey generation must exceed 32 bits");
            return false;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        if (!world) {
            SetFailure(fail, step, "WorldManager::Find returned null for newly created world");
            return false;
        }
        slot.destroyCallbacks = 0;
        slot.unbindCallbacks = 0;
        slot.oracle.Reset(slot.key);
        world->onDestroy = Callback<void(EntityUUID)>{&OnWorldDestroy, &slot};
        slot.extraPool = MakeUnique<ComponentPool<ExtraComponent>>(
            m_alloc.Context(), world->Entities(), m_alloc.Context(),
            ComponentPool<ExtraComponent>::Unbind{&OnExtraUnbind, &slot});
        if (!slot.extraPool) {
            SetFailure(fail, step, "ComponentPool allocation failed");
            return false;
        }
        Result<void> reserved = slot.extraPool->Reserve(kMaxEntities);
        if (!reserved) {
            SetFailure(fail, step, "ComponentPool::Reserve failed");
            return false;
        }
        return true;
    }

    void ReleaseSlot(unsigned ws) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0) {
            return;
        }
        const unsigned remainingExtra = slot.oracle.extraCount;
        slot.extraPool.Reset();
        slot.oracle.expectedUnbinds += remainingExtra;
        slot.oracle.extraCount = 0;
        (void)m_manager.Stop(slot.key);
        slot.key = 0;
        slot.oracle.Reset(0);
    }

    void DoSpawn(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        if (!EnsureWorld(ws, step, fail)) {
            return;
        }
        WorldSlot& slot = m_slots[ws];
        if (slot.oracle.aliveCount >= kMaxLivePerWorld) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        if (!world) {
            SetFailure(fail, step, "Find failed on live world");
            return;
        }
        const EntityUUID id{UINT64_C(0xA000) + ws, ++m_nextUuid};
        EntityUUID targetUuid{};
        if (slot.oracle.aliveCount > 0 && (op.b & 1u) != 0u) {
            const EntityHandle targetH = slot.oracle.PickAlive(op.b);
            if (targetH.IsValid()) {
                targetUuid = slot.oracle.entities[targetH.Index()].uuid;
            }
        }
        const Attributes attr{op.param, targetUuid};
        const Transform2D local = MakeInvertibleTransform(op.param);
        Result<EntityHandle> spawned = world->Spawn(id, attr, local);
        if (!spawned) {
            SetFailure(fail, step, "SceneWorld::Spawn failed under capacity");
            return;
        }
        const EntityHandle h = spawned.Value();
        OracleEntity& oe = slot.oracle.entities[h.Index()];
        if (oe.alive) {
            SetFailure(fail, step, "Spawn reused an already alive entity slot");
            return;
        }
        oe.alive = true;
        oe.pendingDestroy = false;
        oe.handle = h;
        oe.uuid = id;
        oe.score = attr.score;
        oe.target = attr.target;
        oe.parent = {};
        oe.local = local;
        oe.hasExtra = false;
        oe.extra = {};
        ++slot.oracle.aliveCount;

        if (world->Resolve(id) != h) {
            SetFailure(fail, step, "Resolve(uuid) mismatch right after Spawn");
        }
    }

    void DoQueueDestroy(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount == 0) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        const EntityHandle h = slot.oracle.PickAlive(op.a);
        if (!world || !h.IsValid()) {
            return;
        }
        OracleEntity& oe = slot.oracle.entities[h.Index()];
        const size_t pendingBefore = world->Pending().Size();
        Result<void> res = world->Destroy({slot.key, h});
        if (oe.pendingDestroy) {
            if (!res) {
                SetFailure(fail, step, "duplicate Destroy on pending entity failed");
                return;
            }
            if (world->Pending().Size() != pendingBefore) {
                SetFailure(fail, step, "duplicate Destroy added redundant command");
                return;
            }
            ++m_counters.duplicateDestroysMerged;
            return;
        }
        if (pendingBefore == kDeferredCap) {
            if (res || res.Code() != ErrorCode::OutOfCapacity) {
                SetFailure(fail, step, "full DeferredQueue did not return OutOfCapacity");
                return;
            }
            if (world->Entities().Pending(h)) {
                SetFailure(fail, step, "entity marked pending despite OutOfCapacity");
                return;
            }
            ++m_counters.queueFullRejections;
            return;
        }
        if (!res) {
            SetFailure(fail, step, "Destroy failed with space available");
            return;
        }
        oe.pendingDestroy = true;
        ++slot.oracle.pendingCount;
    }

    void DoDuplicateDestroy(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount == 0) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        const EntityHandle h = slot.oracle.PickAlive(op.a);
        if (!world || !h.IsValid()) {
            return;
        }
        OracleEntity& oe = slot.oracle.entities[h.Index()];
        if (!oe.pendingDestroy) {
            if (world->Pending().Size() >= kDeferredCap) {
                return;
            }
            Result<void> first = world->Destroy({slot.key, h});
            if (!first) {
                SetFailure(fail, step, "first Destroy in DuplicateDestroy failed");
                return;
            }
            oe.pendingDestroy = true;
            ++slot.oracle.pendingCount;
        }
        const size_t pendingBefore = world->Pending().Size();
        Result<void> second = world->Destroy({slot.key, h});
        if (!second || world->Pending().Size() != pendingBefore) {
            SetFailure(fail, step, "duplicate Destroy was not idempotently merged");
            return;
        }
        ++m_counters.duplicateDestroysMerged;
    }

    void DoCommit(unsigned ws, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        if (!world) {
            return;
        }
        // Compute exact cascade destruction set in oracle before retiring.
        FixedArray<bool, kMaxEntities> willDie;
        willDie.Fill(false);
        const Span<const StructuralCommand> pending = world->Pending();
        for (size_t i = 0; i < pending.Size(); ++i) {
            if (pending[i].kind != EditKind::Destroy) {
                continue;
            }
            const EntityHandle root = pending[i].subject;
            for (unsigned idx = 0; idx < kMaxEntities; ++idx) {
                const OracleEntity& e = slot.oracle.entities[idx];
                if (e.alive && slot.oracle.IsAncestorOrSelf(root, e.handle)) {
                    willDie[idx] = true;
                }
            }
        }
        // Retire auxiliary external components before entity retirement per POOL contract.
        unsigned removedEntities = 0;
        for (unsigned idx = 0; idx < kMaxEntities; ++idx) {
            if (!willDie[idx]) {
                continue;
            }
            ++removedEntities;
            OracleEntity& e = slot.oracle.entities[idx];
            if (e.hasExtra) {
                Result<void> rem = slot.extraPool->Remove(e.handle);
                if (!rem) {
                    SetFailure(fail, step, "external ComponentPool::Remove failed before Commit");
                    return;
                }
                e.hasExtra = false;
                --slot.oracle.extraCount;
                ++slot.oracle.expectedUnbinds;
            }
        }

        Result<void> committed = world->Commit();
        if (!committed) {
            SetFailure(fail, step, "SceneWorld::Commit failed on valid pending destroy batch");
            return;
        }

        // Update oracle to match committed cascade removals & target reference clearing.
        for (unsigned idx = 0; idx < kMaxEntities; ++idx) {
            if (!willDie[idx]) {
                continue;
            }
            const EntityHandle deadHandle = slot.oracle.entities[idx].handle;
            const EntityUUID deadUuid = slot.oracle.entities[idx].uuid;
            PushRetired({slot.key, deadHandle}, false);
            slot.oracle.entities[idx] = {};
            --slot.oracle.aliveCount;
            ++slot.oracle.expectedDestroys;
            for (unsigned j = 0; j < kMaxEntities; ++j) {
                if (slot.oracle.entities[j].alive && slot.oracle.entities[j].target == deadUuid) {
                    slot.oracle.entities[j].target = {};
                }
            }
        }
        slot.oracle.pendingCount = 0;
        if (removedEntities > pending.Size()) {
            m_counters.cascadeDestroyed += (removedEntities - pending.Size());
        }
        if (slot.destroyCallbacks != slot.oracle.expectedDestroys) {
            SetFailure(fail, step, "onDestroy callback count mismatch after Commit");
            return;
        }
        if (slot.unbindCallbacks != slot.oracle.expectedUnbinds) {
            SetFailure(fail, step, "ComponentPool unbind count mismatch after Commit");
            return;
        }
    }

    void DoAddExtra(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount == 0) {
            return;
        }
        const EntityHandle h = slot.oracle.PickAlive(op.a);
        if (!h.IsValid()) {
            return;
        }
        OracleEntity& oe = slot.oracle.entities[h.Index()];
        const ExtraComponent comp{op.param, h.Generation(), (uint64_t{h.Index()} << 32) ^ static_cast<uint32_t>(op.param)};
        if (oe.hasExtra) {
            Result<void> dup = slot.extraPool->Add(h, comp);
            if (dup || dup.Code() != ErrorCode::AlreadyExists) {
                SetFailure(fail, step, "duplicate ComponentPool::Add did not return AlreadyExists");
            }
            return;
        }
        // Periodically inject a failing Construct factory to verify atomic no-mutation guarantee.
        if ((op.b & 7u) == 0u) {
            const size_t sizeBefore = slot.extraPool->Size();
            Result<void> failedConstruct = slot.extraPool->Construct(h, &FailingExtraFactory, nullptr);
            if (failedConstruct || slot.extraPool->Size() != sizeBefore || slot.extraPool->Get(h) != nullptr) {
                SetFailure(fail, step, "failing ComponentPool::Construct mutated pool state");
                return;
            }
            ++m_counters.factoryFailuresRejected;
        }
        Result<void> added = slot.extraPool->Add(h, comp);
        if (!added) {
            SetFailure(fail, step, "ComponentPool::Add failed on valid entity");
            return;
        }
        oe.hasExtra = true;
        oe.extra = comp;
        ++slot.oracle.extraCount;
    }

    void DoRemoveExtra(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount == 0) {
            return;
        }
        const EntityHandle h = slot.oracle.PickAlive(op.a);
        if (!h.IsValid()) {
            return;
        }
        OracleEntity& oe = slot.oracle.entities[h.Index()];
        Result<void> rem = slot.extraPool->Remove(h);
        if (!oe.hasExtra) {
            if (rem || rem.Code() != ErrorCode::NotFound) {
                SetFailure(fail, step, "ComponentPool::Remove on absent component did not return NotFound");
            }
            return;
        }
        if (!rem) {
            SetFailure(fail, step, "ComponentPool::Remove failed on present component");
            return;
        }
        oe.hasExtra = false;
        oe.extra = {};
        --slot.oracle.extraCount;
        ++slot.oracle.expectedUnbinds;
        if (slot.unbindCallbacks != slot.oracle.expectedUnbinds) {
            SetFailure(fail, step, "ComponentPool unbind count mismatch after Remove");
        }
    }

    void DoBorrowMutateExtra(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount == 0) {
            return;
        }
        const EntityHandle h = slot.oracle.PickAlive(op.a);
        if (!h.IsValid()) {
            return;
        }
        OracleEntity& oe = slot.oracle.entities[h.Index()];
        const ExtraComponent comp{op.param, h.Generation(), uint64_t{0xB000} ^ static_cast<uint32_t>(op.param)};
        const bool wasPresent = oe.hasExtra;
        {
            auto query = slot.extraPool->Borrow();
            const ExtraComponent* ptrBefore = query.Data().Data();
            const size_t sizeBefore = query.Data().Size();
            if (sizeBefore != slot.oracle.extraCount) {
                SetFailure(fail, step, "ComponentPool::Query size mismatch");
                return;
            }
            if (wasPresent) {
                Result<void> deferredRem = slot.extraPool->Remove(h);
                if (!deferredRem) {
                    SetFailure(fail, step, "deferred Remove during Borrow failed");
                    return;
                }
            } else {
                Result<void> deferredAdd = slot.extraPool->Add(h, comp);
                if (!deferredAdd) {
                    SetFailure(fail, step, "deferred Add during Borrow failed");
                    return;
                }
            }
            // While borrowed, dense storage pointer & size must remain completely stable!
            if (query.Data().Data() != ptrBefore || query.Data().Size() != sizeBefore) {
                SetFailure(fail, step, "ComponentPool mutated dense span during active Borrow");
                return;
            }
        }
        // Borrow released -> deferred edit flushed!
        if (wasPresent) {
            oe.hasExtra = false;
            oe.extra = {};
            --slot.oracle.extraCount;
            ++slot.oracle.expectedUnbinds;
        } else {
            oe.hasExtra = true;
            oe.extra = comp;
            ++slot.oracle.extraCount;
        }
    }

    void DoSetLocal(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount == 0) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        const EntityHandle h = slot.oracle.PickAlive(op.a);
        if (!world || !h.IsValid()) {
            return;
        }
        const Transform2D xf = MakeInvertibleTransform(op.param);
        Result<void> res = world->SetLocal(h, xf);
        if (!res) {
            SetFailure(fail, step, "SceneWorld::SetLocal failed on valid invertible transform");
            return;
        }
        slot.oracle.entities[h.Index()].local = xf;
    }

    void DoSetParent(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount == 0) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        const EntityHandle child = slot.oracle.PickAlive(op.a);
        if (!world || !child.IsValid()) {
            return;
        }
        // 20% chance to unparent to root.
        const EntityHandle parent = (op.b % 5u == 0u) ? EntityHandle{} : slot.oracle.PickAlive(op.b);
        const bool wouldCycle = parent.IsValid() && slot.oracle.IsAncestorOrSelf(child, parent);
        Result<void> res = world->SetParent(child, parent);
        if (wouldCycle) {
            if (res || res.Code() != ErrorCode::CyclicDependency) {
                SetFailure(fail, step, "SetParent did not reject cycle with CyclicDependency");
                return;
            }
            ++m_counters.cyclesRejected;
            return;
        }
        if (!res) {
            SetFailure(fail, step, "SetParent failed on valid acyclic parent");
            return;
        }
        slot.oracle.entities[child.Index()].parent = parent;
    }

    void DoInjectCycle(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount == 0) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        const EntityHandle node = slot.oracle.PickAlive(op.a);
        if (!world || !node.IsValid()) {
            return;
        }
        // Walk up to an ancestor if available, then attempt ancestor->SetParent(node) (deep cycle),
        // or self-cycle if node is a root.
        EntityHandle ancestor = node;
        for (unsigned hops = 0; hops < 8; ++hops) {
            const EntityHandle p = slot.oracle.entities[ancestor.Index()].parent;
            if (!p.IsValid()) {
                break;
            }
            ancestor = p;
        }
        const EntityHandle oldParent = slot.oracle.entities[ancestor.Index()].parent;
        Result<void> res = world->SetParent(ancestor, node);
        if (res || res.Code() != ErrorCode::CyclicDependency) {
            SetFailure(fail, step, "InjectCycle was not rejected with CyclicDependency");
            return;
        }
        const HierarchyComponent* hc = world->Tree().Get(ancestor);
        if (!hc || hc->parent != oldParent) {
            SetFailure(fail, step, "InjectCycle corrupted parent pointer");
            return;
        }
        ++m_counters.cyclesRejected;
    }

    void DoReparentKeepWorld(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount == 0) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        const EntityHandle child = slot.oracle.PickAlive(op.a);
        if (!world || !child.IsValid()) {
            return;
        }
        const EntityHandle parent = (op.b % 4u == 0u) ? EntityHandle{} : slot.oracle.PickAlive(op.b);
        const bool wouldCycle = parent.IsValid() && slot.oracle.IsAncestorOrSelf(child, parent);
        const Transform2D expectedWorld = slot.oracle.ComputeWorldMatrix(child);

        Result<void> res = world->ReparentKeepWorld(child, parent);
        if (wouldCycle) {
            if (res || res.Code() != ErrorCode::CyclicDependency) {
                SetFailure(fail, step, "ReparentKeepWorld did not reject cycle");
                return;
            }
            ++m_counters.cyclesRejected;
            return;
        }
        if (!res) {
            SetFailure(fail, step, "ReparentKeepWorld failed on invertible transforms");
            return;
        }
        Result<unsigned> refreshed = world->Refresh();
        if (!refreshed) {
            SetFailure(fail, step, "Refresh failed after ReparentKeepWorld");
            return;
        }
        const HierarchyComponent* hc = world->Tree().Get(child);
        if (!hc) {
            SetFailure(fail, step, "child missing from hierarchy after ReparentKeepWorld");
            return;
        }
        if (!ApproxTransform(hc->worldMatrix, expectedWorld, 1e-2f)) {
            SetFailure(fail, step, "ReparentKeepWorld did not preserve world transform");
            return;
        }
        slot.oracle.entities[child.Index()].parent = parent;
        slot.oracle.entities[child.Index()].local = hc->local;
    }

    void DoReparentSingular(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0 || slot.oracle.aliveCount < 2) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        const EntityHandle child = slot.oracle.PickAlive(op.a);
        const EntityHandle parent = slot.oracle.PickAlive(op.b);
        if (!world || !child.IsValid() || !parent.IsValid() || child == parent ||
            slot.oracle.IsAncestorOrSelf(child, parent) || slot.oracle.entities[child.Index()].parent == parent) {
            return;
        }
        const Transform2D savedParentLocal = slot.oracle.entities[parent.Index()].local;
        const EntityHandle savedChildParent = slot.oracle.entities[child.Index()].parent;
        const Transform2D savedChildLocal = slot.oracle.entities[child.Index()].local;

        Result<void> setZero = world->SetLocal(parent, Transform2D::Scaling({0.0f, 0.0f}));
        if (!setZero) {
            SetFailure(fail, step, "SetLocal singular setup failed");
            return;
        }
        Result<void> rep = world->ReparentKeepWorld(child, parent);
        // Always restore parent's invertible local transform so subsequent ops stay well-conditioned.
        (void)world->SetLocal(parent, savedParentLocal);

        if (rep || rep.Code() != ErrorCode::SingularMatrix) {
            SetFailure(fail, step, "ReparentKeepWorld did not reject singular parent with SingularMatrix");
            return;
        }
        const HierarchyComponent* hc = world->Tree().Get(child);
        if (!hc || hc->parent != savedChildParent || !ApproxTransform(hc->local, savedChildLocal, 1e-5f)) {
            SetFailure(fail, step, "ReparentKeepWorld modified child state on SingularMatrix failure");
            return;
        }
        ++m_counters.singularRejected;
    }

    void DoProbeStale(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        // 1) Spoof a >32-bit truncated WorldKey with matching low 32 bits of a live world.
        if (slot.key != 0) {
            const WorldKey truncatedKey = slot.key & UINT64_C(0xFFFFFFFF);
            if (truncatedKey != slot.key && m_manager.Find(truncatedKey) != nullptr) {
                SetFailure(fail, step, "WorldManager::Find matched 32-bit truncated WorldKey");
                return;
            }
            ++m_counters.staleRejected;
        }
        if (m_retiredCount == 0) {
            return;
        }
        const RetiredRecord& rec = m_retired[op.a % m_retiredCount];
        if (rec.hasCompletion) {
            Result<void> compRes = m_manager.Complete(rec.completion);
            if (compRes) {
                SetFailure(fail, step, "WorldManager::Complete accepted stale Completion from retired world");
                return;
            }
            ++m_counters.staleRejected;
        }
        if (slot.key != 0) {
            SceneWorld* world = m_manager.Find(slot.key);
            if (world) {
                if (rec.worldRetired) {
                    if (m_manager.Find(rec.ref.world) != nullptr) {
                        SetFailure(fail, step, "WorldManager::Find matched retired WorldKey");
                        return;
                    }
                    Result<void> d = world->Destroy(rec.ref);
                    if (d || d.Code() != ErrorCode::InvalidHandle) {
                        SetFailure(fail, step, "live world accepted Destroy with retired WorldKey");
                        return;
                    }
                    ++m_counters.staleRejected;
                } else {
                    SceneWorld* owner = m_manager.Find(rec.ref.world);
                    if (owner) {
                        if (owner->Entities().IsAlive(rec.ref.local) || owner->Data(rec.ref.local) != nullptr) {
                            SetFailure(fail, step, "retired EntityHandle reported alive in owner world");
                            return;
                        }
                        Result<void> d = owner->Destroy(rec.ref);
                        if (d || d.Code() != ErrorCode::InvalidHandle) {
                            SetFailure(fail, step, "Destroy accepted retired EntityHandle");
                            return;
                        }
                        Result<void> sp = owner->SetParent(rec.ref.local, {});
                        if (sp || sp.Code() != ErrorCode::InvalidHandle) {
                            SetFailure(fail, step, "SetParent accepted retired EntityHandle");
                            return;
                        }
                        if (rec.ref.world == slot.key) {
                            Result<ExtraComponent*> ef = slot.extraPool->Find(rec.ref.local);
                            if (ef || ef.Code() != ErrorCode::InvalidHandle) {
                                SetFailure(fail, step, "ComponentPool::Find accepted retired EntityHandle");
                                return;
                            }
                        }
                        ++m_counters.staleRejected;
                    }
                    if (rec.ref.world != slot.key) {
                        Result<void> cross = world->Destroy(rec.ref);
                        if (cross || cross.Code() != ErrorCode::InvalidHandle) {
                            SetFailure(fail, step, "other world accepted stale EntityRef");
                            return;
                        }
                        ++m_counters.staleRejected;
                    }
                }
            }
        }
    }

    void DoCrossWorldProbe(unsigned ws, const FuzzOp& op, uint32_t step, FailureInfo& fail) {
        const unsigned otherWs = (ws + 1u + (op.b % (kTrackedWorlds - 1u))) % kTrackedWorlds;
        if (!EnsureWorld(ws, step, fail) || !EnsureWorld(otherWs, step, fail)) {
            return;
        }
        WorldSlot& slotA = m_slots[ws];
        WorldSlot& slotB = m_slots[otherWs];
        if (slotA.oracle.aliveCount == 0) {
            return;
        }
        const EntityHandle hA = slotA.oracle.PickAlive(op.a);
        SceneWorld* worldB = m_manager.Find(slotB.key);
        if (!hA.IsValid() || !worldB) {
            return;
        }
        Result<void> d = worldB->Destroy({slotA.key, hA});
        if (d || d.Code() != ErrorCode::InvalidHandle) {
            SetFailure(fail, step, "cross-world Destroy was not rejected with InvalidHandle");
            return;
        }
        Result<void> dp = worldB->DeferParent({slotA.key, hA}, {slotB.key, {}});
        if (dp || dp.Code() != ErrorCode::InvalidHandle) {
            SetFailure(fail, step, "cross-world DeferParent was not rejected with InvalidHandle");
            return;
        }
        ++m_counters.crossWorldRejected;
    }

    void DoRecycleWorld(unsigned ws, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0) {
            (void)EnsureWorld(ws, step, fail);
            return;
        }
        const WorldKey oldKey = slot.key;
        Completion pendingComp{};
        bool hasComp = false;
        EntityHandle sampleAlive{};
        if (slot.oracle.aliveCount > 0) {
            sampleAlive = slot.oracle.PickAlive(0);
            Result<Completion> req = m_manager.Request({oldKey, sampleAlive}, 77);
            if (req) {
                pendingComp = req.Value();
                pendingComp.score = 9999;
                hasComp = true;
            }
        }
        const unsigned remainingExtra = slot.oracle.extraCount;
        slot.extraPool.Reset();
        slot.oracle.expectedUnbinds += remainingExtra;
        if (slot.unbindCallbacks != slot.oracle.expectedUnbinds) {
            SetFailure(fail, step, "ComponentPool destructor unbind count mismatch on world recycle");
            return;
        }
        Result<void> stopped = m_manager.Stop(oldKey);
        if (!stopped) {
            SetFailure(fail, step, "WorldManager::Stop failed during RecycleWorld");
            return;
        }
        slot.key = 0;
        slot.oracle.Reset(0);
        PushRetired({oldKey, sampleAlive}, true, hasComp, pendingComp);

        if (m_manager.Find(oldKey) != nullptr) {
            SetFailure(fail, step, "WorldManager::Find still found stopped world");
            return;
        }
        if (!EnsureWorld(ws, step, fail)) {
            return;
        }
        if (slot.key == oldKey) {
            SetFailure(fail, step, "reused world slot did not increment WorldKey generation");
            return;
        }
        if (hasComp) {
            Result<void> late = m_manager.Complete(pendingComp);
            if (late) {
                SetFailure(fail, step, "late Completion from stopped world succeeded on reused slot");
                return;
            }
            ++m_counters.staleRejected;
        }
        ++m_counters.worldRecycles;
    }

    void DoSnapshotCheck(unsigned ws, uint32_t step, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        if (slot.key == 0) {
            return;
        }
        SceneWorld* world = m_manager.Find(slot.key);
        if (!world) {
            return;
        }
        Result<SnapshotReader> snap = world->ReadSnapshot();
        if (!snap) {
            SetFailure(fail, step, "SceneWorld::ReadSnapshot failed");
            return;
        }
        const Span<const SnapshotRow> rows = snap.Value().Rows();
        if (rows.Size() != slot.oracle.aliveCount) {
            SetFailure(fail, step, "SnapshotReader row count mismatch with oracle");
            return;
        }
        for (size_t i = 0; i < rows.Size(); ++i) {
            if (i > 0 && !rows[i - 1].id.Before(rows[i].id)) {
                SetFailure(fail, step, "SnapshotReader rows not strictly sorted by EntityUUID");
                return;
            }
            const EntityHandle h = world->Resolve(rows[i].id);
            if (!h.IsValid()) {
                SetFailure(fail, step, "SnapshotReader row UUID failed Resolve");
                return;
            }
            const OracleEntity& oe = slot.oracle.entities[h.Index()];
            if (!oe.alive || oe.uuid != rows[i].id || oe.score != rows[i].data.score || oe.target != rows[i].data.target) {
                SetFailure(fail, step, "SnapshotReader row data mismatch with oracle");
                return;
            }
            const EntityUUID expectedParentId =
                oe.parent.IsValid() ? slot.oracle.entities[oe.parent.Index()].uuid : EntityUUID{};
            if (rows[i].parent != expectedParentId) {
                SetFailure(fail, step, "SnapshotReader row parent UUID mismatch");
                return;
            }
        }
        ++m_counters.snapshotsVerified;
    }

    void VerifyWorldInvariants(unsigned ws, uint32_t step, bool checkMatrices, FailureInfo& fail) {
        WorldSlot& slot = m_slots[ws];
        SceneWorld* world = m_manager.Find(slot.key);
        if (!world) {
            SetFailure(fail, step, "live world vanished from WorldManager");
            return;
        }
        const OracleWorld& o = slot.oracle;
        if (world->Entities().AliveCount() != o.aliveCount) {
            SetFailure(fail, step, "AliveCount mismatch between SceneWorld and oracle");
            return;
        }
        if (slot.extraPool->Size() != o.extraCount) {
            SetFailure(fail, step, "ComponentPool::Size mismatch with oracle");
            return;
        }
        if (checkMatrices) {
            Result<unsigned> refreshed = world->Refresh();
            if (!refreshed) {
                SetFailure(fail, step, "SceneWorld::Refresh failed during invariant verification");
                return;
            }
        }

        unsigned nonRootCount = 0;
        unsigned childEdgesWalked = 0;
        for (unsigned i = 0; i < kMaxEntities; ++i) {
            const OracleEntity& oe = o.entities[i];
            const EntityHandle live = world->Entities().At(i);
            if (!oe.alive) {
                if (live.IsValid()) {
                    SetFailure(fail, step, "oracle says dead but EntityRegistry reports alive");
                    return;
                }
                continue;
            }
            if (live != oe.handle || !world->Entities().IsAlive(oe.handle)) {
                SetFailure(fail, step, "EntityHandle mismatch between oracle and EntityRegistry");
                return;
            }
            if (world->Entities().Pending(oe.handle) != oe.pendingDestroy) {
                SetFailure(fail, step, "PendingDestroy flag mismatch with oracle");
                return;
            }
            if (world->Id(oe.handle) != oe.uuid) {
                SetFailure(fail, step, "EntityUUID mismatch with oracle");
                return;
            }
            const Attributes* attr = world->Data(oe.handle);
            if (!attr || attr->score != oe.score || attr->target != oe.target) {
                SetFailure(fail, step, "Attributes mismatch with oracle");
                return;
            }
            const ExtraComponent* ec = slot.extraPool->Get(oe.handle);
            if (oe.hasExtra) {
                if (!ec || !(*ec == oe.extra)) {
                    SetFailure(fail, step, "ExtraComponent value mismatch with oracle");
                    return;
                }
            } else if (ec != nullptr) {
                SetFailure(fail, step, "unexpected ExtraComponent present");
                return;
            }
            const HierarchyComponent* hc = world->Tree().Get(oe.handle);
            if (!hc || hc->self != oe.handle || hc->parent != oe.parent) {
                SetFailure(fail, step, "Hierarchy parent mismatch with oracle");
                return;
            }
            if (oe.parent.IsValid()) {
                ++nonRootCount;
            }
            // Cycle freedom & depth verification.
            unsigned hops = 0;
            EntityHandle cur = hc->parent;
            while (cur.IsValid()) {
                if (cur == oe.handle || ++hops > kMaxEntities) {
                    SetFailure(fail, step, "cycle detected in live Hierarchy");
                    return;
                }
                const HierarchyComponent* phc = world->Tree().Get(cur);
                if (!phc) {
                    SetFailure(fail, step, "dangling parent pointer in Hierarchy");
                    return;
                }
                cur = phc->parent;
            }
            if (hc->depth != hops) {
                SetFailure(fail, step, "Hierarchy depth mismatch with actual ancestor chain");
                return;
            }
            // Verify doubly-linked children list of this node.
            EntityHandle prev{};
            EntityHandle child = hc->firstChild;
            unsigned childGuard = 0;
            while (child.IsValid()) {
                if (++childGuard > kMaxEntities) {
                    SetFailure(fail, step, "cycle in sibling linked list");
                    return;
                }
                const HierarchyComponent* chc = world->Tree().Get(child);
                if (!chc || chc->parent != oe.handle || chc->prevSibling != prev) {
                    SetFailure(fail, step, "broken sibling doubly-linked list pointer");
                    return;
                }
                ++childEdgesWalked;
                prev = child;
                child = chc->nextSibling;
            }
            if (checkMatrices) {
                if (hc->dirty) {
                    SetFailure(fail, step, "node remained dirty after Refresh");
                    return;
                }
                const Transform2D expected = o.ComputeWorldMatrix(oe.handle);
                if (!ApproxTransform(hc->worldMatrix, expected, 1e-2f)) {
                    SetFailure(fail, step, "worldMatrix mismatch with independent oracle composition");
                    return;
                }
            }
        }
        if (childEdgesWalked != nonRootCount) {
            SetFailure(fail, step, "hierarchy child-list edge count mismatch with non-root count");
        }
    }

    void CheckSyntheticFault(uint32_t step, FailureInfo& fail) {
        // Multi-step synthetic fault pattern used ONLY by --self-test-reducer / --inject-fault
        // to verify delta-debugging shrinks a long random trace to a minimal reproducer.
        for (unsigned ws = 0; ws < kTrackedWorlds; ++ws) {
            const OracleWorld& o = m_slots[ws].oracle;
            if (o.key == 0) {
                continue;
            }
            for (unsigned i = 0; i < kMaxEntities; ++i) {
                const OracleEntity& e = o.entities[i];
                if (e.alive && e.hasExtra && o.DepthOf(e.handle) >= 2) {
                    SetFailure(fail, step, "SYNTHETIC_FAULT:depth>=2_with_extra");
                    return;
                }
            }
        }
    }

    HeapAllocator m_alloc;
    WorldManager m_manager;
    FixedArray<WorldSlot, kTrackedWorlds> m_slots;
    FixedArray<RetiredRecord, kMaxRetiredRefs> m_retired;
    unsigned m_retiredCount = 0;
    unsigned m_retiredCursor = 0;
    uint64_t m_nextUuid = 0;
    OpCounters m_counters;
    bool m_injectFault = false;
};

FuzzOp GenerateOp(Pcg32& rng) {
    uint32_t pick = 0;
    (void)rng.NextBound(100, pick);
    OpKind kind = OpKind::Spawn;
    if (pick < 20) {
        kind = OpKind::Spawn;
    } else if (pick < 28) {
        kind = OpKind::QueueDestroy;
    } else if (pick < 33) {
        kind = OpKind::DuplicateDestroy;
    } else if (pick < 40) {
        kind = OpKind::Commit;
    } else if (pick < 50) {
        kind = OpKind::AddExtra;
    } else if (pick < 57) {
        kind = OpKind::RemoveExtra;
    } else if (pick < 62) {
        kind = OpKind::BorrowMutateExtra;
    } else if (pick < 69) {
        kind = OpKind::SetLocal;
    } else if (pick < 79) {
        kind = OpKind::SetParent;
    } else if (pick < 84) {
        kind = OpKind::InjectCycle;
    } else if (pick < 89) {
        kind = OpKind::ReparentKeepWorld;
    } else if (pick < 92) {
        kind = OpKind::ReparentSingular;
    } else if (pick < 95) {
        kind = OpKind::ProbeStale;
    } else if (pick < 97) {
        kind = OpKind::CrossWorldProbe;
    } else if (pick < 98) {
        kind = OpKind::RecycleWorld;
    } else {
        kind = OpKind::SnapshotCheck;
    }
    FuzzOp op;
    op.kind = kind;
    op.worldSlot = static_cast<uint8_t>(rng.NextU32() & 3u);
    op.a = static_cast<uint16_t>(rng.NextU32() & 0xFFFFu);
    op.b = static_cast<uint16_t>(rng.NextU32() & 0xFFFFu);
    op.param = static_cast<int32_t>(rng.NextU32() % 201u) - 100;
    return op;
}

bool GenerateSequence(uint64_t seed, uint64_t stream, uint32_t count, Array<FuzzOp>& out) {
    out.Clear();
    if (!out.Reserve(count)) {
        return false;
    }
    Pcg32 rng(seed, stream);
    for (uint32_t i = 0; i < count; ++i) {
        if (!out.TryPushBack(GenerateOp(rng))) {
            return false;
        }
    }
    return true;
}

FailureInfo RunTrace(AllocatorContext harnessAlloc, Span<const FuzzOp> ops, bool injectFault,
                     OpCounters* outCounters = nullptr, uint64_t* outFingerprint = nullptr,
                     uint64_t* outAllocs = nullptr, uint64_t* outFrees = nullptr) {
    FailureInfo fail;
    Unique<FuzzRunner> runner = MakeUnique<FuzzRunner>(harnessAlloc, injectFault);
    if (!runner) {
        SetFailure(fail, 0, "FuzzRunner allocation failed");
        return fail;
    }
    for (size_t i = 0; i < ops.Size() && !fail.failed; ++i) {
        runner->Execute(ops[i], static_cast<uint32_t>(i), fail);
    }
    if (outCounters) {
        *outCounters = runner->Counters();
    }
    if (outFingerprint) {
        *outFingerprint = runner->ComputeFingerprint();
    }
    runner->TearDown();
    if (!fail.failed) {
        (void)runner->VerifyZeroLeaks(fail, static_cast<uint32_t>(ops.Size()));
    }
    if (outAllocs) {
        *outAllocs = runner->AllocTotal();
    }
    if (outFrees) {
        *outFrees = runner->FreeTotal();
    }
    return fail;
}

// Delta-debugging (ddmin) + 1-minimal sequence reducer over Foundation Array<FuzzOp>.
bool MinimizeSequence(AllocatorContext alloc, Span<const FuzzOp> initial, bool injectFault,
                      const char* targetReason, Array<FuzzOp>& reduced, uint32_t& evaluations) {
    reduced.Clear();
    if (!reduced.Reserve(initial.Size())) {
        return false;
    }
    for (size_t i = 0; i < initial.Size(); ++i) {
        if (!reduced.TryPushBack(initial[i])) {
            return false;
        }
    }
    evaluations = 0;

    auto reproduces = [&](Span<const FuzzOp> candidate) -> bool {
        ++evaluations;
        const FailureInfo f = RunTrace(alloc, candidate, injectFault);
        return f.failed && strcmp(f.reason, targetReason) == 0;
    };

    Array<FuzzOp> candidate(alloc);
    if (!candidate.Reserve(reduced.Size())) {
        return false;
    }

    size_t n = 2;
    while (reduced.Size() >= 2) {
        bool shrunk = false;
        const size_t len = reduced.Size();
        const size_t chunk = (len + n - 1) / n;

        // Try complements (remove chunk i) first — most effective for stateful command traces.
        for (size_t i = 0; i < n; ++i) {
            const size_t start = i * chunk;
            if (start >= len) {
                break;
            }
            const size_t end = (start + chunk < len) ? (start + chunk) : len;
            candidate.Clear();
            for (size_t j = 0; j < start; ++j) {
                (void)candidate.TryPushBack(reduced.Data()[j]);
            }
            for (size_t j = end; j < len; ++j) {
                (void)candidate.TryPushBack(reduced.Data()[j]);
            }
            if (!candidate.IsEmpty() && reproduces(candidate.AsSpan())) {
                reduced.Clear();
                for (size_t j = 0; j < candidate.Size(); ++j) {
                    (void)reduced.TryPushBack(candidate.Data()[j]);
                }
                n = (n > 2) ? (n - 1) : 2;
                shrunk = true;
                break;
            }
        }
        if (shrunk) {
            continue;
        }
        // Try single chunks.
        for (size_t i = 0; i < n; ++i) {
            const size_t start = i * chunk;
            if (start >= len) {
                break;
            }
            const size_t end = (start + chunk < len) ? (start + chunk) : len;
            candidate.Clear();
            for (size_t j = start; j < end; ++j) {
                (void)candidate.TryPushBack(reduced.Data()[j]);
            }
            if (!candidate.IsEmpty() && candidate.Size() < len && reproduces(candidate.AsSpan())) {
                reduced.Clear();
                for (size_t j = 0; j < candidate.Size(); ++j) {
                    (void)reduced.TryPushBack(candidate.Data()[j]);
                }
                n = 2;
                shrunk = true;
                break;
            }
        }
        if (shrunk) {
            continue;
        }
        if (n >= len) {
            break;
        }
        n = (n * 2 < len) ? (n * 2) : len;
    }

    // Final 1-minimal pass to guarantee no single op can be removed.
    bool changed = true;
    while (changed && reduced.Size() > 1) {
        changed = false;
        for (size_t idx = reduced.Size(); idx > 0; --idx) {
            const size_t skip = idx - 1;
            candidate.Clear();
            for (size_t j = 0; j < reduced.Size(); ++j) {
                if (j != skip) {
                    (void)candidate.TryPushBack(reduced.Data()[j]);
                }
            }
            if (reproduces(candidate.AsSpan())) {
                reduced.Clear();
                for (size_t j = 0; j < candidate.Size(); ++j) {
                    (void)reduced.TryPushBack(candidate.Data()[j]);
                }
                changed = true;
                break;
            }
        }
    }
    return true;
}

bool RunNegativeBoundaryChecks() {
    HeapAllocator alloc;
    // 1. EntityRegistry generation wraparound retires slot permanently.
    {
        EntityRegistry reg(4, PackWorld(1, kHighWorldGenStart), EntityHandle::kMaxGeneration);
        Result<EntityHandle> h0 = reg.Create();
        if (!h0 || h0.Value().Generation() != EntityHandle::kMaxGeneration) {
            fprintf(stderr, "FAIL boundary: max generation create\n");
            return false;
        }
        if (!reg.MarkPendingDestroy(h0.Value()) || !reg.CommitDestroyImmediate(h0.Value())) {
            fprintf(stderr, "FAIL boundary: max generation destroy\n");
            return false;
        }
        Result<EntityHandle> h1 = reg.Create();
        if (!h1 || h1.Value().Index() == h0.Value().Index()) {
            fprintf(stderr, "FAIL boundary: retired max-generation slot was reused\n");
            return false;
        }
    }
    // 2. External ComponentPool rejects add on reused slot if old component was not retired.
    {
        EntityRegistry reg(4, PackWorld(1, kHighWorldGenStart), 1);
        ComponentPool<ExtraComponent> pool(reg, alloc.Context());
        if (!pool.Reserve(4)) {
            return false;
        }
        EntityHandle a = reg.Create().Value();
        if (!pool.Add(a, {1, 1, 1})) {
            return false;
        }
        (void)reg.MarkPendingDestroy(a);
        (void)reg.CommitDestroyImmediate(a);
        EntityHandle b = reg.Create().Value();
        if (b.Index() != a.Index()) {
            return false;
        }
        Result<void> staleSlotAdd = pool.Add(b, {2, 2, 2});
        if (staleSlotAdd || staleSlotAdd.Code() != ErrorCode::InvalidState) {
            fprintf(stderr, "FAIL boundary: unretired external component slot not detected\n");
            return false;
        }
    }
    // 3. DeferredQueue dry-run atomicity: cyclic DeferParent aborts entire Commit batch.
    {
        WorldManager mgr(alloc.Context(), kSessionId, kHighWorldGenStart);
        WorldKey wk = mgr.Create().Value();
        SceneWorld* w = mgr.Find(wk);
        EntityHandle p = w->Spawn({1, 1}).Value();
        EntityHandle c = w->Spawn({1, 2}).Value();
        EntityHandle x = w->Spawn({1, 3}).Value();
        if (!w->SetParent(c, p)) {
            return false;
        }
        if (!w->Destroy({wk, x}) || !w->DeferParent({wk, p}, {wk, c})) {
            return false;
        }
        Result<void> badCommit = w->Commit();
        if (badCommit || badCommit.Code() != ErrorCode::CyclicDependency) {
            fprintf(stderr, "FAIL boundary: cyclic deferred batch did not fail Commit\n");
            return false;
        }
        if (!w->Entities().IsAlive(x) || w->Pending().Size() != 2) {
            fprintf(stderr, "FAIL boundary: failed Commit partially mutated world\n");
            return false;
        }
        if (!mgr.Stop(wk)) {
            return false;
        }
    }
    // 4. WP-04 2D component pools: set/get/capturePrev/auto-retire on entity destroy.
    {
        WorldManager mgr(alloc.Context(), kSessionId, kHighWorldGenStart);
        WorldKey wk = mgr.Create().Value();
        SceneWorld* w = mgr.Find(wk);
        if (!w || !w->Reserve2DComponents(8)) {
            fprintf(stderr, "FAIL boundary: Reserve2DComponents\n");
            return false;
        }
        EntityHandle e = w->Spawn({2, 1}, {10, {}}, Transform2D::Translation({4.0f, 8.0f})).Value();
        MetaComponent meta{};
        meta.kind = 7u;
        meta.flags = 3u;
        Sprite2DComponent sprite{};
        sprite.textureAssetId = 99u;
        sprite.blend = SpriteBlendMode2D::Additive;
        EntityPropsComponent props{};
        props.hp = 85;
        props.rotation = 0.5f;
        if (!w->SetMeta(e, meta) || !w->SetSprite2D(e, sprite) || !w->SetEntityProps(e, props) ||
            !w->CapturePrevTransforms()) {
            fprintf(stderr, "FAIL boundary: 2D component pool setup\n");
            return false;
        }
        if (!w->GetMeta(e) || w->GetMeta(e)->kind != 7u || !w->GetSprite2D(e) ||
            w->GetSprite2D(e)->textureAssetId != 99u || !w->GetEntityProps(e) || w->GetEntityProps(e)->hp != 85 ||
            !w->GetPrevTransform2D(e) || !w->GetPrevTransform2D(e)->valid) {
            fprintf(stderr, "FAIL boundary: 2D component readback mismatch\n");
            return false;
        }
        if (!w->Destroy({wk, e}) || !w->Commit()) {
            fprintf(stderr, "FAIL boundary: 2D entity destroy commit\n");
            return false;
        }
        if (w->MetaPool().Size() != 0 || w->Sprite2DPool().Size() != 0 || w->EntityPropsPool().Size() != 0 ||
            w->PrevTransform2DPool().Size() != 0) {
            fprintf(stderr, "FAIL boundary: 2D components not retired on entity destroy\n");
            return false;
        }
        // 5. WP-04 WorldManager concurrent WorldTicket slots (no overwrite).
        WorldTicket t[4]{};
        for (unsigned i = 0; i < 4; ++i) {
            Result<WorldTicket> r = mgr.BeginWorldRequest(wk, i + 1u);
            if (!r) {
                fprintf(stderr, "FAIL boundary: BeginWorldRequest %u\n", i);
                return false;
            }
            t[i] = r.Value();
        }
        if (mgr.ActiveWorldTicketCount(wk) != 4u) {
            fprintf(stderr, "FAIL boundary: ActiveWorldTicketCount mismatch\n");
            return false;
        }
        for (unsigned i = 0; i < 4; ++i) {
            if (!mgr.ValidateWorldTicket(t[i])) {
                fprintf(stderr, "FAIL boundary: earlier WorldTicket overwritten\n");
                return false;
            }
        }
        if (!mgr.CancelWorldTicket(t[1]) || mgr.ValidateWorldTicket(t[1]) || !mgr.ConsumeWorldTicket(t[0]) ||
            mgr.ActiveWorldTicketCount(wk) != 2u) {
            fprintf(stderr, "FAIL boundary: WorldTicket cancel/consume mismatch\n");
            return false;
        }
        if (!mgr.Stop(wk)) {
            return false;
        }
    }
    if (alloc.ActiveCount() != 0 || alloc.ActiveBytes() != 0) {
        fprintf(stderr, "FAIL boundary: allocator leak\n");
        return false;
    }
    return true;
}

void PrintOps(Span<const FuzzOp> ops) {
    printf("OPS_BEGIN %u\n", static_cast<unsigned>(ops.Size()));
    for (size_t i = 0; i < ops.Size(); ++i) {
        const FuzzOp& op = ops[i];
        printf("OP %u %u %u %u %d\n", static_cast<unsigned>(op.kind), static_cast<unsigned>(op.worldSlot),
               static_cast<unsigned>(op.a), static_cast<unsigned>(op.b), static_cast<int>(op.param));
    }
    printf("OPS_END\n");
}

bool ReadOpsFromStdin(Array<FuzzOp>& ops) {
    ops.Clear();
    if (!ops.Reserve(256)) {
        return false;
    }
    char line[128]{};
    while (fgets(line, static_cast<int>(sizeof(line)), stdin) != nullptr) {
        unsigned kind = 0;
        unsigned ws = 0;
        unsigned a = 0;
        unsigned b = 0;
        int param = 0;
        if (sscanf(line, "OP %u %u %u %u %d", &kind, &ws, &a, &b, &param) == 5) {
            if (ops.Size() == ops.Capacity()) {
                if (!ops.Reserve(ops.Capacity() * 2)) {
                    return false;
                }
            }
            FuzzOp op;
            op.kind = static_cast<OpKind>(kind & 15u);
            op.worldSlot = static_cast<uint8_t>(ws & 3u);
            op.a = static_cast<uint16_t>(a & 0xFFFFu);
            op.b = static_cast<uint16_t>(b & 0xFFFFu);
            op.param = static_cast<int32_t>(param);
            if (!ops.TryPushBack(op)) {
                return false;
            }
        }
    }
    return !ops.IsEmpty();
}

} // namespace
} // namespace nova::runtime_fuzz

int main(int argc, char** argv) {
    using namespace nova;
    using namespace nova::runtime_fuzz;

    uint64_t seed = UINT64_C(0x2026121500020501);
    uint64_t stream = UINT64_C(54);
    uint32_t opCount = 52000;
    bool selfTestReducer = false;
    bool replayStdin = false;
    bool injectFault = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = strtoull(argv[++i], nullptr, 0);
        } else if (strcmp(argv[i], "--stream") == 0 && i + 1 < argc) {
            stream = strtoull(argv[++i], nullptr, 0);
        } else if (strcmp(argv[i], "--ops") == 0 && i + 1 < argc) {
            opCount = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 0));
        } else if (strcmp(argv[i], "--self-test-reducer") == 0) {
            selfTestReducer = true;
        } else if (strcmp(argv[i], "--replay-stdin") == 0) {
            replayStdin = true;
        } else if (strcmp(argv[i], "--inject-fault") == 0) {
            injectFault = true;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            return 2;
        }
    }

    HeapAllocator harnessAlloc;

    if (replayStdin) {
        Array<FuzzOp> ops(harnessAlloc.Context());
        if (!ReadOpsFromStdin(ops)) {
            fprintf(stderr, "FAIL: no ops read from stdin\n");
            return 2;
        }
        OpCounters counters;
        uint64_t fp = 0;
        const FailureInfo f = RunTrace(harnessAlloc.Context(), ops.AsSpan(), injectFault, &counters, &fp);
        printf("REPLAY ops=%u inject_fault=%u failed=%u step=%u reason=%s fingerprint=%016llx\n",
               static_cast<unsigned>(ops.Size()), injectFault ? 1u : 0u, f.failed ? 1u : 0u, f.step,
               f.failed ? f.reason : "NONE", static_cast<unsigned long long>(fp));
        if (injectFault) {
            return f.failed ? 0 : 1;
        }
        return f.failed ? 1 : 0;
    }

    if (selfTestReducer) {
        Array<FuzzOp> ops(harnessAlloc.Context());
        if (!GenerateSequence(seed, stream, 2000, ops)) {
            fprintf(stderr, "FAIL: GenerateSequence OOM\n");
            return 1;
        }
        const FailureInfo initial = RunTrace(harnessAlloc.Context(), ops.AsSpan(), true);
        if (!initial.failed) {
            fprintf(stderr, "FAIL: synthetic fault did not trigger within 2000 ops\n");
            return 1;
        }
        const Span<const FuzzOp> prefix = ops.AsSpan().First(initial.step + 1);
        Array<FuzzOp> reduced(harnessAlloc.Context());
        uint32_t evals = 0;
        if (!MinimizeSequence(harnessAlloc.Context(), prefix, true, initial.reason, reduced, evals)) {
            fprintf(stderr, "FAIL: MinimizeSequence OOM\n");
            return 1;
        }
        const FailureInfo replayed = RunTrace(harnessAlloc.Context(), reduced.AsSpan(), true);
        if (!replayed.failed || strcmp(replayed.reason, initial.reason) != 0) {
            fprintf(stderr, "FAIL: minimized sequence did not reproduce exact fault\n");
            return 1;
        }
        if (reduced.Size() >= prefix.Size() || reduced.Size() > 16) {
            fprintf(stderr, "FAIL: reducer did not shrink sequence sufficiently (%u -> %u)\n",
                    static_cast<unsigned>(prefix.Size()), static_cast<unsigned>(reduced.Size()));
            return 1;
        }
        printf("REDUCER_PASS seed=0x%016llx initial_fail_step=%u prefix_len=%u minimized_len=%u evals=%u reason=%s\n",
               static_cast<unsigned long long>(seed), initial.step, static_cast<unsigned>(prefix.Size()),
               static_cast<unsigned>(reduced.Size()), evals, initial.reason);
        PrintOps(reduced.AsSpan());
        return 0;
    }

    if (!RunNegativeBoundaryChecks()) {
        return 1;
    }

    Array<FuzzOp> ops(harnessAlloc.Context());
    if (!GenerateSequence(seed, stream, opCount, ops)) {
        fprintf(stderr, "FAIL: GenerateSequence OOM\n");
        return 1;
    }

    OpCounters counters;
    uint64_t fp = 0;
    uint64_t allocs = 0;
    uint64_t frees = 0;
    const FailureInfo result = RunTrace(harnessAlloc.Context(), ops.AsSpan(), false, &counters, &fp, &allocs, &frees);
    if (result.failed) {
        fprintf(stderr, "FUZZ_FAIL seed=0x%016llx stream=%llu step=%u reason=%s\n",
                static_cast<unsigned long long>(seed), static_cast<unsigned long long>(stream), result.step,
                result.reason);
        Array<FuzzOp> reduced(harnessAlloc.Context());
        uint32_t evals = 0;
        if (MinimizeSequence(harnessAlloc.Context(), ops.AsSpan().First(result.step + 1), false, result.reason,
                             reduced, evals)) {
            PrintOps(reduced.AsSpan());
        }
        return 1;
    }

    printf("FUZZ02_PASS seed=0x%016llx stream=%llu ops=%llu fingerprint=%016llx "
           "spawns=%llu destroys=%llu commits=%llu add_extra=%llu rem_extra=%llu borrow_mut=%llu "
           "set_parent=%llu cycles_rej=%llu reparent_kw=%llu singular_rej=%llu stale_rej=%llu "
           "cross_world_rej=%llu dup_destroy_merged=%llu queue_full_rej=%llu recycles=%llu "
           "cascades=%llu snapshots=%llu factory_fail_rej=%llu allocs=%llu frees=%llu\n",
           static_cast<unsigned long long>(seed), static_cast<unsigned long long>(stream),
           static_cast<unsigned long long>(counters.total), static_cast<unsigned long long>(fp),
           static_cast<unsigned long long>(counters.byKind[static_cast<unsigned>(OpKind::Spawn)]),
           static_cast<unsigned long long>(counters.byKind[static_cast<unsigned>(OpKind::QueueDestroy)]),
           static_cast<unsigned long long>(counters.byKind[static_cast<unsigned>(OpKind::Commit)]),
           static_cast<unsigned long long>(counters.byKind[static_cast<unsigned>(OpKind::AddExtra)]),
           static_cast<unsigned long long>(counters.byKind[static_cast<unsigned>(OpKind::RemoveExtra)]),
           static_cast<unsigned long long>(counters.byKind[static_cast<unsigned>(OpKind::BorrowMutateExtra)]),
           static_cast<unsigned long long>(counters.byKind[static_cast<unsigned>(OpKind::SetParent)]),
           static_cast<unsigned long long>(counters.cyclesRejected),
           static_cast<unsigned long long>(counters.byKind[static_cast<unsigned>(OpKind::ReparentKeepWorld)]),
           static_cast<unsigned long long>(counters.singularRejected),
           static_cast<unsigned long long>(counters.staleRejected),
           static_cast<unsigned long long>(counters.crossWorldRejected),
           static_cast<unsigned long long>(counters.duplicateDestroysMerged),
           static_cast<unsigned long long>(counters.queueFullRejections),
           static_cast<unsigned long long>(counters.worldRecycles),
           static_cast<unsigned long long>(counters.cascadeDestroyed),
           static_cast<unsigned long long>(counters.snapshotsVerified),
           static_cast<unsigned long long>(counters.factoryFailuresRejected),
           static_cast<unsigned long long>(allocs), static_cast<unsigned long long>(frees));
    return 0;
}
