// Live-compiled MSVC C++20 (/std:c++20 /W4 /WX /permissive- /GR- /EHs-c-)
// NovaWorld stress & negative contract suite (ADR-0012 zero-STL, public headers only).
//
// Verifies against engine/scene/library/ (NovaWorld) and engine/library/ (NovaRuntime):
//   1. Cross-world & cross-runtime handle isolation (Read/Stage/Commit/Close)
//   2. Stale component, entity, collection, edit & snapshot rejection across slot reuse
//   3. Hierarchy cycle rejection, singular KeepWorld, local transform propagation and rollback
//   4. Partial Prefab rollback with zero active-set pollution & zero object/lease leaks
//   5. Moving one sprite across frames and viewports (partition separation, Painter vs TransparentDepth,
//      duplicate partition rejection, stale snapshot/frame rejection, failed DrawSink rollback)
//   6. High-churn stress loop + triple-layer zero-leak accounting (provider objects,
//      texture leases, global operator new/delete, and MSVC Debug CRT heap diff when enabled)

#include <nova/frame.hpp>
#include <nova/runtime.hpp>
#include <nova/world.hpp>
#include <nova/world_draw.hpp>
#include <nova/world_prefab.hpp>
#include <nova/world_resources.hpp>

#include <atomic>
#include <float.h>
#include <math.h>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(NOVA_CRT_LEAK_CHECK) && defined(_MSC_VER)
#include <crtdbg.h>
#endif

// ---------------------------------------------------------------------------
// Global C++ operator new/delete leak tracker (zero STL, C++20 sized/unsized)
// ---------------------------------------------------------------------------
namespace {
std::atomic<int64_t> gLiveNewBlocks{0};
std::atomic<int64_t> gTotalNewBlocks{0};

void* TrackedAlloc(size_t bytes) noexcept {
    const size_t n = bytes ? bytes : 1;
    void* ptr = malloc(n);
    if (ptr) {
        gLiveNewBlocks.fetch_add(1, std::memory_order_relaxed);
        gTotalNewBlocks.fetch_add(1, std::memory_order_relaxed);
    }
    return ptr;
}

void TrackedFree(void* ptr) noexcept {
    if (ptr) {
        gLiveNewBlocks.fetch_sub(1, std::memory_order_relaxed);
        free(ptr);
    }
}
} // namespace

void* operator new(size_t bytes) {
    return TrackedAlloc(bytes);
}
void* operator new(size_t bytes, const std::nothrow_t&) noexcept {
    return TrackedAlloc(bytes);
}
void* operator new[](size_t bytes) {
    return TrackedAlloc(bytes);
}
void* operator new[](size_t bytes, const std::nothrow_t&) noexcept {
    return TrackedAlloc(bytes);
}
void operator delete(void* ptr) noexcept {
    TrackedFree(ptr);
}
void operator delete(void* ptr, size_t) noexcept {
    TrackedFree(ptr);
}
void operator delete(void* ptr, const std::nothrow_t&) noexcept {
    TrackedFree(ptr);
}
void operator delete[](void* ptr) noexcept {
    TrackedFree(ptr);
}
void operator delete[](void* ptr, size_t) noexcept {
    TrackedFree(ptr);
}
void operator delete[](void* ptr, const std::nothrow_t&) noexcept {
    TrackedFree(ptr);
}

namespace {

using nova::FrameOpportunity;
using nova::FrameReport;
using nova::FrameToken;
using nova::FrameView;
using nova::FrameWork;
using nova::RuntimeConfig;
using nova::RuntimeInfo;
using nova::RuntimeState;
using nova::RuntimeToken;
using nova::Stage;
using nova::Status;
using namespace nova::world;

uint64_t gAssertions = 0;

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        ++gAssertions;                                                                                                 \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "WORLD_STRESS FAILED at line %d: %s\n", __LINE__, #__VA_ARGS__);                           \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

bool ExpectOutcome(Outcome got, Status expectedStatus, Reason expectedReason) noexcept {
    if (got.status == expectedStatus && got.reason == expectedReason) {
        return true;
    }
    fprintf(stderr,
            "  outcome mismatch: got(status=%u, reason=%u, idx=%u, field=%llu) "
            "expected(status=%u, reason=%u)\n",
            static_cast<unsigned>(got.status), static_cast<unsigned>(got.reason), got.index,
            static_cast<unsigned long long>(got.field), static_cast<unsigned>(expectedStatus),
            static_cast<unsigned>(expectedReason));
    return false;
}

#define OK_OUT(...) CHECK(ExpectOutcome((__VA_ARGS__), Status::Ok, Reason::None))
#define EXPECT_OUT(expr, st, rsn) CHECK(ExpectOutcome((expr), (st), (rsn)))

constexpr uint64_t kPrefabTypeId = 0xb500000000000002ULL;
constexpr uint64_t kSpriteType = 0x7100000000000001ULL; // single per entity: field 1=Texture, 2=Float32 opacity, 3=UInt32 tag
constexpr uint64_t kTagType = 0x7100000000000002ULL;    // multiple per entity: field 1=Entity target, 2=UInt32 code, 3=Float32 weight

constexpr TextureKey kTexRed{0xc300000000000101ULL, 1, 1, 0};
constexpr TextureKey kTexGreen{0xc300000000000102ULL, 2, 1, 0};
constexpr TextureKey kTexBlue{0xc300000000000103ULL, 3, 1, 0};
constexpr TextureKey kTexMissing{0xc300000000000999ULL, 9, 1, 0};

// ---------------------------------------------------------------------------
// Test Texture Resource Provider with strict lease accounting & fault injection
// ---------------------------------------------------------------------------
struct LeaseSlot {
    bool active = false;
    uint64_t id = 0;
    TextureKey key{};
    Version version{};
};

struct TestResources {
    static constexpr uint32_t kMaxLeases = 512;
    RuntimeToken runtime{};
    Version currentVersion{};
    LeaseSlot slots[kMaxLeases]{};
    uint64_t nextLease = 1;
    uint32_t liveLeases = 0;
    uint32_t totalAcquired = 0;
    uint32_t totalRetained = 0;
    uint32_t totalReleased = 0;
    uint32_t failAcquireAfter = UINT32_MAX;
    uint32_t acquireAttemptCount = 0;
    uint32_t failCheckAfter = UINT32_MAX;
    uint32_t checkAttemptCount = 0;
    uint32_t failRetainAfter = UINT32_MAX;
    uint32_t retainAttemptCount = 0;
    uint8_t pixelsRed[16]{255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255};
    uint8_t pixelsGreen[16]{0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255};
    uint8_t pixelsBlue[16]{0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255};

    void Init(RuntimeToken rt, uint8_t revByte, uint64_t mount = 1, uint64_t device = 1) noexcept {
        runtime = rt;
        currentVersion = {};
        currentVersion.runtime = rt;
        memset(currentVersion.revision, revByte, sizeof(currentVersion.revision));
        currentVersion.mount = mount;
        currentVersion.device = device;
        ResetFaults();
    }

    void ResetFaults() noexcept {
        failAcquireAfter = UINT32_MAX;
        acquireAttemptCount = 0;
        failCheckAfter = UINT32_MAX;
        checkAttemptCount = 0;
        failRetainAfter = UINT32_MAX;
        retainAttemptCount = 0;
    }

    bool KnownTexture(const TextureKey& key) const noexcept {
        return key == kTexRed || key == kTexGreen || key == kTexBlue;
    }

    const uint8_t* PixelsFor(const TextureKey& key) const noexcept {
        if (key == kTexRed) return pixelsRed;
        if (key == kTexGreen) return pixelsGreen;
        if (key == kTexBlue) return pixelsBlue;
        return nullptr;
    }

    Status AllocLease(const TextureKey& key, const Version& version, Binding& out) noexcept {
        for (uint32_t i = 0; i < kMaxLeases; ++i) {
            if (!slots[i].active) {
                slots[i].active = true;
                slots[i].id = nextLease++;
                slots[i].key = key;
                slots[i].version = version;
                ++liveLeases;
                out = {key, version, slots[i].id};
                return Status::Ok;
            }
        }
        return Status::Capacity;
    }

    LeaseSlot* FindLease(const Binding& binding) noexcept {
        if (!binding.lease) {
            return nullptr;
        }
        for (uint32_t i = 0; i < kMaxLeases; ++i) {
            if (slots[i].active && slots[i].id == binding.lease &&
                slots[i].key == binding.key && slots[i].version == binding.version) {
                return &slots[i];
            }
        }
        return nullptr;
    }

    Resources Table() noexcept {
        return {
            this,
            [](void* ctx, Version& out) noexcept -> Status {
                const auto& self = *static_cast<TestResources*>(ctx);
                out = self.currentVersion;
                return Status::Ok;
            },
            [](void* ctx, const TextureKey& key, const Version& version, Binding& out) noexcept -> Status {
                auto& self = *static_cast<TestResources*>(ctx);
                if (self.acquireAttemptCount++ >= self.failAcquireAfter) {
                    return Status::Unavailable;
                }
                if (version != self.currentVersion) {
                    return Status::Stale;
                }
                if (!self.KnownTexture(key)) {
                    return Status::Unavailable;
                }
                const Status st = self.AllocLease(key, version, out);
                if (st == Status::Ok) {
                    ++self.totalAcquired;
                }
                return st;
            },
            [](void* ctx, const Binding& src, Binding& out) noexcept -> Status {
                auto& self = *static_cast<TestResources*>(ctx);
                if (self.retainAttemptCount++ >= self.failRetainAfter) {
                    return Status::Unavailable;
                }
                const LeaseSlot* slot = self.FindLease(src);
                if (!slot) {
                    return Status::Stale;
                }
                const Status st = self.AllocLease(slot->key, slot->version, out);
                if (st == Status::Ok) {
                    ++self.totalRetained;
                }
                return st;
            },
            [](void* ctx, const Binding& src, TextureView& out) noexcept -> Status {
                auto& self = *static_cast<TestResources*>(ctx);
                const LeaseSlot* slot = self.FindLease(src);
                if (!slot) {
                    return Status::Stale;
                }
                const uint8_t* rgba = self.PixelsFor(slot->key);
                if (!rgba) {
                    return Status::Invalid;
                }
                out = {rgba, 16, 2, 2, 8, 0, 0, 2, 2};
                return Status::Ok;
            },
            [](void* ctx, const Binding& src, const Version& version) noexcept -> Status {
                auto& self = *static_cast<TestResources*>(ctx);
                if (self.checkAttemptCount++ >= self.failCheckAfter) {
                    return Status::Stale;
                }
                const LeaseSlot* slot = self.FindLease(src);
                if (!slot || slot->version != version || version != self.currentVersion) {
                    return Status::Stale;
                }
                return Status::Ok;
            },
            [](void* ctx, Binding& binding) noexcept {
                auto& self = *static_cast<TestResources*>(ctx);
                LeaseSlot* slot = self.FindLease(binding);
                if (slot) {
                    slot->active = false;
                    slot->id = 0;
                    --self.liveLeases;
                    ++self.totalReleased;
                }
                binding = {};
            },
        };
    }
};

// ---------------------------------------------------------------------------
// Test Component Provider with strict object accounting & fault injection
// ---------------------------------------------------------------------------
struct ProviderObject {
    static constexpr uint32_t kMaxFields = 4;
    Field fields[kMaxFields]{};
    uint32_t fieldCount = 0;
    uint64_t type = 0;
};

struct TestProvider {
    uint32_t liveObjects = 0;
    uint32_t totalPrepared = 0;
    uint32_t totalRetired = 0;
    uint32_t failPrepareAfter = UINT32_MAX;
    uint32_t prepareAttemptCount = 0;
    uint64_t forcedFailField = 2;

