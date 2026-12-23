#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "sprite_binding_cache.hpp"
#include "sprite_extractor.hpp"
#include "sprite_extraction_scratch.hpp"
#include "sprite_geometry.hpp"
#include "sprite_map_format.hpp"

namespace {

using namespace nova;
using namespace nova::presentation::sprites;

uint32_t g_failures = 0u;
uint32_t g_checks = 0u;

void CheckImpl(bool cond, const char* expr, const char* file, int line) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        std::fprintf(stderr, "FAIL [%s:%d]: %s\n", file, line, expr);
    }
}

#define CHECK(cond) CheckImpl((cond), #cond, __FILE__, __LINE__)

[[nodiscard]] bool ApproxEq(float a, float b, float eps = 1e-4f) noexcept {
    return AbsFloat(a - b) <= eps;
}

[[nodiscard]] bool ApproxEqVec(Vec2 a, Vec2 b, float eps = 1e-4f) noexcept {
    return ApproxEq(a.x, b.x, eps) && ApproxEq(a.y, b.y, eps);
}

// Counting heap allocator to guarantee zero memory leaks across every P14 test.
class CountingHeapAllocator final : public IAllocator {
public:
    CountingHeapAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}

    void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_calls;
        if (m_failNext) {
            m_failNext = false;
            return nullptr;
        }
        const size_t safeBytes = sizeBytes == 0u ? 1u : sizeBytes;
        const size_t safeAlign = alignment < sizeof(void*) ? sizeof(void*) : alignment;
        void* ptr = nullptr;
#if defined(_MSC_VER)
        ptr = _aligned_malloc(safeBytes, safeAlign);
#else
        if (posix_memalign(&ptr, safeAlign, safeBytes) != 0) {
            ptr = nullptr;
        }
#endif
        if (ptr != nullptr) {
            ++m_liveAllocs;
            m_liveBytes += sizeBytes;
            if (m_liveBytes > m_peakBytes) {
                m_peakBytes = m_liveBytes;
            }
        }
        return ptr;
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        (void)alignment;
        if (ptr == nullptr) {
            return false;
        }
        if (m_liveAllocs == 0u || m_liveBytes < sizeBytes) {
            ++m_invalidFrees;
            return false;
        }
        --m_liveAllocs;
        m_liveBytes -= sizeBytes;
#if defined(_MSC_VER)
        _aligned_free(ptr);
#else
        std::free(ptr);
#endif
        return true;
    }

    uint64_t InstanceId() const noexcept override { return m_instanceId; }

    AllocatorContext Context() noexcept {
        return AllocatorContext{this, &detail::AllocatorThunkAllocate, &detail::AllocatorThunkDeallocate, m_instanceId};
    }

    size_t LiveAllocs() const noexcept { return m_liveAllocs; }
    size_t PeakBytes() const noexcept { return m_peakBytes; }
    size_t LiveBytes() const noexcept { return m_liveBytes; }
    size_t InvalidFrees() const noexcept { return m_invalidFrees; }
    size_t Calls() const noexcept { return m_calls; }
    void FailNext() noexcept { m_failNext = true; }

private:
    uint64_t m_instanceId = 0u;
    size_t m_liveAllocs = 0u;
    size_t m_liveBytes = 0u;
    size_t m_peakBytes = 0u;
    size_t m_invalidFrees = 0u;
    size_t m_calls = 0u;
    bool m_failNext = false;
};

[[nodiscard]] rhi::TextureHandle MakeTexHandle(uint32_t id, uint32_t epoch = 1u) noexcept {
    const uint64_t raw = static_cast<uint64_t>(id & rhi::kHandleIndexMask) |
                         (UINT64_C(1) << rhi::kHandleGenerationShift) |
                         (static_cast<uint64_t>(epoch & rhi::kHandleEpochMask) << rhi::kHandleEpochShift);
    return rhi::TextureHandle(raw);
}

[[nodiscard]] rhi::SamplerHandle MakeSamplerHandle(uint32_t id, uint32_t epoch = 1u) noexcept {
    const uint64_t raw = static_cast<uint64_t>(id & rhi::kHandleIndexMask) |
                         (UINT64_C(1) << rhi::kHandleGenerationShift) |
                         (static_cast<uint64_t>(epoch & rhi::kHandleEpochMask) << rhi::kHandleEpochShift);
    return rhi::SamplerHandle(raw);
}

[[nodiscard]] rhi::RenderPipelineHandle MakePipeHandle(uint32_t id, uint32_t epoch = 1u) noexcept {
    const uint64_t raw = static_cast<uint64_t>(id & rhi::kHandleIndexMask) |
                         (UINT64_C(1) << rhi::kHandleGenerationShift) |
                         (static_cast<uint64_t>(epoch & rhi::kHandleEpochMask) << rhi::kHandleEpochShift);
    return rhi::RenderPipelineHandle(raw);
}

// Helper: build a valid NSM1+NAT2 BoundSpriteAtlas from rows, pages, and tiles.
Result<BoundSpriteAtlas> BuildTestBoundAtlas(uint64_t atlasGuid, uint32_t variant, uint32_t nat2Flags,
                                             Span<const Nat2SerializePageInput> pages, Span<const Nat2TileDesc> tiles,
                                             Span<const Nsm1SerializeRowInput> rows, bool wrapNbl1,
                                             AllocatorContext alloc) noexcept {
    Result<Array<uint8_t>> nat2BytesRes = SerializeNat2(nat2Flags, pages, tiles, alloc);
    if (nat2BytesRes.IsErr()) {
        return Result<BoundSpriteAtlas>::Failure(nat2BytesRes.GetError());
    }
    Result<Nat2Archive> nat2Res = ParseNat2(nat2BytesRes.Value().AsSpan(), alloc);
    if (nat2Res.IsErr()) {
        return Result<BoundSpriteAtlas>::Failure(nat2Res.GetError());
    }

    Nsm1Header hdr{};
    hdr.variant = variant;
    hdr.atlasGuid = atlasGuid;
    hdr.nat2Sha256 = ComputeSha256(nat2BytesRes.Value().AsSpan());

    Result<Array<uint8_t>> nsm1BytesRes = SerializeNsm1(hdr, rows, wrapNbl1, alloc);
    if (nsm1BytesRes.IsErr()) {
        return Result<BoundSpriteAtlas>::Failure(nsm1BytesRes.GetError());
    }
    Result<Nsm1Map> nsm1Res = ParseNsm1(nsm1BytesRes.Value().AsSpan(), alloc);
    if (nsm1Res.IsErr()) {
        return Result<BoundSpriteAtlas>::Failure(nsm1Res.GetError());
    }
    return BindNsm1WithNat2(nsm1Res.Value(), &nat2Res.Value(), nat2BytesRes.Value().AsSpan(), alloc);
}

// =============================================================================
// Standalone transactions, allocation failure, rollback and device replacement.
// =============================================================================
void TestStandaloneBatch(CountingHeapAllocator& heap) noexcept {
    SpriteBindingCache cache;
    StandaloneTextureDesc original{};
    original.textureGuid = 41u;
    original.width = 16u;
    original.height = 32u;
    original.texture = MakeTexHandle(41u);
    auto replacement = original;
    replacement.width = 64u;
    replacement.contentVersion = 2u;
    replacement.texture = MakeTexHandle(42u);
    replacement.premultiplied = true;
    auto variant = original;
    variant.variant = 1u;
    variant.texture = MakeTexHandle(43u);
    auto removed = original;
    removed.textureGuid = 44u;
    removed.texture = MakeTexHandle(44u);
    auto added = original;
    added.textureGuid = 45u;
    added.texture = MakeTexHandle(45u);
    const auto ref = SpriteImageRef::MakeTexture(original.textureGuid);
    const auto otherRef = SpriteImageRef::MakeTexture(variant.textureGuid, variant.variant);
    const auto oldRef = SpriteImageRef::MakeTexture(removed.textureGuid);
    const auto newRef = SpriteImageRef::MakeTexture(added.textureGuid);

    CHECK(cache.BeginStandaloneBatch().Code() == ErrorCode::InvalidState);
    CHECK(cache.Initialize(heap.Context()).IsOk());
    CHECK(cache.PrepareStandaloneTexture(original).Code() == ErrorCode::InvalidState);
    CHECK(cache.PrepareStandaloneRemoval(41u).Code() == ErrorCode::InvalidState);
    CHECK(cache.RegisterStandaloneTexture(original).IsOk());
    CHECK(cache.RegisterStandaloneTexture(variant).IsOk());
    CHECK(cache.RegisterStandaloneTexture(removed).IsOk());
    const auto firstEpoch = cache.ResolveImageRef(ref).source.pageVisualEpoch;
    const auto otherEpoch = cache.ResolveImageRef(otherRef).source.pageVisualEpoch;
    const auto visual = cache.CurrentPageVisualEpoch();
    const auto baseline = heap.LiveBytes();
    const auto checkOld = [&]() {
        const auto live = cache.ResolveImageRef(ref);
        CHECK(live.IsReady() && live.source.texture == original.texture);
        CHECK(live.source.sourceWidth == 16u && !live.source.premultiplied);
        CHECK(live.source.assetVersion == 1u && live.source.pageVisualEpoch == firstEpoch);
        CHECK(cache.ResolveImageRef(oldRef).source.texture == removed.texture);
        CHECK(cache.ResolveImageRef(newRef).error.code == ErrorCode::NotFound);
        CHECK(cache.CurrentPageVisualEpoch() == visual);
    };

    heap.FailNext();
    CHECK(cache.BeginStandaloneBatch().Code() == ErrorCode::OutOfMemory);
    checkOld();
    CHECK(cache.BeginStandaloneBatch().IsOk());
    CHECK(cache.BeginStandaloneBatch().Code() == ErrorCode::InvalidState);
    CHECK(cache.PrepareStandaloneTexture(replacement).IsOk());
    CHECK(cache.RegisterStandaloneTexture(replacement).Code() == ErrorCode::InvalidState);
    CHECK(!cache.UnregisterStandaloneTexture(original.textureGuid));
    heap.FailNext();
    CHECK(cache.PrepareStandaloneTexture(added).Code() == ErrorCode::OutOfMemory);
    cache.CommitStandaloneBatch();
    checkOld();
    CHECK(heap.LiveBytes() == baseline);

    CHECK(cache.BeginStandaloneBatch().IsOk());
    CHECK(cache.PrepareStandaloneRemoval(removed.textureGuid).IsOk());
    auto invalid = replacement;
    invalid.deviceEpoch = 2u;
    CHECK(cache.PrepareStandaloneTexture(invalid).Code() == ErrorCode::DeviceLost);
    cache.CommitStandaloneBatch();
    checkOld();
    CHECK(cache.BeginStandaloneBatch().IsOk());
    CHECK(cache.PrepareStandaloneTexture(replacement).IsOk());
    CHECK(cache.PrepareStandaloneRemoval(0u).Code() == ErrorCode::InvalidArgument);
    checkOld();
    CHECK(cache.BeginStandaloneBatch().IsOk());
    CHECK(cache.PrepareStandaloneTexture(replacement).IsOk());
    cache.RollbackStandaloneBatch();
    cache.RollbackStandaloneBatch();
    checkOld();

    CHECK(cache.BeginStandaloneBatch().IsOk());
    CHECK(cache.PrepareStandaloneTexture(replacement).IsOk());
    CHECK(cache.PrepareStandaloneRemoval(removed.textureGuid).IsOk());
    CHECK(cache.PrepareStandaloneRemoval(removed.textureGuid).IsOk());
    CHECK(cache.PrepareStandaloneTexture(added).IsOk());
    checkOld();
    const size_t calls = heap.Calls();
    cache.CommitStandaloneBatch();
    cache.CommitStandaloneBatch();
    const auto changed = cache.ResolveImageRef(ref);
    CHECK(changed.IsReady() && changed.source.texture == replacement.texture);
    CHECK(changed.source.sourceWidth == 64u && changed.source.assetVersion == 2u && changed.source.premultiplied);
    CHECK(changed.source.pageVisualEpoch > visual);
    const auto region = cache.ResolveImageRef(SpriteImageRef::MakeTextureRegion(41u, 0.0f, 0.0f, 0.5f, 1.0f));
    CHECK(region.IsReady() && region.source.texture == replacement.texture && region.source.sourceWidth == 32u);
    CHECK(cache.ResolveImageRef(otherRef).source.texture == variant.texture);
    CHECK(cache.ResolveImageRef(otherRef).source.pageVisualEpoch == otherEpoch);
    CHECK(cache.ResolveImageRef(oldRef).error.code == ErrorCode::NotFound);
    CHECK(cache.ResolveImageRef(newRef).source.texture == added.texture);
    CHECK(cache.BeginStandaloneBatch().IsOk());
    CHECK(cache.PrepareStandaloneTexture(original).IsOk());
    CHECK(heap.Calls() == calls);
    cache.NotifyDeviceLost(2u);
    cache.CommitStandaloneBatch();
    CHECK(cache.ResolveImageRef(ref).error.code == ErrorCode::DeviceLost);
    CHECK(cache.PrepareStandaloneTexture(replacement).Code() == ErrorCode::InvalidState);
    CHECK(cache.BeginStandaloneBatch().IsOk());
    replacement.deviceEpoch = 2u;
    replacement.texture = MakeTexHandle(88u, 2u);
    CHECK(cache.PrepareStandaloneTexture(replacement).IsOk());
    cache.CommitStandaloneBatch();
    CHECK(cache.ResolveImageRef(ref).source.texture == replacement.texture);
    CHECK(cache.ResolveImageRef(otherRef).error.code == ErrorCode::NotFound);
    CHECK(cache.BeginStandaloneBatch().IsOk());
    CHECK(cache.PrepareStandaloneTexture(replacement).IsOk());
    cache.Reset();
    cache.CommitStandaloneBatch();
    CHECK(cache.ResolveImageRef(ref).error.code == ErrorCode::NotFound);
    CHECK(cache.BeginStandaloneBatch().IsOk());
    CHECK(cache.PrepareStandaloneTexture(replacement).IsOk());
    CHECK(cache.Initialize(heap.Context(), 3u).IsOk());
    cache.CommitStandaloneBatch();
    CHECK(cache.ResolveImageRef(ref).error.code == ErrorCode::NotFound);
}

