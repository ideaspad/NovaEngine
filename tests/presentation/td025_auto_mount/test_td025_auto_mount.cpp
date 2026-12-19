// Wave 2 TD-025 + TD-019 Formal Runtime Auto-Mount & Custom Project Material Registration E2E Tests.
// Strictly zero-STL (ADR-0012).
// Exercises all 5 dimensions against real Slang-compiled Shader Package v2 (.nvsh + pso_prewarm.json)
// and real cooked NPAC v1 presentation catalogs on Host NullDevice (HOST_NULL_DEVICE; never claims physical GPU pass):
//   (1) Normal: Cold-start AutoMountPresentationPackage (NPAC + 2 distinct custom Alpha materials + swap +
//       4-node NEF1 playback + auto-discovery + Spine/Compute capability & validator hook passthrough).
//   (2) Boundary: Explicit empty catalog (0B & 32B), disabled Spine/Compute fail-closed, max 128 material passes
//       and 129th rejection preserving active 128-slot set.
//   (3) Failure: Malformed NPAC, contract digest mismatch, material layout-digest mismatch, missing shader pass,
//       reserved Runtime2D. prefix, joint atomic catalog+bad-material rollback, validator hook failure.
//   (4) Recovery: Post-failure valid draw & reload, OnDeviceLost() + RebindDevice() automatic custom material
//       pipeline rebuild/rebind WITHOUT manual C++ RebindRuntimeMaterialPipeline calls, first valid draw on
//       recovered device, plus 2nd consecutive device loss/rebind cycle.
//   (5) Real Timing & Memory Metrics: wall-clock timings, exact RHI live resource counts == 0,
//       exact HeapAllocator activeCount == 0 & activeBytes == 0 (zero leaks).

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "backends/null/null_device.hpp"
#include "memory/allocator.hpp"
#include "memory/ownership.hpp"
#include "presentation/assembly/material_pipeline_registry.hpp"
#include "presentation/assembly/presentation_assembly.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "presentation_catalog.hpp"
#include "runtime_app.hpp"
#include "script_world_api.hpp"
#include "sequence/array.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

using namespace nova;
using namespace nova::rhi;
using namespace nova::runtime2d;
using namespace nova::runtime2d::presentation;