    void ResetFaults() noexcept {
        failPrepareAfter = UINT32_MAX;
        prepareAttemptCount = 0;
        forcedFailField = 2;
    }

    static bool ValidFieldForType(uint64_t type, const Field& f) noexcept {
        if (type == kSpriteType) {
            if (f.id == 1) return f.kind == FieldKind::Texture;
            if (f.id == 2) return f.kind == FieldKind::Float32 && isfinite(f.scalar) && f.scalar >= 0.0f && f.scalar <= 1.0f;
            if (f.id == 3) return f.kind == FieldKind::UInt32;
            return false;
        }
        if (type == kTagType) {
            if (f.id == 1) return f.kind == FieldKind::Entity;
            if (f.id == 2) return f.kind == FieldKind::UInt32;
            if (f.id == 3) return f.kind == FieldKind::Float32 && isfinite(f.scalar);
            return false;
        }
        return false;
    }

    Status Prepare(uint64_t type, const void* previous, const Field* fields, uint32_t count,
                   void*& fresh, uint64_t& failedField) noexcept {
        fresh = nullptr;
        failedField = 0;
        if (prepareAttemptCount++ >= failPrepareAfter) {
            failedField = forcedFailField;
            return Status::Invalid;
        }
        ProviderObject* obj = new (std::nothrow) ProviderObject{};
        if (!obj) {
            return Status::Capacity;
        }
        obj->type = type;
        if (previous) {
            const auto& prev = *static_cast<const ProviderObject*>(previous);
            obj->fieldCount = prev.fieldCount;
            for (uint32_t i = 0; i < prev.fieldCount; ++i) {
                obj->fields[i] = prev.fields[i];
            }
        } else if (type == kSpriteType) {
            // Default fields for Sprite: texture (required by caller), opacity=1.0, tag=0
            obj->fields[0] = {1, FieldKind::Texture, 0.0f, kTexRed, {}, 0};
            obj->fields[1] = {2, FieldKind::Float32, 1.0f, {}, {}, 0};
            obj->fields[2] = {3, FieldKind::UInt32, 0.0f, {}, {}, 0};
            obj->fieldCount = 3;
        } else if (type == kTagType) {
            obj->fields[0] = {2, FieldKind::UInt32, 0.0f, {}, {}, 0};
            obj->fields[1] = {3, FieldKind::Float32, 0.0f, {}, {}, 0};
            obj->fieldCount = 2;
        }

        for (uint32_t i = 0; i < count; ++i) {
            const Field& f = fields[i];
            if (!ValidFieldForType(type, f)) {
                failedField = f.id;
                delete obj;
                return Status::Invalid;
            }
            bool merged = false;
            for (uint32_t j = 0; j < obj->fieldCount; ++j) {
                if (obj->fields[j].id == f.id) {
                    obj->fields[j] = f;
                    merged = true;
                    break;
                }
            }
            if (!merged) {
                if (obj->fieldCount >= ProviderObject::kMaxFields) {
                    failedField = f.id;
                    delete obj;
                    return Status::Capacity;
                }
                obj->fields[obj->fieldCount++] = f;
            }
        }
        ++liveObjects;
        ++totalPrepared;
        fresh = obj;
        return Status::Ok;
    }

    static Status Read(void*, const void* obj, const Field*& outFields, uint32_t& outCount) noexcept {
        if (!obj) {
            return Status::Invalid;
        }
        const auto& p = *static_cast<const ProviderObject*>(obj);
        outFields = p.fields;
        outCount = p.fieldCount;
        return Status::Ok;
    }

    static void Retire(void* ctx, void* obj) noexcept {
        auto& self = *static_cast<TestProvider*>(ctx);
        if (obj) {
            --self.liveObjects;
            ++self.totalRetired;
            delete static_cast<ProviderObject*>(obj);
        }
    }

    void FillTypes(TypeOps (&ops)[2]) noexcept {
        ops[0] = {
            kSpriteType,
            false,
            this,
            [](void* c, const void* prev, const Field* f, uint32_t n, void*& out, uint64_t& ff) noexcept {
                return static_cast<TestProvider*>(c)->Prepare(kSpriteType, prev, f, n, out, ff);
            },
            &Read,
            &Retire,
        };
        ops[1] = {
            kTagType,
            true,
            this,
            [](void* c, const void* prev, const Field* f, uint32_t n, void*& out, uint64_t& ff) noexcept {
                return static_cast<TestProvider*>(c)->Prepare(kTagType, prev, f, n, out, ff);
            },
            &Read,
            &Retire,
        };
    }
};

// ---------------------------------------------------------------------------
// Harness binding one NovaRuntime + one NovaWorld Store via WorldService
// ---------------------------------------------------------------------------
struct WorldHost {
    RuntimeToken runtime{};
    TestProvider provider{};
    TestResources resources{};
    TypeOps types[2]{};
    ServiceConfig config{};
    bool ownsService = false;

    static Status Lifecycle(void* ctx, RuntimeToken rt, Stage stage) noexcept {
        auto& host = *static_cast<WorldHost*>(ctx);
        return WorldService(&host.config, rt, stage, host.ownsService);
    }

    bool StartHost(uint8_t revByte = 0x11) noexcept {
        provider.FillTypes(types);
        config = {};
        config.types = types;
        config.typeCount = 2;
        ownsService = false;

        RuntimeConfig rtCfg{this, &Lifecycle};
        CHECK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(RuntimeConfig), &rtCfg, runtime) == Status::Ok);
        resources.Init(runtime, revByte);
        config.resources = resources.Table();
        CHECK(nova::Start(runtime) == Status::Ok);
        CHECK(config.store != nullptr && ownsService);
        return true;
    }

    bool StopHost() noexcept {
        if (!runtime.generation) {
            return true;
        }
        RuntimeInfo info{};
        CHECK(nova::QueryRuntime(runtime, info) == Status::Ok);
        if (info.state != RuntimeState::Stopped) {
            const Status req = nova::RequestStop(runtime);
            CHECK(req == Status::Ok || req == Status::Pending);
            for (uint32_t i = 0; i < 64; ++i) {
                const Status p = nova::Pump(runtime);
                CHECK(p == Status::Ok || p == Status::Pending);
                CHECK(nova::QueryRuntime(runtime, info) == Status::Ok);
                if (info.state == RuntimeState::Stopped) {
                    break;
                }
            }
        }
        CHECK(info.state == RuntimeState::Stopped);
        CHECK(nova::Release(runtime) == Status::Ok);
        CHECK(config.store == nullptr && !ownsService);
        runtime = {};
        return true;
    }

    Store& GetStore() const noexcept { return *config.store; }
};

// ---------------------------------------------------------------------------
// In-memory NBL1 Prefab binary encoder (zero STL, deterministic little-endian)
// ---------------------------------------------------------------------------
struct Nbl1Builder {
    static constexpr uint32_t kMaxNodes = 8;
    static constexpr uint32_t kMaxComps = 16;
    static constexpr uint32_t kMaxFields = 32;

    struct NodeRec {
        uint64_t nodeId = 0;
        uint32_t firstComp = 0;
        uint32_t compCount = 0;
    };
    struct CompRec {
        uint64_t type = 0;
        uint32_t firstField = 0;
        uint32_t fieldCount = 0;
    };
    struct FieldRec {
        uint64_t id = 0;
        uint64_t target = 0;
        uint64_t value = 0;
        uint8_t kind = 0;
        uint8_t present = 0;
    };

    uint64_t guid = 0;
    NodeRec nodes[kMaxNodes]{};
    uint32_t nodeCount = 0;
    CompRec comps[kMaxComps]{};
    uint32_t compCount = 0;
    FieldRec fields[kMaxFields]{};
    uint32_t fieldCount = 0;
    uint8_t bytes[1024]{};
    uint32_t byteCount = 0;

    void Begin(uint64_t assetGuid) noexcept {
        guid = assetGuid;
        nodeCount = 0;
        compCount = 0;
        fieldCount = 0;
        byteCount = 0;
    }

    void AddNode(uint64_t nodeId) noexcept {
        nodes[nodeCount++] = {nodeId, compCount, 0};
    }

    void AddComponent(uint64_t type) noexcept {
        comps[compCount++] = {type, fieldCount, 0};
        ++nodes[nodeCount - 1].compCount;
    }

    void AddTextureField(uint64_t fieldId, const TextureKey& tex) noexcept {
        fields[fieldCount++] = {fieldId, tex.guid, tex.localId, 1, static_cast<uint8_t>(tex.hasLocalId)};
        ++comps[compCount - 1].fieldCount;
    }

    void AddChildInclude(uint64_t childPrefabGuid) noexcept {
        fields[fieldCount++] = {2, childPrefabGuid, 0, 2, 0};
        ++comps[compCount - 1].fieldCount;
    }

    void AddFloatField(uint64_t fieldId, float val) noexcept {
        uint32_t bits = 0;
        memcpy(&bits, &val, sizeof(bits));
        fields[fieldCount++] = {fieldId, 0, bits, 3, 0};
        ++comps[compCount - 1].fieldCount;
    }

    void AddUInt32Field(uint64_t fieldId, uint32_t val) noexcept {
        fields[fieldCount++] = {fieldId, 0, val, 4, 0};
        ++comps[compCount - 1].fieldCount;
    }

    static void Put32(uint8_t* p, uint32_t v) noexcept {
        p[0] = static_cast<uint8_t>(v & 0xffu);
        p[1] = static_cast<uint8_t>((v >> 8) & 0xffu);
        p[2] = static_cast<uint8_t>((v >> 16) & 0xffu);
        p[3] = static_cast<uint8_t>((v >> 24) & 0xffu);
    }

    static void Put64(uint8_t* p, uint64_t v) noexcept {
        Put32(p, static_cast<uint32_t>(v & 0xffffffffu));
        Put32(p + 4, static_cast<uint32_t>(v >> 32));
    }

    PrefabBlock Finish() noexcept {
        byteCount = 40 + 16 * nodeCount + 16 * compCount + 32 * fieldCount;
        memset(bytes, 0, byteCount);
        memcpy(bytes, "NBL1", 4);
        Put32(bytes + 4, 1u | (2u << 16));
        Put64(bytes + 8, guid);
        Put32(bytes + 16, byteCount);
        Put32(bytes + 20, 0);
        Put32(bytes + 24, nodeCount);
        Put32(bytes + 28, compCount);
        Put32(bytes + 32, fieldCount);
        Put32(bytes + 36, 0);

        uint8_t* cursor = bytes + 40;
        for (uint32_t i = 0; i < nodeCount; ++i) {
            Put64(cursor, nodes[i].nodeId);
            Put32(cursor + 8, nodes[i].firstComp);
            Put32(cursor + 12, nodes[i].compCount);
            cursor += 16;
        }
        for (uint32_t i = 0; i < compCount; ++i) {
            Put64(cursor, comps[i].type);
            Put32(cursor + 8, comps[i].firstField);
            Put32(cursor + 12, comps[i].fieldCount);
            cursor += 16;
        }
        for (uint32_t i = 0; i < fieldCount; ++i) {
            Put64(cursor, fields[i].id);
            Put64(cursor + 8, fields[i].target);
            Put64(cursor + 16, fields[i].value);
            cursor[24] = fields[i].kind;
            cursor[25] = fields[i].present;
            cursor += 32;
        }
        return {guid, bytes, byteCount};
    }
};

