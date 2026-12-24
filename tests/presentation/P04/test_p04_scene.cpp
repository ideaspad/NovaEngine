#include <presentation/presentation_scene.hpp>
#include <contract.hpp>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

using namespace nova;
using namespace nova::scene;

uint64_t g_checks = 0u;

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        ++g_checks;                                                                                                    \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #__VA_ARGS__);                                             \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

class CountdownFailAllocator final : public IAllocator {
public:
    CountdownFailAllocator(HeapAllocator& backing, uint32_t allowCount) noexcept
        : m_backing(backing), m_instanceId(NextAllocatorInstanceId()), m_allowRemaining(allowCount) {}

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_allowRemaining == 0u) {
            ++m_injectedFailures;
            return nullptr;
        }
        --m_allowRemaining;
        return m_backing.Allocate(sizeBytes, alignment);
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_backing.Deallocate(ptr, sizeBytes, alignment);
    }

    [[nodiscard]] uint32_t InjectedFailures() const noexcept { return m_injectedFailures; }

private:
    HeapAllocator& m_backing;
    uint64_t m_instanceId = 0u;
    uint32_t m_allowRemaining = 0u;
    uint32_t m_injectedFailures = 0u;
};

// Minimal standalone SHA-256 (zero STL) to verify the exact NPTR v1 NBL1-wrapped digest from components.md.
void ComputeSha256(Span<const uint8_t> data, uint8_t out[32]) noexcept {
    static constexpr uint32_t kRound[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    auto rotr = [](uint32_t x, uint32_t n) noexcept -> uint32_t { return (x >> n) | (x << (32u - n)); };
    uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u,
    };
    auto compress = [&](const uint8_t block[64]) noexcept {
        uint32_t w[64]{};
        for (uint32_t i = 0; i < 16u; ++i) {
            w[i] = (static_cast<uint32_t>(block[i * 4u]) << 24u) | (static_cast<uint32_t>(block[i * 4u + 1u]) << 16u) |
                   (static_cast<uint32_t>(block[i * 4u + 2u]) << 8u) | static_cast<uint32_t>(block[i * 4u + 3u]);
        }
        for (uint32_t i = 16u; i < 64u; ++i) {
            const uint32_t s0 = rotr(w[i - 15u], 7u) ^ rotr(w[i - 15u], 18u) ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = rotr(w[i - 2u], 17u) ^ rotr(w[i - 2u], 19u) ^ (w[i - 2u] >> 10u);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (uint32_t i = 0; i < 64u; ++i) {
            const uint32_t S1 = rotr(e, 6u) ^ rotr(e, 11u) ^ rotr(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = hh + S1 + ch + kRound[i] + w[i];
            const uint32_t S0 = rotr(a, 2u) ^ rotr(a, 13u) ^ rotr(a, 22u);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;
            hh = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hh;
    };

    size_t offset = 0u;
    while (data.Size() - offset >= 64u) {
        compress(data.Data() + offset);
        offset += 64u;
    }
    uint8_t tail[128]{};
    const size_t rem = data.Size() - offset;
    if (rem > 0u) {
        memcpy(tail, data.Data() + offset, rem);
    }
    tail[rem] = 0x80u;
    const size_t padBlocks = (rem + 9u <= 64u) ? 1u : 2u;
    const uint64_t bitLen = static_cast<uint64_t>(data.Size()) * 8u;
    for (uint32_t i = 0; i < 8u; ++i) {
        tail[padBlocks * 64u - 8u + i] = static_cast<uint8_t>((bitLen >> ((7u - i) * 8u)) & 0xFFu);
    }
    compress(tail);
    if (padBlocks == 2u) {
        compress(tail + 64u);
    }
    for (uint32_t i = 0; i < 8u; ++i) {
        out[i * 4u + 0u] = static_cast<uint8_t>((h[i] >> 24u) & 0xFFu);
        out[i * 4u + 1u] = static_cast<uint8_t>((h[i] >> 16u) & 0xFFu);
        out[i * 4u + 2u] = static_cast<uint8_t>((h[i] >> 8u) & 0xFFu);
        out[i * 4u + 3u] = static_cast<uint8_t>(h[i] & 0xFFu);
    }
}

void Sha256ToHex(const uint8_t digest[32], char outHex[65]) noexcept {
    static constexpr char kHex[17] = "0123456789abcdef";
    for (uint32_t i = 0; i < 32u; ++i) {
        outHex[i * 2u + 0u] = kHex[(digest[i] >> 4u) & 0xFu];
        outHex[i * 2u + 1u] = kHex[digest[i] & 0xFu];
    }
    outHex[64] = '\0';
}

constexpr TypeGUID kTypeSprite = UINT64_C(0x0000000000000010);
constexpr TypeGUID kTypeEffect = UINT64_C(0x0000000000000020);
constexpr TypeGUID kTypeWeapon = UINT64_C(0x0000000000000041);
constexpr TypeGUID kTypeSpawnAttr = UINT64_C(0x0000000000000042);

constexpr AssetGUID kAssetWeapon = UINT64_C(0x0020000000000004);
constexpr AssetGUID kAssetCharacter = UINT64_C(0x0020000000000003);
constexpr AssetGUID kAssetCharacterVariant = UINT64_C(0x0020000000000002);

Result<void> RegisterTestComponents(ComponentRegistry& reg, AllocatorContext alloc) noexcept {
    // Non-removable singleton Transform
    {
        ComponentKindDesc d(alloc);
        d.typeGuid = kBuiltinTransformTypeGuid;
        d.schemaVersion = 1u;
        d.cardinality = ComponentCardinality::Singleton;
        d.domain = ComponentDomain::Shared;
        d.nonRemovable = true;
        Result<void> r = reg.Register(std::move(d));
        if (!r) {
            return r;
        }
    }
    // Singleton Sprite (depends on Transform)
    {
        ComponentKindDesc d(alloc);
        d.typeGuid = kTypeSprite;
        d.schemaVersion = 1u;
        d.cardinality = ComponentCardinality::Singleton;
        d.domain = ComponentDomain::Presentation;
        if (!d.AddRequiredType(kBuiltinTransformTypeGuid) ||
            !d.AddField({1u, FieldValueKind::Float4, FieldAccessDomain::Presentation, false, true}) ||
            !d.AddField({2u, FieldValueKind::Int64, FieldAccessDomain::Authoritative, false, true})) {
            return Fail(ErrorCode::InternalError, "sprite schema");
        }
        Result<void> r = reg.Register(std::move(d));
        if (!r) {
            return r;
        }
    }
    // Multi-instance Effect (depends on Sprite so topological order is Transform -> Sprite -> Effect)
    {
        ComponentKindDesc d(alloc);
        d.typeGuid = kTypeEffect;
        d.schemaVersion = 1u;
        d.cardinality = ComponentCardinality::MultiInstance;
        d.domain = ComponentDomain::Presentation;
        if (!d.AddRequiredType(kTypeSprite) ||
            !d.AddField({10u, FieldValueKind::Float4, FieldAccessDomain::Presentation, false, true}) ||
            !d.AddField({11u, FieldValueKind::Int64, FieldAccessDomain::Authoritative, false, true})) {
            return Fail(ErrorCode::InternalError, "effect schema");
        }
        Result<void> r = reg.Register(std::move(d));
        if (!r) {
            return r;
        }
    }
    // Weapon test component 0x41 from components.md line 112 (field 101 = RGBA, field 102 = required Ref)
    {
        ComponentKindDesc d(alloc);
        d.typeGuid = kTypeWeapon;
        d.schemaVersion = 1u;
        d.cardinality = ComponentCardinality::MultiInstance;
        d.domain = ComponentDomain::Shared;
        if (!d.AddField({101u, FieldValueKind::Float4, FieldAccessDomain::Authoritative, false, true}) ||
            !d.AddField({102u, FieldValueKind::RefIndex, FieldAccessDomain::Authoritative, true, true})) {
            return Fail(ErrorCode::InternalError, "weapon schema");
        }
        Result<void> r = reg.Register(std::move(d));
        if (!r) {
            return r;
        }
    }
    // Spawn-attr component 0x42 from components.md line 244 (field 101 = Int64)
    {
        ComponentKindDesc d(alloc);
        d.typeGuid = kTypeSpawnAttr;
        d.schemaVersion = 1u;
        d.cardinality = ComponentCardinality::Singleton;
        d.domain = ComponentDomain::Gameplay;
        if (!d.AddField({101u, FieldValueKind::Int64, FieldAccessDomain::Authoritative, true, true})) {
            return Fail(ErrorCode::InternalError, "spawn attr schema");
        }
        Result<void> r = reg.Register(std::move(d));
        if (!r) {
            return r;
        }
    }
    return {};
}

// --- Test 1: Multi-component slots, dense swap-remove, generation retirement, List/ReadBatch atomicity ---
bool TestComponentSlotsAndRegistry(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    {
        ComponentRegistry reg(alloc);
        CHECK(RegisterTestComponents(reg, alloc).IsOk());

        // Reject duplicate type & cyclic dependency
        {
            ComponentKindDesc dup(alloc);
            dup.typeGuid = kTypeSprite;
            CHECK(reg.Register(std::move(dup)).Code() == ErrorCode::AlreadyExists);

            ComponentKindDesc cycA(alloc);
            cycA.typeGuid = 0x100u;
            CHECK(cycA.AddRequiredType(0x101u).IsOk());
            CHECK(reg.Register(std::move(cycA)).IsOk());

            ComponentKindDesc cycB(alloc);
            cycB.typeGuid = 0x101u;
            CHECK(cycB.AddRequiredType(0x100u).IsOk());
            CHECK(reg.Register(std::move(cycB)).Code() == ErrorCode::CyclicDependency);
        }

        // Topological order: Transform < Sprite < Effect
        CHECK(reg.TopologicalIndex(kBuiltinTransformTypeGuid) < reg.TopologicalIndex(kTypeSprite));
        CHECK(reg.TopologicalIndex(kTypeSprite) < reg.TopologicalIndex(kTypeEffect));

        const WorldKey wKey = PackWorld(1u, 1u);
        EntityRegistry entities(16u, wKey);
        auto eRes = entities.Create();
        CHECK(eRes.IsOk());
        const EntityRef eRef{wKey, eRes.Value()};

        // Low maxSlotGeneration = 2 to verify retirement on generation exhaustion.
        ComponentSlotStore store(entities, reg, alloc, 2u);
        CHECK(store.ReserveType(kBuiltinTransformTypeGuid, 8u).IsOk());
        CHECK(store.ReserveType(kTypeSprite, 4u).IsOk());
        CHECK(store.ReserveType(kTypeEffect, 4u).IsOk());

        // Non-removable Transform
        auto tfRef = store.Add(eRef, kBuiltinTransformTypeGuid, 1u);
        CHECK(tfRef.IsOk());
        CHECK(store.Remove(tfRef.Value()).Code() == ErrorCode::InvalidState);

        // Singleton Sprite: second add returns AlreadyExists; remove + re-add bumps generation so old ref stays dead
        auto sp1 = store.Add(eRef, kTypeSprite, 10u);
        CHECK(sp1.IsOk());
        CHECK(store.Add(eRef, kTypeSprite, 11u).Code() == ErrorCode::AlreadyExists);
        CHECK(store.Remove(sp1.Value()).IsOk());
        CHECK(!store.IsAlive(sp1.Value()));
        auto sp2 = store.Add(eRef, kTypeSprite, 10u);
        CHECK(sp2.IsOk());
        CHECK(sp2.Value().slot == sp1.Value().slot);
        CHECK(sp2.Value().slotGeneration == sp1.Value().slotGeneration + 1u);
        CHECK(!store.IsAlive(sp1.Value())); // Old singleton binding MUST NOT revive!

        // Multi-instance Effect swap-remove hole filling (components.md line 32)
        ComponentFieldEntry f0(11u, FieldValue::FromInt64(100));
        ComponentFieldEntry f1(11u, FieldValue::FromInt64(200));
        auto ef0 = store.Add(eRef, kTypeEffect, 501u, true, Span<const ComponentFieldEntry>(&f0, 1u));
        auto ef1 = store.Add(eRef, kTypeEffect, 502u, true, Span<const ComponentFieldEntry>(&f1, 1u));
        CHECK(ef0.IsOk() && ef1.IsOk());
        CHECK(ef0.Value().slot == 0u && ef0.Value().slotGeneration == 1u);
        CHECK(ef1.Value().slot == 1u && ef1.Value().slotGeneration == 1u);

        // Duplicate localKey rejected
        CHECK(store.Add(eRef, kTypeEffect, 502u).Code() == ErrorCode::DuplicateKey);

        // Remove slot 0: dense row 1 moves to dense row 0; slot 1 still resolves to value 200!
        CHECK(store.Remove(ef0.Value()).IsOk());
        auto info1 = store.Resolve(ef1.Value());
        CHECK(info1.IsOk() && info1.Value().denseIndex == 0u);
        auto val1 = store.ReadField(ef1.Value(), 11u);
        CHECK(val1.IsOk() && val1.Value().intValue == 200);

        // Re-add reuses slot 0 with generation 2, appended after slot 1 -> order is [1:g1, 0:g2]
        ComponentFieldEntry f2(11u, FieldValue::FromInt64(300));
        auto ef2 = store.Add(eRef, kTypeEffect, 503u, true, Span<const ComponentFieldEntry>(&f2, 1u));
        CHECK(ef2.IsOk() && ef2.Value().slot == 0u && ef2.Value().slotGeneration == 2u);
        CHECK(!store.IsAlive(ef0.Value()));
        CHECK(store.ReadField(ef0.Value(), 11u).Code() == ErrorCode::StaleLease);

        // List with too-small buffer: returns BufferTooSmall, required=2, leaves buffer UNTOUCHED!
        ComponentRef sentinel{EntityRef{999u, {}}, 999u, 999u, 999u};
        ComponentRef smallBuf[1] = {sentinel};
        uint32_t reqCount = 0u;
        CHECK(store.List(eRef, kTypeEffect, Span<ComponentRef>(smallBuf, 1u), reqCount).Code() ==
              ErrorCode::BufferTooSmall);
        CHECK(reqCount == 2u && smallBuf[0] == sentinel);

        ComponentRef fullBuf[2]{};
        auto listed = store.List(eRef, kTypeEffect, Span<ComponentRef>(fullBuf, 2u), reqCount);
        CHECK(listed.IsOk() && listed.Value() == 2u);
        CHECK(fullBuf[0] == ef1.Value() && fullBuf[1] == ef2.Value());

        // ReadBatch atomic snapshot: last item stale -> dst completely untouched, firstErrorIndex == 1
        FieldValueView batchDst[2]{};
        batchDst[0].intValue = -777;
        batchDst[1].intValue = -888;
        const ComponentRef badRefs[2] = {ef1.Value(), ef0.Value()};
        const FieldId fieldIds[2] = {11u, 11u};
        BatchError bErr{};
        CHECK(store.ReadBatch(Span<const ComponentRef>(badRefs, 2u), Span<const FieldId>(fieldIds, 2u),
                              Span<FieldValueView>(batchDst, 2u), &bErr)
                  .Code() == ErrorCode::StaleLease);
        CHECK(bErr.firstErrorIndex == 1u);
        CHECK(batchDst[0].intValue == -777 && batchDst[1].intValue == -888);

        // Valid ReadBatch
        const ComponentRef goodRefs[2] = {ef1.Value(), ef2.Value()};
        CHECK(store.ReadBatch(Span<const ComponentRef>(goodRefs, 2u), Span<const FieldId>(fieldIds, 2u),
                              Span<FieldValueView>(batchDst, 2u), &bErr)
                  .IsOk());
        CHECK(batchDst[0].intValue == 200 && batchDst[1].intValue == 300);

        // Write domain enforcement: Presentation cannot write Authoritative field 11, CAN write Presentation field 10
        CHECK(store.SetField(ef2.Value(), 11u, FieldValue::FromInt64(999), FieldAccessDomain::Presentation).Code() ==
              ErrorCode::InvalidState);
        auto cVal = FieldValue::FromFloat4({0.5f, 0.25f, 0.75f, 1.0f});
        CHECK(cVal.IsOk());
        CHECK(store.SetField(ef2.Value(), 10u, std::move(cVal.Value()), FieldAccessDomain::Presentation).IsOk());

        // Generation exhaustion retires slot 0 permanently (maxSlotGeneration == 2)
        CHECK(store.Remove(ef2.Value()).IsOk());
        CHECK(store.RetiredSlots(kTypeEffect) == 1u);
        auto ef3 = store.Add(eRef, kTypeEffect, 504u);
        CHECK(ef3.IsOk() && ef3.Value().slot == 2u && ef3.Value().slotGeneration == 1u); // Slot 0 skipped forever!
    }
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

// --- Test 2: Cross-World Slot Isolation (V04) ---
bool TestCrossWorldSlotIsolation(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    {
        ComponentRegistry reg(alloc);
        CHECK(RegisterTestComponents(reg, alloc).IsOk());

        const WorldKey w1Key = PackWorld(1u, 1u);
        const WorldKey w2Key = PackWorld(2u, 1u);
        PresentationScene s1(w1Key, 32u, reg, alloc);
        PresentationScene s2(w2Key, 32u, reg, alloc);
        CHECK(s1.Initialize().IsOk() && s2.Initialize().IsOk());
        CHECK(s1.ReserveComponentType(kTypeSprite, 16u).IsOk() && s2.ReserveComponentType(kTypeSprite, 16u).IsOk());

        auto e1 = s1.SpawnEntity({1u, 1u});
        auto e2 = s2.SpawnEntity({1u, 1u});
        CHECK(e1.IsOk() && e2.IsOk());
        // Exact same local EntityHandle slot & generation in two different worlds!
        CHECK(e1.Value().local == e2.Value().local);
        CHECK(e1.Value().world != e2.Value().world);

        SceneCommand add1 = SceneCommand::MakeAddComponent(alloc, e1.Value(), kTypeSprite, 7u);
        SceneCommand add2 = SceneCommand::MakeAddComponent(alloc, e2.Value(), kTypeSprite, 7u);
        BatchCommitReceipt r1(alloc), r2(alloc);
        add1.componentTempKey = 1u;
        add2.componentTempKey = 1u;
        CHECK(s1.CommitBatch(Span<const SceneCommand>(&add1, 1u), &r1).IsOk());
        CHECK(s2.CommitBatch(Span<const SceneCommand>(&add2, 1u), &r2).IsOk());
        const ComponentRef c1 = r1.FindComponent(1u);
        const ComponentRef c2 = r2.FindComponent(1u);
        CHECK(c1.slot == c2.slot && c1.slotGeneration == c2.slotGeneration);

        // Cross-world queries & mutations strictly rejected!
        CHECK(s1.GetNode(e2.Value()) == nullptr);
        CHECK(!s1.Components().IsAlive(c2));
        CHECK(s1.Components().Resolve(c2).Code() == ErrorCode::CrossContext);
        CHECK(s1.Components().Find(e2.Value(), kTypeSprite).Code() == ErrorCode::CrossContext);

        SceneCommand crossDestroy = SceneCommand::MakeDestroy(alloc, e2.Value());
        CHECK(s1.CommitBatch(Span<const SceneCommand>(&crossDestroy, 1u)).Code() == ErrorCode::CrossContext);

        SceneCommand crossParent = SceneCommand::MakeSetParent(alloc, e1.Value(), e2.Value(), false);
        CHECK(s1.CommitBatch(Span<const SceneCommand>(&crossParent, 1u)).Code() == ErrorCode::CrossContext);

        SceneCommand crossField = SceneCommand::MakeSetField(alloc, c2, 2u, FieldValue::FromInt64(42));
        CHECK(s1.CommitBatch(Span<const SceneCommand>(&crossField, 1u)).Code() == ErrorCode::CrossContext);

        // Verify World 2 untouched
        CHECK(s2.IsAlive(e2.Value()));
        CHECK(s2.Components().IsAlive(c2));
    }
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

// --- Test 3: Active-State Propagation, Visibility, Tint, SiblingOrder, FindInChildren (V04) ---
bool TestHierarchyActiveStateAndOrdering(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    {
        ComponentRegistry reg(alloc);
        CHECK(RegisterTestComponents(reg, alloc).IsOk());

        PresentationScene scene(PackWorld(1u, 1u), 32u, reg, alloc);
        CHECK(scene.Initialize().IsOk());
        CHECK(scene.ReserveComponentType(kBuiltinTransformTypeGuid, 32u).IsOk());
        CHECK(scene.ReserveComponentType(kTypeSprite, 32u).IsOk());
        CHECK(scene.ReserveComponentType(kTypeEffect, 32u).IsOk());

        // Spawn root + 3 children with siblingOrders 30, 10, 20 and Sprite + Effect on root and child10.
        Array<SceneCommand> initCmds(alloc);
        CHECK(initCmds.Reserve(16u));
        (void)initCmds.TryPushBack(
            SceneCommand::MakeSpawn(alloc, {1, 1}, 1u, Transform2D::Identity(), 0u, true, true, {0.5f, 1.0f, 1.0f, 0.5f}));
        (void)initCmds.TryPushBack(
            SceneCommand::MakeSpawn(alloc, {1, 2}, 2u, Transform2D::Identity(), 30u, true, true, ColorLinearRGBA::White()));
        (void)initCmds.TryPushBack(
            SceneCommand::MakeSpawn(alloc, {1, 3}, 3u, Transform2D::Identity(), 10u, true, true, {1.0f, 0.5f, 1.0f, 0.5f}));
        (void)initCmds.TryPushBack(
            SceneCommand::MakeSpawn(alloc, {1, 4}, 4u, Transform2D::Identity(), 20u, true, true, ColorLinearRGBA::White()));
        (void)initCmds.TryPushBack(SceneCommand::MakeSetParentTemp(alloc, 2u, {}, 1u, false, false, true, 30u));
        (void)initCmds.TryPushBack(SceneCommand::MakeSetParentTemp(alloc, 3u, {}, 1u, false, false, true, 10u));
        (void)initCmds.TryPushBack(SceneCommand::MakeSetParentTemp(alloc, 4u, {}, 1u, false, false, true, 20u));
        (void)initCmds.TryPushBack(SceneCommand::MakeAddComponentTemp(alloc, 1u, kTypeSprite, 1u, true, 101u));
        (void)initCmds.TryPushBack(SceneCommand::MakeAddComponentTemp(alloc, 1u, kTypeEffect, 2u, true, 102u));
        (void)initCmds.TryPushBack(SceneCommand::MakeAddComponentTemp(alloc, 3u, kTypeSprite, 3u, true, 103u));
        (void)initCmds.TryPushBack(SceneCommand::MakeAddComponentTemp(alloc, 3u, kTypeEffect, 4u, true, 104u));

        BatchCommitReceipt rc(alloc);
        CHECK(scene.CommitBatch(initCmds.AsSpan(), &rc).IsOk());
        const EntityRef root = rc.FindEntity(1u);
        const EntityRef c30 = rc.FindEntity(2u);
        const EntityRef c10 = rc.FindEntity(3u);
        const EntityRef c20 = rc.FindEntity(4u);
        const ComponentRef rootSprite = rc.FindComponent(101u);
        const ComponentRef rootEffect = rc.FindComponent(102u);
        const ComponentRef c10Sprite = rc.FindComponent(103u);
        const ComponentRef c10Effect = rc.FindComponent(104u);

        // Activation order: root (Sprite then Effect) -> c10 (Sprite then Effect)
        CHECK(rc.notifications.Size() == 4u);
        CHECK(rc.notifications.Data()[0].kind == SceneNotificationKind::ComponentActivated);
        CHECK(rc.notifications.Data()[0].component == rootSprite);
        CHECK(rc.notifications.Data()[1].component == rootEffect);
        CHECK(rc.notifications.Data()[2].component == c10Sprite);
        CHECK(rc.notifications.Data()[3].component == c10Effect);

        // Inherited tint: root (0.5, 1, 1, 0.5) * c10 (1, 0.5, 1, 0.5) = (0.5, 0.5, 1, 0.25)
        const PresentationNode* c10Node = scene.GetNode(c10);
        CHECK(c10Node != nullptr);
        CHECK(c10Node->inheritedTint.ApproxEquals({0.5f, 0.5f, 1.0f, 0.25f}));
        CHECK(c10Node->inheritedTint.PremultiplyOnce().ApproxEquals({0.125f, 0.125f, 0.25f, 0.25f}));

        // FindEntitiesInChildren: root first, then siblingOrder ascending (10, 20, 30)
        EntityRef found[4]{};
        uint32_t req = 0u;
        auto fRes = scene.FindEntitiesInChildren(root, false, Span<EntityRef>(found, 4u), req);
        CHECK(fRes.IsOk() && fRes.Value() == 4u);
        CHECK(found[0] == root && found[1] == c10 && found[2] == c20 && found[3] == c30);

        // Same-window disable then re-enable parent: ZERO activation notifications!
        {
            SceneCommand toggle[2] = {
                SceneCommand::MakeSetActive(alloc, root, false),
                SceneCommand::MakeSetActive(alloc, root, true),
            };
            BatchCommitReceipt rToggle(alloc);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(toggle, 2u), &rToggle).IsOk());
            CHECK(rToggle.notifications.IsEmpty());
        }

        // Pure hide/show: updates effectiveVisible, ZERO activation notifications, still active in FindInChildren!
        {
            SceneCommand hide = SceneCommand::MakeSetVisible(alloc, root, false);
            BatchCommitReceipt rHide(alloc);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(&hide, 1u), &rHide).IsOk());
            CHECK(rHide.notifications.IsEmpty());
            CHECK(!scene.GetNode(c10)->effectiveVisible);
            CHECK(scene.GetNode(c10)->activeInHierarchy);
            auto fHidden = scene.FindEntitiesInChildren(root, false, Span<EntityRef>(found, 4u), req);
            CHECK(fHidden.IsOk() && fHidden.Value() == 4u);
        }

        // Across two steps: step 1 disable root -> Deactivate in reverse order (c10 Effect, c10 Sprite, root Effect, root Sprite)
        {
            SceneCommand dis = SceneCommand::MakeSetActive(alloc, root, false);
            BatchCommitReceipt rDis(alloc);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(&dis, 1u), &rDis).IsOk());
            CHECK(rDis.notifications.Size() == 4u);
            CHECK(rDis.notifications.Data()[0].kind == SceneNotificationKind::ComponentDeactivated);
            CHECK(rDis.notifications.Data()[0].component == c10Effect);
            CHECK(rDis.notifications.Data()[1].component == c10Sprite);
            CHECK(rDis.notifications.Data()[2].component == rootEffect);
            CHECK(rDis.notifications.Data()[3].component == rootSprite);
            // Child preserves its own activeSelf!
            CHECK(scene.GetNode(c10)->activeSelf == true);
            CHECK(scene.GetNode(c10)->activeInHierarchy == false);
        }

        // While root is disabled: disable c10Effect AND re-enable root -> c10Effect stays inactive (ZERO activation for it!)
        {
            SceneCommand cmds[2] = {
                SceneCommand::MakeSetComponentEnabled(alloc, c10Effect, false),
                SceneCommand::MakeSetActive(alloc, root, true),
            };
            BatchCommitReceipt rRe(alloc);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(cmds, 2u), &rRe).IsOk());
            CHECK(rRe.notifications.Size() == 3u);
            CHECK(rRe.notifications.Data()[0].component == rootSprite);
            CHECK(rRe.notifications.Data()[1].component == rootEffect);
            CHECK(rRe.notifications.Data()[2].component == c10Sprite);
            CHECK(scene.Components().IsEffectiveActive(c10Effect).Value() == false);
        }
    }
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