namespace {

int g_failures = 0;

#define TD025_CHECK(expr)                                                                     \
    do {                                                                                      \
        if (!(expr)) {                                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                   \
            ++g_failures;                                                                     \
        }                                                                                     \
    } while (0)

[[nodiscard]] double NowUs() noexcept {
    struct timespec ts{};
    if (timespec_get(&ts, TIME_UTC) == 0) {
        return 0.0;
    }
    return static_cast<double>(ts.tv_sec) * 1000000.0 + static_cast<double>(ts.tv_nsec) / 1000.0;
}

[[nodiscard]] bool ReadFileBytes(const char* path, Array<uint8_t>& out) noexcept {
    out.Clear();
    if (path == nullptr || path[0] == '\0') {
        return false;
    }
#if defined(_MSC_VER)
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) {
        return false;
    }
#else
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
#endif
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    const size_t n = static_cast<size_t>(sz);
    if (n > 0u && !out.Reserve(n)) {
        fclose(f);
        return false;
    }
    for (size_t i = 0u; i < n; ++i) {
        const int ch = fgetc(f);
        if (ch == EOF || !out.TryPushBack(static_cast<uint8_t>(ch))) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

void AppendU16LE(Array<uint8_t>& out, uint16_t v) noexcept {
    (void)out.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
    (void)out.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

void AppendU32LE(Array<uint8_t>& out, uint32_t v) noexcept {
    (void)out.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
    (void)out.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    (void)out.TryPushBack(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    (void)out.TryPushBack(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

void AppendU64LE(Array<uint8_t>& out, uint64_t v) noexcept {
    AppendU32LE(out, static_cast<uint32_t>(v & UINT64_C(0xFFFFFFFF)));
    AppendU32LE(out, static_cast<uint32_t>(v >> 32u));
}

void AppendF32LE(Array<uint8_t>& out, float f) noexcept {
    uint32_t bits = 0u;
    memcpy(&bits, &f, sizeof(bits));
    AppendU32LE(out, bits);
}

void AppendBytes(Array<uint8_t>& out, const void* data, size_t n) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0u; i < n; ++i) {
        (void)out.TryPushBack(p[i]);
    }
}

void BuildEmptyNpac32(Array<uint8_t>& out) noexcept {
    out.Clear();
    (void)out.Reserve(32u);
    AppendBytes(out, "NPAC", 4u);
    AppendU16LE(out, 1u); // major
    AppendU16LE(out, 0u); // minor
    AppendU32LE(out, 0u); // features
    AppendU32LE(out, 0u); // recordCount
    AppendU32LE(out, 0u); // edgeCount
    AppendU32LE(out, 0u); // rootCount
    AppendU32LE(out, 0u); // reserved0
    AppendU32LE(out, 0u); // reserved1
}

// Builds a valid 2-record NPAC v1 catalog containing:
//   record 0: TextureNrg1 (guid = 0x5010000000000001) 4x4 RGBA8 page
//   record 1: Spine SPN1  (guid = 0x5010000000000002) referencing record 0 as page 0 (edge 0 -> record 0)
// Root: record 1.
void BuildSpineNpacCatalog(AllocatorContext alloc, Array<uint8_t>& outCatalog, Array<uint8_t>& outPayload) noexcept {
    outCatalog.Clear();
    outPayload.Clear();

    // 1. NRG1 4x4 RGBA8 payload
    Array<uint8_t> nrg1(alloc);
    (void)nrg1.Reserve(8u + 4u * 4u * 4u);
    AppendBytes(nrg1, "NRG1", 4u);
    AppendU16LE(nrg1, 4u);
    AppendU16LE(nrg1, 4u);
    for (uint32_t i = 0u; i < 4u * 4u; ++i) {
        (void)nrg1.TryPushBack(255u);
        (void)nrg1.TryPushBack(128u);
        (void)nrg1.TryPushBack(64u);
        (void)nrg1.TryPushBack(255u);
    }

    // 2. NBL1 + SPN1 payload (64B header + 24B page record + 32B capacity table + 8B skel + 8B atlas)
    // Match engine/asset/presentation_catalog.cpp SpineManifestView::Parse layout.
    const uint64_t texGuid = UINT64_C(0x5010000000000001);
    const uint64_t spnGuid = UINT64_C(0x5010000000000002);
    const char skelData[8] = {'S', 'K', 'E', 'L', '_', '4', '.', '2'};
    const char atlasData[8] = {'A', 'T', 'L', 'A', 'S', '_', 'V', '1'};

    Array<uint8_t> spnWire(alloc);
    const uint32_t skelOff = 64u;
    const uint32_t skelLen = 8u;
    const uint32_t atlasOff = skelOff + skelLen;
    const uint32_t atlasLen = 8u;
    const uint32_t pagesOff = atlasOff + atlasLen;
    const uint32_t pagesLen = 24u;
    const uint32_t capOff = pagesOff + pagesLen;
    const uint32_t capLen = 32u;
    const uint32_t totalSpnBody = capOff + capLen;
    (void)spnWire.Reserve(4u + totalSpnBody);
    AppendBytes(spnWire, "NBL1", 4u);
    // SPN1 64-byte header matching SpineManifestView::Parse:
    //  0..4: "SPN1", 4..6: version(1), 6: format(1), 7: res0(0), 8..12: totalBytes,
    // 12..16: scale(1.0f), 16..22: exporter meta(0), 22..24: expRes(0),
    // 24..28: capBits(0), 28..32: res1(0), 32..64: 4 contiguous section (start,len) pairs.
    AppendBytes(spnWire, "SPN1", 4u);
    AppendU16LE(spnWire, 1u);
    (void)spnWire.TryPushBack(1u); // format = 1
    (void)spnWire.TryPushBack(0u); // res0
    AppendU32LE(spnWire, totalSpnBody);
    AppendF32LE(spnWire, 1.0f);
    for (uint32_t z = 0u; z < 6u; ++z) {
        (void)spnWire.TryPushBack(0u);
    }
    AppendU16LE(spnWire, 0u); // expRes
    AppendU32LE(spnWire, 0u); // capBits
    AppendU32LE(spnWire, 0u); // res1
    AppendU32LE(spnWire, skelOff);
    AppendU32LE(spnWire, skelLen);
    AppendU32LE(spnWire, atlasOff);
    AppendU32LE(spnWire, atlasLen);
    AppendU32LE(spnWire, pagesOff);
    AppendU32LE(spnWire, pagesLen);
    AppendU32LE(spnWire, capOff);
    AppendU32LE(spnWire, capLen);
    // Section 0: Skeleton bytes
    AppendBytes(spnWire, skelData, skelLen);
    // Section 1: Atlas bytes
    AppendBytes(spnWire, atlasData, atlasLen);
    // Section 2: Page record (24 bytes): textureGuid(8), width(4), height(4), 5 flags(<=1), 3 zero pad
    AppendU64LE(spnWire, texGuid);
    AppendU32LE(spnWire, 4u);
    AppendU32LE(spnWire, 4u);
    for (uint32_t z = 0u; z < 8u; ++z) {
        (void)spnWire.TryPushBack(0u);
    }
    // Section 3: Capacity table (32 bytes)
    AppendU32LE(spnWire, 32u);
    AppendU32LE(spnWire, 32u);
    AppendU32LE(spnWire, 256u);
    AppendU32LE(spnWire, 512u);
    AppendU32LE(spnWire, 16u);
    AppendU32LE(spnWire, 8u);
    AppendU32LE(spnWire, 4u);
    AppendU32LE(spnWire, 0u);

    // Build combined payload blob
    const uint64_t nrgOff = 0u;
    const uint32_t nrgLen = static_cast<uint32_t>(nrg1.Size());
    const uint64_t spnOff = nrgLen;
    const uint32_t spnLen = static_cast<uint32_t>(spnWire.Size());
    (void)outPayload.Reserve(nrg1.Size() + spnWire.Size());
    AppendBytes(outPayload, nrg1.Data(), nrg1.Size());
    AppendBytes(outPayload, spnWire.Data(), spnWire.Size());

    const LayoutDigest32 nrgSha = ComputeSha256(nrg1.AsSpan());
    const LayoutDigest32 spnSha = ComputeSha256(spnWire.AsSpan());

    // NPAC header (32B) + 2 records (160B) + 1 edge (4B) + 1 root (4B) = 200B
    (void)outCatalog.Reserve(200u);
    AppendBytes(outCatalog, "NPAC", 4u);
    AppendU16LE(outCatalog, 1u); // major
    AppendU16LE(outCatalog, 0u); // minor
    AppendU32LE(outCatalog, 0u); // features
    AppendU32LE(outCatalog, 2u); // recordCount
    AppendU32LE(outCatalog, 1u); // edgeCount
    AppendU32LE(outCatalog, 1u); // rootCount
    AppendU32LE(outCatalog, 0u);
    AppendU32LE(outCatalog, 0u);

    // Record 0: TextureNrg1 (kind=1, bodyVer=1)
    AppendU64LE(outCatalog, texGuid);
    AppendU32LE(outCatalog, 0u);
    AppendU16LE(outCatalog, static_cast<uint16_t>(PresentationAssetKind::Nrg1Texture));
    AppendU16LE(outCatalog, 1u);
    AppendU64LE(outCatalog, 1u);
    AppendU64LE(outCatalog, nrgOff);
    AppendU32LE(outCatalog, nrgLen);
    AppendU32LE(outCatalog, 0u); // edgeStart
    AppendU32LE(outCatalog, 0u); // edgeCount
    AppendU32LE(outCatalog, 0u); // reserved
    AppendBytes(outCatalog, nrgSha.bytes.Data(), 32u);

    // Record 1: Spine SPN1 (kind=8, bodyVer=1)
    AppendU64LE(outCatalog, spnGuid);
    AppendU32LE(outCatalog, 0u);
    AppendU16LE(outCatalog, static_cast<uint16_t>(PresentationAssetKind::Spn1Spine));
    AppendU16LE(outCatalog, 1u);
    AppendU64LE(outCatalog, 1u);
    AppendU64LE(outCatalog, spnOff);
    AppendU32LE(outCatalog, spnLen);
    AppendU32LE(outCatalog, 0u); // edgeStart
    AppendU32LE(outCatalog, 1u); // edgeCount
    AppendU32LE(outCatalog, 0u); // reserved
    AppendBytes(outCatalog, spnSha.bytes.Data(), 32u);

    // Edge 0 -> Record 0
    AppendU32LE(outCatalog, 0u);
    // Root 0 -> Record 1
    AppendU32LE(outCatalog, 1u);
}

// Script host that spawns two sprites sharing identical BlendMode2D::Alpha and texture,
// assigns custom project materialSlotId values (swappable!), and optionally triggers
// 4-node NEF1 effect playback from the auto-mounted catalog.
class Td025ScriptHost final : public IScriptHost2D {
public:
    uint32_t spriteAMaterialSlot = 1u;
    uint32_t spriteBMaterialSlot = 2u;
    bool playFourNodeEffect = false;
    bool effectPlayed = false;
    uint64_t fourNodeGuid = UINT64_C(0xab00000000000001);

    Result<void> LoadSource(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> TryReload(StringView, StringView) noexcept override { return Result<void>::Success(); }
    Result<void> Step(const ScriptTickInput&, ScriptTickOutput&) noexcept override { return Result<void>::Success(); }
    Result<void> ExportState(Span<ScriptFieldKV>, uint32_t& outCount) const noexcept override {
        outCount = 0u;
        return Result<void>::Success();
    }
    Result<void> ImportState(Span<const ScriptFieldKV>) noexcept override { return Result<void>::Success(); }
    Result<void> Reset() noexcept override {
        effectPlayed = false;
        return Result<void>::Success();
    }
    uint32_t CurrentVersion() const noexcept override { return 1u; }
    uint32_t BindingFailureCount() const noexcept override { return 0u; }
    bool SupportsWorldContext() const noexcept override { return true; }

    Result<void> ResetWorld(IScriptWorldContext& world) noexcept override {
        effectPlayed = false;
        ScriptSpawnEntityDesc a{};
        a.uuid = ScriptEntityUuid{0u, 101u};
        a.local = ScriptTransform2D{160.0f, 192.0f, 0.0f, 1.0f, 1.0f};
        a.width = 48.0f;
        a.height = 48.0f;
        a.kind = 1u;
        Result<void> r = world.QueueSpawnEntity(a);
        if (r.IsErr()) return r;

        ScriptSpawnEntityDesc b{};
        b.uuid = ScriptEntityUuid{0u, 102u};
        b.local = ScriptTransform2D{480.0f, 192.0f, 0.0f, 1.0f, 1.0f};
        b.width = 48.0f;
        b.height = 48.0f;
        b.kind = 2u;
        return world.QueueSpawnEntity(b);
    }

    Result<void> StepWorld(IScriptWorldContext& world) noexcept override {
        ScriptSpriteVisualDesc visA{};
        visA.visible = true;
        visA.blend = ScriptBlendMode::Alpha;
        visA.sampler = ScriptSamplerMode::Nearest;
        visA.colorRgba = 0xFFFFFFFFu;
        visA.materialSlotId = spriteAMaterialSlot;
        visA.sortLayer = 0;
        visA.zOrder = 1.0f;
        Result<void> r = world.StageSpriteVisualByUuid(ScriptEntityUuid{0u, 101u}, visA);
        if (r.IsErr()) return r;

        ScriptSpriteVisualDesc visB{};
        visB.visible = true;
        visB.blend = ScriptBlendMode::Alpha;
        visB.sampler = ScriptSamplerMode::Nearest;
        visB.colorRgba = 0xFFFFFFFFu;
        visB.materialSlotId = spriteBMaterialSlot;
        visB.sortLayer = 0;
        visB.zOrder = 2.0f;
        r = world.StageSpriteVisualByUuid(ScriptEntityUuid{0u, 102u}, visB);
        if (r.IsErr()) return r;

        if (playFourNodeEffect && !effectPlayed) {
            ScriptPresentationCmd spawn{};
            spawn.opcode = ScriptUnifiedOpCode::PresPrefabInstantiate;
            spawn.assetGuid = UINT64_C(0x1111222233334444);
            spawn.uuidHigh = 1u;
            spawn.uuidLow = 301u;
            spawn.f0 = 320.0f;
            spawn.f1 = 192.0f;
            spawn.f2 = 1.0f;
            spawn.f3 = 1.0f;
            Result<uint32_t> nodeRef = world.StagePresentationCommand(spawn);
            if (nodeRef.IsErr()) return nodeRef.GetError();

            ScriptPresentationCmd cmd{};
            cmd.opcode = ScriptUnifiedOpCode::PresEffectPlay;
            cmd.assetGuid = fourNodeGuid;
            cmd.targetLocalRef = nodeRef.Value();
            cmd.u32A = static_cast<uint32_t>(nova::presentation::contract::ClockDomain::VisualFrame);
            cmd.f0 = 320.0f;
            cmd.f1 = 192.0f;
            cmd.f2 = 1.0f;
            Result<uint32_t> sr = world.StagePresentationCommand(cmd);
            if (sr.IsErr()) return sr.GetError();
            effectPlayed = true;
        }
        return Result<void>::Success();
    }
};

struct SpineHookCounter {
    uint32_t calls = 0u;
    bool injectReject = false;
    uint32_t materialHookCalls = 0u;
    uint32_t effectHookCalls = 0u;
};

Result<void> TestSpineValidator(void* ctx, uint16_t bodyVersion, Span<const uint8_t> spn1Body) noexcept {
    auto* c = static_cast<SpineHookCounter*>(ctx);
    if (c == nullptr) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("TD025.Test"), StringView("null ctx")});
    }
    ++c->calls;
    if (bodyVersion != 1u || spn1Body.Size() < 64u || memcmp(spn1Body.Data(), "SPN1", 4u) != 0) {
        return Result<void>::Failure(
            Error{ErrorCode::IncompatibleContent, StringView("TD025.Test"), StringView("bad SPN1 header in hook")});
    }
    if (c->injectReject) {
        return Result<void>::Failure(
            Error{ErrorCode::IncompatibleContent, StringView("TD025.Test"), StringView("injected SPN1 validator failure")});
    }
    return Result<void>::Success();
}

Result<void> TestMaterialBodyValidator(void* ctx, uint16_t, Span<const uint8_t>) noexcept {
    auto* c = static_cast<SpineHookCounter*>(ctx);
    if (c != nullptr) {
        ++c->materialHookCalls;
    }
    return Result<void>::Success();
}

Result<void> TestEffectBodyValidator(void* ctx, uint16_t, Span<const uint8_t>) noexcept {
    auto* c = static_cast<SpineHookCounter*>(ctx);
    if (c != nullptr) {
        ++c->effectHookCalls;
    }
    return Result<void>::Success();
}

struct MaterialDigestInputs {
    char matIdA[64]{};
    char passIdA[32]{};
    char vsHexA[65]{};
    char fsHexA[65]{};
    char matHexA[65]{};
    char mapHexA[65]{};
    char vertHexA[65]{};

    char matIdB[64]{};
    char passIdB[32]{};
    char vsHexB[65]{};
    char fsHexB[65]{};
    char matHexB[65]{};
    char mapHexB[65]{};
    char vertHexB[65]{};
};

[[nodiscard]] bool ReadMaterialDigestMetaFile(const char* path, MaterialDigestInputs& out) noexcept {
#if defined(_MSC_VER)
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || f == nullptr) {
        return false;
    }
#else
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        return false;
    }
#endif
    char lines[14][128]{};
    for (int i = 0; i < 14; ++i) {
        if (fgets(lines[i], sizeof(lines[i]), f) == nullptr) {
            fclose(f);
            return false;
        }
        size_t len = strlen(lines[i]);
        while (len > 0u && (lines[i][len - 1u] == '\n' || lines[i][len - 1u] == '\r')) {
            lines[i][--len] = '\0';
        }
    }
    fclose(f);