// Convenience helper: create an entity with optional parent/owner & one Sprite component.
bool SpawnSpriteEntity(Store& store, WorldRef world, EntityRef parent, CollectionRef owner, Matrix local,
                       TextureKey tex, float opacity, uint32_t tag, EntityRef& outEntity,
                       ComponentRef& outComp) noexcept {
    Edit edit{};
    OK_OUT(Begin(store, world, edit));
    Draft eDraft{};
    EntityDesc eDesc{};
    eDesc.owner.ref = owner;
    eDesc.parent.ref = parent;
    eDesc.local = local;
    OK_OUT(StageEntity(store, edit, eDesc, eDraft));

    const Field fields[3]{
        {1, FieldKind::Texture, 0.0f, tex, {}, 0},
        {2, FieldKind::Float32, opacity, {}, {}, 0},
        {3, FieldKind::UInt32, 0.0f, {}, {}, tag},
    };
    ComponentDesc cDesc{};
    cDesc.entity.draft = eDraft;
    cDesc.type = kSpriteType;
    cDesc.localId = 100 + tag;
    cDesc.fields = fields;
    cDesc.fieldCount = 3;
    Draft cDraft{};
    OK_OUT(StageComponent(store, edit, cDesc, cDraft));

    Published pub[2]{};
    uint32_t req = 0;
    OK_OUT(Commit(store, edit, pub, 2, req));
    CHECK(req == 2);
    outEntity = pub[0].entity;
    outComp = pub[1].component;
    return true;
}

// ---------------------------------------------------------------------------
// Suite 1: Cross-World & Cross-Runtime Handle Isolation
// ---------------------------------------------------------------------------
bool TestCrossWorldAndCrossRuntimeIsolation() noexcept {
    WorldHost host1{};
    WorldHost host2{};
    CHECK(host1.StartHost(0x11));
    CHECK(host2.StartHost(0x22));

    WorldRef wA{}, wB{}, wC{};
    OK_OUT(OpenWorld(host1.GetStore(), wA));
    OK_OUT(OpenWorld(host1.GetStore(), wB));
    OK_OUT(OpenWorld(host2.GetStore(), wC));
    CHECK(wA != wB && wA.store == wB.store && wA.store != wC.store);

    // Create collection + entity + component in each world
    CollectionRef colA{}, colB{}, colC{};
    EntityRef entA{}, entB{}, entC{};
    ComponentRef cmpA{}, cmpB{}, cmpC{};

    auto seedWorld = [](Store& store, WorldRef w, uint64_t asset, TextureKey tex,
                        CollectionRef& col, EntityRef& ent, ComponentRef& cmp) noexcept -> bool {
        Edit e{};
        OK_OUT(Begin(store, w, e));
        Draft dCol{}, dEnt{}, dCmp{};
        OK_OUT(StageCollection(store, e, asset, dCol));
        EntityDesc ed{};
        ed.owner.draft = dCol;
        ed.local = {1, 0, 10, 0, 1, 20};
        OK_OUT(StageEntity(store, e, ed, dEnt));
        const Field fs[2]{
            {1, FieldKind::Texture, 0.0f, tex, {}, 0},
            {2, FieldKind::Float32, 0.75f, {}, {}, 0},
        };
        ComponentDesc cd{{{}, dEnt}, kSpriteType, 10, fs, 2};
        OK_OUT(StageComponent(store, e, cd, dCmp));
        Published pub[3]{};
        uint32_t req = 0;
        OK_OUT(Commit(store, e, pub, 3, req));
        CHECK(req == 3);
        col = pub[0].collection;
        ent = pub[1].entity;
        cmp = pub[2].component;
        return true;
    };

    CHECK(seedWorld(host1.GetStore(), wA, 0xA001, kTexRed, colA, entA, cmpA));
    CHECK(seedWorld(host1.GetStore(), wB, 0xB001, kTexGreen, colB, entB, cmpB));
    CHECK(seedWorld(host2.GetStore(), wC, 0xC001, kTexBlue, colC, entC, cmpC));

    // Cross-runtime Read/Query/Begin rejected on host1 with wC/entC/cmpC
    WorldInfo info{};
    EXPECT_OUT(QueryWorld(host1.GetStore(), wC, info), Status::Invalid, Reason::WrongRuntime);
    EntityView ev{};
    EXPECT_OUT(ReadEntity(host1.GetStore(), entC, ev), Status::Invalid, Reason::WrongRuntime);
    ComponentView cv{};
    EXPECT_OUT(ReadComponent(host1.GetStore(), cmpC, cv), Status::Invalid, Reason::WrongRuntime);
    ComponentRef found{};
    EXPECT_OUT(FindSingle(host1.GetStore(), entC, kSpriteType, found), Status::Invalid, Reason::WrongRuntime);
    Edit badEdit{};
    EXPECT_OUT(Begin(host1.GetStore(), wC, badEdit), Status::Invalid, Reason::WrongRuntime);

    // Cross-world staging inside an Edit on wA must reject wB and wC handles on Commit
    WorldInfo beforeA{}, beforeB{};
    OK_OUT(QueryWorld(host1.GetStore(), wA, beforeA));
    OK_OUT(QueryWorld(host1.GetStore(), wB, beforeB));

    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        OK_OUT(StageTransform(host1.GetStore(), edit, {entB}, {}));
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, nullptr, 0, req), Status::Invalid, Reason::WrongWorld);
        OK_OUT(Discard(host1.GetStore(), edit));
    }

    // (a) StageParent with foreign child (wB) or foreign parent (wB / wC)
    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        OK_OUT(StageParent(host1.GetStore(), edit, {entA, {}}, {entB, {}}, ParentMode::KeepLocal));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, pub, 1, req), Status::Invalid, Reason::WrongWorld);
        OK_OUT(Discard(host1.GetStore(), edit));
    }
    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        OK_OUT(StageParent(host1.GetStore(), edit, {entB, {}}, {entA, {}}, ParentMode::KeepLocal));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, pub, 1, req), Status::Invalid, Reason::WrongWorld);
        OK_OUT(Discard(host1.GetStore(), edit));
    }
    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        OK_OUT(StageParent(host1.GetStore(), edit, {entA, {}}, {entC, {}}, ParentMode::KeepLocal));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, pub, 1, req), Status::Invalid, Reason::WrongRuntime);
        OK_OUT(Discard(host1.GetStore(), edit));
    }

    // (b) StageField / StageRemove(ComponentRef) / StageRemove(EntityRef) / StageUnload(CollectionRef) from wB in wA's edit
    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        OK_OUT(StageField(host1.GetStore(), edit, cmpB, {2, FieldKind::Float32, 0.2f}));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, pub, 1, req), Status::Invalid, Reason::WrongWorld);
        OK_OUT(Discard(host1.GetStore(), edit));
    }
    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        OK_OUT(StageRemove(host1.GetStore(), edit, cmpB));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, pub, 1, req), Status::Invalid, Reason::WrongWorld);
        OK_OUT(Discard(host1.GetStore(), edit));
    }
    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        OK_OUT(StageRemove(host1.GetStore(), edit, entB));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, pub, 1, req), Status::Invalid, Reason::WrongWorld);
        OK_OUT(Discard(host1.GetStore(), edit));
    }
    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        OK_OUT(StageUnload(host1.GetStore(), edit, colB));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, pub, 1, req), Status::Invalid, Reason::WrongWorld);
        OK_OUT(Discard(host1.GetStore(), edit));
    }

    // (c) Entity field pointing to foreign entity (wB) rejected with WrongWorld
    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        const Field refField{1, FieldKind::Entity, 0.0f, {}, {entB, {}}, 0};
        ComponentDesc cd{{entA, {}}, kTagType, 55, &refField, 1};
        Draft dc{};
        OK_OUT(StageComponent(host1.GetStore(), edit, cd, dc));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, pub, 1, req), Status::Invalid, Reason::WrongWorld);
        OK_OUT(Discard(host1.GetStore(), edit));
    }

    // (d) StageEntity with foreign owner collection (wB) rejected
    {
        Edit edit{};
        OK_OUT(Begin(host1.GetStore(), wA, edit));
        EntityDesc ed{};
        ed.owner.ref = colB;
        Draft de{};
        OK_OUT(StageEntity(host1.GetStore(), edit, ed, de));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(host1.GetStore(), edit, pub, 1, req), Status::Invalid, Reason::WrongWorld);
        OK_OUT(Discard(host1.GetStore(), edit));
    }

    // (e) Edit token cannot be used across stores or concurrently (only 1 edit per world)
    {
        Edit e1{}, e2{};
        OK_OUT(Begin(host1.GetStore(), wA, e1));
        EXPECT_OUT(Begin(host1.GetStore(), wA, e2), Status::Conflict, Reason::Busy);
        EXPECT_OUT(Discard(host2.GetStore(), e1), Status::Invalid, Reason::WrongRuntime);
        OK_OUT(Discard(host1.GetStore(), e1));
        EXPECT_OUT(Discard(host1.GetStore(), e1), Status::Stale, Reason::StaleEdit);
    }

    // Verify zero mutation on wA and wB
    WorldInfo afterA{}, afterB{};
    OK_OUT(QueryWorld(host1.GetStore(), wA, afterA));
    OK_OUT(QueryWorld(host1.GetStore(), wB, afterB));
    CHECK(afterA.revision == beforeA.revision && afterA.entities == beforeA.entities &&
          afterA.components == beforeA.components);
    CHECK(afterB.revision == beforeB.revision && afterB.entities == beforeB.entities &&
          afterB.components == beforeB.components);

    // Close wB: wB becomes StaleWorld while wA remains live and healthy
    OK_OUT(CloseWorld(host1.GetStore(), wB));
    EXPECT_OUT(QueryWorld(host1.GetStore(), wB, info), Status::Stale, Reason::StaleWorld);
    EXPECT_OUT(ReadEntity(host1.GetStore(), entB, ev), Status::Stale, Reason::StaleWorld);
    OK_OUT(ReadEntity(host1.GetStore(), entA, ev));
    CHECK(ev.ref == entA);

    OK_OUT(CloseWorld(host1.GetStore(), wA));
    OK_OUT(CloseWorld(host2.GetStore(), wC));
    CHECK(host1.provider.liveObjects == 0 && host1.resources.liveLeases == 0);
    CHECK(host2.provider.liveObjects == 0 && host2.resources.liveLeases == 0);
    CHECK(host1.StopHost());
    CHECK(host2.StopHost());
    return true;
}

