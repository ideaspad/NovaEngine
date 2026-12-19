// P23 Presentation Assembly, TD-019 Per-Material Pipeline Registry, V00 & V17 Zero-STL Tests.
#include <stdio.h>
#include <string.h>

#include "memory/allocator.hpp"
#include "presentation/contract/contract.hpp"
#include "presentation_assembly.hpp"
#include "presentation_catalog.hpp"
#include "presentation_time.hpp"
#include "quality_controller.hpp"
#include "script_world_api.hpp"
#include "tween.hpp"

namespace {

using namespace nova;
using namespace nova::runtime2d::presentation;

#define CHECK(expr)                                                           \
    do {                                                                      \
        if (!(expr)) {                                                        \
            printf("FAIL line %d: %s\n", __LINE__, #expr);                    \
            return false;                                                     \
        }                                                                     \
    } while (0)

void AppendU16LE(Array<uint8_t>& buf, uint16_t v) noexcept {
    (void)buf.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
    (void)buf.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

void AppendU32LE(Array<uint8_t>& buf, uint32_t v) noexcept {
    (void)buf.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
    (void)buf.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    (void)buf.TryPushBack(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    (void)buf.TryPushBack(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

void AppendU64LE(Array<uint8_t>& buf, uint64_t v) noexcept {
    AppendU32LE(buf, static_cast<uint32_t>(v & UINT64_C(0xFFFFFFFF)));
    AppendU32LE(buf, static_cast<uint32_t>(v >> 32u));
}

void AppendBytes(Array<uint8_t>& buf, const uint8_t* data, size_t len) noexcept {
    for (size_t i = 0u; i < len; ++i) {
        (void)buf.TryPushBack(data[i]);
    }
}

struct TestNpacRecordSpec {
    uint64_t guid = 0u;
    uint32_t variant = 0u;
    uint16_t kind = 1u;
    uint16_t bodyVersion = 1u;
    uint64_t contentVersion = 1u;
    const uint8_t* payload = nullptr;
    uint32_t payloadLen = 0u;
    const uint32_t* edges = nullptr;
    uint32_t edgeCount = 0u;
};

bool BuildNpacBinary(AllocatorContext alloc, Span<const TestNpacRecordSpec> specs, Span<const uint32_t> roots,
                     Array<uint8_t>& outCatalog, Array<uint8_t>& outPayload) noexcept {
    outCatalog.Clear();
    outPayload.Clear();
    uint32_t totalEdges = 0u;
    for (size_t i = 0u; i < specs.Size(); ++i) {
        totalEdges += specs[i].edgeCount;
    }
    const size_t catBytes = kNpacHeaderBytes + specs.Size() * kNpacRecordBytes + static_cast<size_t>(totalEdges) * 4u +
                            roots.Size() * 4u;
    if (!outCatalog.Reserve(catBytes)) {
        return false;
    }

    // Header (32B)
    AppendU32LE(outCatalog, kNpacMagic);
    AppendU16LE(outCatalog, kNpacMajorV1);
    AppendU16LE(outCatalog, kNpacMinorV1);
    AppendU32LE(outCatalog, 0u); // features
    AppendU32LE(outCatalog, static_cast<uint32_t>(specs.Size()));
    AppendU32LE(outCatalog, totalEdges);
    AppendU32LE(outCatalog, static_cast<uint32_t>(roots.Size()));
    AppendU32LE(outCatalog, 0u); // reserved0
    AppendU32LE(outCatalog, 0u); // reserved1

    uint64_t payloadOffset = 0u;
    uint32_t edgeCursor = 0u;
    for (size_t i = 0u; i < specs.Size(); ++i) {
        const TestNpacRecordSpec& s = specs[i];
        const Span<const uint8_t> body(s.payload, s.payloadLen);
        const LayoutDigest32 sha = ComputeSha256(body);
        AppendU64LE(outCatalog, s.guid);
        AppendU32LE(outCatalog, s.variant);
        AppendU16LE(outCatalog, s.kind);
        AppendU16LE(outCatalog, s.bodyVersion);
        AppendU64LE(outCatalog, s.contentVersion);
        AppendU64LE(outCatalog, payloadOffset);
        AppendU32LE(outCatalog, s.payloadLen);
        AppendU32LE(outCatalog, edgeCursor);
        AppendU32LE(outCatalog, s.edgeCount);
        AppendU32LE(outCatalog, 0u); // reserved
        AppendBytes(outCatalog, sha.bytes.Data(), 32u);

        if (!outPayload.Reserve(outPayload.Size() + s.payloadLen)) {
            return false;
        }
        AppendBytes(outPayload, s.payload, s.payloadLen);
        payloadOffset += s.payloadLen;
        edgeCursor += s.edgeCount;
    }
    for (size_t i = 0u; i < specs.Size(); ++i) {
        for (uint32_t e = 0u; e < specs[i].edgeCount; ++e) {
            AppendU32LE(outCatalog, specs[i].edges[e]);
        }
    }
    for (size_t r = 0u; r < roots.Size(); ++r) {
        AppendU32LE(outCatalog, roots[r]);
    }
    (void)alloc;
    return outCatalog.Size() == catBytes;
}

LayoutDigest32 MakeTestDigest(uint8_t seed) noexcept {
    uint8_t raw[4] = {seed, static_cast<uint8_t>(seed ^ 0x5Au), 0xA5u, 0x19u};
    return ComputeSha256(Span<const uint8_t>(raw, sizeof(raw)));
}

// -----------------------------------------------------------------------------
// Test 1: TD-019 Per-Material Pipeline Registry (Same Blend, Distinct Pipelines,
//         Layout Mismatch Rejection, Device-Loss Stale Rejection & Rebind)
// -----------------------------------------------------------------------------
bool TestTd019MaterialPipelineRegistry(AllocatorContext alloc) noexcept {
    MaterialPipelineRegistry reg;
    CHECK(reg.Initialize(alloc, 16u).IsOk());

    const LayoutDigest32 vsA = MakeTestDigest(1u);
    const LayoutDigest32 fsA = MakeTestDigest(2u);
    const LayoutDigest32 matA = MakeTestDigest(3u);
    const LayoutDigest32 vtxA = MakeTestDigest(4u);

    const LayoutDigest32 vsB = MakeTestDigest(11u);
    const LayoutDigest32 fsB = MakeTestDigest(12u);
    const LayoutDigest32 matB = MakeTestDigest(13u);
    const LayoutDigest32 vtxB = MakeTestDigest(14u);

    const rhi::RenderPipelineHandle pipeA{101u};
    const rhi::RenderPipelineHandle pipeB{202u};

    // Slot 0 reserved for built-in material -> rejected.
    MaterialPipelineDesc badZero{};
    badZero.materialSlotId = 0u;
    badZero.pipeline = pipeA;
    badZero.materialId = StringView("project.zero");
    badZero.passId = StringView("main");
    badZero.vsLayoutSha256 = vsA;
    badZero.fsLayoutSha256 = fsA;
    badZero.materialLayoutSha256 = matA;
    CHECK(reg.RegisterOrUpdate(badZero).IsErr());

    // Reserved Runtime2D. prefix -> rejected.
    MaterialPipelineDesc badPrefix = badZero;
    badPrefix.materialSlotId = 1u;
    badPrefix.materialId = StringView("Runtime2D.Hijack");
    CHECK(reg.RegisterOrUpdate(badPrefix).IsErr());

    // Register Material A (Alpha blend) with expected layout verification.
    MaterialPipelineDesc descA{};
    descA.materialSlotId = 1u;
    descA.deviceGeneration = 1u;
    descA.deviceEpoch = 1u;
    descA.pipeline = pipeA;
    descA.blendMode = render::BlendMode2D::Alpha;
    descA.isMesh = false;
    descA.vsLayoutSha256 = vsA;
    descA.fsLayoutSha256 = fsA;
    descA.materialLayoutSha256 = matA;
    descA.vertexLayoutSha256 = vtxA;
    descA.materialId = StringView("project.flash_a");
    descA.passId = StringView("alpha");

    ExpectedMaterialLayout expA{vsA, fsA, matA, vtxA, true};
    CHECK(reg.RegisterOrUpdate(descA, &expA).IsOk());

    // Register Material B with IDENTICAL BlendMode2D::Alpha but distinct pipeline & digests.
    MaterialPipelineDesc descB{};
    descB.materialSlotId = 2u;
    descB.deviceGeneration = 1u;
    descB.deviceEpoch = 1u;
    descB.pipeline = pipeB;
    descB.blendMode = render::BlendMode2D::Alpha;
    descB.isMesh = false;
    descB.vsLayoutSha256 = vsB;
    descB.fsLayoutSha256 = fsB;
    descB.materialLayoutSha256 = matB;
    descB.vertexLayoutSha256 = vtxB;
    descB.materialId = StringView("project.dissolve_b");
    descB.passId = StringView("alpha");
    ExpectedMaterialLayout expB{vsB, fsB, matB, vtxB, true};
    CHECK(reg.RegisterOrUpdate(descB, &expB).IsOk());

    // Same blend mode, yet distinct pipelines resolve for slot 1 vs slot 2!
    auto rA = reg.ResolvePipeline(1u, 1u, false);
    auto rB = reg.ResolvePipeline(2u, 1u, false);
    CHECK(rA.IsOk() && rB.IsOk());
    CHECK(rA.Value() == pipeA);
    CHECK(rB.Value() == pipeB);
    CHECK(rA.Value() != rB.Value());

    // Mismatched layout digest rejected BEFORE activation; active pipeA stays intact!
    MaterialPipelineDesc badUpdate = descA;
    badUpdate.pipeline = rhi::RenderPipelineHandle{999u};
    badUpdate.fsLayoutSha256 = MakeTestDigest(99u);
    auto badRes = reg.RegisterOrUpdate(badUpdate, &expA);
    CHECK(badRes.IsErr() && badRes.GetError().code == ErrorCode::IncompatibleContent);
    auto stillA = reg.ResolvePipeline(1u, 1u, false);
    CHECK(stillA.IsOk() && stillA.Value() == pipeA);

    // Audit regression (#116 #2a): Span(nullptr, 16) clamps to 0 bytes (ARR-01) so constantByteCount is never non-zero,
    // and oversized >256B constantBytes is rejected with OutOfCapacity.
    {
        MaterialPipelineDesc nullConstDesc = descA;
        nullConstDesc.materialSlotId = 3u;
        nullConstDesc.constantBytes = Span<const uint8_t>(nullptr, 16u);
        CHECK(reg.RegisterOrUpdate(nullConstDesc, &expA).IsOk());
        const MaterialPipelineEntry* e3 = reg.Find(3u);
        CHECK(e3 != nullptr && e3->constantByteCount == 0u);
        CHECK(reg.Unregister(3u).IsOk());

        uint8_t bigBuf[kMaxMaterialConstantBytes + 1u]{};
        MaterialPipelineDesc bigConstDesc = descA;
        bigConstDesc.materialSlotId = 3u;
        bigConstDesc.constantBytes = Span<const uint8_t>(bigBuf, sizeof(bigBuf));
        auto bigRes = reg.RegisterOrUpdate(bigConstDesc, &expA);
        CHECK(bigRes.IsErr() && bigRes.GetError().code == ErrorCode::OutOfCapacity);
    }

    // Audit regression (#116 #2b): RebindMaterial rejects zero vertexLayoutSha256 when checkVertexLayout==true.
    MaterialPipelineDesc noVtxDesc = descA;
    noVtxDesc.materialSlotId = 4u;
    noVtxDesc.vertexLayoutSha256 = LayoutDigest32{};
    CHECK(reg.RegisterOrUpdate(noVtxDesc, nullptr).IsOk());
    ExpectedMaterialLayout zeroVtxExp = expA;
    zeroVtxExp.vertexLayoutSha256 = LayoutDigest32{};
    zeroVtxExp.checkVertexLayout = true;
    auto zeroVtxRebind = reg.RebindMaterial(4u, 2u, 2u, rhi::RenderPipelineHandle{404u}, {}, {}, &zeroVtxExp);
    CHECK(zeroVtxRebind.IsErr() && zeroVtxRebind.GetError().code == ErrorCode::IncompatibleContent);
    CHECK(reg.Unregister(4u).IsOk());

    // Geometry kind mismatch (mesh vs quad) rejected!
    CHECK(reg.ResolvePipeline(1u, 1u, true).IsErr());

    // Device loss invalidates generation 1 -> stale handles rejected fail-closed!
    reg.InvalidateDeviceGeneration(1u);
    CHECK(reg.ActiveCount() == 0u && reg.StaleCount() == 2u);
    auto staleA = reg.ResolvePipeline(1u, 1u, false);
    CHECK(staleA.IsErr() && staleA.GetError().code == ErrorCode::StaleLease);
    auto staleNext = reg.ResolvePipeline(1u, 2u, false);
    CHECK(staleNext.IsErr() && staleNext.GetError().code == ErrorCode::StaleLease);

    // Rebind after device recovery (wrong layout rejected, valid layout succeeds -> first draw binds new pipeline!).
    const rhi::RenderPipelineHandle pipeA2{301u};
    const rhi::RenderPipelineHandle pipeB2{402u};
    ExpectedMaterialLayout wrongExp = expA;
    wrongExp.fsLayoutSha256 = MakeTestDigest(77u);
    CHECK(reg.RebindMaterial(1u, 2u, 2u, pipeA2, {}, {}, &wrongExp).IsErr());
    CHECK(reg.RebindMaterial(1u, 2u, 2u, pipeA2, {}, {}, &expA).IsOk());
    CHECK(reg.RebindMaterial(2u, 2u, 2u, pipeB2, {}, {}, &expB).IsOk());
    CHECK(reg.ActiveCount() == 2u && reg.StaleCount() == 0u);
    auto afterA = reg.ResolvePipeline(1u, 2u, false);
    auto afterB = reg.ResolvePipeline(2u, 2u, false);
    CHECK(afterA.IsOk() && afterA.Value() == pipeA2);
    CHECK(afterB.IsOk() && afterB.Value() == pipeB2);

    // App binding table round-trip.
    int dummyApp = 0;
    CHECK(BindAppMaterialRegistry(&dummyApp, &reg).IsOk());
    CHECK(LookupAppMaterialRegistry(&dummyApp) == &reg);
    UnbindAppMaterialRegistry(&dummyApp);
    CHECK(LookupAppMaterialRegistry(&dummyApp) == nullptr);
    return true;
}

// -----------------------------------------------------------------------------
// Test 2: V00 Explicit Empty Catalog, Byte-Exact 200B & 620B NPAC Vectors,
//         Single-Node / 4-Node / Bad-Dependency Rejection & Recovery
// -----------------------------------------------------------------------------
bool TestV00CatalogAndVectors(AllocatorContext alloc) noexcept {
    const LayoutDigest32 apiSha = MakeTestDigest(0x10u);
    const LayoutDigest32 shSha = MakeTestDigest(0x20u);
    const LayoutDigest32 opSha = MakeTestDigest(0x30u);

    // 1. Explicit empty catalog: zero Spine deps, zero resident extension pools.
    PresentationProfileConfig emptyCfg{};
    emptyCfg.explicitEmptyCatalog = false;
    PresentationAssemblySession session;
    CHECK(session.Initialize(alloc, emptyCfg).IsOk());
    CHECK(session.MountExplicitEmptyCatalog().IsErr()); // Not opted in -> fail closed.

    emptyCfg.explicitEmptyCatalog = true;
    emptyCfg.expectedApiSchemaSha256 = apiSha;
    emptyCfg.expectedShaderPackageSha256 = shSha;
    emptyCfg.expectedOpTableSha256 = opSha;
    CHECK(session.Initialize(alloc, emptyCfg).IsOk());
    CHECK(session.MountExplicitEmptyCatalog().IsOk());
    CHECK(session.IsExplicitEmptyCatalog());
    CHECK(!session.HasResidentExtensionPools() && session.ResidentExtensionPoolCount() == 0u);
    CHECK(session.ActiveMountEpoch() == 1u);

    // 2. Exact byte-level verification of asset-catalog.md §5 200B 2-NRG1 vector!
    const uint8_t redNrg1[12] = {'N', 'R', 'G', '1', 0x01, 0x00, 0x01, 0x00, 0xFF, 0x00, 0x00, 0xFF};
    const uint8_t greenNrg1[12] = {'N', 'R', 'G', '1', 0x01, 0x00, 0x01, 0x00, 0x00, 0xFF, 0x00, 0xFF};
    const TestNpacRecordSpec twoSpecs[2] = {
        {UINT64_C(0x0020000000000000), 0u, 1u, 1u, 1u, redNrg1, 12u, nullptr, 0u},
        {UINT64_C(0x0020000000000001), 0u, 1u, 1u, 1u, greenNrg1, 12u, nullptr, 0u},
    };
    const uint32_t twoRoots[2] = {0u, 1u};
    Array<uint8_t> cat200(alloc);
    Array<uint8_t> pay200(alloc);
    CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(twoSpecs, 2u), Span<const uint32_t>(twoRoots, 2u),
                          cat200, pay200));
    CHECK(cat200.Size() == 200u && pay200.Size() == 24u);

    auto expectedCatSha =
        LayoutDigest32::ParseHex64(StringView("78eab86d7b1ea87256eecbfa020ccb7c06aa161ab1cecbe699ca88d63662dca4"));
    CHECK(expectedCatSha.IsOk());
    CHECK(ComputeSha256(cat200.AsSpan()) == expectedCatSha.Value());

    // Mismatched schema / shader / op-table digest rejected before mount!
    CHECK(session.MountCandidateCatalog(cat200.AsSpan(), pay200.AsSpan(), MakeTestDigest(0xFFu), shSha, opSha).IsErr());
    CHECK(session.MountCandidateCatalog(cat200.AsSpan(), pay200.AsSpan(), apiSha, MakeTestDigest(0xFEu), opSha).IsErr());
    CHECK(session.MountCandidateCatalog(cat200.AsSpan(), pay200.AsSpan(), apiSha, shSha, MakeTestDigest(0xFDu)).IsErr());
    CHECK(session.ActiveMountEpoch() == 1u);

    // Valid mount succeeds and distinguishes (0x00200000, 0) vs (0x00200000, 1).
    CHECK(session.MountCandidateCatalog(cat200.AsSpan(), pay200.AsSpan(), apiSha, shSha, opSha).IsOk());
    CHECK(session.ActiveCatalogSha256() == expectedCatSha.Value());
    auto root0 = session.LookupRootByGuidHiLo(0x00200000u, 0u);
    auto root1 = session.LookupRootByGuidHiLo(0x00200000u, 1u);
    CHECK(root0.IsOk() && root1.IsOk());
    CHECK(root0.Value().guid.value == UINT64_C(0x0020000000000000));
    CHECK(root1.Value().guid.value == UINT64_C(0x0020000000000001));
    CHECK(root0.Value().recordSha256 != root1.Value().recordSha256);
    CHECK(session.LookupRootByGuidHiLo(0u, 0u).IsErr()); // Zero GUID rejected.

    // 3. 4-node effect catalog (ab00000000000001, N=7, E=6, R=1, 620B per asset-catalog.md §5).
    const uint8_t nef1Body[12] = {'N', 'B', 'L', '1', 'N', 'E', 'F', '1', 1, 2, 3, 4};
    const uint8_t matBody[12] = {'N', 'B', 'L', '1', 'M', 'A', 'T', '1', 5, 6, 7, 8};
    const uint8_t tex1[12] = {'N', 'R', 'G', '1', 1, 0, 1, 0, 0x10, 0x20, 0x30, 0xFF};
    const uint8_t tex2[12] = {'N', 'R', 'G', '1', 1, 0, 1, 0, 0x40, 0x50, 0x60, 0xFF};
    const uint8_t tex2Alt[12] = {'N', 'R', 'G', '1', 1, 0, 1, 0, 0x41, 0x50, 0x60, 0xFF};
    const uint8_t tex3[12] = {'N', 'R', 'G', '1', 1, 0, 1, 0, 0x70, 0x80, 0x90, 0xFF};
    const uint8_t tex4[12] = {'N', 'R', 'G', '1', 1, 0, 1, 0, 0xA0, 0xB0, 0xC0, 0xFF};
    const uint32_t rootEdges[6] = {1u, 2u, 3u, 4u, 5u, 6u};
    TestNpacRecordSpec fourNodeSpecs[7] = {
        {UINT64_C(0xab00000000000001), 0u, 6u, 1u, 1u, nef1Body, 12u, rootEdges, 6u},
        {UINT64_C(0xab00000000000101), 0u, 5u, 1u, 1u, matBody, 12u, nullptr, 0u},
        {UINT64_C(0xab00000000000102), 0u, 5u, 1u, 1u, matBody, 12u, nullptr, 0u},
        {UINT64_C(0xab00000000000201), 0u, 1u, 1u, 1u, tex1, 12u, nullptr, 0u},
        {UINT64_C(0xab00000000000202), 0u, 1u, 1u, 1u, tex2, 12u, nullptr, 0u},
        {UINT64_C(0xab00000000000203), 0u, 1u, 1u, 1u, tex3, 12u, nullptr, 0u},
        {UINT64_C(0xab00000000000204), 0u, 1u, 1u, 1u, tex4, 12u, nullptr, 0u},
    };
    const uint32_t singleRoot[1] = {0u};
    Array<uint8_t> cat620(alloc);
    Array<uint8_t> pay620(alloc);
    CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(fourNodeSpecs, 7u), Span<const uint32_t>(singleRoot, 1u),
                          cat620, pay620));
    CHECK(cat620.Size() == 620u);
    CHECK(session.MountCandidateCatalog(cat620.AsSpan(), pay620.AsSpan(), apiSha, shSha, opSha).IsOk());
    const uint64_t epochBeforeDelta = session.ActiveMountEpoch();
    FixedArray<LayoutDigest32, 7> closuresBefore{};
    for (size_t i = 0u; i < 7u; ++i) {
        closuresBefore[i] = session.ActiveRecords()[i].closureSha256;
    }

    // Broken last dependency (corrupt last byte of leaf texture 0204) -> rejected, active catalog untouched!
    Array<uint8_t> badPay620(alloc);
    CHECK(badPay620.Reserve(pay620.Size()));
    AppendBytes(badPay620, pay620.Data(), pay620.Size());
    badPay620.Data()[badPay620.Size() - 1u] ^= 0x01u;
    CHECK(session.MountCandidateCatalog(cat620.AsSpan(), badPay620.AsSpan(), apiSha, shSha, opSha).IsErr());
    CHECK(session.ActiveMountEpoch() == epochBeforeDelta);

    // Replace texture 0202 -> ONLY record 4 and root record 0 closure digests change; other 5 unchanged!
    fourNodeSpecs[4].payload = tex2Alt;
    Array<uint8_t> cat620Alt(alloc);
    Array<uint8_t> pay620Alt(alloc);
    CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(fourNodeSpecs, 7u), Span<const uint32_t>(singleRoot, 1u),
                          cat620Alt, pay620Alt));
    CHECK(session.MountCandidateCatalog(cat620Alt.AsSpan(), pay620Alt.AsSpan(), apiSha, shSha, opSha).IsOk());
    CHECK(session.ActiveRecords()[0].closureSha256 != closuresBefore[0]);
    CHECK(session.ActiveRecords()[4].closureSha256 != closuresBefore[4]);
    for (size_t i : {size_t(1), size_t(2), size_t(3), size_t(5), size_t(6)}) {
        CHECK(session.ActiveRecords()[i].closureSha256 == closuresBefore[i]);
    }