// Test 1: Whole-Texture & TextureRegion Compatibility + Strict Tag Validation
void TestWholeTextureCompatibility(AllocatorContext alloc) noexcept {
    SpriteBindingCache cache;
    CHECK(cache.Initialize(alloc, 1u).IsOk());

    StandaloneTextureDesc tex{};
    tex.textureGuid = UINT64_C(0x0020000000000001);
    tex.variant = 0u;
    tex.width = 128u;
    tex.height = 64u;
    tex.texture = MakeTexHandle(10u);
    tex.contentVersion = 1u;
    tex.deviceEpoch = 1u;
    CHECK(cache.RegisterStandaloneTexture(tex).IsOk());

    // 1a. Whole texture: natural size 128x64, pivot (0.5, 0.5), UV (0,0)-(1,1)
    const SpriteImageRef wholeRef = SpriteImageRef::MakeTexture(tex.textureGuid);
    const SpriteResolveOutcome wholeOut = cache.ResolveImageRef(wholeRef);
    CHECK(wholeOut.IsReady());
    CHECK(wholeOut.source.sourceWidth == 128u && wholeOut.source.sourceHeight == 64u);
    CHECK(ApproxEqVec(wholeOut.source.uvMin, Vec2(0.0f, 0.0f)));
    CHECK(ApproxEqVec(wholeOut.source.uvMax, Vec2(1.0f, 1.0f)));
    CHECK(!wholeOut.source.hasSubSpriteMeta);

    SpriteStyle style{};
    SpriteGeometryOutput geom{};
    SpriteGeometryBudget budget{};
    CHECK(ExtractSpriteGeometry(wholeOut.source, Transform2D::Translation(Vec2(10.0f, 20.0f)), style, budget, alloc,
                                geom)
              .IsOk());
    CHECK(geom.path == SpriteGeometryPath::InstancedQuad48B);
    CHECK(ApproxEq(geom.instance.x, 10.0f) && ApproxEq(geom.instance.y, 20.0f));
    CHECK(ApproxEq(geom.instance.sx, 128.0f) && ApproxEq(geom.instance.sy, 64.0f));
    CHECK(ApproxEq(geom.instance.u0, 0.0f) && ApproxEq(geom.instance.v0, 0.0f));
    CHECK(ApproxEq(geom.instance.u1, 1.0f) && ApproxEq(geom.instance.v1, 1.0f));

    // Finite inputs do not guarantee finite vertices or a representable width.
    Rect2 previous(Vec2(2.0f, 3.0f), Vec2(8.0f, 9.0f));
    Transform2D huge = Transform2D::Identity();
    huge.m00 = 1.0e38f;
    CHECK(ComputeSpriteWorldBounds(wholeOut.source, huge, style, previous).Code() == ErrorCode::Overflow);
    CHECK(ApproxEqVec(previous.position, Vec2(2.0f, 3.0f)) && ApproxEqVec(previous.size, Vec2(8.0f, 9.0f)));
    CHECK(ExtractSpriteGeometry(wholeOut.source, huge, style, budget, alloc, geom).Code() == ErrorCode::Overflow);
    CHECK(geom.path == SpriteGeometryPath::None && geom.worldBounds.IsEmpty());
    huge.m00 = 3.0e36f; // endpoints +/- 1.92e38, width 3.84e38
    CHECK(ComputeSpriteWorldBounds(wholeOut.source, huge, style, previous).Code() == ErrorCode::Overflow);
    CHECK(ExtractSpriteGeometry(wholeOut.source, huge, style, budget, alloc, geom).Code() == ErrorCode::Overflow);
    SpriteStyle outline = style;
    outline.maxOutlineExpansion = 2.0e38f;
    CHECK(ComputeSpriteWorldBounds(wholeOut.source, Transform2D::Identity(), outline, previous).Code() ==
          ErrorCode::Overflow);
    CHECK(ExtractSpriteGeometry(wholeOut.source, Transform2D::Identity(), outline, budget, alloc, geom).Code() ==
          ErrorCode::Overflow);
    CHECK(ComputeSpriteWorldBounds(wholeOut.source, Transform2D::Identity(), style, previous).IsOk());
    CHECK(ApproxEqVec(previous.size, Vec2(128.0f, 64.0f)));
    CHECK(ExtractSpriteGeometry(wholeOut.source, Transform2D::Identity(), style, budget, alloc, geom).IsOk());
    CHECK(geom.path == SpriteGeometryPath::InstancedQuad48B && geom.worldBounds.IsFinite());

    // 1b. TextureRegion: UV (0.25, 0.5)-(0.75, 1.0) -> natural size (64, 32), flipX swaps u0/u1
    const SpriteImageRef regionRef = SpriteImageRef::MakeTextureRegion(tex.textureGuid, 0.25f, 0.5f, 0.75f, 1.0f);
    const SpriteResolveOutcome regOut = cache.ResolveImageRef(regionRef);
    CHECK(regOut.IsReady());
    CHECK(regOut.source.sourceWidth == 64u && regOut.source.sourceHeight == 32u);

    SpriteStyle flippedStyle{};
    flippedStyle.flipX = true;
    CHECK(ExtractSpriteGeometry(regOut.source, Transform2D::Identity(), flippedStyle, budget, alloc, geom).IsOk());
    CHECK(geom.path == SpriteGeometryPath::InstancedQuad48B);
    CHECK(ApproxEq(geom.instance.sx, 64.0f) && ApproxEq(geom.instance.sy, 32.0f));
    CHECK(ApproxEq(geom.instance.u0, 0.75f) && ApproxEq(geom.instance.u1, 0.25f));
    CHECK(ApproxEq(geom.instance.v0, 0.5f) && ApproxEq(geom.instance.v1, 1.0f));

    // 1c. Strict rejections:
    // - Zero GUID rejected
    CHECK(ValidateSpriteImageRef(SpriteImageRef::MakeTexture(0u)).IsErr());
    // - Reversed UV endpoints rejected (flip must be explicit)
    CHECK(ValidateSpriteImageRef(SpriteImageRef::MakeTextureRegion(tex.textureGuid, 0.8f, 0.0f, 0.2f, 1.0f)).IsErr());
    // - Mixed explicit UV on Sprite tag rejected
    SpriteImageRef badMixed = SpriteImageRef::MakeSprite(tex.textureGuid);
    badMixed.hasExplicitUvRegion = true;
    CHECK(ValidateSpriteImageRef(badMixed).IsErr());
    // - Standalone texture queried as Sprite rejected (never falls back to whole page/default)
    CHECK(!cache.ResolveImageRef(SpriteImageRef::MakeSprite(tex.textureGuid)).IsReady());
    // - 9-slice, tiled, tight-mesh rejected on standalone Texture (sprite.md §1.1)
    SpriteStyle sliceStyle{};
    sliceStyle.drawMode = SpriteDrawMode::Sliced9;
    CHECK(ExtractSpriteGeometry(wholeOut.source, Transform2D::Identity(), sliceStyle, budget, alloc, geom).IsErr());
    sliceStyle.drawMode = SpriteDrawMode::Tiled;
    CHECK(ExtractSpriteGeometry(wholeOut.source, Transform2D::Identity(), sliceStyle, budget, alloc, geom).IsErr());
    sliceStyle.drawMode = SpriteDrawMode::TightMesh;
    CHECK(ExtractSpriteGeometry(wholeOut.source, Transform2D::Identity(), sliceStyle, budget, alloc, geom).IsErr());
    // - Explicit negative size rejected; zero area skipped cleanly
    SpriteStyle negStyle{};
    negStyle.useExplicitSize = true;
    negStyle.explicitSize = Vec2(-10.0f, 20.0f);
    CHECK(ExtractSpriteGeometry(wholeOut.source, Transform2D::Identity(), negStyle, budget, alloc, geom).IsErr());
    SpriteStyle zeroStyle{};
    zeroStyle.useExplicitSize = true;
    zeroStyle.explicitSize = Vec2(0.0f, 20.0f);
    CHECK(ExtractSpriteGeometry(wholeOut.source, Transform2D::Identity(), zeroStyle, budget, alloc, geom).IsOk());
    CHECK(geom.skippedEmpty && geom.path == SpriteGeometryPath::None);
}

// =============================================================================
// Test 2: NAT2 + NSM1 Exact Wire Layout (§2.1, §2.2) & Negative Vectors
// =============================================================================
void TestNat2AndNsm1Format(AllocatorContext alloc) noexcept {
    // Exact vector from sprite.md §2.1:
    // 2 pages: 64x32 and 32x32, 3 items -> tile table @ 52, pixels @ 112, page 2 @ 8304, total 12400.
    const Nat2SerializePageInput pages[2] = {
        Nat2SerializePageInput{64u, 32u, {}},
        Nat2SerializePageInput{32u, 32u, {}},
    };
    const Nat2TileDesc tiles[3] = {
        Nat2TileDesc{UINT64_C(0x1001), 1u, 1u, 10u, 10u, 0u},
        Nat2TileDesc{UINT64_C(0x1002), 14u, 1u, 12u, 8u, 0u},
        Nat2TileDesc{UINT64_C(0x1003), 2u, 2u, 16u, 16u, 1u},
    };

    Result<Array<uint8_t>> nat2Res = SerializeNat2(kNat2FlagPremultiplied | kNat2FlagExtruded,
                                                   Span<const Nat2SerializePageInput>(pages, 2u),
                                                   Span<const Nat2TileDesc>(tiles, 3u), alloc);
    CHECK(nat2Res.IsOk());
    const Array<uint8_t>& bytes = nat2Res.Value();
    CHECK(bytes.Size() == 12400u);

    Result<Nat2Archive> parsed = ParseNat2(bytes.AsSpan(), alloc);
    CHECK(parsed.IsOk());
    CHECK(parsed.Value().pages.Size() == 2u);
    CHECK(parsed.Value().pages[0].pixelOffset == 112u);
    CHECK(parsed.Value().pages[1].pixelOffset == 8304u);
    CHECK(parsed.Value().tiles.Size() == 3u);

    // Negative 1: page 2 offset altered to 8303 (offset 20 + 16 + 4 = 40)
    {
        Array<uint8_t> bad(alloc);
        CHECK(bad.Reserve(bytes.Size()));
        for (size_t i = 0u; i < bytes.Size(); ++i) (void)bad.TryPushBack(bytes[i]);
        const uint32_t badOff = 8303u;
        bad[40] = static_cast<uint8_t>(badOff & 0xFFu);
        bad[41] = static_cast<uint8_t>((badOff >> 8u) & 0xFFu);
        bad[42] = static_cast<uint8_t>((badOff >> 16u) & 0xFFu);
        bad[43] = static_cast<uint8_t>((badOff >> 24u) & 0xFFu);
        CHECK(ParseNat2(bad.AsSpan(), alloc).IsErr());
    }
    // Negative 2: last item page index altered to 2 (out of bounds; tile table @ 52, tile 2 @ 92, page @ 92+16=108)
    {
        Array<uint8_t> bad(alloc);
        CHECK(bad.Reserve(bytes.Size()));
        for (size_t i = 0u; i < bytes.Size(); ++i) (void)bad.TryPushBack(bytes[i]);
        bad[108] = 2u;
        bad[109] = 0u;
        CHECK(ParseNat2(bad.AsSpan(), alloc).IsErr());
    }
    // Negative 3: truncate last byte (length 12399)
    CHECK(ParseNat2(Span<const uint8_t>(bytes.Data(), bytes.Size() - 1u), alloc).IsErr());

    // Negative 4: overlapping extruded tile regions on same page ([1..13) vs [12..24) overlap at 12!)
    {
        const Nat2TileDesc overlapTiles[2] = {
            Nat2TileDesc{UINT64_C(0x1001), 2u, 2u, 10u, 10u, 0u}, // extruded [1, 13)
            Nat2TileDesc{UINT64_C(0x1002), 13u, 2u, 10u, 10u, 0u}, // extruded [12, 24) -> overlaps!
        };
        Result<Array<uint8_t>> ovBytes = SerializeNat2(kNat2FlagExtruded, Span<const Nat2SerializePageInput>(pages, 1u),
                                                       Span<const Nat2TileDesc>(overlapTiles, 2u), alloc);
        CHECK(ovBytes.IsOk());
        CHECK(ParseNat2(ovBytes.Value().AsSpan(), alloc).IsErr());
    }

    // All-transparent NSM1 map (atlasGuid == 0, nat2Sha256 == 0, binds without NAT2!)
    {
        Nsm1SerializeRowInput tr{};
        tr.row.spriteGuid = UINT64_C(0x9001);
        tr.row.sourceTextureGuid = UINT64_C(0x8001);
        tr.row.sliceW = 32u;
        tr.row.sliceH = 32u;
        tr.row.pixelsPerUnit = 1.0f;
        tr.row.pivotX = 0.5f;
        tr.row.pivotY = 0.5f;
        tr.row.flags = kNsm1FlagFullyTransparent;
        tr.row.scaleNum = 1u;
        tr.row.scaleDen = 1u;
        Nsm1Header hdr{};
        hdr.atlasGuid = 0u;
        Result<Array<uint8_t>> nsmBytes =
            SerializeNsm1(hdr, Span<const Nsm1SerializeRowInput>(&tr, 1u), true, alloc);
        CHECK(nsmBytes.IsOk());
        Result<Nsm1Map> parsedMap = ParseNsm1(nsmBytes.Value().AsSpan(), alloc);
        CHECK(parsedMap.IsOk());
        Result<BoundSpriteAtlas> bound = BindNsm1WithNat2(parsedMap.Value(), nullptr, {}, alloc);
        CHECK(bound.IsOk());
        CHECK(bound.Value().pageCount == 0u);
        CHECK(bound.Value().entries.Size() == 1u && bound.Value().entries[0].logical.IsFullyTransparent());
    }

    // Scaled dimension formula check: max(1, floor((2*d*m+n)/(2*n)))
    {
        const Result<uint32_t> d40Half = ComputeScaledAtlasDimension(40u, 1u, 2u);
        const Result<uint32_t> d20Half = ComputeScaledAtlasDimension(20u, 1u, 2u);
        const Result<uint32_t> d1Quarter = ComputeScaledAtlasDimension(1u, 1u, 4u);
        CHECK(d40Half.IsOk() && d40Half.Value() == 20u);
        CHECK(d20Half.IsOk() && d20Half.Value() == 10u);
        CHECK(d1Quarter.IsOk() && d1Quarter.Value() == 1u);
    }
}