// ---------------------------------------------------------------------------
// Suite 2: Stale Component, Entity, Collection & Snapshot Rejection + Slot Reuse
// ---------------------------------------------------------------------------
bool TestStaleHandlesAndSlotReuse() noexcept {
    WorldHost host{};
    CHECK(host.StartHost(0x33));
    Store& store = host.GetStore();

    WorldRef w{};
    OK_OUT(OpenWorld(store, w));

    // Create collection + entity + Sprite + 2 Tags
    CollectionRef col{};
    EntityRef ent{};
    ComponentRef sprite{}, tag1{}, tag2{};
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        Draft dCol{}, dEnt{}, dSp{}, dT1{}, dT2{};
        OK_OUT(StageCollection(store, edit, 0x5001, dCol));
        EntityDesc ed{{{}, dCol}, {}, {1, 0, 5, 0, 1, 7}, {}};
        OK_OUT(StageEntity(store, edit, ed, dEnt));
        const Field spFields[2]{{1, FieldKind::Texture, 0.0f, kTexRed, {}, 0}, {2, FieldKind::Float32, 0.9f}};
        OK_OUT(StageComponent(store, edit, {{{}, dEnt}, kSpriteType, 1, spFields, 2}, dSp));
        const Field t1Fields[1]{{2, FieldKind::UInt32, 0.0f, {}, {}, 101}};
        const Field t2Fields[1]{{2, FieldKind::UInt32, 0.0f, {}, {}, 202}};
        OK_OUT(StageComponent(store, edit, {{{}, dEnt}, kTagType, 2, t1Fields, 1}, dT1));
        OK_OUT(StageComponent(store, edit, {{{}, dEnt}, kTagType, 3, t2Fields, 1}, dT2));
        Published pub[5]{};
        uint32_t req = 0;
        OK_OUT(Commit(store, edit, pub, 5, req));
        CHECK(req == 5);
        col = pub[0].collection;
        ent = pub[1].entity;
        sprite = pub[2].component;
        tag1 = pub[3].component;
        tag2 = pub[4].component;
    }
    CHECK(host.provider.liveObjects == 3 && host.resources.liveLeases == 1);

    // Duplicate single-type component on same entity rejected with Duplicate
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        const Field spFields[1]{{1, FieldKind::Texture, 0.0f, kTexGreen, {}, 0}};
        Draft dDup{};
        OK_OUT(StageComponent(store, edit, {{ent, {}}, kSpriteType, 99, spFields, 1}, dDup));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, pub, 1, req), Status::Conflict, Reason::Duplicate);
        OK_OUT(Discard(store, edit));
    }

    // Remove tag1, verify StaleComponent, then create tag3 (reuses freed slot with generation+1)
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageRemove(store, edit, tag1));
        uint32_t req = 0;
        OK_OUT(Commit(store, edit, nullptr, 0, req));
        CHECK(req == 0);
    }
    CHECK(host.provider.liveObjects == 2);

    ComponentView cv{};
    EXPECT_OUT(ReadComponent(store, tag1, cv), Status::Stale, Reason::StaleComponent);
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageField(store, edit, tag1, {2, FieldKind::UInt32, 0.0f, {}, {}, 999}));
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, nullptr, 0, req), Status::Stale, Reason::StaleComponent);
        OK_OUT(Discard(store, edit));
    }
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageRemove(store, edit, tag1));
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, nullptr, 0, req), Status::Stale, Reason::StaleComponent);
        OK_OUT(Discard(store, edit));
    }

    // Slot reuse: new tag3 claims tag1's slot with incremented generation; tag1 MUST remain StaleComponent
    ComponentRef tag3{};
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        const Field f[1]{{2, FieldKind::UInt32, 0.0f, {}, {}, 303}};
        Draft dT3{};
        OK_OUT(StageComponent(store, edit, {{ent, {}}, kTagType, 4, f, 1}, dT3));
        Published pub[1]{};
        uint32_t req = 0;
        OK_OUT(Commit(store, edit, pub, 1, req));
        tag3 = pub[0].component;
    }
    CHECK(tag3.slot == tag1.slot && tag3.generation > tag1.generation);
    EXPECT_OUT(ReadComponent(store, tag1, cv), Status::Stale, Reason::StaleComponent);
    OK_OUT(ReadComponent(store, tag3, cv));
    CHECK(cv.ref == tag3);

    // Capture Snapshot, then unload collection & verify Snapshot preserves immutable view & lease!
    Snapshot snap{};
    OK_OUT(Capture(store, w, snap));
    CHECK(host.resources.liveLeases == 2); // live sprite + snapshot retained copy

    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageUnload(store, edit, col));
        uint32_t req = 0;
        OK_OUT(Commit(store, edit, nullptr, 0, req));
    }
    // Live entities/components unloaded, but Snapshot still owns its 1 lease!
    WorldInfo afterUnload{};
    OK_OUT(QueryWorld(store, w, afterUnload));
    CHECK(afterUnload.collections == 0 && afterUnload.entities == 0 && afterUnload.components == 0);
    CHECK(host.resources.liveLeases == 1);

    // Unloaded collection, entity, and component handles all reject as stale
    EntityView ev{};
    EXPECT_OUT(ReadEntity(store, ent, ev), Status::Stale, Reason::StaleEntity);
    EXPECT_OUT(ReadComponent(store, sprite, cv), Status::Stale, Reason::StaleComponent);
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageTransform(store, edit, {ent}, {}));
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, nullptr, 0, req), Status::Stale, Reason::StaleEntity);
        OK_OUT(Discard(store, edit));
        EXPECT_OUT(StageTransform(store, edit, {ent}, {}), Status::Stale, Reason::StaleEdit);
    }
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageUnload(store, edit, col));
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, nullptr, 0, req), Status::Stale, Reason::StaleCollection);
        OK_OUT(Discard(store, edit));
    }

    // Close World while Snapshot is held: Snapshot MUST remain readable until ReleaseSnapshot!
    OK_OUT(CloseWorld(store, w));
    SnapshotView sv{};
    OK_OUT(ReadSnapshot(store, snap, sv));
    CHECK(sv.info.entities == 1 && sv.info.components == 3 && sv.entities != nullptr && sv.components != nullptr);

    // RequestStop while Snapshot is held: Pump must return Pending until Snapshot is released!
    CHECK(nova::RequestStop(host.runtime) == Status::Ok);
    CHECK(nova::Pump(host.runtime) == Status::Pending);
    RuntimeInfo rtInfo{};
    CHECK(nova::QueryRuntime(host.runtime, rtInfo) == Status::Ok);
    CHECK(rtInfo.state == RuntimeState::Stopping);

    // Release Snapshot -> subsequent ReadSnapshot / ReleaseSnapshot return StaleSnapshot
    OK_OUT(ReleaseSnapshot(store, snap));
    EXPECT_OUT(ReadSnapshot(store, snap, sv), Status::Stale, Reason::StaleSnapshot);
    EXPECT_OUT(ReleaseSnapshot(store, snap), Status::Stale, Reason::StaleSnapshot);
    CHECK(host.resources.liveLeases == 0 && host.provider.liveObjects == 0);

    // Now Pump finishes drain & cleanup cleanly
    CHECK(host.StopHost());
    return true;
}

