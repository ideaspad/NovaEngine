#include "presentation_catalog.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

using namespace nova;
using namespace nova::asset;

unsigned g_checks = 0u;
unsigned g_groups = 0u;

void Check(bool ok, const char* expr, int line) {
    ++g_checks;
    if (!ok) {
        fprintf(stderr, "P07 FAILED at line %d: %s\n", line, expr);
        exit(1);
    }
}
#define NOVA_CHECK(x) Check(bool(x), #x, __LINE__)

template <class T>
T Must(Result<T> res, int line) {
    ++g_checks;
    if (!res) {
        const Error& e = res.GetError();
        fprintf(stderr, "P07 ERROR at line %d: code=%u pos=%u msg=%.*s\n", line, unsigned(e.code), e.position,
                int(e.message.Size()), e.message.Data());
        exit(1);
    }
    return std::move(res.Value());
}
#define NOVA_GET(x) Must((x), __LINE__)

void PassGroup(const char* name) {
    ++g_groups;
    printf("P07 %s PASS\n", name);
}

// ============================================================================
// Little-Endian Binary Builders (zero STL)
// ============================================================================

void PushBytes(Array<uint8_t>& out, const void* data, size_t len) {
    if (len == 0u) {
        return;
    }
    const size_t need = out.Size() + len;
    if (need > out.Capacity()) {
        size_t cap = out.Capacity() ? out.Capacity() * 2u : 64u;
        while (cap < need) {
            cap *= 2u;
        }
        NOVA_CHECK(out.Reserve(cap));
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0u; i < len; ++i) {
        NOVA_CHECK(out.TryPushBack(p[i]));
    }
}

void PushU8(Array<uint8_t>& out, uint8_t v) {
    PushBytes(out, &v, 1u);
}

void PushU16(Array<uint8_t>& out, uint16_t v) {
    const uint8_t b[2] = {uint8_t(v & 0xFFu), uint8_t((v >> 8u) & 0xFFu)};
    PushBytes(out, b, 2u);
}

void PushU32(Array<uint8_t>& out, uint32_t v) {
    const uint8_t b[4] = {uint8_t(v & 0xFFu), uint8_t((v >> 8u) & 0xFFu), uint8_t((v >> 16u) & 0xFFu),
                          uint8_t((v >> 24u) & 0xFFu)};
    PushBytes(out, b, 4u);
}

void PushI32(Array<uint8_t>& out, int32_t v) {
    uint32_t raw = 0u;
    memcpy(&raw, &v, 4u);
    PushU32(out, raw);
}

void PushU64(Array<uint8_t>& out, uint64_t v) {
    PushU32(out, uint32_t(v & 0xFFFFFFFFu));
    PushU32(out, uint32_t(v >> 32u));
}

void PushF32(Array<uint8_t>& out, float v) {
    uint32_t raw = 0u;
    memcpy(&raw, &v, 4u);
    PushU32(out, raw);
}

void PatchU32(Array<uint8_t>& out, size_t offset, uint32_t v) {
    NOVA_CHECK(offset + 4u <= out.Size());
    out.Data()[offset + 0u] = uint8_t(v & 0xFFu);
    out.Data()[offset + 1u] = uint8_t((v >> 8u) & 0xFFu);
    out.Data()[offset + 2u] = uint8_t((v >> 16u) & 0xFFu);
    out.Data()[offset + 3u] = uint8_t((v >> 24u) & 0xFFu);
}

bool DigestEqualsHex(const Sha256Digest& digest, const char* expectedHex) {
    char actual[64]{};
    FormatSha256Hex(digest, actual);
    return strlen(expectedHex) == 64u && memcmp(actual, expectedHex, 64u) == 0;
}

Array<uint8_t> CloneBytes(AllocatorContext a, Bytes src) {
    Array<uint8_t> out(a);
    PushBytes(out, src.Data(), src.Size());
    return out;
}

Array<uint8_t> WrapNbl1(AllocatorContext a, Bytes body) {
    Array<uint8_t> out(a);
    PushBytes(out, "NBL1", 4u);
    PushBytes(out, body.Data(), body.Size());
    return out;
}

Array<uint8_t> MakeNrg1Solid(AllocatorContext a, uint16_t w, uint16_t h, uint8_t r, uint8_t g, uint8_t b, uint8_t al) {
    Array<uint8_t> out(a);
    PushBytes(out, "NRG1", 4u);
    PushU16(out, w);
    PushU16(out, h);
    const uint32_t px = uint32_t(w) * uint32_t(h);
    const uint8_t rgba[4] = {r, g, b, al};
    for (uint32_t i = 0u; i < px; ++i) {
        PushBytes(out, rgba, 4u);
    }
    return out;
}

Array<uint8_t> MakeNmt1Body(AllocatorContext a, uint16_t version, uint32_t tag) {
    Array<uint8_t> out(a);
    PushBytes(out, "NMT1", 4u);
    PushU16(out, version);
    PushU16(out, 0u);
    PushU32(out, 16u);
    PushU32(out, tag);
    return out;
}

struct BuildRecordInput {
    AssetGUID guid = 0u;
    uint32_t variant = 0u;
    CatalogKind kind = CatalogKind::TextureNrg1;
    uint16_t bodyVersion = 1u;
    AssetVersion contentVersion = 1u;
    Bytes wirePayload{};
    const uint32_t* edges = nullptr;
    uint32_t edgeCount = 0u;
};

struct BuiltCatalog {
    Array<uint8_t> catalogBytes;
    Array<uint8_t> payloadBlob;
};

BuiltCatalog BuildNpac(AllocatorContext a, Span<const BuildRecordInput> records, Span<const uint32_t> roots) {
    BuiltCatalog result{Array<uint8_t>(a), Array<uint8_t>(a)};
    uint32_t totalEdges = 0u;
    for (size_t i = 0u; i < records.Size(); ++i) {
        totalEdges += records[i].edgeCount;
    }

    // Header (32 B)
    PushBytes(result.catalogBytes, "NPAC", 4u);
    PushU16(result.catalogBytes, 1u);
    PushU16(result.catalogBytes, 0u);
    PushU32(result.catalogBytes, 0u);
    PushU32(result.catalogBytes, uint32_t(records.Size()));
    PushU32(result.catalogBytes, totalEdges);
    PushU32(result.catalogBytes, uint32_t(roots.Size()));
    PushU32(result.catalogBytes, 0u);
    PushU32(result.catalogBytes, 0u);

    // Records (80 B each) + contiguous payload blob
    uint32_t edgeCursor = 0u;
    uint64_t payloadCursor = 0u;
    for (size_t i = 0u; i < records.Size(); ++i) {
        const BuildRecordInput& rec = records[i];
        const Sha256Digest sha = ComputeSha256(rec.wirePayload);
        PushU64(result.catalogBytes, rec.guid);
        PushU32(result.catalogBytes, rec.variant);
        PushU16(result.catalogBytes, uint16_t(rec.kind));
        PushU16(result.catalogBytes, rec.bodyVersion);
        PushU64(result.catalogBytes, rec.contentVersion);
        PushU64(result.catalogBytes, payloadCursor);
        PushU32(result.catalogBytes, uint32_t(rec.wirePayload.Size()));
        PushU32(result.catalogBytes, edgeCursor);
        PushU32(result.catalogBytes, rec.edgeCount);
        PushU32(result.catalogBytes, 0u);
        PushBytes(result.catalogBytes, sha.bytes, 32u);

        PushBytes(result.payloadBlob, rec.wirePayload.Data(), rec.wirePayload.Size());
        payloadCursor += uint64_t(rec.wirePayload.Size());
        edgeCursor += rec.edgeCount;
    }

    // Edges (4 B each)
    for (size_t i = 0u; i < records.Size(); ++i) {
        for (uint32_t j = 0u; j < records[i].edgeCount; ++j) {
            PushU32(result.catalogBytes, records[i].edges[j]);
        }
    }

    // Roots (4 B each)
    for (size_t r = 0u; r < roots.Size(); ++r) {
        PushU32(result.catalogBytes, roots[r]);
    }
    return result;
}

// ============================================================================
// Group 1: Empty Catalog & Canonical 200-Byte NPAC v1 Vector (asset-catalog.md §5)
// ============================================================================
void TestEmptyAndTwoTextureVector(AllocatorContext a) {
    // 1a. Explicit 32B empty catalog (P00.a catalog_empty.json)
    Array<uint8_t> emptyNpac(a);
    PushBytes(emptyNpac, "NPAC", 4u);
    PushU16(emptyNpac, 1u);
    PushU16(emptyNpac, 0u);
    for (int i = 0; i < 6; ++i) {
        PushU32(emptyNpac, 0u);
    }
    NOVA_CHECK(emptyNpac.Size() == 32u);
    NOVA_CHECK(DigestEqualsHex(ComputeSha256(emptyNpac.AsSpan()),
                               "a59dd15094e5085e1ab7aefb492ddc9f8c18be2b76d53a441b002f980e2dcfd7"));
    // Rejected by default (allowEmptyCatalog = false)
    CatalogDiagnostic diag{};
    NOVA_CHECK(!PresentationCatalog::Parse(a, emptyNpac.AsSpan(), true, 0u, {}, &diag));
    NOVA_CHECK(diag.layer == CatalogErrorLayer::Header);
    // Accepted when explicitly opted in for V00 empty-catalog path
    CatalogLimits emptyLimits{};
    emptyLimits.allowEmptyCatalog = true;
    const auto emptyCat = NOVA_GET(PresentationCatalog::Parse(a, emptyNpac.AsSpan(), true, 0u, emptyLimits, &diag));
    NOVA_CHECK(emptyCat.Records().Size() == 0u && emptyCat.Roots().Size() == 0u);
    NOVA_CHECK(DigestEqualsHex(emptyCat.CatalogDigest(),
                               "a59dd15094e5085e1ab7aefb492ddc9f8c18be2b76d53a441b002f980e2dcfd7"));

    // 1b. Canonical 200-byte 2-texture NPAC v1 vector
    auto red = MakeNrg1Solid(a, 1u, 1u, 255u, 0u, 0u, 255u);
    auto green = MakeNrg1Solid(a, 1u, 1u, 0u, 255u, 0u, 255u);
    NOVA_CHECK(red.Size() == 12u && green.Size() == 12u);
    NOVA_CHECK(DigestEqualsHex(ComputeSha256(red.AsSpan()),
                               "09a24d75b62b40d60002e22bbdde901065ddf2e6c27b4a127d01762a0d4832bb"));
    NOVA_CHECK(DigestEqualsHex(ComputeSha256(green.AsSpan()),
                               "108708a5ae37759eb602f44816c29c679fc430816b6b3cb67d9929de38a1c4d7"));

    AssetGUID guidRed = 0u;
    AssetGUID guidGreen = 0u;
    NOVA_CHECK(ParseAssetGuidHex("0020000000000000", guidRed));
    NOVA_CHECK(ParseAssetGuidHex("0020000000000001", guidGreen));
    NOVA_CHECK(guidRed == MakeAssetGuid(2097152u, 0u));
    NOVA_CHECK(guidGreen == MakeAssetGuid(2097152u, 1u));
    NOVA_CHECK(guidRed != guidGreen);

    const BuildRecordInput recs[2] = {
        {guidRed, 0u, CatalogKind::TextureNrg1, 1u, 1u, red.AsSpan(), nullptr, 0u},
        {guidGreen, 0u, CatalogKind::TextureNrg1, 1u, 1u, green.AsSpan(), nullptr, 0u},
    };
    const uint32_t roots[2] = {0u, 1u};
    const BuiltCatalog built = BuildNpac(a, {recs, 2u}, {roots, 2u});
    NOVA_CHECK(built.catalogBytes.Size() == 200u);
    NOVA_CHECK(built.payloadBlob.Size() == 24u);
    NOVA_CHECK(DigestEqualsHex(ComputeSha256(built.catalogBytes.AsSpan()),
                               "78eab86d7b1ea87256eecbfa020ccb7c06aa161ab1cecbe699ca88d63662dca4"));

    const auto cat = NOVA_GET(
        PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, built.payloadBlob.Size(), {}, &diag));
    NOVA_CHECK(cat.Records().Size() == 2u && cat.Roots().Size() == 2u);
    NOVA_CHECK(cat.FindRecordIndex(guidRed, 0u) == 0u);
    NOVA_CHECK(cat.FindRecordIndex(guidGreen, 0u) == 1u);

    // Mount both and confirm red vs green never collapse
    PresentationCatalogMount mount(a, 100u, 200u);
    const PresentationCatalog::RootRequest reqs[2] = {{guidRed, 0u}, {guidGreen, 0u}};
    NOVA_CHECK(mount.PrepareCandidate(built.catalogBytes.AsSpan(), built.payloadBlob.AsSpan(), {reqs, 2u}, {}, 64u, {},
                                      {}, &diag));
    NOVA_CHECK(mount.CommitCandidate());
    auto leaseRed = NOVA_GET(mount.AcquireActiveLease(guidRed, 0u));
    auto leaseGreen = NOVA_GET(mount.AcquireActiveLease(guidGreen, 0u));
    NOVA_CHECK(leaseRed.Bytes()[8] == 255u && leaseRed.Bytes()[9] == 0u);
    NOVA_CHECK(leaseGreen.Bytes()[8] == 0u && leaseGreen.Bytes()[9] == 255u);

    PassGroup("G1_empty_and_200B_npac_vector");
}

