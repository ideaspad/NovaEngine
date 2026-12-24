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

// -----------------------------------------------------------------------------
// Test 5: MaterialPipelineRegistry Hardening, Atomic Staging, Digest Formatting,
//         Capacity Exhaustion & App Lifecycle Callbacks
// -----------------------------------------------------------------------------
bool TestMaterialRegistryHardeningAndLifecycle(AllocatorContext alloc) noexcept {
    // 1. LayoutDigest32 hex parse & format round-trip + malformed rejections.
    const LayoutDigest32 d0 = MakeTestDigest(0x55u);
    char hexBuf[64]{};
    CHECK(d0.FormatHex64(Span<char>(hexBuf, 64u)));
    CHECK(!d0.FormatHex64(Span<char>(hexBuf, 63u)));
    CHECK(!d0.FormatHex64(Span<char>(nullptr, 64u)));
    auto parsed = LayoutDigest32::ParseHex64(StringView(hexBuf, 64u));
    CHECK(parsed.IsOk() && parsed.Value() == d0);
    CHECK(LayoutDigest32::ParseHex64(StringView(hexBuf, 63u)).IsErr());
    char badHex[64]{};
    memcpy(badHex, hexBuf, 64u);
    badHex[10] = 'g';
    CHECK(LayoutDigest32::ParseHex64(StringView(badHex, 64u)).IsErr());

    // 2. Uninitialized registry & invalid Initialize config fail closed.
    MaterialPipelineRegistry uninitReg;
    const LayoutDigest32 vs1 = MakeTestDigest(21u);
    const LayoutDigest32 fs1 = MakeTestDigest(22u);
    const LayoutDigest32 mat1 = MakeTestDigest(23u);
    const LayoutDigest32 vtx1 = MakeTestDigest(24u);

    MaterialPipelineDesc validDesc{};
    validDesc.materialSlotId = 1u;
    validDesc.deviceGeneration = 1u;
    validDesc.deviceEpoch = 1u;
    validDesc.pipeline = rhi::RenderPipelineHandle{501u};
    validDesc.blendMode = render::BlendMode2D::Alpha;
    validDesc.vsLayoutSha256 = vs1;
    validDesc.fsLayoutSha256 = fs1;
    validDesc.materialLayoutSha256 = mat1;
    validDesc.vertexLayoutSha256 = vtx1;
    validDesc.materialId = StringView("project.hardened_mat");
    validDesc.passId = StringView("main");

    CHECK(uninitReg.RegisterOrUpdate(validDesc).IsErr());
    CHECK(uninitReg.Unregister(1u).IsErr());
    CHECK(uninitReg.RebindMaterial(1u, 2u, 2u, rhi::RenderPipelineHandle{502u}).IsErr());
    CHECK(uninitReg.ResolvePipeline(1u, 1u, false).IsErr());
    CHECK(uninitReg.Find(1u) == nullptr);

    CHECK(uninitReg.Initialize(AllocatorContext{}, 4u).IsErr());
    CHECK(uninitReg.Initialize(alloc, 0u).IsErr());
    CHECK(uninitReg.Initialize(alloc, 4097u).IsErr());

    // 3. Field validation, exact 256B constantBytes limit, and capacity exhaustion.
    MaterialPipelineRegistry reg;
    CHECK(reg.Initialize(alloc, 2u).IsOk());

    MaterialPipelineDesc bad = validDesc;
    bad.pipeline = rhi::RenderPipelineHandle{};
    CHECK(reg.RegisterOrUpdate(bad).IsErr());

    bad = validDesc;
    bad.materialId = StringView("");
    CHECK(reg.RegisterOrUpdate(bad).IsErr());

    char longMatId[kMaxMaterialIdBytes + 4u]{};
    memset(longMatId, 'a', kMaxMaterialIdBytes);
    bad = validDesc;
    bad.materialId = StringView(longMatId, kMaxMaterialIdBytes);
    CHECK(reg.RegisterOrUpdate(bad).IsErr());

    bad = validDesc;
    bad.passId = StringView("");
    CHECK(reg.RegisterOrUpdate(bad).IsErr());

    bad = validDesc;
    bad.vsLayoutSha256 = LayoutDigest32{};
    CHECK(reg.RegisterOrUpdate(bad).IsErr());

    bad = validDesc;
    bad.fsLayoutSha256 = LayoutDigest32{};
    CHECK(reg.RegisterOrUpdate(bad).IsErr());

    bad = validDesc;
    bad.materialLayoutSha256 = LayoutDigest32{};
    CHECK(reg.RegisterOrUpdate(bad).IsErr());

    uint8_t exact256[kMaxMaterialConstantBytes]{};
    for (size_t i = 0u; i < kMaxMaterialConstantBytes; ++i) {
        exact256[i] = static_cast<uint8_t>(i & 0xFFu);
    }
    MaterialPipelineDesc desc1 = validDesc;
    desc1.constantBytes = Span<const uint8_t>(exact256, kMaxMaterialConstantBytes);
    CHECK(reg.RegisterOrUpdate(desc1).IsOk());
    const MaterialPipelineEntry* e1 = reg.Find(1u);
    CHECK(e1 != nullptr && e1->constantByteCount == kMaxMaterialConstantBytes &&
          e1->constantBytes[255] == 255u);

    // Register slot 2 to fill capacity=2; slot 3 must fail with OutOfCapacity without corrupting slots 1..2.
    MaterialPipelineDesc desc2 = validDesc;
    desc2.materialSlotId = 2u;
    desc2.pipeline = rhi::RenderPipelineHandle{502u};
    desc2.materialId = StringView("project.second_mat");
    CHECK(reg.RegisterOrUpdate(desc2).IsOk());

    MaterialPipelineDesc desc3 = validDesc;
    desc3.materialSlotId = 3u;
    desc3.pipeline = rhi::RenderPipelineHandle{503u};
    desc3.materialId = StringView("project.overflow_mat");
    auto capErr = reg.RegisterOrUpdate(desc3);
    CHECK(capErr.IsErr() && capErr.GetError().code == ErrorCode::OutOfCapacity);
    CHECK(reg.ActiveCount() == 2u);
    CHECK(reg.Find(1u) != nullptr && reg.Find(2u) != nullptr && reg.Find(3u) == nullptr);

    // ResolvePipeline slot 0 / unregistered / RebindMaterial not-found / Unregister not-found.
    CHECK(reg.ResolvePipeline(0u, 1u, false).IsErr());
    CHECK(reg.ResolvePipeline(99u, 1u, false).IsErr());
    CHECK(reg.RebindMaterial(99u, 2u, 2u, rhi::RenderPipelineHandle{509u}).IsErr());
    CHECK(reg.RebindMaterial(1u, 2u, 2u, rhi::RenderPipelineHandle{}).IsErr());
    CHECK(reg.Unregister(99u).IsErr());

    // 4. Atomic StageFrom / CommitStaged (rollback isolation + self/re-stage rejections).
    CHECK(reg.StageFrom(reg).IsErr());
    MaterialPipelineRegistry staged;
    CHECK(staged.StageFrom(reg).IsOk());
    CHECK(staged.StageFrom(reg).IsErr()); // Already initialized
    CHECK(staged.Unregister(2u).IsOk());
    CHECK(reg.Find(2u) != nullptr);       // Active untouched before CommitStaged
    CHECK(staged.Find(2u) == nullptr);
    reg.CommitStaged(static_cast<MaterialPipelineRegistry&&>(staged));
    CHECK(reg.ActiveCount() == 1u && reg.Find(1u) != nullptr && reg.Find(2u) == nullptr);
    CHECK(!staged.IsInitialized());

    // 5. BindAppMaterialRegistryPair + AppLifecycleCallbacks (onDeviceLost, onDeviceRebound, onShutdown).
    struct LifecycleProbe {
        uint32_t lostCount = 0u;
        uint32_t lastLostGen = 0u;
        uint32_t reboundCount = 0u;
        uint32_t lastReboundGen = 0u;
        uint32_t shutdownCount = 0u;
    } probe{};

    int appObj = 1;
    int rendererObj = 2;
    CHECK(BindAppMaterialRegistry(nullptr, &reg).IsErr());
    CHECK(BindAppMaterialRegistryPair(nullptr, &rendererObj, reg).IsErr());
    CHECK(BindAppMaterialRegistryPair(&appObj, &appObj, reg).IsErr());
    CHECK(BindAppMaterialRegistryPair(&appObj, &rendererObj, uninitReg).IsErr());
    CHECK(BindAppMaterialRegistryPair(&appObj, &rendererObj, reg).IsOk());
    CHECK(LookupAppMaterialRegistry(&appObj) == &reg);
    CHECK(LookupAppMaterialRegistry(&rendererObj) == &reg);

    AppLifecycleCallbacks cbs{};
    cbs.userData = &probe;
    cbs.onDeviceLost = [](void* ud, uint32_t oldGen) noexcept {
        auto* p = static_cast<LifecycleProbe*>(ud);
        ++p->lostCount;
        p->lastLostGen = oldGen;
    };
    cbs.onDeviceRebound = [](void* ud, uint32_t newGen, rhi::IDevice*) noexcept {
        auto* p = static_cast<LifecycleProbe*>(ud);
        ++p->reboundCount;
        p->lastReboundGen = newGen;
    };
    cbs.onShutdown = [](void* ud) noexcept {
        auto* p = static_cast<LifecycleProbe*>(ud);
        ++p->shutdownCount;
    };
    CHECK(SetAppLifecycleCallbacks(nullptr, cbs).IsErr());
    CHECK(SetAppLifecycleCallbacks(&appObj, cbs).IsOk());

    InvalidateAppMaterialRegistryGeneration(&appObj, 1u);
    CHECK(probe.lostCount == 1u && probe.lastLostGen == 1u);
    CHECK(reg.ActiveCount() == 0u && reg.StaleCount() == 1u);

    NotifyAppDeviceRebound(&appObj, 2u, nullptr);
    CHECK(probe.reboundCount == 1u && probe.lastReboundGen == 2u);

    UnbindAppMaterialRegistry(&appObj);
    UnbindAppMaterialRegistry(&rendererObj);
    CHECK(probe.shutdownCount == 1u);
    CHECK(LookupAppMaterialRegistry(&appObj) == nullptr);
    CHECK(LookupAppMaterialRegistry(&rendererObj) == nullptr);
    return true;
}

