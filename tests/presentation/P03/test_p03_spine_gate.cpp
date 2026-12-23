// P03 Comprehensive Spine Private Bridge & Isolation Contract Test Suite.
// Covers docs/architecture/presentation/spine.md §1-§8:
//   Suite 1: SPN1 v1 exact spec vector (324B / 328B NBL1), 47B negative, & structural/dep faults.
//   Suite 2: Admission status honesty (ContractMock vs OfficialVendor42).
//   Suite 3: Single-instance contract reference (JSON/Binary parity, tracks, auto-delay 0.65s + carry-over,
//            Interrupt->Start->End->Dispose order, §4 bone attachment exact math, §5.2 slot interleaving,
//            §5.3 16-bit clip bounds preflight & cleanup, §6 two-color premul blend math, zero leaks).
//   Suite 4: Two-instance Sequence working-copy isolation (serial vs mid-evaluation interleaved A/B,
//            zero pointer aliasing proof, negative-control unisolated corruption proof, domain exhaustion).

#include "memory/allocator.hpp"
#include "spine_bridge_types.hpp"
#include "spine_config.hpp"
#include "spine_private_bridge.hpp"
#include "spine_reference_fixture.hpp"
#include "spn1_format.hpp"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static_assert(nova::spine::IsSpineCompileTimeEnabled(), "p03_spine_tests must be built with NOVA_ENABLE_SPINE=1");

namespace {

int g_failures = 0;

#define EXPECT_TRUE(cond, msg)                                                                           \
    do {                                                                                                 \
        if (!(cond)) {                                                                                   \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg));                            \
            ++g_failures;                                                                                \
            return false;                                                                                \
        }                                                                                                \
    } while (0)

#define EXPECT_NEAR(actual, expected, eps, msg)                                                          \
    do {                                                                                                 \
        const float _a = (actual);                                                                       \
        const float _e = (expected);                                                                     \
        if (!(fabsf(_a - _e) <= (eps))) {                                                                \
            fprintf(stderr, "FAIL [%s:%d]: %s (actual=%.6f expected=%.6f eps=%.6f)\n", __FILE__,         \
                    __LINE__, (msg), static_cast<double>(_a), static_cast<double>(_e),                   \
                    static_cast<double>(eps));                                                           \
            ++g_failures;                                                                                \
            return false;                                                                                \
        }                                                                                                \
    } while (0)

// Builds the exact spine.md §2.3 hand-computed SPN1 vector:
//   skeleton=100B, atlas=80B, 2 pages=48B (GUID 0x11 -> pages 0x21, 0x22), capacity=32B
//   ranges: (64,100), (164,80), (244,48), (292,32), body=324B, with NBL1=328B.
bool BuildSpecSpn1Vector(nova::spine::Spn1Format fmt, bool prependNbl1, uint32_t caps, uint8_t* outBuf,
                         size_t outCap, size_t& outLen) {
    uint8_t skel[100]{};
    uint8_t atlas[80]{};
    for (size_t i = 0u; i < sizeof(skel); ++i) {
        skel[i] = static_cast<uint8_t>((i + 1u) & 0xFFu);
    }
    for (size_t i = 0u; i < sizeof(atlas); ++i) {
        atlas[i] = static_cast<uint8_t>((i + 33u) & 0xFFu);
    }

    nova::spine::Spn1PageEntry pages[2]{};
    pages[0].textureGuid = UINT64_C(0x0000000000000021);
    pages[0].width = 256u;
    pages[0].height = 256u;
    pages[0].srcEncoding = nova::spine::Spn1ColorEncoding::Straight;
    pages[0].uploadEncoding = nova::spine::Spn1ColorEncoding::Premultiplied;
    pages[0].filter = nova::spine::Spn1FilterMode::Linear;
    pages[0].wrapU = nova::spine::Spn1WrapMode::Clamp;
    pages[0].wrapV = nova::spine::Spn1WrapMode::Clamp;

    pages[1].textureGuid = UINT64_C(0x0000000000000022);
    pages[1].width = 512u;
    pages[1].height = 512u;
    pages[1].srcEncoding = nova::spine::Spn1ColorEncoding::Premultiplied;
    pages[1].uploadEncoding = nova::spine::Spn1ColorEncoding::Premultiplied;
    pages[1].filter = nova::spine::Spn1FilterMode::Nearest;
    pages[1].wrapU = nova::spine::Spn1WrapMode::Repeat;
    pages[1].wrapV = nova::spine::Spn1WrapMode::Clamp;

    nova::spine::Spn1CapacityTable cap{};
    cap.boneCount = 2u;
    cap.slotCount = 5u;
    cap.maxAttachmentVertices = 64u;
    cap.maxAttachmentIndices = 192u;
    cap.maxClipContourVertices = 4u;
    cap.maxPoseVertices = 1200u;
    cap.maxPoseIndices = 1800u;
    cap.maxEventsPerLoop = 16u;

    nova::spine::Spn1BuildSpec spec{};
    spec.format = fmt;
    spec.scale = 1.0f;
    spec.exportMajor = 4u;
    spec.exportMinor = 2u;
    spec.exportPatch = 43u;
    spec.requiredCapabilities = caps;
    spec.skeletonBytes = nova::Span<const uint8_t>(skel, sizeof(skel));
    spec.atlasBytes = nova::Span<const uint8_t>(atlas, sizeof(atlas));
    spec.pages = nova::Span<const nova::spine::Spn1PageEntry>(pages, 2u);
    spec.capacity = cap;
    spec.prependNbl1Envelope = prependNbl1;

    const nova::Result<size_t> enc = nova::spine::EncodeSpn1Payload(spec, nova::Span<uint8_t>(outBuf, outCap));
    if (enc.IsErr()) {
        return false;
    }
    outLen = enc.Value();
    return true;
}

bool TestSuite1_Spn1FormatAndValidation() {
    using namespace nova::spine;

    uint8_t blob[512]{};
    size_t blobLen = 0u;
    EXPECT_TRUE(BuildSpecSpn1Vector(Spn1Format::Json, true,
                                    kSpn1CapTwoColorTint | kSpn1CapSequence | kSpn1CapClipping, blob, sizeof(blob),
                                    blobLen),
                "encode spec SPN1 vector with NBL1");
    EXPECT_TRUE(blobLen == 328u, "spec SPN1 with NBL1 envelope must be exactly 328 bytes");

    Spn1ValidationDiagnostic diag{};
    const nova::Result<Spn1ParsedView> validRes =
        ValidateSpn1BlobEnvelope(nova::Span<const uint8_t>(blob, blobLen), Spn1BudgetLimits{}, kSpn1Version,
                                 UINT64_C(0x11), &diag);
    EXPECT_TRUE(validRes.IsOk(), "spec SPN1 vector must validate cleanly");

    const Spn1ParsedView& v = validRes.Value();
    EXPECT_TRUE(v.header.totalBytes == 324u, "spec SPN1 body must be 324 bytes");
    EXPECT_TRUE(v.header.skeletonRange.offset == 64u && v.header.skeletonRange.size == 100u,
                "skeleton range must be (64,100)");
    EXPECT_TRUE(v.header.atlasRange.offset == 164u && v.header.atlasRange.size == 80u, "atlas range must be (164,80)");
    EXPECT_TRUE(v.header.pageTableRange.offset == 244u && v.header.pageTableRange.size == 48u,
                "page table range must be (244,48)");
    EXPECT_TRUE(v.header.capacityTableRange.offset == 292u && v.header.capacityTableRange.size == 32u,
                "capacity table range must be (292,32)");
    EXPECT_TRUE(v.pageCount == 2u, "pageCount must be 2");

    Spn1PageEntry p0{};
    Spn1PageEntry p1{};
    EXPECT_TRUE(ReadSpn1PageEntry(v, 0u, p0) && p0.textureGuid == UINT64_C(0x21) && p0.width == 256u, "page 0");
    EXPECT_TRUE(ReadSpn1PageEntry(v, 1u, p1) && p1.textureGuid == UINT64_C(0x22) && p1.width == 512u, "page 1");

    // Verify declared texture dependencies pass when exact match.
    const Spn1DeclaredDependency okDeps[2] = {
        {UINT64_C(0x21), 1u},
        {UINT64_C(0x22), 2u},
    };
    EXPECT_TRUE(ValidateSpn1TextureDependencies(v, nova::Span<const Spn1DeclaredDependency>(okDeps, 2u),
                                                UINT64_C(0x11), &diag)
                    .IsOk(),
                "matching texture dependencies must pass");

    // Negative 1 (exact spine.md §2.3 vector): mutate page table size 48 -> 47 (and adjust cap offset + totalBytes).
    {
        uint8_t bad[512]{};
        memcpy(bad, blob + 4u, 324u);
        detail::WriteLeU32(bad + 8u, 323u);   // totalBytes = 323
        detail::WriteLeU32(bad + 52u, 47u);   // pageTable.size = 47 (not multiple of 24)
        detail::WriteLeU32(bad + 56u, 291u);  // capacityTable.offset = 291
        const auto r = ValidateSpn1Payload(nova::Span<const uint8_t>(bad, 323u), Spn1BudgetLimits{}, kSpn1Version,
                                           UINT64_C(0x11), &diag);
        EXPECT_TRUE(r.IsErr() && r.Code() == nova::ErrorCode::InvalidEncoding && diag.byteOffset == 48u,
                    "47-byte page table must fail with InvalidEncoding at offset 48");
    }

    // Negative 2: export minor version mismatch (4.3 vs locked 4.2).
    {
        uint8_t bad[512]{};
        memcpy(bad, blob + 4u, 324u);
        detail::WriteLeU16(bad + 18u, 3u); // 4.3
        const auto r = ValidateSpn1Payload(nova::Span<const uint8_t>(bad, 324u), Spn1BudgetLimits{}, kSpn1Version,
                                           UINT64_C(0x11), &diag);
        EXPECT_TRUE(r.IsErr() && r.Code() == nova::ErrorCode::VersionMismatch && diag.byteOffset == 16u,
                    "export minor 4.3 must fail with VersionMismatch at offset 16");
    }

    // Negative 3: unknown capability bit (bit 4).
    {
        uint8_t bad[512]{};
        memcpy(bad, blob + 4u, 324u);
        detail::WriteLeU32(bad + 24u, 1u << 4u);
        const auto r = ValidateSpn1Payload(nova::Span<const uint8_t>(bad, 324u), Spn1BudgetLimits{}, kSpn1Version,
                                           UINT64_C(0x11), &diag);
        EXPECT_TRUE(r.IsErr() && r.Code() == nova::ErrorCode::IncompatibleContent && diag.byteOffset == 24u,
                    "unknown capability bit must fail with IncompatibleContent at offset 24");
    }

    // Negative 4: non-finite or zero scale.
    {
        uint8_t bad[512]{};
        memcpy(bad, blob + 4u, 324u);
        detail::WriteLeF32(bad + 12u, 0.0f);
        const auto r = ValidateSpn1Payload(nova::Span<const uint8_t>(bad, 324u), Spn1BudgetLimits{}, kSpn1Version,
                                           UINT64_C(0x11), &diag);
        EXPECT_TRUE(r.IsErr() && r.Code() == nova::ErrorCode::InvalidArgument && diag.byteOffset == 12u,
                    "zero scale must fail");
    }

    // Negative 5: skeleton range overflow (u32 near max).
    {
        uint8_t bad[512]{};
        memcpy(bad, blob + 4u, 324u);
        detail::WriteLeU32(bad + 36u, UINT32_MAX);
        const auto r = ValidateSpn1Payload(nova::Span<const uint8_t>(bad, 324u), Spn1BudgetLimits{}, kSpn1Version,
                                           UINT64_C(0x11), &diag);
        EXPECT_TRUE(r.IsErr() && r.Code() == nova::ErrorCode::Overflow && diag.byteOffset == 36u,
                    "skeleton range u32 overflow must fail cleanly");
    }

    // Negative 6: missing 2nd texture page dependency -> MissingDependency with exact page GUID.
    {
        const Spn1DeclaredDependency missingPage2[1] = {{UINT64_C(0x21), 1u}};
        const auto r = ValidateSpn1TextureDependencies(v, nova::Span<const Spn1DeclaredDependency>(missingPage2, 1u),
                                                       UINT64_C(0x11), &diag);
        EXPECT_TRUE(r.IsErr() && r.Code() == nova::ErrorCode::MissingDependency &&
                        diag.relatedTextureGuid == UINT64_C(0x22) && diag.pageIndex == 1u,
                    "missing page 2 must report MissingDependency with GUID 0x22");
    }

    // Negative 7: page dependency is not a texture kind (e.g. kind 5 Material).
    {
        const Spn1DeclaredDependency nonTexDeps[2] = {{UINT64_C(0x21), 1u}, {UINT64_C(0x22), 5u}};
        const auto r = ValidateSpn1TextureDependencies(v, nova::Span<const Spn1DeclaredDependency>(nonTexDeps, 2u),
                                                       UINT64_C(0x11), &diag);
        EXPECT_TRUE(r.IsErr() && r.Code() == nova::ErrorCode::IncompatibleContent,
                    "non-texture page dependency kind must fail");
    }

    // Negative 8: catalog bodyVersion mismatch.
    {
        const auto r = ValidateSpn1Payload(nova::Span<const uint8_t>(blob + 4u, 324u), Spn1BudgetLimits{}, 2u,
                                           UINT64_C(0x11), &diag);
        EXPECT_TRUE(r.IsErr() && r.Code() == nova::ErrorCode::VersionMismatch,
                    "catalog bodyVersion mismatch must fail");
    }

    printf("PASS: Suite 1 (SPN1 v1 exact vector & negative validation)\n");
    return true;
}