// =============================================================================
// Test 3: V05 Exact Math — Pivot, Crop, Flip, Half-Size Rotated Repack & Rotation Center
// =============================================================================
void TestV05ExactMathAndRepack(AllocatorContext alloc) noexcept {
    // V05 parameters (sprite.md §4.1 & PRESENTATION_ACCEPTANCE.md V05):
    // Source W=100, H=60, Pivot=(0.25, 0.5), crop=(10, 8, 40, 20), target=200x120.
    // Version A: full-resolution unrotated atlas (1:1), physical rect (4, 4, 40, 20) on 64x32 page.
    // Version B: half-resolution (1:2) rotated 90° CW repack, physical rect (12, 4, 10, 20) on 64x32 page!
    constexpr uint64_t kSpriteGuid = UINT64_C(0x0050000000000005);
    constexpr uint64_t kSrcTexGuid = UINT64_C(0x0050000000000099);

    const Nat2SerializePageInput page64x32[1] = {Nat2SerializePageInput{64u, 32u, {}}};

    // Build Version A (full-res, unrotated)
    Nsm1SerializeRowInput rowA{};
    rowA.row.spriteGuid = kSpriteGuid;
    rowA.row.sourceTextureGuid = kSrcTexGuid;
    rowA.row.sliceW = 100u;
    rowA.row.sliceH = 60u;
    rowA.row.cropX = 10u;
    rowA.row.cropY = 8u;
    rowA.row.cropW = 40u;
    rowA.row.cropH = 20u;
    rowA.row.pixelsPerUnit = 1.0f;
    rowA.row.pivotX = 0.25f;
    rowA.row.pivotY = 0.5f;
    rowA.row.flags = 0u;
    rowA.row.scaleNum = 1u;
    rowA.row.scaleDen = 1u;
    const Nat2TileDesc tileA[1] = {Nat2TileDesc{kSpriteGuid, 4u, 4u, 40u, 20u, 0u}};
    Result<BoundSpriteAtlas> atlasA =
        BuildTestBoundAtlas(UINT64_C(0xAA01), 0u, kNat2FlagExtruded, Span<const Nat2SerializePageInput>(page64x32, 1u),
                            Span<const Nat2TileDesc>(tileA, 1u), Span<const Nsm1SerializeRowInput>(&rowA, 1u), true, alloc);
    CHECK(atlasA.IsOk());

    // Build Version B (half-size 1/2 + rotated 90° CW -> physical 10x20 at (12, 4) on 64x32 page!)
    Nsm1SerializeRowInput rowB = rowA;
    rowB.row.flags = kNsm1FlagRotated90CW;
    rowB.row.scaleNum = 1u;
    rowB.row.scaleDen = 2u;
    const Nat2TileDesc tileB[1] = {Nat2TileDesc{kSpriteGuid, 12u, 4u, 10u, 20u, 0u}};
    Result<BoundSpriteAtlas> atlasB =
        BuildTestBoundAtlas(UINT64_C(0xAA02), 0u, kNat2FlagExtruded, Span<const Nat2SerializePageInput>(page64x32, 1u),
                            Span<const Nat2TileDesc>(tileB, 1u), Span<const Nsm1SerializeRowInput>(&rowB, 1u), true, alloc);
    CHECK(atlasB.IsOk());

    // Verify dimension mismatch detection: half-size rotated expects 10x20, passing 20x10 must FAIL!
    {
        const Nat2TileDesc badTile[1] = {Nat2TileDesc{kSpriteGuid, 12u, 4u, 20u, 10u, 0u}};
        Result<BoundSpriteAtlas> badAtlas = BuildTestBoundAtlas(
            UINT64_C(0xAA99), 0u, kNat2FlagExtruded, Span<const Nat2SerializePageInput>(page64x32, 1u),
            Span<const Nat2TileDesc>(badTile, 1u), Span<const Nsm1SerializeRowInput>(&rowB, 1u), true, alloc);
        CHECK(badAtlas.IsErr());
    }

    SpriteBindingCache cache;
    CHECK(cache.Initialize(alloc, 1u).IsOk());
    const rhi::TextureHandle texA[1] = {MakeTexHandle(101u)};
    CHECK(cache.CommitAtlasDirect(std::move(atlasA.Value()), 1u, Span<const rhi::TextureHandle>(texA, 1u), 1u).IsOk());

    const SpriteImageRef ref = SpriteImageRef::MakeSprite(kSpriteGuid);
    const SpriteResolveOutcome resA = cache.ResolveImageRef(ref);
    CHECK(resA.IsReady());

    // 3a. Verify unflipped & flipped local points against sprite.md §4.1 table BEFORE repack:
    const Vec2 targetSize(200.0f, 120.0f);
    const Vec2 pivot(0.25f, 0.5f);
    const Vec2 srcCorners[4] = {Vec2(10.0f, 8.0f), Vec2(50.0f, 8.0f), Vec2(50.0f, 28.0f), Vec2(10.0f, 28.0f)};
    const Vec2 expUnflipped[4] = {Vec2(-30.0f, -44.0f), Vec2(50.0f, -44.0f), Vec2(50.0f, -4.0f), Vec2(-30.0f, -4.0f)};
    const Vec2 expFlipped[4] = {Vec2(30.0f, -44.0f), Vec2(-50.0f, -44.0f), Vec2(-50.0f, -4.0f), Vec2(30.0f, -4.0f)};

    for (uint32_t i = 0u; i < 4u; ++i) {
        const MappedSourceVertex mvU = EvaluateSourcePoint(resA.source, targetSize, pivot, false, false, srcCorners[i]);
        const MappedSourceVertex mvF = EvaluateSourcePoint(resA.source, targetSize, pivot, true, false, srcCorners[i]);
        CHECK(ApproxEqVec(mvU.localPos, expUnflipped[i]));
        CHECK(ApproxEqVec(mvF.localPos, expFlipped[i]));
    }

    // 3b. Verify unrotated A takes 48B Instance2D path, and rotating +90° around logical pivot:
    //     - Unflipped cropped center (+10, -24) rotates to (+24, +10)
    //     - Horizontally flipped cropped center (-10, -24) rotates to (+24, -10) (sprite.md §4.1 exact vector!)
    SpriteStyle styleV05{};
    styleV05.useExplicitSize = true;
    styleV05.explicitSize = targetSize;

    SpriteStyle flippedV05 = styleV05;
    flippedV05.flipX = true;

    SpriteGeometryBudget budget{};
    SpriteGeometryOutput geomA{};
    const float kHalfPi = 1.5707963267948966f;
    CHECK(ExtractSpriteGeometry(resA.source, Transform2D::Rotation(kHalfPi), styleV05, budget, alloc, geomA).IsOk());
    CHECK(geomA.path == SpriteGeometryPath::InstancedQuad48B);
    CHECK(ApproxEq(geomA.instance.x, 24.0f, 1e-3f) && ApproxEq(geomA.instance.y, 10.0f, 1e-3f));
    CHECK(ApproxEq(geomA.instance.sx, 80.0f, 1e-3f) && ApproxEq(geomA.instance.sy, 40.0f, 1e-3f));

    SpriteGeometryOutput geomAFlipRot{};
    CHECK(ExtractSpriteGeometry(resA.source, Transform2D::Rotation(kHalfPi), flippedV05, budget, alloc, geomAFlipRot)
              .IsOk());
    CHECK(geomAFlipRot.path == SpriteGeometryPath::InstancedQuad48B);
    CHECK(ApproxEq(geomAFlipRot.instance.x, 24.0f, 1e-3f) && ApproxEq(geomAFlipRot.instance.y, -10.0f, 1e-3f));
    CHECK(ApproxEq(geomAFlipRot.instance.sx, 80.0f, 1e-3f) && ApproxEq(geomAFlipRot.instance.sy, 40.0f, 1e-3f));

    // 3c. Repack to Version B (half-size + rotated 90° CW): logical geometry & anchor IDENTICAL,
    //     exact page sampling corners (22,4), (22,24), (12,24), (12,4) / (64,32)!
    const rhi::TextureHandle texB[1] = {MakeTexHandle(202u)};
    const Result<uint64_t> swapCand = cache.BeginAtlasSwapCandidate(std::move(atlasB.Value()), 2u, {}, 1u);
    CHECK(swapCand.IsOk());
    CHECK(cache.NotifyCandidatePageUploaded(swapCand.Value(), 0u, texB[0], 501u, 1u).IsOk());
    CHECK(cache.CommitCandidateSwap(swapCand.Value()).IsOk());

    const SpriteResolveOutcome resB = cache.ResolveImageRef(ref);
    CHECK(resB.IsReady());
    CHECK(resB.source.texture == texB[0]);
    CHECK(resB.source.rotated90CW);

    const Vec2 expPageUvNumerators[4] = {Vec2(22.0f, 4.0f), Vec2(22.0f, 24.0f), Vec2(12.0f, 24.0f), Vec2(12.0f, 4.0f)};
    for (uint32_t i = 0u; i < 4u; ++i) {
        const MappedSourceVertex mvU = EvaluateSourcePoint(resB.source, targetSize, pivot, false, false, srcCorners[i]);
        const MappedSourceVertex mvF = EvaluateSourcePoint(resB.source, targetSize, pivot, true, false, srcCorners[i]);
        CHECK(ApproxEqVec(mvU.localPos, expUnflipped[i]));
        CHECK(ApproxEqVec(mvF.localPos, expFlipped[i]));
        // Flipped vertices carry their original source-corner UVs (color orientation preserved!)
        CHECK(ApproxEqVec(mvU.uv, Vec2(expPageUvNumerators[i].x / 64.0f, expPageUvNumerators[i].y / 32.0f)));
        CHECK(ApproxEqVec(mvF.uv, mvU.uv));
    }

    // Extract flipped rotated B -> must take IndexedMesh20B path with exact TL=(30,-44), corrected winding!
    SpriteGeometryOutput geomBFlip{};
    CHECK(ExtractSpriteGeometry(resB.source, Transform2D::Identity(), flippedV05, budget, alloc, geomBFlip).IsOk());
    CHECK(geomBFlip.path == SpriteGeometryPath::IndexedMesh20B);
    CHECK(geomBFlip.vertices.Size() == 4u && geomBFlip.indices.Size() == 6u);
    CHECK(ApproxEq(geomBFlip.vertices[0].x, 30.0f) && ApproxEq(geomBFlip.vertices[0].y, -44.0f));
    CHECK(ApproxEq(geomBFlip.vertices[0].u, 22.0f / 64.0f) && ApproxEq(geomBFlip.vertices[0].v, 4.0f / 32.0f));

    // Check triangle winding consistency: signed cross product of triangle 0 in flipped mesh is positive (same as unflipped).
    {
        const render::Vertex2D& v0 = geomBFlip.vertices[geomBFlip.indices[0]];
        const render::Vertex2D& v1 = geomBFlip.vertices[geomBFlip.indices[1]];
        const render::Vertex2D& v2 = geomBFlip.vertices[geomBFlip.indices[2]];
        const float cross = (v1.x - v0.x) * (v2.y - v0.y) - (v1.y - v0.y) * (v2.x - v0.x);
        CHECK(cross > 0.0f);
    }

    // Extract flipped rotated B with world +90° rotation -> cropped center (-10,-24) becomes (24,-10)!
    SpriteGeometryOutput geomBRot{};
    CHECK(ExtractSpriteGeometry(resB.source, Transform2D::Rotation(kHalfPi), flippedV05, budget, alloc, geomBRot)
              .IsOk());
    CHECK(geomBRot.path == SpriteGeometryPath::IndexedMesh20B);
    const Vec2 centerB((geomBRot.vertices[0].x + geomBRot.vertices[2].x) * 0.5f,
                       (geomBRot.vertices[0].y + geomBRot.vertices[2].y) * 0.5f);
    CHECK(ApproxEqVec(centerB, Vec2(24.0f, -10.0f), 1e-3f));
}