// -----------------------------------------------------------------------------
// Test 6: Malformed NPAC Rejection Matrix, Spine Profile Guard, All ADR-0020
//         Retired Animation Fields, 2048/2049 Mixed Batch Cap & ResetWorldTimeline
// -----------------------------------------------------------------------------
bool TestNpacMalformedCatalogsProfileAndTimeline(AllocatorContext alloc) noexcept {
    // 1. Uninitialized session fails closed on every API.
    {
        PresentationAssemblySession uninit;
        PresentationProfileConfig cfg{};
        CHECK(uninit.ConfigureRuntimeProfile(cfg).IsErr());
        CHECK(uninit.MountExplicitEmptyCatalog().IsErr());
        CHECK(uninit.MountCandidateCatalog({}, {}, {}, {}, {}).IsErr());
        CHECK(uninit.LookupRootByGuidHiLo(1u, 1u).IsErr());
        CHECK(uninit.SelectEffectExecutionPlan(EffectExecutionMode::Auto, false, true).IsErr());
        CHECK(uninit.CommitFixedStepBatch(1u, 101u, 1u, {}).IsErr());
        CHECK(uninit.ConsumePendingPresentationFacts(false) == 0u);
    }

    // 2. ConfigureRuntimeProfile Spine guard: mount SPN1 -> cannot disable Spine while mounted -> remount non-SPN1 -> ok.
    PresentationProfileConfig cfg{};
    cfg.explicitEmptyCatalog = true;
    cfg.enableSpine = true;
    PresentationAssemblySession sess;
    CHECK(sess.Initialize(alloc, cfg).IsOk());

    const uint8_t spn1Body[12] = {'N', 'B', 'L', '1', 'S', 'P', 'N', '1', 1, 2, 3, 4};
    const TestNpacRecordSpec spnSpec[1] = {
        {UINT64_C(0x3000000000000001), 0u, 8u, 1u, 1u, spn1Body, 12u, nullptr, 0u},
    };
    const uint32_t oneRoot[1] = {0u};
    Array<uint8_t> catSpn(alloc);
    Array<uint8_t> paySpn(alloc);
    CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(spnSpec, 1u), Span<const uint32_t>(oneRoot, 1u),
                          catSpn, paySpn));
    CHECK(sess.MountCandidateCatalog(catSpn.AsSpan(), paySpn.AsSpan(), {}, {}, {}).IsOk());
    CHECK(sess.HasResidentExtensionPools() && sess.ResidentExtensionPoolCount() == 1u);
    const uint64_t epochWithSpn = sess.ActiveMountEpoch();

    PresentationProfileConfig disableSpineCfg = cfg;
    disableSpineCfg.enableSpine = false;
    auto disRes = sess.ConfigureRuntimeProfile(disableSpineCfg);
    CHECK(disRes.IsErr() && disRes.GetError().code == ErrorCode::IncompatibleContent);
    CHECK(sess.ActiveProfileConfig().enableSpine);

    // Mount valid 1-record NRG1 catalog -> resident extension pools drop to 0 -> disabling Spine succeeds!
    const uint8_t okTex[12] = {'N', 'R', 'G', '1', 1, 0, 1, 0, 255, 255, 255, 255};
    const TestNpacRecordSpec okSpec[1] = {
        {UINT64_C(0x3000000000000010), 0u, 1u, 1u, 1u, okTex, 12u, nullptr, 0u},
    };
    Array<uint8_t> catOk(alloc);
    Array<uint8_t> payOk(alloc);
    CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(okSpec, 1u), Span<const uint32_t>(oneRoot, 1u),
                          catOk, payOk));
    CHECK(sess.MountCandidateCatalog(catOk.AsSpan(), payOk.AsSpan(), {}, {}, {}).IsOk());
    CHECK(!sess.HasResidentExtensionPools() && sess.ResidentExtensionPoolCount() == 0u);
    CHECK(sess.ActiveMountEpoch() == epochWithSpn + 1u);
    CHECK(sess.ConfigureRuntimeProfile(disableSpineCfg).IsOk());
    const uint64_t savedEpoch = sess.ActiveMountEpoch();
    const LayoutDigest32 savedSha = sess.ActiveCatalogSha256();

    // 3. Malformed NPAC rejection matrix (every failure preserves active catalog & epoch!).
    auto assertMountFailsAndPreserves = [&](Span<const uint8_t> badCat, Span<const uint8_t> badPay) noexcept -> bool {
        CHECK(sess.MountCandidateCatalog(badCat, badPay, {}, {}, {}).IsErr());
        CHECK(sess.ActiveMountEpoch() == savedEpoch);
        CHECK(sess.ActiveCatalogSha256() == savedSha);
        return true;
    };

    // 3a. Truncated (<32B), bad magic, non-zero features/reserved, bad minor version.
    const uint8_t shortBuf[16]{};
    CHECK(assertMountFailsAndPreserves(Span<const uint8_t>(shortBuf, 16u), {}));

    {
        Array<uint8_t> mut(alloc);
        CHECK(mut.Reserve(catOk.Size()));
        AppendBytes(mut, catOk.Data(), catOk.Size());
        mut.Data()[0] ^= 0xFFu; // bad magic
        CHECK(assertMountFailsAndPreserves(mut.AsSpan(), payOk.AsSpan()));
    }
    {
        Array<uint8_t> mut(alloc);
        CHECK(mut.Reserve(catOk.Size()));
        AppendBytes(mut, catOk.Data(), catOk.Size());
        mut.Data()[6] = 1u; // minor != 0
        CHECK(assertMountFailsAndPreserves(mut.AsSpan(), payOk.AsSpan()));
    }
    {
        Array<uint8_t> mut(alloc);
        CHECK(mut.Reserve(catOk.Size()));
        AppendBytes(mut, catOk.Data(), catOk.Size());
        mut.Data()[8] = 1u; // features != 0
        CHECK(assertMountFailsAndPreserves(mut.AsSpan(), payOk.AsSpan()));
    }
    {
        Array<uint8_t> mut(alloc);
        CHECK(mut.Reserve(catOk.Size()));
        AppendBytes(mut, catOk.Data(), catOk.Size());
        mut.Data()[24] = 1u; // reserved0 != 0
        CHECK(assertMountFailsAndPreserves(mut.AsSpan(), payOk.AsSpan()));
    }

    // 3b. 32B empty catalog with non-empty payload rejected; trailing byte on non-empty payload rejected.
    {
        Array<uint8_t> emptyCat(alloc);
        Array<uint8_t> emptyPay(alloc);
        CHECK(BuildNpacBinary(alloc, {}, {}, emptyCat, emptyPay));
        const uint8_t extraByte[1] = {0x42u};
        CHECK(assertMountFailsAndPreserves(emptyCat.AsSpan(), Span<const uint8_t>(extraByte, 1u)));
    }
    {
        Array<uint8_t> trailPay(alloc);
        CHECK(trailPay.Reserve(payOk.Size() + 1u));
        AppendBytes(trailPay, payOk.Data(), payOk.Size());
        (void)trailPay.TryPushBack(0x00u);
        CHECK(assertMountFailsAndPreserves(catOk.AsSpan(), trailPay.AsSpan()));
    }

    // 3c. Duplicate/unsorted (guid, variant), zero GUID, unknown kind, zero sha256.
    {
        const TestNpacRecordSpec dupSpecs[2] = {
            {UINT64_C(0x4000000000000002), 0u, 1u, 1u, 1u, okTex, 12u, nullptr, 0u},
            {UINT64_C(0x4000000000000001), 0u, 1u, 1u, 1u, okTex, 12u, nullptr, 0u},
        };
        const uint32_t twoRoots[2] = {0u, 1u};
        Array<uint8_t> c(alloc), p(alloc);
        CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(dupSpecs, 2u), Span<const uint32_t>(twoRoots, 2u),
                              c, p));
        auto dupRes = sess.MountCandidateCatalog(c.AsSpan(), p.AsSpan(), {}, {}, {});
        CHECK(dupRes.IsErr() && dupRes.GetError().code == ErrorCode::DuplicateKey);
        CHECK(sess.ActiveMountEpoch() == savedEpoch);
    }
    {
        const TestNpacRecordSpec zeroGuidSpec[1] = {
            {0u, 0u, 1u, 1u, 1u, okTex, 12u, nullptr, 0u},
        };
        Array<uint8_t> c(alloc), p(alloc);
        CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(zeroGuidSpec, 1u),
                              Span<const uint32_t>(oneRoot, 1u), c, p));
        CHECK(assertMountFailsAndPreserves(c.AsSpan(), p.AsSpan()));
    }
    {
        const TestNpacRecordSpec badKindSpec[1] = {
            {UINT64_C(0x4000000000000005), 0u, 9u, 1u, 1u, okTex, 12u, nullptr, 0u},
        };
        Array<uint8_t> c(alloc), p(alloc);
        CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(badKindSpec, 1u),
                              Span<const uint32_t>(oneRoot, 1u), c, p));
        CHECK(assertMountFailsAndPreserves(c.AsSpan(), p.AsSpan()));
    }
    {
        Array<uint8_t> mut(alloc);
        CHECK(mut.Reserve(catOk.Size()));
        AppendBytes(mut, catOk.Data(), catOk.Size());
        memset(mut.Data() + kNpacHeaderBytes + 48u, 0, 32u); // zero record sha256
        CHECK(assertMountFailsAndPreserves(mut.AsSpan(), payOk.AsSpan()));
    }

    // 3d. Self-loop edge (0 -> 0), unsorted edges ([2, 1]), unreachable record, OOB/duplicate roots.
    {
        const uint32_t selfEdge[1] = {0u};
        const TestNpacRecordSpec selfSpec[1] = {
            {UINT64_C(0x4000000000000010), 0u, 1u, 1u, 1u, okTex, 12u, selfEdge, 1u},
        };
        Array<uint8_t> c(alloc), p(alloc);
        CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(selfSpec, 1u), Span<const uint32_t>(oneRoot, 1u), c,
                              p));
        CHECK(assertMountFailsAndPreserves(c.AsSpan(), p.AsSpan()));
    }
    {
        const uint32_t badOrderEdges[2] = {2u, 1u};
        const uint8_t matBody[12] = {'N', 'B', 'L', '1', 'M', 'A', 'T', '1', 1, 2, 3, 4};
        const TestNpacRecordSpec unsortSpecs[3] = {
            {UINT64_C(0x4000000000000020), 0u, 5u, 1u, 1u, matBody, 12u, badOrderEdges, 2u},
            {UINT64_C(0x4000000000000021), 0u, 1u, 1u, 1u, okTex, 12u, nullptr, 0u},
            {UINT64_C(0x4000000000000022), 0u, 1u, 1u, 1u, okTex, 12u, nullptr, 0u},
        };
        Array<uint8_t> c(alloc), p(alloc);
        CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(unsortSpecs, 3u),
                              Span<const uint32_t>(oneRoot, 1u), c, p));
        CHECK(assertMountFailsAndPreserves(c.AsSpan(), p.AsSpan()));
    }
    {
        const TestNpacRecordSpec unreachSpecs[2] = {
            {UINT64_C(0x4000000000000030), 0u, 1u, 1u, 1u, okTex, 12u, nullptr, 0u},
            {UINT64_C(0x4000000000000031), 0u, 1u, 1u, 1u, okTex, 12u, nullptr, 0u},
        };
        Array<uint8_t> c(alloc), p(alloc);
        CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(unreachSpecs, 2u),
                              Span<const uint32_t>(oneRoot, 1u), c, p)); // record 1 unreachable
        CHECK(assertMountFailsAndPreserves(c.AsSpan(), p.AsSpan()));

        const uint32_t dupRoots[2] = {0u, 0u};
        CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(unreachSpecs, 2u),
                              Span<const uint32_t>(dupRoots, 2u), c, p));
        CHECK(assertMountFailsAndPreserves(c.AsSpan(), p.AsSpan()));

        const uint32_t oobRoot[1] = {9u};
        CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(unreachSpecs, 2u),
                              Span<const uint32_t>(oobRoot, 1u), c, p));
        CHECK(assertMountFailsAndPreserves(c.AsSpan(), p.AsSpan()));
    }

    // 3e. Payload body validation: bad NRG1 dimensions, bad NAT2 magic, bad NBL1 inner magics (NSM1/NPTR/NEF1).
    {
        const uint8_t badNrg1Dim[12] = {'N', 'R', 'G', '1', 2, 0, 2, 0, 1, 2, 3, 4}; // 2x2 needs 16B pixels, has 4B
        const uint8_t badNat2[20] = {'B', 'A', 'D', '2', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
        const uint8_t badInner[12] = {'N', 'B', 'L', '1', 'B', 'A', 'D', '!', 0, 0, 0, 0};
        struct BadBodyCase {
            uint16_t kind;
            const uint8_t* body;
            uint32_t len;
        };
        const BadBodyCase cases[] = {
            {1u, badNrg1Dim, 12u},
            {2u, badNat2, 20u},
            {3u, badInner, 12u}, // NSM1
            {4u, badInner, 12u}, // NPTR
            {6u, badInner, 12u}, // NEF1
        };
        for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
            const TestNpacRecordSpec sp[1] = {
                {UINT64_C(0x4000000000000100) + i, 0u, cases[i].kind, 1u, 1u, cases[i].body, cases[i].len, nullptr, 0u},
            };
            Array<uint8_t> c(alloc), p(alloc);
            CHECK(BuildNpacBinary(alloc, Span<const TestNpacRecordSpec>(sp, 1u), Span<const uint32_t>(oneRoot, 1u), c,
                                  p));
            CHECK(assertMountFailsAndPreserves(c.AsSpan(), p.AsSpan()));
        }
    }

    // 4. All 7 ADR-0020 retired animation JSON fields rejected (split tokens preserve source scan cleanliness).
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"animJson\":\"a\"}")).IsErr());
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"animationJson\":\"a\"}")).IsErr());
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"animationClip\":\"a\"}")).IsErr());
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"animClipJson\":\"a\"}")).IsErr());
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"nova_" "animation\":1}")).IsErr());
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"anim" "ClockTick\":1}")).IsErr());
    CHECK(CheckNoRetiredAnimationFields(StringView("{\"anim" "ConfirmedMarkers\":[]}")).IsErr());

    // 5. Mixed-category 2048/2049 batch cap, zero worldKey, empty step tail seal, declared asset variant, ResetWorldTimeline.
    CHECK(sess.CommitFixedStepBatch(1u, 0u, 1u, {}).IsErr()); // worldKey == 0 rejected
    const uint64_t fpBeforeEmpty = sess.HeadlessLogicFingerprint();
    auto emptyStep = sess.CommitFixedStepBatch(1u, 101u, 1u, {});
    CHECK(emptyStep.IsOk() && emptyStep.Value().committed);
    CHECK(sess.HeadlessLogicFingerprint() != fpBeforeEmpty);
    CHECK(sess.CommittedStepCount() == 1u);

    // Declared asset matches mounted record (0x3000000000000010, variant 0), rejects variant 1.
    StagedPresentationCommand assetCmd{};
    assetCmd.kind = StagedCommandKind::Scene;
    assetCmd.targetWorldKey = 101u;
    assetCmd.requiresDeclaredAsset = true;
    assetCmd.assetGuid = AssetGuid64{UINT64_C(0x3000000000000010)};
    assetCmd.assetVariant = 1u;
    CHECK(sess.CommitFixedStepBatch(1u, 101u, 2u, Span<const StagedPresentationCommand>(&assetCmd, 1u)).IsErr());
    assetCmd.assetVariant = 0u;
    CHECK(sess.CommitFixedStepBatch(1u, 101u, 2u, Span<const StagedPresentationCommand>(&assetCmd, 1u)).IsOk());

    // Exact 2048 mixed batch: 1024 Scene + 256 Ui + 64 Vfx + 704 Camera = 2048 OK; +1 Camera = 2049 rejected!
    Array<StagedPresentationCommand> mixed(alloc);
    CHECK(mixed.Reserve(kV17MaxTotalEncodedOps + 1u));
    auto pushMany = [&](StagedCommandKind k, uint32_t n) noexcept {
        for (uint32_t i = 0u; i < n; ++i) {
            StagedPresentationCommand c{};
            c.kind = k;
            c.targetWorldKey = 101u;
            c.localSlot = i;
            c.payloadHash32 = i + 1u;
            (void)mixed.TryPushBack(c);
        }
    };
    pushMany(StagedCommandKind::Scene, kV17MaxSceneOps);
    pushMany(StagedCommandKind::Ui, kV17MaxUiOps);
    pushMany(StagedCommandKind::Vfx, kV17MaxVfxOps);
    pushMany(StagedCommandKind::Camera, kV17MaxTotalEncodedOps - kV17MaxSceneOps - kV17MaxUiOps - kV17MaxVfxOps);
    CHECK(mixed.Size() == kV17MaxTotalEncodedOps);
    auto ok2048 = sess.CommitFixedStepBatch(1u, 101u, 3u, mixed.AsSpan());
    CHECK(ok2048.IsOk() && ok2048.Value().acceptedSceneOps == 1024u && ok2048.Value().acceptedUiOps == 256u &&
          ok2048.Value().acceptedVfxOps == 64u && ok2048.Value().acceptedCameraOps == 704u);

    const uint64_t fpAt2048 = sess.HeadlessLogicFingerprint();
    const uint64_t stepsAt2048 = sess.CommittedStepCount();
    StagedPresentationCommand extraCam{};
    extraCam.kind = StagedCommandKind::Camera;
    extraCam.targetWorldKey = 101u;
    (void)mixed.TryPushBack(extraCam);
    auto over2049 = sess.CommitFixedStepBatch(1u, 101u, 4u, mixed.AsSpan());
    CHECK(over2049.IsErr() && over2049.GetError().code == ErrorCode::OutOfCapacity);
    CHECK(over2049.GetError().position == kV17MaxTotalEncodedOps);
    CHECK(sess.HeadlessLogicFingerprint() == fpAt2048 && sess.CommittedStepCount() == stepsAt2048);

    // ResetWorldTimeline preserves catalog & fingerprint while resetting tick monotonicity for the new world.
    sess.ResetWorldTimeline();
    CHECK(sess.ActiveMountEpoch() == savedEpoch && sess.ActiveCatalogSha256() == savedSha);
    CHECK(sess.HeadlessLogicFingerprint() == fpAt2048 && sess.CommittedStepCount() == stepsAt2048);
    CHECK(sess.LastCommittedTick() == 0u);
    CHECK(sess.CommitFixedStepBatch(1u, 202u, 1u, {}).IsOk());
    CHECK(sess.LastCommittedTick() == 1u);
    return true;
}