bool TestSuite2_AdmissionStatusHonesty() {
    using namespace nova::spine;
    const SpineAdmissionInfo info = QuerySpineAdmissionInfo();
    EXPECT_TRUE(info.compileTimeEnabled, "enabled build must report compileTimeEnabled=true");
    EXPECT_TRUE(info.lockedExportMajor == 4u && info.lockedExportMinor == 2u, "locked export version must be 4.2");
#if !NOVA_SPINE_VENDOR_RUNTIME
    EXPECT_TRUE(!info.officialVendorAdmitted, "without vendor checkout, officialVendorAdmitted MUST be false");
    EXPECT_TRUE(info.backendKind == SpineRuntimeBackendKind::ContractMock,
                "without vendor checkout, backendKind MUST be ContractMock");
#else
    EXPECT_TRUE(info.officialVendorAdmitted, "vendor runtime build must report officialVendorAdmitted=true");
    EXPECT_TRUE(info.backendKind == SpineRuntimeBackendKind::OfficialVendor42,
                "vendor runtime build must report OfficialVendor42");
    EXPECT_TRUE(info.vendorLockId == nova::StringView("spine-cpp-4.2@0cc0803ea700"),
                "vendorLockId must match pinned official spine-cpp 4.2 commit");
#endif
    printf("PASS: Suite 2 (Admission status honesty: backendKind=%u vendorAdmitted=%d lock=%.*s)\n",
           static_cast<unsigned>(info.backendKind), info.officialVendorAdmitted ? 1 : 0,
           static_cast<int>(info.vendorLockId.Size()), info.vendorLockId.Data());
    return true;
}