// --- Test 4: World Transform Exact Math, Zero-Scale Atomic Rejection, Conflicts & PostUpdate Rollback (V04) ---
bool TestTransformReparentAndAtomicRollback(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    {
        ComponentRegistry reg(alloc);
        CHECK(RegisterTestComponents(reg, alloc).IsOk());

        PresentationScene scene(PackWorld(1u, 1u), 32u, reg, alloc);
        CHECK(scene.Initialize().IsOk());
        CHECK(scene.ReserveComponentType(kTypeSprite, 32u).IsOk());
        CHECK(scene.ReserveComponentType(kTypeEffect, 32u).IsOk());

        // Exact numerical vector from components.md line 79:
        // oldParent = [2,0,10 / 0,2,20], child.local = [1,0,3 / 0,1,4] -> child.world = [2,0,16 / 0,2,28]
        const Transform2D oldParentMat(2.0f, 0.0f, 10.0f, 0.0f, 2.0f, 20.0f);
        const Transform2D childLocalMat(1.0f, 0.0f, 3.0f, 0.0f, 1.0f, 4.0f);
        const Transform2D newParentMat(0.0f, -1.0f, 6.0f, 1.0f, 0.0f, 8.0f);

        auto oldParent = scene.SpawnEntity({2, 1}, oldParentMat);
        auto newParent = scene.SpawnEntity({2, 2}, Transform2D::Identity());
        auto child = scene.SpawnEntity({2, 3}, childLocalMat);
        auto zeroScaleParent = scene.SpawnEntity({2, 4}, Transform2D(0.0f, 0.0f, 5.0f, 0.0f, 0.0f, 7.0f));
        auto mirrorShearParent = scene.SpawnEntity({2, 5}, Transform2D(-2.0f, 0.5f, 3.0f, 0.0f, 1.5f, -4.0f));
        CHECK(oldParent.IsOk() && newParent.IsOk() && child.IsOk() && zeroScaleParent.IsOk() &&
              mirrorShearParent.IsOk());

        {
            SceneCommand attach = SceneCommand::MakeSetParent(alloc, child.Value(), oldParent.Value(), false);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(&attach, 1u)).IsOk());
            CHECK(scene.GetNode(child.Value())->worldMatrix.ApproxEquals(Transform2D(2.0f, 0.0f, 16.0f, 0.0f, 2.0f, 28.0f)));
        }

        // Zero-scale keepWorld reparent MUST fail atomically with SingularMatrix leaving original tree untouched!
        {
            const uint64_t verBefore = scene.CommitVersion();
            const uint64_t topoBefore = scene.TopologyVersion();
            const Transform2D localBefore = scene.GetNode(child.Value())->local;
            const Transform2D worldBefore = scene.GetNode(child.Value())->worldMatrix;

            SceneCommand badBatch[2] = {
                SceneCommand::MakeSetLocal(alloc, oldParent.Value(), Transform2D::Translation({99.0f, 99.0f})),
                SceneCommand::MakeSetParent(alloc, child.Value(), zeroScaleParent.Value(), true),
            };
            BatchCommitReceipt badRc(alloc);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(badBatch, 2u), &badRc).Code() ==
                  ErrorCode::SingularMatrix);
            CHECK(badRc.error.firstErrorIndex == 1u);
            CHECK(scene.CommitVersion() == verBefore && scene.TopologyVersion() == topoBefore);
            CHECK(scene.GetNode(oldParent.Value())->local.ApproxEquals(oldParentMat));
            CHECK(scene.GetNode(child.Value())->parent == oldParent.Value().local);
            CHECK(scene.GetNode(child.Value())->local.ApproxEquals(localBefore));
            CHECK(scene.GetNode(child.Value())->worldMatrix.ApproxEquals(worldBefore));
        }

        // Same-batch SetLocal(newParent) THEN keepWorld reparent -> exact [0,2,20 / -2,0,-10], world origin (16,28)
        {
            SceneCommand batch[2] = {
                SceneCommand::MakeSetLocal(alloc, newParent.Value(), newParentMat),
                SceneCommand::MakeSetParent(alloc, child.Value(), newParent.Value(), true),
            };
            CHECK(scene.CommitBatch(Span<const SceneCommand>(batch, 2u)).IsOk());
            const PresentationNode* cn = scene.GetNode(child.Value());
            CHECK(cn->parent == newParent.Value().local);
            CHECK(cn->local.ApproxEquals(Transform2D(0.0f, 2.0f, 20.0f, -2.0f, 0.0f, -10.0f)));
            CHECK(cn->worldMatrix.ApproxEquals(Transform2D(2.0f, 0.0f, 16.0f, 0.0f, 2.0f, 28.0f)));
            // Interpolation start reset to new world pose on reparent!
            CHECK(cn->interpolationStartWorld.ApproxEquals(cn->worldMatrix));
        }

        // KeepLocal check from components.md line 79: child local (3,4) under newParent -> world origin (2,11)
        {
            SceneCommand batch[2] = {
                SceneCommand::MakeSetLocal(alloc, child.Value(), childLocalMat),
                SceneCommand::MakeSetParent(alloc, child.Value(), newParent.Value(), false),
            };
            CHECK(scene.CommitBatch(Span<const SceneCommand>(batch, 2u)).IsOk());
            const PresentationNode* cn = scene.GetNode(child.Value());
            CHECK(fabsf(cn->worldMatrix.m02 - 2.0f) < 1e-4f && fabsf(cn->worldMatrix.m12 - 11.0f) < 1e-4f);
        }

        // Mirror + shear preservation on keepWorld reparent (no TRS loss!)
        {
            const Transform2D preWorld = scene.GetNode(child.Value())->worldMatrix;
            SceneCommand rep = SceneCommand::MakeSetParent(alloc, child.Value(), mirrorShearParent.Value(), true);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(&rep, 1u)).IsOk());
            CHECK(scene.GetNode(child.Value())->worldMatrix.ApproxEquals(preWorld, 1e-4f));
        }

        // Cycle rejection
        {
            SceneCommand cyc = SceneCommand::MakeSetParent(alloc, mirrorShearParent.Value(), child.Value(), false);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(&cyc, 1u)).Code() == ErrorCode::CyclicDependency);
        }

        // Destroy parent BEFORE reparent child in same batch -> conflict rejected atomically!
        {
            SceneCommand conflict[2] = {
                SceneCommand::MakeDestroy(alloc, mirrorShearParent.Value()),
                SceneCommand::MakeSetParent(alloc, child.Value(), oldParent.Value(), false),
            };
            CHECK(scene.CommitBatch(Span<const SceneCommand>(conflict, 2u)).Code() == ErrorCode::InvalidState);
            CHECK(scene.IsAlive(mirrorShearParent.Value()) && scene.IsAlive(child.Value()));
        }

        // Reparent child OUT first THEN destroy old parent in same batch -> child survives!
        {
            SceneCommand ok[2] = {
                SceneCommand::MakeSetParent(alloc, child.Value(), oldParent.Value(), false),
                SceneCommand::MakeDestroy(alloc, mirrorShearParent.Value()),
            };
            CHECK(scene.CommitBatch(Span<const SceneCommand>(ok, 2u)).IsOk());
            CHECK(!scene.IsAlive(mirrorShearParent.Value()) && scene.IsAlive(child.Value()));
            CHECK(scene.GetNode(child.Value())->parent == oldParent.Value().local);
        }

        // Stale parent handle is NEVER treated as root!
        {
            SceneCommand staleP = SceneCommand::MakeSetParent(alloc, child.Value(), mirrorShearParent.Value(), false);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(&staleP, 1u)).Code() == ErrorCode::InvalidHandle);
        }

        // Remove component then write old ComponentRef in same batch -> rejected; writing via TempBatchKey succeeds!
        {
            SceneCommand addS = SceneCommand::MakeAddComponent(alloc, child.Value(), kTypeSprite, 1u, true, 1u);
            BatchCommitReceipt rAdd(alloc);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(&addS, 1u), &rAdd).IsOk());
            const ComponentRef spRef = rAdd.FindComponent(1u);

            SceneCommand badWrite[3] = {
                SceneCommand::MakeRemoveComponent(alloc, spRef),
                SceneCommand::MakeAddComponent(alloc, child.Value(), kTypeSprite, 1u, true, 2u),
                SceneCommand::MakeSetField(alloc, spRef, 2u, FieldValue::FromInt64(99)),
            };
            CHECK(scene.CommitBatch(Span<const SceneCommand>(badWrite, 3u)).Code() == ErrorCode::StaleLease);
            CHECK(scene.Components().IsAlive(spRef));

            SceneCommand goodWrite[3] = {
                SceneCommand::MakeRemoveComponent(alloc, spRef),
                SceneCommand::MakeAddComponent(alloc, child.Value(), kTypeSprite, 1u, true, 2u),
                SceneCommand::MakeSetFieldTemp(alloc, 2u, 2u, FieldValue::FromInt64(99)),
            };
            BatchCommitReceipt rGood(alloc);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(goodWrite, 3u), &rGood).IsOk());
            CHECK(!scene.Components().IsAlive(spRef));
            const ComponentRef spNew = rGood.FindComponent(2u);
            CHECK(spNew.slotGeneration == spRef.slotGeneration + 1u);
            CHECK(scene.Components().ReadField(spNew, 2u).Value().intValue == 99);
        }

        // Last PostUpdate failure injection: ZERO entities/notifications published; retry publishes ONCE!
        {
            struct FailHookState {
                bool shouldFail = true;
                uint32_t calls = 0u;
            } hookState;
            auto hook = [](void* ud, uint64_t, Span<const SceneNotification>) noexcept -> Result<void> {
                auto* st = static_cast<FailHookState*>(ud);
                ++st->calls;
                return st->shouldFail ? Fail(ErrorCode::InternalError, "injected post-update failure") : Result<void>{};
            };

            const uint64_t verBefore = scene.CommitVersion();
            const uint32_t aliveBefore = scene.Entities().AliveCount();
            SceneCommand cmds[2] = {
                SceneCommand::MakeSpawn(alloc, {9, 9}, 1u),
                SceneCommand::MakeAddComponentTemp(alloc, 1u, kTypeSprite, 1u, true, 2u),
            };
            BatchCommitReceipt rFail(alloc);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(cmds, 2u), &rFail, hook, &hookState).Code() ==
                  ErrorCode::InternalError);
            CHECK(hookState.calls == 1u);
            CHECK(scene.CommitVersion() == verBefore);
            CHECK(scene.Entities().AliveCount() == aliveBefore);
            CHECK(!scene.ResolveUuid({9, 9}).local.IsValid());
            CHECK(rFail.notifications.IsEmpty());

            // Retry with original input -> publishes ONCE!
            hookState.shouldFail = false;
            BatchCommitReceipt rOk(alloc);
            CHECK(scene.CommitBatch(Span<const SceneCommand>(cmds, 2u), &rOk, hook, &hookState).IsOk());
            CHECK(scene.CommitVersion() == verBefore + 1u);
            CHECK(scene.Entities().AliveCount() == aliveBefore + 1u);
            CHECK(rOk.notifications.Size() == 1u);
        }
    }
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