// ---------------------------------------------------------------------------
// Suite 3: Hierarchy Cycle Rejection & Singular KeepWorld Rejection
// ---------------------------------------------------------------------------
bool TestHierarchyCyclesAndSingularTransforms() noexcept {
    WorldHost host{};
    CHECK(host.StartHost(0x44));
    Store& store = host.GetStore();

    WorldRef w{};
    OK_OUT(OpenWorld(store, w));

    // Create a 16-node linear hierarchy chain: N0 -> N1 -> ... -> N15
    constexpr uint32_t kChainLen = 16;
    EntityRef chain[kChainLen]{};
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        Draft drafts[kChainLen]{};
        for (uint32_t i = 0; i < kChainLen; ++i) {
            EntityDesc desc{};
            if (i > 0) {
                desc.parent.draft = drafts[i - 1];
            }
            desc.local = {1.0f, 0.0f, 2.0f, 0.0f, 1.0f, 3.0f};
            OK_OUT(StageEntity(store, edit, desc, drafts[i]));
        }
        Published pub[kChainLen]{};
        uint32_t req = 0;
        OK_OUT(Commit(store, edit, pub, kChainLen, req));
        CHECK(req == kChainLen);
        for (uint32_t i = 0; i < kChainLen; ++i) {
            chain[i] = pub[i].entity;
        }
    }

    // Verify accumulated world translation at N15: (16 * 2, 16 * 3) = (32, 48)
    EntityView leafBefore{};
    OK_OUT(ReadEntity(store, chain[kChainLen - 1], leafBefore));
    CHECK(leafBefore.world.m02 == 32.0f && leafBefore.world.m12 == 48.0f);

    WorldInfo snapInfo{};
    OK_OUT(QueryWorld(store, w, snapInfo));

    // (a) Direct self-cycle: N0 -> N0
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageParent(store, edit, {chain[0], {}}, {chain[0], {}}, ParentMode::KeepLocal));
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, nullptr, 0, req), Status::Conflict, Reason::Cycle);
        OK_OUT(Discard(store, edit));
    }

    // (b) 2-hop cycle: N0 -> N1 (N1 already has parent N0)
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageParent(store, edit, {chain[0], {}}, {chain[1], {}}, ParentMode::KeepLocal));
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, nullptr, 0, req), Status::Conflict, Reason::Cycle);
        OK_OUT(Discard(store, edit));
    }

    // (c) 16-hop deep cycle: N0 -> N15
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageParent(store, edit, {chain[0], {}}, {chain[kChainLen - 1], {}}, ParentMode::KeepLocal));
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, nullptr, 0, req), Status::Conflict, Reason::Cycle);
        OK_OUT(Discard(store, edit));
    }

    // (d) Mixed draft + live cycle in one batch: create D0 under N15, then reparent N0 under D0
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        Draft d0{};
        EntityDesc ed{};
        ed.parent.ref = chain[kChainLen - 1];
        OK_OUT(StageEntity(store, edit, ed, d0));
        OK_OUT(StageParent(store, edit, {chain[0], {}}, {{}, d0}, ParentMode::KeepLocal));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, pub, 1, req), Status::Conflict, Reason::Cycle);
        OK_OUT(Discard(store, edit));
    }

    // (e) Non-finite matrix rejected (NaN and Infinity)
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        EntityDesc bad{};
        bad.local = {NAN, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
        Draft d{};
        OK_OUT(StageEntity(store, edit, bad, d));
        Published pub[1]{};
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, pub, 1, req), Status::Invalid, Reason::Field);
        OK_OUT(Discard(store, edit));
    }

    // (f) Singular parent matrix (det == 0) with ParentMode::KeepWorld rejected with Reason::Singular
    EntityRef singularParent{};
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        EntityDesc ed{};
        ed.local = {0.0f, 0.0f, 5.0f, 0.0f, 0.0f, 5.0f}; // det = 0
        Draft d{};
        OK_OUT(StageEntity(store, edit, ed, d));
        Published pub[1]{};
        uint32_t req = 0;
        OK_OUT(Commit(store, edit, pub, 1, req));
        singularParent = pub[0].entity;
    }
    {
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        OK_OUT(StageParent(store, edit, {chain[kChainLen - 1], {}}, {singularParent, {}}, ParentMode::KeepWorld));
        uint32_t req = 0;
        EXPECT_OUT(Commit(store, edit, nullptr, 0, req), Status::Invalid, Reason::Singular);
        OK_OUT(Discard(store, edit));
    }

    // Verify leaf world matrix & parent remained intact after all rejected cycle/singular attempts
    EntityView leafAfter{};
    OK_OUT(ReadEntity(store, chain[kChainLen - 1], leafAfter));
    CHECK(leafAfter.parent == chain[kChainLen - 2]);
    CHECK(leafAfter.world.m02 == 32.0f && leafAfter.world.m12 == 48.0f);

    WorldInfo afterInfo{};
    OK_OUT(QueryWorld(store, w, afterInfo));
    CHECK(afterInfo.entities == snapInfo.entities + 1); // only singularParent was committed

    // Reject each invalid update even if a later command would overwrite it.
    const Matrix invalid[]{{1, NAN, 0, 0, 1, 0}, {1, 0, 0, 0, 1, INFINITY}};
    Edit move{};
    uint32_t required = 0;
    for (const Matrix& bad : invalid) {
        OK_OUT(Begin(store, w, move));
        OK_OUT(StageTransform(store, move, {chain[0]}, {}));
        OK_OUT(StageTransform(store, move, {chain[1]}, bad));
        OK_OUT(StageTransform(store, move, {chain[1]}, {}));
        const Outcome failure = Commit(store, move, nullptr, 0, required);
        EXPECT_OUT(failure, Status::Invalid, Reason::Field);
        CHECK(failure.index == 1 && failure.origin.entity == chain[1]);
        OK_OUT(Discard(store, move));
    }

    // All locals are finite, but the first child's translation would overflow.
    OK_OUT(Begin(store, w, move));
    OK_OUT(StageTransform(store, move, {chain[0]}, {FLT_MAX, 0, 0, 0, 1, 0}));
    OK_OUT(StageTransform(store, move, {singularParent}, {}));
    const Outcome overflow = Commit(store, move, nullptr, 0, required);
    EXPECT_OUT(overflow, Status::Invalid, Reason::Field);
    CHECK(overflow.index == 0 && overflow.origin.entity == chain[1]);
    OK_OUT(Discard(store, move));
    WorldInfo rolledBack{};
    OK_OUT(QueryWorld(store, w, rolledBack));
    CHECK(rolledBack.revision == afterInfo.revision);
    OK_OUT(ReadEntity(store, chain[kChainLen - 1], leafAfter));
    CHECK(leafAfter.world.m02 == 32 && leafAfter.world.m12 == 48);

    // Rotate the root, then detach the leaf with KeepWorld in the same edit.
    // Its new world position is (100, 20) + rotate90(15 * (2, 3)).
    OK_OUT(Begin(store, w, move));
    OK_OUT(StageTransform(store, move, {chain[0]}, {0, -1, 100, 1, 0, 20}));
    OK_OUT(StageParent(store, move, {chain[kChainLen - 1]}, {}, ParentMode::KeepWorld));
    Draft child{};
    OK_OUT(StageEntity(store, move, {{}, {chain[0]}}, child));
    OK_OUT(StageTransform(store, move, {{}, child}, {1, 0, 7, 0, 1, 9}));
    Published created{};
    EXPECT_OUT(Commit(store, move, nullptr, 0, required), Status::Capacity, Reason::Capacity);
    CHECK(required == 1);
    OK_OUT(ReadEntity(store, chain[kChainLen - 1], leafAfter));
    CHECK(leafAfter.world.m02 == 32 && leafAfter.parent == chain[kChainLen - 2]);
    OK_OUT(Commit(store, move, &created, 1, required));
    CHECK(created.draft == child && required == 1);
    OK_OUT(ReadEntity(store, chain[kChainLen - 1], leafAfter));
    CHECK(leafAfter.parent == EntityRef{} && leafAfter.local.m02 == 55 && leafAfter.local.m12 == 50);
    CHECK(leafAfter.world.m01 == -1 && leafAfter.world.m10 == 1);
    EntityView added{};
    OK_OUT(ReadEntity(store, created.entity, added));
    CHECK(added.parent == chain[0] && added.local.m02 == 7 && added.local.m12 == 9);
    CHECK(added.world.m02 == 91 && added.world.m12 == 27);

    // Translate first, then invert the linear part. Subtracting two rounded
    // inverse translations here changes the world position by eight pixels.
    const EntityRef parent = chain[0], leaf = chain[kChainLen - 1];
    OK_OUT(Begin(store, w, move));
    OK_OUT(StageTransform(store, move, {parent}, {5, 0, 100000000, 0, 1, 0}));
    OK_OUT(StageTransform(store, move, {leaf}, {1, 0, 100000024, 0, 1, 0}));
    OK_OUT(StageParent(store, move, {leaf}, {parent}, ParentMode::KeepWorld));
    OK_OUT(Commit(store, move, nullptr, 0, required));
    OK_OUT(ReadEntity(store, leaf, leafAfter));
    CHECK(leafAfter.parent == parent && leafAfter.world.m02 == 100000024);

    // Reasserting the same parent must preserve the precise local translation,
    // even if a large world origin had hidden a fraction in the displayed pose.
    OK_OUT(Begin(store, w, move));
    OK_OUT(StageTransform(store, move, {leaf}, {1, 0, 5, 0, 1, 0}));
    OK_OUT(StageParent(store, move, {leaf}, {parent}, ParentMode::KeepWorld));
    OK_OUT(StageTransform(store, move, {parent}, {5, 0, 0, 0, 1, 0}));
    OK_OUT(Commit(store, move, nullptr, 0, required));
    OK_OUT(ReadEntity(store, leaf, leafAfter));
    CHECK(leafAfter.local.m02 == 5 && leafAfter.world.m02 == 25);

    // A later local write must not hide overflow during reparenting.
    OK_OUT(Begin(store, w, move));
    OK_OUT(StageTransform(store, move, {singularParent}, {0.5f, 0, 0, 0, 1, 0}));
    OK_OUT(StageTransform(store, move, {leaf}, {1, 0, FLT_MAX / 8, 0, 1, 0}));
    OK_OUT(StageParent(store, move, {leaf}, {singularParent}, ParentMode::KeepWorld));
    OK_OUT(StageTransform(store, move, {leaf}, {}));
    const Outcome localOverflow = Commit(store, move, nullptr, 0, required);
    EXPECT_OUT(localOverflow, Status::Invalid, Reason::Field);
    CHECK(localOverflow.index == 2 && localOverflow.origin.entity == leaf);
    OK_OUT(Discard(store, move));
    OK_OUT(ReadEntity(store, leaf, leafAfter));
    CHECK(leafAfter.parent == parent && leafAfter.local.m02 == 5 && leafAfter.world.m02 == 25);

    OK_OUT(CloseWorld(store, w));
    CHECK(host.provider.liveObjects == 0 && host.resources.liveLeases == 0);
    CHECK(host.StopHost());
    return true;
}