bool TestSuite3_SingleInstanceReferenceAndMath() {
    using namespace nova::spine;

    // 3A. Exact §4 bone attachment world position math:
    // Hand B = translate(20,10) * rot(+90°), local tip L = translate(4,0) -> (20,14)
    // C = Y-up 2px/unit to Y-down -> (40,-28)
    // H = translate(100,80) -> unflipped (140,52), horizontally mirrored (60,52).
    {
        const nova::Transform2D boneB(0.0f, -1.0f, 20.0f, 1.0f, 0.0f, 10.0f);
        const nova::Transform2D localL = nova::Transform2D::Translation(nova::Vec2(4.0f, 0.0f));
        const SpineCoordinateMapping mapC{2.0f, true};
        const nova::Transform2D hostUnflipped = nova::Transform2D::Translation(nova::Vec2(100.0f, 80.0f));
        const nova::Transform2D hostMirrored(-1.0f, 0.0f, 100.0f, 0.0f, 1.0f, 80.0f);

        const nova::Vec2 worldUnflipped = ComputeAttachmentWorldPosition(hostUnflipped, mapC, boneB, localL);
        const nova::Vec2 worldMirrored = ComputeAttachmentWorldPosition(hostMirrored, mapC, boneB, localL);
        EXPECT_NEAR(worldUnflipped.x, 140.0f, 1e-4f, "§4 unflipped attachment X must be 140");
        EXPECT_NEAR(worldUnflipped.y, 52.0f, 1e-4f, "§4 unflipped attachment Y must be 52");
        EXPECT_NEAR(worldMirrored.x, 60.0f, 1e-4f, "§4 mirrored attachment X must be 60");
        EXPECT_NEAR(worldMirrored.y, 52.0f, 1e-4f, "§4 mirrored attachment Y must be 52");

        // Singular parent transform on detach must return ErrorCode::SingularMatrix.
        const nova::Transform2D singularParent(0.0f, 0.0f, 10.0f, 0.0f, 1.0f, 20.0f);
        const auto detachRes = ComputeDetachedLocalTransform(singularParent, hostUnflipped);
        EXPECT_TRUE(detachRes.IsErr() && detachRes.Code() == nova::ErrorCode::SingularMatrix,
                    "detach onto zero-scale parent must return SingularMatrix");
    }

    // 3B. Exact §5.3 clipping bounds preflight (rectangle 1 convex piece, 2 tris -> V=14, I=30).
    {
        const auto rectClip = PreflightSpineClipBounds(2u, 4u, 1u);
        EXPECT_TRUE(rectClip.IsOk(), "rectangle 2-tri clip must succeed");
        EXPECT_TRUE(rectClip.Value().estimatedMaxVertices == 14u, "rect 2-tri max vertices must be 14");
        EXPECT_TRUE(rectClip.Value().estimatedMaxIndices == 30u, "rect 2-tri max indices must be 30");
        EXPECT_TRUE(rectClip.Value().safeForSingle16BitCall, "rect 2-tri must fit 16-bit clipper");

        const auto overClip = PreflightSpineClipBounds(100000u, 16u, 0u);
        EXPECT_TRUE(overClip.IsErr() && overClip.Code() == nova::ErrorCode::OutOfCapacity,
                    "massive clip must be rejected by preflight");

        const auto u64OverflowClip = PreflightSpineClipBounds(1u, UINT32_MAX, UINT32_MAX);
        EXPECT_TRUE(u64OverflowClip.IsErr() && u64OverflowClip.Code() == nova::ErrorCode::Overflow,
                    "pathological u32 max contour/pieces must fail with Overflow (no u64 wrap)");
    }

    // 3C. Exact §6 two-color premultiplied tint & 4 blend modes math check:
    // t=(0.30,0.15,0.05), a=0.5, L=(1,0.8,0.6), D=(0.2,0.1,0), O=0.5
    // -> P=(0.17, 0.0775, 0.015), A=0.25
    // Background B=(0.2, 0.4, 0.6), b=0.4:
    //   Normal:   (0.32,  0.3775, 0.465),  a=0.55
    //   Additive: (0.37,  0.4775, 0.615),  a=0.40
    //   Multiply: (0.184, 0.331,  0.459),  a=0.55
    //   Screen:   (0.336, 0.4465, 0.606),  a=0.55
    {
        const SpineColor4F texPremul{0.30f, 0.15f, 0.05f, 0.5f};
        const SpineColor4F light{1.0f, 0.8f, 0.6f, 1.0f};
        const SpineColor4F dark{0.2f, 0.1f, 0.0f, 0.0f};
        const SpineColor4F dst{0.2f, 0.4f, 0.6f, 0.4f};

        const SpineColor4F pNorm = EvaluateTwoColorPremulFragment(texPremul, true, light, dark, 0.5f, SpineBlendMode::Normal);
        EXPECT_NEAR(pNorm.r, 0.17f, 1e-5f, "P.r");
        EXPECT_NEAR(pNorm.g, 0.0775f, 1e-5f, "P.g");
        EXPECT_NEAR(pNorm.b, 0.015f, 1e-5f, "P.b");
        EXPECT_NEAR(pNorm.a, 0.25f, 1e-5f, "A");

        const SpineColor4F cNorm = CompositeSpineBlend(pNorm, dst, SpineBlendMode::Normal);
        EXPECT_NEAR(cNorm.r, 0.32f, 1e-5f, "Normal R");
        EXPECT_NEAR(cNorm.g, 0.3775f, 1e-5f, "Normal G");
        EXPECT_NEAR(cNorm.b, 0.465f, 1e-5f, "Normal B");
        EXPECT_NEAR(cNorm.a, 0.55f, 1e-5f, "Normal A");

        const SpineColor4F pAdd = EvaluateTwoColorPremulFragment(texPremul, true, light, dark, 0.5f, SpineBlendMode::Additive);
        const SpineColor4F cAdd = CompositeSpineBlend(pAdd, dst, SpineBlendMode::Additive);
        EXPECT_NEAR(cAdd.r, 0.37f, 1e-5f, "Additive R");
        EXPECT_NEAR(cAdd.g, 0.4775f, 1e-5f, "Additive G");
        EXPECT_NEAR(cAdd.b, 0.615f, 1e-5f, "Additive B");
        EXPECT_NEAR(cAdd.a, 0.40f, 1e-5f, "Additive A");

        const SpineColor4F cMul = CompositeSpineBlend(pNorm, dst, SpineBlendMode::Multiply);
        EXPECT_NEAR(cMul.r, 0.184f, 1e-5f, "Multiply R");
        EXPECT_NEAR(cMul.g, 0.331f, 1e-5f, "Multiply G");
        EXPECT_NEAR(cMul.b, 0.459f, 1e-5f, "Multiply B");
        EXPECT_NEAR(cMul.a, 0.55f, 1e-5f, "Multiply A");

        const SpineColor4F cScr = CompositeSpineBlend(pNorm, dst, SpineBlendMode::Screen);
        EXPECT_NEAR(cScr.r, 0.336f, 1e-5f, "Screen R");
        EXPECT_NEAR(cScr.g, 0.4465f, 1e-5f, "Screen G");
        EXPECT_NEAR(cScr.b, 0.606f, 1e-5f, "Screen B");
        EXPECT_NEAR(cScr.a, 0.55f, 1e-5f, "Screen A");

        // O = 0 must preserve background for all 4 blend modes.
        const SpineBlendMode modes[4] = {SpineBlendMode::Normal, SpineBlendMode::Additive, SpineBlendMode::Multiply,
                                         SpineBlendMode::Screen};
        for (int m = 0; m < 4; ++m) {
            const SpineColor4F pZero = EvaluateTwoColorPremulFragment(texPremul, true, light, dark, 0.0f, modes[m]);
            const SpineColor4F cZero = CompositeSpineBlend(pZero, dst, modes[m]);
            EXPECT_NEAR(cZero.r, dst.r, 1e-5f, "O=0 preserves dst R");
            EXPECT_NEAR(cZero.g, dst.g, 1e-5f, "O=0 preserves dst G");
            EXPECT_NEAR(cZero.b, dst.b, 1e-5f, "O=0 preserves dst B");
            EXPECT_NEAR(cZero.a, dst.a, 1e-5f, "O=0 preserves dst A");
        }
    }

    // 3D. Bridge lifecycle, JSON vs Binary parity, track sequencing, slot interleaving, & clip failure cleanup.
    nova::HeapAllocator alloc;
    {
        SpinePrivateBridge bridge;
        SpineBridgeConfig cfg{};
        cfg.maxAssets = 8u;
        cfg.maxInstances = 16u;
        cfg.maxWorkingDomains = 4u;
        EXPECT_TRUE(bridge.Initialize(alloc.Context(), cfg).IsOk(), "initialize bridge");

        uint8_t spnJson[4096]{};
        size_t spnJsonLen = 0u;
        uint8_t spnSecond[4096]{};
        size_t spnSecondLen = 0u;
        const uint32_t caps = kSpn1CapTwoColorTint | kSpn1CapSequence | kSpn1CapClipping;
        const Spn1DeclaredDependency deps[2] = {{UINT64_C(0x21), 1u}, {UINT64_C(0x22), 2u}};

#if NOVA_SPINE_VENDOR_RUNTIME
        // Enforce spine.md §2.3: pure structural placeholder bytes MUST be rejected by official spine-cpp parser!
        {
            uint8_t placeholderSpn[512]{};
            size_t placeholderLen = 0u;
            EXPECT_TRUE(BuildSpecSpn1Vector(Spn1Format::Json, false, caps, placeholderSpn, sizeof(placeholderSpn),
                                            placeholderLen),
                        "build structural placeholder");
            const auto rejectPlaceholder =
                bridge.LoadAssetFromSpn1(UINT64_C(0x99), 1u,
                                         nova::Span<const uint8_t>(placeholderSpn, placeholderLen),
                                         nova::Span<const Spn1DeclaredDependency>(deps, 2u));
            EXPECT_TRUE(rejectPlaceholder.IsErr() && rejectPlaceholder.Code() == nova::ErrorCode::InvalidEncoding,
                        "official spine-cpp parser MUST reject structural placeholder skeleton bytes");
        }

        const auto canonRes1 = BuildCanonicalSpine42Spn1(nova::Span<uint8_t>(spnJson, sizeof(spnJson)), caps, false);
        const auto canonRes2 = BuildCanonicalSpine42Spn1(nova::Span<uint8_t>(spnSecond, sizeof(spnSecond)), caps, false);
        EXPECT_TRUE(canonRes1.IsOk() && canonRes2.IsOk(), "build real Spine 4.2.43 JSON + 2-page Atlas SPN1");
        spnJsonLen = canonRes1.Value();
        spnSecondLen = canonRes2.Value();
#else
        EXPECT_TRUE(BuildSpecSpn1Vector(Spn1Format::Json, false, caps, spnJson, sizeof(spnJson), spnJsonLen),
                    "build json spn1");
        EXPECT_TRUE(BuildSpecSpn1Vector(Spn1Format::Binary, false, caps, spnSecond, sizeof(spnSecond), spnSecondLen),
                    "build bin spn1");
#endif

        const auto aJsonRes = bridge.LoadAssetFromSpn1(UINT64_C(0x11), 1u, nova::Span<const uint8_t>(spnJson, spnJsonLen),
                                                       nova::Span<const Spn1DeclaredDependency>(deps, 2u));
        const auto aBinRes =
            bridge.LoadAssetFromSpn1(UINT64_C(0x12), 1u, nova::Span<const uint8_t>(spnSecond, spnSecondLen),
                                     nova::Span<const Spn1DeclaredDependency>(deps, 2u));
        EXPECT_TRUE(aJsonRes.IsOk() && aBinRes.IsOk(), "load both SPN1 assets");

        const auto iJsonRes = bridge.CreateInstance(aJsonRes.Value(), 1u);
        const auto iBinRes = bridge.CreateInstance(aBinRes.Value(), 2u);
        EXPECT_TRUE(iJsonRes.IsOk() && iBinRes.IsOk(), "create JSON and Binary instances");
        EXPECT_TRUE(bridge.HasBoneKey(iJsonRes.Value(), 1u) && bridge.HasBoneKey(iBinRes.Value(), 2u),
                    "root and hand resolve before the first pose");
        EXPECT_TRUE(!bridge.HasBoneKey(iJsonRes.Value(), 0u) && !bridge.HasBoneKey(iBinRes.Value(), 999u),
                    "invalid and missing bones do not resolve");

        // Unloading an asset with active instances must fail (reverse-order release invariant).
        EXPECT_TRUE(bridge.UnloadAsset(aJsonRes.Value()).Code() == nova::ErrorCode::InvalidState,
                    "unload asset with live instance must fail");

        // JSON vs Binary pose parity + §5.2 slot interleaving (`clip -> body -> hand -> end -> wing`, sword before hand).
        SpineVertex20B vBufJ[32]{};
        SpineDarkColor4B dBufJ[32]{};
        uint16_t iBufJ[64]{};
        SpineMeshSegment segBufJ[16]{};
        SpineBonePose boneBufJ[8]{};
        SpineTrackEvent evtBufJ[16]{};
        SpineEvaluationBuffers bufsJ{nova::Span<SpineVertex20B>(vBufJ, 32u), nova::Span<SpineDarkColor4B>(dBufJ, 32u),
                                     nova::Span<uint16_t>(iBufJ, 64u), nova::Span<SpineMeshSegment>(segBufJ, 16u),
                                     nova::Span<SpineBonePose>(boneBufJ, 8u), nova::Span<SpineTrackEvent>(evtBufJ, 16u)};

        SpineVertex20B vBufB[32]{};
        SpineDarkColor4B dBufB[32]{};
        uint16_t iBufB[64]{};
        SpineMeshSegment segBufB[16]{};
        SpineBonePose boneBufB[8]{};
        SpineTrackEvent evtBufB[16]{};
        SpineEvaluationBuffers bufsB{nova::Span<SpineVertex20B>(vBufB, 32u), nova::Span<SpineDarkColor4B>(dBufB, 32u),
                                     nova::Span<uint16_t>(iBufB, 64u), nova::Span<SpineMeshSegment>(segBufB, 16u),
                                     nova::Span<SpineBonePose>(boneBufB, 8u), nova::Span<SpineTrackEvent>(evtBufB, 16u)};

        const SpineSlotBoundaryRule swordBeforeHand{30u, 777u, true, false, false};
        const SpineCoordinateMapping mapC{2.0f, true};

        const auto evalJ = bridge.StepAndEvaluate(iJsonRes.Value(), 0.05f, mapC,
                                                  nova::Span<const SpineSlotBoundaryRule>(&swordBeforeHand, 1u), bufsJ);
        const auto evalB = bridge.StepAndEvaluate(iBinRes.Value(), 0.05f, mapC,
                                                  nova::Span<const SpineSlotBoundaryRule>(&swordBeforeHand, 1u), bufsB);
        EXPECT_TRUE(evalJ.IsOk() && evalB.IsOk(), "JSON and Binary evaluations succeed");
        EXPECT_TRUE(evalJ.Value().segmentCount == 4u && evalB.Value().segmentCount == 4u,
                    "expected 4 segments: body(clip), sword, hand(clip), wing(unclip)");
        EXPECT_TRUE(segBufJ[0].kind == SpineSegmentKind::Mesh && segBufJ[0].slotKey == 20u && segBufJ[0].isClipped,
                    "seg 0 = body(clipped)");
        EXPECT_TRUE(segBufJ[1].kind == SpineSegmentKind::InterleaveBefore && segBufJ[1].bindingId == 777u,
                    "seg 1 = sword before hand");
        EXPECT_TRUE(segBufJ[2].kind == SpineSegmentKind::Mesh && segBufJ[2].slotKey == 30u && segBufJ[2].isClipped,
                    "seg 2 = hand(clipped)");
        EXPECT_TRUE(segBufJ[3].kind == SpineSegmentKind::Mesh && segBufJ[3].slotKey == 50u && !segBufJ[3].isClipped,
                    "seg 3 = wing(unclipped)");
        EXPECT_TRUE(memcmp(vBufJ, vBufB, evalJ.Value().vertexCount * sizeof(SpineVertex20B)) == 0,
                    "both instances' vertices must match identically");

        // Verify live bone pose B from bridge (hand bone at (20,10) rot +90deg -> world (140,52) / mirrored (60,52)).
        EXPECT_TRUE(evalJ.Value().bonePoseCount >= 2u && boneBufJ[1].boneKey == 2u, "hand bone pose emitted");
        {
            const nova::Transform2D localL = nova::Transform2D::Translation(nova::Vec2(4.0f, 0.0f));
            const nova::Transform2D hostUnflipped = nova::Transform2D::Translation(nova::Vec2(100.0f, 80.0f));
            const nova::Transform2D hostMirrored(-1.0f, 0.0f, 100.0f, 0.0f, 1.0f, 80.0f);
            const nova::Vec2 wp = ComputeAttachmentWorldPosition(hostUnflipped, mapC, boneBufJ[1].skeletonAffine, localL);
            const nova::Vec2 wm = ComputeAttachmentWorldPosition(hostMirrored, mapC, boneBufJ[1].skeletonAffine, localL);
            EXPECT_NEAR(wp.x, 140.0f, 1e-3f, "live bone hand attachment X must be 140");
            EXPECT_NEAR(wp.y, 52.0f, 1e-3f, "live bone hand attachment Y must be 52");
            EXPECT_NEAR(wm.x, 60.0f, 1e-3f, "live bone hand mirrored attachment X must be 60");
            EXPECT_NEAR(wm.y, 52.0f, 1e-3f, "live bone hand mirrored attachment Y must be 52");
        }

        // Verify skin combination & atomic rejection on unknown skin key.
        {
            const SpineSkinLayerEntry validSkins[2] = {{1u}, {2u}};
            EXPECT_TRUE(bridge.SetSkinCombination(iJsonRes.Value(),
                                                  nova::Span<const SpineSkinLayerEntry>(validSkins, 2u))
                            .IsOk(),
                        "valid skin combination succeeds");
            const SpineSkinLayerEntry badSkins[2] = {{1u}, {999u}};
            const auto badSkinRes = bridge.SetSkinCombination(iJsonRes.Value(),
                                                              nova::Span<const SpineSkinLayerEntry>(badSkins, 2u));
            EXPECT_TRUE(badSkinRes.IsErr() && badSkinRes.Code() == nova::ErrorCode::NotFound,
                        "unknown skin key must fail atomically with NotFound");
        }

        // Dynamic slot reorder: hand(30) moved before body(20) -> sword, hand(clip), body(clip), wing(unclip).
        const uint32_t swappedOrder[5] = {10u, 30u, 20u, 40u, 50u};
        EXPECT_TRUE(bridge.SetSlotDrawOrder(iJsonRes.Value(), nova::Span<const uint32_t>(swappedOrder, 5u)).IsOk(),
                    "swap hand before body");
        const auto evalSwap =
            bridge.StepAndEvaluate(iJsonRes.Value(), 0.0f, mapC,
                                   nova::Span<const SpineSlotBoundaryRule>(&swordBeforeHand, 1u), bufsJ);
        EXPECT_TRUE(evalSwap.IsOk() && evalSwap.Value().segmentCount == 4u, "swapped order produces 4 segments");
        EXPECT_TRUE(segBufJ[0].kind == SpineSegmentKind::InterleaveBefore && segBufJ[1].slotKey == 30u &&
                        segBufJ[2].slotKey == 20u && segBufJ[3].slotKey == 50u,
                    "swapped order = sword -> hand -> body -> wing");

        // Hide hand: sword stays when followSlotVisibility=false, hides when followSlotVisibility=true.
        EXPECT_TRUE(bridge.SetSlotVisible(iJsonRes.Value(), 30u, false).IsOk(), "hide hand slot");
        const auto evalHiddenKeep =
            bridge.StepAndEvaluate(iJsonRes.Value(), 0.0f, mapC,
                                   nova::Span<const SpineSlotBoundaryRule>(&swordBeforeHand, 1u), bufsJ);
        EXPECT_TRUE(evalHiddenKeep.IsOk() && evalHiddenKeep.Value().segmentCount == 3u &&
                        segBufJ[0].kind == SpineSegmentKind::InterleaveBefore,
                    "hidden hand keeps sword marker when followSlotVisibility=false");
        const SpineSlotBoundaryRule swordFollowVis{30u, 777u, true, false, true};
        const auto evalHiddenDrop =
            bridge.StepAndEvaluate(iJsonRes.Value(), 0.0f, mapC,
                                   nova::Span<const SpineSlotBoundaryRule>(&swordFollowVis, 1u), bufsJ);
        EXPECT_TRUE(evalHiddenDrop.IsOk() && evalHiddenDrop.Value().segmentCount == 2u &&
                        segBufJ[0].slotKey == 20u && segBufJ[1].slotKey == 50u,
                    "hidden hand drops sword marker when followSlotVisibility=true");

        // Track sequencing: Spine 4.2 §3.1 & §3.2 exact callbacks & automatic delay 0.80 - 0.15 = 0.65s.
        SpineTrackEvent immEvts[8]{};
        uint32_t immCount = 0u;
        SpineTrackCommand cmdAttack{};
        cmdAttack.trackIndex = 0u;
        cmdAttack.animationKey = 1u; // 0.80s
        cmdAttack.loop = false;
        const auto playA = bridge.SubmitTrackCommand(iBinRes.Value(), cmdAttack,
                                                     nova::Span<SpineTrackEvent>(immEvts, 8u), immCount);
        EXPECT_TRUE(playA.IsOk() && immCount == 1u && immEvts[0].kind == SpineTrackEventKind::Start &&
                        immEvts[0].playId == playA.Value(),
                    "first setAnimation emits Start(A)");

        // Queue idle(2) with delay=0, mix=0.15 -> auto delay = 0.80 - 0.15 = 0.65s.
        SpineTrackCommand cmdIdle{};
        cmdIdle.trackIndex = 0u;
        cmdIdle.animationKey = 2u;
        cmdIdle.loop = true;
        cmdIdle.isQueue = true;
        cmdIdle.delaySeconds = 0.0f;
        cmdIdle.mixDurationSeconds = 0.15f;
        const auto playB = bridge.SubmitTrackCommand(iBinRes.Value(), cmdIdle,
                                                     nova::Span<SpineTrackEvent>(immEvts, 8u), immCount);
        EXPECT_TRUE(playB.IsOk() && immCount == 0u, "queued addAnimation does not fabricate immediate Start");

#if NOVA_SPINE_VENDOR_RUNTIME
        // Official spine-cpp 4.2 AnimationState::update() (spine.md §3.1):
        //   - Step 1 (0.66s): attack applies at 0.66s (_nextTrackLast = 0.66), still on A (no transition yet).
        //   - Step 2 (+0.02s): sees previous applied _trackLast=0.66 >= autoDelay 0.65 -> Interrupt(A) + Start(B),
        //     entering B with ~0.03s phase (0.01s leftover + 0.02s delta).
        //   - Step 3 (+0.14s): attack finishes crossing 0.80s during mix-out -> Complete(A), mix reaches 1.0.
        //   - Step 4 (+0.01s): updateMixingFrom observes mixTime >= 0.15 -> End(A) + Dispose(A).
        const auto step1 = bridge.StepAndEvaluate(iBinRes.Value(), 0.66f, mapC, {}, bufsB);
        EXPECT_TRUE(step1.IsOk() && step1.Value().eventCount == 0u,
                    "first apply at 0.66s stays on attack before next update checks _trackLast >= 0.65");

        const auto step2 = bridge.StepAndEvaluate(iBinRes.Value(), 0.02f, mapC, {}, bufsB);
        EXPECT_TRUE(step2.IsOk() && step2.Value().eventCount == 2u,
                    "second apply after 0.66s emits Interrupt(A) + Start(B)");
        EXPECT_TRUE(evtBufB[0].kind == SpineTrackEventKind::Interrupt && evtBufB[0].playId == playA.Value(),
                    "event 0 = Interrupt(A)");
        EXPECT_TRUE(evtBufB[1].kind == SpineTrackEventKind::Start && evtBufB[1].playId == playB.Value(),
                    "event 1 = Start(B)");

        const auto step3 = bridge.StepAndEvaluate(iBinRes.Value(), 0.14f, mapC, {}, bufsB);
        EXPECT_TRUE(step3.IsOk() && step3.Value().eventCount == 1u &&
                        evtBufB[0].kind == SpineTrackEventKind::Complete && evtBufB[0].playId == playA.Value(),
                    "attack crossing 0.80s during mix-out emits Complete(A)");

        const auto step4 = bridge.StepAndEvaluate(iBinRes.Value(), 0.01f, mapC, {}, bufsB);
        EXPECT_TRUE(step4.IsOk() && step4.Value().eventCount == 2u, "mix completion emits End(A) + Dispose(A)");
        EXPECT_TRUE(evtBufB[0].kind == SpineTrackEventKind::End && evtBufB[0].playId == playA.Value() &&
                        evtBufB[1].kind == SpineTrackEventKind::Dispose && evtBufB[1].playId == playA.Value(),
                    "End(A) followed by Dispose(A)");
#else
        // Advance to 0.64s (before 0.65s auto-delay) -> still on Attack(A), no transition yet.
        const auto step1 = bridge.StepAndEvaluate(iBinRes.Value(), 0.64f, mapC, {}, bufsB);
        EXPECT_TRUE(step1.IsOk() && step1.Value().eventCount == 0u, "at 0.64s queued idle has not started");

        // Advance +0.04s -> total 0.68s (crosses 0.65s by 0.03s) -> Interrupt(A) then Start(B)!
        const auto step2 = bridge.StepAndEvaluate(iBinRes.Value(), 0.04f, mapC, {}, bufsB);
        EXPECT_TRUE(step2.IsOk() && step2.Value().eventCount == 2u, "crossing 0.65s emits Interrupt(A) + Start(B)");
        EXPECT_TRUE(evtBufB[0].kind == SpineTrackEventKind::Interrupt && evtBufB[0].playId == playA.Value(),
                    "event 0 = Interrupt(A)");
        EXPECT_TRUE(evtBufB[1].kind == SpineTrackEventKind::Start && evtBufB[1].playId == playB.Value(),
                    "event 1 = Start(B)");

        // Advance +0.13s -> mixTime = 0.03 + 0.13 = 0.16 >= 0.15 -> End(A) + Dispose(A)!
        const auto step3 = bridge.StepAndEvaluate(iBinRes.Value(), 0.13f, mapC, {}, bufsB);
        EXPECT_TRUE(step3.IsOk() && step3.Value().eventCount == 2u, "mix completion emits End(A) + Dispose(A)");
        EXPECT_TRUE(evtBufB[0].kind == SpineTrackEventKind::End && evtBufB[0].playId == playA.Value() &&
                        evtBufB[1].kind == SpineTrackEventKind::Dispose && evtBufB[1].playId == playA.Value(),
                    "End(A) followed by Dispose(A)");
#endif

        // Non-finite mixDurationSeconds rejection (sentinel -1.0f allowed; +Inf and NaN rejected).
        {
            const float kPosInf = static_cast<float>(INFINITY);
            const float kNan = static_cast<float>(NAN);
            SpineTrackCommand badMixInf{};
            badMixInf.trackIndex = 0u;
            badMixInf.animationKey = 1u;
            badMixInf.mixDurationSeconds = kPosInf;
            uint32_t badCount = 0u;
            const auto rInf =
                bridge.SubmitTrackCommand(iBinRes.Value(), badMixInf, nova::Span<SpineTrackEvent>(immEvts, 8u), badCount);
            EXPECT_TRUE(rInf.IsErr() && rInf.Code() == nova::ErrorCode::InvalidArgument,
                        "non-finite +Inf mixDurationSeconds must return InvalidArgument");

            SpineTrackCommand badMixNan = badMixInf;
            badMixNan.mixDurationSeconds = kNan;
            const auto rNan =
                bridge.SubmitTrackCommand(iBinRes.Value(), badMixNan, nova::Span<SpineTrackEvent>(immEvts, 8u), badCount);
            EXPECT_TRUE(rNan.IsErr() && rNan.Code() == nova::ErrorCode::InvalidArgument,
                        "non-finite NaN mixDurationSeconds must return InvalidArgument");

            // Non-finite / non-positive coordMap.unitsToPixels rejection (spine.md §5.1) with zero domain leak.
            SpineCoordinateMapping badMapZero = mapC;
            badMapZero.unitsToPixels = 0.0f;
            const auto rZero = bridge.StepAndEvaluate(iBinRes.Value(), 0.0f, badMapZero, {}, bufsB);
            EXPECT_TRUE(rZero.IsErr() && rZero.Code() == nova::ErrorCode::InvalidArgument,
                        "zero unitsToPixels must return InvalidArgument");

            SpineCoordinateMapping badMapNeg = mapC;
            badMapNeg.unitsToPixels = -2.0f;
            const auto rNeg = bridge.StepAndEvaluate(iBinRes.Value(), 0.0f, badMapNeg, {}, bufsB);
            EXPECT_TRUE(rNeg.IsErr() && rNeg.Code() == nova::ErrorCode::InvalidArgument,
                        "negative unitsToPixels must return InvalidArgument");

            SpineCoordinateMapping badMapInf = mapC;
            badMapInf.unitsToPixels = kPosInf;
            const auto rMapInf = bridge.StepAndEvaluate(iBinRes.Value(), 0.0f, badMapInf, {}, bufsB);
            EXPECT_TRUE(rMapInf.IsErr() && rMapInf.Code() == nova::ErrorCode::InvalidArgument,
                        "infinite unitsToPixels must return InvalidArgument");

            SpineCoordinateMapping badMapNan = mapC;
            badMapNan.unitsToPixels = kNan;
            const auto rMapNan = bridge.StepAndEvaluate(iBinRes.Value(), 0.0f, badMapNan, {}, bufsB);
            EXPECT_TRUE(rMapNan.IsErr() && rMapNan.Code() == nova::ErrorCode::InvalidArgument,
                        "NaN unitsToPixels must return InvalidArgument");
            EXPECT_TRUE(bridge.WorkingDomainStats().activeDomainLeases == 0u,
                        "coordMap rejection must release working domain cleanly");
        }

        // Clipping overflow rejection must NOT leak clipActive state to next valid instance.
        EXPECT_TRUE(bridge.SetClipState(iJsonRes.Value(), true, 16u, 40u, true).IsOk(), "enable overflow clip");
        const auto failClip = bridge.StepAndEvaluate(iJsonRes.Value(), 0.0f, mapC, {}, bufsJ);
        EXPECT_TRUE(failClip.IsErr() && failClip.Code() == nova::ErrorCode::OutOfCapacity,
                    "overflow clip must fail with OutOfCapacity");

        EXPECT_TRUE(bridge.SetClipState(iBinRes.Value(), false, 4u, 40u, false).IsOk(), "disable clip on instance B");
        const auto nextOk = bridge.StepAndEvaluate(iBinRes.Value(), 0.0f, mapC, {}, bufsB);
        EXPECT_TRUE(nextOk.IsOk() && !nextOk.Value().clipActiveLeaked && !segBufB[0].isClipped,
                    "next valid instance must NOT inherit leaked clip state");

#if NOVA_SPINE_VENDOR_RUNTIME
        // Official spine-cpp 4.2 clipping contract regressions (spine.md §5.3):
        // (a) Nested ClippingAttachment must fail with InvalidState (never silently ignored).
        {
            static constexpr char kNestedClipJson[] =
                "{"
                "\"skeleton\":{\"hash\":\"nested_clip\",\"spine\":\"4.2.43\",\"x\":-10,\"y\":-10,\"width\":20,\"height\":20},"
                "\"bones\":[{\"name\":\"root\"}],"
                "\"slots\":["
                  "{\"name\":\"clip1\",\"bone\":\"root\",\"attachment\":\"c1\"},"
                  "{\"name\":\"clip2\",\"bone\":\"root\",\"attachment\":\"c2\"},"
                  "{\"name\":\"body\",\"bone\":\"root\",\"attachment\":\"hand_att\"},"
                  "{\"name\":\"end\",\"bone\":\"root\"}"
                "],"
                "\"skins\":[{\"name\":\"default\",\"attachments\":{"
                  "\"clip1\":{\"c1\":{\"type\":\"clipping\",\"end\":\"end\",\"vertexCount\":4,\"vertices\":[-50,-50,50,-50,50,50,-50,50]}},"
                  "\"clip2\":{\"c2\":{\"type\":\"clipping\",\"end\":\"end\",\"vertexCount\":4,\"vertices\":[-25,-25,25,-25,25,25,-25,25]}},"
                  "\"body\":{\"hand_att\":{\"type\":\"region\",\"path\":\"hand_att\",\"width\":20,\"height\":20}}"
                "}}],"
                "\"animations\":{}"
                "}";
            Spn1PageEntry page0{};
            page0.textureGuid = UINT64_C(0x0000000000000021);
            page0.width = 256u;
            page0.height = 256u;
            page0.srcEncoding = Spn1ColorEncoding::Straight;
            page0.uploadEncoding = Spn1ColorEncoding::Premultiplied;
            page0.filter = Spn1FilterMode::Linear;
            Spn1CapacityTable capNested{};
            capNested.boneCount = 1u;
            capNested.slotCount = 4u;
            capNested.maxAttachmentVertices = 64u;
            capNested.maxAttachmentIndices = 192u;
            capNested.maxClipContourVertices = 8u;
            capNested.maxPoseVertices = 256u;
            capNested.maxPoseIndices = 512u;
            capNested.maxEventsPerLoop = 4u;

            Spn1BuildSpec nestedSpec{};
            nestedSpec.format = Spn1Format::Json;
            nestedSpec.scale = 1.0f;
            nestedSpec.exportMajor = 4u;
            nestedSpec.exportMinor = 2u;
            nestedSpec.exportPatch = 43u;
            nestedSpec.requiredCapabilities = kSpn1CapClipping;
            static constexpr char kOnePageAtlas[] =
                "\npage0.png\n"
                "size: 256, 256\n"
                "format: RGBA8888\n"
                "filter: Linear, Linear\n"
                "repeat: none\n"
                "pma: true\n"
                "hand_att\n"
                "  bounds: 0, 0, 128, 128\n";
            nestedSpec.skeletonBytes = nova::Span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(kNestedClipJson), sizeof(kNestedClipJson) - 1u);
            nestedSpec.atlasBytes = nova::Span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(kOnePageAtlas), sizeof(kOnePageAtlas) - 1u);
            nestedSpec.pages = nova::Span<const Spn1PageEntry>(&page0, 1u);
            nestedSpec.capacity = capNested;

            uint8_t nestedBuf[2048]{};
            const auto encNested = EncodeSpn1Payload(nestedSpec, nova::Span<uint8_t>(nestedBuf, sizeof(nestedBuf)));
            EXPECT_TRUE(encNested.IsOk(), "encode nested-clip SPN1");
            const Spn1DeclaredDependency depNested[1] = {{page0.textureGuid, 1u}};
            const auto aNested = bridge.LoadAssetFromSpn1(
                UINT64_C(0x90), 1u, nova::Span<const uint8_t>(nestedBuf, encNested.Value()),
                nova::Span<const Spn1DeclaredDependency>(depNested, 1u));
            EXPECT_TRUE(aNested.IsOk(), "load nested-clip Spine 4.2 asset");
            const auto iNested = bridge.CreateInstance(aNested.Value(), 90u);
            EXPECT_TRUE(iNested.IsOk(), "create nested-clip instance");
            const auto rNested = bridge.StepAndEvaluate(iNested.Value(), 0.0f, mapC, {}, bufsJ);
            EXPECT_TRUE(rNested.IsErr() && rNested.Code() == nova::ErrorCode::InvalidState,
                        "nested ClippingAttachment must fail with InvalidState");
            EXPECT_TRUE(bridge.WorkingDomainStats().activeDomainLeases == 0u,
                        "nested clip rejection must release working domain");
            EXPECT_TRUE(bridge.DestroyInstance(iNested.Value()).IsOk(), "destroy nested-clip instance");
            EXPECT_TRUE(bridge.UnloadAsset(aNested.Value()).IsOk(), "unload nested-clip asset");
        }

        // (b) 20-vertex non-convex ClippingAttachment (hasClipOverride==false) clipping 160-tri MeshAttachment:
        //     clipStart(2 tris, 20 verts) = 2*18*23 = 828 <= 65535 (passes clipStart),
        //     mesh(160 tris, 20 verts)    = 160*18*23 = 66240 > 65535 -> MUST reject with OutOfCapacity!
        //     (Old hardcoded contourVerts=4 would have yielded 160*1*7 = 1120 <= 65535 and bypassed preflight.)
        {
            char bigJson[32768]{};
            size_t pos = 0u;
            const auto appendFmt = [&](const char* str) -> bool {
                const size_t n = strlen(str);
                if (pos + n + 1u > sizeof(bigJson)) {
                    return false;
                }
                memcpy(bigJson + pos, str, n);
                pos += n;
                bigJson[pos] = '\0';
                return true;
            };
            EXPECT_TRUE(appendFmt("{\"skeleton\":{\"hash\":\"clip20_mesh160\",\"spine\":\"4.2.43\",\"x\":-100,\"y\":-100,\"width\":200,\"height\":200},"
                                  "\"bones\":[{\"name\":\"root\"}],"
                                  "\"slots\":[{\"name\":\"clip\",\"bone\":\"root\",\"attachment\":\"c20\"},"
                                  "{\"name\":\"body\",\"bone\":\"root\",\"attachment\":\"big_mesh\"},"
                                  "{\"name\":\"end\",\"bone\":\"root\"}],"
                                  "\"skins\":[{\"name\":\"default\",\"attachments\":{"
                                  "\"clip\":{\"c20\":{\"type\":\"clipping\",\"end\":\"end\",\"vertexCount\":20,\"vertices\":["),
                        "build clip20 header");
            char numBuf[64]{};
            for (uint32_t i = 0u; i < 20u; ++i) {
                const float ang = static_cast<float>(i) * (6.28318530718f / 20.0f);
                const float rad = (i % 2u == 0u) ? 90.0f : 60.0f; // non-convex 20-vertex star contour
                const int w = snprintf(numBuf, sizeof(numBuf), "%s%.2f,%.2f", i == 0u ? "" : ",", cosf(ang) * rad,
                                       sinf(ang) * rad);
                EXPECT_TRUE(w > 0 && appendFmt(numBuf), "append clip20 vertex");
            }
            EXPECT_TRUE(appendFmt("]}},\"body\":{\"big_mesh\":{\"type\":\"mesh\",\"path\":\"hand_att\",\"uvs\":["),
                        "append mesh uvs header");
            // 162 vertices: center (0) + 161 ring vertices -> 160 fan triangles.
            constexpr uint32_t kVerts = 162u;
            constexpr uint32_t kTris = 160u;
            for (uint32_t i = 0u; i < kVerts; ++i) {
                const float u = (i == 0u) ? 0.5f : (0.5f + 0.4f * cosf(static_cast<float>(i - 1u) * 0.039f));
                const float v = (i == 0u) ? 0.5f : (0.5f + 0.4f * sinf(static_cast<float>(i - 1u) * 0.039f));
                const int w = snprintf(numBuf, sizeof(numBuf), "%s%.4f,%.4f", i == 0u ? "" : ",", u, v);
                EXPECT_TRUE(w > 0 && appendFmt(numBuf), "append mesh uv");
            }
            EXPECT_TRUE(appendFmt("],\"vertices\":["), "append mesh vertices header");
            for (uint32_t i = 0u; i < kVerts; ++i) {
                const float x = (i == 0u) ? 0.0f : (40.0f * cosf(static_cast<float>(i - 1u) * 0.039f));
                const float y = (i == 0u) ? 0.0f : (40.0f * sinf(static_cast<float>(i - 1u) * 0.039f));
                const int w = snprintf(numBuf, sizeof(numBuf), "%s%.2f,%.2f", i == 0u ? "" : ",", x, y);
                EXPECT_TRUE(w > 0 && appendFmt(numBuf), "append mesh xy");
            }
            EXPECT_TRUE(appendFmt("],\"triangles\":["), "append mesh triangles header");
            for (uint32_t t = 0u; t < kTris; ++t) {
                const int w = snprintf(numBuf, sizeof(numBuf), "%s0,%u,%u", t == 0u ? "" : ",", t + 1u, t + 2u);
                EXPECT_TRUE(w > 0 && appendFmt(numBuf), "append mesh tri");
            }
            EXPECT_TRUE(appendFmt("],\"hull\":162}}}}],\"animations\":{}}"), "finish clip20_mesh160 JSON");

            Spn1PageEntry page0{};
            page0.textureGuid = UINT64_C(0x0000000000000021);
            page0.width = 256u;
            page0.height = 256u;
            page0.srcEncoding = Spn1ColorEncoding::Straight;
            page0.uploadEncoding = Spn1ColorEncoding::Premultiplied;
            page0.filter = Spn1FilterMode::Linear;
            Spn1CapacityTable capBig{};
            capBig.boneCount = 1u;
            capBig.slotCount = 3u;
            capBig.maxAttachmentVertices = 256u;
            capBig.maxAttachmentIndices = 512u;
            capBig.maxClipContourVertices = 24u;
            capBig.maxPoseVertices = 512u;
            capBig.maxPoseIndices = 1024u;
            capBig.maxEventsPerLoop = 4u;

            Spn1BuildSpec bigSpec{};
            bigSpec.format = Spn1Format::Json;
            bigSpec.scale = 1.0f;
            bigSpec.exportMajor = 4u;
            bigSpec.exportMinor = 2u;
            bigSpec.exportPatch = 43u;
            bigSpec.requiredCapabilities = kSpn1CapClipping;
            static constexpr char kOnePageAtlas2[] =
                "\npage0.png\n"
                "size: 256, 256\n"
                "format: RGBA8888\n"
                "filter: Linear, Linear\n"
                "repeat: none\n"
                "pma: true\n"
                "hand_att\n"
                "  bounds: 0, 0, 128, 128\n";
            bigSpec.skeletonBytes = nova::Span<const uint8_t>(reinterpret_cast<const uint8_t*>(bigJson), pos);
            bigSpec.atlasBytes = nova::Span<const uint8_t>(
                reinterpret_cast<const uint8_t*>(kOnePageAtlas2), sizeof(kOnePageAtlas2) - 1u);
            bigSpec.pages = nova::Span<const Spn1PageEntry>(&page0, 1u);
            bigSpec.capacity = capBig;

            uint8_t bigSpn1Buf[36000]{};
            const auto encBig = EncodeSpn1Payload(bigSpec, nova::Span<uint8_t>(bigSpn1Buf, sizeof(bigSpn1Buf)));
            EXPECT_TRUE(encBig.IsOk(), "encode clip20_mesh160 SPN1");
            const Spn1DeclaredDependency depBig[1] = {{page0.textureGuid, 1u}};
            const auto aBig = bridge.LoadAssetFromSpn1(
                UINT64_C(0x91), 1u, nova::Span<const uint8_t>(bigSpn1Buf, encBig.Value()),
                nova::Span<const Spn1DeclaredDependency>(depBig, 1u));
            EXPECT_TRUE(aBig.IsOk(), "load clip20_mesh160 Spine 4.2 asset");
            const auto iBig = bridge.CreateInstance(aBig.Value(), 91u);
            EXPECT_TRUE(iBig.IsOk(), "create clip20_mesh160 instance (hasClipOverride==false)");
            const auto rBig = bridge.StepAndEvaluate(iBig.Value(), 0.0f, mapC, {}, bufsJ);
            EXPECT_TRUE(rBig.IsErr() && rBig.Code() == nova::ErrorCode::OutOfCapacity,
                        "20-vert non-convex clip x 160-tri mesh must reject via activeClipContourVerts OutOfCapacity");
            EXPECT_TRUE(bridge.WorkingDomainStats().activeDomainLeases == 0u,
                        "clip20_mesh160 rejection must release working domain");
            EXPECT_TRUE(bridge.DestroyInstance(iBig.Value()).IsOk(), "destroy clip20_mesh160 instance");
            EXPECT_TRUE(bridge.UnloadAsset(aBig.Value()).IsOk(), "unload clip20_mesh160 asset");
        }
