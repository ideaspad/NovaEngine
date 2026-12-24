// Standalone public header purity & ABI/boundary/OOM probe for P14 (ADR-0012 zero-STL).
// Verifies all P14 public sprite headers compile cleanly with zero STL containers, -fno-exceptions, -fno-rtti,
// strict ABI/layout/enum/wire invariants, overflow-safe counters, negative inputs, OOM rollback, and 0 leaks.

#include "sprite_types.hpp"
#include "sprite_map_format.hpp"
#include "sprite_binding_cache.hpp"
#include "sprite_geometry.hpp"
#include "sprite_extractor.hpp"

#include <limits>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

namespace {

using namespace nova;
using namespace nova::presentation::sprites;

// -----------------------------------------------------------------------------
// Compile-time ABI, Enum, Wire-Format & Geometry Layout Invariants
// -----------------------------------------------------------------------------

static_assert(sizeof(SpriteImageTag) == 1u && std::is_same_v<std::underlying_type_t<SpriteImageTag>, uint8_t>);
static_assert(sizeof(SpriteDrawMode) == 1u && std::is_same_v<std::underlying_type_t<SpriteDrawMode>, uint8_t>);
static_assert(sizeof(SpriteTileMode) == 1u && std::is_same_v<std::underlying_type_t<SpriteTileMode>, uint8_t>);
static_assert(sizeof(SpriteSortMode) == 1u && std::is_same_v<std::underlying_type_t<SpriteSortMode>, uint8_t>);
static_assert(sizeof(SpriteMaskInteraction) == 1u &&
              std::is_same_v<std::underlying_type_t<SpriteMaskInteraction>, uint8_t>);
static_assert(sizeof(SpriteAnchorMode) == 1u && std::is_same_v<std::underlying_type_t<SpriteAnchorMode>, uint8_t>);
static_assert(sizeof(SpriteGeometryPath) == 1u && std::is_same_v<std::underlying_type_t<SpriteGeometryPath>, uint8_t>);
static_assert(sizeof(SpriteRequestState) == 1u && std::is_same_v<std::underlying_type_t<SpriteRequestState>, uint8_t>);
static_assert(sizeof(SpriteBatchBreakReason) == 1u &&
              std::is_same_v<std::underlying_type_t<SpriteBatchBreakReason>, uint8_t> &&
              static_cast<size_t>(SpriteBatchBreakReason::Count) == 15u);

static_assert(kNat2HeaderBytes == 20u && kNat2PageRecordBytes == 16u && kNat2TileRecordBytes == 20u);
static_assert(kNsm1HeaderBytes == 64u && kNsm1RowBytes == 80u && kNsm1FormatVersion == 1u);
static_assert(kNbl1EnvelopeBytes == 4u && kSha256DigestBytes == 32u);

static_assert(std::is_trivially_copyable_v<SourceOrderKey> && std::is_standard_layout_v<SourceOrderKey> &&
              sizeof(SourceOrderKey) == 16u);
static_assert(std::is_trivially_copyable_v<MappedSourceVertex> && std::is_standard_layout_v<MappedSourceVertex> &&
              sizeof(MappedSourceVertex) == 16u);
static_assert(std::is_trivially_copyable_v<SpriteMeshChunk> && std::is_standard_layout_v<SpriteMeshChunk> &&
              sizeof(SpriteMeshChunk) == 16u);
static_assert(std::is_trivially_copyable_v<Nat2PageDesc> && std::is_standard_layout_v<Nat2PageDesc> &&
              sizeof(Nat2PageDesc) == 12u);
static_assert(std::is_trivially_copyable_v<Nat2TileDesc> && std::is_standard_layout_v<Nat2TileDesc> &&
              sizeof(Nat2TileDesc) == 24u);
static_assert(std::is_trivially_copyable_v<Nsm1Header> && std::is_standard_layout_v<Nsm1Header> &&
              sizeof(Nsm1Header) == 64u);
static_assert(std::is_trivially_copyable_v<Nsm1SpriteRow> && std::is_standard_layout_v<Nsm1SpriteRow> &&
              sizeof(Nsm1SpriteRow) == 80u);
static_assert(std::is_trivially_copyable_v<Sha256Digest> && std::is_standard_layout_v<Sha256Digest> &&
              sizeof(Sha256Digest) == 32u);
static_assert(std::is_trivially_copyable_v<SpriteImageRef> && std::is_standard_layout_v<SpriteImageRef>);
static_assert(std::is_trivially_copyable_v<SpriteStyle> && std::is_standard_layout_v<SpriteStyle>);
static_assert(std::is_trivially_copyable_v<SpriteTicket> && std::is_standard_layout_v<SpriteTicket>);
static_assert(std::is_trivially_copyable_v<SpriteQueryResult> && std::is_standard_layout_v<SpriteQueryResult>);
static_assert(std::is_trivially_copyable_v<SpriteInstanceInput> && std::is_standard_layout_v<SpriteInstanceInput>);
static_assert(std::is_trivially_copyable_v<SpriteGeometryBudget> && std::is_standard_layout_v<SpriteGeometryBudget>);
static_assert(std::is_trivially_copyable_v<NineSliceAxisLayout> && std::is_standard_layout_v<NineSliceAxisLayout>);
static_assert(std::is_trivially_copyable_v<BoundSpriteEntry> && std::is_standard_layout_v<BoundSpriteEntry>);
static_assert(std::is_trivially_copyable_v<SortingGroupDesc> && std::is_trivially_copyable_v<ViewportExtractionDesc> &&
              std::is_trivially_copyable_v<SpriteDrawRequest>);
static_assert(!std::is_copy_constructible_v<SpriteBindingCache> && !std::is_copy_assignable_v<SpriteBindingCache>);

uint64_t gChecks = 0u;
uint64_t gFailures = 0u;

void Check(bool condition, const char* label) noexcept {
    if (gChecks < UINT64_MAX) {
        ++gChecks;
    }
    if (!condition) {
        if (gFailures < UINT64_MAX) {
            ++gFailures;
        }
        printf("FAIL: P14 purity: %s\n", label);
    }
}

struct FailingAllocator {
    HeapAllocator* backing = nullptr;
    uint64_t remainingSuccesses = 0u;
    uint64_t instanceId = 0u;