// Helper: builds the exact 3-asset dual-weapon PrefabSourceLibrary from components.md lines 114-171.
Result<void> BuildDualWeaponSourceLibrary(PrefabSourceLibrary& lib, AllocatorContext alloc, uint32_t leftOrder = 0u,
                                          uint32_t rightOrder = 1u, bool includeVariantOverride = true) noexcept {
    // 1. Weapon asset 0x0020000000000004
    {
        PrefabSourceAsset weapon(alloc, kAssetWeapon);
        PrefabSourceNode n9(alloc);
        n9.id = {0u, 9u};
        PrefabSourceComponent c7(alloc);
        c7.key = 7u;
        c7.typeGuid = kTypeWeapon;
        c7.schemaVersion = 1u;
        PrefabSourceField f101(alloc);
        f101.fieldId = 101u;
        auto white = FieldValue::FromFloat4({1.0f, 1.0f, 1.0f, 1.0f});
        if (!white) {
            return white.GetError();
        }
        f101.value = std::move(white.Value());
        PrefabSourceField f102(alloc);
        f102.fieldId = 102u;
        f102.hasRefTarget = true;
        f102.refTarget.domain = RefTargetDomain::Internal;
        f102.refTarget.nodeUuid = {0u, 9u};
        if (!c7.fields.Reserve(2u) || !c7.fields.TryPushBack(std::move(f101)) ||
            !c7.fields.TryPushBack(std::move(f102)) || !n9.components.Reserve(1u) ||
            !n9.components.TryPushBack(std::move(c7)) || !weapon.nodes.Reserve(1u) ||
            !weapon.nodes.TryPushBack(std::move(n9))) {
            return Fail(ErrorCode::OutOfMemory, "weapon");
        }
        Result<void> r = lib.Register(std::move(weapon));
        if (!r) {
            return r;
        }
    }
    // 2. Character asset 0x0020000000000003
    {
        PrefabSourceAsset ch(alloc, kAssetCharacter);
        PrefabSourceNode n1(alloc);
        n1.id = {0u, 1u};
        if (!ch.nodes.Reserve(1u) || !ch.nodes.TryPushBack(std::move(n1)) || !ch.includes.Reserve(2u) ||
            !ch.includes.TryPushBack(PrefabSourceInclude{{0u, 2u}, {0u, 1u}, leftOrder, kAssetWeapon}) ||
            !ch.includes.TryPushBack(PrefabSourceInclude{{0u, 3u}, {0u, 1u}, rightOrder, kAssetWeapon})) {
            return Fail(ErrorCode::OutOfMemory, "character");
        }
        Result<void> r = lib.Register(std::move(ch));
        if (!r) {
            return r;
        }
    }
    // 3. Variant asset 0x0020000000000002
    {
        PrefabSourceAsset var(alloc, kAssetCharacterVariant);
        var.baseAssetGuid = kAssetCharacter;
        if (includeVariantOverride) {
            PrefabTreeOverride ov(alloc);
            ov.action = PrefabOverrideAction::SetField;
            if (!ov.sites.Reserve(1u) || !ov.sites.TryPushBack(EntityUUID{0u, 3u})) {
                return Fail(ErrorCode::OutOfMemory, "variant site");
            }
            ov.nodeUuid = {0u, 9u};
            ov.componentKey = 7u;
            ov.typeGuid = kTypeWeapon;
            ov.fieldId = 101u;
            auto red = FieldValue::FromFloat4({1.0f, 0.25f, 0.25f, 1.0f});
            if (!red) {
                return red.GetError();
            }
            ov.fieldValue = std::move(red.Value());
            if (!var.overrides.Reserve(1u) || !var.overrides.TryPushBack(std::move(ov))) {
                return Fail(ErrorCode::OutOfMemory, "variant ov");
            }
        }
        Result<void> r = lib.Register(std::move(var));
        if (!r) {
            return r;
        }
    }
    return {};
}