// =============================================================================
// Test 4: Late Atlas Binding, Reverse-Order Cross-Page Fallback, Coalescing & Device Lost (V05)
// =============================================================================
void TestLateBindingAndCrossPageFallback(AllocatorContext alloc) noexcept {
    constexpr uint64_t kSpriteGuid = UINT64_C(0x0051000000000001);
    constexpr uint64_t kSpriteGuid2 = UINT64_C(0x0051000000000002);
    const SpriteImageRef ref1 = SpriteImageRef::MakeSprite(kSpriteGuid);
    const SpriteSlotKey slot1{1u, 1001u, 1u};
    const SpriteSlotKey slot2{1u, 1002u, 1u};

    const Nat2SerializePageInput twoPages[2] = {
        Nat2SerializePageInput{64u, 64u, {}},
        Nat2SerializePageInput{64u, 64u, {}},
    };
    Nsm1SerializeRowInput rows[2]{};
    rows[0].row.spriteGuid = kSpriteGuid;
    rows[0].row.sourceTextureGuid = UINT64_C(0x7001);
    rows[0].row.sliceW = 32u;
    rows[0].row.sliceH = 32u;
    rows[0].row.cropW = 32u;
    rows[0].row.cropH = 32u;
    rows[0].row.pixelsPerUnit = 1.0f;
    rows[0].row.scaleNum = 1u;
    rows[0].row.scaleDen = 1u;

    rows[1] = rows[0];
    rows[1].row.spriteGuid = kSpriteGuid2;

    const Nat2TileDesc tilesGen1[2] = {
        Nat2TileDesc{kSpriteGuid, 2u, 2u, 32u, 32u, 0u},
        Nat2TileDesc{kSpriteGuid2, 2u, 2u, 32u, 32u, 1u},
    };
    const Nat2TileDesc tilesGen2[2] = {
        Nat2TileDesc{kSpriteGuid, 4u, 4u, 32u, 32u, 1u}, // Moved to page 1!
        Nat2TileDesc{kSpriteGuid2, 4u, 4u, 32u, 32u, 0u},
    };

    SpriteBindingCache cache;
    CHECK(cache.Initialize(alloc, 1u).IsOk());

    // 4a. First-bind pending: candidate started, not yet uploaded -> ResolveImageRef returns Pending (never draws placeholder)
    Result<BoundSpriteAtlas> a1 = BuildTestBoundAtlas(UINT64_C(0xB001), 0u, kNat2FlagExtruded,
                                                      Span<const Nat2SerializePageInput>(twoPages, 2u),
                                                      Span<const Nat2TileDesc>(tilesGen1, 2u),
                                                      Span<const Nsm1SerializeRowInput>(rows, 2u), true, alloc);
    CHECK(a1.IsOk());
    const Result<uint64_t> cand1 = cache.BeginAtlasSwapCandidate(std::move(a1.Value()), 1u, {}, 1u);
    CHECK(cand1.IsOk());

    // Coalescing check: two independent waiters on the same page coalesce to 1 page request.
    const Result<SpriteTicket> w1 = cache.RequestSprite(slot1, kSpriteGuid, 0u, cand1.Value(), 10u);
    const Result<SpriteTicket> w2 = cache.RequestSprite(slot2, kSpriteGuid, 0u, cand1.Value(), 10u);
    CHECK(w1.IsOk() && w2.IsOk());
    CHECK(cache.Stats().activeWaiterCount == 2u);
    CHECK(cache.Stats().coalescedPageRequests == 1u);

    // While pending, first-bind returns Pending (draws 0 items).
    CHECK(cache.ResolveImageRef(ref1, &slot1).IsPending());

    // Cancel waiter 2: waiter 1 & coalesced page request remain alive!
    CHECK(cache.CancelSpriteRequest(w2.Value()).IsOk());
    CHECK(cache.Stats().activeWaiterCount == 1u);
    CHECK(cache.Stats().coalescedPageRequests == 1u);

    // Complete page uploads & commit candidate 1.
    const rhi::TextureHandle oldTexPage0 = MakeTexHandle(1000u);
    const rhi::TextureHandle oldTexPage1 = MakeTexHandle(1001u);
    CHECK(cache.NotifyCandidatePageUploaded(cand1.Value(), 0u, oldTexPage0, 11u, 1u).IsOk());
    // Cannot commit while page 1 is still missing!
    CHECK(cache.CommitCandidateSwap(cand1.Value()).IsErr());
    CHECK(cache.NotifyCandidatePageUploaded(cand1.Value(), 1u, oldTexPage1, 12u, 1u).IsOk());
    CHECK(cache.CompleteSpriteRequest(w1.Value()).IsOk());

    const SpriteResolveOutcome committed1 = cache.ResolveImageRef(ref1, &slot1);
    CHECK(committed1.IsReady());
    CHECK(committed1.source.texture == oldTexPage0);
    CHECK(committed1.source.pageIndex == 0u);

    // 4b. Cross-page repack with partial upload failure -> MUST keep old texture intact!
    Result<BoundSpriteAtlas> aFail = BuildTestBoundAtlas(UINT64_C(0xB002), 0u, kNat2FlagExtruded,
                                                         Span<const Nat2SerializePageInput>(twoPages, 2u),
                                                         Span<const Nat2TileDesc>(tilesGen2, 2u),
                                                         Span<const Nsm1SerializeRowInput>(rows, 2u), true, alloc);
    CHECK(aFail.IsOk());
    const Result<uint64_t> candFail = cache.BeginAtlasSwapCandidate(std::move(aFail.Value()), 2u, {}, 1u);
    CHECK(candFail.IsOk());
    CHECK(cache.NotifyCandidatePageUploaded(candFail.Value(), 0u, MakeTexHandle(2000u), 21u, 1u).IsOk());
    // Page 1 fails to upload!
    CHECK(cache.NotifyCandidatePageFailed(candFail.Value(), 1u, ErrorCode::IOError).IsOk());
    CHECK(cache.CommitCandidateSwap(candFail.Value()).IsErr());

    // Old texture MUST remain active and uncorrupted!
    const SpriteResolveOutcome afterFail = cache.ResolveImageRef(ref1, &slot1);
    CHECK(afterFail.IsReady());
    CHECK(afterFail.source.texture == oldTexPage0);
    CHECK(afterFail.source.pageIndex == 0u);
    CHECK(cache.Stats().failedCandidatesRolledBack == 1u);

    // 4c. Reverse-order completion (V05): Request A (older) and Request B (newer) both in flight;
    //     B completes and commits first -> stale A arrives later -> A MUST be rejected as StaleLease,
    //     keeping B's texture!
    Result<BoundSpriteAtlas> aOldReq = BuildTestBoundAtlas(UINT64_C(0xB003), 0u, kNat2FlagExtruded,
                                                           Span<const Nat2SerializePageInput>(twoPages, 2u),
                                                           Span<const Nat2TileDesc>(tilesGen1, 2u),
                                                           Span<const Nsm1SerializeRowInput>(rows, 2u), true, alloc);
    Result<BoundSpriteAtlas> aNewReq = BuildTestBoundAtlas(UINT64_C(0xB004), 0u, kNat2FlagExtruded,
                                                           Span<const Nat2SerializePageInput>(twoPages, 2u),
                                                           Span<const Nat2TileDesc>(tilesGen2, 2u),
                                                           Span<const Nsm1SerializeRowInput>(rows, 2u), true, alloc);
    CHECK(aOldReq.IsOk() && aNewReq.IsOk());
    const Result<uint64_t> candA = cache.BeginAtlasSwapCandidate(std::move(aOldReq.Value()), 3u, {}, 1u);
    const Result<uint64_t> candB = cache.BeginAtlasSwapCandidate(std::move(aNewReq.Value()), 4u, {}, 1u);
    CHECK(candA.IsOk() && candB.IsOk());

    const Result<SpriteTicket> ticketA = cache.RequestSprite(slot1, kSpriteGuid, 0u, candA.Value(), 10u);
    const Result<SpriteTicket> ticketB = cache.RequestSprite(slot1, kSpriteGuid, 0u, candB.Value(), 10u);
    CHECK(ticketA.IsOk() && ticketB.IsOk());
    CHECK(ticketA.Value().requestId < ticketB.Value().requestId);

    const rhi::TextureHandle newTexB0 = MakeTexHandle(3000u);
    const rhi::TextureHandle newTexB1 = MakeTexHandle(3001u);
    CHECK(cache.NotifyCandidatePageUploaded(candB.Value(), 0u, newTexB0, 31u, 1u).IsOk());
    CHECK(cache.NotifyCandidatePageUploaded(candB.Value(), 1u, newTexB1, 32u, 1u).IsOk());
    CHECK(cache.CompleteSpriteRequest(ticketB.Value()).IsOk());

    // Now candidate A finishes late and tries to deliver stale ticket A -> REJECTED!
    CHECK(cache.NotifyCandidatePageUploaded(candA.Value(), 0u, MakeTexHandle(4000u), 41u, 1u).IsOk());
    CHECK(cache.NotifyCandidatePageUploaded(candA.Value(), 1u, MakeTexHandle(4001u), 42u, 1u).IsOk());
    const Result<void> staleRes = cache.CompleteSpriteRequest(ticketA.Value());
    CHECK(staleRes.IsErr() && staleRes.GetError().code == ErrorCode::StaleLease);

    // Slot 1 MUST still show B's committed page 1 texture (newTexB1)!
    const SpriteResolveOutcome afterReverse = cache.ResolveImageRef(ref1, &slot1);
    CHECK(afterReverse.IsReady());
    CHECK(afterReverse.source.texture == newTexB1);
    CHECK(afterReverse.source.pageIndex == 1u);
    CHECK(cache.Stats().staleCompletionsRejected >= 1u);

    // 4d. Device-lost invalidates GPU handles and recovers cleanly on new deviceEpoch!
    cache.NotifyDeviceLost(2u);
    CHECK(cache.CurrentDeviceEpoch() == 2u);
    CHECK(!cache.ResolveImageRef(ref1, &slot1).IsReady());

    const rhi::TextureHandle recovered[2] = {MakeTexHandle(5000u, 2u), MakeTexHandle(5001u, 2u)};
    CHECK(cache.RestoreCommittedAtlasPages(UINT64_C(0xB004), 0u, Span<const rhi::TextureHandle>(recovered, 2u), 2u)
              .IsOk());
    const SpriteResolveOutcome afterRecover = cache.ResolveImageRef(ref1, &slot1);
    CHECK(afterRecover.IsReady());
    CHECK(afterRecover.source.texture == recovered[1]);
    CHECK(afterRecover.source.deviceEpoch == 2u);
}

// =============================================================================
// Test 5: Tight-Mesh Contour (L-shape §4.2), 9-Slice (§4.3) & Tiled (§4.3)
// =============================================================================
void TestTightContourNineSliceAndTiled(AllocatorContext alloc) noexcept {
    // 5a. Tight-Mesh L-shape (sprite.md §4.2):
    // 6 vertices (0,0),(8,0),(8,2),(2,2),(2,8),(0,8) -> 4 triangles, 12 indices, area 28, point (6,6) outside!
    const Vec2 lShape[6] = {
        Vec2(0.0f, 0.0f), Vec2(8.0f, 0.0f), Vec2(8.0f, 2.0f), Vec2(2.0f, 2.0f), Vec2(2.0f, 8.0f), Vec2(0.0f, 8.0f),
    };
    Array<Vec2> cleanVerts(alloc);
    Array<uint32_t> triIndices(alloc);
    double totalArea = 0.0;
    CHECK(TriangulateSimplePolygonEarClip(Span<const Vec2>(lShape, 6u), alloc, cleanVerts, triIndices, &totalArea)
              .IsOk());
    CHECK(cleanVerts.Size() == 6u);
    CHECK(triIndices.Size() == 12u);
    CHECK(AbsFloat(static_cast<float>(totalArea) - 28.0f) < 1e-4f);
    CHECK(!IsPointInsideMesh(cleanVerts.AsSpan(), triIndices.AsSpan(), Vec2(6.0f, 6.0f)));
    CHECK(IsPointInsideMesh(cleanVerts.AsSpan(), triIndices.AsSpan(), Vec2(1.0f, 1.0f)));
    CHECK(IsPointInsideMesh(cleanVerts.AsSpan(), triIndices.AsSpan(), Vec2(5.0f, 1.0f)));

    // Reject self-intersecting bow-tie polygon!
    const Vec2 bowTie[4] = {Vec2(0.0f, 0.0f), Vec2(8.0f, 8.0f), Vec2(8.0f, 0.0f), Vec2(0.0f, 8.0f)};
    Array<Vec2> badV(alloc);
    Array<uint32_t> badI(alloc);
    CHECK(TriangulateSimplePolygonEarClip(Span<const Vec2>(bowTie, 4u), alloc, badV, badI).IsErr());

    // Round-trip L-shape tight contour through NSM1 binary + ExtractSpriteGeometry(TightMesh)
    {
        const Nat2SerializePageInput pg[1] = {Nat2SerializePageInput{32u, 32u, {}}};
        const Nat2TileDesc td[1] = {Nat2TileDesc{UINT64_C(0xC001), 2u, 2u, 8u, 8u, 0u}};
        Nsm1SerializeRowInput r{};
        r.row.spriteGuid = UINT64_C(0xC001);
        r.row.sourceTextureGuid = UINT64_C(0xC099);
        r.row.sliceW = 8u;
        r.row.sliceH = 8u;
        r.row.cropX = 0u;
        r.row.cropY = 0u;
        r.row.cropW = 8u;
        r.row.cropH = 8u;
        r.row.pixelsPerUnit = 1.0f;
        r.row.pivotX = 0.0f;
        r.row.pivotY = 0.0f;
        r.row.scaleNum = 1u;
        r.row.scaleDen = 1u;
        r.contourVertices = cleanVerts.AsSpan();
        r.contourIndices = triIndices.AsSpan();

        Result<BoundSpriteAtlas> ba = BuildTestBoundAtlas(UINT64_C(0xCA01), 0u, kNat2FlagExtruded,
                                                          Span<const Nat2SerializePageInput>(pg, 1u),
                                                          Span<const Nat2TileDesc>(td, 1u),
                                                          Span<const Nsm1SerializeRowInput>(&r, 1u), true, alloc);
        CHECK(ba.IsOk());
        SpriteBindingCache cache;
        CHECK(cache.Initialize(alloc, 1u).IsOk());
        const rhi::TextureHandle h[1] = {MakeTexHandle(77u)};
        CHECK(cache.CommitAtlasDirect(std::move(ba.Value()), 1u, Span<const rhi::TextureHandle>(h, 1u), 1u).IsOk());
        const SpriteResolveOutcome resolved = cache.ResolveImageRef(SpriteImageRef::MakeSprite(UINT64_C(0xC001)));
        CHECK(resolved.IsReady());

        SpriteStyle st{};
        st.drawMode = SpriteDrawMode::TightMesh;
        SpriteGeometryOutput geom{};
        SpriteGeometryBudget budget{};
        CHECK(ExtractSpriteGeometry(resolved.source, Transform2D::Identity(), st, budget, alloc, geom).IsOk());
        CHECK(geom.path == SpriteGeometryPath::IndexedMesh20B);
        CHECK(geom.vertices.Size() == 6u && geom.indices.Size() == 12u);
    }

    // 5b. 9-Slice exact example (sprite.md §4.3):
    // Source W=40, borderLeft=6, borderRight=10, ppu=1, H=10 (no vertical borders), targetW=73, pivot=(0,0).
    // Full source [0,6,30,40] -> target [0,6,63,73].
    // With cropX=[3,36]: left draws [3,6], center draws [6,63], right draws [63,69].
    // With targetW=8 (full uncropped): left compresses to [0,3], right compresses to [3,8], center skipped!
    {
        ResolvedSpriteSource src{};
        src.tag = SpriteImageTag::Sprite;
        src.hasSubSpriteMeta = true;
        src.usesAtlasPixels = true;
        src.sourceWidth = 40u;
        src.sourceHeight = 10u;
        src.cropX = 3u;
        src.cropY = 0u;
        src.cropW = 33u; // [3, 36]
        src.cropH = 10u;
        src.pixelsPerUnit = 1.0f;
        src.defaultPivot = Vec2(0.0f, 0.0f);
        src.borderLeft = 6u;
        src.borderRight = 10u;
        src.pageWidth = 64u;
        src.pageHeight = 32u;
        src.physX = 4u;
        src.physY = 4u;
        src.physW = 33u;
        src.physH = 10u;
        src.texture = MakeTexHandle(88u);

        SpriteStyle st{};
        st.drawMode = SpriteDrawMode::Sliced9;
        st.useExplicitSize = true;
        st.explicitSize = Vec2(73.0f, 10.0f);

        SpriteGeometryOutput geom{};
        SpriteGeometryBudget budget{};
        CHECK(ExtractSpriteGeometry(src, Transform2D::Identity(), st, budget, alloc, geom).IsOk());
        CHECK(geom.path == SpriteGeometryPath::IndexedMesh20B);
        CHECK(geom.tileCellCount == 3u);
        CHECK(geom.vertices.Size() == 12u && geom.indices.Size() == 18u);
        // Cell 0 (left): [3, 6]
        CHECK(ApproxEq(geom.vertices[0].x, 3.0f) && ApproxEq(geom.vertices[1].x, 6.0f));
        // Cell 1 (center): [6, 63]
        CHECK(ApproxEq(geom.vertices[4].x, 6.0f) && ApproxEq(geom.vertices[5].x, 63.0f));
        // Cell 2 (right): [63, 69]
        CHECK(ApproxEq(geom.vertices[8].x, 63.0f) && ApproxEq(geom.vertices[9].x, 69.0f));

        // Proportional compression when targetW = 8 < 6+10 = 16 (uncropped):
        // Left [0, 3], Right [3, 8], center skipped -> 2 cells!
        src.cropX = 0u;
        src.cropW = 40u;
        src.physW = 40u;
        st.explicitSize = Vec2(8.0f, 10.0f);
        CHECK(ExtractSpriteGeometry(src, Transform2D::Identity(), st, budget, alloc, geom).IsOk());
        CHECK(geom.tileCellCount == 2u);
        CHECK(ApproxEq(geom.vertices[0].x, 0.0f) && ApproxEq(geom.vertices[1].x, 3.0f));
        CHECK(ApproxEq(geom.vertices[4].x, 3.0f) && ApproxEq(geom.vertices[5].x, 8.0f));
    }

    // 5c. Tiled Continuous & Adaptive exact examples (sprite.md §4.3):
    // Source W=40, L=6, R=10 -> center natural width 24; targetW=73 -> center target length 57!
    // Continuous: left [0,6], center tiles 24 + 24 + 9 ([6,30], [30,54], [54,63]), right [63,73] -> 5 cells!
    //   Last center tile [54,63] (len 9) samples source [6, 15] -> UV u in [(4+6)/64, (4+15)/64]!
    // Adaptive (threshold 0.5): 57/24 = 2.375 (frac 0.375 <= 0.5) -> 2 center tiles of 28.5 each -> 4 cells!
    {
        ResolvedSpriteSource src{};
        src.tag = SpriteImageTag::Sprite;
        src.hasSubSpriteMeta = true;
        src.usesAtlasPixels = true;
        src.sourceWidth = 40u;
        src.sourceHeight = 10u;
        src.cropX = 0u;
        src.cropY = 0u;
        src.cropW = 40u;
        src.cropH = 10u;
        src.pixelsPerUnit = 1.0f;
        src.defaultPivot = Vec2(0.0f, 0.0f);
        src.borderLeft = 6u;
        src.borderRight = 10u;
        src.pageWidth = 64u;
        src.pageHeight = 32u;
        src.physX = 4u;
        src.physY = 4u;
        src.physW = 40u;
        src.physH = 10u;
        src.texture = MakeTexHandle(89u);

        SpriteStyle st{};
        st.drawMode = SpriteDrawMode::Tiled;
        st.tileMode = SpriteTileMode::Continuous;
        st.useExplicitSize = true;
        st.explicitSize = Vec2(73.0f, 10.0f);

        SpriteGeometryOutput geom{};
        SpriteGeometryBudget budget{};
        CHECK(ExtractSpriteGeometry(src, Transform2D::Identity(), st, budget, alloc, geom).IsOk());
        CHECK(geom.tileCellCount == 5u);
        // Cell 0: left [0, 6]
        CHECK(ApproxEq(geom.vertices[0].x, 0.0f) && ApproxEq(geom.vertices[1].x, 6.0f));
        // Cell 1: center tile 0 [6, 30]
        CHECK(ApproxEq(geom.vertices[4].x, 6.0f) && ApproxEq(geom.vertices[5].x, 30.0f));
        // Cell 2: center tile 1 [30, 54]
        CHECK(ApproxEq(geom.vertices[8].x, 30.0f) && ApproxEq(geom.vertices[9].x, 54.0f));
        // Cell 3: center tile 2 clipped [54, 63], sampling source [6, 15] -> u = 10/64 .. 19/64!
        CHECK(ApproxEq(geom.vertices[12].x, 54.0f) && ApproxEq(geom.vertices[13].x, 63.0f));
        CHECK(ApproxEq(geom.vertices[12].u, 10.0f / 64.0f) && ApproxEq(geom.vertices[13].u, 19.0f / 64.0f));
        // Cell 4: right [63, 73]
        CHECK(ApproxEq(geom.vertices[16].x, 63.0f) && ApproxEq(geom.vertices[17].x, 73.0f));

        // Adaptive threshold = 0.5 -> 2 center tiles of 28.5 each -> 4 cells total!
        st.tileMode = SpriteTileMode::Adaptive;
        st.adaptiveTileThreshold = 0.5f;
        CHECK(ExtractSpriteGeometry(src, Transform2D::Identity(), st, budget, alloc, geom).IsOk());
        CHECK(geom.tileCellCount == 4u);
        CHECK(ApproxEq(geom.vertices[4].x, 6.0f) && ApproxEq(geom.vertices[5].x, 34.5f));
        CHECK(ApproxEq(geom.vertices[8].x, 34.5f) && ApproxEq(geom.vertices[9].x, 63.0f));

        // Adaptive threshold = 0.3 -> frac 0.375 > 0.3 -> 3 center tiles of 19.0 each -> 5 cells total!
        st.adaptiveTileThreshold = 0.3f;
        CHECK(ExtractSpriteGeometry(src, Transform2D::Identity(), st, budget, alloc, geom).IsOk());
        CHECK(geom.tileCellCount == 5u);
        CHECK(ApproxEq(geom.vertices[4].x, 6.0f) && ApproxEq(geom.vertices[5].x, 25.0f));
        CHECK(ApproxEq(geom.vertices[8].x, 25.0f) && ApproxEq(geom.vertices[9].x, 44.0f));
        CHECK(ApproxEq(geom.vertices[12].x, 44.0f) && ApproxEq(geom.vertices[13].x, 63.0f));

        // Preflight budget rejection: maxTiledCells = 3 rejects 5-cell tiled sprite atomically with 0 vertices!
        SpriteGeometryBudget tinyBudget{};
        tinyBudget.maxTiledCells = 3u;
        CHECK(ExtractSpriteGeometry(src, Transform2D::Identity(), st, tinyBudget, alloc, geom).IsErr());
        CHECK(geom.vertices.Size() == 0u && geom.indices.Size() == 0u);
    }
}