    // Dependency cycle (0 -> 1 -> 0) -> rejected!
    const uint32_t cycEdge0[1] = {1u};
    const uint32_t cycEdge1[1] = {0u};
    const TestNpacRecordSpec cycSpecs[2] = {
        {UINT64_C(0x1000000000000001), 0u, 5u, 1u, 1u, matBody, 12u, cycEdge0, 1u},
        {UINT64_C(0x1000000000000002), 0u, 5u, 1u, 1u, matBody, 12u, cycEdge1, 1u},
    };
    Array<uint8_t> catCyc(alloc);
    Array<uint8_t> payCyc(alloc);
    CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(cycSpecs, 2u), Span<const uint32_t>(singleRoot, 1u),
                          catCyc, payCyc));
    CHECK(session.MountCandidateCatalog(catCyc.AsSpan(), payCyc.AsSpan(), apiSha, shSha, opSha).IsErr());

    // SPN1 Spine asset rejected when enableSpine == false!
    const uint8_t spn1Body[12] = {'N', 'B', 'L', '1', 'S', 'P', 'N', '1', 9, 9, 9, 9};
    const TestNpacRecordSpec spnSpec[1] = {
        {UINT64_C(0x2000000000000001), 0u, 8u, 1u, 1u, spn1Body, 12u, nullptr, 0u},
    };
    Array<uint8_t> catSpn(alloc);
    Array<uint8_t> paySpn(alloc);
    CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(spnSpec, 1u), Span<const uint32_t>(singleRoot, 1u),
                          catSpn, paySpn));
    auto spnRes = session.MountCandidateCatalog(catSpn.AsSpan(), paySpn.AsSpan(), apiSha, shSha, opSha);
    CHECK(spnRes.IsErr() && spnRes.GetError().code == ErrorCode::UnsupportedPlatform);

    // Payload range overlap (record 1 offset 11 instead of 12) -> rejected!
    Array<uint8_t> catOverlap(alloc);
    CHECK(catOverlap.Reserve(cat200.Size()));
    AppendBytes(catOverlap, cat200.Data(), cat200.Size());
    catOverlap.Data()[kNpacHeaderBytes + kNpacRecordBytes + 24u] = 11u;
    CHECK(session.MountCandidateCatalog(catOverlap.AsSpan(), pay200.AsSpan(), apiSha, shSha, opSha).IsErr());

    // Retired animation fields rejected!
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"projectName\":\"Clean\"}")).IsOk());
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"animJson\":\"bad.json\"}")).IsErr());
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"nova_animation\":true}")).IsErr());
    return true;
}