    static void* Alloc(void* state, size_t sizeBytes, size_t alignment) noexcept {
        FailingAllocator* self = static_cast<FailingAllocator*>(state);
        if (self->remainingSuccesses == 0u) {
            return nullptr;
        }
        --self->remainingSuccesses;
        return self->backing->Allocate(sizeBytes, alignment);
    }

    static bool Free(void* state, void* ptr, size_t sizeBytes, size_t alignment) noexcept {
        FailingAllocator* self = static_cast<FailingAllocator*>(state);
        return self->backing->Deallocate(ptr, sizeBytes, alignment);
    }

    [[nodiscard]] AllocatorContext Context() noexcept {
        return AllocatorContext{this, &Alloc, &Free, instanceId};
    }
};

} // namespace

int main() {
    // 1. Original baseline SpriteImageRef validation probe (preserved).
    const SpriteImageRef ref = SpriteImageRef::MakeSprite(UINT64_C(0x0020000000000001));
    Check(ValidateSpriteImageRef(ref).IsOk(), "ValidateSpriteImageRef valid sprite");

    // 2. Negative SpriteImageRef boundaries (None, invalid tag, zero GUID, bad UV, forbidden explicit UV).
    {
        const float kNaN = std::numeric_limits<float>::quiet_NaN();
        const float kInf = std::numeric_limits<float>::infinity();
        Check(ValidateSpriteImageRef(SpriteImageRef{}).IsErr(), "None tag rejected");
        Check(ValidateSpriteImageRef(SpriteImageRef{static_cast<SpriteImageTag>(99u), 1u}).IsErr(),
              "out-of-range SpriteImageTag rejected");
        Check(ValidateSpriteImageRef(SpriteImageRef::MakeSprite(0u)).IsErr(), "zero Sprite GUID rejected");
        Check(ValidateSpriteImageRef(SpriteImageRef::MakeTexture(0u)).IsErr(), "zero Texture GUID rejected");
        Check(ValidateSpriteImageRef(SpriteImageRef::MakeTextureRegion(1u, 0.5f, 0.0f, 0.5f, 1.0f)).IsErr(),
              "degenerate TextureRegion u0==u1 rejected");
        Check(ValidateSpriteImageRef(SpriteImageRef::MakeTextureRegion(1u, -0.1f, 0.0f, 1.0f, 1.0f)).IsErr(),
              "negative TextureRegion UV rejected");
        Check(ValidateSpriteImageRef(SpriteImageRef::MakeTextureRegion(1u, 0.0f, 0.0f, 1.1f, 1.0f)).IsErr(),
              "out-of-range >1 TextureRegion UV rejected");
        Check(ValidateSpriteImageRef(SpriteImageRef::MakeTextureRegion(1u, kNaN, 0.0f, 1.0f, 1.0f)).IsErr(),
              "NaN TextureRegion UV rejected");
        Check(ValidateSpriteImageRef(SpriteImageRef::MakeTextureRegion(1u, 0.0f, 0.0f, kInf, 1.0f)).IsErr(),
              "Inf TextureRegion UV rejected");

        SpriteImageRef badTex = SpriteImageRef::MakeTexture(1u);
        badTex.hasExplicitUvRegion = true;
        Check(ValidateSpriteImageRef(badTex).IsErr(), "Texture with explicit UV rejected");

        SpriteImageRef missingUv = SpriteImageRef::MakeTextureRegion(1u, 0.0f, 0.0f, 1.0f, 1.0f);
        missingUv.hasExplicitUvRegion = false;
        Check(ValidateSpriteImageRef(missingUv).IsErr(), "TextureRegion without explicit UV flag rejected");
    }

    // 3. Checked scaled dimension & binary decoder negative probes.
    {
        const Result<uint32_t> half40 = ComputeScaledAtlasDimension(40u, 1u, 2u);
        Check(half40.IsOk() && half40.Value() == 20u, "ComputeScaledAtlasDimension 40 * 1/2 == 20");
        const Result<uint32_t> minClamp = ComputeScaledAtlasDimension(1u, 1u, 8u);
        Check(minClamp.IsOk() && minClamp.Value() == 1u, "ComputeScaledAtlasDimension min-clamps to 1");
        Check(ComputeScaledAtlasDimension(40u, 1u, 0u).IsErr(), "ComputeScaledAtlasDimension scaleDen==0 rejected");
        Check(ComputeScaledAtlasDimension(40u, 0u, 2u).IsErr(), "ComputeScaledAtlasDimension scaleNum==0 rejected");
        Check(ComputeScaledAtlasDimension(0u, 1u, 2u).IsErr(), "ComputeScaledAtlasDimension logicalDim==0 rejected");

        HeapAllocator heap;
        const uint8_t garbage[8] = {'B', 'A', 'D', '!', 1u, 2u, 3u, 4u};
        Check(ParseNat2(Span<const uint8_t>{}, heap.Context()).IsErr(), "ParseNat2 empty rejected");
        Check(ParseNat2(Span<const uint8_t>(garbage, sizeof(garbage)), heap.Context()).IsErr(),
              "ParseNat2 bad magic rejected");
        Check(ParseNsm1(Span<const uint8_t>{}, heap.Context()).IsErr(), "ParseNsm1 empty rejected");
        Check(ParseNsm1(Span<const uint8_t>(garbage, sizeof(garbage)), heap.Context()).IsErr(),
              "ParseNsm1 bad magic rejected");
        Check(heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u, "0 leaks after decoder negative probes");
    }

    // 4. SpriteBindingCache standalone batch rollback, OOM fail-closed, and SpriteExtractor atomic error preservation.
    {
        HeapAllocator heap;
        {
            SpriteBindingCache cache;
            Check(cache.Initialize(heap.Context(), 1u).IsOk(), "SpriteBindingCache::Initialize succeeds");

            StandaloneTextureDesc tex{};
            tex.textureGuid = UINT64_C(0x0020000000000010);
            tex.variant = 0u;
            tex.width = 64u;
            tex.height = 64u;
            tex.texture = rhi::MakeHandle<rhi::TextureTag>(1u, 1u, 1u);
            tex.contentVersion = 1u;
            tex.deviceEpoch = 1u;
            Check(cache.RegisterStandaloneTexture(tex).IsOk(), "RegisterStandaloneTexture valid texture");

            // Rollback batch leaves previously committed standalone binding untouched.
            Check(cache.BeginStandaloneBatch().IsOk(), "BeginStandaloneBatch succeeds");
            Check(cache.PrepareStandaloneRemoval(tex.textureGuid, 0u).IsOk(), "PrepareStandaloneRemoval succeeds");
            cache.RollbackStandaloneBatch();
            const SpriteResolveOutcome resolved =
                cache.ResolveImageRef(SpriteImageRef::MakeTexture(tex.textureGuid, 0u));
            Check(resolved.IsReady() && resolved.source.sourceWidth == 64u,
                  "RollbackStandaloneBatch preserves committed texture");

            // ExtractViewport with invalid viewport (0 texture slots) preserves outPlan atomically.
            SpriteFramePlan plan{};
            ViewportExtractionDesc badVp{};
            badVp.maxTextureSlots = 0u;
            const SpriteBatchSubmitResult badExtract = SpriteExtractor::ExtractViewport(
                cache, badVp, Span<const SortingGroupDesc>{}, Span<const SpriteDrawRequest>{},
                Span<const SpriteInstancedBatchRequest>{}, heap.Context(), plan);
            Check(!badExtract.IsOk() && plan.segments.Size() == 0u,
                  "ExtractViewport rejects maxTextureSlots==0 atomically");

            // OOM allocator during standalone texture registration fails cleanly without leaking.
            FailingAllocator oom{&heap, 0u, NextAllocatorInstanceId()};
            SpriteBindingCache oomCache;
            Check(oomCache.Initialize(oom.Context(), 1u).IsOk(), "oomCache Initialize (no upfront alloc)");
            Check(oomCache.RegisterStandaloneTexture(tex).IsErr(), "oomCache RegisterStandaloneTexture fails on OOM");
        }
        Check(heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u, "0 leaks after SpriteBindingCache & OOM checks");
    }

    if (gFailures != 0u) {
        printf("FAIL: P14 public header purity probe (%llu/%llu checks, %llu failures)\n",
               static_cast<unsigned long long>(gChecks - gFailures), static_cast<unsigned long long>(gChecks),
               static_cast<unsigned long long>(gFailures));
        return 1;
    }
    printf("PASS: P14 public header purity probe (%llu/%llu checks, 0 failures, 0 leaks)\n",
           static_cast<unsigned long long>(gChecks), static_cast<unsigned long long>(gChecks));
    return 0;
}