// =============================================================================
// Test 6: V06 Sorting Groups, Axial Tie-Break, Slot Interleaving, sortAtRoot & Dual-Viewport
// =============================================================================
void TestViewportReuse(const SpriteBindingCache& cache, const SpriteDrawRequest* seven) noexcept {
    CountingHeapAllocator legacy;
    CountingHeapAllocator first;
    CountingHeapAllocator second;
    const Span<const SpriteDrawRequest> input(seven, 7u);
    ViewportExtractionDesc vp{};
    {
        SpriteFramePlan reference{};
        for (uint32_t i = 0u; i < 16u; ++i) {
            CHECK(SpriteExtractor::ExtractViewport(cache, vp, {}, input, {}, legacy.Context(), reference).IsOk());
        }
        std::printf("P14 direct seven frames=16 calls=%zu live=%zu peak=%zu\n", legacy.Calls(), legacy.LiveBytes(),
                    legacy.PeakBytes());
        SpriteExtractionScratch scratch;
        SpriteFramePlan plan{};
        auto extract = [&](CountingHeapAllocator& heap, Span<const SpriteDrawRequest> draws) {
            return scratch.ExtractViewport(cache, vp, {}, draws, {}, heap.Context(), plan);
        };
        first.FailNext();
        CHECK(!extract(first, input).IsOk());
        CHECK(first.LiveBytes() == 0u && plan.segments.IsEmpty());
        const size_t before = first.Calls();
        CHECK(extract(first, input).IsOk());
        const size_t cold = first.Calls() - before;
        const size_t coldBytes = first.LiveBytes();
        const auto* published = plan.instances.Data();
        vp.viewportId = 2u;
        first.FailNext(); // Late failure allocating the other plan's output arrays.
        CHECK(!extract(first, input).IsOk());
        CHECK(plan.viewport.viewportId == 1u && plan.instances.Data() == published && plan.instances.Size() == 7u);
        CHECK(extract(first, input).IsOk());
        const size_t warm = first.Calls();
        const size_t retained = first.LiveBytes();
        for (uint32_t i = 0u; i < 128u; ++i) {
            vp.viewportId = static_cast<uint16_t>(i + 3u);
            CHECK(extract(first, input).IsOk());
            CHECK(plan.viewport.viewportId == vp.viewportId && plan.stats.totalInstances == 7u);
            CHECK(plan.segments.Size() == reference.segments.Size() && plan.orderedRecords.Size() == 7u);
            CHECK(plan.instances.Size() == 7u && reference.instances.Size() == 7u &&
                  std::memcmp(plan.instances.Data(), reference.instances.Data(), 7u * sizeof(render::Instance2D)) == 0);
        }
        CHECK(first.Calls() == warm && first.LiveBytes() == retained);
        std::printf("P14 scratch seven cold=%zu coldLive=%zu second=%zu steady128=%zu live=%zu peak=%zu\n", cold,
                    coldBytes, warm - before - cold - 1u, first.Calls() - warm, retained, first.PeakBytes());

        SpriteDrawRequest more[8]{};
        for (uint32_t i = 0u; i < 7u; ++i) {
            more[i] = seven[i];
        }
        more[7] = seven[0];
        more[7].sourceOrder = SourceOrderKey{999u, 0u, 0u};
        const Span<const SpriteDrawRequest> larger(more, 8u);
        published = plan.instances.Data();
        first.FailNext();
        CHECK(!extract(first, larger).IsOk());
        CHECK(plan.instances.Data() == published && plan.stats.totalInstances == 7u);
        CHECK(extract(first, larger).IsOk() && plan.instances.Size() == 8u);
        published = plan.instances.Data();
        more[7].sourceOrder = seven[0].sourceOrder;
        CHECK(!extract(first, larger).IsOk());
        CHECK(plan.instances.Data() == published && plan.stats.totalInstances == 8u);
        vp.maxTotalInstances = 6u;
        CHECK(!extract(first, input).IsOk());
        CHECK(plan.instances.Data() == published && plan.stats.totalInstances == 8u);
        vp.maxTotalInstances = 8u;
        second.FailNext();
        CHECK(!extract(second, input).IsOk());
        CHECK(plan.instances.Data() == published && plan.instances.Size() == 8u);
        CHECK(extract(second, input).IsOk());
        CHECK(first.LiveAllocs() == 0u && first.LiveBytes() == 0u);
        const size_t both = second.LiveBytes();
        scratch.Reset();
        CHECK(second.LiveBytes() < both && plan.instances.Size() == 7u);
        CHECK(extract(second, {}).IsOk() && plan.instances.IsEmpty() && plan.segments.IsEmpty());
        CHECK(extract(second, input).IsOk() && plan.stats.totalInstances == 7u);

        // The default suite also traverses the mesh path, without optional cooked fixtures.
        more[0].worldTransform.m01 = 0.25f;
        const Span<const SpriteDrawRequest> shear(more, 1u);
        CHECK(extract(second, shear).IsOk());
        CHECK(extract(second, shear).IsOk());
        const size_t meshWarm = second.Calls();
        for (uint32_t i = 0u; i < 16u; ++i) {
            CHECK(extract(second, shear).IsOk());
            CHECK(plan.meshVertices.Size() == 4u && plan.meshIndices16.Size() == 6u && plan.instances.IsEmpty());
        }
        CHECK(meshWarm == second.Calls());
        CHECK(extract(second, input).IsOk() && plan.meshVertices.IsEmpty() && plan.meshIndices16.IsEmpty());
    }
    CHECK(legacy.LiveBytes() == 0u && first.LiveBytes() == 0u && second.LiveBytes() == 0u);
    CHECK(legacy.InvalidFrees() == 0u && first.InvalidFrees() == 0u && second.InvalidFrees() == 0u);
}