// ============================================================================
// Group 2: Non-Zero 64-Bit GUIDs (Same Low Word / Different High Word + Zero Reject)
// ============================================================================
void TestGuid64Distinction(AllocatorContext a) {
    AssetGUID parsed = 0u;
    NOVA_CHECK(!ParseAssetGuidHex("0000000000000000", parsed));
    NOVA_CHECK(!ParseAssetGuidHex("002000000000000", parsed));
    NOVA_CHECK(!ParseAssetGuidHex("002000000000000G", parsed));
    NOVA_CHECK(!ParseAssetGuidHex("002000000000000A", parsed)); // uppercase rejected

    // Same low word (0x00000042), different high word (0x00000001 vs 0x00000002),
    // PLUS 2^53 boundary pair (0020000000000000 vs 0020000000000001) and same low word (0021000000000001).
    const AssetGUID gA = MakeAssetGuid(0x00000001u, 0x00000042u);
    const AssetGUID gB = MakeAssetGuid(0x00000002u, 0x00000042u);
    const AssetGUID gC = MakeAssetGuid(0x00200000u, 0x00000001u);
    const AssetGUID gD = MakeAssetGuid(0x00210000u, 0x00000001u);
    NOVA_CHECK(AssetGuidLow(gA) == AssetGuidLow(gB) && AssetGuidHigh(gA) != AssetGuidHigh(gB));
    NOVA_CHECK(AssetGuidLow(gC) == AssetGuidLow(gD) && AssetGuidHigh(gC) != AssetGuidHigh(gD));

    char hexBuf[16]{};
    FormatAssetGuidHex(gA, hexBuf);
    NOVA_CHECK(memcmp(hexBuf, "0000000100000042", 16u) == 0);

    auto pA = MakeNrg1Solid(a, 1u, 1u, 11u, 0u, 0u, 255u);
    auto pB = MakeNrg1Solid(a, 1u, 1u, 22u, 0u, 0u, 255u);
    auto pC = MakeNrg1Solid(a, 1u, 1u, 33u, 0u, 0u, 255u);
    auto pD = MakeNrg1Solid(a, 1u, 1u, 44u, 0u, 0u, 255u);
    const BuildRecordInput recs[4] = {
        {gA, 0u, CatalogKind::TextureNrg1, 1u, 1u, pA.AsSpan(), nullptr, 0u},
        {gB, 0u, CatalogKind::TextureNrg1, 1u, 1u, pB.AsSpan(), nullptr, 0u},
        {gC, 0u, CatalogKind::TextureNrg1, 1u, 1u, pC.AsSpan(), nullptr, 0u},
        {gD, 0u, CatalogKind::TextureNrg1, 1u, 1u, pD.AsSpan(), nullptr, 0u},
    };
    const uint32_t roots[4] = {0u, 1u, 2u, 3u};
    const BuiltCatalog built = BuildNpac(a, {recs, 4u}, {roots, 4u});

    PresentationCatalogMount mount(a, 1u, 1u);
    const PresentationCatalog::RootRequest reqs[4] = {{gA, 0u}, {gB, 0u}, {gC, 0u}, {gD, 0u}};
    NOVA_CHECK(mount.PrepareCandidate(built.catalogBytes.AsSpan(), built.payloadBlob.AsSpan(), {reqs, 4u}));
    NOVA_CHECK(mount.CommitCandidate());
    NOVA_CHECK(NOVA_GET(mount.AcquireActiveLease(gA)).Bytes()[8] == 11u);
    NOVA_CHECK(NOVA_GET(mount.AcquireActiveLease(gB)).Bytes()[8] == 22u);
    NOVA_CHECK(NOVA_GET(mount.AcquireActiveLease(gC)).Bytes()[8] == 33u);
    NOVA_CHECK(NOVA_GET(mount.AcquireActiveLease(gD)).Bytes()[8] == 44u);

    // Zero GUID in catalog record rejected
    Array<uint8_t> badZero = CloneBytes(a, built.catalogBytes.AsSpan());
    memset(badZero.Data() + 32u, 0, 8u);
    CatalogDiagnostic diag{};
    NOVA_CHECK(!PresentationCatalog::Parse(a, badZero.AsSpan(), true, built.payloadBlob.Size(), {}, &diag));
    NOVA_CHECK(diag.code == ErrorCode::InvalidArgument && diag.layer == CatalogErrorLayer::RecordTable);

    PassGroup("G2_guid64_same_low_diff_high");
}