// ---------------------------------------------------------------------------
// Suite 4: Partial Prefab Rollback with Zero Active-Set Pollution
// ---------------------------------------------------------------------------
bool TestPartialPrefabRollbackAndZeroPollution() noexcept {
    WorldHost host{};
    CHECK(host.StartHost(0x55));
    Store& store = host.GetStore();

    WorldRef w{};
    OK_OUT(OpenWorld(store, w));

    // Seed one pre-existing live entity so we can assert zero active-set pollution!
    EntityRef baselineEnt{};
    ComponentRef baselineCmp{};
    CHECK(SpawnSpriteEntity(store, w, {}, {}, {1, 0, 100, 0, 1, 200}, kTexBlue, 1.0f, 1, baselineEnt, baselineCmp));

    WorldInfo baselineInfo{};
    OK_OUT(QueryWorld(store, w, baselineInfo));
    CHECK(baselineInfo.collections == 0 && baselineInfo.entities == 1 && baselineInfo.components == 1);
    const uint32_t baseObjects = host.provider.liveObjects;
    const uint32_t baseLeases = host.resources.liveLeases;
    CHECK(baseObjects == 1 && baseLeases == 1);

    // Construct a 2-block NBL1 Prefab hierarchy:
    //   Root block (0xD001): node 1 (entity) + node 10 (marker including Child 0xD002) + node 20 (marker including Child 0xD002)
    //   Child block (0xD002): node 2 (entity with Sprite component)
    constexpr uint64_t kRootAsset = 0xd000000000000001ULL;
    constexpr uint64_t kChildAsset = 0xd000000000000002ULL;

    Nbl1Builder rootBlk{};
    rootBlk.Begin(kRootAsset);
    rootBlk.AddNode(1);
    rootBlk.AddComponent(kPrefabTypeId);
    rootBlk.AddComponent(kSpriteType);
    rootBlk.AddTextureField(1, kTexRed);
    rootBlk.AddFloatField(2, 0.8f);
    rootBlk.AddUInt32Field(3, 10);
    rootBlk.AddNode(10);
    rootBlk.AddComponent(kPrefabTypeId);
    rootBlk.AddChildInclude(kChildAsset);
    rootBlk.AddNode(20);
    rootBlk.AddComponent(kPrefabTypeId);
    rootBlk.AddChildInclude(kChildAsset);
    const PrefabBlock bRoot = rootBlk.Finish();

    Nbl1Builder childBlk{};
    childBlk.Begin(kChildAsset);
    childBlk.AddNode(2);
    childBlk.AddComponent(kPrefabTypeId);
    childBlk.AddComponent(kSpriteType);
    childBlk.AddTextureField(1, kTexGreen);
    childBlk.AddFloatField(2, 0.5f);
    childBlk.AddUInt32Field(3, 20);
    const PrefabBlock bChild = childBlk.Finish();

    const uint64_t siteLeft[1]{10};
    const uint64_t siteRight[1]{20};
    const Origin oRoot{kRootAsset, kRootAsset, 1, nullptr, 0};
    const Origin oMarkL{kRootAsset, kRootAsset, 10, nullptr, 0};
    const Origin oChildL{kRootAsset, kChildAsset, 2, siteLeft, 1};
    const Origin oMarkR{kRootAsset, kRootAsset, 20, nullptr, 0};
    const Origin oChildR{kRootAsset, kChildAsset, 2, siteRight, 1};

    const PrefabBlock blocks[2]{bRoot, bChild};
    const PrefabNode nodes[5]{
        {oRoot, {}, {}, {1, 0, 5, 0, 1, 0}, false},
        {oMarkL, {}, {}, {}, true},
        {oChildL, oRoot, {}, {1, 0, 10, 0, 1, 0}, false},
        {oMarkR, {}, {}, {}, true},
        {oChildR, oRoot, {}, {1, 0, -10, 0, 1, 0}, false},
    };
    // Repeat placements of the same block component (kChildAsset, node=2, kSpriteType)
    // must share one stable localId (12).
    const PrefabValue tagFieldL{{1, FieldKind::Entity}, oChildR};
    const PrefabComponent comps[4]{
        {oRoot, kSpriteType, 11, PrefabSource::Component},
        {oChildL, kSpriteType, 12, PrefabSource::Component},
        {oChildR, kSpriteType, 12, PrefabSource::Component},
        {oChildL, kTagType, 14, PrefabSource::Attached, 0, &tagFieldL, 1},
    };
    const PrefabOverride overrides[2]{
        {oChildR, kSpriteType, 12, PrefabLayer::Placement, {{2, FieldKind::Float32, 0.6f}}},
        {oChildR, kSpriteType, 12, PrefabLayer::Argument, {{2, FieldKind::Float32, 0.25f}}},
    };
    const PrefabRequest req{kRootAsset, blocks, 2, nodes, 5, comps, 4, overrides, 2};

    auto assertZeroPollution = [&]() noexcept -> bool {
        WorldInfo now{};
        OK_OUT(QueryWorld(store, w, now));
        CHECK(now.collections == baselineInfo.collections && now.entities == baselineInfo.entities &&
              now.components == baselineInfo.components && now.revision == baselineInfo.revision);
        CHECK(host.provider.liveObjects == baseObjects);
        CHECK(host.resources.liveLeases == baseLeases);
        EntityView ev{};
        OK_OUT(ReadEntity(store, baselineEnt, ev));
        CHECK(ev.world.m02 == 100.0f && ev.world.m12 == 200.0f);
        return true;
    };

    // (a) Mid-batch provider prepare failure on 3rd component (after 1st and 2nd succeeded + acquired leases!)
    {
        host.provider.ResetFaults();
        host.resources.ResetFaults();
        host.provider.failPrepareAfter = 2; // let comps[0], comps[1] succeed; fail comps[2]
        host.provider.forcedFailField = 2;

        Edit edit{};
        PrefabLocation loc{};
        OK_OUT(PreparePrefab(store, w, req, edit, loc));
        Published pub[8]{};
        uint32_t needed = 0;
        const Outcome res = Commit(store, edit, pub, 8, needed);
        EXPECT_OUT(res, Status::Invalid, Reason::Field);
        CHECK(res.field == 2);
        const PrefabLocation blamed = LocatePrefab(req, res);
        CHECK(blamed.origin.asset == kChildAsset && blamed.localId == 12 && blamed.field == 2);
        OK_OUT(Discard(store, edit));
        host.provider.ResetFaults();
        CHECK(assertZeroPollution());
    }

    // (b) Mid-batch texture acquire failure on 2nd texture lease (after 1st lease succeeded!)
    {
        host.provider.ResetFaults();
        host.resources.ResetFaults();
        host.resources.failAcquireAfter = 1; // 1st acquire succeeds, 2nd fails

        Edit edit{};
        PrefabLocation loc{};
        OK_OUT(PreparePrefab(store, w, req, edit, loc));
        Published pub[8]{};
        uint32_t needed = 0;
        const Outcome res = Commit(store, edit, pub, 8, needed);
        EXPECT_OUT(res, Status::Unavailable, Reason::Resource);
        OK_OUT(Discard(store, edit));
        host.resources.ResetFaults();
        CHECK(assertZeroPollution());
    }

    // (c) Late Resources::check validation failure (all 3 leases acquire, then 3rd check fails!)
    {
        host.provider.ResetFaults();
        host.resources.ResetFaults();
        host.resources.failCheckAfter = 2;

        Edit edit{};
        PrefabLocation loc{};
        OK_OUT(PreparePrefab(store, w, req, edit, loc));
        Published pub[8]{};
        uint32_t needed = 0;
        const Outcome res = Commit(store, edit, pub, 8, needed);
        EXPECT_OUT(res, Status::Stale, Reason::Resource);
        OK_OUT(Discard(store, edit));
        host.resources.ResetFaults();
        CHECK(assertZeroPollution());
    }

    // (d) PreparePrefab negative rejections: truncated block, duplicate override layer, cyclic prefab inclusion
    {
        PrefabBlock badBlocks[2]{bRoot, bChild};
        badBlocks[1].byteCount = 20; // truncated header
        PrefabRequest badReq = req;
        badReq.blocks = badBlocks;
        Edit edit{};
        PrefabLocation loc{};
        EXPECT_OUT(PreparePrefab(store, w, badReq, edit, loc), Status::Invalid, Reason::Field);
        CHECK(edit == Edit{});
        CHECK(assertZeroPollution());
    }
    {
        PrefabOverride dupOv[2]{
            {oChildR, kSpriteType, 12, PrefabLayer::Argument, {{2, FieldKind::Float32, 0.4f}}},
            {oChildR, kSpriteType, 12, PrefabLayer::Argument, {{2, FieldKind::Float32, 0.5f}}},
        };
        PrefabRequest badReq = req;
        badReq.overrides = dupOv;
        badReq.overrideCount = 2;
        Edit edit{};
        PrefabLocation loc{};
        EXPECT_OUT(PreparePrefab(store, w, badReq, edit, loc), Status::Conflict, Reason::Duplicate);
        CHECK(assertZeroPollution());
    }
    {
        // Divergent localId across repeat placements of the same block component rejected as Ambiguous
        PrefabComponent badComps[4]{comps[0], comps[1], comps[2], comps[3]};
        badComps[2].localId = 13;
        PrefabRequest badReq = req;
        badReq.components = badComps;
        badReq.overrides = nullptr;
        badReq.overrideCount = 0;
        Edit edit{};
        PrefabLocation loc{};
        EXPECT_OUT(PreparePrefab(store, w, badReq, edit, loc), Status::Conflict, Reason::Ambiguous);
        CHECK(assertZeroPollution());
    }
    {
        // Cyclic Prefab inclusion: A includes B, B includes A
        constexpr uint64_t kCycA = 0xd100000000000001ULL;
        constexpr uint64_t kCycB = 0xd100000000000002ULL;
        Nbl1Builder bA{}, bB{};
        bA.Begin(kCycA);
        bA.AddNode(1);
        bA.AddComponent(kPrefabTypeId);
        bA.AddChildInclude(kCycB);
        bB.Begin(kCycB);
        bB.AddNode(1);
        bB.AddComponent(kPrefabTypeId);
        bB.AddChildInclude(kCycA);
        const PrefabBlock cycBlocks[2]{bA.Finish(), bB.Finish()};
        const uint64_t s1[1]{1};
        const PrefabNode cycNodes[2]{
            {{kCycA, kCycA, 1}, {}, {}, {}, true},
            {{kCycA, kCycB, 1, s1, 1}, {}, {}, {}, true},
        };
        const PrefabRequest cycReq{kCycA, cycBlocks, 2, cycNodes, 2, nullptr, 0, nullptr, 0};
        Edit edit{};
        PrefabLocation loc{};
        EXPECT_OUT(PreparePrefab(store, w, cycReq, edit, loc), Status::Conflict, Reason::Cycle);
        CHECK(assertZeroPollution());
    }

    // (e) PreparePrefab + Discard leaves zero pollution
    {
        Edit edit{};
        PrefabLocation loc{};
        OK_OUT(PreparePrefab(store, w, req, edit, loc));
        OK_OUT(Discard(store, edit));
        CHECK(assertZeroPollution());
    }

    // (f) Clean PreparePrefab + Capacity retry + Commit succeeds and populates exact active set
    {
        Edit edit{};
        PrefabLocation loc{};
        OK_OUT(PreparePrefab(store, w, req, edit, loc));
        Published smallBuf[2]{};
        uint32_t needed = 0;
        EXPECT_OUT(Commit(store, edit, smallBuf, 2, needed), Status::Capacity, Reason::Capacity);
        CHECK(needed == 8); // 1 collection + 3 non-marker entities + 4 components
        CHECK(assertZeroPollution()); // edit still uncommitted!

        Published fullBuf[8]{};
        needed = 0;
        OK_OUT(Commit(store, edit, fullBuf, 8, needed));
        CHECK(needed == 8);
        // Check world positions: root=(5,0), childL=(15,0), childR=(-5,0)
        EntityView evRoot{}, evL{}, evR{};
        OK_OUT(ReadEntity(store, fullBuf[1].entity, evRoot));
        OK_OUT(ReadEntity(store, fullBuf[2].entity, evL));
        OK_OUT(ReadEntity(store, fullBuf[3].entity, evR));
        CHECK(evRoot.world.m02 == 5.0f && evL.world.m02 == 15.0f && evR.world.m02 == -5.0f);
        // Check Argument override (0.25f) won over Placement override (0.6f) on childR Sprite
        ComponentView cvR{};
        OK_OUT(ReadComponent(store, fullBuf[6].component, cvR));
        bool foundOpacity = false;
        for (uint32_t i = 0; i < cvR.fieldCount; ++i) {
            if (cvR.fields[i].id == 2) {
                CHECK(cvR.fields[i].scalar == 0.25f);
                foundOpacity = true;
            }
        }
        CHECK(foundOpacity);
        // Check forward entity reference on childL Tag points to childR
        ComponentView cvTag{};
        OK_OUT(ReadComponent(store, fullBuf[7].component, cvTag));
        bool foundEntityRef = false;
        for (uint32_t i = 0; i < cvTag.fieldCount; ++i) {
            if (cvTag.fields[i].id == 1) {
                CHECK(cvTag.fields[i].kind == FieldKind::Entity && cvTag.fields[i].target.ref == fullBuf[3].entity);
                foundEntityRef = true;
            }
        }
        CHECK(foundEntityRef);
    }

    OK_OUT(CloseWorld(store, w));
    CHECK(host.provider.liveObjects == 0 && host.resources.liveLeases == 0);
    CHECK(host.StopHost());
    return true;
}

// ---------------------------------------------------------------------------
// Suite 5: Multi-Viewport Isolation in SubmitDraws
// ---------------------------------------------------------------------------
struct DrawAudit {
    uint32_t calls = 0;
    Status returnStatus = Status::Ok;
    uint32_t viewCount = 0;
    uint32_t recordCount = 0;
    uint32_t runCount = 0;
    DrawPartition views[4]{};
    uint64_t recordTags[16]{};
    uint64_t recordStableOrders[16]{};
    float recordDepths[16]{};
    float recordWorldX[16]{};

    static Status Sink(void* ctx, const DrawFrame& frame) noexcept {
        auto& self = *static_cast<DrawAudit*>(ctx);
        ++self.calls;
        if (self.returnStatus != Status::Ok) {
            return self.returnStatus;
        }
        self.viewCount = frame.viewCount;
        self.recordCount = frame.recordCount;
        self.runCount = frame.runCount;
        for (uint32_t v = 0; v < frame.viewCount && v < 4; ++v) {
            self.views[v] = frame.views[v];
        }
        for (uint32_t r = 0; r < frame.recordCount && r < 16; ++r) {
            self.recordTags[r] = frame.records[r].style.tag;
            self.recordStableOrders[r] = frame.records[r].stableOrder;
            self.recordDepths[r] = frame.records[r].style.depth;
            self.recordWorldX[r] = frame.records[r].transform.m02;
        }
        return Status::Ok;
    }
};

