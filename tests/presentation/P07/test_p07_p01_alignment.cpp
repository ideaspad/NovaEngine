// Compile-time & binary alignment verification between P07 (engine/asset/presentation_catalog.hpp)
// and P01 (engine/runtime_2d/presentation/contract/catalog.hpp).
// Note: engine/asset/ MUST NOT include engine/runtime_2d/; this test lives strictly in tests/presentation/P07/.
// Strictly zero-STL (ADR-0012 / P07 verify.py zero-std audit).

#include "catalog.hpp"
#include "presentation_catalog.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {

namespace p07 = nova::asset;
namespace p01 = nova::presentation::contract;

// 1:1 ABI width & layout alignment
static_assert(sizeof(p07::CatalogKind) == 2u && sizeof(p01::CatalogKind) == 2u);
static_assert(sizeof(p07::PrefabFieldValueType) == 2u && sizeof(p01::PrefabFieldType) == 2u);
static_assert(sizeof(p07::AssetGUID) == 8u && sizeof(p01::AssetGUID) == 8u);
static_assert(sizeof(p07::Uuid128) == 16u && sizeof(p01::EntityUUID) == 16u);
static_assert(sizeof(p07::Sha256Digest) == 32u && sizeof(p01::Sha256Digest) == 32u);

// 1:1 CatalogKind enum value alignment
static_assert(static_cast<uint16_t>(p07::CatalogKind::Unknown) == static_cast<uint16_t>(p01::CatalogKind::Invalid));
static_assert(static_cast<uint16_t>(p07::CatalogKind::TextureNrg1) ==
              static_cast<uint16_t>(p01::CatalogKind::TextureNrg1));
static_assert(static_cast<uint16_t>(p07::CatalogKind::AtlasNat2) == static_cast<uint16_t>(p01::CatalogKind::AtlasNat2));
static_assert(static_cast<uint16_t>(p07::CatalogKind::SpriteMap) ==
              static_cast<uint16_t>(p01::CatalogKind::SpriteMapNsm1));
static_assert(static_cast<uint16_t>(p07::CatalogKind::PrefabTree) ==
              static_cast<uint16_t>(p01::CatalogKind::PrefabTreeNptr));
static_assert(static_cast<uint16_t>(p07::CatalogKind::Material) == static_cast<uint16_t>(p01::CatalogKind::Material));
static_assert(static_cast<uint16_t>(p07::CatalogKind::Effect) == static_cast<uint16_t>(p01::CatalogKind::EffectNef1));
static_assert(static_cast<uint16_t>(p07::CatalogKind::Mesh) == static_cast<uint16_t>(p01::CatalogKind::Mesh));
static_assert(static_cast<uint16_t>(p07::CatalogKind::Spine) == static_cast<uint16_t>(p01::CatalogKind::SpineSpn1));

// 1:1 IsValidCatalogKind boundary alignment (0, 1..8, 9, UINT16_MAX)
static_assert(p07::IsValidCatalogKind(0u) == p01::IsValidCatalogKind(0u) && !p07::IsValidCatalogKind(0u));
static_assert(p07::IsValidCatalogKind(1u) == p01::IsValidCatalogKind(1u) && p07::IsValidCatalogKind(1u));
static_assert(p07::IsValidCatalogKind(2u) == p01::IsValidCatalogKind(2u) && p07::IsValidCatalogKind(2u));
static_assert(p07::IsValidCatalogKind(3u) == p01::IsValidCatalogKind(3u) && p07::IsValidCatalogKind(3u));
static_assert(p07::IsValidCatalogKind(4u) == p01::IsValidCatalogKind(4u) && p07::IsValidCatalogKind(4u));
static_assert(p07::IsValidCatalogKind(5u) == p01::IsValidCatalogKind(5u) && p07::IsValidCatalogKind(5u));
static_assert(p07::IsValidCatalogKind(6u) == p01::IsValidCatalogKind(6u) && p07::IsValidCatalogKind(6u));
static_assert(p07::IsValidCatalogKind(7u) == p01::IsValidCatalogKind(7u) && p07::IsValidCatalogKind(7u));
static_assert(p07::IsValidCatalogKind(8u) == p01::IsValidCatalogKind(8u) && p07::IsValidCatalogKind(8u));
static_assert(p07::IsValidCatalogKind(9u) == p01::IsValidCatalogKind(9u) && !p07::IsValidCatalogKind(9u));
static_assert(p07::IsValidCatalogKind(UINT16_MAX) == p01::IsValidCatalogKind(UINT16_MAX) &&
              !p07::IsValidCatalogKind(UINT16_MAX));