// -----------------------------------------------------------------------------
// Test 3: V17 Batch Limits (1024/1025, 256/257, 64/65, 2048/2049), Fact Commit
//         Separation, Display Pool Full Invariance, ForceGpu Rejection
// -----------------------------------------------------------------------------
bool TestV17BatchLimitsAndFactSeparation(AllocatorContext alloc) noexcept {
    // 1. Isolated encoding op-table test: 4x512=2048 ok, 2049th camera op rejected!
    auto encOk = ValidateEncodedOpTableCapacity(512u, 512u, 512u, 512u);
    CHECK(encOk.IsOk() && encOk.Value() == 2048u);
    auto encOver = ValidateEncodedOpTableCapacity(512u, 512u, 512u, 513u);
    CHECK(encOver.IsErr() && encOver.GetError().code == ErrorCode::OutOfCapacity);

    PresentationProfileConfig cfg{};
    cfg.explicitEmptyCatalog = true;
    cfg.enableCompute = false; // P23 common subset: Compute closed.
    PresentationAssemblySession session;
    CHECK(session.Initialize(alloc, cfg).IsOk());
    CHECK(session.MountExplicitEmptyCatalog().IsOk());

    // 2. ForceGpu on dependency group rejected while Compute disabled; Auto falls back cleanly.
    auto fgDep = session.SelectEffectExecutionPlan(EffectExecutionMode::ForceGpu, true, false);
    CHECK(fgDep.IsErr() && fgDep.GetError().code == ErrorCode::UnsupportedPlatform);
    auto fgAnalytic = session.SelectEffectExecutionPlan(EffectExecutionMode::ForceGpu, false, true);
    CHECK(fgAnalytic.IsOk() && fgAnalytic.Value() == EffectResolvedPlan::AnalyticGpu);
    auto autoDep = session.SelectEffectExecutionPlan(EffectExecutionMode::Auto, true, false);
    CHECK(autoDep.IsOk() && autoDep.Value() == EffectResolvedPlan::CpuReference);

    // 3. Exact host acceptance limits: Scene 1024/1025, UI 256/257, VFX 64/65!
    auto RunLimitTest = [&](StagedCommandKind kind, uint32_t limit, uint64_t tickBase) noexcept -> bool {
        Array<StagedPresentationCommand> batch(alloc);
        if (!batch.Reserve(limit + 1u)) {
            return false;
        }
        for (uint32_t i = 0u; i < limit; ++i) {
            StagedPresentationCommand c{};
            c.kind = kind;
            c.targetWorldKey = 101u;
            c.localSlot = i;
            c.payloadHash32 = i + 1u;
            (void)batch.TryPushBack(c);
        }
        auto okRes = session.CommitFixedStepBatch(1u, 101u, tickBase, batch.AsSpan(), false);
        CHECK(okRes.IsOk() && okRes.Value().committed);
        const uint64_t fpBeforeOver = session.HeadlessLogicFingerprint();
        const uint64_t stepsBeforeOver = session.CommittedStepCount();

        // Append limit + 1 item -> atomic reject, zero prefix published!
        StagedPresentationCommand extra{};
        extra.kind = kind;
        extra.targetWorldKey = 101u;
        extra.localSlot = limit;
        extra.payloadHash32 = 99999u;
        (void)batch.TryPushBack(extra);
        auto errRes = session.CommitFixedStepBatch(1u, 101u, tickBase + 1u, batch.AsSpan(), false);
        CHECK(errRes.IsErr() && errRes.GetError().code == ErrorCode::OutOfCapacity);
        CHECK(errRes.GetError().position == limit);
        CHECK(session.HeadlessLogicFingerprint() == fpBeforeOver);
        CHECK(session.CommittedStepCount() == stepsBeforeOver);

        // Next valid single command commits exactly once!
        StagedPresentationCommand validOne{};
        validOne.kind = kind;
        validOne.targetWorldKey = 101u;
        validOne.payloadHash32 = 777u;
        auto retryRes =
            session.CommitFixedStepBatch(1u, 101u, tickBase + 1u, Span<const StagedPresentationCommand>(&validOne, 1u));
        CHECK(retryRes.IsOk() && retryRes.Value().committed);
        CHECK(session.CommittedStepCount() == stepsBeforeOver + 1u);
        return true;
    };

    CHECK(RunLimitTest(StagedCommandKind::Scene, kV17MaxSceneOps, 10u));
    CHECK(RunLimitTest(StagedCommandKind::Ui, kV17MaxUiOps, 20u));
    CHECK(RunLimitTest(StagedCommandKind::Vfx, kV17MaxVfxOps, 30u));

    // 4. Zero GUID, undeclared asset key, cross-world rejection!
    StagedPresentationCommand badZeroGuid{};
    badZeroGuid.kind = StagedCommandKind::Vfx;
    badZeroGuid.targetWorldKey = 101u;
    badZeroGuid.requiresDeclaredAsset = true;
    badZeroGuid.assetGuid = AssetGuid64{0u};
    CHECK(session.CommitFixedStepBatch(1u, 101u, 40u, Span<const StagedPresentationCommand>(&badZeroGuid, 1u)).IsErr());

    StagedPresentationCommand badUndeclared = badZeroGuid;
    badUndeclared.assetGuid = AssetGuid64{UINT64_C(0xDEADBEEF00000001)};
    CHECK(session.CommitFixedStepBatch(1u, 101u, 40u, Span<const StagedPresentationCommand>(&badUndeclared, 1u)).IsErr());

    StagedPresentationCommand badCrossWorld{};
    badCrossWorld.kind = StagedCommandKind::Scene;
    badCrossWorld.targetWorldKey = 202u; // Wrong world!
    CHECK(session.CommitFixedStepBatch(1u, 101u, 40u, Span<const StagedPresentationCommand>(&badCrossWorld, 1u)).IsErr());

    // 5. Display pool full NEVER alters HeadlessLogicFingerprint!
    PresentationAssemblySession normalSess;
    PresentationAssemblySession fullPoolSess;
    CHECK(normalSess.Initialize(alloc, cfg).IsOk() && fullPoolSess.Initialize(alloc, cfg).IsOk());
    CHECK(normalSess.MountExplicitEmptyCatalog().IsOk() && fullPoolSess.MountExplicitEmptyCatalog().IsOk());

    StagedPresentationCommand cmds[3]{};
    cmds[0] = {StagedCommandKind::Scene, 101u, 0u, {}, 0u, false, 11u};
    cmds[1] = {StagedCommandKind::Vfx, 101u, 1u, {}, 0u, false, 22u};
    cmds[2] = {StagedCommandKind::Ui, 101u, 2u, {}, 0u, false, 33u};

    auto normRec = normalSess.CommitFixedStepBatch(1u, 101u, 1u, Span<const StagedPresentationCommand>(cmds, 3u), false);
    auto fullRec = fullPoolSess.CommitFixedStepBatch(1u, 101u, 1u, Span<const StagedPresentationCommand>(cmds, 3u), true);
    CHECK(normRec.IsOk() && fullRec.IsOk());
    CHECK(normRec.Value().logicFingerprint == fullRec.Value().logicFingerprint);
    CHECK(normRec.Value().presentationFactsConsumed == 3u && normRec.Value().presentationPoolDrops == 0u);
    CHECK(fullRec.Value().presentationFactsConsumed == 0u && fullRec.Value().presentationPoolDrops == 3u);

    // Repaint / repeated consume produces 0 duplicate facts!
    CHECK(normalSess.ConsumePendingPresentationFacts(false) == 0u);

    // 6. 7-stage FirstDivergenceReport pinpoints exact earliest mismatch!
    FixedArray<uint64_t, 7> expDigests{{1u, 2u, 3u, 4u, 5u, 6u, 7u}};
    FixedArray<uint64_t, 7> actDigests{{1u, 2u, 99u, 4u, 88u, 6u, 7u}};
    FirstDivergenceReport div = CompareStageDigests(expDigests, actDigests, AssetGuid64{UINT64_C(0xab00000000000001)},
                                                    42u, 1u, 32u, 1u, 1u);
    CHECK(div.HasDivergence() && div.stage == DivergenceStage::BirthDeathTrace);
    CHECK(div.expectedDigest == 3u && div.actualDigest == 99u && div.localStep == 32u);
    return true;
}