bool TestMultiViewportDrawIsolation() noexcept {
    WorldHost host{};
    CHECK(host.StartHost(0x66));
    Store& store = host.GetStore();

    WorldRef wA{}, wB{};
    OK_OUT(OpenWorld(store, wA));
    OK_OUT(OpenWorld(store, wB));

    EntityRef eA{}, eB{};
    ComponentRef cA{}, cB{};
    CHECK(SpawnSpriteEntity(store, wA, {}, {}, {1, 0, 11.0f, 0, 1, 0}, kTexRed, 0.8f, 1, eA, cA));
    CHECK(SpawnSpriteEntity(store, wB, {}, {}, {1, 0, 22.0f, 0, 1, 0}, kTexGreen, 0.6f, 2, eB, cB));

    Snapshot snapA{}, snapB{}, staleSnap{};
    OK_OUT(Capture(store, wA, snapA));
    OK_OUT(Capture(store, wB, snapB));
    OK_OUT(Capture(store, wA, staleSnap));
    OK_OUT(ReleaseSnapshot(store, staleSnap));

    // Acquire one direct-draw lease on current version
    Binding directLease{};
    CHECK(host.resources.Table().acquire(host.resources.Table().context, kTexBlue, host.resources.currentVersion,
                                         directLease) == Status::Ok);
    const uint32_t leasesBeforeSubmit = host.resources.liveLeases;

    // SubmitDraws requires InFrame state (must be called from FrameWork::submit)
    struct SubmitCtx {
        Store* store = nullptr;
        TestResources* resources = nullptr;
        Snapshot snapA{};
        Snapshot snapB{};
        Snapshot staleSnap{};
        ComponentRef cA{};
        ComponentRef cB{};
        Binding directLease{};
        uint32_t leasesBeforeSubmit = 0;
        bool passed = false;
        float expectedX = 11.0f;
    } sctx{&store, &host.resources, snapA, snapB, staleSnap, cA, cB, directLease, leasesBeforeSubmit, false};

    auto submitCb = [](void* raw, FrameToken token) noexcept -> Status {
        auto& ctx = *static_cast<SubmitCtx*>(raw);
        uint8_t buildId[32]{};
        memset(buildId, 0xAB, sizeof(buildId));

        // Viewport 1 (target 101, pass 0): Painter order with SceneDraw(wA) + DirectDraw
        const DirectDraw d1{{1, 0, 33.0f, 0, 1, 0}, ctx.directLease, {1002, 0xffffffffu, 0.0f}};
        DrawSpan vp1Spans[2]{};
        vp1Spans[0].group = {1, 0, 1, 0, 0, 0, DrawOrder::Painter};
        vp1Spans[0].scene = {ctx.snapA, ctx.cA, 1, 2, {1001, 0xffffffffu, 0.0f}};
        vp1Spans[1].group = {1, 0, 1, 0, 0, 0, DrawOrder::Painter};
        vp1Spans[1].direct = &d1;
        vp1Spans[1].count = 1;

        // Viewport 2 (target 202, pass 0): TransparentDepth (far=0.9 before mid=0.5 before near=0.2)
        const DirectDraw dNear{{1, 0, 44.0f, 0, 1, 0}, ctx.directLease, {2001, 0xffffffffu, 0.2f}};
        const DirectDraw dFar{{1, 0, 55.0f, 0, 1, 0}, ctx.directLease, {2002, 0xffffffffu, 0.9f}};
        DrawSpan vp2Spans[3]{};
        vp2Spans[0].group = {2, 0, 1, 0, 0, 0, DrawOrder::TransparentDepth};
        vp2Spans[0].direct = &dNear;
        vp2Spans[0].count = 1;
        vp2Spans[1].group = {2, 0, 1, 0, 0, 0, DrawOrder::TransparentDepth};
        vp2Spans[1].scene = {ctx.snapB, ctx.cB, 1, 2, {2003, 0xffffffffu, 0.5f}};
        vp2Spans[2].group = {2, 0, 1, 0, 0, 0, DrawOrder::TransparentDepth};
        vp2Spans[2].direct = &dFar;
        vp2Spans[2].count = 1;

        // Viewport 1, Pass 1 (same viewport/target, distinct pass): isolated partition!
        DrawSpan vp1Pass1[1]{};
        vp1Pass1[0].group = {1, 0, 1, 0, 0, 0, DrawOrder::Painter};
        vp1Pass1[0].scene = {ctx.snapA, ctx.cA, 1, 2, {3001, 0xffffffffu, 0.0f}};

        const DrawView views[3]{
            {1, 101, 1, 0, vp1Spans, 2, 2, 16},
            {2, 202, 1, 0, vp2Spans, 3, 2, 16},
            {1, 101, 1, 1, vp1Pass1, 1, 1, 16},
        };
        DrawRequest req{};
        req.frame = token;
        memcpy(req.buildId, buildId, 32);
        req.version = ctx.resources->currentVersion;
        req.submission = 1;
        req.views = views;
        req.viewCount = 3;

        // 1) Clean 3-partition submission succeeds with strict viewport/pass separation
        DrawAudit audit{};
        const DrawResult ok = SubmitDraws(*ctx.store, token, req, &audit, &DrawAudit::Sink);
        if (ok.outcome.status != Status::Ok || audit.calls != 1 || audit.viewCount != 3 || audit.recordCount != 6) {
            return Status::Failed;
        }
        // Partitions must never merge: VP1(pass0)=[0,2), VP2(pass0)=[2,3), VP1(pass1)=[5,1)
        if (audit.views[0].viewport != 1 || audit.views[0].pass != 0 || audit.views[0].first != 0 || audit.views[0].count != 2 ||
            audit.views[1].viewport != 2 || audit.views[1].pass != 0 || audit.views[1].first != 2 || audit.views[1].count != 3 ||
            audit.views[2].viewport != 1 || audit.views[2].pass != 1 || audit.views[2].first != 5 || audit.views[2].count != 1) {
            return Status::Failed;
        }
        // VP1 Painter preserves order even as the sprite moves past the direct draw.
        if (audit.recordTags[0] != 1001 || audit.recordWorldX[0] != ctx.expectedX || audit.recordStableOrders[0] != 1 ||
            audit.recordTags[1] != 1002 || audit.recordWorldX[1] != 33.0f || audit.recordStableOrders[1] != 2) {
            return Status::Failed;
        }
        // VP2 TransparentDepth sorts far-to-near: 2002(0.9), 2003(0.5, x=22), 2001(0.2)
        if (audit.recordTags[2] != 2002 || audit.recordDepths[2] != 0.9f ||
            audit.recordTags[3] != 2003 || audit.recordDepths[3] != 0.5f || audit.recordWorldX[3] != 22.0f ||
            audit.recordTags[4] != 2001 || audit.recordDepths[4] != 0.2f) {
            return Status::Failed;
        }
        // VP1 pass 1 restarts stableOrder at 1
        if (audit.recordTags[5] != 3001 || audit.recordStableOrders[5] != 1 || audit.recordWorldX[5] != ctx.expectedX) {
            return Status::Failed;
        }
        if (ctx.resources->liveLeases != ctx.leasesBeforeSubmit) {
            return Status::Failed;
        }

        // 2) Duplicate partition (same viewport, target, targetGeneration, pass) rejected BEFORE DrawSink
        const DrawView dupViews[2]{
            {1, 101, 1, 0, vp1Spans, 2, 2, 16},
            {1, 101, 1, 0, vp1Pass1, 1, 2, 16},
        };
        DrawRequest dupReq = req;
        dupReq.submission = 2;
        dupReq.views = dupViews;
        dupReq.viewCount = 2;
        DrawAudit dupAudit{};
        const DrawResult dupRes = SubmitDraws(*ctx.store, token, dupReq, &dupAudit, &DrawAudit::Sink);
        if (dupRes.outcome.status != Status::Conflict || dupRes.outcome.reason != Reason::Duplicate ||
            dupAudit.calls != 0 || ctx.resources->liveLeases != ctx.leasesBeforeSubmit) {
            return Status::Failed;
        }

        // 3) Stale snapshot in one viewport rejects whole frame BEFORE DrawSink with zero leaked leases
        DrawSpan staleSpan{};
        staleSpan.group = {2, 0, 1, 0, 0, 0, DrawOrder::Painter};
        staleSpan.scene = {ctx.staleSnap, ctx.cA, 1, 2, {9999, 0xffffffffu, 0.0f}};
        const DrawView staleViews[2]{
            {1, 101, 1, 0, vp1Spans, 2, 2, 16},
            {2, 202, 1, 0, &staleSpan, 1, 2, 16},
        };
        DrawRequest staleReq = req;
        staleReq.submission = 3;
        staleReq.views = staleViews;
        staleReq.viewCount = 2;
        DrawAudit staleAudit{};
        const DrawResult staleRes = SubmitDraws(*ctx.store, token, staleReq, &staleAudit, &DrawAudit::Sink);
        if (staleRes.outcome.status != Status::Stale || staleRes.outcome.reason != Reason::StaleSnapshot ||
            staleRes.view != 1 || staleAudit.calls != 0 || ctx.resources->liveLeases != ctx.leasesBeforeSubmit) {
            return Status::Failed;
        }

        // 4) Invalid textureSlots (3 not in {1,2,4,8}) & maxRecords overflow rejected cleanly
        const DrawView badSlotsView[1]{{1, 101, 1, 0, vp1Spans, 2, 3, 16}};
        DrawRequest badSlotsReq = req;
        badSlotsReq.submission = 4;
        badSlotsReq.views = badSlotsView;
        badSlotsReq.viewCount = 1;
        DrawAudit badSlotsAudit{};
        const DrawResult badSlotsRes = SubmitDraws(*ctx.store, token, badSlotsReq, &badSlotsAudit, &DrawAudit::Sink);
        if (badSlotsRes.outcome.status != Status::Invalid || badSlotsAudit.calls != 0) {
            return Status::Failed;
        }

        const DrawView capView[1]{{1, 101, 1, 0, vp1Spans, 2, 2, 1}}; // 2 records > maxRecords=1
        DrawRequest capReq = req;
        capReq.submission = 5;
        capReq.views = capView;
        capReq.viewCount = 1;
        DrawAudit capAudit{};
        const DrawResult capRes = SubmitDraws(*ctx.store, token, capReq, &capAudit, &DrawAudit::Sink);
        if (capRes.outcome.status != Status::Capacity || capRes.outcome.reason != Reason::Capacity ||
            capAudit.calls != 0) {
            return Status::Failed;
        }

        // 5) Failed DrawSink propagates failure AND releases every retained lease
        DrawAudit failAudit{};
        failAudit.returnStatus = Status::Failed;
        DrawRequest failReq = req;
        failReq.submission = 6;
        const DrawResult failRes = SubmitDraws(*ctx.store, token, failReq, &failAudit, &DrawAudit::Sink);
        if (failRes.outcome.status != Status::Failed || failAudit.calls != 1 ||
            ctx.resources->liveLeases != ctx.leasesBeforeSubmit) {
            return Status::Failed;
        }

        // 6) Mismatched FrameToken rejected cleanly
        FrameToken wrongToken = token;
        wrongToken.frameId += 99;
        DrawAudit wrongAudit{};
        const DrawResult wrongRes = SubmitDraws(*ctx.store, wrongToken, req, &wrongAudit, &DrawAudit::Sink);
        if (wrongRes.outcome.status != Status::Stale && wrongRes.outcome.status != Status::Invalid) {
            return Status::Failed;
        }
        if (wrongAudit.calls != 0 || ctx.resources->liveLeases != ctx.leasesBeforeSubmit) {
            return Status::Failed;
        }

        // Both arguments come from the caller. Even matching tokens must
        // designate the actual active frame before the receiver is invoked.
        DrawRequest misplaced = req;
        misplaced.frame = token.frameId > 1 ? FrameToken{token.runtime, token.frameId - 1} : wrongToken;
        misplaced.submission = 7;
        const DrawResult mismatch =
            SubmitDraws(*ctx.store, misplaced.frame, misplaced, &wrongAudit, &DrawAudit::Sink);
        if (mismatch.outcome.status != Status::Stale || mismatch.outcome.reason != Reason::StaleRuntime ||
            wrongAudit.calls ||
            ctx.resources->liveLeases != ctx.leasesBeforeSubmit) {
            fprintf(stderr, "matching wrong tokens status=%u calls=%u\n", unsigned(mismatch.outcome.status),
                    unsigned(wrongAudit.calls));
            return Status::Failed;
        }
        misplaced.frame = token;
        const DrawResult retried = SubmitDraws(*ctx.store, token, misplaced, &wrongAudit, &DrawAudit::Sink);
        if (retried.outcome.status != Status::Ok || wrongAudit.calls != 1 ||
            ctx.resources->liveLeases != ctx.leasesBeforeSubmit) {
            return Status::Failed;
        }

        ctx.passed = true;
        return Status::Ok;
    };

    // Drive a real frame via BeginFrame -> DispatchFrame -> EndFrame
    FrameToken frame{};
    CHECK(nova::BeginFrame(host.runtime, FrameOpportunity{1000000, true}, frame) == Status::Ok);
    FrameWork work{};
    work.context = &sctx;
    work.game = [](void*, const FrameView&) noexcept { return Status::Ok; };
    work.submit = submitCb;
    CHECK(nova::DispatchFrame(host.runtime, frame, work) == Status::Ok);
    FrameReport report{};
    CHECK(nova::EndFrame(host.runtime, frame, report) == Status::Ok);
    CHECK(report.entered && report.closed && report.submitted && sctx.passed);

    // Keep the original snapshot and both sprite identities. The game moves A
    // by two pixels per step. B stays frozen while both passes consume A.
    work.game = [](void* raw, const FrameView& view) noexcept {
        SubmitCtx& ctx = *static_cast<SubmitCtx*>(raw);
        Store& scene = *ctx.store;
        const EntityRef actor = ctx.cA.entity;
        EntityView current{};
        Edit motion{};
        if (ReadEntity(scene, actor, current).status != Status::Ok ||
            Begin(scene, actor.world, motion).status != Status::Ok) {
            return Status::Failed;
        }
        current.local.m02 += 2;
        uint32_t count = 0;
        if (StageTransform(scene, motion, {actor}, current.local).status != Status::Ok ||
            Commit(scene, motion, nullptr, 0, count).status != Status::Ok || count != 0 ||
            Advance(scene, actor.world, view.elapsedNs).status != Status::Ok ||
            Capture(scene, actor.world, ctx.snapA).status != Status::Ok) {
            return Status::Failed;
        }
        ctx.leasesBeforeSubmit = ctx.resources->liveLeases;
        return Status::Ok;
    };
    constexpr uint32_t kFrames = 32;
    for (uint32_t step = 1; step <= kFrames; ++step) {
        sctx.passed = false;
        sctx.expectedX = 11 + 2 * static_cast<float>(step);
        CHECK(nova::BeginFrame(host.runtime, {1000000 + step * 16666667ULL, true}, frame) == Status::Ok);
        const Status dispatched = nova::DispatchFrame(host.runtime, frame, work);
        CHECK(nova::EndFrame(host.runtime, frame, report) == Status::Ok);
        CHECK(dispatched == Status::Ok && report.entered && report.closed && report.submitted && sctx.passed);
        OK_OUT(ReleaseSnapshot(store, sctx.snapA));
        CHECK(host.resources.liveLeases == leasesBeforeSubmit);
    }
    SnapshotView original{};
    OK_OUT(ReadSnapshot(store, snapA, original));
    CHECK(original.info.entities == 1 && original.entities[0].ref == eA && original.entities[0].world.m02 == 11);
    WorldInfo moving{};
    WorldInfo frozen{};
    OK_OUT(QueryWorld(store, wA, moving));
    OK_OUT(QueryWorld(store, wB, frozen));
    CHECK(moving.advances == kFrames && moving.revision == original.info.revision + kFrames);
    CHECK(frozen.advances == 0 && host.provider.totalPrepared == 2);

    // Calling SubmitDraws outside InFrame must fail with Conflict/Busy
    DrawRequest outReq{};
    outReq.frame = frame;
    DrawAudit outAudit{};
    const DrawResult outRes = SubmitDraws(store, frame, outReq, &outAudit, &DrawAudit::Sink);
    EXPECT_OUT(outRes.outcome, Status::Conflict, Reason::Busy);
    CHECK(outAudit.calls == 0);

    // Release direct lease, snapshots, worlds, and host
    host.resources.Table().release(host.resources.Table().context, directLease);
    OK_OUT(ReleaseSnapshot(store, snapA));
    OK_OUT(ReleaseSnapshot(store, snapB));
    OK_OUT(CloseWorld(store, wA));
    OK_OUT(CloseWorld(store, wB));
    CHECK(host.provider.liveObjects == 0 && host.resources.liveLeases == 0);
    CHECK(host.StopHost());
    return true;
}