// ============================================================================
// Group 3: Explicit Type Mapping & NBL1 Envelope Enforcement
// ============================================================================
void TestTypeMappingAndNbl1Envelope(AllocatorContext a) {
    NOVA_CHECK(NOVA_GET(MapCatalogKindToAssetType(CatalogKind::TextureNrg1)) == AssetType::Texture);
    NOVA_CHECK(NOVA_GET(MapCatalogKindToAssetType(CatalogKind::AtlasNat2)) == AssetType::Texture);
    NOVA_CHECK(NOVA_GET(MapCatalogKindToAssetType(CatalogKind::SpriteMap)) == AssetType::Blob);
    NOVA_CHECK(NOVA_GET(MapCatalogKindToAssetType(CatalogKind::PrefabTree)) == AssetType::Blob);
    NOVA_CHECK(NOVA_GET(MapCatalogKindToAssetType(CatalogKind::Material)) == AssetType::Blob);
    NOVA_CHECK(NOVA_GET(MapCatalogKindToAssetType(CatalogKind::Effect)) == AssetType::Blob);
    NOVA_CHECK(NOVA_GET(MapCatalogKindToAssetType(CatalogKind::Mesh)) == AssetType::Blob);
    NOVA_CHECK(NOVA_GET(MapCatalogKindToAssetType(CatalogKind::Spine)) == AssetType::Blob);
    NOVA_CHECK(!MapCatalogKindToAssetType(CatalogKind::Unknown));
    NOVA_CHECK(!MapCatalogKindToAssetType(static_cast<CatalogKind>(9u)));

    // 1-byte body after valid NBL1 MUST be rejected for all Blob kinds (3..8) even with valid outer SHA-256!
    const uint8_t oneByteNbl1[5] = {'N', 'B', 'L', '1', 0x42u};
    for (uint16_t rawKind = 3u; rawKind <= 8u; ++rawKind) {
        const BuildRecordInput rec = {0x1000u + rawKind, 0u, static_cast<CatalogKind>(rawKind), 1u, 1u,
                                      {oneByteNbl1, 5u}, nullptr, 0u};
        const uint32_t root = 0u;
        const BuiltCatalog built = BuildNpac(a, {&rec, 1u}, {&root, 1u});
        const auto cat = NOVA_GET(PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, 5u));
        CatalogDiagnostic diag{};
        NOVA_CHECK(!VerifyCatalogRecordPayload(cat, 0u, {oneByteNbl1, 5u}, {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::BodyDecode);
    }

    // Double NBL1 envelope MUST be rejected (NBL1 stripped strictly once)
    auto validMatBody = MakeNmt1Body(a, 1u, 7u);
    auto onceWrapped = WrapNbl1(a, validMatBody.AsSpan());
    auto twiceWrapped = WrapNbl1(a, onceWrapped.AsSpan());
    {
        const BuildRecordInput rec = {0x2001u, 0u, CatalogKind::Material, 1u, 1u, twiceWrapped.AsSpan(), nullptr, 0u};
        const uint32_t root = 0u;
        const BuiltCatalog built = BuildNpac(a, {&rec, 1u}, {&root, 1u});
        const auto cat = NOVA_GET(PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, twiceWrapped.Size()));
        CatalogDiagnostic diag{};
        NOVA_CHECK(!VerifyCatalogRecordPayload(cat, 0u, twiceWrapped.AsSpan(), {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::BodyDecode);
    }

    // Unknown kind=9 in NPAC record rejected
    {
        const BuildRecordInput rec = {0x2002u, 0u, CatalogKind::Material, 1u, 1u, onceWrapped.AsSpan(), nullptr, 0u};
        const uint32_t root = 0u;
        BuiltCatalog built = BuildNpac(a, {&rec, 1u}, {&root, 1u});
        built.catalogBytes.Data()[32u + 12u] = 9u;
        CatalogDiagnostic diag{};
        NOVA_CHECK(!PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, built.payloadBlob.Size(), {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::RecordTable && diag.code == ErrorCode::IncompatibleContent);
    }

    // Inner/outer bodyVersion mismatch rejected (and exact ErrorCode preserved when diag == nullptr!)
    {
        auto badVerMat = WrapNbl1(a, MakeNmt1Body(a, 2u, 7u).AsSpan());
        const BuildRecordInput rec = {0x2003u, 0u, CatalogKind::Material, 1u, 1u, badVerMat.AsSpan(), nullptr, 0u};
        const uint32_t root = 0u;
        const BuiltCatalog built = BuildNpac(a, {&rec, 1u}, {&root, 1u});
        const auto cat = NOVA_GET(PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, badVerMat.Size()));
        CatalogDiagnostic diag{};
        NOVA_CHECK(VerifyCatalogRecordPayload(cat, 0u, badVerMat.AsSpan(), {}, &diag).Code() ==
                   ErrorCode::VersionMismatch);
        NOVA_CHECK(diag.code == ErrorCode::VersionMismatch);
        // Must also preserve VersionMismatch when diag == nullptr!
        NOVA_CHECK(VerifyCatalogRecordPayload(cat, 0u, badVerMat.AsSpan(), {}, nullptr).Code() ==
                   ErrorCode::VersionMismatch);
    }

    // P09 112B NMT1 invalid UTF-8 materialId preserves ErrorCode::InvalidEncoding even when diag == nullptr!
    {
        Array<uint8_t> nmt(a);
        const Sha256Digest emptySha = ComputeSha256({});
        PushBytes(nmt, "NMT1", 4u);
        PushU16(nmt, 1u);   // version
        PushU16(nmt, 112u); // headerSize
        PushU32(nmt, 116u); // totalBytes (112 + 2 + 2)
        PushU32(nmt, 0u);   // res0
        PushU64(nmt, 0x2004u);
        PushBytes(nmt, emptySha.bytes, 32u);
        PushBytes(nmt, emptySha.bytes, 32u);
        PushU16(nmt, 2u); // matLen
        PushU16(nmt, 2u); // passLen
        PushU16(nmt, 0u); // fieldCnt
        PushU16(nmt, 0u); // depCnt
        PushU32(nmt, 0u); // fixedBytes
        PushU32(nmt, 2u); // blend
        PushU32(nmt, 0u); // flags
        PushU32(nmt, 0u); // res1
        // Invalid UTF-8 bytes 0xFF 0xFE for materialId, valid "ok" for passId
        PushU8(nmt, 0xFFu);
        PushU8(nmt, 0xFEu);
        PushBytes(nmt, "ok", 2u);
        auto badUtf8Wire = WrapNbl1(a, nmt.AsSpan());
        const BuildRecordInput rec = {0x2004u, 0u, CatalogKind::Material, 1u, 1u, badUtf8Wire.AsSpan(), nullptr, 0u};
        const uint32_t root = 0u;
        const BuiltCatalog built = BuildNpac(a, {&rec, 1u}, {&root, 1u});
        const auto cat = NOVA_GET(PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, badUtf8Wire.Size()));
        NOVA_CHECK(VerifyCatalogRecordPayload(cat, 0u, badUtf8Wire.AsSpan(), {}, nullptr).Code() ==
                   ErrorCode::InvalidEncoding);
    }

    PassGroup("G3_type_mapping_and_nbl1_envelope");
}

// ============================================================================
// Group 4: NAT2 Multi-Page Atlas & NSM1 SpriteMap Cross-Validation (V05)
// ============================================================================
Array<uint8_t> BuildNat2Vector(AllocatorContext a, AssetGUID tile0, AssetGUID tile1, AssetGUID tile2) {
    // sprite.md §2.1 exact geometry: 2 pages 64x32 (8192B), 32x32 (4096B), 3 tiles.
    // tileTableOff = 52, pixelStart = 112, page1Off = 8304, total = 12400.
    // Tile 0 is V05 half-size rotated 90 CW sprite: physical rect (12, 4, 10, 20) on page 0 (64x32).
    // Tile 1 is L-shape tight contour sprite: physical rect (26, 4, 8, 8) on page 0.
    // Tile 2 is on page 1 (32x32): physical rect (2, 2, 12, 10).
    Array<uint8_t> out(a);
    const uint32_t page0Off = 112u;
    const uint32_t page0Bytes = 64u * 32u * 4u; // 8192
    const uint32_t page1Off = page0Off + page0Bytes; // 8304
    const uint32_t page1Bytes = 32u * 32u * 4u; // 4096
    NOVA_CHECK(out.Reserve(12400u));

    PushBytes(out, "NAT2", 4u);
    PushU32(out, 3u); // premultiplied | extruded
    PushU32(out, 2u); // pages
    PushU32(out, 3u); // tiles
    PushU32(out, 0u); // reserved

    // Page 0: 64x32
    PushU16(out, 64u);
    PushU16(out, 32u);
    PushU32(out, page0Off);
    PushU32(out, page0Bytes);
    PushU32(out, 0u);
    // Page 1: 32x32
    PushU16(out, 32u);
    PushU16(out, 32u);
    PushU32(out, page1Off);
    PushU32(out, page1Bytes);
    PushU32(out, 0u);

    NOVA_CHECK(out.Size() == 52u);
    // Tile 0 (page 0, 12,4, 10x20)
    PushU64(out, tile0);
    PushU16(out, 12u);
    PushU16(out, 4u);
    PushU16(out, 10u);
    PushU16(out, 20u);
    PushU16(out, 0u);
    PushU16(out, 0u);
    // Tile 1 (page 0, 26,4, 8x8)
    PushU64(out, tile1);
    PushU16(out, 26u);
    PushU16(out, 4u);
    PushU16(out, 8u);
    PushU16(out, 8u);
    PushU16(out, 0u);
    PushU16(out, 0u);
    // Tile 2 (page 1, 2,2, 12x10)
    PushU64(out, tile2);
    PushU16(out, 2u);
    PushU16(out, 2u);
    PushU16(out, 12u);
    PushU16(out, 10u);
    PushU16(out, 1u);
    PushU16(out, 0u);

    NOVA_CHECK(out.Size() == 112u);
    for (uint32_t i = 0u; i < page0Bytes; ++i) {
        PushU8(out, uint8_t(0xA0u + (i & 0x0Fu)));
    }
    NOVA_CHECK(out.Size() == 8304u);
    for (uint32_t i = 0u; i < page1Bytes; ++i) {
        PushU8(out, uint8_t(0xB0u + (i & 0x0Fu)));
    }
    NOVA_CHECK(out.Size() == 12400u);
    return out;
}

Array<uint8_t> BuildNsm1ForNat2(AllocatorContext a, uint32_t variant, AssetGUID atlasGuid, const Sha256Digest& nat2Sha,
                                AssetGUID s0, AssetGUID s1, AssetGUID sTransparent, AssetGUID s2) {
    // 4 rows: s0 (V05 half-size rotated 100x60 crop 10,8,40,20 scale 1/2 rot90 -> 10x20),
    // s1 (L-shape 8x8 tight contour: 6 verts, 12 indices = 48+48 = 96B),
    // sTransparent (fully transparent row, consumes 0 NAT2 tiles),
    // s2 (12x10 unrotated on page 1).
    Array<uint8_t> out(a);
    const uint32_t contourBytes = 6u * 8u + 12u * 4u; // 96 B
    PushBytes(out, "NSM1", 4u);
    PushU16(out, 1u);
    PushU16(out, 80u);
    PushU32(out, variant);
    PushU32(out, 4u);
    PushU64(out, atlasGuid);
    PushBytes(out, nat2Sha.bytes, 32u);
    PushU32(out, contourBytes);
    PushU32(out, 0u);
    NOVA_CHECK(out.Size() == 64u);

    auto pushRow = [&](AssetGUID spGuid, AssetGUID srcGuid, uint16_t sx, uint16_t sy, uint16_t sw, uint16_t sh,
                       uint16_t cx, uint16_t cy, uint16_t cw, uint16_t ch, float ppu, float px, float py, uint32_t fl,
                       uint32_t sn, uint32_t sd, uint32_t cOff, uint32_t cV, uint32_t cI) {
        PushU64(out, spGuid);
        PushU64(out, srcGuid);
        PushU16(out, sx);
        PushU16(out, sy);
        PushU16(out, sw);
        PushU16(out, sh);
        PushU16(out, cx);
        PushU16(out, cy);
        PushU16(out, cw);
        PushU16(out, ch);
        PushF32(out, ppu);
        PushF32(out, px);
        PushF32(out, py);
        PushU16(out, 0u);
        PushU16(out, 0u);
        PushU16(out, 0u);
        PushU16(out, 0u);
        PushU32(out, fl);
        PushU32(out, sn);
        PushU32(out, sd);
        PushU32(out, cOff);
        PushU32(out, cV);
        PushU32(out, cI);
        PushU32(out, 0u);
    };

    // Row 0: V05 sprite (100x60, pivot 0.25/0.5, crop 10,8,40,20, scale 1/2, rotated 90 CW)
    pushRow(s0, 0x9001u, 0u, 0u, 100u, 60u, 10u, 8u, 40u, 20u, 1.0f, 0.25f, 0.5f, 1u, 1u, 2u, 0u, 0u, 0u);
    // Row 1: L-shape 8x8 with 6 vertices, 12 indices
    pushRow(s1, 0x9002u, 0u, 0u, 8u, 8u, 0u, 0u, 8u, 8u, 1.0f, 0.5f, 0.5f, 0u, 1u, 1u, 0u, 6u, 12u);
    // Row 2: fully transparent row (flags = 2)
    pushRow(sTransparent, 0x9003u, 0u, 0u, 16u, 16u, 0u, 0u, 0u, 0u, 1.0f, 0.5f, 0.5f, 2u, 0u, 0u, 0u, 0u, 0u);
    // Row 3: page 1 sprite 12x10
    pushRow(s2, 0x9004u, 0u, 0u, 12u, 10u, 0u, 0u, 12u, 10u, 1.0f, 0.5f, 0.5f, 0u, 1u, 1u, 0u, 0u, 0u);

    // L-shape tight contour (sprite.md §4.2): (0,0),(8,0),(8,2),(2,2),(2,8),(0,8)
    const float verts[12] = {0.0f, 0.0f, 8.0f, 0.0f, 8.0f, 2.0f, 2.0f, 2.0f, 2.0f, 8.0f, 0.0f, 8.0f};
    const uint32_t indices[12] = {0u, 1u, 2u, 0u, 2u, 3u, 0u, 3u, 4u, 0u, 4u, 5u};
    for (int i = 0; i < 12; ++i) {
        PushF32(out, verts[i]);
    }
    for (int i = 0; i < 12; ++i) {
        PushU32(out, indices[i]);
    }
    NOVA_CHECK(out.Size() == 64u + 4u * 80u + 96u);
    return out;
}

void TestNat2AndNsm1CrossValidation(AllocatorContext a) {
    const AssetGUID s0 = 0x0020000000001001ull;
    const AssetGUID s1 = 0x0020000000001002ull;
    const AssetGUID sTrans = 0x0020000000001003ull;
    const AssetGUID s2 = 0x0020000000001004ull;
    const AssetGUID atlasGuid = 0x0020000000002001ull;
    const AssetGUID mapGuid = 0x0020000000002002ull;

    Array<uint8_t> nat2 = BuildNat2Vector(a, s0, s1, s2);
    const auto atlas = NOVA_GET(Nat2AtlasView::Parse(nat2.AsSpan()));
    NOVA_CHECK(atlas.PageCount() == 2u && atlas.TileCount() == 3u && atlas.Premultiplied() && atlas.Extruded());
    NOVA_CHECK(NOVA_GET(atlas.Page(1u)).pixelOffset == 8304u);
    NOVA_CHECK(NOVA_GET(atlas.FindTile(s0)).width == 10u && NOVA_GET(atlas.FindTile(s0)).height == 20u);

    // Negative NAT2 vectors from sprite.md §2.1:
    // 1) Page 1 offset 8304 -> 8303
    {
        Array<uint8_t> bad = CloneBytes(a, nat2.AsSpan());
        PatchU32(bad, 20u + 16u + 4u, 8303u);
        NOVA_CHECK(!Nat2AtlasView::Parse(bad.AsSpan()));
    }
    // 2) Last tile page index 1 -> 2
    {
        Array<uint8_t> bad = CloneBytes(a, nat2.AsSpan());
        bad.Data()[52u + 2u * 20u + 16u] = 2u;
        NOVA_CHECK(!Nat2AtlasView::Parse(bad.AsSpan()));
    }
    // 3) Truncated by 1 byte
    NOVA_CHECK(!Nat2AtlasView::Parse({nat2.Data(), nat2.Size() - 1u}));
    // 4) Overlapping extruded tile padding (move tile 1 x from 26 to 23 -> collides with tile 0 [12, 22) + 2px pad!)
    {
        Array<uint8_t> bad = CloneBytes(a, nat2.AsSpan());
        bad.Data()[52u + 20u + 8u] = 23u;
        NOVA_CHECK(!Nat2AtlasView::Parse(bad.AsSpan()));
        NOVA_CHECK(!DefaultValidateContent(AssetType::Texture, bad.AsSpan(), 4096u));
    }

    // Valid NSM1 + NAT2 mount & cross-validation
    const Sha256Digest nat2Sha = ComputeSha256(nat2.AsSpan());
    Array<uint8_t> nsm1Body = BuildNsm1ForNat2(a, 0u, atlasGuid, nat2Sha, s0, s1, sTrans, s2);
    Array<uint8_t> nsm1Wire = WrapNbl1(a, nsm1Body.AsSpan());

    const auto smView = NOVA_GET(SpriteMapView::Parse(nsm1Body.AsSpan(), 1u, 0u));
    NOVA_CHECK(smView.RowCount() == 4u && smView.NonEmptyRowCount() == 3u && !smView.IsAllTransparent());
    NOVA_CHECK(smView.CrossValidateWithAtlas(nat2.AsSpan(), atlas));

    // SpriteMapIndex lookup & atomic duplicate rejection (no partial insertion on mid-map collision!)
    SpriteMapIndex smIndex(a);
    NOVA_CHECK(smIndex.AddSpriteMap(1u, smView));
    const auto* e0 = smIndex.Find(s0, 0u);
    NOVA_CHECK(e0 != nullptr && e0->mapRecordIndex == 1u && e0->rowIndex == 0u && e0->atlasGuid == atlasGuid);
    {
        // SpriteMap B has [sNew, s0] (both transparent so no NAT2 needed): sNew is unique, s0 collides!
        // Atomic preflight MUST reject with DuplicateKey and leave sNew NOT inserted in smIndex!
        const AssetGUID sNew = 0x0020000000000999ull; // strictly < s0 (0x0020000000001001)
        Array<uint8_t> mapB(a);
        PushBytes(mapB, "NSM1", 4u);
        PushU16(mapB, 1u);
        PushU16(mapB, 80u);
        PushU32(mapB, 0u);
        PushU32(mapB, 2u);
        PushU64(mapB, 0u);
        uint8_t zeroSha[32]{};
        PushBytes(mapB, zeroSha, 32u);
        PushU32(mapB, 0u);
        PushU32(mapB, 0u);
        for (AssetGUID g : {sNew, s0}) {
            PushU64(mapB, g);
            PushU64(mapB, 0x9999u);
            PushU16(mapB, 0u);
            PushU16(mapB, 0u);
            PushU16(mapB, 16u);
            PushU16(mapB, 16u);
            PushU16(mapB, 0u);
            PushU16(mapB, 0u);
            PushU16(mapB, 0u);
            PushU16(mapB, 0u);
            PushF32(mapB, 1.0f);
            PushF32(mapB, 0.5f);
            PushF32(mapB, 0.5f);
            PushU16(mapB, 0u);
            PushU16(mapB, 0u);
            PushU16(mapB, 0u);
            PushU16(mapB, 0u);
            PushU32(mapB, 2u); // transparent
            PushU32(mapB, 0u);
            PushU32(mapB, 0u);
            PushU32(mapB, 0u);
            PushU32(mapB, 0u);
            PushU32(mapB, 0u);
            PushU32(mapB, 0u);
        }
        const auto smB = NOVA_GET(SpriteMapView::Parse(mapB.AsSpan(), 1u, 0u));
        CatalogDiagnostic dupDiag{};
        NOVA_CHECK(smIndex.AddSpriteMap(2u, smB, &dupDiag).Code() == ErrorCode::DuplicateKey);
        NOVA_CHECK(dupDiag.code == ErrorCode::DuplicateKey);
        NOVA_CHECK(smIndex.Find(sNew, 0u) == nullptr && smIndex.Size() == 4u);
    }

    // Mount NSM1 referencing NAT2 in NPAC catalog
    const uint32_t mapEdges[1] = {0u};
    const BuildRecordInput recs[2] = {
        {atlasGuid, 0u, CatalogKind::AtlasNat2, 2u, 1u, nat2.AsSpan(), nullptr, 0u},
        {mapGuid, 0u, CatalogKind::SpriteMap, 1u, 1u, nsm1Wire.AsSpan(), mapEdges, 1u},
    };
    const uint32_t roots[1] = {1u};
    const BuiltCatalog built = BuildNpac(a, {recs, 2u}, {roots, 1u});
    PresentationCatalogMount mount(a, 1u, 1u);
    const PresentationCatalog::RootRequest req{mapGuid, 0u};
    NOVA_CHECK(mount.PrepareCandidate(built.catalogBytes.AsSpan(), built.payloadBlob.AsSpan(), {&req, 1u}));
    NOVA_CHECK(mount.CommitCandidate());
    NOVA_CHECK(mount.ActiveLeaseCount() == 2u);

    // Negative NSM1 cross-validation: flip NAT2 SHA inside NSM1 (recomputing NPAC record SHA) -> rejected!
    {
        Array<uint8_t> badBody = CloneBytes(a, nsm1Body.AsSpan());
        badBody.Data()[24u] ^= 0xFFu;
        Array<uint8_t> badWire = WrapNbl1(a, badBody.AsSpan());
        const BuildRecordInput badRecs[2] = {
            {atlasGuid, 0u, CatalogKind::AtlasNat2, 2u, 1u, nat2.AsSpan(), nullptr, 0u},
            {mapGuid, 0u, CatalogKind::SpriteMap, 1u, 1u, badWire.AsSpan(), mapEdges, 1u},
        };
        const BuiltCatalog badBuilt = BuildNpac(a, {badRecs, 2u}, {roots, 1u});
        CatalogDiagnostic diag{};
        NOVA_CHECK(!mount.PrepareCandidate(badBuilt.catalogBytes.AsSpan(), badBuilt.payloadBlob.AsSpan(), {&req, 1u},
                                           {}, 64u, {}, {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::CrossReference);
        // Active mount still intact!
        NOVA_CHECK(mount.ActiveLeaseCount() == 2u);
    }

    // Negative NSM1: clear rotated bit on V05 row -> physical tile 10x20 disagrees with unrotated 20x10!
    {
        Array<uint8_t> badBody = CloneBytes(a, nsm1Body.AsSpan());
        PatchU32(badBody, 64u + 52u, 0u); // flags=0 instead of 1 (rotated)
        const auto badSm = NOVA_GET(SpriteMapView::Parse(badBody.AsSpan(), 1u, 0u));
        CatalogDiagnostic diag{};
        NOVA_CHECK(!badSm.CrossValidateWithAtlas(nat2.AsSpan(), atlas, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::CrossReference);
    }

    // All-transparent NSM1 block (zero atlasGuid, zero nat2Sha, zero NPAC edges)
    {
        Array<uint8_t> transBody(a);
        PushBytes(transBody, "NSM1", 4u);
        PushU16(transBody, 1u);
        PushU16(transBody, 80u);
        PushU32(transBody, 0u);
        PushU32(transBody, 1u);
        PushU64(transBody, 0u);
        uint8_t zeroSha[32]{};
        PushBytes(transBody, zeroSha, 32u);
        PushU32(transBody, 0u);
        PushU32(transBody, 0u);
        PushU64(transBody, 0x5555u);
        PushU64(transBody, 0x6666u);
        PushU16(transBody, 0u);
        PushU16(transBody, 0u);
        PushU16(transBody, 32u);
        PushU16(transBody, 32u);
        PushU16(transBody, 0u);
        PushU16(transBody, 0u);
        PushU16(transBody, 0u);
        PushU16(transBody, 0u);
        PushF32(transBody, 1.0f);
        PushF32(transBody, 0.5f);
        PushF32(transBody, 0.5f);
        PushU16(transBody, 0u);
        PushU16(transBody, 0u);
        PushU16(transBody, 0u);
        PushU16(transBody, 0u);
        PushU32(transBody, 2u); // fully transparent
        PushU32(transBody, 0u);
        PushU32(transBody, 0u);
        PushU32(transBody, 0u);
        PushU32(transBody, 0u);
        PushU32(transBody, 0u);
        PushU32(transBody, 0u);

        const auto transView = NOVA_GET(SpriteMapView::Parse(transBody.AsSpan(), 1u, 0u));
        NOVA_CHECK(transView.IsAllTransparent() && transView.AtlasGuid() == 0u);
        auto transWire = WrapNbl1(a, transBody.AsSpan());
        const BuildRecordInput rec = {0x0020000000003001ull, 0u, CatalogKind::SpriteMap, 1u, 1u, transWire.AsSpan(),
                                      nullptr, 0u};
        const uint32_t r0 = 0u;
        const BuiltCatalog transBuilt = BuildNpac(a, {&rec, 1u}, {&r0, 1u});
        PresentationCatalogMount transMount(a, 2u, 2u);
        const PresentationCatalog::RootRequest tReq{rec.guid, 0u};
        NOVA_CHECK(transMount.PrepareCandidate(transBuilt.catalogBytes.AsSpan(), transBuilt.payloadBlob.AsSpan(),
                                               {&tReq, 1u}));
        NOVA_CHECK(transMount.CommitCandidate() && transMount.ActiveLeaseCount() == 1u);
    }

    PassGroup("G4_nat2_and_nsm1_v05_cross_validation");
}

// ============================================================================
// Group 5: NPTR PrefabTree Exact 572-Byte Dual-Weapon Vector & Mix64 UUIDs (V09)
// ============================================================================
Array<uint8_t> BuildDualWeaponNptrBody(AllocatorContext a) {
    // components.md exact 568-byte NPTR body:
    // Sections: (64,2) (96,3) (288,2) (368,4) (464,2) (528,40)
    Array<uint8_t> out(a);
    PushBytes(out, "NPTR", 4u);
    PushU16(out, 1u);
    PushU16(out, 64u);
    PushU32(out, 568u);
    PushU32(out, 0u);
    // Six (offset, count) pairs
    PushU32(out, 64u);
    PushU32(out, 2u); // sites
    PushU32(out, 96u);
    PushU32(out, 3u); // nodes
    PushU32(out, 288u);
    PushU32(out, 2u); // components
    PushU32(out, 368u);
    PushU32(out, 4u); // fields
    PushU32(out, 464u);
    PushU32(out, 2u); // refs
    PushU32(out, 528u);
    PushU32(out, 40u); // value pool
    NOVA_CHECK(out.Size() == 64u);

    // Sites (2 * 16 B): site 2 and site 3
    PushU64(out, 0u);
    PushU64(out, 2u);
    PushU64(out, 0u);
    PushU64(out, 3u);
    NOVA_CHECK(out.Size() == 96u);

    auto pushNode = [&](uint64_t uuidLo, uint32_t siteStart, uint32_t siteCount, uint32_t parentIdx, uint32_t sibOrd) {
        PushU64(out, 0u);
        PushU64(out, uuidLo);
        PushU32(out, siteStart);
        PushU32(out, siteCount);
        PushU32(out, parentIdx);
        PushU32(out, sibOrd);
        // Identity 2x3 affine matrix: [1, 0, 0 / 0, 1, 0]
        PushF32(out, 1.0f);
        PushF32(out, 0.0f);
        PushF32(out, 0.0f);
        PushF32(out, 0.0f);
        PushF32(out, 1.0f);
        PushF32(out, 0.0f);
        PushU32(out, 3u); // active | visible
        PushU32(out, 0u); // reserved
    };
    pushNode(1u, 0u, 0u, UINT32_MAX, 0u); // node 0: root
    pushNode(9u, 0u, 1u, 0u, 0u);         // node 1: left weapon (site 2)
    pushNode(9u, 1u, 1u, 0u, 1u);         // node 2: right weapon (site 3)
    NOVA_CHECK(out.Size() == 288u);

    // Components (2 * 40 B): component key 7, type 0x41, schema 1, enabled 1
    auto pushComp = [&](uint32_t nodeIdx, uint32_t fieldStart) {
        PushU32(out, nodeIdx);
        PushU32(out, 0u);    // authorOrder
        PushU64(out, 7u);    // componentKey
        PushU64(out, 0x41u); // typeGuid
        PushU32(out, 1u);    // schemaVersion
        PushU32(out, 1u);    // flags (enabled)
        PushU32(out, fieldStart);
        PushU32(out, 2u); // fieldCount
    };
    pushComp(1u, 0u);
    pushComp(2u, 2u);
    NOVA_CHECK(out.Size() == 368u);

    // Fields (4 * 24 B): 101=Vec4(16B), 102=RefIndex(4B) for left & right
    auto pushField = [&](uint64_t fieldId, uint16_t valType, uint32_t vOff, uint32_t vLen) {
        PushU64(out, fieldId);
        PushU16(out, valType);
        PushU16(out, 0u);
        PushU32(out, vOff);
        PushU32(out, vLen);
        PushU32(out, 0u);
    };
    pushField(101u, 5u, 0u, 16u);
    pushField(102u, 6u, 16u, 4u);
    pushField(101u, 5u, 20u, 16u);
    pushField(102u, 6u, 36u, 4u);
    NOVA_CHECK(out.Size() == 464u);

    // Refs (2 * 32 B): ref 0 -> internal node 1, ref 1 -> internal node 2
    auto pushRef = [&](uint32_t internalNode) {
        PushU32(out, 0u); // internal
        PushU32(out, internalNode);
        PushU64(out, 0u); // entity ref
        PushU64(out, 0u);
        PushU64(out, 0u);
    };
    pushRef(1u);
    pushRef(2u);
    NOVA_CHECK(out.Size() == 528u);

    // Value pool (40 B): left RGBA [1,1,1,1] + ref 0; right RGBA [1,0.25,0.25,1] + ref 1
    PushF32(out, 1.0f);
    PushF32(out, 1.0f);
    PushF32(out, 1.0f);
    PushF32(out, 1.0f);
    PushU32(out, 0u);
    PushF32(out, 1.0f);
    PushF32(out, 0.25f); // body offset 552: 00 00 80 3e!
    PushF32(out, 0.25f);
    PushF32(out, 1.0f);
    PushU32(out, 1u);
    NOVA_CHECK(out.Size() == 568u);
    return out;
}

Result<void> RejectWrongSchemaCallback(void*, const PrefabComponentRecord& comp, Span<const PrefabFieldRecord>,
                                       CatalogDiagnostic* diag) {
    if (comp.typeGuid == 0x41u && comp.schemaVersion != 99u) {
        if (diag) {
            diag->layer = CatalogErrorLayer::BodyDecode;
            diag->code = ErrorCode::VersionMismatch;
        }
        return Error{ErrorCode::VersionMismatch, "SchemaCheck", "expected schema 99"};
    }
    return {};
}

void TestPrefabTreeVectorAndMix64(AllocatorContext a) {
    Array<uint8_t> body = BuildDualWeaponNptrBody(a);
    // Verify right-hand green channel 0.25 at exact body offset 552 (00 00 80 3e)
    NOVA_CHECK(body[552] == 0x00u && body[553] == 0x00u && body[554] == 0x80u && body[555] == 0x3Eu);

    Array<uint8_t> wire = WrapNbl1(a, body.AsSpan());
    NOVA_CHECK(wire.Size() == 572u);
    NOVA_CHECK(DigestEqualsHex(ComputeSha256(wire.AsSpan()),
                               "665daa8d87bef4db50d46f0bda164ec0b1d8f1271d8ab0db0f975258fb5406f6"));

    const auto tree = NOVA_GET(PrefabTreeView::Parse(body.AsSpan(), 1u));
    NOVA_CHECK(tree.SiteCount() == 2u && tree.NodeCount() == 3u && tree.ComponentCount() == 2u &&
               tree.FieldCount() == 4u && tree.RefCount() == 2u && tree.ValuePoolBytes() == 40u);
    const PrefabVec4 leftColor = NOVA_GET(tree.ReadVec4(NOVA_GET(tree.FieldAt(0u))));
    const PrefabVec4 rightColor = NOVA_GET(tree.ReadVec4(NOVA_GET(tree.FieldAt(2u))));
    NOVA_CHECK(leftColor.y == 1.0f && rightColor.y == 0.25f);
    NOVA_CHECK(NOVA_GET(tree.ReadRefIndex(NOVA_GET(tree.FieldAt(1u)))) == 0u);
    NOVA_CHECK(NOVA_GET(tree.ReadRefIndex(NOVA_GET(tree.FieldAt(3u)))) == 1u);

    // Verify all 4 Mix64 v1 UUID vectors from components.md lines 213-216!
    const AssetGUID rootGuid = 0x0020000000000002ull;
    const Uuid128 site2{0u, 2u};
    const Uuid128 site3{0u, 3u};
    const Uuid128 u41Root = DerivePrefabEntityUuid(7u, 41u, rootGuid, {}, {0u, 1u});
    const Uuid128 u41Left = DerivePrefabEntityUuid(7u, 41u, rootGuid, {&site2, 1u}, {0u, 9u});
    const Uuid128 u41Right = DerivePrefabEntityUuid(7u, 41u, rootGuid, {&site3, 1u}, {0u, 9u});
    const Uuid128 u42Right = DerivePrefabEntityUuid(7u, 42u, rootGuid, {&site3, 1u}, {0u, 9u});
    NOVA_CHECK(u41Root.high == 0x06577ce0bf6aa292ull && u41Root.low == 0xad0bdf9483ac0e61ull);
    NOVA_CHECK(u41Left.high == 0x68d3c2ea50d622fbull && u41Left.low == 0x84f9edaa20dbf365ull);
    NOVA_CHECK(u41Right.high == 0x74febb0f231c2eceull && u41Right.low == 0x16398d6dd56676d1ull);
    NOVA_CHECK(u42Right.high == 0x52c579ef3b6fba7eull && u42Right.low == 0xffa963a1717dd05aull);

    // Negative PrefabTree vectors:
    // 1) Schema mismatch callback rejected, and >64-field component MUST NOT silently bypass schemaValidator!
    CatalogDiagnostic diag{};
    NOVA_CHECK(!PrefabTreeView::Parse(body.AsSpan(), 1u, {nullptr, &RejectWrongSchemaCallback}, &diag));
    NOVA_CHECK(diag.code == ErrorCode::VersionMismatch);
    {
        // Build valid NPTR with 1 node, 1 component, 65 Bool fields (> kInlineSchemaCheckCap=64).
        constexpr uint32_t kFields = 65u;
        const uint32_t nodesOff = 64u;
        const uint32_t compsOff = nodesOff + 64u;
        const uint32_t fieldsOff = compsOff + 40u;
        const uint32_t refsOff = fieldsOff + kFields * 24u;
        const uint32_t valsOff = refsOff;
        const uint32_t totalBytes = valsOff + kFields;
        Array<uint8_t> bigComp(a);
        PushBytes(bigComp, "NPTR", 4u);
        PushU16(bigComp, 1u);
        PushU16(bigComp, 64u);
        PushU32(bigComp, totalBytes);
        PushU32(bigComp, 0u);
        PushU32(bigComp, 64u);
        PushU32(bigComp, 0u); // sites
        PushU32(bigComp, nodesOff);
        PushU32(bigComp, 1u); // nodes
        PushU32(bigComp, compsOff);
        PushU32(bigComp, 1u); // comps
        PushU32(bigComp, fieldsOff);
        PushU32(bigComp, kFields); // fields
        PushU32(bigComp, refsOff);
        PushU32(bigComp, 0u); // refs
        PushU32(bigComp, valsOff);
        PushU32(bigComp, kFields); // values
        // Root node (64B)
        PushU64(bigComp, 0u);
        PushU64(bigComp, 1u);
        PushU32(bigComp, 0u);
        PushU32(bigComp, 0u);
        PushU32(bigComp, UINT32_MAX);
        PushU32(bigComp, 0u);
        PushF32(bigComp, 1.0f);
        PushF32(bigComp, 0.0f);
        PushF32(bigComp, 0.0f);
        PushF32(bigComp, 0.0f);
        PushF32(bigComp, 1.0f);
        PushF32(bigComp, 0.0f);
        PushU32(bigComp, 3u);
        PushU32(bigComp, 0u);
        // Component (40B)
        PushU32(bigComp, 0u);
        PushU32(bigComp, 0u);
        PushU64(bigComp, 7u);
        PushU64(bigComp, 0x41u);
        PushU32(bigComp, 1u);
        PushU32(bigComp, 1u);
        PushU32(bigComp, 0u);
        PushU32(bigComp, kFields);
        // 65 Bool fields
        for (uint32_t fi = 0u; fi < kFields; ++fi) {
            PushU64(bigComp, uint64_t(fi + 1u));
            PushU16(bigComp, 1u); // Bool
            PushU16(bigComp, 0u);
            PushU32(bigComp, fi);
            PushU32(bigComp, 1u);
            PushU32(bigComp, 0u);
        }
        for (uint32_t fi = 0u; fi < kFields; ++fi) {
            PushU8(bigComp, uint8_t(fi & 1u));
        }
        NOVA_CHECK(bigComp.Size() == totalBytes);
        // Without schemaValidator: valid 65-field component parses cleanly.
        NOVA_CHECK(PrefabTreeView::Parse(bigComp.AsSpan(), 1u));
        // With schemaValidator: MUST reject with OutOfCapacity instead of silently skipping validation!
        CatalogDiagnostic capDiag{};
        NOVA_CHECK(PrefabTreeView::Parse(bigComp.AsSpan(), 1u, {nullptr, &RejectWrongSchemaCallback}, &capDiag).Code() ==
                   ErrorCode::OutOfCapacity);
        NOVA_CHECK(capDiag.code == ErrorCode::OutOfCapacity);
    }

    // 2) Forward parent index (node 1 parent -> 2) rejected
    {
        Array<uint8_t> bad = CloneBytes(a, body.AsSpan());
        PatchU32(bad, 96u + 64u + 24u, 2u);
        NOVA_CHECK(!PrefabTreeView::Parse(bad.AsSpan(), 1u));
    }
    // 3) Duplicate (siteChain, nodeUuid) (change site 3 -> 2 so left and right collide!)
    {
        Array<uint8_t> bad = CloneBytes(a, body.AsSpan());
        PatchU32(bad, 64u + 16u + 8u, 2u);
        NOVA_CHECK(!PrefabTreeView::Parse(bad.AsSpan(), 1u, {}, &diag));
        NOVA_CHECK(diag.code == ErrorCode::DuplicateKey);
    }
    // 4) Mutated inner table length with recomputed outer SHA-256 -> rejected by P07!
    {
        Array<uint8_t> bad = CloneBytes(a, body.AsSpan());
        PatchU32(bad, 20u + 5u * 8u, 41u); // valuePoolBytes 40 -> 41
        Array<uint8_t> badWire = WrapNbl1(a, bad.AsSpan());
        const BuildRecordInput rec = {rootGuid, 0u, CatalogKind::PrefabTree, 1u, 1u, badWire.AsSpan(), nullptr, 0u};
        const uint32_t r0 = 0u;
        const BuiltCatalog built = BuildNpac(a, {&rec, 1u}, {&r0, 1u});
        const auto cat = NOVA_GET(PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, badWire.Size()));
        NOVA_CHECK(!VerifyCatalogRecordPayload(cat, 0u, badWire.AsSpan(), {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::BodyDecode);
    }

    PassGroup("G5_nptr_prefabtree_572B_and_mix64");
}

// ============================================================================
// Group 6: 7-Entry Effect Catalog & Exact 1,092-Byte NEF1 Vector (effect-cook.md §4-§5)
// ============================================================================
Array<uint8_t> BuildNef1MicroVectorBody(AllocatorContext a) {
    Array<uint8_t> out(a);
    NOVA_CHECK(out.Reserve(1088u));

    // Header (144 B)
    PushBytes(out, "NEF1", 4u);
    PushU16(out, 1u);    // bodyVersion
    PushU16(out, 144u);  // headerBytes
    PushU32(out, 1088u); // totalBodyBytes
    PushU16(out, 2u);    // sourceSchema
    PushU8(out, 0u);     // qualityTier = High
    PushU8(out, 0u);     // clock = visual
    PushU64(out, 0xab00000000000001ull);
    PushU64(out, 424242ull);
    PushU32(out, 0u);   // variant
    PushU16(out, 120u); // stepHz
    PushU8(out, 1u);    // mode = Auto
    PushU8(out, 1u);    // recovery = continuous
    PushU32(out, 15u);  // featureBits
    PushU32(out, 5u);   // maxLiveSlots
    PushU32(out, 32u);  // maxHistoryPoints
    PushU32(out, 1u);   // maxParentEventsPerStep
    PushU32(out, 2u);   // maxCascadeBirthsPerStep
    PushU32(out, 0u);   // reserved0

    // 9 section pairs: G, N, B, E, K, O, H, D, V
    const uint32_t secOff[9] = {144u, 216u, 536u, 600u, 616u, 640u, 768u, 792u, 888u};
    const uint32_t secCnt[9] = {3u, 4u, 4u, 1u, 3u, 4u, 1u, 6u, 5u};
    for (int i = 0; i < 9; ++i) {
        PushU32(out, secOff[i]);
        PushU32(out, secCnt[i]);
    }
    PushU64(out, 0u); // tail reserved
    NOVA_CHECK(out.Size() == 144u);

    // G (3 * 24 = 72 B)
    auto pushG = [&](uint32_t minId, uint16_t mask, uint8_t sem, uint8_t bun, uint32_t l, uint32_t h, uint32_t pe,
                     uint32_t cb) {
        PushU32(out, minId);
        PushU16(out, mask);
        PushU8(out, sem);
        PushU8(out, bun);
        PushU32(out, l);
        PushU32(out, h);
        PushU32(out, pe);
        PushU32(out, cb);
    };
    pushG(10u, 1u, 7u, 3u, 1u, 0u, 0u, 0u);
    pushG(20u, 6u, 5u, 1u, 3u, 0u, 1u, 2u);
    pushG(40u, 8u, 5u, 1u, 1u, 32u, 0u, 0u);
    NOVA_CHECK(out.Size() == 216u);

    // N (4 * 80 = 320 B)
    auto pushN = [&](uint32_t id, uint16_t gRow, uint8_t space, uint8_t feat, uint32_t maxP, uint32_t req,
                     uint64_t lifeNs, float sx, float sy, float vx, float vy, float ang, float lim, uint32_t bs,
                     uint32_t bc, uint32_t es, uint32_t ec, uint32_t ks, uint32_t kc, uint32_t os, uint32_t oc) {
        PushU32(out, id);
        PushU16(out, gRow);
        PushU8(out, space);
        PushU8(out, feat);
        PushU32(out, maxP);
        PushU32(out, req);
        PushU64(out, lifeNs);
        PushF32(out, sx);
        PushF32(out, sy);
        PushF32(out, vx);
        PushF32(out, vy);
        PushF32(out, ang);
        PushF32(out, lim);
        PushU32(out, bs);
        PushU32(out, bc);
        PushU32(out, es);
        PushU32(out, ec);
        PushU32(out, ks);
        PushU32(out, kc);
        PushU32(out, os);
        PushU32(out, oc);
    };
    pushN(10u, 0u, 1u, 1u, 1u, 3u, 750000000ull, 48.0f, 48.0f, 0.0f, 0.0f, 2.0f, 0.0f, 0u, 1u, 0u, 0u, 0u, 3u, 0u, 1u);
    pushN(20u, 1u, 0u, 2u, 1u, 7u, 250000000ull, 16.0f, 16.0f, 0.0f, -12.0f, 0.0f, 12.0f, 1u, 2u, 0u, 0u, 3u, 0u, 1u,
          1u);
    pushN(30u, 1u, 0u, 4u, 2u, 3u, 250000000ull, 3.0f, 3.0f, 6.0f, 0.0f, 0.0f, 0.0f, 3u, 0u, 0u, 1u, 3u, 0u, 2u, 1u);
    pushN(40u, 2u, 0u, 8u, 1u, 11u, 500000000ull, 8.0f, 8.0f, 120.0f, 0.0f, 0.0f, 0.0f, 3u, 1u, 1u, 0u, 3u, 0u, 3u, 1u);
    NOVA_CHECK(out.Size() == 536u);

    // B (4 * 16 = 64 B)
    auto pushB = [&](uint64_t tNs, uint32_t cnt, uint32_t decl) {
        PushU64(out, tNs);
        PushU32(out, cnt);
        PushU32(out, decl);
    };
    pushB(0ull, 1u, 0u);
    pushB(12500000ull, 1u, 0u);
    pushB(262500000ull, 2u, 1u);
    pushB(0ull, 1u, 0u);
    NOVA_CHECK(out.Size() == 600u);

    // E (1 * 16 = 16 B)
    PushU16(out, 1u);
    PushU16(out, 2u);
    PushU32(out, 2u);
    PushF32(out, 0.5f);
    PushU32(out, 0u);
    NOVA_CHECK(out.Size() == 616u);

    // K (3 * 8 = 24 B)
    PushF32(out, 0.0f);
    PushF32(out, 0.0f);
    PushF32(out, 0.5f);
    PushF32(out, 1.0f);
    PushF32(out, 1.0f);
    PushF32(out, 0.0f);
    NOVA_CHECK(out.Size() == 640u);

    // O (4 * 32 = 128 B)
    auto pushO = [&](uint16_t nRow, uint8_t kind, int32_t ord, uint16_t mD, uint16_t tD, int32_t hRow, uint32_t vs,
                     uint32_t vc, uint32_t bun) {
        PushU16(out, nRow);
        PushU8(out, kind);
        PushU8(out, 0u);
        PushI32(out, ord);
        PushU16(out, mD);
        PushU16(out, tD);
        PushI32(out, hRow);
        PushU32(out, vs);
        PushU32(out, vc);
        PushU16(out, 0u);
        PushU16(out, 0u);
        PushU32(out, bun);
    };
    pushO(0u, 0u, -2, 0u, 2u, -1, 0u, 2u, 3u);
    pushO(1u, 0u, -1, 1u, 3u, -1, 2u, 1u, 1u);
    pushO(2u, 0u, 2, 0u, 4u, -1, 3u, 1u, 1u);
    pushO(3u, 1u, 1, 1u, 5u, 0, 4u, 1u, 1u);
    NOVA_CHECK(out.Size() == 768u);

    // H (1 * 24 = 24 B)
    PushU32(out, 32u);
    PushU32(out, 1u);
    PushU64(out, 125000000ull);
    PushF32(out, 1.0f);
    PushF32(out, 2.0f);
    NOVA_CHECK(out.Size() == 792u);

    // D (6 * 16 = 96 B)
    const uint64_t dGuids[6] = {0xab00000000000101ull, 0xab00000000000102ull, 0xab00000000000201ull,
                                0xab00000000000202ull, 0xab00000000000203ull, 0xab00000000000204ull};
    const uint16_t dKinds[6] = {5u, 5u, 1u, 1u, 1u, 1u};
    for (int i = 0; i < 6; ++i) {
        PushU64(out, dGuids[i]);
        PushU32(out, 0u);
        PushU16(out, dKinds[i]);
        PushU16(out, 0u);
    }
    NOVA_CHECK(out.Size() == 888u);

    // V (5 * 40 = 200 B)
    auto pushV = [&](uint16_t oRow, uint8_t pathBit, uint32_t layoutId, const char* tag) {
        PushU16(out, oRow);
        PushU8(out, pathBit);
        PushU8(out, 0u);
        PushU32(out, layoutId);
        const Sha256Digest d = ComputeSha256({reinterpret_cast<const uint8_t*>(tag), strlen(tag)});
        PushBytes(out, d.bytes, 32u);
    };
    pushV(0u, 1u, 1u, "fx/0/1");
    pushV(0u, 2u, 2u, "fx/0/2");
    pushV(1u, 1u, 1u, "fx/1/1");
    pushV(2u, 1u, 1u, "fx/2/1");
    pushV(3u, 1u, 3u, "fx/3/1");
    NOVA_CHECK(out.Size() == 1088u);
    return out;
}

void TestEffect7EntryCatalogAndNef1Vector(AllocatorContext a) {
    Array<uint8_t> nef1Body = BuildNef1MicroVectorBody(a);
    Array<uint8_t> nef1Wire = WrapNbl1(a, nef1Body.AsSpan());
    NOVA_CHECK(nef1Wire.Size() == 1092u);
    NOVA_CHECK(DigestEqualsHex(ComputeSha256(nef1Wire.AsSpan()),
                               "af7eac9417e902e748ad3b3b8d5224ee0b3254bd9f140ec7f0cc11e1aae9cadb"));

    auto m1 = WrapNbl1(a, MakeNmt1Body(a, 1u, 101u).AsSpan());
    auto m2 = WrapNbl1(a, MakeNmt1Body(a, 1u, 102u).AsSpan());
    auto t1 = MakeNrg1Solid(a, 4u, 4u, 255u, 0u, 0u, 255u);
    auto t2 = MakeNrg1Solid(a, 4u, 4u, 0u, 255u, 0u, 255u);
    auto t2Alt = MakeNrg1Solid(a, 4u, 4u, 0u, 200u, 55u, 255u);
    auto t3 = MakeNrg1Solid(a, 4u, 4u, 0u, 0u, 255u, 255u);
    auto t4 = MakeNrg1Solid(a, 4u, 4u, 255u, 255u, 0u, 255u);

    const uint32_t effEdges[6] = {1u, 2u, 3u, 4u, 5u, 6u};
    const BuildRecordInput recs[7] = {
        {0xab00000000000001ull, 0u, CatalogKind::Effect, 1u, 1u, nef1Wire.AsSpan(), effEdges, 6u},
        {0xab00000000000101ull, 0u, CatalogKind::Material, 1u, 1u, m1.AsSpan(), nullptr, 0u},
        {0xab00000000000102ull, 0u, CatalogKind::Material, 1u, 1u, m2.AsSpan(), nullptr, 0u},
        {0xab00000000000201ull, 0u, CatalogKind::TextureNrg1, 1u, 1u, t1.AsSpan(), nullptr, 0u},
        {0xab00000000000202ull, 0u, CatalogKind::TextureNrg1, 1u, 1u, t2.AsSpan(), nullptr, 0u},
        {0xab00000000000203ull, 0u, CatalogKind::TextureNrg1, 1u, 1u, t3.AsSpan(), nullptr, 0u},
        {0xab00000000000204ull, 0u, CatalogKind::TextureNrg1, 1u, 1u, t4.AsSpan(), nullptr, 0u},
    };
    const uint32_t root0 = 0u;
    const BuiltCatalog built = BuildNpac(a, {recs, 7u}, {&root0, 1u});
    NOVA_CHECK(built.catalogBytes.Size() == 620u);

    const auto cat = NOVA_GET(PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, built.payloadBlob.Size()));
    const Span<const uint32_t> topo = cat.TopologicalOrder();
    const uint32_t expectedTopo[7] = {1u, 2u, 3u, 4u, 5u, 6u, 0u};
    NOVA_CHECK(topo.Size() == 7u);
    for (int i = 0; i < 7; ++i) {
        NOVA_CHECK(topo[i] == expectedTopo[i]);
    }

    // Mutate only texture 0202 (record 4) -> ONLY closure digests 0 and 4 change!
    BuildRecordInput recsMut[7];
    for (int i = 0; i < 7; ++i) {
        recsMut[i] = recs[i];
    }
    recsMut[4].wirePayload = t2Alt.AsSpan();
    const BuiltCatalog builtMut = BuildNpac(a, {recsMut, 7u}, {&root0, 1u});
    const auto catMut =
        NOVA_GET(PresentationCatalog::Parse(a, builtMut.catalogBytes.AsSpan(), true, builtMut.payloadBlob.Size()));
    NOVA_CHECK(cat.ClosureDigest(0u) != catMut.ClosureDigest(0u));
    NOVA_CHECK(cat.ClosureDigest(4u) != catMut.ClosureDigest(4u));
    for (uint32_t idx : {1u, 2u, 3u, 5u, 6u}) {
        NOVA_CHECK(cat.ClosureDigest(idx) == catMut.ClosureDigest(idx));
    }

    // Mount full 7-entry effect catalog cleanly
    PresentationCatalogMount mount(a, 10u, 20u);
    const PresentationCatalog::RootRequest effRoot{0xab00000000000001ull, 0u};
    NOVA_CHECK(mount.PrepareCandidate(built.catalogBytes.AsSpan(), built.payloadBlob.AsSpan(), {&effRoot, 1u}));
    NOVA_CHECK(mount.CommitCandidate() && mount.ActiveLeaseCount() == 7u);

    // Targeted corruption vectors from effect-cook.md §5 & P00:
    // 1) Flip 1 bit keeping outer SHA-256 -> PayloadDigest rejection
    {
        Array<uint8_t> badWire = CloneBytes(a, nef1Wire.AsSpan());
        badWire.Data()[4u] ^= 1u;
        CatalogDiagnostic diag{};
        NOVA_CHECK(!VerifyCatalogRecordPayload(cat, 0u, badWire.AsSpan(), {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::PayloadDigest);
    }
    // 2) Body offset 132 (V.count: 5 -> 6), recompute SHA-256 -> BodyDecode rejection
    {
        Array<uint8_t> badBody = CloneBytes(a, nef1Body.AsSpan());
        PatchU32(badBody, 132u, 6u);
        CatalogDiagnostic diag{};
        NOVA_CHECK(!EffectBodyView::Parse(badBody.AsSpan(), 1u, 0xab00000000000001ull, 0u, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::BodyDecode);
    }
    // 3) Body offset 752 (O[3].variantSpan.start: 4 -> 5), recompute SHA-256 -> BodyDecode rejection
    {
        Array<uint8_t> badBody = CloneBytes(a, nef1Body.AsSpan());
        PatchU32(badBody, 752u, 5u);
        CatalogDiagnostic diag{};
        NOVA_CHECK(!EffectBodyView::Parse(badBody.AsSpan(), 1u, 0xab00000000000001ull, 0u, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::BodyDecode);
    }
    // 4) Drop edge to record 4 and add record 4 as root -> catalog reaches all 7 records,
    //    but NEF1 D-table vs NPAC edge parity MUST reject!
    {
        const uint32_t dropEdges[5] = {1u, 2u, 3u, 5u, 6u};
        const uint32_t twoRoots[2] = {0u, 4u};
        BuildRecordInput recsDrop[7];
        for (int i = 0; i < 7; ++i) {
            recsDrop[i] = recs[i];
        }
        recsDrop[0].edges = dropEdges;
        recsDrop[0].edgeCount = 5u;
        const BuiltCatalog badCat = BuildNpac(a, {recsDrop, 7u}, {twoRoots, 2u});
        CatalogDiagnostic diag{};
        NOVA_CHECK(!mount.PrepareCandidate(badCat.catalogBytes.AsSpan(), badCat.payloadBlob.AsSpan(), {&effRoot, 1u},
                                           {}, 64u, {}, {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::CrossReference);
        NOVA_CHECK(mount.ActiveLeaseCount() == 7u);
    }

    PassGroup("G6_effect_7entry_and_1092B_nef1");
}

// ============================================================================
// Group 7: SPN1 Spine Gate Delegation to P03 (spine.md §2.3 & P00 spine_gate_v1)
// ============================================================================
Array<uint8_t> BuildSpn1VectorBody(AllocatorContext a) {
    Array<uint8_t> out(a);
    PushBytes(out, "SPN1", 4u);
    PushU16(out, 1u);    // version
    PushU8(out, 1u);     // format: JSON
    PushU8(out, 0u);     // reserved
    PushU32(out, 324u);  // totalBytes
    PushF32(out, 1.0f);  // scale
    PushU16(out, 4u);    // export major
    PushU16(out, 2u);    // export minor
    PushU16(out, 43u);   // export patch
    PushU16(out, 0u);    // reserved
    PushU32(out, 3u);    // capabilityBits (two-color | sequence)
    PushU32(out, 0u);    // reserved
    // 4 ranges: (64,100), (164,80), (244,48), (292,32)
    PushU32(out, 64u);
    PushU32(out, 100u);
    PushU32(out, 164u);
    PushU32(out, 80u);
    PushU32(out, 244u);
    PushU32(out, 48u);
    PushU32(out, 292u);
    PushU32(out, 32u);
    NOVA_CHECK(out.Size() == 64u);

    for (uint32_t i = 0u; i < 100u; ++i) {
        PushU8(out, uint8_t('{'));
    }
    for (uint32_t i = 0u; i < 80u; ++i) {
        PushU8(out, uint8_t('A'));
    }
    // 2 pages (24 B each)
    auto pushPage = [&](AssetGUID texGuid) {
        PushU64(out, texGuid);
        PushU32(out, 512u);
        PushU32(out, 512u);
        PushU8(out, 0u);
        PushU8(out, 1u);
        PushU8(out, 1u);
        PushU8(out, 0u);
        PushU8(out, 0u);
        PushU8(out, 0u);
        PushU8(out, 0u);
        PushU8(out, 0u);
    };
    pushPage(0x21ull);
    pushPage(0x22ull);
    // Capacity table (8 * u32 = 32 B)
    const uint32_t caps[8] = {32u, 16u, 64u, 192u, 8u, 512u, 1024u, 8u};
    for (int i = 0; i < 8; ++i) {
        PushU32(out, caps[i]);
    }
    NOVA_CHECK(out.Size() == 324u);
    return out;
}

Result<void> MockP03SpineValidator(void* ctx, uint16_t bodyVersion, Bytes body, CatalogDiagnostic*) {
    uint32_t* callCount = static_cast<uint32_t*>(ctx);
    ++(*callCount);
    if (bodyVersion != 1u || body.Size() < 64u) {
        return Error{ErrorCode::IncompatibleContent, "MockP03", "bad spine body"};
    }
    return {};
}

void TestSpineGateDelegation(AllocatorContext a) {
    Array<uint8_t> spnBody = BuildSpn1VectorBody(a);
    Array<uint8_t> spnWire = WrapNbl1(a, spnBody.AsSpan());
    NOVA_CHECK(spnWire.Size() == 328u);

    auto p1 = MakeNrg1Solid(a, 2u, 2u, 255u, 0u, 0u, 255u);
    auto p2 = MakeNrg1Solid(a, 2u, 2u, 0u, 255u, 0u, 255u);
    const uint32_t spnEdges[2] = {1u, 2u};
    const BuildRecordInput recs[3] = {
        {0x11ull, 0u, CatalogKind::Spine, 1u, 1u, spnWire.AsSpan(), spnEdges, 2u},
        {0x21ull, 0u, CatalogKind::TextureNrg1, 1u, 1u, p1.AsSpan(), nullptr, 0u},
        {0x22ull, 0u, CatalogKind::TextureNrg1, 1u, 1u, p2.AsSpan(), nullptr, 0u},
    };
    const uint32_t root0 = 0u;
    const BuiltCatalog built = BuildNpac(a, {recs, 3u}, {&root0, 1u});
    const PresentationCatalog::RootRequest req{0x11ull, 0u};

    // 1) Disabled Spine extension (no P03 hook) -> rejected with UnsupportedPlatform!
    PresentationCatalogMount mount(a, 5u, 6u);
    CatalogDiagnostic diag{};
    NOVA_CHECK(!mount.PrepareCandidate(built.catalogBytes.AsSpan(), built.payloadBlob.AsSpan(), {&req, 1u}, {}, 64u, {},
                                       {}, &diag));
    NOVA_CHECK(diag.code == ErrorCode::UnsupportedPlatform);
    NOVA_CHECK(!mount.HasCandidate() && mount.ActiveLeaseCount() == 0u);

    // 2) Enabled mock P03 private validator -> mounts cleanly and invokes P03 hook
    uint32_t p03Calls = 0u;
    CatalogValidationHooks hooks{};
    hooks.spineValidator = {&p03Calls, &MockP03SpineValidator};
    NOVA_CHECK(mount.PrepareCandidate(built.catalogBytes.AsSpan(), built.payloadBlob.AsSpan(), {&req, 1u}, hooks));
    NOVA_CHECK(mount.CommitCandidate() && p03Calls == 1u && mount.ActiveLeaseCount() == 3u);

    // 3) Corrupt SPN1 pageTable section length 48 -> 47 (recomputed outer SHA) -> P07 rejects BEFORE P03 hook!
    {
        Array<uint8_t> badBody = CloneBytes(a, spnBody.AsSpan());
        PatchU32(badBody, 32u + 2u * 8u + 4u, 47u);
        Array<uint8_t> badWire = WrapNbl1(a, badBody.AsSpan());
        const BuildRecordInput badRecs[3] = {
            {0x11ull, 0u, CatalogKind::Spine, 1u, 1u, badWire.AsSpan(), spnEdges, 2u},
            {0x21ull, 0u, CatalogKind::TextureNrg1, 1u, 1u, p1.AsSpan(), nullptr, 0u},
            {0x22ull, 0u, CatalogKind::TextureNrg1, 1u, 1u, p2.AsSpan(), nullptr, 0u},
        };
        const BuiltCatalog badBuilt = BuildNpac(a, {badRecs, 3u}, {&root0, 1u});
        const uint32_t beforeCalls = p03Calls;
        NOVA_CHECK(!mount.PrepareCandidate(badBuilt.catalogBytes.AsSpan(), badBuilt.payloadBlob.AsSpan(), {&req, 1u},
                                           hooks, 64u, {}, {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::BodyDecode && p03Calls == beforeCalls);
    }

    PassGroup("G7_spn1_spine_p03_delegation");
}

// ============================================================================
// Group 8: Dependency Graph, Cycles, Overlap, Duplicate, Dangling & Capacity
// ============================================================================
void TestGraphCyclesAndMalformedVectors(AllocatorContext a) {
    auto red = MakeNrg1Solid(a, 1u, 1u, 255u, 0u, 0u, 255u);
    auto green = MakeNrg1Solid(a, 1u, 1u, 0u, 255u, 0u, 255u);
    auto blue = MakeNrg1Solid(a, 1u, 1u, 0u, 0u, 255u, 255u);

    // 1) Payload overlap (record 1 offset 12 -> 11)
    {
        const BuildRecordInput recs[2] = {
            {0x100u, 0u, CatalogKind::TextureNrg1, 1u, 1u, red.AsSpan(), nullptr, 0u},
            {0x200u, 0u, CatalogKind::TextureNrg1, 1u, 1u, green.AsSpan(), nullptr, 0u},
        };
        const uint32_t roots[2] = {0u, 1u};
        BuiltCatalog built = BuildNpac(a, {recs, 2u}, {roots, 2u});
        PatchU32(built.catalogBytes, 32u + 80u + 24u, 11u);
        CatalogDiagnostic diag{};
        NOVA_CHECK(!PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, 24u, {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::PayloadBounds);
    }

    // 2) Duplicate GUID (record 1 GUID = record 0 GUID)
    {
        const BuildRecordInput recs[2] = {
            {0x100u, 0u, CatalogKind::TextureNrg1, 1u, 1u, red.AsSpan(), nullptr, 0u},
            {0x100u, 0u, CatalogKind::TextureNrg1, 1u, 1u, green.AsSpan(), nullptr, 0u},
        };
        const uint32_t roots[2] = {0u, 1u};
        const BuiltCatalog built = BuildNpac(a, {recs, 2u}, {roots, 2u});
        CatalogDiagnostic diag{};
        NOVA_CHECK(!PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, 24u, {}, &diag));
        NOVA_CHECK(diag.code == ErrorCode::DuplicateKey);
    }

    // 3) Dangling edge (target = 5 >= N)
    {
        const uint32_t badEdge = 5u;
        const BuildRecordInput recs[2] = {
            {0x100u, 0u, CatalogKind::Material, 1u, 1u, red.AsSpan(), &badEdge, 1u},
            {0x200u, 0u, CatalogKind::TextureNrg1, 1u, 1u, green.AsSpan(), nullptr, 0u},
        };
        const uint32_t roots[2] = {0u, 1u};
        const BuiltCatalog built = BuildNpac(a, {recs, 2u}, {roots, 2u});
        CatalogDiagnostic diag{};
        NOVA_CHECK(!PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, 24u, {}, &diag));
        NOVA_CHECK(diag.code == ErrorCode::MissingDependency && diag.layer == CatalogErrorLayer::EdgeTable);
    }

    // 4) Self-loop (0 -> 0)
    {
        const uint32_t selfEdge = 0u;
        const BuildRecordInput rec = {0x100u, 0u, CatalogKind::Material, 1u, 1u, red.AsSpan(), &selfEdge, 1u};
        const uint32_t root = 0u;
        const BuiltCatalog built = BuildNpac(a, {&rec, 1u}, {&root, 1u});
        CatalogDiagnostic diag{};
        NOVA_CHECK(!PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, 12u, {}, &diag));
        NOVA_CHECK(diag.code == ErrorCode::CyclicDependency && diag.cycleCount == 2u && diag.cycleGuids[0] == 0x100u);
    }

    // 5) 2-node mutual cycle (0xA00 <-> 0xB00) reports both GUIDs!
    {
        const uint32_t e0 = 1u;
        const uint32_t e1 = 0u;
        const BuildRecordInput recs[2] = {
            {0xA00u, 0u, CatalogKind::Material, 1u, 1u, red.AsSpan(), &e0, 1u},
            {0xB00u, 0u, CatalogKind::Material, 1u, 1u, green.AsSpan(), &e1, 1u},
        };
        const uint32_t root = 0u;
        const BuiltCatalog built = BuildNpac(a, {recs, 2u}, {&root, 1u});
        CatalogDiagnostic diag{};
        NOVA_CHECK(!PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, 24u, {}, &diag));
        NOVA_CHECK(diag.code == ErrorCode::CyclicDependency && diag.layer == CatalogErrorLayer::DependencyGraph);
        NOVA_CHECK(diag.cycleCount == 3u && diag.cycleGuids[0] == 0xA00u && diag.cycleGuids[1] == 0xB00u &&
                   diag.cycleGuids[2] == 0xA00u);
    }

    // 6) 3-node cycle (0x1 -> 0x2 -> 0x3 -> 0x1)
    {
        const uint32_t e0 = 1u, e1 = 2u, e2 = 0u;
        const BuildRecordInput recs[3] = {
            {0x10u, 0u, CatalogKind::Material, 1u, 1u, red.AsSpan(), &e0, 1u},
            {0x20u, 0u, CatalogKind::Material, 1u, 1u, green.AsSpan(), &e1, 1u},
            {0x30u, 0u, CatalogKind::Material, 1u, 1u, blue.AsSpan(), &e2, 1u},
        };
        const uint32_t root = 0u;
        const BuiltCatalog built = BuildNpac(a, {recs, 3u}, {&root, 1u});
        CatalogDiagnostic diag{};
        NOVA_CHECK(!PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, 36u, {}, &diag));
        NOVA_CHECK(diag.code == ErrorCode::CyclicDependency && diag.cycleCount == 4u);
    }

    // 7) Unreachable record (record 1 not reachable from root 0)
    {
        const BuildRecordInput recs[2] = {
            {0x100u, 0u, CatalogKind::TextureNrg1, 1u, 1u, red.AsSpan(), nullptr, 0u},
            {0x200u, 0u, CatalogKind::TextureNrg1, 1u, 1u, green.AsSpan(), nullptr, 0u},
        };
        const uint32_t root = 0u;
        const BuiltCatalog built = BuildNpac(a, {recs, 2u}, {&root, 1u});
        CatalogDiagnostic diag{};
        NOVA_CHECK(!PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, 24u, {}, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::RootTable && diag.recordIndex == 1u && diag.guid == 0x200u);
    }

    // 8) Non-root request & closure over-capacity rejection
    {
        const uint32_t e0 = 1u;
        auto m1 = WrapNbl1(a, MakeNmt1Body(a, 1u, 1u).AsSpan());
        const BuildRecordInput recs[2] = {
            {0x100u, 0u, CatalogKind::Material, 1u, 1u, m1.AsSpan(), &e0, 1u},
            {0x200u, 0u, CatalogKind::TextureNrg1, 1u, 1u, green.AsSpan(), nullptr, 0u},
        };
        const uint32_t root = 0u;
        const BuiltCatalog built = BuildNpac(a, {recs, 2u}, {&root, 1u});
        const auto cat = NOVA_GET(PresentationCatalog::Parse(a, built.catalogBytes.AsSpan(), true, built.payloadBlob.Size()));
        const PresentationCatalog::RootRequest nonRoot{0x200u, 0u};
        CatalogDiagnostic diag{};
        NOVA_CHECK(!cat.CollectRootClosure(a, {&nonRoot, 1u}, 16u, &diag));
        NOVA_CHECK(diag.layer == CatalogErrorLayer::RootTable);
        const PresentationCatalog::RootRequest validRoot{0x100u, 0u};
        NOVA_CHECK(cat.CollectRootClosure(a, {&validRoot, 1u}, 1u, &diag).Code() == ErrorCode::OutOfCapacity);
    }

    PassGroup("G8_cycles_overlap_dup_dangling_capacity");
}

// ============================================================================
// Group 9: Lease Release on Mid-Closure Failure, Candidate Swap & Stale Ticket
// ============================================================================
struct FailOnRecordContext {
    uint32_t targetRecordIndex = UINT32_MAX;
    uint32_t hits = 0u;
};

ErrorCode FailOnRecordHook(void* ctx, uint32_t recordIndex, const CatalogRecord&) {
    auto* c = static_cast<FailOnRecordContext*>(ctx);
    if (recordIndex == c->targetRecordIndex) {
        ++c->hits;
        return ErrorCode::IOError;
    }
    return ErrorCode::Ok;
}

void MoveAssignCatalogAlias(PresentationCatalog& dst, PresentationCatalog& src) noexcept {
    dst = std::move(src);
}

void TestLeaseReleaseAndCandidateSwap(HeapAllocator& heap) {
    const AllocatorContext a = heap.Context();
    auto red = MakeNrg1Solid(a, 2u, 2u, 255u, 0u, 0u, 255u);
    auto green = MakeNrg1Solid(a, 2u, 2u, 0u, 255u, 0u, 255u);
    auto blue = MakeNrg1Solid(a, 2u, 2u, 0u, 0u, 255u, 255u);
    auto mA = WrapNbl1(a, MakeNmt1Body(a, 1u, 10u).AsSpan());
    auto mB = WrapNbl1(a, MakeNmt1Body(a, 1u, 20u).AsSpan());

    // Catalog A: Material 0x1000 depends on red(0x2001) & green(0x2002)
    const uint32_t edgesA[2] = {1u, 2u};
    const BuildRecordInput recsA[3] = {
        {0x1000u, 0u, CatalogKind::Material, 1u, 1u, mA.AsSpan(), edgesA, 2u},
        {0x2001u, 0u, CatalogKind::TextureNrg1, 1u, 1u, red.AsSpan(), nullptr, 0u},
        {0x2002u, 0u, CatalogKind::TextureNrg1, 1u, 1u, green.AsSpan(), nullptr, 0u},
    };
    const uint32_t root0 = 0u;
    const BuiltCatalog catA = BuildNpac(a, {recsA, 3u}, {&root0, 1u});

    // Catalog B: Material 0x1000 (v2) depends on green(0x2002) & blue(0x2003)
    const BuildRecordInput recsB[3] = {
        {0x1000u, 0u, CatalogKind::Material, 1u, 2u, mB.AsSpan(), edgesA, 2u},
        {0x2002u, 0u, CatalogKind::TextureNrg1, 1u, 2u, green.AsSpan(), nullptr, 0u},
        {0x2003u, 0u, CatalogKind::TextureNrg1, 1u, 2u, blue.AsSpan(), nullptr, 0u},
    };
    const BuiltCatalog catB = BuildNpac(a, {recsB, 3u}, {&root0, 1u});

    // Round 8: PresentationCatalog move-construct, move-assign over non-empty, self-move & moved-from fail-closed
    {
        const size_t beforeMoveBytes = heap.ActiveBytes();
        const size_t beforeMoveCount = heap.ActiveCount();
        {
            const PresentationCatalog::RootRequest rootReq{0x1000u, 0u};
            auto parsedA = NOVA_GET(
                PresentationCatalog::Parse(a, catA.catalogBytes.AsSpan(), true, catA.payloadBlob.Size()));
            const Sha256Digest digestA = parsedA.CatalogDigest();
            const uint64_t totalA = parsedA.TotalPayloadBytes();
            NOVA_CHECK(parsedA.MajorVersion() == 1u && totalA == catA.payloadBlob.Size() && !digestA.IsZero());

            // 1) Move-construct: destination keeps everything, moved-from scalars zeroed & queries fail closed
            PresentationCatalog movedCtor(std::move(parsedA));
            NOVA_CHECK(movedCtor.MajorVersion() == 1u && movedCtor.MinorVersion() == 0u);
            NOVA_CHECK(movedCtor.TotalPayloadBytes() == totalA && movedCtor.CatalogDigest() == digestA);
            NOVA_CHECK(movedCtor.Records().Size() == 3u && movedCtor.Roots().Size() == 1u);
            NOVA_CHECK(movedCtor.FindRecord(0x2001u, 0u) != nullptr);

            NOVA_CHECK(parsedA.MajorVersion() == 0u && parsedA.MinorVersion() == 0u);
            NOVA_CHECK(parsedA.FeatureFlags() == 0u && parsedA.TotalPayloadBytes() == 0u);
            NOVA_CHECK(parsedA.CatalogDigest().IsZero());
            NOVA_CHECK(parsedA.Records().Size() == 0u && parsedA.Roots().Size() == 0u);
            NOVA_CHECK(parsedA.TopologicalOrder().Size() == 0u);
            NOVA_CHECK(parsedA.FindRecordIndex(0x1000u, 0u) == UINT32_MAX);
            NOVA_CHECK(parsedA.FindRecord(0x1000u, 0u) == nullptr);
            NOVA_CHECK(!parsedA.IsRootIndex(0u) && parsedA.FindRootRecordIndex(0x1000u, 0u) == UINT32_MAX);
            NOVA_CHECK(parsedA.Edges(0u).Size() == 0u && parsedA.ClosureDigest(0u).IsZero());
            NOVA_CHECK(!parsedA.SlicePayload(0u, catA.payloadBlob.AsSpan()));
            NOVA_CHECK(!parsedA.CollectRootClosure(a, {&rootReq, 1u}, 16u));

            // 2) Move-assign over non-empty catalog B: releases B cleanly, transfers A, zeroes moved-from
            auto targetB = NOVA_GET(
                PresentationCatalog::Parse(a, catB.catalogBytes.AsSpan(), true, catB.payloadBlob.Size()));
            NOVA_CHECK(targetB.FindRecord(0x2003u, 0u) != nullptr);
            targetB = std::move(movedCtor);
            NOVA_CHECK(targetB.MajorVersion() == 1u && targetB.TotalPayloadBytes() == totalA);
            NOVA_CHECK(targetB.CatalogDigest() == digestA);
            NOVA_CHECK(targetB.FindRecord(0x2001u, 0u) != nullptr && targetB.FindRecord(0x2003u, 0u) == nullptr);

            NOVA_CHECK(movedCtor.MajorVersion() == 0u && movedCtor.TotalPayloadBytes() == 0u);
            NOVA_CHECK(movedCtor.CatalogDigest().IsZero() && movedCtor.Records().Size() == 0u);
            NOVA_CHECK(movedCtor.Edges(0u).Size() == 0u && movedCtor.ClosureDigest(0u).IsZero());
            NOVA_CHECK(!movedCtor.SlicePayload(0u, catA.payloadBlob.AsSpan()));
            NOVA_CHECK(!movedCtor.CollectRootClosure(a, {&rootReq, 1u}, 16u));

            // 3) Self-move assignment preserves all state cleanly
            MoveAssignCatalogAlias(targetB, targetB);
            NOVA_CHECK(targetB.MajorVersion() == 1u && targetB.TotalPayloadBytes() == totalA);
            NOVA_CHECK(targetB.CatalogDigest() == digestA && targetB.Records().Size() == 3u);
            NOVA_CHECK(targetB.FindRecord(0x2001u, 0u) != nullptr);
            NOVA_CHECK(targetB.Edges(0u).Size() == 2u && !targetB.ClosureDigest(0u).IsZero());
            NOVA_CHECK(targetB.SlicePayload(0u, catA.payloadBlob.AsSpan()).IsOk());
        }
        NOVA_CHECK(heap.ActiveBytes() == beforeMoveBytes && heap.ActiveCount() == beforeMoveCount);
    }

    // Invalid mount session/world fail-closed check
    {
        PresentationCatalogMount badSessionMount(a, 0u, 88u, 1u);
        const PresentationCatalog::RootRequest req0{0x1000u, 0u};
        CatalogDiagnostic badDiag{};
        NOVA_CHECK(badSessionMount.PrepareCandidate(catA.catalogBytes.AsSpan(), catA.payloadBlob.AsSpan(), {&req0, 1u},
                                                    {}, 64u, {}, {}, &badDiag)
                       .Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(badDiag.layer == CatalogErrorLayer::RuntimeMount);
        NOVA_CHECK(!badSessionMount.HasCandidate() && !badSessionMount.HasActive());
        NOVA_CHECK(badSessionMount.CommitCandidate().Code() == ErrorCode::InvalidState);
    }

    PresentationCatalogMount mount(a, 77u, 88u, 1u);
    const PresentationCatalog::RootRequest req{0x1000u, 0u};

    // Step 1: Commit Catalog A (epoch 1)
    NOVA_CHECK(mount.PrepareCandidate(catA.catalogBytes.AsSpan(), catA.payloadBlob.AsSpan(), {&req, 1u}));
    NOVA_CHECK(mount.CommitCandidate());
    NOVA_CHECK(mount.ActiveEpoch() == 1u && mount.ActiveLeaseCount() == 3u);
    const size_t baselineActiveBytes = heap.ActiveBytes();
    const size_t baselineActiveCount = heap.ActiveCount();

    // Explicit RollbackCandidate() after successful prepare releases all candidate leases & keeps Active A intact
    {
        NOVA_CHECK(mount.PrepareCandidate(catB.catalogBytes.AsSpan(), catB.payloadBlob.AsSpan(), {&req, 1u}));
        NOVA_CHECK(mount.HasCandidate() && mount.CandidateEpoch() == 2u && mount.CandidateLeaseCount() == 3u);
        mount.RollbackCandidate();
        NOVA_CHECK(!mount.HasCandidate() && mount.CandidateEpoch() == 0u && mount.CandidateLeaseCount() == 0u);
        NOVA_CHECK(mount.CommitCandidate().Code() == ErrorCode::InvalidState);
        NOVA_CHECK(mount.ActiveEpoch() == 1u && mount.ActiveLeaseCount() == 3u);
        NOVA_CHECK(NOVA_GET(mount.AcquireActiveLease(0x2001u, 0u)).Bytes()[8] == 255u);
        NOVA_CHECK(heap.ActiveBytes() == baselineActiveBytes && heap.ActiveCount() == baselineActiveCount);

        // Staging a second candidate over an uncommitted candidate atomically rolls back the first
        NOVA_CHECK(mount.PrepareCandidate(catB.catalogBytes.AsSpan(), catB.payloadBlob.AsSpan(), {&req, 1u}));
        NOVA_CHECK(mount.CandidateEpoch() == 3u);
        NOVA_CHECK(mount.PrepareCandidate(catA.catalogBytes.AsSpan(), catA.payloadBlob.AsSpan(), {&req, 1u}));
        NOVA_CHECK(mount.HasCandidate() && mount.CandidateEpoch() == 4u && mount.CandidateLeaseCount() == 3u);
        mount.RollbackCandidate();
        NOVA_CHECK(heap.ActiveBytes() == baselineActiveBytes && heap.ActiveCount() == baselineActiveCount);
    }

    // Hold an external reader lease on Catalog A's red texture before attempting swap
    ReadLease pinnedRed = NOVA_GET(mount.AcquireActiveLease(0x2001u, 0u));
    NOVA_CHECK(pinnedRed.Bytes()[8] == 255u && pinnedRed.Bytes()[9] == 0u);

    // Step 2: Attempt Catalog B (epoch 5), injecting failure on the LAST item in topo order (record 0,
    // AFTER records 1 & 2 have already been loaded, published, and leased in candidate AssetManager!)
    FailOnRecordContext faultCtx{0u, 0u};
    CatalogValidationHooks faultHooks{};
    faultHooks.faultHook = {&faultCtx, &FailOnRecordHook};
    CatalogDiagnostic diag{};
    NOVA_CHECK(!mount.PrepareCandidate(catB.catalogBytes.AsSpan(), catB.payloadBlob.AsSpan(), {&req, 1u}, faultHooks,
                                       64u, {}, {}, &diag));
    NOVA_CHECK(faultCtx.hits == 1u);
    NOVA_CHECK(diag.code == ErrorCode::IOError && diag.activeEpoch == 1u && diag.candidateEpoch == 5u);
    NOVA_CHECK(diag.activeLeaseCount == 3u && diag.inFlightBytes == 0u);
    NOVA_CHECK(!mount.HasCandidate() && mount.CandidateLeaseCount() == 0u);
    // Active Catalog A is completely untouched!
    NOVA_CHECK(mount.ActiveEpoch() == 1u && mount.ActiveLeaseCount() == 3u);
    NOVA_CHECK(NOVA_GET(mount.AcquireActiveLease(0x2001u, 0u)).Bytes()[8] == 255u);
    // Drop pinnedRed and verify ZERO leaked temporary allocations/leases from failed candidate B!
    pinnedRed = {};
    NOVA_CHECK(heap.ActiveBytes() == baselineActiveBytes && heap.ActiveCount() == baselineActiveCount);

    // Step 3: Valid retry of Catalog B (epoch 6) succeeds and activates once!
    NOVA_CHECK(mount.PrepareCandidate(catB.catalogBytes.AsSpan(), catB.payloadBlob.AsSpan(), {&req, 1u}));
    NOVA_CHECK(mount.HasCandidate() && mount.CandidateEpoch() == 6u && mount.CandidateLeaseCount() == 3u);
    NOVA_CHECK(mount.CommitCandidate());
    NOVA_CHECK(!mount.HasCandidate() && mount.ActiveEpoch() == 6u && mount.ActiveLeaseCount() == 3u);
    NOVA_CHECK(NOVA_GET(mount.AcquireActiveLease(0x2003u, 0u)).Bytes()[10] == 255u);
    NOVA_CHECK(!mount.AcquireActiveLease(0x2001u, 0u)); // old Catalog A red no longer in active Catalog B

    // Step 4: Verify concurrent reader cancellation & late stale-ticket rejection on AssetManager
    {
        AssetManager mgr(a, Domain{77u, 99u, 88u});
        const AssetKey key{0x9999u, AssetType::Texture, 0u};
        const Content spec{1u, uint32_t(red.Size()), Fnv1a64(red.Data(), red.Size())};
        auto r1 = NOVA_GET(mgr.Load<Texture>(key, spec));
        auto r2 = NOVA_GET(mgr.Load<Texture>(key, spec));
        NOVA_CHECK(r1.started && !r2.started);
        // Cancel first reader: second reader still active so load stays pending
        NOVA_CHECK(mgr.Cancel(r1.subscription));
        // Cancel second reader: load stops, late Complete MUST be rejected with StaleLease
        NOVA_CHECK(mgr.Cancel(r2.subscription));
        NOVA_CHECK(mgr.Complete(r1.subscription.ticket, red.AsSpan()).Code() == ErrorCode::StaleLease);
        NOVA_CHECK(mgr.PendingBytes() == 0u);
    }

    mount.Reset();
    NOVA_CHECK(!mount.HasActive() && mount.ActiveLeaseCount() == 0u);

    PassGroup("G9_lease_release_candidate_swap_stale_ticket");
}

} // namespace

int main() {
    HeapAllocator heap;
    {
        const AllocatorContext a = heap.Context();
        TestEmptyAndTwoTextureVector(a);
        TestGuid64Distinction(a);
        TestTypeMappingAndNbl1Envelope(a);
        TestNat2AndNsm1CrossValidation(a);
        TestPrefabTreeVectorAndMix64(a);
        TestEffect7EntryCatalogAndNef1Vector(a);
        TestSpineGateDelegation(a);
        TestGraphCyclesAndMalformedVectors(a);
        TestLeaseReleaseAndCandidateSwap(heap);
    }
    NOVA_CHECK(heap.ActiveCount() == 0u);
    NOVA_CHECK(heap.ActiveBytes() == 0u);
    NOVA_CHECK(heap.InvalidDeallocationCount() == 0u);
    NOVA_CHECK(heap.CrossContextDeallocationCount() == 0u);
    printf("NOVA_P07_ASSET_READ_TESTS groups=%u checks=%u leaks=0\n", g_groups, g_checks);
    return 0;
}