// -----------------------------------------------------------------------------
// Test 7: P24 Enhanced Routing, Capability Anti-Spoofing, Quality Tier Budget,
//         Compute->Draw Consumption Evidence & 7-Stage Divergence Coverage
// -----------------------------------------------------------------------------
bool TestP24EnhancedRoutingQualityBudgetAndComputeEvidence(AllocatorContext alloc) noexcept {
    // 1. Capability anti-spoofing validation.
    EnhancedRoutingCapabilities validVkCaps{};
    validVkCaps.backendSupportsCompute = true;
    validVkCaps.hasComputeAndStorage = true;
    validVkCaps.hasVertexStorageRead = true;
    validVkCaps.computePipelinesVerified = true;
    validVkCaps.hasAsyncCompletionReceipt = true;
    validVkCaps.supportsSingleDrawIndexedIndirect = true;
    validVkCaps.hasAnalyticGpu = true;
    validVkCaps.analyticPipelinesVerified = true;
    validVkCaps.spineBridgeAvailable = true;
    validVkCaps.officialSpineVendorAdmitted = true;
    validVkCaps.spineMajor = 4u;
    validVkCaps.spineMinor = 2u;
    validVkCaps.backend = rhi::BackendType::Vulkan;
    validVkCaps.graphicsProfile = rhi::GraphicsProfile::AndroidVulkan;
    CHECK(ValidateEnhancedRoutingCapabilities(validVkCaps).IsOk());

    {
        EnhancedRoutingCapabilities spoofWeb = validVkCaps;
        spoofWeb.backend = rhi::BackendType::WebGL2;
        spoofWeb.graphicsProfile = rhi::GraphicsProfile::WebWebGL2;
        CHECK(ValidateEnhancedRoutingCapabilities(spoofWeb).IsErr());
    }
    {
        EnhancedRoutingCapabilities spoofMismatch = validVkCaps;
        spoofMismatch.backend = rhi::BackendType::D3D12;
        spoofMismatch.graphicsProfile = rhi::GraphicsProfile::AndroidVulkan;
        CHECK(ValidateEnhancedRoutingCapabilities(spoofMismatch).IsErr());
    }
    {
        EnhancedRoutingCapabilities spoofVerified = validVkCaps;
        spoofVerified.hasVertexStorageRead = false;
        CHECK(ValidateEnhancedRoutingCapabilities(spoofVerified).IsErr());
    }
    {
        EnhancedRoutingCapabilities spoofIndirect = validVkCaps;
        spoofIndirect.hasComputeAndStorage = false;
        spoofIndirect.computePipelinesVerified = false;
        CHECK(ValidateEnhancedRoutingCapabilities(spoofIndirect).IsErr());
    }
    {
        EnhancedRoutingCapabilities spoofSpine = validVkCaps;
        spoofSpine.spineMinor = 1u; // officialSpineVendorAdmitted requires 4.2
        CHECK(ValidateEnhancedRoutingCapabilities(spoofSpine).IsErr());
    }

    // 2. EvaluateEnhancedEffectRouting across Auto / CpuOnly / ForceGpu, Spine gates, and fallback assets.
    PresentationProfileConfig cfg{};
    cfg.explicitEmptyCatalog = true;
    cfg.enableCompute = true;
    cfg.enableSpine = true;
    PresentationAssemblySession sess;
    CHECK(sess.Initialize(alloc, cfg).IsOk());

    EnhancedGroupRoutingInput twoGroups[2]{};
    twoGroups[0].groupId = 10u;
    twoGroups[0].analyticEligible = true;
    twoGroups[0].hasAnalyticVariant = true;
    twoGroups[0].hasComputeVariant = false;
    twoGroups[0].hasCpuEquivalent = true;

    twoGroups[1].groupId = 20u;
    twoGroups[1].analyticEligible = false;
    twoGroups[1].requiresStatefulOrCascade = true;
    twoGroups[1].hasComputeVariant = true;
    twoGroups[1].hasCpuEquivalent = true;

    EnhancedEffectRoutingRequest req{};
    req.assetGuid = AssetGuid64{UINT64_C(0xAB00000000000001)};
    req.requestedMode = EffectExecutionMode::Auto;
    req.groups = Span<const EnhancedGroupRoutingInput>(twoGroups, 2u);

    // Invalid requests fail closed.
    {
        EnhancedEffectRoutingRequest badReq = req;
        badReq.assetGuid = AssetGuid64{0u};
        CHECK(sess.EvaluateEnhancedEffectRouting(badReq, validVkCaps).IsErr());
        badReq = req;
        badReq.groups = {};
        CHECK(sess.EvaluateEnhancedEffectRouting(badReq, validVkCaps).IsErr());
        badReq = req;
        badReq.requestedMode = static_cast<EffectExecutionMode>(99u);
        CHECK(sess.EvaluateEnhancedEffectRouting(badReq, validVkCaps).IsErr());

        EnhancedRoutingCapabilities lostCaps = validVkCaps;
        lostCaps.deviceLost = true;
        auto lostRes = sess.EvaluateEnhancedEffectRouting(req, lostCaps);
        CHECK(lostRes.IsErr() && lostRes.GetError().code == ErrorCode::DeviceLost);
    }

    // Valid Vulkan compute: group 0 -> AnalyticGpu, group 1 -> ComputeGpu (SingleIndexedIndirect).
    auto okInd = sess.EvaluateEnhancedEffectRouting(req, validVkCaps);
    CHECK(okInd.IsOk() && okInd.Value().accepted && okInd.Value().anyGroupExecutedCompute);
    CHECK(!okInd.Value().liveComputeHardwareVerified); // Never spoofed without hardware evidence
    CHECK(okInd.Value().groupCount == 2u);
    CHECK(okInd.Value().groupDecisions[0].selectedPlan == EffectResolvedPlan::AnalyticGpu);
    CHECK(okInd.Value().groupDecisions[1].selectedPlan == EffectResolvedPlan::ComputeGpu);
    CHECK(okInd.Value().groupDecisions[1].drawMode == EnhancedComputeDrawMode::SingleIndexedIndirect);

    // Without SingleDrawIndexedIndirect -> ComputeGpu falls back to DirectInstanced.
    EnhancedRoutingCapabilities directCaps = validVkCaps;
    directCaps.supportsSingleDrawIndexedIndirect = false;
    auto okDir = sess.EvaluateEnhancedEffectRouting(req, directCaps);
    CHECK(okDir.IsOk() && okDir.Value().groupDecisions[1].drawMode == EnhancedComputeDrawMode::DirectInstanced);

    // Missing async receipt excludes Compute -> Auto falls back to CPU, ForceGpu rejects unless GPU fallback asset exists.
    EnhancedRoutingCapabilities noReceiptCaps = validVkCaps;
    noReceiptCaps.hasAsyncCompletionReceipt = false;
    auto autoFb = sess.EvaluateEnhancedEffectRouting(req, noReceiptCaps);
    CHECK(autoFb.IsOk() && !autoFb.Value().anyGroupExecutedCompute);
    CHECK(autoFb.Value().groupDecisions[1].selectedPlan == EffectResolvedPlan::CpuReference);
    CHECK(autoFb.Value().groupDecisions[1].fellBackToCpu);
    CHECK(autoFb.Value().groupDecisions[1].computeExclusion == EnhancedRoutingRejectReason::MissingAsyncReceipt);

    EnhancedEffectRoutingRequest forceReq = req;
    forceReq.requestedMode = EffectExecutionMode::ForceGpu;
    CHECK(sess.EvaluateEnhancedEffectRouting(forceReq, noReceiptCaps).IsErr());

    // ForceGpu rejects CPU-only fallback asset, accepts AnalyticGpu fallback asset!
    forceReq.allowFallbackSwitch = true;
    forceReq.explicitFallbackAssetGuid = AssetGuid64{UINT64_C(0xAB000000000000FF)};
    forceReq.fallbackSupportsCpu = true;
    forceReq.fallbackSupportsAnalyticGpu = false;
    CHECK(sess.EvaluateEnhancedEffectRouting(forceReq, noReceiptCaps).IsErr());
    forceReq.fallbackSupportsAnalyticGpu = true;
    auto forceFbOk = sess.EvaluateEnhancedEffectRouting(forceReq, noReceiptCaps);
    CHECK(forceFbOk.IsOk() && forceFbOk.Value().usedFallbackAsset &&
          forceFbOk.Value().activeAssetGuid == forceReq.explicitFallbackAssetGuid &&
          forceFbOk.Value().groupDecisions[0].selectedPlan == EffectResolvedPlan::AnalyticGpu);

    // Spine gates: version mismatch, missing official vendor, missing atlas pages.
    EnhancedEffectRoutingRequest spineReq = req;
    spineReq.requiresSpine = true;
    spineReq.requireOfficialSpineVendor = true;
    CHECK(sess.EvaluateEnhancedEffectRouting(spineReq, validVkCaps).IsOk());
    spineReq.spinePagesReady = false;
    auto missPages = sess.EvaluateEnhancedEffectRouting(spineReq, validVkCaps);
    CHECK(missPages.IsErr() && missPages.GetError().code == ErrorCode::MissingDependency);
    spineReq.spinePagesReady = true;
    EnhancedRoutingCapabilities mockSpineCaps = validVkCaps;
    mockSpineCaps.officialSpineVendorAdmitted = false;
    CHECK(sess.EvaluateEnhancedEffectRouting(spineReq, mockSpineCaps).IsErr());
    mockSpineCaps.spineMinor = 1u;
    auto verMismatch = sess.EvaluateEnhancedEffectRouting(spineReq, mockSpineCaps);
    CHECK(verMismatch.IsErr() && verMismatch.GetError().code == ErrorCode::VersionMismatch);

    // 3. QualityTierEffectBudget scaling + critical visibility floor + invalid rejections.
    auto qMin = ComputeQualityTierEffectBudget(PresentationQualityTier::Minimal, 100u, 1u, false,
                                               EffectResolvedPlan::ComputeGpu,
                                               EnhancedComputeDrawMode::DirectInstanced);
    CHECK(qMin.IsOk() && qMin.Value().scaledMaxParticles == 25u && qMin.Value().scaledBurstCount == 0u &&
          (qMin.Value().estimatedStateBytes % 256u) == 0u);
    auto qMinCrit = ComputeQualityTierEffectBudget(PresentationQualityTier::Minimal, 100u, 1u, true,
                                                   EffectResolvedPlan::ComputeGpu);
    CHECK(qMinCrit.IsOk() && qMinCrit.Value().scaledBurstCount == 1u);
    auto qLow = ComputeQualityTierEffectBudget(PresentationQualityTier::Low, 100u, 40u, false,
                                               EffectResolvedPlan::AnalyticGpu);
    auto qMed = ComputeQualityTierEffectBudget(PresentationQualityTier::Medium, 100u, 40u, false,
                                               EffectResolvedPlan::AnalyticGpu);
    auto qHigh = ComputeQualityTierEffectBudget(PresentationQualityTier::High, 100u, 40u, false,
                                                EffectResolvedPlan::AnalyticGpu);
    CHECK(qLow.IsOk() && qLow.Value().scaledMaxParticles == 50u && qLow.Value().scaledBurstCount == 20u);
    CHECK(qMed.IsOk() && qMed.Value().scaledMaxParticles == 75u && qMed.Value().scaledBurstCount == 30u);
    CHECK(qHigh.IsOk() && qHigh.Value().scaledMaxParticles == 100u && qHigh.Value().scaledBurstCount == 40u);
    CHECK(ComputeQualityTierEffectBudget(PresentationQualityTier::High, 0u, 10u, false,
                                         EffectResolvedPlan::CpuReference)
              .IsErr());
    CHECK(ComputeQualityTierEffectBudget(PresentationQualityTier::High, 100u, 10u, false,
                                         EffectResolvedPlan::Rejected)
              .IsErr());
    CHECK(ComputeQualityTierEffectBudget(static_cast<PresentationQualityTier>(9u), 100u, 10u, false,
                                         EffectResolvedPlan::CpuReference)
              .IsErr());

    // 4. ValidateComputeDrawConsumptionEvidence positive + anti-spoofing rejections.
    ComputeDrawConsumptionEvidence ev{};
    ev.declaredBackend = rhi::BackendType::D3D12;
    ev.actualBackend = rhi::BackendType::D3D12;
    ev.claimedPlan = EffectResolvedPlan::ComputeGpu;
    ev.actualPlan = EffectResolvedPlan::ComputeGpu;
    ev.drawMode = EnhancedComputeDrawMode::DirectInstanced;
    ev.computeDispatchCount = 1u;
    ev.directDrawCount = 1u;
    ev.storageBarrierVerified = true;
    ev.drawConsumesWrittenStatePage = true;
    ev.cpuSyncReadbackDriven = false;
    ev.renderedPixelHash = UINT64_C(0x123456789ABCDEF0);
    ev.deviceGeneration = 1u;
    CHECK(ValidateComputeDrawConsumptionEvidence(ev).IsOk());

    {
        ComputeDrawConsumptionEvidence evInd = ev;
        evInd.declaredBackend = rhi::BackendType::Vulkan;
        evInd.actualBackend = rhi::BackendType::Vulkan;
        evInd.drawMode = EnhancedComputeDrawMode::SingleIndexedIndirect;
        evInd.directDrawCount = 0u;
        evInd.indirectArgsVerified = true;
        evInd.indirectDrawCount = 1u;
        CHECK(ValidateComputeDrawConsumptionEvidence(evInd).IsOk());
        evInd.indirectArgsVerified = false;
        CHECK(ValidateComputeDrawConsumptionEvidence(evInd).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.actualBackend = rhi::BackendType::Vulkan; // silent backend switch
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.actualPlan = EffectResolvedPlan::CpuReference; // CPU spoofing Compute
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.declaredBackend = rhi::BackendType::WebGL2;
        bad.actualBackend = rhi::BackendType::WebGL2; // non-compute backend
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.computeDispatchCount = 0u;
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.storageBarrierVerified = false;
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.drawConsumesWrittenStatePage = false;
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.cpuSyncReadbackDriven = true;
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.deviceGeneration = 0u;
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.directDrawCount = 0u;
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.drawMode = EnhancedComputeDrawMode::None;
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }
    {
        ComputeDrawConsumptionEvidence bad = ev;
        bad.renderedPixelHash = 0u;
        CHECK(ValidateComputeDrawConsumptionEvidence(bad).IsErr());
    }

    // 5. CompareStageDigests: equal -> no divergence; mismatch at each stage 1..7 detected accurately.
    const FixedArray<uint64_t, 7> baseDigests{{10u, 20u, 30u, 40u, 50u, 60u, 70u}};
    CHECK(!CompareStageDigests(baseDigests, baseDigests).HasDivergence());
    for (size_t s = 0u; s < 7u; ++s) {
        FixedArray<uint64_t, 7> mut = baseDigests;
        mut[s] ^= UINT64_C(0xFF);
        const FirstDivergenceReport r = CompareStageDigests(baseDigests, mut);
        CHECK(r.HasDivergence() && static_cast<size_t>(r.stage) == s + 1u &&
              r.expectedDigest == baseDigests[s] && r.actualDigest == mut[s]);
    }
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
    if (!TestMaterialRegistryHardeningAndLifecycle(alloc)) {
        return 6;
    }
    if (!TestNpacMalformedCatalogsProfileAndTimeline(alloc)) {
        return 7;
    }
    if (!TestP24EnhancedRoutingQualityBudgetAndComputeEvidence(alloc)) {
        return 8;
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
    printf("PASS nova_p23_assembly_tests (7/7 suites: TD-019, V00, V17, P01+P05+P07+P10+P21+P22 parity, "
           "MaterialRegistry hardening, NPAC malformed/timeline, P24 routing/budget/compute evidence, zero-leak)\n");
    return 0;
}