// ---------------------------------------------------------------------------
// Suite 6: High-Churn Stress Loop (200 iterations + zero leaks)
// ---------------------------------------------------------------------------
#include "world_commit_tests.hpp"

bool TestHighChurnStressLoop() noexcept {
    CHECK(TestCommitEdits());
    WorldHost host{};
    CHECK(host.StartHost(0x77));
    Store& store = host.GetStore();

    WorldRef w{};
    OK_OUT(OpenWorld(store, w));

    constexpr uint32_t kIterations = 200;
    EntityRef staleEntities[8]{};
    ComponentRef staleComps[8]{};
    uint32_t staleCount = 0;

    for (uint32_t iter = 0; iter < kIterations; ++iter) {
        // Stage collection + parent + 2 children + sprites + cross-entity tag
        Edit edit{};
        OK_OUT(Begin(store, w, edit));
        Draft dCol{}, dRoot{}, dC1{}, dC2{}, dS1{}, dS2{}, dTag{};
        OK_OUT(StageCollection(store, edit, 0x9000ULL + iter, dCol));
        OK_OUT(StageEntity(store, edit, {{{}, dCol}, {}, {1, 0, static_cast<float>(iter), 0, 1, 0}, {}}, dRoot));
        OK_OUT(StageEntity(store, edit, {{{}, dCol}, {{}, dRoot}, {1, 0, 3, 0, 1, 4}, {}}, dC1));
        OK_OUT(StageEntity(store, edit, {{{}, dCol}, {{}, dRoot}, {1, 0, -3, 0, 1, 2}, {}}, dC2));
        const TextureKey tex = (iter % 3 == 0) ? kTexRed : ((iter % 3 == 1) ? kTexGreen : kTexBlue);
        const Field sp1[2]{{1, FieldKind::Texture, 0.0f, tex, {}, 0}, {2, FieldKind::Float32, 0.5f}};
        const Field sp2[2]{{1, FieldKind::Texture, 0.0f, kTexBlue, {}, 0}, {2, FieldKind::Float32, 0.25f}};
        const Field tf[2]{{1, FieldKind::Entity, 0.0f, {}, {{}, dC2}, 0}, {2, FieldKind::UInt32, 0.0f, {}, {}, iter}};
        OK_OUT(StageComponent(store, edit, {{{}, dC1}, kSpriteType, 1, sp1, 2}, dS1));
        OK_OUT(StageComponent(store, edit, {{{}, dC2}, kSpriteType, 2, sp2, 2}, dS2));
        OK_OUT(StageComponent(store, edit, {{{}, dC1}, kTagType, 3, tf, 2}, dTag));

        Published pub[7]{};
        uint32_t req = 0;
        OK_OUT(Commit(store, edit, pub, 7, req));
        CHECK(req == 7);

        // Mutate field + advance + capture/release snapshot every 5th iteration
        if (iter % 5 == 0) {
            Edit mut{};
            OK_OUT(Begin(store, w, mut));
            OK_OUT(StageField(store, mut, pub[4].component, {2, FieldKind::Float32, 0.9f}));
            uint32_t mreq = 0;
            OK_OUT(Commit(store, mut, nullptr, 0, mreq));
            OK_OUT(Advance(store, w, 16666667ULL));

            Snapshot snap{};
            OK_OUT(Capture(store, w, snap));
            SnapshotView sv{};
            OK_OUT(ReadSnapshot(store, snap, sv));
            CHECK(sv.info.entities == 3 && sv.info.components == 3);
            OK_OUT(ReleaseSnapshot(store, snap));
        }

        // Remember a few handles to verify stale rejection across many reuse generations
        if (staleCount < 8 && iter % 25 == 0) {
            staleEntities[staleCount] = pub[2].entity;
            staleComps[staleCount] = pub[4].component;
            ++staleCount;
        }

        // Unload collection completely
        Edit unload{};
        OK_OUT(Begin(store, w, unload));
        OK_OUT(StageUnload(store, unload, pub[0].collection));
        uint32_t ureq = 0;
        OK_OUT(Commit(store, unload, nullptr, 0, ureq));
        CHECK(host.provider.liveObjects == 0 && host.resources.liveLeases == 0);
    }

    // Verify every captured historical handle is rejected as stale after 200 churn cycles
    for (uint32_t i = 0; i < staleCount; ++i) {
        EntityView ev{};
        ComponentView cv{};
        EXPECT_OUT(ReadEntity(store, staleEntities[i], ev), Status::Stale, Reason::StaleEntity);
        EXPECT_OUT(ReadComponent(store, staleComps[i], cv), Status::Stale, Reason::StaleComponent);
    }

    OK_OUT(CloseWorld(store, w));
    CHECK(host.provider.liveObjects == 0 && host.resources.liveLeases == 0);
    CHECK(host.provider.totalPrepared == host.provider.totalRetired && host.provider.totalPrepared >= kIterations * 3);
    CHECK(host.resources.totalAcquired + host.resources.totalRetained == host.resources.totalReleased);
    CHECK(host.StopHost());
    return true;
}

bool RunAllSuites() noexcept {
    if (!TestCrossWorldAndCrossRuntimeIsolation()) return false;
    if (!TestStaleHandlesAndSlotReuse()) return false;
    if (!TestHierarchyCyclesAndSingularTransforms()) return false;
    if (!TestPartialPrefabRollbackAndZeroPollution()) return false;
    if (!TestMultiViewportDrawIsolation()) return false;
    if (!TestHighChurnStressLoop()) return false;
    return true;
}

} // namespace

int main() {
    const int64_t baselineNewBlocks = gLiveNewBlocks.load(std::memory_order_relaxed);
#if defined(NOVA_CRT_LEAK_CHECK) && defined(_MSC_VER)
    _CrtMemState crtBefore{};
    _CrtMemState crtAfter{};
    _CrtMemState crtDiff{};
    _CrtMemCheckpoint(&crtBefore);
#endif

    const bool ok = RunAllSuites();
    if (!ok) {
        fprintf(stderr, "NOVA_WORLD_STRESS_CONTRACTS FAIL (assertions=%llu)\n",
                static_cast<unsigned long long>(gAssertions));
        return 1;
    }

    const int64_t afterNewBlocks = gLiveNewBlocks.load(std::memory_order_relaxed);
    if (afterNewBlocks != baselineNewBlocks) {
        fprintf(stderr, "NOVA_WORLD_STRESS_CONTRACTS LEAK: operator new live blocks before=%lld after=%lld\n",
                static_cast<long long>(baselineNewBlocks), static_cast<long long>(afterNewBlocks));
        return 2;
    }

    const char* crtMode = "disabled";
#if defined(NOVA_CRT_LEAK_CHECK) && defined(_MSC_VER)
    _CrtMemCheckpoint(&crtAfter);
    if (_CrtMemDifference(&crtDiff, &crtBefore, &crtAfter) != 0) {
        fprintf(stderr,
                "NOVA_WORLD_STRESS_CONTRACTS CRT_LEAK: normalBlocks=%lld normalBytes=%lld\n",
                static_cast<long long>(crtDiff.lCounts[_NORMAL_BLOCK]),
                static_cast<long long>(crtDiff.lSizes[_NORMAL_BLOCK]));
        return 3;
    }
    crtMode = "verified_zero_diff";
#endif

    printf("NOVA_WORLD_STRESS_CONTRACTS PASS suites=6 assertions=%llu totalNew=%lld liveNewDelta=0 crtHeap=%s\n",
           static_cast<unsigned long long>(gAssertions),
           static_cast<long long>(gTotalNewBlocks.load(std::memory_order_relaxed)),
           crtMode);
    return 0;
}