void TestV06SortingGroupsAndDualViewport(AllocatorContext alloc) noexcept {
    SpriteBindingCache cache;
    CHECK(cache.Initialize(alloc, 1u).IsOk());

    // Register two textures A and B so we can test both V06 character sorting and §5 K=1/K=2 segment batching.
    StandaloneTextureDesc texA{};
    texA.textureGuid = UINT64_C(0x006000000000000A);
    texA.width = 16u;
    texA.height = 16u;
    texA.texture = MakeTexHandle(601u);
    texA.deviceEpoch = 1u;

    StandaloneTextureDesc texB = texA;
    texB.textureGuid = UINT64_C(0x006000000000000B);
    texB.texture = MakeTexHandle(602u);

    CHECK(cache.RegisterStandaloneTexture(texA).IsOk());
    CHECK(cache.RegisterStandaloneTexture(texB).IsOk());

    const SpriteImageRef refA = SpriteImageRef::MakeTexture(texA.textureGuid);
    const SpriteImageRef refB = SpriteImageRef::MakeTexture(texB.textureGuid);

    // -------------------------------------------------------------------------
    // Part A: Exact order-mask.md §3 dual-character table (AC AT AW AH · G · BC BT BW BH)
    // Creation orders: A=10, B=20, G=30.
    // Group IDs: CharA=100, CloakAC=101 (order -1 under 100), CharB=200, CloakBC=201 (order -1 under 200).
    // Within Body (order 0): Torso T (part 1), Weapon W (part 2, inserted before H!), Hand H (part 3).
    // -------------------------------------------------------------------------
    auto runDualCharScenario = [&](float yA, float yB, bool hoistBC, bool cullGrass, bool shuffleInputs,
                                   uint64_t outCodes[9], uint32_t& outCount) noexcept {
        SortingGroupDesc groups[4]{};
        // Char A root group
        groups[0].groupId = 100u;
        groups[0].parentGroupId = 0u;
        groups[0].layerRank = 2;
        groups[0].orderInLayer = 0;
        groups[0].worldAnchor = Vec2(0.0f, yA);
        groups[0].sourceOrder = SourceOrderKey{10u, 0u, 0u};
        // Cloak AC child group
        groups[1].groupId = 101u;
        groups[1].parentGroupId = 100u;
        groups[1].layerRank = 2;
        groups[1].orderInLayer = -1;
        groups[1].worldAnchor = Vec2(0.0f, yA);
        groups[1].sourceOrder = SourceOrderKey{10u, 1u, 0u};
        // Char B root group
        groups[2].groupId = 200u;
        groups[2].parentGroupId = 0u;
        groups[2].layerRank = 2;
        groups[2].orderInLayer = 0;
        groups[2].worldAnchor = Vec2(0.0f, yB);
        groups[2].sourceOrder = SourceOrderKey{20u, 0u, 0u};
        // Cloak BC child group
        groups[3].groupId = 201u;
        groups[3].parentGroupId = 200u;
        groups[3].sortAtRoot = hoistBC;
        groups[3].layerRank = 2;
        groups[3].orderInLayer = -1;
        groups[3].worldAnchor = Vec2(0.0f, yB);
        groups[3].sourceOrder = SourceOrderKey{20u, 1u, 0u};

        // Helper to build a part request. Encode code = creationOrder*100 + component*10 + part for clear verification.
        auto makePart = [&](SpriteImageRef img, uint32_t grpId, int16_t ord, Vec2 pos, SourceOrderKey sk) noexcept {
            SpriteDrawRequest r{};
            r.image = img;
            r.worldTransform = Transform2D::Translation(pos);
            r.style.sortingLayer = 2;
            r.style.orderInLayer = ord;
            r.style.sortingGroupId = grpId;
            r.style.pipeline = MakePipeHandle(1u);
            r.style.sampler = MakeSamplerHandle(1u);
            r.sourceOrder = sk;
            return r;
        };

        // 9 items: AC, AT, AW, AH, G, BC, BT, BW, BH
        SpriteDrawRequest reqs[9] = {
            makePart(refA, 101u, 0, Vec2(0.0f, yA), SourceOrderKey{10u, 1u, 1u}),         // AC = 1011
            makePart(refA, 100u, 0, Vec2(0.0f, yA), SourceOrderKey{10u, 2u, 1u}),         // AT = 1021
            makePart(refB, 100u, 0, Vec2(0.0f, yA), SourceOrderKey{10u, 2u, 2u}),         // AW = 1022
            makePart(refA, 100u, 0, Vec2(0.0f, yA), SourceOrderKey{10u, 2u, 3u}),         // AH = 1023
            makePart(refA, 0u, 0, Vec2(cullGrass ? 5000.0f : 0.0f, 110.0f), SourceOrderKey{30u, 0u, 1u}), // G = 3001
            makePart(refA, 201u, 0, Vec2(0.0f, yB), SourceOrderKey{20u, 1u, 1u}),         // BC = 2011
            makePart(refA, 200u, 0, Vec2(0.0f, yB), SourceOrderKey{20u, 2u, 1u}),         // BT = 2021
            makePart(refB, 200u, 0, Vec2(0.0f, yB), SourceOrderKey{20u, 2u, 2u}),         // BW = 2022
            makePart(refA, 200u, 0, Vec2(0.0f, yB), SourceOrderKey{20u, 2u, 3u}),         // BH = 2023
        };

        if (shuffleInputs) {
            // Reverse/permute request submission order to simulate out-of-order worker return!
            SpriteDrawRequest perm[9] = {reqs[8], reqs[4], reqs[1], reqs[6], reqs[0],
                                         reqs[7], reqs[2], reqs[5], reqs[3]};
            for (uint32_t i = 0u; i < 9u; ++i) reqs[i] = perm[i];
        }

        ViewportExtractionDesc vp{};
        vp.viewportId = 1u;
        vp.rootSortMode = SpriteSortMode::LocalAxis;
        vp.rootSortAxis = Vec2(0.0f, 1.0f);
        vp.enableCulling = cullGrass;
        vp.viewBounds = Rect2(Vec2(-500.0f, -500.0f), Vec2(1000.0f, 1000.0f));

        SpriteFramePlan plan{};
        const SpriteBatchSubmitResult res = SpriteExtractor::ExtractViewport(
            cache, vp, Span<const SortingGroupDesc>(groups, 4u), Span<const SpriteDrawRequest>(reqs, 9u), {}, alloc,
            plan);
        CHECK(res.IsOk());
        outCount = static_cast<uint32_t>(plan.orderedRecords.Size());
        for (uint32_t i = 0u; i < outCount && i < 9u; ++i) {
            const SourceOrderKey& sk = plan.orderedRecords[i].sourceOrder;
            outCodes[i] = sk.creationOrder * 100u + sk.componentOrder * 10u + sk.partOrder;
            CHECK(plan.orderedRecords[i].drawSeq == static_cast<uint64_t>(i + 1u));
        }
    };

    constexpr uint64_t kAC = 1011u, kAT = 1021u, kAW = 1022u, kAH = 1023u, kG = 3001u;
    constexpr uint64_t kBC = 2011u, kBT = 2021u, kBW = 2022u, kBH = 2023u;

    uint64_t codes[9]{};
    uint32_t count = 0u;

    // Row 1: A Y=100, B Y=120 -> AC AT AW AH G BC BT BW BH (AW is drawSeq 3, AH is drawSeq 4)
    runDualCharScenario(100.0f, 120.0f, false, false, false, codes, count);
    const uint64_t exp1[9] = {kAC, kAT, kAW, kAH, kG, kBC, kBT, kBW, kBH};
    CHECK(count == 9u);
    for (uint32_t i = 0u; i < 9u; ++i) CHECK(codes[i] == exp1[i]);

    // Shuffled worker return order -> bit-identical sequence!
    uint64_t codesShuf[9]{};
    uint32_t countShuf = 0u;
    runDualCharScenario(100.0f, 120.0f, false, false, true, codesShuf, countShuf);
    CHECK(countShuf == 9u);
    for (uint32_t i = 0u; i < 9u; ++i) CHECK(codesShuf[i] == exp1[i]);

    // Row 2: A Y=120, B Y=100 -> BC BT BW BH G AC AT AW AH
    runDualCharScenario(120.0f, 100.0f, false, false, false, codes, count);
    const uint64_t exp2[9] = {kBC, kBT, kBW, kBH, kG, kAC, kAT, kAW, kAH};
    CHECK(count == 9u);
    for (uint32_t i = 0u; i < 9u; ++i) CHECK(codes[i] == exp2[i]);

    // Row 3: Tie A=B=G=110 -> creation order 10, 20, 30 -> AC AT AW AH BC BT BW BH G
    runDualCharScenario(110.0f, 110.0f, false, false, true, codes, count);
    const uint64_t exp3[9] = {kAC, kAT, kAW, kAH, kBC, kBT, kBW, kBH, kG};
    CHECK(count == 9u);
    for (uint32_t i = 0u; i < 9u; ++i) CHECK(codes[i] == exp3[i]);

    // Row 4: Tie A=B=G=110 with BC sortAtRoot (layer 2, order -1) -> BC AC AT AW AH BT BW BH G
    runDualCharScenario(110.0f, 110.0f, true, false, true, codes, count);
    const uint64_t exp4[9] = {kBC, kAC, kAT, kAW, kAH, kBT, kBW, kBH, kG};
    CHECK(count == 9u);
    for (uint32_t i = 0u; i < 9u; ++i) CHECK(codes[i] == exp4[i]);

    // Cull G -> BC shifts from rank 6 (index 5) to rank 5 (index 4) while preserving SourceOrderKey!
    runDualCharScenario(100.0f, 120.0f, false, true, false, codes, count);
    CHECK(count == 8u);
    CHECK(codes[4] == kBC);

    // Negative group graph checks: parent cycle & zero-length sort axis & duplicate SourceOrderKey rejected!
    {
        SortingGroupDesc cyclic[2]{};
        cyclic[0].groupId = 1u;
        cyclic[0].parentGroupId = 2u;
        cyclic[0].sourceOrder = SourceOrderKey{1u, 0u, 0u};
        cyclic[1].groupId = 2u;
        cyclic[1].parentGroupId = 1u;
        cyclic[1].sourceOrder = SourceOrderKey{2u, 0u, 0u};
        ViewportExtractionDesc vp{};
        SpriteFramePlan badPlan{};
        CHECK(!SpriteExtractor::ExtractViewport(cache, vp, Span<const SortingGroupDesc>(cyclic, 2u), {}, {}, alloc,
                                                badPlan)
                   .IsOk());

        ViewportExtractionDesc badAxisVp{};
        badAxisVp.rootSortMode = SpriteSortMode::LocalAxis;
        badAxisVp.rootSortAxis = Vec2(0.0f, 0.0f);
        CHECK(!SpriteExtractor::ExtractViewport(cache, badAxisVp, {}, {}, {}, alloc, badPlan).IsOk());
    }

    // -------------------------------------------------------------------------
    // Part B: Exact sprite.md §5 Dual-Viewport Independent Segment Batching
    // 7 single requests with page order: A A A B A A A, maxItemsPerSegment = 2.
    //   - K = 1 -> segments AA, A, B, AA, A (5 segments, counts [2, 1, 1, 2, 1])
    //   - K = 2 -> segments AA, AB, AA, A   (4 segments, counts [2, 2, 2, 1])
    //   - Dual viewport: B placed at X=500 (culled in VP1 [-100..200], visible in VP2 [-100..600]):
    //       VP1 -> AA, AA, AA (3 segments, counts [2, 2, 2])
    //       VP2 (K=2) -> AA, AB, AA, A (4 segments, counts [2, 2, 2, 1]) — NO cross-viewport culling reuse!
    // -------------------------------------------------------------------------
    SpriteDrawRequest seven[7]{};
    const bool isB[7] = {false, false, false, true, false, false, false};
    for (uint32_t i = 0u; i < 7u; ++i) {
        seven[i].image = isB[i] ? refB : refA;
        seven[i].worldTransform = Transform2D::Translation(Vec2(isB[i] ? 500.0f : static_cast<float>(i * 10u), 0.0f));
        seven[i].style.pipeline = MakePipeHandle(1u);
        seven[i].style.sampler = MakeSamplerHandle(1u);
        seven[i].sourceOrder = SourceOrderKey{100u + i, 0u, 0u};
    }

    TestViewportReuse(cache, seven);

    // K = 1 (all visible)
    {
        ViewportExtractionDesc vp{};
        vp.viewportId = 1u;
        vp.maxTextureSlots = 1u;
        vp.maxItemsPerSegment = 2u;
        SpriteFramePlan plan{};
        CHECK(SpriteExtractor::ExtractViewport(cache, vp, {}, Span<const SpriteDrawRequest>(seven, 7u), {}, alloc, plan)
                  .IsOk());
        CHECK(plan.segments.Size() == 5u);
        const uint32_t expCounts[5] = {2u, 1u, 1u, 2u, 1u};
        for (size_t s = 0u; s < 5u; ++s) CHECK(plan.segments[s].elementCount == expCounts[s]);
    }

    // K = 2 (all visible)
    {
        ViewportExtractionDesc vp{};
        vp.viewportId = 1u;
        vp.maxTextureSlots = 2u;
        vp.maxItemsPerSegment = 2u;
        SpriteFramePlan plan{};
        CHECK(SpriteExtractor::ExtractViewport(cache, vp, {}, Span<const SpriteDrawRequest>(seven, 7u), {}, alloc, plan)
                  .IsOk());
        CHECK(plan.segments.Size() == 4u);
        const uint32_t expCounts[4] = {2u, 2u, 2u, 1u};
        for (size_t s = 0u; s < 4u; ++s) CHECK(plan.segments[s].elementCount == expCounts[s]);
        // Segment 1 (AB) must hold 2 texture slots: slot 0 = A, slot 1 = B!
        CHECK(plan.segments[1].textureSlotCount == 2u);
        CHECK(plan.segments[1].textureSlots[0] == texA.texture);
        CHECK(plan.segments[1].textureSlots[1] == texB.texture);
        CHECK((plan.instances[2].packedFlags & 0x0Fu) == 0u);
        CHECK((plan.instances[3].packedFlags & 0x0Fu) == 1u);
    }

    // Dual-viewport simultaneous extraction: VP1 culls B -> AA, AA, AA; VP2 sees B -> AA, AB, AA, A!
    {
        ViewportExtractionDesc vp1{};
        vp1.viewportId = 1u;
        vp1.maxTextureSlots = 2u;
        vp1.maxItemsPerSegment = 2u;
        vp1.enableCulling = true;
        vp1.viewBounds = Rect2(Vec2(-100.0f, -100.0f), Vec2(300.0f, 200.0f));

        ViewportExtractionDesc vp2 = vp1;
        vp2.viewportId = 2u;
        vp2.viewBounds = Rect2(Vec2(-100.0f, -100.0f), Vec2(700.0f, 200.0f));

        SpriteFramePlan plan1{};
        SpriteFramePlan plan2{};
        CHECK(SpriteExtractor::ExtractViewport(cache, vp1, {}, Span<const SpriteDrawRequest>(seven, 7u), {}, alloc,
                                               plan1)
                  .IsOk());
        CHECK(SpriteExtractor::ExtractViewport(cache, vp2, {}, Span<const SpriteDrawRequest>(seven, 7u), {}, alloc,
                                               plan2)
                  .IsOk());

        CHECK(plan1.stats.visibleItems == 6u && plan1.stats.culledItems == 1u);
        CHECK(plan1.segments.Size() == 3u);
        CHECK(plan1.segments[0].elementCount == 2u && plan1.segments[1].elementCount == 2u &&
              plan1.segments[2].elementCount == 2u);

        CHECK(plan2.stats.visibleItems == 7u && plan2.stats.culledItems == 0u);
        CHECK(plan2.segments.Size() == 4u);
        CHECK(plan2.segments[0].elementCount == 2u && plan2.segments[1].elementCount == 2u &&
              plan2.segments[2].elementCount == 2u && plan2.segments[3].elementCount == 1u);
    }
}