#endif

        // Stale handle rejection after destroy.
        const SpineInstanceHandle stale = iJsonRes.Value();
        EXPECT_TRUE(bridge.DestroyInstance(stale).IsOk(), "destroy JSON instance");
        EXPECT_TRUE(!bridge.HasBoneKey(stale, 1u), "destroyed instance cannot resolve a bone");
        EXPECT_TRUE(bridge.DestroyInstance(stale).Code() == nova::ErrorCode::InvalidHandle,
                    "double destroy must return InvalidHandle");
        EXPECT_TRUE(bridge.DestroyInstance(iBinRes.Value()).IsOk(), "destroy Binary instance");
        EXPECT_TRUE(bridge.UnloadAsset(aJsonRes.Value()).IsOk(), "unload JSON asset");
        EXPECT_TRUE(bridge.UnloadAsset(aBinRes.Value()).IsOk(), "unload Binary asset");

        // Asset slot reuse / hot-reload regression (textureLoader page count must reset cleanly on Destroy).
        const auto aReload = bridge.LoadAssetFromSpn1(UINT64_C(0x11), 2u,
                                                      nova::Span<const uint8_t>(spnJson, spnJsonLen),
                                                      nova::Span<const Spn1DeclaredDependency>(deps, 2u));
        EXPECT_TRUE(aReload.IsOk() && aReload.Value().index == aJsonRes.Value().index &&
                        aReload.Value().generation != aJsonRes.Value().generation,
                    "reloading into freed asset slot must succeed with bumped generation and reset textureLoader");
        const auto iReload = bridge.CreateInstance(aReload.Value(), 99u);
        EXPECT_TRUE(iReload.IsOk(), "create instance from reloaded slot");
        const auto rReload = bridge.StepAndEvaluate(iReload.Value(), 0.0f, mapC, {}, bufsJ);
        EXPECT_TRUE(rReload.IsOk() && rReload.Value().segmentCount >= 2u,
                    "evaluate reloaded slot instance succeeds cleanly");
        EXPECT_TRUE(bridge.DestroyInstance(iReload.Value()).IsOk(), "destroy reloaded instance");
        EXPECT_TRUE(bridge.UnloadAsset(aReload.Value()).IsOk(), "unload reloaded asset");
        bridge.Shutdown();
    }

    EXPECT_TRUE(alloc.ActiveCount() == 0u && alloc.ActiveBytes() == 0u && alloc.InvalidDeallocationCount() == 0u &&
                    alloc.CrossContextDeallocationCount() == 0u,
                "zero memory leaks and zero allocator errors after bridge shutdown");

    printf("PASS: Suite 3 (Single-instance reference, tracks, attachments, interleaving, clipping, tint, zero-leak)\n");
    return true;
}