    auto copyStr = [](char* dst, size_t cap, const char* src) noexcept {
        const size_t n = strlen(src);
        const size_t m = n < (cap - 1u) ? n : (cap - 1u);
        memcpy(dst, src, m);
        dst[m] = '\0';
    };
    copyStr(out.matIdA, sizeof(out.matIdA), lines[0]);
    copyStr(out.passIdA, sizeof(out.passIdA), lines[1]);
    copyStr(out.vsHexA, sizeof(out.vsHexA), lines[2]);
    copyStr(out.fsHexA, sizeof(out.fsHexA), lines[3]);
    copyStr(out.matHexA, sizeof(out.matHexA), lines[4]);
    copyStr(out.mapHexA, sizeof(out.mapHexA), lines[5]);
    copyStr(out.vertHexA, sizeof(out.vertHexA), lines[6]);

    copyStr(out.matIdB, sizeof(out.matIdB), lines[7]);
    copyStr(out.passIdB, sizeof(out.passIdB), lines[8]);
    copyStr(out.vsHexB, sizeof(out.vsHexB), lines[9]);
    copyStr(out.fsHexB, sizeof(out.fsHexB), lines[10]);
    copyStr(out.matHexB, sizeof(out.matHexB), lines[11]);
    copyStr(out.mapHexB, sizeof(out.mapHexB), lines[12]);
    copyStr(out.vertHexB, sizeof(out.vertHexB), lines[13]);
    return true;
}