// =============================================================================
// Test 7: Instanced Batch Submission, Atomic Failure & Graphics2D Integration
// =============================================================================
void TestInstancedBatchAndGraphics2DSubmission(AllocatorContext alloc) noexcept {
    SpriteBindingCache cache;
    CHECK(cache.Initialize(alloc, 1u).IsOk());

    StandaloneTextureDesc tex{};
    tex.textureGuid = UINT64_C(0x0070000000000001);
    tex.width = 32u;
    tex.height = 32u;
    tex.texture = MakeTexHandle(701u);
    tex.deviceEpoch = 1u;
    CHECK(cache.RegisterStandaloneTexture(tex).IsOk());

    // 7a. Zero-item batch succeeds cleanly
    {
        SpriteInstancedBatchRequest emptyBatch{};
        emptyBatch.image = SpriteImageRef::MakeTexture(tex.textureGuid);
        emptyBatch.sourceOrder = SourceOrderKey{1u, 0u, 0u};
        ViewportExtractionDesc vp{};
        SpriteFramePlan plan{};
        const SpriteBatchSubmitResult res = SpriteExtractor::ExtractViewport(
            cache, vp, {}, {}, Span<const SpriteInstancedBatchRequest>(&emptyBatch, 1u), alloc, plan);
        CHECK(res.IsOk() && res.acceptedCount == 0u && plan.segments.Size() == 0u);
    }

    // 7b. 10 instances (first 5 visible, last 5 out of view -> spatial chunk culling skips invisible chunk)
    SpriteInstanceInput inputs[10]{};
    for (uint32_t i = 0u; i < 10u; ++i) {
        inputs[i].worldTransform =
            Transform2D::Translation(Vec2(i < 5u ? static_cast<float>(i * 20u) : 2000.0f + static_cast<float>(i * 20u),
                                          0.0f));
        inputs[i].colorRgba = 0xFFFFFFFFu;
        inputs[i].paramIndex = i;
    }

    SpriteInstancedBatchRequest batch{};
    batch.image = SpriteImageRef::MakeTexture(tex.textureGuid);
    batch.sharedStyle.pipeline = MakePipeHandle(11u);
    batch.sharedStyle.sampler = MakeSamplerHandle(22u);
    batch.sharedStyle.paramPageId = 1u;
    batch.sharedStyle.paramPageCapacity = 16u;
    batch.groupSortAnchor = Vec2(0.0f, 0.0f);
    batch.sourceOrder = SourceOrderKey{50u, 0u, 0u};
    batch.instances = Span<const SpriteInstanceInput>(inputs, 10u);
    batch.spatialChunkSize = 5u;

    ViewportExtractionDesc vp{};
    vp.viewportId = 1u;
    vp.enableCulling = true;
    vp.viewBounds = Rect2(Vec2(-100.0f, -100.0f), Vec2(400.0f, 200.0f));

    SpriteFramePlan plan{};
    const SpriteBatchSubmitResult okRes = SpriteExtractor::ExtractViewport(
        cache, vp, {}, {}, Span<const SpriteInstancedBatchRequest>(&batch, 1u), alloc, plan);
    CHECK(okRes.IsOk());
    CHECK(okRes.acceptedCount == 5u);
    CHECK(plan.stats.culledItems == 5u);
    CHECK(plan.segments.Size() == 1u);
    CHECK(plan.segments[0].elementCount == 5u);

    // 7c. Atomic rejection on bad last instance (paramIndex out of bounds -> firstErrorIndex == 9, old plan untouched!)
    inputs[9].paramIndex = 16u; // OOB for capacity 16!
    const SpriteBatchSubmitResult failRes = SpriteExtractor::ExtractViewport(
        cache, vp, {}, {}, Span<const SpriteInstancedBatchRequest>(&batch, 1u), alloc, plan);
    CHECK(!failRes.IsOk());
    CHECK(failRes.error.code == ErrorCode::OutOfCapacity);
    CHECK(failRes.firstErrorIndex == 9u);
    CHECK(failRes.requiredCapacity == 17u);
    // Previous valid plan MUST remain completely untouched!
    CHECK(plan.segments.Size() == 1u && plan.segments[0].elementCount == 5u);

    // 7d. End-to-end submission into real nova::render::Graphics2D!
    render::Graphics2D graphics;
    CHECK(graphics.Initialize(alloc, 64u, 256u, 512u).IsOk());
    graphics.SetDefaultPipelines(MakePipeHandle(11u), MakePipeHandle(12u));
    graphics.SetDefaultSamplers(MakeSamplerHandle(22u), MakeSamplerHandle(23u));
    graphics.BeginFrame();

    CHECK(SpriteExtractor::SubmitPlanToGraphics2D(plan, graphics).IsOk());
    CHECK(graphics.Items().Size() == 5u);
    CHECK(graphics.Instances().Size() == 5u);
    CHECK(ApproxEq(graphics.Instances()[0].x, 0.0f));
    CHECK(ApproxEq(graphics.Instances()[4].x, 80.0f));
    CHECK(graphics.Items()[0].sourceTexture == tex.texture);

    // 7e. P11 atomic multi-segment reservation failure: if frame limit cannot fit the full plan,
    //     SubmitPlanToGraphics2D rolls back completely (zero partial items added!).
    render::Graphics2DFrameLimits tightLimits{};
    tightLimits.maxItems = 7u; // 5 already committed, 5 more requested -> 10 > 7 -> MUST fail atomically!
    tightLimits.maxInstances = 7u;
    graphics.SetFrameLimits(tightLimits);
    CHECK(SpriteExtractor::SubmitPlanToGraphics2D(plan, graphics).IsErr());
    CHECK(graphics.Items().Size() == 5u);
    CHECK(graphics.Instances().Size() == 5u);
}

// =============================================================================
// Test 8: Verifier Audit Regressions (IndexedMesh20B single-tex segment split & CommitCandidateSwap collisions)
// =============================================================================
void TestVerifierAuditRegressions(AllocatorContext alloc) noexcept {
    // 8a. IndexedMesh20B (20B Vertex2D has no per-vertex texSlot) MUST cap texture slots to 1 per segment
    //     even when viewport.maxTextureSlots == 8, so adjacent rotated/9-slice meshes on texA vs texB never
    //     merge under texA only; adjacent meshes sharing texA still merge cleanly!
    {
        SpriteBindingCache cache;
        CHECK(cache.Initialize(alloc, 1u).IsOk());

        const Nat2SerializePageInput page[1] = {Nat2SerializePageInput{64u, 64u, {}}};
        const Nat2TileDesc tileA[1] = {Nat2TileDesc{UINT64_C(0x0080000000000001), 2u, 2u, 16u, 16u, 0u}};
        const Nat2TileDesc tileB[1] = {Nat2TileDesc{UINT64_C(0x0080000000000002), 2u, 2u, 16u, 16u, 0u}};

        Nsm1SerializeRowInput rowA{};
        rowA.row.spriteGuid = UINT64_C(0x0080000000000001);
        rowA.row.sourceTextureGuid = UINT64_C(0x0080000000000091);
        rowA.row.sliceW = 16u;
        rowA.row.sliceH = 16u;
        rowA.row.cropW = 16u;
        rowA.row.cropH = 16u;
        rowA.row.pixelsPerUnit = 1.0f;
        rowA.row.flags = kNsm1FlagRotated90CW;
        rowA.row.scaleNum = 1u;
        rowA.row.scaleDen = 1u;

        Nsm1SerializeRowInput rowB = rowA;
        rowB.row.spriteGuid = UINT64_C(0x0080000000000002);

        Result<BoundSpriteAtlas> atlasA = BuildTestBoundAtlas(
            UINT64_C(0x8801), 0u, kNat2FlagExtruded, Span<const Nat2SerializePageInput>(page, 1u),
            Span<const Nat2TileDesc>(tileA, 1u), Span<const Nsm1SerializeRowInput>(&rowA, 1u), true, alloc);
        Result<BoundSpriteAtlas> atlasB = BuildTestBoundAtlas(
            UINT64_C(0x8802), 0u, kNat2FlagExtruded, Span<const Nat2SerializePageInput>(page, 1u),
            Span<const Nat2TileDesc>(tileB, 1u), Span<const Nsm1SerializeRowInput>(&rowB, 1u), true, alloc);
        CHECK(atlasA.IsOk() && atlasB.IsOk());

        const rhi::TextureHandle texA[1] = {MakeTexHandle(801u)};
        const rhi::TextureHandle texB[1] = {MakeTexHandle(802u)};
        CHECK(cache.CommitAtlasDirect(std::move(atlasA.Value()), 1u, Span<const rhi::TextureHandle>(texA, 1u), 1u)
                  .IsOk());
        CHECK(cache.CommitAtlasDirect(std::move(atlasB.Value()), 1u, Span<const rhi::TextureHandle>(texB, 1u), 1u)
                  .IsOk());

        // 3 rotated (IndexedMesh20B) sprites: A, A, B with maxTextureSlots = 8 -> must yield 2 segments: [AA(texA), B(texB)]!
        SpriteDrawRequest reqs[3]{};
        for (uint32_t i = 0u; i < 3u; ++i) {
            reqs[i].image = SpriteImageRef::MakeSprite(i < 2u ? rowA.row.spriteGuid : rowB.row.spriteGuid);
            reqs[i].worldTransform = Transform2D::Translation(Vec2(static_cast<float>(i * 32u), 0.0f));
            reqs[i].style.pipeline = MakePipeHandle(81u);
            reqs[i].style.sampler = MakeSamplerHandle(82u);
            reqs[i].sourceOrder = SourceOrderKey{800u + i, 0u, 0u};
        }

        ViewportExtractionDesc vp{};
        vp.viewportId = 1u;
        vp.maxTextureSlots = 8u;
        SpriteFramePlan plan{};
        CHECK(SpriteExtractor::ExtractViewport(cache, vp, {}, Span<const SpriteDrawRequest>(reqs, 3u), {}, alloc, plan)
                  .IsOk());
        CHECK(plan.segments.Size() == 2u);
        CHECK(plan.segments[0].kind == render::Draw2DKind::IndexedMesh20B);
        CHECK(plan.segments[0].itemCount == 2u && plan.segments[0].textureSlotCount == 1u &&
              plan.segments[0].textureSlots[0] == texA[0]);
        CHECK(plan.segments[1].kind == render::Draw2DKind::IndexedMesh20B);
        CHECK(plan.segments[1].itemCount == 1u && plan.segments[1].textureSlotCount == 1u &&
              plan.segments[1].textureSlots[0] == texB[0]);
        CHECK(plan.segments[1].breakReason == SpriteBatchBreakReason::TextureSlotsFull);

        // Verify Graphics2D submission preserves BOTH texA and texB!
        render::Graphics2D graphics;
        CHECK(graphics.Initialize(alloc, 32u, 128u, 256u).IsOk());
        graphics.SetDefaultPipelines(MakePipeHandle(80u), MakePipeHandle(81u));
        graphics.SetDefaultSamplers(MakeSamplerHandle(82u), MakeSamplerHandle(83u));
        graphics.BeginFrame();
        CHECK(SpriteExtractor::SubmitPlanToGraphics2D(plan, graphics).IsOk());
        CHECK(graphics.Items().Size() == 2u);
        CHECK(graphics.Items()[0].sourceTexture == texA[0]);
        CHECK(graphics.Items()[1].sourceTexture == texB[0]);
    }

    // 8b. CommitCandidateSwap MUST reject standalone texture GUID collision AND multi-atlas overlap with DuplicateKey,
    //     leaving all existing committed atlases & epochs untouched!
    {
        SpriteBindingCache cache;
        CHECK(cache.Initialize(alloc, 1u).IsOk());

        StandaloneTextureDesc st{};
        st.textureGuid = UINT64_C(0x0081000000000099);
        st.width = 16u;
        st.height = 16u;
        st.texture = MakeTexHandle(810u);
        st.deviceEpoch = 1u;
        CHECK(cache.RegisterStandaloneTexture(st).IsOk());

        const Nat2SerializePageInput page[1] = {Nat2SerializePageInput{64u, 64u, {}}};
        const Nat2TileDesc tile1[1] = {Nat2TileDesc{UINT64_C(0x0081000000000001), 2u, 2u, 16u, 16u, 0u}};
        const Nat2TileDesc tile2[1] = {Nat2TileDesc{UINT64_C(0x0081000000000002), 2u, 2u, 16u, 16u, 0u}};

        Nsm1SerializeRowInput row1{};
        row1.row.spriteGuid = UINT64_C(0x0081000000000001);
        row1.row.sourceTextureGuid = UINT64_C(0x0081000000000050);
        row1.row.sliceW = 16u;
        row1.row.sliceH = 16u;
        row1.row.cropW = 16u;
        row1.row.cropH = 16u;
        row1.row.pixelsPerUnit = 1.0f;
        row1.row.scaleNum = 1u;
        row1.row.scaleDen = 1u;

        Nsm1SerializeRowInput row2 = row1;
        row2.row.spriteGuid = UINT64_C(0x0081000000000002);

        Result<BoundSpriteAtlas> atlas1 = BuildTestBoundAtlas(
            UINT64_C(0x8901), 0u, kNat2FlagExtruded, Span<const Nat2SerializePageInput>(page, 1u),
            Span<const Nat2TileDesc>(tile1, 1u), Span<const Nsm1SerializeRowInput>(&row1, 1u), true, alloc);
        Result<BoundSpriteAtlas> atlas2 = BuildTestBoundAtlas(
            UINT64_C(0x8902), 0u, kNat2FlagExtruded, Span<const Nat2SerializePageInput>(page, 1u),
            Span<const Nat2TileDesc>(tile2, 1u), Span<const Nsm1SerializeRowInput>(&row2, 1u), true, alloc);
        CHECK(atlas1.IsOk() && atlas2.IsOk());
        const rhi::TextureHandle h1[1] = {MakeTexHandle(811u)};
        const rhi::TextureHandle h2[1] = {MakeTexHandle(812u)};
        CHECK(cache.CommitAtlasDirect(std::move(atlas1.Value()), 1u, Span<const rhi::TextureHandle>(h1, 1u), 1u).IsOk());
        CHECK(cache.CommitAtlasDirect(std::move(atlas2.Value()), 1u, Span<const rhi::TextureHandle>(h2, 1u), 1u).IsOk());
        const uint64_t epochBefore = cache.CurrentMapEpoch();

        // Candidate colliding with standalone texture GUID 0x0081000000000099 -> DuplicateKey!
        Nsm1SerializeRowInput rowCol = row1;
        rowCol.row.spriteGuid = st.textureGuid;
        const Nat2TileDesc tileCol[1] = {Nat2TileDesc{st.textureGuid, 2u, 2u, 16u, 16u, 0u}};
        Result<BoundSpriteAtlas> atlasCol = BuildTestBoundAtlas(
            UINT64_C(0x8903), 0u, kNat2FlagExtruded, Span<const Nat2SerializePageInput>(page, 1u),
            Span<const Nat2TileDesc>(tileCol, 1u), Span<const Nsm1SerializeRowInput>(&rowCol, 1u), true, alloc);
        CHECK(atlasCol.IsOk());
        const Result<uint64_t> candCol = cache.BeginAtlasSwapCandidate(std::move(atlasCol.Value()), 2u, {}, 1u);
        CHECK(candCol.IsOk());
        CHECK(cache.NotifyCandidatePageUploaded(candCol.Value(), 0u, MakeTexHandle(813u), 801u, 1u).IsOk());
        const auto beforeBatch = cache.Stats();
        auto conflict = st;
        conflict.textureGuid = row1.row.spriteGuid;
        CHECK(cache.BeginStandaloneBatch().IsOk());
        CHECK(cache.PrepareStandaloneRemoval(st.textureGuid).IsOk());
        CHECK(cache.PrepareStandaloneTexture(conflict).Code() == ErrorCode::DuplicateKey);
        cache.CommitStandaloneBatch();
        CHECK(cache.ResolveImageRef(SpriteImageRef::MakeTexture(st.textureGuid)).source.texture == st.texture);
        const auto afterBatch = cache.Stats();
        CHECK(afterBatch.activePageLeaseCount == beforeBatch.activePageLeaseCount);
        CHECK(afterBatch.pendingCandidateCount == beforeBatch.pendingCandidateCount);
        CHECK(afterBatch.currentPageVisualEpoch == beforeBatch.currentPageVisualEpoch);
        CHECK(afterBatch.failedCandidatesRolledBack == beforeBatch.failedCandidatesRolledBack);
        CHECK(afterBatch.currentMapEpoch == beforeBatch.currentMapEpoch);
        const Result<uint64_t> colCommit = cache.CommitCandidateSwap(candCol.Value());
        CHECK(colCommit.IsErr() && colCommit.GetError().code == ErrorCode::DuplicateKey);
        CHECK(cache.CurrentMapEpoch() == epochBefore);

        // Candidate overlapping BOTH committed atlas1 AND committed atlas2 -> DuplicateKey!
        const Nsm1SerializeRowInput rowsBoth[2] = {row1, row2};
        const Nat2TileDesc tilesBoth[2] = {
            Nat2TileDesc{row1.row.spriteGuid, 2u, 2u, 16u, 16u, 0u},
            Nat2TileDesc{row2.row.spriteGuid, 22u, 2u, 16u, 16u, 0u},
        };
        Result<BoundSpriteAtlas> atlasBoth = BuildTestBoundAtlas(
            UINT64_C(0x8904), 0u, kNat2FlagExtruded, Span<const Nat2SerializePageInput>(page, 1u),
            Span<const Nat2TileDesc>(tilesBoth, 2u), Span<const Nsm1SerializeRowInput>(rowsBoth, 2u), true, alloc);
        CHECK(atlasBoth.IsOk());
        const Result<uint64_t> candBoth = cache.BeginAtlasSwapCandidate(std::move(atlasBoth.Value()), 3u, {}, 1u);
        CHECK(candBoth.IsOk());
        CHECK(cache.NotifyCandidatePageUploaded(candBoth.Value(), 0u, MakeTexHandle(814u), 802u, 1u).IsOk());
        const Result<uint64_t> bothCommit = cache.CommitCandidateSwap(candBoth.Value());
        CHECK(bothCommit.IsErr() && bothCommit.GetError().code == ErrorCode::DuplicateKey);
        CHECK(cache.CurrentMapEpoch() == epochBefore);

        // Both original committed atlases remain intact!
        const SpriteResolveOutcome r1 = cache.ResolveImageRef(SpriteImageRef::MakeSprite(row1.row.spriteGuid));
        const SpriteResolveOutcome r2 = cache.ResolveImageRef(SpriteImageRef::MakeSprite(row2.row.spriteGuid));
        CHECK(r1.IsReady() && r1.source.texture == h1[0]);
        CHECK(r2.IsReady() && r2.source.texture == h2[0]);

        // An overlapping atlas cannot take a prepared standalone key, but the
        // same uploaded candidate can still commit after rollback.
        CHECK(cache.UnregisterStandaloneTexture(st.textureGuid));
        CHECK(cache.BeginStandaloneBatch().IsOk());
        CHECK(cache.PrepareStandaloneTexture(st).IsOk());
        CHECK(cache.CommitCandidateSwap(candCol.Value()).Code() == ErrorCode::DuplicateKey);
        CHECK(cache.CurrentMapEpoch() == epochBefore);
        cache.RollbackStandaloneBatch();
        CHECK(cache.BeginStandaloneBatch().IsOk());
        auto independent = st;
        independent.textureGuid = UINT64_C(0x00810000000000ab);
        CHECK(cache.PrepareStandaloneTexture(independent).IsOk());
        CHECK(cache.CommitCandidateSwap(candCol.Value()).IsOk());
        const auto atlasEpoch = cache.CurrentPageVisualEpoch();
        cache.CommitStandaloneBatch();
        const auto committed = cache.ResolveImageRef(SpriteImageRef::MakeTexture(independent.textureGuid));
        CHECK(committed.IsReady() && committed.source.pageVisualEpoch > atlasEpoch);
        CHECK(cache.ResolveImageRef(SpriteImageRef::MakeSprite(st.textureGuid)).source.texture == MakeTexHandle(813u));
        independent.textureGuid = UINT64_C(0x8903);
        CHECK(cache.BeginStandaloneBatch().IsOk());
        CHECK(cache.PrepareStandaloneTexture(independent).Code() == ErrorCode::DuplicateKey);
    }
}