// --- Test 5: Dual-Weapon NPTR v1 568B/572B Exact SHA-256, UUID Vectors, Overrides, Remapping, Capacity (V09) ---
bool TestPrefabTreeVectorsAndRemapping(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    {
        ComponentRegistry reg(alloc);
        CHECK(RegisterTestComponents(reg, alloc).IsOk());

        PrefabSourceLibrary lib(alloc);
        CHECK(BuildDualWeaponSourceLibrary(lib, alloc, 0u, 1u, true).IsOk());

        PrefabTreeDiagnostic diag{};
        auto treeRes = lib.Expand(kAssetCharacterVariant, reg, {}, {}, &diag);
        CHECK(treeRes.IsOk());
        const PrefabTree& tree = treeRes.Value();

        // Encode NBL1 + NPTR v1 and check EXACT 568B/572B layout, offset 552 = 00 00 80 3e, and EXACT SHA-256!
        auto encodedBody = EncodePrefabTreeNptr(tree, alloc, false, &diag);
        auto encodedNbl1 = EncodePrefabTreeNptr(tree, alloc, true, &diag);
        CHECK(encodedBody.IsOk() && encodedNbl1.IsOk());
        CHECK(encodedBody.Value().Size() == 568u);
        CHECK(encodedNbl1.Value().Size() == 572u);

        const uint8_t* b = encodedBody.Value().Data();
        CHECK(b[552] == 0x00u && b[553] == 0x00u && b[554] == 0x80u && b[555] == 0x3eu);

        uint8_t sha[32]{};
        char shaHex[65]{};
        ComputeSha256(encodedNbl1.Value().AsSpan(), sha);
        Sha256ToHex(sha, shaHex);
        CHECK(strcmp(shaHex, "665daa8d87bef4db50d46f0bda164ec0b1d8f1271d8ab0db0f975258fb5406f6") == 0);

        // P01 Contract cross-check: ValidateNptrBody & DerivePrefabEntityUuid & ComponentRef layout!
        {
            namespace p01 = nova::presentation::contract;
            static_assert(sizeof(nova::scene::ComponentRef) == sizeof(p01::ComponentRef));
            static_assert(offsetof(nova::scene::ComponentRef, type) == offsetof(p01::ComponentRef, typeGuid));
            static_assert(offsetof(nova::scene::ComponentRef, slot) == offsetof(p01::ComponentRef, slot));
            static_assert(offsetof(nova::scene::ComponentRef, slotGeneration) ==
                          offsetof(p01::ComponentRef, slotGeneration));
            static_assert(static_cast<uint16_t>(FieldValueKind::Bool) == static_cast<uint16_t>(p01::PrefabFieldType::BoolU8));
            static_assert(static_cast<uint16_t>(FieldValueKind::Float4) == static_cast<uint16_t>(p01::PrefabFieldType::RgbaF32));
            static_assert(static_cast<uint16_t>(FieldValueKind::AssetRef) == static_cast<uint16_t>(p01::PrefabFieldType::AssetRef));

            const uint8_t* unwrappedBody = nullptr;
            size_t unwrappedSize = 0u;
            p01::FirstError p01Err{};
            CHECK(p01::UnwrapNbl1Envelope(encodedNbl1.Value().Data(), encodedNbl1.Value().Size(), unwrappedBody,
                                          unwrappedSize, p01Err));
            p01::NptrHeader p01Hdr{};
            CHECK(p01::ValidateNptrBody(unwrappedBody, unwrappedSize, 1u, p01Hdr, p01Err));
            CHECK(p01Hdr.bodyBytes == 568u && p01Hdr.nodes.count == 3u && p01Hdr.components.count == 2u);

            const p01::EntityUUID p01Site3[1] = {{0u, 3u}};
            const p01::EntityUUID p01Right =
                p01::DerivePrefabEntityUuid(7u, 41u, p01::AssetGUID{kAssetCharacterVariant}, p01Site3, 1u, {0u, 9u});
            CHECK(p01Right.high == UINT64_C(0x74febb0f231c2ece) && p01Right.low == UINT64_C(0x16398d6dd56676d1));
        }

        // Round-trip decode
        auto decodedRes = DecodePrefabTreeNptr(encodedNbl1.Value().AsSpan(), kAssetCharacterVariant, reg, alloc, true, &diag);
        CHECK(decodedRes.IsOk());
        const PrefabTree& decoded = decodedRes.Value();
        CHECK(decoded.nodes.Size() == 3u && decoded.components.Size() == 2u && decoded.fields.Size() == 4u &&
              decoded.refs.Size() == 2u);

        // Exact Mix64 v1 UUID derivation vectors from components.md lines 213-216 (salt=7, root=0x0020000000000002)
        const EntityUUID u41Root = DerivePrefabNodeUuid(7u, 41u, kAssetCharacterVariant, {}, {0u, 1u});
        const EntityUUID site2[1] = {{0u, 2u}};
        const EntityUUID site3[1] = {{0u, 3u}};
        const EntityUUID u41Left = DerivePrefabNodeUuid(7u, 41u, kAssetCharacterVariant, Span<const EntityUUID>(site2, 1u), {0u, 9u});
        const EntityUUID u41Right = DerivePrefabNodeUuid(7u, 41u, kAssetCharacterVariant, Span<const EntityUUID>(site3, 1u), {0u, 9u});
        const EntityUUID u42Right = DerivePrefabNodeUuid(7u, 42u, kAssetCharacterVariant, Span<const EntityUUID>(site3, 1u), {0u, 9u});

        CHECK(u41Root == (EntityUUID{UINT64_C(0x06577ce0bf6aa292), UINT64_C(0xad0bdf9483ac0e61)}));
        CHECK(u41Left == (EntityUUID{UINT64_C(0x68d3c2ea50d622fb), UINT64_C(0x84f9edaa20dbf365)}));
        CHECK(u41Right == (EntityUUID{UINT64_C(0x74febb0f231c2ece), UINT64_C(0x16398d6dd56676d1)}));
        CHECK(u42Right == (EntityUUID{UINT64_C(0x52c579ef3b6fba7e), UINT64_C(0xffa963a1717dd05a)}));

        // Instantiate inst 41 & inst 42 into PresentationScene and verify UUIDs + reference remapping!
        PresentationScene scene(PackWorld(1u, 1u), 32u, reg, alloc);
        CHECK(scene.Initialize().IsOk());
        CHECK(scene.ReserveComponentType(kTypeWeapon, 16u).IsOk());
        CHECK(scene.ReserveComponentType(kTypeSpawnAttr, 8u).IsOk());

        PrefabTreeInstantiateOptions opts{};
        opts.rootAssetGuid = kAssetCharacterVariant;
        opts.uuidSalt = 7u;
        opts.useExplicitInstanceId = true;
        opts.explicitInstanceId = 41u;
        auto inst41 = InstantiatePrefabTree(scene, decoded, opts, alloc, &diag);
        CHECK(inst41.IsOk());
        CHECK(inst41.Value().NodeAt(0u)->instanceUuid == u41Root);
        CHECK(inst41.Value().NodeAt(1u)->instanceUuid == u41Left);
        CHECK(inst41.Value().NodeAt(2u)->instanceUuid == u41Right);

        const auto* leftComp = inst41.Value().FindComponent(1u, kTypeWeapon, 7u);
        const auto* rightComp = inst41.Value().FindComponent(2u, kTypeWeapon, 7u);
        CHECK(leftComp != nullptr && rightComp != nullptr);
        CHECK(scene.Components().ReadField(leftComp->ref, 101u).Value().float4Value.ApproxEquals({1.0f, 1.0f, 1.0f, 1.0f}));
        CHECK(scene.Components().ReadField(rightComp->ref, 101u).Value().float4Value.ApproxEquals({1.0f, 0.25f, 0.25f, 1.0f}));
        // Field 102 remapped to each side's own newly derived entity!
        const FieldValueView leftRef = scene.Components().ReadField(leftComp->ref, 102u).Value();
        const FieldValueView rightRef = scene.Components().ReadField(rightComp->ref, 102u).Value();
        CHECK(leftRef.resolvedRef.entity == inst41.Value().NodeAt(1u)->entity && leftRef.resolvedRef.uuid == u41Left);
        CHECK(rightRef.resolvedRef.entity == inst41.Value().NodeAt(2u)->entity && rightRef.resolvedRef.uuid == u41Right);

        opts.explicitInstanceId = 42u;
        auto inst42 = InstantiatePrefabTree(scene, decoded, opts, alloc, &diag);
        CHECK(inst42.IsOk());
        CHECK(inst42.Value().NodeAt(2u)->instanceUuid == u42Right);
        const auto* rightComp42 = inst42.Value().FindComponent(2u, kTypeWeapon, 7u);
        CHECK(scene.Components().ReadField(rightComp42->ref, 102u).Value().resolvedRef.uuid == u42Right);

        // Layered overrides + ClearField restoring variant light-red, and removing variant restoring white!
        {
            PrefabTreeOverride callerBlue(alloc);
            callerBlue.action = PrefabOverrideAction::SetField;
            CHECK(callerBlue.sites.Reserve(1u) && callerBlue.sites.TryPushBack(EntityUUID{0u, 3u}));
            callerBlue.nodeUuid = {0u, 9u};
            callerBlue.componentKey = 7u;
            callerBlue.typeGuid = kTypeWeapon;
            callerBlue.fieldId = 101u;
            callerBlue.fieldValue = std::move(FieldValue::FromFloat4({0.0f, 0.0f, 1.0f, 1.0f}).Value());

            auto tBlue = lib.Expand(kAssetCharacterVariant, reg, {}, Span<const PrefabTreeOverride>(&callerBlue, 1u), &diag);
            CHECK(tBlue.IsOk());
            CHECK(tBlue.Value().fields.Data()[2].value.float4Value.ApproxEquals({0.0f, 0.0f, 1.0f, 1.0f}));

            // Explicit ClearField in caller layer restores Variant's light red (whereas writing 0 stays 0!)
            PrefabTreeOverride sceneBlue = std::move(callerBlue.Clone(alloc).Value());
            PrefabTreeOverride callerClear(alloc);
            callerClear.action = PrefabOverrideAction::ClearField;
            CHECK(callerClear.sites.Reserve(1u) && callerClear.sites.TryPushBack(EntityUUID{0u, 3u}));
            callerClear.nodeUuid = {0u, 9u};
            callerClear.componentKey = 7u;
            callerClear.typeGuid = kTypeWeapon;
            callerClear.fieldId = 101u;
            auto tRestored = lib.Expand(kAssetCharacterVariant, reg, Span<const PrefabTreeOverride>(&sceneBlue, 1u),
                                        Span<const PrefabTreeOverride>(&callerClear, 1u), &diag);
            CHECK(tRestored.IsOk());
            CHECK(tRestored.Value().fields.Data()[2].value.float4Value.ApproxEquals({1.0f, 0.25f, 0.25f, 1.0f}));

            // Zero value is NOT clear
            PrefabTreeOverride callerZero = std::move(callerBlue.Clone(alloc).Value());
            callerZero.fieldValue = std::move(FieldValue::FromFloat4({0.0f, 0.0f, 0.0f, 0.0f}).Value());
            auto tZero = lib.Expand(kAssetCharacterVariant, reg, {}, Span<const PrefabTreeOverride>(&callerZero, 1u), &diag);
            CHECK(tZero.IsOk());
            CHECK(tZero.Value().fields.Data()[2].value.float4Value.ApproxEquals({0.0f, 0.0f, 0.0f, 0.0f}));
        }

        // Reorder left/right sibling order: draw order flips, right STILL gets light-red, derived UUIDs UNCHANGED!
        {
            PrefabSourceLibrary reorderedLib(alloc);
            CHECK(BuildDualWeaponSourceLibrary(reorderedLib, alloc, 1u, 0u, true).IsOk());
            auto reordered = reorderedLib.Expand(kAssetCharacterVariant, reg, {}, {}, &diag);
            CHECK(reordered.IsOk());
            // Node 1 is now right (site 3, order 0), node 2 is left (site 2, order 1)!
            CHECK(reordered.Value().SiteChainOf(1u)[0] == (EntityUUID{0u, 3u}));
            CHECK(reordered.Value().SiteChainOf(2u)[0] == (EntityUUID{0u, 2u}));
            CHECK(reordered.Value().fields.Data()[0].value.float4Value.ApproxEquals({1.0f, 0.25f, 0.25f, 1.0f}));
            CHECK(reordered.Value().fields.Data()[2].value.float4Value.ApproxEquals({1.0f, 1.0f, 1.0f, 1.0f}));
            // Derived UUIDs remain identical regardless of sibling order!
            CHECK(DerivePrefabNodeUuid(7u, 41u, kAssetCharacterVariant, reordered.Value().SiteChainOf(1u),
                                       reordered.Value().nodes.Data()[1].templateUuid) == u41Right);
            CHECK(DerivePrefabNodeUuid(7u, 41u, kAssetCharacterVariant, reordered.Value().SiteChainOf(2u),
                                       reordered.Value().nodes.Data()[2].templateUuid) == u41Left);
        }

        // Spawn-attribute (field 101 = Int64(42)) vs Weapon (field 101 = Float4) scope & type mismatch (components.md line 244)
        {
            PrefabTree spawnTree(alloc);
            spawnTree.rootAssetGuid = UINT64_C(0x0020000000000001);
            CHECK(spawnTree.nodes.Reserve(1u) &&
                  spawnTree.nodes.TryPushBack(PrefabTreeNode{{0u, 1u}, 0u, 0u, kNptrNoParent, 0u, {}, true, true}));
            CHECK(spawnTree.components.Reserve(1u) &&
                  spawnTree.components.TryPushBack(PrefabTreeComponent{0u, 0u, 1u, kTypeSpawnAttr, 1u, true, 0u, 1u}));
            CHECK(spawnTree.fields.Reserve(1u) &&
                  spawnTree.fields.TryPushBack(PrefabTreeField(101u, FieldValue::FromInt64(42))));
            CHECK(ValidatePrefabTree(spawnTree, reg, &diag).IsOk());

            PrefabTreeInstantiateOptions sOpts{};
            sOpts.rootAssetGuid = UINT64_C(0x0020000000000001);
            auto sInst = InstantiatePrefabTree(scene, spawnTree, sOpts, alloc, &diag);
            CHECK(sInst.IsOk());
            CHECK(scene.Components().ReadField(sInst.Value().components.Data()[0].ref, 101u).Value().intValue == 42);

            // Swap field type to Float4 on SpawnAttr -> rejected pre-assembly!
            spawnTree.fields.Data()[0].value = std::move(FieldValue::FromFloat4({1.0f, 1.0f, 1.0f, 1.0f}).Value());
            CHECK(ValidatePrefabTree(spawnTree, reg, &diag).Code() == ErrorCode::IncompatibleContent);
        }

        // Adjacent 64-bit GUIDs 0x0020000000000000 vs 0x0020000000000001 distinct, zero GUID rejected (V09)
        {
            const AssetGUID g0 = UINT64_C(0x0020000000000000);
            const AssetGUID g1 = UINT64_C(0x0020000000000001);
            CHECK(IsValidAssetGuid(g0) && IsValidAssetGuid(g1) && !IsValidAssetGuid(0u));
            CHECK(DerivePrefabNodeUuid(1u, 1u, g0, {}, {0u, 1u}) != DerivePrefabNodeUuid(1u, 1u, g1, {}, {0u, 1u}));
            CHECK(DecodePrefabTreeNptr(encodedNbl1.Value().AsSpan(), 0u, reg, alloc, true, &diag).Code() ==
                  ErrorCode::InvalidArgument);
        }

        // Negative corruption vectors (trailing byte, unknown flag, bad version, cyclic include)
        {
            Array<uint8_t> trailing(alloc);
            CHECK(trailing.Reserve(encodedNbl1.Value().Size() + 1u));
            for (size_t i = 0; i < encodedNbl1.Value().Size(); ++i) {
                (void)trailing.TryPushBack(encodedNbl1.Value().Data()[i]);
            }
            (void)trailing.TryPushBack(0u);
            CHECK(DecodePrefabTreeNptr(trailing.AsSpan(), kAssetCharacterVariant, reg, alloc, true, &diag).Code() ==
                  ErrorCode::IncompatibleContent);

            Array<uint8_t> badFlags(alloc);
            CHECK(badFlags.Reserve(encodedBody.Value().Size()));
            for (size_t i = 0; i < encodedBody.Value().Size(); ++i) {
                (void)badFlags.TryPushBack(encodedBody.Value().Data()[i]);
            }
            badFlags.Data()[96u + 56u] |= 0x80u; // Unknown node flag bit!
            CHECK(DecodePrefabTreeNptr(badFlags.AsSpan(), kAssetCharacterVariant, reg, alloc, false, &diag).Code() ==
                  ErrorCode::IncompatibleContent);

            // Cyclic include dependency A -> B -> A
            PrefabSourceLibrary cycLib(alloc);
            PrefabSourceAsset a(alloc, UINT64_C(0x0030000000000001));
            PrefabSourceNode an(alloc);
            an.id = {0u, 1u};
            CHECK(a.nodes.Reserve(1u) && a.nodes.TryPushBack(std::move(an)));
            CHECK(a.includes.Reserve(1u) &&
                  a.includes.TryPushBack(PrefabSourceInclude{{0u, 2u}, {0u, 1u}, 0u, UINT64_C(0x0030000000000002)}));
            PrefabSourceAsset bAsset(alloc, UINT64_C(0x0030000000000002));
            PrefabSourceNode bn(alloc);
            bn.id = {0u, 1u};
            CHECK(bAsset.nodes.Reserve(1u) && bAsset.nodes.TryPushBack(std::move(bn)));
            CHECK(bAsset.includes.Reserve(1u) &&
                  bAsset.includes.TryPushBack(PrefabSourceInclude{{0u, 3u}, {0u, 1u}, 0u, UINT64_C(0x0030000000000001)}));
            CHECK(cycLib.Register(std::move(a)).IsOk() && cycLib.Register(std::move(bAsset)).IsOk());
            CHECK(cycLib.Expand(UINT64_C(0x0030000000000001), reg, {}, {}, &diag).Code() == ErrorCode::CyclicDependency);
        }

        // Atomic capacity preflight (components.md line 230): 5 free nodes left, request 2 chars (6 nodes) -> fail cleanly!
        {
            PresentationScene tightScene(PackWorld(3u, 1u), 5u, reg, alloc);
            CHECK(tightScene.Initialize().IsOk());
            CHECK(tightScene.ReserveComponentType(kTypeWeapon, 8u).IsOk());
            tightScene.SetNextInstanceSequence(100u);

            PrefabTreeInstantiateOptions bOpts{};
            bOpts.rootAssetGuid = kAssetCharacterVariant;
            bOpts.uuidSalt = 7u;
            CHECK(InstantiatePrefabTreeBatch(tightScene, decoded, 2u, bOpts, alloc, &diag).Code() ==
                  ErrorCode::OutOfCapacity);
            CHECK(tightScene.Entities().AvailableCount() == 5u);
            CHECK(tightScene.NextInstanceSequence() == 100u);

            // With sufficient capacity (6 nodes), retry produces 2 instances with IDs 100 and 101!
            PresentationScene roomScene(PackWorld(4u, 1u), 6u, reg, alloc);
            CHECK(roomScene.Initialize().IsOk());
            CHECK(roomScene.ReserveComponentType(kTypeWeapon, 8u).IsOk());
            roomScene.SetNextInstanceSequence(100u);
            auto two = InstantiatePrefabTreeBatch(roomScene, decoded, 2u, bOpts, alloc, &diag);
            CHECK(two.IsOk() && two.Value().Size() == 2u);
            CHECK(two.Value().Data()[0].instanceId == 100u && two.Value().Data()[1].instanceId == 101u);
            CHECK(roomScene.NextInstanceSequence() == 102u);
            CHECK(roomScene.Entities().AvailableCount() == 0u);
        }
    }
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

// --- Test 6: Generation-Checked Pool Reuse, Tail Drain, Fence Gating, Late Ticket Rejection & HotReplace (V09) ---
bool TestPoolReuseAsyncTicketsAndHotReload(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    {
        ComponentRegistry reg(alloc);
        CHECK(RegisterTestComponents(reg, alloc).IsOk());

        PrefabSourceLibrary lib(alloc);
        CHECK(BuildDualWeaponSourceLibrary(lib, alloc, 0u, 1u, true).IsOk());
        auto tree = lib.Expand(kAssetCharacterVariant, reg);
        CHECK(tree.IsOk());

        const WorldKey w1 = PackWorld(1u, 1u);
        const WorldKey w2 = PackWorld(2u, 1u);
        PresentationScene s1(w1, 32u, reg, alloc);
        PresentationScene s2(w2, 32u, reg, alloc);
        CHECK(s1.Initialize().IsOk() && s2.Initialize().IsOk());
        CHECK(s1.ReserveComponentType(kTypeWeapon, 16u).IsOk() && s2.ReserveComponentType(kTypeWeapon, 16u).IsOk());

        PrefabInstancePool pool1(77u, w1, alloc);
        PrefabInstancePool pool2(77u, w2, alloc);

        // Prewarm 1 slot (maxSlots=1) -> ZERO visible entities spawned yet!
        auto bucketRes = pool1.PrepareAndPrewarm(s1, kAssetCharacterVariant, 0xABCD1111ULL, 1u, tree.Value(), 1u, 1u);
        CHECK(bucketRes.IsOk());
        const PoolBucketKey bKey1 = bucketRes.Value();
        CHECK(s1.Entities().AliveCount() == 0u);

        // Cross-world acquire rejected!
        PrefabTreeInstantiateOptions opts{};
        opts.uuidSalt = 7u;
        CHECK(pool2.Acquire(s2, bKey1, opts).Code() == ErrorCode::CrossContext);
        CHECK(pool1.Acquire(s2, bKey1, opts).Code() == ErrorCode::CrossContext);

        // Acquire instance A
        auto instA = pool1.Acquire(s1, bKey1, opts);
        CHECK(instA.IsOk());
        CHECK(s1.Entities().AliveCount() == 3u);
        const EntityRef aRoot = pool1.ResolveInstance(instA.Value()).Value()->RootEntity();
        CHECK(pool1.DeliverCallback(instA.Value(), 0.25, 55u).IsOk());
        CHECK(pool1.ReadState(instA.Value()).Value().materialOverrideTag == 55u);

        // Pool exhausted at maxSlots=1
        CHECK(pool1.Acquire(s1, bKey1, opts).Code() == ErrorCode::OutOfCapacity);

        // Release A with DetachTail + GPU fence token 10
        TailLeaseRef tailLease{};
        CHECK(pool1.Release(s1, instA.Value(), ReleaseTailPolicy::DetachTail, 10u, &tailLease).IsOk());
        CHECK(tailLease.IsValid());
        CHECK(s1.Entities().AliveCount() == 0u);
        CHECK(!s1.IsAlive(aRoot));

        // Duplicate release of A fails immediately; slot is DrainingTail -> cannot reuse yet!
        CHECK(pool1.Release(s1, instA.Value()).Code() == ErrorCode::StaleLease);
        CHECK(pool1.Acquire(s1, bKey1, opts).Code() == ErrorCode::OutOfCapacity);
        CHECK(pool1.BucketStats(bKey1).Value().drainingTail == 1u);

        // Complete tail -> moves to WaitingFence (still cannot reuse before fence 10 completes!)
        CHECK(pool1.CompleteTail(tailLease).IsOk());
        CHECK(pool1.CompleteTail(tailLease).Code() == ErrorCode::StaleLease); // Duplicate tail complete rejected!
        CHECK(pool1.BucketStats(bKey1).Value().waitingFence == 1u);
        CHECK(pool1.Acquire(s1, bKey1, opts).Code() == ErrorCode::OutOfCapacity);

        // Fence 9 not enough, fence 10 unlocks slot!
        pool1.NotifyFenceComplete(9u);
        CHECK(pool1.Acquire(s1, bKey1, opts).Code() == ErrorCode::OutOfCapacity);
        pool1.NotifyFenceComplete(10u);
        CHECK(pool1.BucketStats(bKey1).Value().available == 1u);

        // Acquire instance B reuses slot 0 with bumped generation & clean reset state!
        auto instB = pool1.Acquire(s1, bKey1, opts);
        CHECK(instB.IsOk());
        CHECK(instB.Value().slotIndex == instA.Value().slotIndex);
        CHECK(instB.Value().generation == instA.Value().generation + 1u);
        CHECK(instB.Value().instanceId != instA.Value().instanceId);
        CHECK(pool1.BucketStats(bKey1).Value().totalReuses == 1u);
        CHECK(pool1.ReadState(instB.Value()).Value().playbackTime == 0.0);
        CHECK(pool1.ReadState(instB.Value()).Value().materialOverrideTag == 0u);

        // Late callback & late release targeting A MUST fail and leave B 100% untouched!
        CHECK(pool1.DeliverCallback(instA.Value(), 9.0, 999u).Code() == ErrorCode::StaleLease);
        CHECK(pool1.Release(s1, instA.Value()).Code() == ErrorCode::StaleLease);
        CHECK(pool1.ReadState(instB.Value()).Value().playbackTime == 0.0);
        CHECK(pool1.ReadState(instB.Value()).Value().materialOverrideTag == 0u);
        CHECK(pool1.ReadState(instB.Value()).Value().callbackCount == 0u);
        CHECK(pool1.ResolveInstance(instB.Value()).IsOk());
        CHECK(pool1.Release(s1, instB.Value()).IsOk());

        // Async ticket cancellation, destroyed parent rejection, and post-publish cancel semantics
        {
            auto tCancel = pool1.RequestAsync(s1, bKey1);
            CHECK(tCancel.IsOk());
            CHECK(pool1.CancelAsync(tCancel.Value()).IsOk());
            CHECK(pool1.CompleteAsync(tCancel.Value(), s1, opts).Code() == ErrorCode::Canceled);

            auto parentHolder = s1.SpawnEntity({8, 8});
            CHECK(parentHolder.IsOk());
            auto tParentDead = pool1.RequestAsync(s1, bKey1, parentHolder.Value(), false);
            CHECK(tParentDead.IsOk());
            SceneCommand killP = SceneCommand::MakeDestroy(alloc, parentHolder.Value());
            CHECK(s1.CommitBatch(Span<const SceneCommand>(&killP, 1u)).IsOk());
            CHECK(pool1.CompleteAsync(tParentDead.Value(), s1, opts).Code() == ErrorCode::InvalidHandle);

            auto tGood = pool1.RequestAsync(s1, bKey1);
            CHECK(tGood.IsOk());
            auto pubRef = pool1.CompleteAsync(tGood.Value(), s1, opts);
            CHECK(pubRef.IsOk());
            // Post-publish cancel returns AlreadyExists and does NOT destroy instance!
            CHECK(pool1.CancelAsync(tGood.Value()).Code() == ErrorCode::AlreadyExists);
            CHECK(pool1.ResolveInstance(pubRef.Value()).IsOk());
            // Keep pubRef alive across HotReplace to verify old lease isolation!

            // HotReplace with invalid candidate -> fails, epoch stays 1, old instance & bucket intact!
            PrefabTree badTree(alloc);
            badTree.rootAssetGuid = kAssetCharacterVariant;
            CHECK(pool1.HotReplace(s1, kAssetCharacterVariant, 0xBAD00000ULL, 1u, badTree, 1u, 2u).Code() ==
                  ErrorCode::InvalidArgument);
            CHECK(pool1.CatalogEpoch() == 1u);
            CHECK(pool1.ResolveInstance(pubRef.Value()).IsOk());

            // Pending ticket from epoch 1 invalidated after successful HotReplace to epoch 2!
            auto tStaleEpoch = pool1.RequestAsync(s1, bKey1);
            CHECK(tStaleEpoch.IsOk());
            auto hotKey = pool1.HotReplace(s1, kAssetCharacterVariant, 0xABCD2222ULL, 1u, tree.Value(), 1u, 2u);
            CHECK(hotKey.IsOk() && pool1.CatalogEpoch() == 2u);
            CHECK(pool1.CompleteAsync(tStaleEpoch.Value(), s1, opts).Code() == ErrorCode::StaleLease);
            // Existing live instance from epoch 1 remains valid until explicitly released!
            CHECK(pool1.ResolveInstance(pubRef.Value()).IsOk());
            // New instance acquires cleanly from epoch 2 bucket!
            auto newEpochInst = pool1.Acquire(s1, hotKey.Value(), opts);
            CHECK(newEpochInst.IsOk());
            CHECK(pool1.Release(s1, pubRef.Value()).IsOk());
            CHECK(pool1.Release(s1, newEpochInst.Value()).IsOk());
        }
    }
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

// --- Test 7: Round 8 component_slots ABA, Zombie Reclamation, OOM Rollback, Cross-Alloc Clone & Shutdown ---
bool TestComponentSlotsR8AbaZombieOomShutdown(HeapAllocator& heap) {
    const AllocatorContext alloc = heap.Context();
    constexpr TypeGUID kTypeR8Cap1 = UINT64_C(0x0000000000000081);
    constexpr TypeGUID kTypeR8Strings = UINT64_C(0x0000000000000082);
    {
        ComponentRegistry reg(alloc);
        CHECK(RegisterTestComponents(reg, alloc).IsOk());

        // Self-dependency & invalid FieldSchema rejection (R8 ComponentKindDesc guards)
        {
            ComponentKindDesc selfDep(alloc);
            selfDep.typeGuid = UINT64_C(0x0000000000000080);
            CHECK(selfDep.AddRequiredType(selfDep.typeGuid).Code() == ErrorCode::CyclicDependency);
            CHECK(selfDep.AddField({1u, FieldValueKind::None, FieldAccessDomain::Authoritative, false, true}).Code() ==
                  ErrorCode::InvalidArgument);
            CHECK(selfDep.AddField({1u, FieldValueKind::Int64, static_cast<FieldAccessDomain>(99u), false, true})
                      .Code() == ErrorCode::InvalidArgument);
        }

        // Register cap-1 test type and string-field test type
        {
            ComponentKindDesc cap1Desc(alloc);
            cap1Desc.typeGuid = kTypeR8Cap1;
            cap1Desc.schemaVersion = 1u;
            cap1Desc.cardinality = ComponentCardinality::Singleton;
            cap1Desc.domain = ComponentDomain::Presentation;
            CHECK(cap1Desc.AddField({1u, FieldValueKind::Int64, FieldAccessDomain::Authoritative, false, true}).IsOk());
            CHECK(reg.Register(std::move(cap1Desc)).IsOk());

            ComponentKindDesc strDesc(alloc);
            strDesc.typeGuid = kTypeR8Strings;
            strDesc.schemaVersion = 1u;
            strDesc.cardinality = ComponentCardinality::MultiInstance;
            strDesc.domain = ComponentDomain::Presentation;
            CHECK(strDesc.AddField({30u, FieldValueKind::Utf8String, FieldAccessDomain::Presentation, false, true}).IsOk());
            CHECK(strDesc.AddField({31u, FieldValueKind::Utf8String, FieldAccessDomain::Authoritative, false, true}).IsOk());
            CHECK(strDesc.AddField({32u, FieldValueKind::RefIndex, FieldAccessDomain::Authoritative, false, true}).IsOk());
            CHECK(reg.Register(std::move(strDesc)).IsOk());
        }

        // 1. Entity-index ABA isolation after destroy + recycle WITHOUT RemoveAllForEntity
        const WorldKey wKey = PackWorld(9u, 1u);
        EntityRegistry entities(4u, wKey);
        ComponentSlotStore store(entities, reg, alloc, 2u);
        CHECK(store.ReserveType(kTypeSprite, 4u).IsOk());
        CHECK(store.ReserveType(kTypeEffect, 4u).IsOk());
        CHECK(store.ReserveType(kTypeR8Cap1, 1u).IsOk());
        CHECK(store.ReserveType(kTypeR8Strings, 4u).IsOk());

        auto e1Res = entities.Create();
        CHECK(e1Res.IsOk());
        const EntityHandle e1 = e1Res.Value();
        const EntityRef e1Ref{wKey, e1};

        ComponentFieldEntry initSp(2u, FieldValue::FromInt64(111));
        auto spOld = store.Add(e1Ref, kTypeSprite, 1u, true, Span<const ComponentFieldEntry>(&initSp, 1u));
        auto efOldA = store.Add(e1Ref, kTypeEffect, 10u);
        auto efOldB = store.Add(e1Ref, kTypeEffect, 20u);
        auto cap1Old = store.Add(e1Ref, kTypeR8Cap1, 1u);
        CHECK(spOld.IsOk() && efOldA.IsOk() && efOldB.IsOk() && cap1Old.IsOk());
        CHECK(store.AvailableSlots(kTypeR8Cap1) == 0u);

        // Destroy e1 directly WITHOUT calling store.RemoveAllForEntity(e1), then recycle its entity index!
        CHECK(entities.MarkPendingDestroy(e1).IsOk());
        CHECK(entities.CommitDestroyImmediate(e1).IsOk());
        auto e2Res = entities.Create();
        CHECK(e2Res.IsOk());
        const EntityHandle e2 = e2Res.Value();
        const EntityRef e2Ref{wKey, e2};
        CHECK(e2.Index() == e1.Index() && e2.Generation() != e1.Generation());

        // Old refs stay dead, and e2 MUST NOT see any of e1's zombie components!
        CHECK(!store.IsAlive(spOld.Value()));
        CHECK(store.Resolve(spOld.Value()).Code() == ErrorCode::InvalidHandle);
        CHECK(store.Find(e2Ref, kTypeSprite).Code() == ErrorCode::NotFound);
        CHECK(store.Find(e2Ref, kTypeEffect).Code() == ErrorCode::NotFound);
        CHECK(store.EntityComponentCount(e2, kTypeEffect) == 0u);
        CHECK(store.OwnerStructureVersion(e2, kTypeEffect) == 0u);
        ComponentRef listBuf[4]{};
        uint32_t reqList = 99u;
        auto listRes = store.List(e2Ref, kTypeEffect, Span<ComponentRef>(listBuf, 4u), reqList);
        CHECK(listRes.IsOk() && listRes.Value() == 0u && reqList == 0u);

        // 2. Zombie reclamation at exact capacity=1 with generation bump, then retirement at maxSlotGeneration=2
        auto cap1New = store.Add(e2Ref, kTypeR8Cap1, 1u);
        CHECK(cap1New.IsOk());
        CHECK(cap1New.Value().slot == 0u && cap1New.Value().slotGeneration == 2u);
        CHECK(store.ActiveCount(kTypeR8Cap1) == 1u && store.RetiredSlots(kTypeR8Cap1) == 0u);
        CHECK(!store.IsAlive(cap1Old.Value()) && store.IsAlive(cap1New.Value()));

        // Stale RemoveAllForEntity(e1) MUST NOT disturb e2's live component!
        store.RemoveAllForEntity(e1);
        CHECK(store.IsAlive(cap1New.Value()));
        CHECK(store.ActiveCount(kTypeR8Cap1) == 1u);

        // Destroy e2 WITHOUT RemoveAllForEntity -> recycle to e3; gen==2 == maxSlotGeneration cannot be reclaimed!
        CHECK(entities.MarkPendingDestroy(e2).IsOk());
        CHECK(entities.CommitDestroyImmediate(e2).IsOk());
        auto e3Res = entities.Create();
        CHECK(e3Res.IsOk());
        const EntityHandle e3 = e3Res.Value();
        const EntityRef e3Ref{wKey, e3};
        CHECK(e3.Index() == e2.Index() && e3.Generation() != e2.Generation());
        CHECK(store.Add(e3Ref, kTypeR8Cap1, 1u).Code() == ErrorCode::OutOfCapacity);
        CHECK(store.AvailableSlots(kTypeR8Cap1) == 0u);
        // Explicit RemoveAllForEntity(e2) retires slot 0 permanently without wrapping generation!
        store.RemoveAllForEntity(e2);
        CHECK(store.RetiredSlots(kTypeR8Cap1) == 1u);
        CHECK(store.ActiveCount(kTypeR8Cap1) == 0u);
        CHECK(store.AvailableSlots(kTypeR8Cap1) == 0u);
        CHECK(store.Add(e3Ref, kTypeR8Cap1, 1u).Code() == ErrorCode::OutOfCapacity);

        // 3. Invalid callerDomain, uninitialized RefIndex, ColorLinearRGBA NaN/negative eps, AsyncInstantiateTicket guards
        auto strCompRes = store.Add(e3Ref, kTypeR8Strings, 1u);
        CHECK(strCompRes.IsOk());
        const ComponentRef strComp = strCompRes.Value();

        auto badDomainStr = FieldValue::FromString(alloc, "x");
        CHECK(badDomainStr.IsOk());
        CHECK(store.SetField(strComp, 30u, std::move(badDomainStr.Value()), static_cast<FieldAccessDomain>(99u))
                  .Code() == ErrorCode::InvalidArgument);

        FieldValue uninitRef = FieldValue::FromRefIndex(UINT32_MAX);
        CHECK(!uninitRef.IsValidValue());
        CHECK(store.SetField(strComp, 32u, std::move(uninitRef), FieldAccessDomain::Authoritative).Code() ==
              ErrorCode::IncompatibleContent);
        CHECK(FieldValue::FromRefIndex(0u).IsValidValue());

        const float quietNan = NAN;
        const ColorLinearRGBA white = ColorLinearRGBA::White();
        const ColorLinearRGBA nanColor{quietNan, 1.0f, 1.0f, 1.0f};
        CHECK(!white.ApproxEquals(white, -1e-5f));
        CHECK(!white.ApproxEquals(white, quietNan));
        CHECK(!nanColor.ApproxEquals(white, 1.0f));
        CHECK(!white.ApproxEquals(nanColor, 1.0f));

        AsyncInstantiateTicket badTicket{};
        badTicket.session = 1u;
        badTicket.world = wKey;
        badTicket.requestId = 1u;
        badTicket.catalogEpoch = 0u; // Zero catalogEpoch MUST be invalid!
        badTicket.bucketIndex = 0u;
        badTicket.assetGuid = kAssetCharacterVariant;
        badTicket.parentIsRoot = true;
        CHECK(!badTicket.IsValid());
        badTicket.catalogEpoch = 1u;
        CHECK(badTicket.IsValid());
        badTicket.parentIsRoot = false;
        badTicket.parent = EntityRef{PackWorld(99u, 1u), e3}; // Cross-world parent MUST be invalid!
        CHECK(!badTicket.IsValid());
        badTicket.parent = e3Ref;
        CHECK(badTicket.IsValid());

        // 4. Cross-allocator Utf8String clone in SetField (non-empty and empty)
        {
            HeapAllocator foreignHeap;
            {
                auto foreignVal = FieldValue::FromString(foreignHeap.Context(), "cross-allocator-utf8-payload-123456");
                CHECK(foreignVal.IsOk());
                CHECK(foreignHeap.ActiveBytes() > 0u);
                CHECK(store.SetField(strComp, 30u, std::move(foreignVal.Value()), FieldAccessDomain::Presentation)
                          .IsOk());
            }
            // Foreign value destroyed; foreignHeap must have ZERO leaked bytes while store still holds cloned string!
            CHECK(foreignHeap.ActiveBytes() == 0u);
            auto readBack = store.ReadField(strComp, 30u);
            CHECK(readBack.IsOk() && readBack.Value().stringValue == StringView("cross-allocator-utf8-payload-123456"));

            // Empty cross-allocator Utf8String
            {
                auto emptyForeign = FieldValue::FromString(foreignHeap.Context(), "");
                CHECK(emptyForeign.IsOk());
                CHECK(store.SetField(strComp, 31u, std::move(emptyForeign.Value()), FieldAccessDomain::Authoritative)
                          .IsOk());
            }
            CHECK(foreignHeap.ActiveBytes() == 0u);
            auto secondVal = FieldValue::FromString(alloc, "second-authoritative-field-value-987654");
            CHECK(secondVal.IsOk());
            CHECK(store.SetField(strComp, 31u, std::move(secondVal.Value()), FieldAccessDomain::Authoritative).IsOk());
        }

        // 5. CloneFields OOM rollback preserves caller outFields untouched at every allocation point (0, 1, 2)
        {
            Array<ComponentFieldEntry> callerOut(alloc);
            CHECK(callerOut.Reserve(1u));
            CHECK(callerOut.TryPushBack(ComponentFieldEntry(777u, FieldValue::FromInt64(12345))));

            for (uint32_t allow = 0u; allow < 3u; ++allow) {
                HeapAllocator oomBacking;
                CountdownFailAllocator failAlloc(oomBacking, allow);
                Result<void> r = store.CloneFields(strComp, failAlloc.Context(), callerOut);
                CHECK(r.Code() == ErrorCode::OutOfMemory);
                CHECK(failAlloc.InjectedFailures() >= 1u);
                CHECK(oomBacking.ActiveBytes() == 0u);
                // Caller's outFields MUST remain intact!
                CHECK(callerOut.Size() == 1u);
                CHECK(callerOut.Data()[0].id == 777u && callerOut.Data()[0].value.intValue == 12345);
            }

            // Healthy CloneFields replaces callerOut cleanly with both cloned string fields!
            CHECK(store.CloneFields(strComp, alloc, callerOut).IsOk());
            CHECK(callerOut.Size() == 2u);
            CHECK(callerOut.Data()[0].id == 30u &&
                  callerOut.Data()[0].value.stringValue.View() == StringView("cross-allocator-utf8-payload-123456"));
            CHECK(callerOut.Data()[1].id == 31u &&
                  callerOut.Data()[1].value.stringValue.View() ==
                      StringView("second-authoritative-field-value-987654"));
        }

        // 6. ComponentSlotStore::Shutdown() and ComponentRegistry::Shutdown() 0-leak teardown & clean re-init
        const uint64_t verBeforeShutdown = store.StructureVersion();
        store.Shutdown();
        CHECK(store.StructureVersion() == verBeforeShutdown + 1u);
        CHECK(!store.IsTypeInitialized(kTypeR8Strings));
        CHECK(store.ActiveCount(kTypeR8Strings) == 0u);
        CHECK(!store.IsAlive(strComp));

        reg.Shutdown();
        CHECK(reg.Kinds().IsEmpty() && reg.TopologicalOrder().IsEmpty());
        CHECK(reg.Find(kTypeR8Strings) == nullptr);
        CHECK(reg.TopologicalIndex(kTypeR8Strings) == UINT32_MAX);
        // Re-registering after Shutdown works cleanly
        CHECK(RegisterTestComponents(reg, alloc).IsOk());
        CHECK(reg.IsRegistered(kTypeSprite));
        reg.Shutdown();
    }
    CHECK(heap.ActiveBytes() == 0u);
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    struct Case {
        const char* name;
        bool (*fn)(HeapAllocator&);
    };
    const Case cases[] = {
        {"ComponentSlotsAndRegistry", TestComponentSlotsAndRegistry},
        {"CrossWorldSlotIsolation", TestCrossWorldSlotIsolation},
        {"HierarchyActiveStateAndOrdering", TestHierarchyActiveStateAndOrdering},
        {"TransformReparentAndAtomicRollback", TestTransformReparentAndAtomicRollback},
        {"PrefabTreeVectorsAndRemapping", TestPrefabTreeVectorsAndRemapping},
        {"PoolReuseAsyncTicketsAndHotReload", TestPoolReuseAsyncTicketsAndHotReload},
        {"ComponentSlotsR8AbaZombieOomShutdown", TestComponentSlotsR8AbaZombieOomShutdown},
    };
    unsigned passed = 0u;
    const unsigned total = static_cast<unsigned>(sizeof(cases) / sizeof(cases[0]));
    for (unsigned i = 0; i < total; ++i) {
        if (!cases[i].fn(heap)) {
            fprintf(stderr, "P04 FAILED: %s\n", cases[i].name);
            return 1;
        }
        ++passed;
        fprintf(stdout, "PASS [%u/%u] %s\n", passed, total, cases[i].name);
    }
    fprintf(stderr, "P04 scene tests: %u/%u passed (checks=%llu, active_bytes=%llu)\n", passed, total,
            static_cast<unsigned long long>(g_checks), static_cast<unsigned long long>(heap.ActiveBytes()));
    return heap.ActiveBytes() == 0u ? 0 : 1;
}