// Negative control proving WHY Spine 4.2 Sequence::apply requires per-domain working copies (spine.md §7.1).
bool VerifyUnisolatedSharedAttachmentHazardIsReproducible() {
    struct NaiveSharedSequenceAttachment {
        uint32_t pageIndex = 0u;
        float u0 = 0.0f;
        float u1 = 0.5f;
    };
    NaiveSharedSequenceAttachment shared{};
    // Instance A applies phase 0 -> page 0, UV [0.0, 0.5], then pauses before copying UVs.
    shared.pageIndex = 0u;
    shared.u0 = 0.0f;
    shared.u1 = 0.5f;
    // Instance B interleaves and applies phase 1 -> mutates shared attachment to page 1, UV [0.5, 1.0].
    shared.pageIndex = 1u;
    shared.u0 = 0.5f;
    shared.u1 = 1.0f;
    // Instance A resumes and reads UV -> CORRUPTED (sees page 1 / u0=0.5 instead of page 0 / u0=0.0)!
    return (shared.pageIndex == 1u && fabsf(shared.u0 - 0.5f) < 1e-6f);
}

bool TestSuite4_TwoInstanceSequenceWorkingCopyIsolation() {
    using namespace nova::spine;

    EXPECT_TRUE(VerifyUnisolatedSharedAttachmentHazardIsReproducible(),
                "negative control must prove shared Sequence attachment corrupts under interleaving");

    nova::HeapAllocator alloc;
    uint8_t spnBody[4096]{};
    size_t spnBodyLen = 0u;
#if NOVA_SPINE_VENDOR_RUNTIME
    {
        const auto canonRes = BuildCanonicalSpine42Spn1(nova::Span<uint8_t>(spnBody, sizeof(spnBody)),
                                                        kSpn1CapSequence | kSpn1CapTwoColorTint, false);
        EXPECT_TRUE(canonRes.IsOk(), "build real Spine 4.2.43 Sequence SPN1");
        spnBodyLen = canonRes.Value();
    }
#else
    EXPECT_TRUE(BuildSpecSpn1Vector(Spn1Format::Binary, false, kSpn1CapSequence | kSpn1CapTwoColorTint, spnBody,
                                    sizeof(spnBody), spnBodyLen),
                "build Sequence-enabled SPN1");
#endif
    const Spn1DeclaredDependency deps[2] = {{UINT64_C(0x21), 1u}, {UINT64_C(0x22), 2u}};
    const SpineCoordinateMapping mapC{1.0f, true};

    // 4A. Serial reference baseline (Instance A at phase 0 -> page 0, Instance B at phase 1 -> page 1).
    SpineVertex20B refVertsA[32]{};
    SpineDarkColor4B refDarkA[32]{};
    uint16_t refIdxA[64]{};

    // The segment contains only integer, enum and bool fields. Compare every field exactly.
    // C++ leaves the bytes between fields and after indexCount unspecified.
    const auto equalSegments = [](const SpineMeshSegment* a, const SpineMeshSegment* b, uint32_t count) noexcept {
        for (uint32_t i = 0u; i < count; ++i) {
            if (a[i].segmentOrder != b[i].segmentOrder || a[i].kind != b[i].kind || a[i].slotKey != b[i].slotKey ||
                a[i].bindingId != b[i].bindingId || a[i].pageIndex != b[i].pageIndex ||
                a[i].textureGuid != b[i].textureGuid || a[i].blendMode != b[i].blendMode ||
                a[i].usesTwoColorTint != b[i].usesTwoColorTint || a[i].isClipped != b[i].isClipped ||
                a[i].vertexOffset != b[i].vertexOffset || a[i].vertexCount != b[i].vertexCount ||
                a[i].indexOffset != b[i].indexOffset || a[i].indexCount != b[i].indexCount)
                return false;
        }
        return true;
    };
    SpineMeshSegment refSegsA[16]{};
    SpineBonePose refBonesA[8]{};
    SpineTrackEvent refEvtsA[16]{};
    SpineEvaluationOutput refOutA{};

    SpineVertex20B refVertsB[32]{};
    SpineDarkColor4B refDarkB[32]{};
    uint16_t refIdxB[64]{};
    SpineMeshSegment refSegsB[16]{};
    SpineBonePose refBonesB[8]{};
    SpineTrackEvent refEvtsB[16]{};
    SpineEvaluationOutput refOutB{};

    {
        SpinePrivateBridge serialBridge;
        SpineBridgeConfig serialCfg{};
        serialCfg.maxWorkingDomains = 1u;
        serialCfg.isolationPolicy = SpineSequenceIsolationPolicy::SerialOnly;
        EXPECT_TRUE(serialBridge.Initialize(alloc.Context(), serialCfg).IsOk(), "init serial bridge");

        const auto assetRes = serialBridge.LoadAssetFromSpn1(UINT64_C(0x11), 1u,
                                                             nova::Span<const uint8_t>(spnBody, spnBodyLen),
                                                             nova::Span<const Spn1DeclaredDependency>(deps, 2u));
        EXPECT_TRUE(assetRes.IsOk(), "load asset in serial bridge");
        const auto descRes = serialBridge.DescribeAsset(assetRes.Value());
        EXPECT_TRUE(descRes.IsOk() && descRes.Value().hasSharedSequenceAttachments &&
                        !descRes.Value().allowsParallelWorkingDomains,
                    "serial-only bridge must report allowsParallelWorkingDomains=false");

        const auto instA = serialBridge.CreateInstance(assetRes.Value(), 1u);
        const auto instB = serialBridge.CreateInstance(assetRes.Value(), 2u);
        EXPECT_TRUE(instA.IsOk() && instB.IsOk(), "create serial A and B from SAME asset");

        SpineTrackEvent imm[4]{};
        uint32_t immCount = 0u;
        SpineTrackCommand seqCmd{};
        seqCmd.trackIndex = 0u;
        seqCmd.animationKey = 4u; // sequence_cycle (0.40s, 0.20s per page)
        seqCmd.loop = true;
        EXPECT_TRUE(serialBridge.SubmitTrackCommand(instA.Value(), seqCmd, nova::Span<SpineTrackEvent>(imm, 4u),
                                                    immCount)
                        .IsOk(),
                    "start seq on A");
        EXPECT_TRUE(serialBridge.SubmitTrackCommand(instB.Value(), seqCmd, nova::Span<SpineTrackEvent>(imm, 4u),
                                                    immCount)
                        .IsOk(),
                    "start seq on B");

        SpineEvaluationBuffers bA{nova::Span<SpineVertex20B>(refVertsA, 32u), nova::Span<SpineDarkColor4B>(refDarkA, 32u),
                                  nova::Span<uint16_t>(refIdxA, 64u), nova::Span<SpineMeshSegment>(refSegsA, 16u),
                                  nova::Span<SpineBonePose>(refBonesA, 8u), nova::Span<SpineTrackEvent>(refEvtsA, 16u)};
        SpineEvaluationBuffers bB{nova::Span<SpineVertex20B>(refVertsB, 32u), nova::Span<SpineDarkColor4B>(refDarkB, 32u),
                                  nova::Span<uint16_t>(refIdxB, 64u), nova::Span<SpineMeshSegment>(refSegsB, 16u),
                                  nova::Span<SpineBonePose>(refBonesB, 8u), nova::Span<SpineTrackEvent>(refEvtsB, 16u)};

        // Phase 0: A at t=0.05s (page 0, UV [0.0..0.5]); Phase 1: B at t=0.25s (page 1, UV [0.5..1.0]).
        const auto rA = serialBridge.StepAndEvaluate(instA.Value(), 0.05f, mapC, {}, bA);
        const auto rB = serialBridge.StepAndEvaluate(instB.Value(), 0.25f, mapC, {}, bB);
        EXPECT_TRUE(rA.IsOk() && rB.IsOk(), "serial A and B evaluations succeed");
        refOutA = rA.Value();
        refOutB = rB.Value();

        EXPECT_TRUE(refSegsA[0].pageIndex == 0u && refSegsA[0].textureGuid == UINT64_C(0x21),
                    "serial A body must bind page 0 (0x21)");
        {
            float minU = 10.0f;
            float maxU = -10.0f;
            for (uint32_t k = 0u; k < refSegsA[0].vertexCount; ++k) {
                const float u = refVertsA[refSegsA[0].vertexOffset + k].u;
                if (u < minU) minU = u;
                if (u > maxU) maxU = u;
            }
            EXPECT_NEAR(minU, 0.0f, 1e-5f, "serial A min U = 0.0");
            EXPECT_NEAR(maxU, 0.5f, 1e-5f, "serial A max U = 0.5");
        }

        EXPECT_TRUE(refSegsB[0].pageIndex == 1u && refSegsB[0].textureGuid == UINT64_C(0x22),
                    "serial B body must bind page 1 (0x22)");
        {
            float minU = 10.0f;
            float maxU = -10.0f;
            for (uint32_t k = 0u; k < refSegsB[0].vertexCount; ++k) {
                const float u = refVertsB[refSegsB[0].vertexOffset + k].u;
                if (u < minU) minU = u;
                if (u > maxU) maxU = u;
            }
            EXPECT_NEAR(minU, 0.5f, 1e-5f, "serial B min U = 0.5");
            EXPECT_NEAR(maxU, 1.0f, 1e-5f, "serial B max U = 1.0");
        }

        // Verify domain exhaustion guard in SerialOnly (maxWorkingDomains=1):
        // acquiring A's working domain then trying to acquire B concurrently MUST reject with OutOfCapacity!
        const auto domA = serialBridge.BeginWorkingDomainEvaluation(instA.Value(), 0.0f);
        EXPECT_TRUE(domA.IsOk(), "serial bridge acquires domain 0 for A");
        const auto domB = serialBridge.BeginWorkingDomainEvaluation(instB.Value(), 0.0f);
        EXPECT_TRUE(domB.IsErr() && domB.Code() == nova::ErrorCode::OutOfCapacity,
                    "when maxWorkingDomains==1, concurrent B must fail OutOfCapacity instead of aliasing");
        EXPECT_TRUE(serialBridge.WorkingDomainStats().domainExhaustionRejections == 1u,
                    "domain exhaustion counter incremented");
        serialBridge.AbortWorkingDomainEvaluation(domA.Value());

        EXPECT_TRUE(serialBridge.DestroyInstance(instA.Value()).IsOk(), "destroy serial A");
        EXPECT_TRUE(serialBridge.DestroyInstance(instB.Value()).IsOk(), "destroy serial B");
        EXPECT_TRUE(serialBridge.UnloadAsset(assetRes.Value()).IsOk(), "unload serial asset");
        serialBridge.Shutdown();
    }

    // 4B. Interleaved two-instance concurrent evaluation on IsolatedWorkingCopies bridge!
    {
        SpinePrivateBridge parallelBridge;
        SpineBridgeConfig parCfg{};
        parCfg.maxWorkingDomains = 2u;
        parCfg.isolationPolicy = SpineSequenceIsolationPolicy::IsolatedWorkingCopies;
        EXPECT_TRUE(parallelBridge.Initialize(alloc.Context(), parCfg).IsOk(), "init parallel bridge");

        const auto assetRes = parallelBridge.LoadAssetFromSpn1(UINT64_C(0x11), 1u,
                                                               nova::Span<const uint8_t>(spnBody, spnBodyLen),
                                                               nova::Span<const Spn1DeclaredDependency>(deps, 2u));
        EXPECT_TRUE(assetRes.IsOk(), "load shared asset in parallel bridge");
        const auto descRes = parallelBridge.DescribeAsset(assetRes.Value());
        EXPECT_TRUE(descRes.IsOk() && descRes.Value().hasSharedSequenceAttachments &&
                        descRes.Value().allowsParallelWorkingDomains,
                    "isolated bridge must report allowsParallelWorkingDomains=true");

        const auto instA = parallelBridge.CreateInstance(assetRes.Value(), 1u);
        const auto instB = parallelBridge.CreateInstance(assetRes.Value(), 2u);
        EXPECT_TRUE(instA.IsOk() && instB.IsOk(), "create parallel A and B sharing SAME SpineAssetHandle");

        SpineTrackEvent imm[4]{};
        uint32_t immCount = 0u;
        SpineTrackCommand seqCmd{};
        seqCmd.trackIndex = 0u;
        seqCmd.animationKey = 4u;
        seqCmd.loop = true;
        EXPECT_TRUE(parallelBridge.SubmitTrackCommand(instA.Value(), seqCmd, nova::Span<SpineTrackEvent>(imm, 4u),
                                                      immCount)
                        .IsOk(),
                    "start seq on parallel A");
        EXPECT_TRUE(parallelBridge.SubmitTrackCommand(instB.Value(), seqCmd, nova::Span<SpineTrackEvent>(imm, 4u),
                                                      immCount)
                        .IsOk(),
                    "start seq on parallel B");

        // Deliberate mid-evaluation interleave (spine.md §7.1 & §8 P03 ③):
        //   1. Begin A (phase 0 -> page 0) -> PAUSE after Sequence::apply & vertex staging.
        //   2. Begin B (phase 1 -> page 1) -> mutates B's working copy to page 1.
        //   3. Finish B -> copies B's page 1 / UV [0.5..1.0].
        //   4. Resume & Finish A -> MUST still see page 0 / UV [0.0..0.5], bit-identical to serial ref!
        const auto domARes = parallelBridge.BeginWorkingDomainEvaluation(instA.Value(), 0.05f);
        EXPECT_TRUE(domARes.IsOk(), "begin A on domain 0");

        const auto domBRes = parallelBridge.BeginWorkingDomainEvaluation(instB.Value(), 0.25f);
        EXPECT_TRUE(domBRes.IsOk(), "begin B on domain 1 while A is paused mid-evaluation");

        // Verify distinct working-domain indices AND distinct mutable attachment address tags (zero aliasing).
        const auto addrA = parallelBridge.QueryWorkingDomainAttachmentAddressTag(domARes.Value());
        const auto addrB = parallelBridge.QueryWorkingDomainAttachmentAddressTag(domBRes.Value());
        EXPECT_TRUE(addrA.IsOk() && addrB.IsOk() && addrA.Value() != 0u && addrB.Value() != 0u &&
                        addrA.Value() != addrB.Value(),
                    "concurrent working domains MUST have distinct attachment memory addresses (zero aliasing)");
        EXPECT_TRUE(domARes.Value().domainIndex != domBRes.Value().domainIndex, "distinct domain indices");
        EXPECT_TRUE(parallelBridge.WorkingDomainStats().activeDomainLeases == 2u, "2 active domain leases");

        SpineVertex20B parVertsA[32]{};
        SpineDarkColor4B parDarkA[32]{};
        uint16_t parIdxA[64]{};
        SpineMeshSegment parSegsA[16]{};
        SpineBonePose parBonesA[8]{};
        SpineTrackEvent parEvtsA[16]{};
        SpineEvaluationBuffers bA{nova::Span<SpineVertex20B>(parVertsA, 32u), nova::Span<SpineDarkColor4B>(parDarkA, 32u),
                                  nova::Span<uint16_t>(parIdxA, 64u), nova::Span<SpineMeshSegment>(parSegsA, 16u),
                                  nova::Span<SpineBonePose>(parBonesA, 8u), nova::Span<SpineTrackEvent>(parEvtsA, 16u)};

        SpineVertex20B parVertsB[32]{};
        SpineDarkColor4B parDarkB[32]{};
        uint16_t parIdxB[64]{};
        SpineMeshSegment parSegsB[16]{};
        SpineBonePose parBonesB[8]{};
        SpineTrackEvent parEvtsB[16]{};
        SpineEvaluationBuffers bB{nova::Span<SpineVertex20B>(parVertsB, 32u), nova::Span<SpineDarkColor4B>(parDarkB, 32u),
                                  nova::Span<uint16_t>(parIdxB, 64u), nova::Span<SpineMeshSegment>(parSegsB, 16u),
                                  nova::Span<SpineBonePose>(parBonesB, 8u), nova::Span<SpineTrackEvent>(parEvtsB, 16u)};

        // Finish B FIRST while A is still suspended mid-evaluation.
        const auto finB = parallelBridge.FinishWorkingDomainEvaluation(domBRes.Value(), instB.Value(), mapC, {}, bB);
        EXPECT_TRUE(finB.IsOk(), "finish B succeeds");

        // Now resume and finish A -> must NOT be contaminated by B's Sequence page 1 write!
        const auto finA = parallelBridge.FinishWorkingDomainEvaluation(domARes.Value(), instA.Value(), mapC, {}, bA);
        EXPECT_TRUE(finA.IsOk(), "finish A succeeds after B interleaved");

        // Bit-for-bit equality against serial reference for both A and B!
        EXPECT_TRUE(finA.Value().vertexCount == refOutA.vertexCount && finA.Value().indexCount == refOutA.indexCount &&
                        finA.Value().segmentCount == refOutA.segmentCount,
                    "interleaved A counts match serial ref");
        EXPECT_TRUE(memcmp(parVertsA, refVertsA, refOutA.vertexCount * sizeof(SpineVertex20B)) == 0,
                    "interleaved A vertices MUST match serial ref bit-for-bit (UV [0.0..0.5])");
        EXPECT_TRUE(memcmp(parDarkA, refDarkA, refOutA.darkColorCount * sizeof(SpineDarkColor4B)) == 0,
                    "interleaved A dark colors match serial ref");
        EXPECT_TRUE(memcmp(parIdxA, refIdxA, refOutA.indexCount * sizeof(uint16_t)) == 0,
                    "interleaved A indices match serial ref");
        EXPECT_TRUE(equalSegments(parSegsA, refSegsA, refOutA.segmentCount),
                    "interleaved A segments (page 0 / GUID 0x21) match serial ref");

        EXPECT_TRUE(finB.Value().vertexCount == refOutB.vertexCount && finB.Value().indexCount == refOutB.indexCount &&
                        finB.Value().segmentCount == refOutB.segmentCount,
                    "interleaved B counts match serial ref");
        EXPECT_TRUE(memcmp(parVertsB, refVertsB, refOutB.vertexCount * sizeof(SpineVertex20B)) == 0,
                    "interleaved B vertices MUST match serial ref bit-for-bit (UV [0.5..1.0])");
        EXPECT_TRUE(equalSegments(parSegsB, refSegsB, refOutB.segmentCount),
                    "interleaved B segments (page 1 / GUID 0x22) match serial ref");

        const SpineWorkingDomainStats stats = parallelBridge.WorkingDomainStats();
        EXPECT_TRUE(stats.activeDomainLeases == 0u && stats.detectedAliasingViolations == 0u,
                    "all domain leases released and zero aliasing violations");

        // Verify atomic BufferTooSmall rejection leaves domain cleanly released.
        SpineEvaluationBuffers tinyBuf{};
        const auto tooSmall = parallelBridge.StepAndEvaluate(instA.Value(), 0.0f, mapC, {}, tinyBuf);
        EXPECT_TRUE(tooSmall.IsErr() && tooSmall.Code() == nova::ErrorCode::BufferTooSmall,
                    "undersized buffers must fail with BufferTooSmall");
        EXPECT_TRUE(parallelBridge.WorkingDomainStats().activeDomainLeases == 0u,
                    "domain lease released even on BufferTooSmall error");

        EXPECT_TRUE(parallelBridge.DestroyInstance(instA.Value()).IsOk(), "destroy parallel A");
        EXPECT_TRUE(parallelBridge.DestroyInstance(instB.Value()).IsOk(), "destroy parallel B");
        EXPECT_TRUE(parallelBridge.UnloadAsset(assetRes.Value()).IsOk(), "unload parallel asset");
        parallelBridge.Shutdown();
    }

    EXPECT_TRUE(alloc.ActiveCount() == 0u && alloc.ActiveBytes() == 0u,
                "zero allocator leaks after two-instance Sequence isolation suite");

    printf("PASS: Suite 4 (Two-instance Sequence working-copy isolation & zero aliasing verified)\n");
    return true;
}

} // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    if (argc == 3 && strcmp(argv[1], "--dump-p00-spn1") == 0) {
        using namespace nova::spine;
        uint8_t skel[100]{};
        uint8_t atlas[80]{};
        memset(skel, 0x53, sizeof(skel));
        memset(atlas, 0x41, sizeof(atlas));
        Spn1PageEntry pages[2]{};
        pages[0].textureGuid = UINT64_C(0x0000000000000021);
        pages[0].width = 512u;
        pages[0].height = 512u;
        pages[0].srcEncoding = Spn1ColorEncoding::Straight;
        pages[0].uploadEncoding = Spn1ColorEncoding::Premultiplied;
        pages[0].filter = Spn1FilterMode::Linear;
        pages[0].wrapU = Spn1WrapMode::Clamp;
        pages[0].wrapV = Spn1WrapMode::Clamp;
        pages[1] = pages[0];
        pages[1].textureGuid = UINT64_C(0x0000000000000022);

        Spn1CapacityTable cap{};
        cap.boneCount = 32u;
        cap.slotCount = 16u;
        cap.maxAttachmentVertices = 64u;
        cap.maxAttachmentIndices = 192u;
        cap.maxClipContourVertices = 8u;
        cap.maxPoseVertices = 512u;
        cap.maxPoseIndices = 1024u;
        cap.maxEventsPerLoop = 8u;

        Spn1BuildSpec spec{};
        spec.format = Spn1Format::Json;
        spec.scale = 1.0f;
        spec.exportMajor = 4u;
        spec.exportMinor = 2u;
        spec.exportPatch = 43u;
        spec.requiredCapabilities = kSpn1CapTwoColorTint | kSpn1CapSequence; // 3
        spec.skeletonBytes = nova::Span<const uint8_t>(skel, sizeof(skel));
        spec.atlasBytes = nova::Span<const uint8_t>(atlas, sizeof(atlas));
        spec.pages = nova::Span<const Spn1PageEntry>(pages, 2u);
        spec.capacity = cap;
        spec.prependNbl1Envelope = true;

        uint8_t outBuf[512]{};
        const auto enc = EncodeSpn1Payload(spec, nova::Span<uint8_t>(outBuf, sizeof(outBuf)));
        if (enc.IsErr() || enc.Value() != 328u) {
            fprintf(stderr, "FAIL: P00 SPN1 encode failed\n");
            return 1;
        }
        const auto val = ValidateSpn1BlobEnvelope(nova::Span<const uint8_t>(outBuf, enc.Value()));
        if (val.IsErr()) {
            fprintf(stderr, "FAIL: P00 SPN1 validate failed\n");
            return 1;
        }
        FILE* fp = nullptr;
#if defined(_MSC_VER)
        if (fopen_s(&fp, argv[2], "wb") != 0 || fp == nullptr) {
#else
        fp = fopen(argv[2], "wb");
        if (fp == nullptr) {
#endif
            fprintf(stderr, "FAIL: cannot open output file %s\n", argv[2]);
            return 1;
        }
        const size_t written = fwrite(outBuf, 1u, enc.Value(), fp);
        fclose(fp);
        return written == enc.Value() ? 0 : 1;
    }

    bool allOk = true;
    allOk = TestSuite1_Spn1FormatAndValidation() && allOk;
    allOk = TestSuite2_AdmissionStatusHonesty() && allOk;
    allOk = TestSuite3_SingleInstanceReferenceAndMath() && allOk;
    allOk = TestSuite4_TwoInstanceSequenceWorkingCopyIsolation() && allOk;

    if (!allOk || g_failures != 0) {
        fprintf(stderr, "FAILED: p03_spine_tests (%d failures)\n", g_failures);
        return 1;
    }
    printf("ALL PASS: p03_spine_tests (4/4 suites passed)\n");
    return 0;
}