Result<Array<uint8_t>> ReadBinaryFile(const char* path, AllocatorContext alloc) noexcept {
    FILE* f = std::fopen(path, "rb");
    if (f == nullptr) {
        return Result<Array<uint8_t>>::Failure(
            Error{ErrorCode::IOError, StringView("P14.Test"), StringView("failed to open fixture file"), 0u});
    }
    if (std::fseek(f, 0, SEEK_END) != 0) {
        std::fclose(f);
        return Result<Array<uint8_t>>::Failure(
            Error{ErrorCode::IOError, StringView("P14.Test"), StringView("fseek failed"), 1u});
    }
    const long sz = std::ftell(f);
    if (sz < 0 || std::fseek(f, 0, SEEK_SET) != 0) {
        std::fclose(f);
        return Result<Array<uint8_t>>::Failure(
            Error{ErrorCode::IOError, StringView("P14.Test"), StringView("ftell failed"), 2u});
    }
    Array<uint8_t> buf(alloc);
    const size_t n = static_cast<size_t>(sz);
    if (n > 0u) {
        if (!buf.Reserve(n)) {
            std::fclose(f);
            return Result<Array<uint8_t>>::Failure(
                Error{ErrorCode::OutOfMemory, StringView("P14.Test"), StringView("file alloc failed"), 3u});
        }
        for (size_t i = 0u; i < n; ++i) {
            (void)buf.TryPushBack(0u);
        }
        if (std::fread(buf.Data(), 1u, n, f) != n) {
            std::fclose(f);
            return Result<Array<uint8_t>>::Failure(
                Error{ErrorCode::IOError, StringView("P14.Test"), StringView("fread short read"), 4u});
        }
    }
    std::fclose(f);
    return Result<Array<uint8_t>>(std::move(buf));
}

// =============================================================================
// Test 8 (Optional CLI): Real P09 Asset Baker NSM1 + NAT2 Binary Interop
// =============================================================================
void TestP09BinaryInterop(const char* nsm1Path, const char* nat2Path, AllocatorContext alloc) noexcept {
    Result<Array<uint8_t>> nsm1Bytes = ReadBinaryFile(nsm1Path, alloc);
    Result<Array<uint8_t>> nat2Bytes = ReadBinaryFile(nat2Path, alloc);
    CHECK(nsm1Bytes.IsOk() && nat2Bytes.IsOk());
    if (nsm1Bytes.IsErr() || nat2Bytes.IsErr()) {
        return;
    }

    Result<Nsm1Map> mapRes = ParseNsm1(nsm1Bytes.Value().AsSpan(), alloc);
    Result<Nat2Archive> natRes = ParseNat2(nat2Bytes.Value().AsSpan(), alloc);
    CHECK(mapRes.IsOk() && natRes.IsOk());
    if (mapRes.IsErr() || natRes.IsErr()) {
        return;
    }

    Result<BoundSpriteAtlas> boundRes =
        BindNsm1WithNat2(mapRes.Value(), &natRes.Value(), nat2Bytes.Value().AsSpan(), alloc);
    CHECK(boundRes.IsOk());
    if (boundRes.IsErr()) {
        return;
    }

    SpriteBindingCache cache;
    CHECK(cache.Initialize(alloc, 1u).IsOk());
    Array<rhi::TextureHandle> pageHandles(alloc);
    CHECK(pageHandles.Reserve(boundRes.Value().pageCount));
    for (uint32_t p = 0u; p < boundRes.Value().pageCount; ++p) {
        (void)pageHandles.TryPushBack(MakeTexHandle(900u + p));
    }
    CHECK(cache.CommitAtlasDirect(std::move(boundRes.Value()), 1u, pageHandles.AsSpan(), 1u).IsOk());

    // Verify P09-baked V05 sprite (GUID 0x0050000000000005, 100x60, pivot (0.25,0.5), crop (10,8,40,20), half-res CW)
    const SpriteResolveOutcome v05Out =
        cache.ResolveImageRef(SpriteImageRef::MakeSprite(UINT64_C(0x0050000000000005)));
    CHECK(v05Out.IsReady());
    if (v05Out.IsReady()) {
        CHECK(v05Out.source.rotated90CW);
        CHECK(v05Out.source.physW == 10u && v05Out.source.physH == 20u);
        SpriteStyle st{};
        st.useExplicitSize = true;
        st.explicitSize = Vec2(200.0f, 120.0f);
        st.flipX = true;
        SpriteGeometryOutput geom{};
        SpriteGeometryBudget budget{};
        CHECK(ExtractSpriteGeometry(v05Out.source, Transform2D::Identity(), st, budget, alloc, geom).IsOk());
        CHECK(geom.path == SpriteGeometryPath::IndexedMesh20B);
        CHECK(geom.vertices.Size() == 4u && geom.indices.Size() == 6u);
        CHECK(ApproxEq(geom.vertices[0].x, 30.0f) && ApproxEq(geom.vertices[0].y, -44.0f));
    }

    // Verify P09-baked L-shape tight contour sprite (GUID 0x0050000000000006)
    const SpriteResolveOutcome lOut = cache.ResolveImageRef(SpriteImageRef::MakeSprite(UINT64_C(0x0050000000000006)));
    CHECK(lOut.IsReady());
    if (lOut.IsReady()) {
        CHECK(lOut.source.contourVertices.Size() == 6u && lOut.source.contourIndices.Size() == 12u);
        CHECK(!IsPointInsideMesh(lOut.source.contourVertices, lOut.source.contourIndices, Vec2(6.0f, 6.0f)));
        SpriteStyle st{};
        st.drawMode = SpriteDrawMode::TightMesh;
        SpriteGeometryOutput geom{};
        SpriteGeometryBudget budget{};
        CHECK(ExtractSpriteGeometry(lOut.source, Transform2D::Identity(), st, budget, alloc, geom).IsOk());
        CHECK(geom.path == SpriteGeometryPath::IndexedMesh20B);
        CHECK(geom.vertices.Size() == 6u && geom.indices.Size() == 12u);

        // Reuse the cooked, non-convex contour, including remapping and chunk boundaries.
        CountingHeapAllocator heap;
        {
            SpriteExtractionScratch scratch;
            SpriteFramePlan plan{};
            ViewportExtractionDesc vp{};
            SpriteDrawRequest request{};
            request.image = SpriteImageRef::MakeSprite(UINT64_C(0x0050000000000006));
            request.style = st;
            request.style.pipeline = MakePipeHandle(1u);
            request.style.sampler = MakeSamplerHandle(1u);
            request.sourceOrder = SourceOrderKey{1u, 0u, 0u};
            auto extract = [&]() {
                return scratch.ExtractViewport(cache, vp, {}, Span<const SpriteDrawRequest>(&request, 1u), {},
                                               heap.Context(), plan);
            };
            CHECK(extract().IsOk());
            CHECK(plan.meshVertices.Size() == 6u && plan.meshIndices16.Size() == 12u);
            vp.maxVerticesPerSegment = 3u;
            vp.maxIndicesPerSegment = 3u;
            CHECK(extract().IsOk());
            CHECK(extract().IsOk());
            const size_t warm = heap.Calls();
            const size_t held = heap.LiveBytes();
            const float start = plan.meshVertices.IsEmpty() ? 0.0f : plan.meshVertices[0].x;
            for (uint32_t i = 1u; i <= 64u; ++i) {
                request.worldTransform = Transform2D::Translation(Vec2(static_cast<float>(i), 0.0f));
                CHECK(extract().IsOk());
                CHECK(plan.stats.totalVertices == 12u && plan.meshIndices16.Size() == 12u);
                CHECK(plan.segments.Size() == 4u && !plan.meshVertices.IsEmpty() &&
                      ApproxEq(plan.meshVertices[0].x, start + static_cast<float>(i)));
            }
            CHECK(warm == heap.Calls() && held == heap.LiveBytes());
            std::printf("P14 baked contour warm=%zu steady64=%zu live=%zu peak=%zu\n", warm, heap.Calls() - warm,
                        held, heap.PeakBytes());
        }
        CHECK(heap.LiveBytes() == 0u && heap.LiveAllocs() == 0u && heap.InvalidFrees() == 0u);
    }
}

} // namespace

int main(int argc, char** argv) {
    CountingHeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();
        TestWholeTextureCompatibility(alloc);
        TestStandaloneBatch(heap);
        TestNat2AndNsm1Format(alloc);
        TestV05ExactMathAndRepack(alloc);
        TestLateBindingAndCrossPageFallback(alloc);
        TestTightContourNineSliceAndTiled(alloc);
        TestV06SortingGroupsAndDualViewport(alloc);
        TestInstancedBatchAndGraphics2DSubmission(alloc);
        TestVerifierAuditRegressions(alloc);
        if (argc == 4 && std::strcmp(argv[1], "--p09-interop") == 0) {
            TestP09BinaryInterop(argv[2], argv[3], alloc);
        }
    }

    CHECK(heap.LiveAllocs() == 0u);
    CHECK(heap.LiveBytes() == 0u);
    CHECK(heap.InvalidFrees() == 0u);

    if (g_failures == 0u) {
        std::printf("PASS: P14 sprite extraction suite (%u checks, 0 failures, 0 leaks)\n", g_checks);
        return 0;
    }
    std::fprintf(stderr, "FAIL: P14 sprite extraction suite (%u failures out of %u checks)\n", g_failures, g_checks);
    return 1;
}