// 1:1 PrefabFieldValueType <-> PrefabFieldType enum alignment
static_assert(static_cast<uint16_t>(p07::PrefabFieldValueType::Bool) ==
              static_cast<uint16_t>(p01::PrefabFieldType::BoolU8));
static_assert(static_cast<uint16_t>(p07::PrefabFieldValueType::Int64) ==
              static_cast<uint16_t>(p01::PrefabFieldType::Int64));
static_assert(static_cast<uint16_t>(p07::PrefabFieldValueType::Float64) ==
              static_cast<uint16_t>(p01::PrefabFieldType::Float64));
static_assert(static_cast<uint16_t>(p07::PrefabFieldValueType::Utf8String) ==
              static_cast<uint16_t>(p01::PrefabFieldType::Utf8String));
static_assert(static_cast<uint16_t>(p07::PrefabFieldValueType::Vec4) ==
              static_cast<uint16_t>(p01::PrefabFieldType::RgbaF32));
static_assert(static_cast<uint16_t>(p07::PrefabFieldValueType::RefIndex) ==
              static_cast<uint16_t>(p01::PrefabFieldType::RefIndex));
static_assert(static_cast<uint16_t>(p07::PrefabFieldValueType::AssetRef) ==
              static_cast<uint16_t>(p01::PrefabFieldType::AssetRef));

// 1:1 NPAC v1 wire constants alignment
static_assert(p07::PresentationCatalog::kMajorVersion == p01::kNpacMajorVersion);
static_assert(p07::PresentationCatalog::kMinorVersion == p01::kNpacMinorVersion);
static_assert(p07::PresentationCatalog::kHeaderBytes == p01::kNpacHeaderBytes);
static_assert(p07::PresentationCatalog::kRecordBytes == p01::kNpacRecordBytes);

// 1:1 NBL1 envelope rule alignment across Unknown/Invalid and all valid kinds
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::Unknown) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::Invalid));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::TextureNrg1) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::TextureNrg1));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::AtlasNat2) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::AtlasNat2));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::SpriteMap) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::SpriteMapNsm1));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::PrefabTree) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::PrefabTreeNptr));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::Material) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::Material));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::Effect) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::EffectNef1));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::Mesh) == p01::RequiresNbl1Envelope(p01::CatalogKind::Mesh));
static_assert(p07::CatalogKindUsesNbl1(p07::CatalogKind::Spine) ==
              p01::RequiresNbl1Envelope(p01::CatalogKind::SpineSpn1));

// 1:1 Body version, header size & container limit alignment
static_assert(p07::Nat2AtlasView::kMaxPages == p01::kNat2MaxPages);
static_assert(p07::Nat2AtlasView::kMaxTiles == p01::kNat2MaxEntries);
static_assert(p07::SpriteMapView::kVersion == p01::kNsm1Version && p07::SpriteMapView::kVersion == 1u);
static_assert(p07::SpriteMapView::kHeaderBytes == p01::kNsm1HeaderBytes && p07::SpriteMapView::kHeaderBytes == 64u);
static_assert(p07::SpriteMapView::kRowStride == p01::kNsm1RowBytes && p07::SpriteMapView::kRowStride == 80u);
static_assert(p07::SpriteMapView::kMaxRows == p01::kNsm1MaxRows);
static_assert(p07::PrefabTreeView::kVersion == p01::kNptrVersion && p07::PrefabTreeView::kVersion == 1u);
static_assert(p07::PrefabTreeView::kHeaderBytes == p01::kNptrHeaderBytes && p07::PrefabTreeView::kHeaderBytes == 64u);
static_assert(p07::EffectBodyView::kVersion == p01::kNef1Version && p07::EffectBodyView::kVersion == 1u);
static_assert(p07::EffectBodyView::kHeaderBytes == p01::kNef1HeaderBytes && p07::EffectBodyView::kHeaderBytes == 144u);
static_assert(p07::EffectBodyView::kSourceSchema == p01::kNef1SourceSchema);
static_assert(p07::SpineManifestView::kVersion == 1u);
static_assert(p07::SpineManifestView::kHeaderBytes == 64u);
static_assert(p07::SpineManifestView::kPageRecordBytes == 24u);
static_assert(p07::SpineManifestView::kCapacityTableBytes == 32u);

// Constexpr GUID Hi/Lo packing alignment
static_assert(p07::MakeAssetGuid(2097152u, 0u) == p01::AssetGUID::FromHiLo(2097152u, 0u).value);
static_assert(p07::AssetGuidHigh(p07::MakeAssetGuid(0x12345678u, 0x9ABCDEF0u)) == 0x12345678u);
static_assert(p07::AssetGuidLow(p07::MakeAssetGuid(0x12345678u, 0x9ABCDEF0u)) == 0x9ABCDEF0u);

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
        printf("FAIL: P07<->P01 alignment: %s\n", label);
    }
}