// -----------------------------------------------------------------------------
// Test 4: Phase 2 Common-Subset Cross-Module Parity
//         (P01 Contract + P05 Time + P07 Asset Catalog + P10 Tween + P21 Script
//          Op-Table Digest + P22 Quality Controller + P23 Presentation Assembly)
// -----------------------------------------------------------------------------
bool TestCommonSubsetCrossModuleParity(AllocatorContext alloc) noexcept {
    // 1. P21 protocol SHA-256 parses cleanly and gates P23 candidate catalog mount.
    LayoutDigest32 p21Digest{};
    CHECK(ParseSha256Hex(StringView(nova::runtime2d::kScriptPresentationProtocolDigestSha256), p21Digest));
    CHECK(!p21Digest.IsZero());
    LayoutDigest32 badHex{};
    CHECK(!ParseSha256Hex(StringView("not-a-64-char-hex"), badHex));

    // 2. P07 PresentationCatalog::Parse matches P23 PresentationAssemblySession bit-for-bit on
    //    V00 empty (32B) and 2-texture (200B) NPAC vectors!
    Array<uint8_t> emptyCat(alloc);
    Array<uint8_t> emptyPay(alloc);
    CHECK(BuildNpacBinary(alloc, {}, {}, emptyCat, emptyPay));
    CHECK(emptyCat.Size() == 32u);

    nova::asset::CatalogLimits p07Limits{};
    p07Limits.allowEmptyCatalog = true;
    auto p07Empty = nova::asset::PresentationCatalog::Parse(alloc, emptyCat.AsSpan(), true, 0u, p07Limits);
    CHECK(p07Empty.IsOk());
    const LayoutDigest32 p23EmptySha = ComputeSha256(emptyCat.AsSpan());
    CHECK(memcmp(p07Empty.Value().CatalogDigest().bytes, p23EmptySha.bytes.Data(), 32u) == 0);

    // Audit regression (#116 #4): 32B empty NPAC accepted by MountCandidateCatalog ONLY when explicitEmptyCatalog==true!
    {
        PresentationAssemblySession strictEmptySess;
        PresentationProfileConfig strictCfg{};
        strictCfg.explicitEmptyCatalog = false;
        CHECK(strictEmptySess.Initialize(alloc, strictCfg).IsOk());
        CHECK(strictEmptySess.MountCandidateCatalog(emptyCat.AsSpan(), emptyPay.AsSpan(), {}, {}, {}).IsErr());

        PresentationAssemblySession allowEmptySess;
        PresentationProfileConfig allowCfg{};
        allowCfg.explicitEmptyCatalog = true;
        CHECK(allowEmptySess.Initialize(alloc, allowCfg).IsOk());
        CHECK(allowEmptySess.MountCandidateCatalog(emptyCat.AsSpan(), emptyPay.AsSpan(), {}, {}, {}).IsOk());
        CHECK(allowEmptySess.IsExplicitEmptyCatalog());
        CHECK(!allowEmptySess.HasResidentExtensionPools());
        CHECK(allowEmptySess.ActiveCatalogSha256() == p23EmptySha);
    }

    const uint8_t tex1[12] = {'N', 'R', 'G', '1', 1, 0, 1, 0, 255, 0, 0, 255};
    const uint8_t tex2[12] = {'N', 'R', 'G', '1', 1, 0, 1, 0, 0, 255, 0, 255};
    TestNpacRecordSpec twoTexSpecs[2]{};
    twoTexSpecs[0] = {UINT64_C(0x0020000000000000), 0u, 1u, 1u, 1u, tex1, 12u, nullptr, 0u};
    twoTexSpecs[1] = {UINT64_C(0x0020000000000001), 0u, 1u, 1u, 1u, tex2, 12u, nullptr, 0u};
    const uint32_t twoRoots[2] = {0u, 1u};
    Array<uint8_t> twoCat(alloc);
    Array<uint8_t> twoPay(alloc);
    CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(twoTexSpecs, 2u), Span<const uint32_t>(twoRoots, 2u),
                          twoCat, twoPay));
    CHECK(twoCat.Size() == 200u);

    auto p07Two = nova::asset::PresentationCatalog::Parse(alloc, twoCat.AsSpan(), true, twoPay.Size());
    CHECK(p07Two.IsOk());
    CHECK(p07Two.Value().Records().Size() == 2u);

    PresentationAssemblySession sess;
    PresentationProfileConfig cfg{};
    cfg.expectedApiSchemaSha256 = MakeTestDigest(0x31u);
    cfg.expectedShaderPackageSha256 = MakeTestDigest(0x32u);
    cfg.expectedOpTableSha256 = p21Digest;
    CHECK(sess.Initialize(alloc, cfg).IsOk());
    // Wrong op-table digest rejected fail-closed!
    CHECK(sess.MountCandidateCatalog(twoCat.AsSpan(), twoPay.AsSpan(), cfg.expectedApiSchemaSha256,
                                     cfg.expectedShaderPackageSha256, MakeTestDigest(0xFFu))
              .IsErr());
    // Exact P21 op-table digest accepted & matches P07 catalog + per-record closure digests!
    CHECK(sess.MountCandidateCatalog(twoCat.AsSpan(), twoPay.AsSpan(), cfg.expectedApiSchemaSha256,
                                     cfg.expectedShaderPackageSha256, p21Digest)
              .IsOk());
    CHECK(memcmp(p07Two.Value().CatalogDigest().bytes, sess.ActiveCatalogSha256().bytes.Data(), 32u) == 0);
    CHECK(sess.ActiveRecords().Size() == 2u);
    for (uint32_t i = 0u; i < 2u; ++i) {
        CHECK(memcmp(p07Two.Value().ClosureDigest(i).bytes, sess.ActiveRecords()[i].closureSha256.bytes.Data(), 32u) ==
              0);
    }

    // 3. P05 4-domain WorldClockController + P23 fixed-step rollback/retry + redraw-only zero-advance!
    nova::presentation::time::WorldClockController clock;
    nova::presentation::time::WorldClockConfig clockCfg{};
    clockCfg.session = 1u;
    clockCfg.worldKey = 101u;
    CHECK(clock.Initialize(clockCfg).IsOk());

    auto obs1 = clock.BeginExactStepFrame(2u);
    CHECK(obs1.IsOk() && obs1.Value().scheduledFixedSteps == 2u);
    // Step 1 commits cleanly.
    auto tick1 = clock.CommitFixedStep();
    CHECK(tick1.IsOk() && tick1.Value() == 1u);
    StagedPresentationCommand goodCmd{StagedCommandKind::Scene, 101u, 0u, {}, 0u, false, 0x111u};
    auto r1 = sess.CommitFixedStepBatch(1u, 101u, tick1.Value(), Span<const StagedPresentationCommand>(&goodCmd, 1u));
    CHECK(r1.IsOk() && r1.Value().committed);
    // Step 2 fails in P23 (wrong world) -> rollback P05 clock; committedTick stays 1!
    StagedPresentationCommand badCmd{StagedCommandKind::Scene, 999u, 0u, {}, 0u, false, 0x222u};
    auto r2Bad = sess.CommitFixedStepBatch(1u, 101u, 2u, Span<const StagedPresentationCommand>(&badCmd, 1u));
    CHECK(r2Bad.IsErr());
    clock.RollbackFixedStep();
    (void)clock.FinishFixedBatchAndEnterUpdate(false);
    CHECK(clock.CommittedTick() == 1u && sess.LastCommittedTick() == 1u);
    // Redraw-only frame advances neither P05 nor P23 facts!
    const auto redrawObs = clock.BeginRedrawOnly();
    CHECK(redrawObs.isRedrawOnly && redrawObs.visualDeltaUnits == 0 && redrawObs.uiUnscaledDeltaUnits == 0);
    CHECK(sess.ConsumePendingPresentationFacts(false) == 0u);

    // Audit regression (#116 #3): tick == 0 and non-monotonic tick <= m_lastCommittedTick MUST be rejected!
    const uint64_t fpBeforeBadTick = sess.HeadlessLogicFingerprint();
    const uint64_t consumedBeforeBadTick = sess.TotalFactsConsumedByPresentation();
    auto zeroTickRes = sess.CommitFixedStepBatch(1u, 101u, 0u, Span<const StagedPresentationCommand>(&goodCmd, 1u));
    CHECK(zeroTickRes.IsErr() && zeroTickRes.GetError().code == ErrorCode::InvalidArgument);
    auto dupTickRes = sess.CommitFixedStepBatch(1u, 101u, 1u, Span<const StagedPresentationCommand>(&goodCmd, 1u));
    CHECK(dupTickRes.IsErr() && dupTickRes.GetError().code == ErrorCode::InvalidState);
    auto step5Res = sess.CommitFixedStepBatch(1u, 101u, 5u, Span<const StagedPresentationCommand>(&goodCmd, 1u));
    CHECK(step5Res.IsOk() && sess.LastCommittedTick() == 5u);
    const uint64_t fpAtTick5 = sess.HeadlessLogicFingerprint();
    const uint64_t consumedAtTick5 = sess.TotalFactsConsumedByPresentation();
    auto regressedTickRes =
        sess.CommitFixedStepBatch(1u, 101u, 3u, Span<const StagedPresentationCommand>(&goodCmd, 1u));
    CHECK(regressedTickRes.IsErr() && regressedTickRes.GetError().code == ErrorCode::InvalidState);
    CHECK(sess.LastCommittedTick() == 5u);
    CHECK(sess.HeadlessLogicFingerprint() == fpAtTick5 && fpAtTick5 != fpBeforeBadTick);
    CHECK(sess.TotalFactsConsumedByPresentation() == consumedAtTick5 && consumedAtTick5 == consumedBeforeBadTick + 1u);

    // 4. P10 TweenEngine initializes & reports clean stats with zero leaks.
    nova::tween::TweenEngine tweenEngine;
    nova::tween::TweenEngineConfig tweenCfg{};
    tweenCfg.maxRoots = 16u;
    tweenCfg.maxSegments = 64u;
    tweenCfg.maxBindings = 64u;
    tweenCfg.maxNotificationsPerStep = 32u;
    tweenCfg.maxWritesPerStep = 32u;
    CHECK(tweenEngine.Initialize(tweenCfg, alloc).IsOk());
    CHECK(tweenEngine.Stats().liveRoots == 0u);
    tweenEngine.Shutdown();

    // 5. P22 QualityTierController enforces Unavailable GPU timing (never coerces missing GPU to 0ms).
    nova::presentation::quality::QualityTierController quality;
    nova::presentation::quality::QualityPolicy qPol{};
    qPol.mode = nova::presentation::quality::QualityPolicyMode::AdaptiveAuto;
    qPol.timingMode = nova::presentation::quality::TimingPolicyMode::CpuAndGpu;
    qPol.hasCostTarget = true;
    qPol.cpuTargetMs = 10.0;
    qPol.gpuTargetMs = 10.0;
    CHECK(quality.Configure(qPol, nova::presentation::quality::QualityTier::High, 1u, 1u) == ErrorCode::Ok);
    const auto winRes = quality.EvaluateRatioWindow(
        0.0, false, nova::presentation::quality::WindowInvalidReason::GpuUnavailable, 60u, false);
    CHECK(!winRes.valid && winRes.invalidReason == nova::presentation::quality::WindowInvalidReason::GpuUnavailable);
    CHECK(quality.CurrentTier() == nova::presentation::quality::QualityTier::High);

    return true;
}

} // namespace