[[nodiscard]] bool AuditLogContainsCreatedPipeline(const NullDevice& dev, uint64_t pipelineRawHandle) noexcept {
    const Span<const NullAuditEvent> log = dev.AuditLog();
    for (size_t i = 0u; i < log.Size(); ++i) {
        if (log[i].op == NullAuditOp::ResourceCreated && log[i].kind == ResourceKind::RenderPipeline &&
            log[i].handle == pipelineRawHandle) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] uint32_t AuditLogCountCommand(const NullDevice& dev, CommandOp op) noexcept {
    const Span<const NullAuditEvent> log = dev.AuditLog();
    uint32_t count = 0u;
    for (size_t i = 0u; i < log.Size(); ++i) {
        if (log[i].op == NullAuditOp::Command && log[i].a == static_cast<u64>(op)) {
            ++count;
        }
    }
    return count;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 6) {
        fprintf(stderr,
                "Usage: %s <pso_prewarm.json> <bundle.nvsh> <material_digests.txt> <catalog.npac> <payload.bin>\n",
                argc > 0 ? argv[0] : "nova_td025_auto_mount_tests");
        return 2;
    }

    HeapAllocator heapAlloc;
    AllocatorContext alloc = heapAlloc.Context();

    Array<uint8_t> prewarmBytes(alloc);
    Array<uint8_t> nvshBytes(alloc);
    Array<uint8_t> npacCatalogBytes(alloc);
    Array<uint8_t> npacPayloadBytes(alloc);
    MaterialDigestInputs matDigests{};

    TD025_CHECK(ReadFileBytes(argv[1], prewarmBytes));
    TD025_CHECK(ReadFileBytes(argv[2], nvshBytes));
    TD025_CHECK(ReadMaterialDigestMetaFile(argv[3], matDigests));
    TD025_CHECK(ReadFileBytes(argv[4], npacCatalogBytes));
    TD025_CHECK(ReadFileBytes(argv[5], npacPayloadBytes));
    if (g_failures != 0) {
        fprintf(stderr, "FAIL: could not load test artifacts\n");
        return 1;
    }

    Array<uint8_t> emptyNpac32(alloc);
    BuildEmptyNpac32(emptyNpac32);
    Array<uint8_t> spineCat(alloc);
    Array<uint8_t> spinePayload(alloc);
    BuildSpineNpacCatalog(alloc, spineCat, spinePayload);

    DeviceDesc devDesc{};
    devDesc.backend = BackendType::Null;
    Result<Unique<NullDevice>> dev1Res = NullDevice::Create(alloc, devDesc);
    TD025_CHECK(dev1Res.IsOk() && static_cast<bool>(dev1Res.Value()));
    if (!dev1Res.IsOk()) {
        return 1;
    }
    Unique<NullDevice> device1 = std::move(dev1Res.Value());

    Td025ScriptHost scriptHost{};
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = device1.Get();
    cfg.scriptHost = &scriptHost;
    cfg.gameId = StringView("td025_auto_mount");
    cfg.initialSceneName = StringView("arena");
    cfg.initialLocale = StringView("en-US");
    cfg.width = 640u;
    cfg.height = 384u;
    cfg.enableUi = false;
    cfg.headless = false;
    cfg.workerThreadCount = 0u;
    cfg.runtimeMode = RuntimeMode::Runtime2D;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::ScriptDriven;
    cfg.simulationModeExplicit = true;
    cfg.buildId = StringView("td025-build-v1");
    cfg.sessionId = 1001u;
    cfg.requireExplicitSessionIdentity = true;

    Runtime2DApp app;
    TD025_CHECK(app.Initialize(cfg).IsOk());
    TD025_CHECK(app.IsInitialized());

    // ========================================================================
    // DIMENSION 1: NORMAL — Cold-start AutoMountPresentationPackage
    // (NPAC catalog + 2 distinct custom Alpha project materials + swap + 4-node NEF1)
    // ========================================================================
    const double tNormalStartUs = NowUs();
    SpineHookCounter hookCounter{};

    ProjectMaterialMountSpec twoMats[2]{};
    twoMats[0].materialSlotId = 1u;
    twoMats[0].materialId = StringView(matDigests.matIdA);
    twoMats[0].passId = StringView(matDigests.passIdA);
    twoMats[0].sceneId = StringView("arena");
    twoMats[0].expectedVsLayoutSha256Hex = StringView(matDigests.vsHexA);
    twoMats[0].expectedFsLayoutSha256Hex = StringView(matDigests.fsHexA);
    twoMats[0].expectedMaterialLayoutSha256Hex = StringView(matDigests.matHexA);
    twoMats[0].expectedMappingSha256Hex = StringView(matDigests.mapHexA);
    twoMats[0].expectedVertexLayoutSha256Hex = StringView(matDigests.vertHexA);

    twoMats[1].materialSlotId = 2u;
    twoMats[1].materialId = StringView(matDigests.matIdB);
    twoMats[1].passId = StringView(matDigests.passIdB);
    twoMats[1].sceneId = StringView("arena");
    twoMats[1].expectedVsLayoutSha256Hex = StringView(matDigests.vsHexB);
    twoMats[1].expectedFsLayoutSha256Hex = StringView(matDigests.fsHexB);
    twoMats[1].expectedMaterialLayoutSha256Hex = StringView(matDigests.matHexB);
    twoMats[1].expectedMappingSha256Hex = StringView(matDigests.mapHexB);
    twoMats[1].expectedVertexLayoutSha256Hex = StringView(matDigests.vertHexB);

    PresentationAutoMountRequest coldReq{};
    coldReq.explicitEmptyCatalog = false;
    coldReq.enableSpine = false;
    coldReq.enableCompute = false;
    coldReq.mountCatalog = true;
    coldReq.catalogBytes = npacCatalogBytes.AsSpan();
    coldReq.payloadBytes = npacPayloadBytes.AsSpan();
    coldReq.shaderManifestV2Bytes = prewarmBytes.AsSpan();
    coldReq.singleShaderBundleBytes = nvshBytes.AsSpan();
    coldReq.projectMaterials = Span<const ProjectMaterialMountSpec>(twoMats, 2u);
    coldReq.activeSceneId = StringView("arena");
    coldReq.validation.materialContext = &hookCounter;
    coldReq.validation.validateMaterial = &TestMaterialBodyValidator;
    coldReq.validation.effectContext = &hookCounter;
    coldReq.validation.validateEffect = &TestEffectBodyValidator;

    Result<void> coldRes = app.AutoMountPresentationPackage(coldReq);
    const double tNormalMountUs = NowUs() - tNormalStartUs;
    if (coldRes.IsErr()) {
        fprintf(stderr, "DIAG coldRes err code=%u pos=%u msg=%.*s\n", static_cast<unsigned>(coldRes.Code()),
                coldRes.GetError().position, static_cast<int>(coldRes.GetError().message.Size()),
                coldRes.GetError().message.Data() ? coldRes.GetError().message.Data() : "");
    }
    TD025_CHECK(coldRes.IsOk());
    TD025_CHECK(hookCounter.materialHookCalls >= 2u);
    TD025_CHECK(hookCounter.effectHookCalls >= 1u);

    PresentationAutoMountReport rep = app.QueryPresentationAutoMountReport();
    TD025_CHECK(rep.initialized);
    TD025_CHECK(rep.catalogMounted);
    TD025_CHECK(!rep.explicitEmptyCatalog);
    TD025_CHECK(!rep.spineEnabled);
    TD025_CHECK(!rep.computeEnabled);
    TD025_CHECK(rep.catalogMountEpoch == 1u);
    TD025_CHECK(rep.catalogRecordCount == 7u);
    TD025_CHECK(rep.decodedNef1Count == 1u);
    TD025_CHECK(rep.activeMaterialCount == 2u);
    TD025_CHECK(rep.staleMaterialCount == 0u);
    TD025_CHECK(rep.autoManagedMaterialCount == 2u);

    // Verify both custom materials resolved to TWO DISTINCT real RHI RenderPipelineHandles (different from built-in)!
    const MaterialPipelineRegistry* matReg = LookupAppMaterialRegistry(app.Renderer());
    TD025_CHECK(matReg != nullptr && matReg->IsInitialized());
    Result<RenderPipelineHandle> pipe1Res = matReg->ResolvePipeline(1u, app.ActiveDeviceGeneration(), false);
    Result<RenderPipelineHandle> pipe2Res = matReg->ResolvePipeline(2u, app.ActiveDeviceGeneration(), false);
    TD025_CHECK(pipe1Res.IsOk() && pipe1Res.Value().IsValid());
    TD025_CHECK(pipe2Res.IsOk() && pipe2Res.Value().IsValid());
    TD025_CHECK(pipe1Res.Value().value != pipe2Res.Value().value);
    TD025_CHECK(pipe1Res.Value().value != app.Renderer()->QuadAlphaPipeline().value);
    TD025_CHECK(pipe2Res.Value().value != app.Renderer()->QuadAlphaPipeline().value);

    // Draw both same-blend sprites + play 4-node NEF1 effect -> verify distinct draws & real VFX quads!
    scriptHost.playFourNodeEffect = true;
    (void)device1->WaitIdle();
    Result<void> adv1 = app.AdvanceFrame(1.0 / 60.0);
    if (adv1.IsErr()) {
        fprintf(stderr, "DIAG adv1 err code=%u pos=%u msg=%.*s\n", static_cast<unsigned>(adv1.Code()),
                adv1.GetError().position, static_cast<int>(adv1.GetError().message.Size()),
                adv1.GetError().message.Data() ? adv1.GetError().message.Data() : "");
    }
    TD025_CHECK(adv1.IsOk());
    (void)device1->WaitIdle();
    TD025_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());

    const RuntimeSnapshot snap1 = app.Snapshot();
    TD025_CHECK(snap1.lastRenderStats.drawCalls >= 2u);
    TD025_CHECK(AuditLogContainsCreatedPipeline(*device1, pipe1Res.Value().value));
    TD025_CHECK(AuditLogContainsCreatedPipeline(*device1, pipe2Res.Value().value));
    TD025_CHECK(AuditLogCountCommand(*device1, CommandOp::SetPipeline) >= 2u);
    const RuntimePresentationTelemetry tel1 = QueryRuntimePresentationTelemetry(app);
    TD025_CHECK(tel1.activeCpuVfxEffects >= 1u);
    TD025_CHECK(tel1.extractedCpuVfxQuads > 0u);

    // Swap materialSlotId between Sprite A and Sprite B (1 <-> 2) and render cleanly!
    scriptHost.spriteAMaterialSlot = 2u;
    scriptHost.spriteBMaterialSlot = 1u;
    (void)device1->WaitIdle();
    TD025_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    TD025_CHECK(app.Snapshot().lastRenderStats.drawCalls >= 2u);

    // Verify Auto-Discovery Mode (empty explicitMaterials, autoDiscoverAll=true) registers both custom materials.
    Result<void> autoDiscRes =
        app.RegisterProjectMaterialsFromPackage(prewarmBytes.AsSpan(), nvshBytes.AsSpan(), {}, {}, true, StringView("arena"));
    TD025_CHECK(autoDiscRes.IsOk());
    rep = app.QueryPresentationAutoMountReport();
    TD025_CHECK(rep.activeMaterialCount == 2u);
    TD025_CHECK(rep.autoManagedMaterialCount == 2u);

    // ========================================================================
    // DIMENSION 2: BOUNDARY — Empty Catalogs, Disabled Spine/Compute, Max Material Passes (128 / 129)
    // ========================================================================
    // 2a. Disabled Compute: ForceGpu for dependency group MUST fail with UnsupportedPlatform; Auto -> CpuReference.
    Result<PresentationEffectPlan> forceGpuOff =
        app.SelectPresentationEffectPlan(PresentationEffectMode::ForceGpu, true, false);
    TD025_CHECK(forceGpuOff.IsErr() && forceGpuOff.Code() == ErrorCode::UnsupportedPlatform);
    Result<PresentationEffectPlan> autoOff =
        app.SelectPresentationEffectPlan(PresentationEffectMode::Auto, true, false);
    TD025_CHECK(autoOff.IsOk() && autoOff.Value() == PresentationEffectPlan::CpuReference);

    // 2b. Disabled Spine: mounting SPN1 catalog MUST be rejected EVEN IF a spine validator callback is supplied!
    {
        PresentationAutoMountRequest spnBlocked{};
        spnBlocked.enableSpine = false;
        spnBlocked.enableCompute = false;
        spnBlocked.mountCatalog = true;
        spnBlocked.catalogBytes = spineCat.AsSpan();
        spnBlocked.payloadBytes = spinePayload.AsSpan();
        spnBlocked.validation.spineContext = &hookCounter;
        spnBlocked.validation.validateSpine = &TestSpineValidator;
        const uint32_t callsBefore = hookCounter.calls;
        Result<void> spnErr = app.AutoMountPresentationPackage(spnBlocked);
        TD025_CHECK(spnErr.IsErr() && spnErr.Code() == ErrorCode::UnsupportedPlatform);
        TD025_CHECK(hookCounter.calls == callsBefore);
        // Previous active 7-record catalog preserved untouched!
        rep = app.QueryPresentationAutoMountReport();
        TD025_CHECK(rep.catalogRecordCount == 7u);
        TD025_CHECK(rep.catalogMountEpoch == 1u);
    }

    // 2c. Enabled Spine WITHOUT validator callback -> STILL fail-closed (UnsupportedPlatform)!
    {
        PresentationAutoMountRequest spnNoHook{};
        spnNoHook.enableSpine = true;
        spnNoHook.enableCompute = false;
        spnNoHook.mountCatalog = true;
        spnNoHook.catalogBytes = spineCat.AsSpan();
        spnNoHook.payloadBytes = spinePayload.AsSpan();
        spnNoHook.validation.validateSpine = nullptr;
        Result<void> spnErr = app.AutoMountPresentationPackage(spnNoHook);
        TD025_CHECK(spnErr.IsErr() && spnErr.Code() == ErrorCode::UnsupportedPlatform);
        TD025_CHECK(app.QueryPresentationAutoMountReport().catalogRecordCount == 7u);
    }

    // 2d. Enabled Spine WITH validator hook + Enabled Compute passthrough -> SUCCEEDS and invokes hook!
    {
        PresentationAutoMountRequest spnOk{};
        spnOk.enableSpine = true;
        spnOk.enableCompute = true;
        spnOk.mountCatalog = true;
        spnOk.catalogBytes = spineCat.AsSpan();
        spnOk.payloadBytes = spinePayload.AsSpan();
        spnOk.validation.spineContext = &hookCounter;
        spnOk.validation.validateSpine = &TestSpineValidator;
        const uint32_t callsBefore = hookCounter.calls;
        Result<void> spnRes = app.AutoMountPresentationPackage(spnOk);
        TD025_CHECK(spnRes.IsOk());
        TD025_CHECK(hookCounter.calls == callsBefore + 1u);
        rep = app.QueryPresentationAutoMountReport();
        TD025_CHECK(rep.spineEnabled);
        TD025_CHECK(rep.computeEnabled);
        TD025_CHECK(rep.hasSpineValidator);
        TD025_CHECK(rep.catalogRecordCount == 2u);
        TD025_CHECK(rep.catalogMountEpoch == 2u);

        // Compute enabled -> ForceGpu and Auto both route dependency group to ComputeGpu!
        Result<PresentationEffectPlan> forceGpuOn =
            app.SelectPresentationEffectPlan(PresentationEffectMode::ForceGpu, true, false);
        TD025_CHECK(forceGpuOn.IsOk() && forceGpuOn.Value() == PresentationEffectPlan::ComputeGpu);

        // Disabling Spine while SPN1 is mounted without replacing catalog MUST fail closed!
        Result<void> disableErr = app.ConfigurePresentationCapabilities(false, false, false, {});
        TD025_CHECK(disableErr.IsErr() && disableErr.Code() == ErrorCode::InvalidState);
    }

    // 2e. Explicit Empty Catalog (both 0B fast path and 32B NPAC header) with Spine/Compute disabled!
    {
        PresentationAutoMountRequest empty0{};
        empty0.explicitEmptyCatalog = true;
        empty0.enableSpine = false;
        empty0.enableCompute = false;
        empty0.mountCatalog = true;
        TD025_CHECK(app.AutoMountPresentationPackage(empty0).IsOk());
        rep = app.QueryPresentationAutoMountReport();
        TD025_CHECK(rep.catalogMounted && rep.explicitEmptyCatalog);
        TD025_CHECK(!rep.spineEnabled && !rep.computeEnabled);
        TD025_CHECK(rep.catalogRecordCount == 0u && rep.decodedNef1Count == 0u);
        TD025_CHECK(rep.catalogMountEpoch == 3u);

        PresentationAutoMountRequest empty32{};
        empty32.explicitEmptyCatalog = true;
        empty32.enableSpine = false;
        empty32.enableCompute = false;
        empty32.mountCatalog = true;
        empty32.catalogBytes = emptyNpac32.AsSpan();
        TD025_CHECK(app.AutoMountPresentationPackage(empty32).IsOk());
        rep = app.QueryPresentationAutoMountReport();
        TD025_CHECK(rep.catalogMounted && rep.explicitEmptyCatalog);
        TD025_CHECK(rep.catalogMountEpoch == 4u);
    }

    // 2f. Max Material Passes Boundary: exactly 128 slots SUCCEEDS, 129 slots REJECTED preserving active 128!
    {
        Array<ProjectMaterialMountSpec> max128(alloc);
        TD025_CHECK(max128.Reserve(128u));
        for (uint32_t i = 0u; i < 128u; ++i) {
            ProjectMaterialMountSpec s = twoMats[i & 1u];
            s.materialSlotId = i + 1u;
            TD025_CHECK(max128.TryPushBack(s));
        }
        Result<void> r128 = app.RegisterProjectMaterialsFromPackage(
            prewarmBytes.AsSpan(), nvshBytes.AsSpan(), {}, max128.AsSpan(), false, StringView("arena"));
        TD025_CHECK(r128.IsOk());
        rep = app.QueryPresentationAutoMountReport();
        TD025_CHECK(rep.activeMaterialCount == 128u);
        TD025_CHECK(rep.autoManagedMaterialCount == 128u);

        Array<ProjectMaterialMountSpec> over129(alloc);
        TD025_CHECK(over129.Reserve(129u));
        for (uint32_t i = 0u; i < 129u; ++i) {
            ProjectMaterialMountSpec s = twoMats[i & 1u];
            s.materialSlotId = i + 1u;
            TD025_CHECK(over129.TryPushBack(s));
        }
        Result<void> r129 = app.RegisterProjectMaterialsFromPackage(
            prewarmBytes.AsSpan(), nvshBytes.AsSpan(), {}, over129.AsSpan(), false, StringView("arena"));
        TD025_CHECK(r129.IsErr() && r129.Code() == ErrorCode::OutOfCapacity);
        rep = app.QueryPresentationAutoMountReport();
        TD025_CHECK(rep.activeMaterialCount == 128u);
        TD025_CHECK(rep.autoManagedMaterialCount == 128u);
    }

    // Re-mount clean populated NPAC + 2 custom materials as active baseline for Dimension 3 & 4.
    TD025_CHECK(app.AutoMountPresentationPackage(coldReq).IsOk());
    const PresentationAutoMountReport activeBaseline = app.QueryPresentationAutoMountReport();
    TD025_CHECK(activeBaseline.catalogRecordCount == 7u);
    TD025_CHECK(activeBaseline.activeMaterialCount == 2u);
    const uint64_t liveResBeforeFailures = device1->Stats().liveResources;
    const uint64_t activeHandle1BeforeFail = matReg->ResolvePipeline(1u, app.ActiveDeviceGeneration(), false).Value().value;
    const uint64_t activeHandle2BeforeFail = matReg->ResolvePipeline(2u, app.ActiveDeviceGeneration(), false).Value().value;

    // ========================================================================
    // DIMENSION 3: FAILURE — Reject Before Activation, Active Set Preserved, Zero GPU/Heap Leaks
    // ========================================================================
    // 3a. Malformed NPAC catalog (corrupted magic)
    {
        Array<uint8_t> badCat(alloc);
        TD025_CHECK(badCat.Reserve(npacCatalogBytes.Size()));
        AppendBytes(badCat, npacCatalogBytes.Data(), npacCatalogBytes.Size());
        badCat.Data()[0] ^= 0xFFu;
        PresentationAutoMountRequest badReq = coldReq;
        badReq.catalogBytes = badCat.AsSpan();
        badReq.shaderManifestV2Bytes = {};
        badReq.projectMaterials = {};
        Result<void> r = app.AutoMountPresentationPackage(badReq);
        TD025_CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
    }

    // 3b. Layout-digest mismatch (tamper single hex nibble in materialLayoutSha256 & fsLayoutSha256)
    {
        ProjectMaterialMountSpec badDigestMats[2] = {twoMats[0], twoMats[1]};
        char tamperedHex[65]{};
        memcpy(tamperedHex, matDigests.matHexA, 65u);
        tamperedHex[0] = (tamperedHex[0] == 'a') ? 'b' : 'a';
        badDigestMats[0].expectedMaterialLayoutSha256Hex = StringView(tamperedHex);
        Result<void> r = app.RegisterProjectMaterialsFromPackage(
            prewarmBytes.AsSpan(), nvshBytes.AsSpan(), {}, Span<const ProjectMaterialMountSpec>(badDigestMats, 2u),
            false, StringView("arena"));
        TD025_CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);

        // Also test fsLayoutSha256 mismatch
        char tamperedFs[65]{};
        memcpy(tamperedFs, matDigests.fsHexB, 65u);
        tamperedFs[63] = (tamperedFs[63] == '0') ? '1' : '0';
        badDigestMats[0] = twoMats[0];
        badDigestMats[1].expectedFsLayoutSha256Hex = StringView(tamperedFs);
        r = app.RegisterProjectMaterialsFromPackage(
            prewarmBytes.AsSpan(), nvshBytes.AsSpan(), {}, Span<const ProjectMaterialMountSpec>(badDigestMats, 2u),
            false, StringView("arena"));
        TD025_CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
    }

    // 3c. Missing shader pass
    {
        ProjectMaterialMountSpec missingPass[2] = {twoMats[0], twoMats[1]};
        missingPass[1].materialId = StringView("project.does_not_exist");
        Result<void> r = app.RegisterProjectMaterialsFromPackage(
            prewarmBytes.AsSpan(), nvshBytes.AsSpan(), {}, Span<const ProjectMaterialMountSpec>(missingPass, 2u),
            false, StringView("arena"));
        TD025_CHECK(r.IsErr() && r.Code() == ErrorCode::NotFound);
    }

    // 3d. Reserved Runtime2D. prefix rejected
    {
        ProjectMaterialMountSpec reservedSpec = twoMats[0];
        reservedSpec.materialId = StringView("Runtime2D.QuadAlpha");
        Result<void> r = app.RegisterProjectMaterialsFromPackage(
            prewarmBytes.AsSpan(), nvshBytes.AsSpan(), {}, Span<const ProjectMaterialMountSpec>(&reservedSpec, 1u),
            false, StringView("arena"));
        TD025_CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
    }

    // 3e. Joint atomic failure: valid empty catalog + missing material pass in ONE AutoMountPresentationPackage call
    //     MUST reject BOTH so active 7-record catalog AND active 2 materials stay 100% preserved!
    {
        ProjectMaterialMountSpec missingPass = twoMats[0];
        missingPass.materialId = StringView("project.missing_joint");
        PresentationAutoMountRequest jointFail{};
        jointFail.explicitEmptyCatalog = true;
        jointFail.mountCatalog = true;
        jointFail.catalogBytes = emptyNpac32.AsSpan();
        jointFail.shaderManifestV2Bytes = prewarmBytes.AsSpan();
        jointFail.singleShaderBundleBytes = nvshBytes.AsSpan();
        jointFail.projectMaterials = Span<const ProjectMaterialMountSpec>(&missingPass, 1u);
        Result<void> r = app.AutoMountPresentationPackage(jointFail);
        TD025_CHECK(r.IsErr() && r.Code() == ErrorCode::NotFound);
    }

    // 3f. Validator hook failure (injected Spine validator rejection preserves active catalog)
    {
        hookCounter.injectReject = true;
        PresentationAutoMountRequest spnFail{};
        spnFail.enableSpine = true;
        spnFail.mountCatalog = true;
        spnFail.catalogBytes = spineCat.AsSpan();
        spnFail.payloadBytes = spinePayload.AsSpan();
        spnFail.validation.spineContext = &hookCounter;
        spnFail.validation.validateSpine = &TestSpineValidator;
        Result<void> r = app.AutoMountPresentationPackage(spnFail);
        hookCounter.injectReject = false;
        TD025_CHECK(r.IsErr() && r.Code() == ErrorCode::IncompatibleContent);
    }

    // Verify active set is 100% UNTOUCHED and zero candidate GPU resources leaked!
    rep = app.QueryPresentationAutoMountReport();
    TD025_CHECK(rep.catalogMountEpoch == activeBaseline.catalogMountEpoch);
    TD025_CHECK(rep.catalogRecordCount == 7u);
    TD025_CHECK(rep.decodedNef1Count == 1u);
    TD025_CHECK(rep.activeMaterialCount == 2u);
    TD025_CHECK(rep.rejectedCatalogMountCount >= 2u);
    TD025_CHECK(rep.rejectedMaterialMountCount >= 5u);
    TD025_CHECK(matReg->ResolvePipeline(1u, app.ActiveDeviceGeneration(), false).Value().value == activeHandle1BeforeFail);
    TD025_CHECK(matReg->ResolvePipeline(2u, app.ActiveDeviceGeneration(), false).Value().value == activeHandle2BeforeFail);
    TD025_CHECK(device1->Stats().liveResources == liveResBeforeFailures);

    // ========================================================================
    // DIMENSION 4: RECOVERY — Post-Failure Draw/Reload + Automatic RebindDevice Material Recovery
    // ========================================================================
    // 4a. First valid draw immediately after failures MUST succeed cleanly!
    (void)device1->WaitIdle();
    TD025_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    TD025_CHECK(app.Snapshot().lastRenderStats.drawCalls >= 2u);

    // 4b. Trigger real OnDeviceLost()!
    app.OnDeviceLost();
    TD025_CHECK(app.IsDeviceLost());
    rep = app.QueryPresentationAutoMountReport();
    TD025_CHECK(rep.activeMaterialCount == 0u);
    TD025_CHECK(rep.staleMaterialCount == 2u);
    // Drawing while lost MUST fail closed with DeviceLost.
    Result<void> lostDraw = app.RenderFrame();
    TD025_CHECK(lostDraw.IsErr() && lostDraw.Code() == ErrorCode::DeviceLost);

    // 4c. Rebind onto brand-new NullDevice #2 WITHOUT any manual RebindRuntimeMaterialPipeline call!
    const double tRebindStartUs = NowUs();
    DeviceDesc dev2Desc{};
    dev2Desc.backend = BackendType::Null;
    Result<Unique<NullDevice>> dev2Res = NullDevice::Create(alloc, dev2Desc);
    TD025_CHECK(dev2Res.IsOk() && static_cast<bool>(dev2Res.Value()));
    Unique<NullDevice> device2 = std::move(dev2Res.Value());

    Result<void> rebind1 = app.RebindDevice(device2.Get());
    const double tRebind1Us = NowUs() - tRebindStartUs;
    TD025_CHECK(rebind1.IsOk());
    TD025_CHECK(!app.IsDeviceLost());
    TD025_CHECK(device1->Stats().liveResources == 0u);

    // Managed project materials MUST ALREADY be active and rebound on device2!
    rep = app.QueryPresentationAutoMountReport();
    TD025_CHECK(rep.deviceGeneration == 2u);
    TD025_CHECK(rep.activeMaterialCount == 2u);
    TD025_CHECK(rep.staleMaterialCount == 0u);
    TD025_CHECK(rep.autoReboundMaterialCount == 2u);

    Result<RenderPipelineHandle> pipe1Dev2 = matReg->ResolvePipeline(1u, app.ActiveDeviceGeneration(), false);
    Result<RenderPipelineHandle> pipe2Dev2 = matReg->ResolvePipeline(2u, app.ActiveDeviceGeneration(), false);
    TD025_CHECK(pipe1Dev2.IsOk() && pipe1Dev2.Value().IsValid());
    TD025_CHECK(pipe2Dev2.IsOk() && pipe2Dev2.Value().IsValid());
    TD025_CHECK(pipe1Dev2.Value().value != pipe2Dev2.Value().value);

    // First valid draw on device2 MUST succeed cleanly with BOTH custom project pipelines bound!
    (void)device2->WaitIdle();
    Result<void> firstDrawAfterRecovery = app.AdvanceFrame(1.0 / 60.0);
    TD025_CHECK(firstDrawAfterRecovery.IsOk());
    TD025_CHECK(app.Snapshot().lastRenderStats.drawCalls >= 2u);
    TD025_CHECK(AuditLogContainsCreatedPipeline(*device2, pipe1Dev2.Value().value));
    TD025_CHECK(AuditLogContainsCreatedPipeline(*device2, pipe2Dev2.Value().value));
    TD025_CHECK(AuditLogCountCommand(*device2, CommandOp::SetPipeline) >= 2u);

    // 4d. Second consecutive device lost + RebindDevice onto NullDevice #3 + valid reload after recovery!
    app.OnDeviceLost();
    DeviceDesc dev3Desc{};
    dev3Desc.backend = BackendType::Null;
    Result<Unique<NullDevice>> dev3Res = NullDevice::Create(alloc, dev3Desc);
    TD025_CHECK(dev3Res.IsOk() && static_cast<bool>(dev3Res.Value()));
    Unique<NullDevice> device3 = std::move(dev3Res.Value());
    TD025_CHECK(app.RebindDevice(device3.Get()).IsOk());
    TD025_CHECK(device2->Stats().liveResources == 0u);

    rep = app.QueryPresentationAutoMountReport();
    TD025_CHECK(rep.deviceGeneration == 3u);
    TD025_CHECK(rep.activeMaterialCount == 2u);
    TD025_CHECK(rep.staleMaterialCount == 0u);
    TD025_CHECK(rep.autoReboundMaterialCount == 4u);

    (void)device3->WaitIdle();
    TD025_CHECK(app.AdvanceFrame(1.0 / 60.0).IsOk());
    TD025_CHECK(app.Snapshot().lastRenderStats.drawCalls >= 2u);

    // Valid hot-reload after recovery succeeds cleanly!
    TD025_CHECK(app.AutoMountPresentationPackage(coldReq).IsOk());
    TD025_CHECK(app.QueryPresentationAutoMountReport().catalogMountEpoch == activeBaseline.catalogMountEpoch + 1u);

    // ========================================================================
    // DIMENSION 5: REAL TIMING & MEMORY METRICS (ZERO LEAKS)
    // ========================================================================
    const uint64_t activeHeapBytesBeforeShutdown = heapAlloc.ActiveBytes();
    const uint64_t totalAllocs = heapAlloc.TotalAllocationCount();
    const uint64_t peakLiveGpuDev2 = device2->Stats().renderPipelinesCreated;
    const uint64_t peakLiveGpuDev3 = device3->Stats().renderPipelinesCreated;

    app.Shutdown();
    TD025_CHECK(!app.IsInitialized());
    TD025_CHECK(!app.HasRetainedMemory());
    TD025_CHECK(device1->Stats().liveResources == 0u);
    TD025_CHECK(device2->Stats().liveResources == 0u);
    TD025_CHECK(device3->Stats().liveResources == 0u);

    device3.Reset();
    device2.Reset();
    device1.Reset();
    prewarmBytes.Reset();
    nvshBytes.Reset();
    npacCatalogBytes.Reset();
    npacPayloadBytes.Reset();
    emptyNpac32.Reset();
    spineCat.Reset();
    spinePayload.Reset();

    const uint64_t finalAllocCount = heapAlloc.ActiveCount();
    const uint64_t finalAllocBytes = heapAlloc.ActiveBytes();
    TD025_CHECK(finalAllocCount == 0u);
    TD025_CHECK(finalAllocBytes == 0u);

    if (g_failures == 0) {
        printf("PASS nova_td025_auto_mount_tests [HOST_NULL_DEVICE] "
               "coldMountUs=%.1f rebindUs=%.1f activeHeapBytes=%llu totalAllocs=%llu "
               "dev2Pipelines=%llu dev3Pipelines=%llu finalAllocCount=%llu finalAllocBytes=%llu\n",
               tNormalMountUs, tRebind1Us, static_cast<unsigned long long>(activeHeapBytesBeforeShutdown),
               static_cast<unsigned long long>(totalAllocs),
               static_cast<unsigned long long>(peakLiveGpuDev2), static_cast<unsigned long long>(peakLiveGpuDev3),
               static_cast<unsigned long long>(finalAllocCount), static_cast<unsigned long long>(finalAllocBytes));
        return 0;
    }
    fprintf(stderr, "FAIL nova_td025_auto_mount_tests (%d failures)\n", g_failures);
    return 1;
}