struct FailingAllocator {
    nova::HeapAllocator* backing = nullptr;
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

    [[nodiscard]] nova::AllocatorContext Context() noexcept {
        return nova::AllocatorContext{this, &Alloc, &Free, instanceId};
    }
};

} // namespace

int main() {
    // 1. Runtime GUID & boundary cross-check between P01 and P07 (original checks preserved).
    const p01::AssetGUID p01Red = p01::AssetGUID::FromHiLo(2097152u, 0u);
    const p01::AssetGUID p01Green = p01::AssetGUID::FromHiLo(2097152u, 1u);
    const p07::AssetGUID p07Red = p07::MakeAssetGuid(2097152u, 0u);
    const p07::AssetGUID p07Green = p07::MakeAssetGuid(2097152u, 1u);
    Check(p01Red.value == p07Red && p01Green.value == p07Green && p07Red != p07Green,
          "GUID FromHiLo/MakeAssetGuid red/green alignment");

    const p01::AssetGUID p01Zero = p01::AssetGUID::FromHiLo(0u, 0u);
    const p01::AssetGUID p01Max = p01::AssetGUID::FromHiLo(UINT32_MAX, UINT32_MAX);
    const p01::AssetGUID p01SameLowA = p01::AssetGUID::FromHiLo(1u, 42u);
    const p01::AssetGUID p01SameLowB = p01::AssetGUID::FromHiLo(2u, 42u);
    Check(!p01Zero.IsValid() && p07::MakeAssetGuid(0u, 0u) == 0u, "zero GUID invalid in both P01 and P07");
    Check(p01Max.value == p07::MakeAssetGuid(UINT32_MAX, UINT32_MAX) && p01Max.IsValid(), "UINT64_MAX GUID alignment");
    Check(p01SameLowA.value == p07::MakeAssetGuid(1u, 42u) && p01SameLowB.value == p07::MakeAssetGuid(2u, 42u) &&
              p01SameLowA.value != p01SameLowB.value,
          "same-low different-high 64-bit GUID distinction");

    // 2. Mix64 Prefab EntityUUID derivation cross-check (empty, 1-site, multi-site, order-sensitive).
    const p07::Uuid128 p07Site3{0u, 3u};
    const p07::Uuid128 u7 = p07::DerivePrefabEntityUuid(7u, 41u, 0x0020000000000002ull, {&p07Site3, 1u}, {0u, 9u});
    const p01::EntityUUID p01Site3{0u, 3u};
    const p01::EntityUUID u1 =
        p01::DerivePrefabEntityUuid(7u, 41u, p01::AssetGUID{0x0020000000000002ull}, &p01Site3, 1u, p01::EntityUUID{0u, 9u});
    Check(u7.high == u1.high && u7.low == u1.low && !u7.IsZero(), "1-site DerivePrefabEntityUuid exact alignment");

    const p07::Uuid128 u7Empty = p07::DerivePrefabEntityUuid(7u, 41u, 0x0020000000000002ull, {}, {1u, 9u});
    const p01::EntityUUID u1Empty =
        p01::DerivePrefabEntityUuid(7u, 41u, p01::AssetGUID{0x0020000000000002ull}, nullptr, 0u, p01::EntityUUID{1u, 9u});
    Check(u7Empty.high == u1Empty.high && u7Empty.low == u1Empty.low, "empty-site DerivePrefabEntityUuid alignment");

    const p07::Uuid128 p07Chain[3] = {{1u, 10u}, {2u, 20u}, {3u, 30u}};
    const p01::EntityUUID p01Chain[3] = {{1u, 10u}, {2u, 20u}, {3u, 30u}};
    const p07::Uuid128 p07ChainRev[3] = {{3u, 30u}, {2u, 20u}, {1u, 10u}};
    const p07::Uuid128 u7Multi =
        p07::DerivePrefabEntityUuid(99u, 1001u, 0x00AA000000000005ull, {p07Chain, 3u}, {5u, 6u});
    const p01::EntityUUID u1Multi = p01::DerivePrefabEntityUuid(
        99u, 1001u, p01::AssetGUID{0x00AA000000000005ull}, p01Chain, 3u, p01::EntityUUID{5u, 6u});
    const p07::Uuid128 u7MultiRev =
        p07::DerivePrefabEntityUuid(99u, 1001u, 0x00AA000000000005ull, {p07ChainRev, 3u}, {5u, 6u});
    Check(u7Multi.high == u1Multi.high && u7Multi.low == u1Multi.low && u7Multi != u7MultiRev,
          "multi-site DerivePrefabEntityUuid alignment and order sensitivity");

    // 3. SHA-256 implementation cross-check between P07 and P01 (empty, short, multi-block).
    {
        const uint8_t emptyVec[1] = {0u};
        const p07::Sha256Digest d7Empty = p07::ComputeSha256(p07::Bytes{emptyVec, 0u});
        p01::Sha256Hasher h1Empty;
        const p01::Sha256Digest d1Empty = h1Empty.Finish();
        Check(memcmp(d7Empty.bytes, d1Empty.bytes, 32u) == 0 && !d7Empty.IsZero(), "SHA-256 empty vector alignment");

        const uint8_t abc[3] = {'a', 'b', 'c'};
        const p07::Sha256Digest d7Abc = p07::ComputeSha256(p07::Bytes{abc, 3u});
        p01::Sha256Hasher h1Abc;
        h1Abc.Update(abc, 3u);
        const p01::Sha256Digest d1Abc = h1Abc.Finish();
        Check(memcmp(d7Abc.bytes, d1Abc.bytes, 32u) == 0, "SHA-256 'abc' vector alignment");

        uint8_t multiBlock[160]{};
        for (size_t i = 0u; i < sizeof(multiBlock); ++i) {
            multiBlock[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
        }
        const p07::Sha256Digest d7Multi = p07::ComputeSha256(p07::Bytes{multiBlock, sizeof(multiBlock)});
        p01::Sha256Hasher h1Multi;
        h1Multi.Update(multiBlock, sizeof(multiBlock));
        const p01::Sha256Digest d1Multi = h1Multi.Finish();
        Check(memcmp(d7Multi.bytes, d1Multi.bytes, 32u) == 0, "SHA-256 multi-block alignment");
    }

    // 4. NBL1 envelope unwrap positive & negative cross-check between P07 and P01.
    {
        const uint8_t validNbl[6] = {'N', 'B', 'L', '1', 0xAAu, 0x55u};
        const uint8_t* p01Body = nullptr;
        size_t p01BodyBytes = 0u;
        p01::FirstError p01Err{};
        const bool p01Ok = p01::UnwrapNbl1Envelope(validNbl, sizeof(validNbl), p01Body, p01BodyBytes, p01Err);
        const nova::Result<p07::Bytes> p07Ok = p07::UnwrapNbl1Envelope(p07::Bytes{validNbl, sizeof(validNbl)});
        Check(p01Ok && p07Ok.IsOk() && p01BodyBytes == 2u && p07Ok.Value().Size() == 2u &&
                  p01Body[0] == p07Ok.Value()[0] && p01Body[1] == p07Ok.Value()[1],
              "NBL1 valid unwrap alignment");

        const uint8_t hdrOnly[4] = {'N', 'B', 'L', '1'};
        Check(!p01::UnwrapNbl1Envelope(hdrOnly, sizeof(hdrOnly), p01Body, p01BodyBytes, p01Err) &&
                  p07::UnwrapNbl1Envelope(p07::Bytes{hdrOnly, sizeof(hdrOnly)}).IsErr(),
              "NBL1 empty body rejected by both P01 and P07");

        const uint8_t badMagic[6] = {'N', 'P', 'A', 'C', 1u, 2u};
        Check(!p01::UnwrapNbl1Envelope(badMagic, sizeof(badMagic), p01Body, p01BodyBytes, p01Err) &&
                  p07::UnwrapNbl1Envelope(p07::Bytes{badMagic, sizeof(badMagic)}).IsErr(),
              "NBL1 bad magic rejected by both P01 and P07");
    }

    // 5. NPAC v1 empty catalog wire cross-check + OOM/0-leak check.
    {
        nova::HeapAllocator heap;
        uint8_t emptyWire[p01::kNpacHeaderBytes]{};
        p01::NpacHeader hdr{};
        p01::EncodeNpacHeader(hdr, emptyWire);

        p01::NpacValidatedView p01View{};
        p01::FirstError p01Err{};
        p01::NpacValidateOptions strictOpts{};
        strictOpts.allowEmpty = false;
        p07::CatalogLimits strictLimits{};
        strictLimits.allowEmptyCatalog = false;
        Check(!p01::ValidateNpacCatalog(emptyWire, sizeof(emptyWire), strictOpts, p01View, p01Err) &&
                  p07::PresentationCatalog::Parse(heap.Context(), p07::Bytes{emptyWire, sizeof(emptyWire)}, false, 0u,
                                                  strictLimits)
                      .IsErr(),
              "empty NPAC rejected when allowEmpty=false in both P01 and P07");

        p01::NpacValidateOptions allowOpts{};
        allowOpts.allowEmpty = true;
        allowOpts.verifyPayloadSize = true;
        allowOpts.totalPayloadBytes = 0u;
        p07::CatalogLimits allowLimits{};
        allowLimits.allowEmptyCatalog = true;
        Check(p01::ValidateNpacCatalog(emptyWire, sizeof(emptyWire), allowOpts, p01View, p01Err),
              "empty NPAC accepted by P01 when allowEmpty=true");
        {
            const nova::Result<p07::PresentationCatalog> parsed = p07::PresentationCatalog::Parse(
                heap.Context(), p07::Bytes{emptyWire, sizeof(emptyWire)}, true, 0u, allowLimits);
            Check(parsed.IsOk() && parsed.Value().Records().Size() == 0u && parsed.Value().TotalPayloadBytes() == 0u,
                  "empty NPAC accepted by P07 when allowEmptyCatalog=true");
        }

        // Non-zero trailing payload with empty catalog rejected by both.
        allowOpts.totalPayloadBytes = 1u;
        Check(!p01::ValidateNpacCatalog(emptyWire, sizeof(emptyWire), allowOpts, p01View, p01Err) &&
                  p07::PresentationCatalog::Parse(heap.Context(), p07::Bytes{emptyWire, sizeof(emptyWire)}, true, 1u,
                                                  allowLimits)
                      .IsErr(),
              "empty NPAC with non-zero payload rejected by both P01 and P07");

        // Version mismatch rejected by both.
        uint8_t badVerWire[p01::kNpacHeaderBytes]{};
        p01::NpacHeader badVerHdr{};
        badVerHdr.major = 2u;
        p01::EncodeNpacHeader(badVerHdr, badVerWire);
        allowOpts.totalPayloadBytes = 0u;
        Check(!p01::ValidateNpacCatalog(badVerWire, sizeof(badVerWire), allowOpts, p01View, p01Err) &&
                  p01Err.code == p01::ContractError::VersionMismatch &&
                  p07::PresentationCatalog::Parse(heap.Context(), p07::Bytes{badVerWire, sizeof(badVerWire)}, true, 0u,
                                                  allowLimits)
                          .Code() == nova::ErrorCode::VersionMismatch,
              "NPAC major version mismatch returns VersionMismatch in both P01 and P07");

        // OOM during catalog parse with records fails cleanly with 0 leaks.
        uint8_t oneRecWire[p01::kNpacHeaderBytes + p01::kNpacRecordBytes + 4u]{};
        p01::NpacHeader oneHdr{};
        oneHdr.recordCount = 1u;
        oneHdr.edgeCount = 0u;
        oneHdr.rootCount = 1u;
        p01::EncodeNpacHeader(oneHdr, oneRecWire);
        p01::NpacRecord rec{};
        rec.guid = p01::AssetGUID::FromHiLo(1u, 1u);
        rec.kind = p01::CatalogKind::TextureNrg1;
        rec.bodyVersion = 1u;
        rec.contentVersion = 1u;
        rec.payloadOffset = 0u;
        rec.payloadBytes = 16u;
        p01::EncodeNpacRecord(rec, oneRecWire + p01::kNpacHeaderBytes);
        p01::WriteLe32(oneRecWire + p01::kNpacHeaderBytes + p01::kNpacRecordBytes, 0u);
        FailingAllocator oom{&heap, 0u, nova::NextAllocatorInstanceId()};
        const nova::Result<p07::PresentationCatalog> oomRes = p07::PresentationCatalog::Parse(
            oom.Context(), p07::Bytes{oneRecWire, sizeof(oneRecWire)}, true, 16u, strictLimits);
        Check(oomRes.IsErr() && oomRes.Code() == nova::ErrorCode::OutOfMemory,
              "P07 Parse fails cleanly with OutOfMemory under OOM allocator");
        Check(heap.ActiveBytes() == 0u && heap.ActiveCount() == 0u, "0 leaks after P07<->P01 catalog & OOM checks");
    }

    if (gFailures != 0u) {
        printf("NOVA_P07_P01_ALIGNMENT FAIL (%llu failures / %llu checks)\n",
               static_cast<unsigned long long>(gFailures), static_cast<unsigned long long>(gChecks));
        return 1;
    }

    printf("NOVA_P07_P01_ALIGNMENT PASS (checks=%llu leaks=0)\n", static_cast<unsigned long long>(gChecks));
    return 0;
}