int main() {
    HeapAllocator heapAlloc;
    const AllocatorContext alloc = heapAlloc.Context();
    if (!TestTd019MaterialPipelineRegistry(alloc)) {
        return 1;
    }
    if (!TestV00CatalogAndVectors(alloc)) {
        return 2;
    }
    if (!TestV17BatchLimitsAndFactSeparation(alloc)) {
        return 3;
    }
    if (!TestCommonSubsetCrossModuleParity(alloc)) {
        return 4;
    }
    if (heapAlloc.ActiveBytes() != 0u || heapAlloc.ActiveCount() != 0u ||
        heapAlloc.InvalidDeallocationCount() != 0u || heapAlloc.CrossContextDeallocationCount() != 0u) {
        printf("FAIL leak check: activeBytes=%llu activeCount=%llu invalid=%llu cross=%llu\n",
               static_cast<unsigned long long>(heapAlloc.ActiveBytes()),
               static_cast<unsigned long long>(heapAlloc.ActiveCount()),
               static_cast<unsigned long long>(heapAlloc.InvalidDeallocationCount()),
               static_cast<unsigned long long>(heapAlloc.CrossContextDeallocationCount()));
        return 5;
    }
    printf("PASS nova_p23_assembly_tests (TD-019, V00, V17, P01+P05+P07+P10+P21+P22 parity, zero-leak)\n");
    return 0;
}
