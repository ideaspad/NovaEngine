#include "nef1_compiler.hpp"
#include "vfx_data_loader.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory/allocator.hpp"

namespace nova::vfx {
[[nodiscard]] bool GetNef1AuthoringPresetJson(StringView presetName, StringView& outJson) noexcept;
[[nodiscard]] Result<void> FormatNef1InspectJson(const Nef1Plan& plan, size_t blobBytes, bool hasEnvelope,
                                                 Array<char>& outJson) noexcept;
[[nodiscard]] Result<void> FormatNef1InspectText(const Nef1Plan& plan, size_t blobBytes, bool hasEnvelope,
                                                 Array<char>& outText) noexcept;
} // namespace nova::vfx

namespace {

using namespace nova;
using namespace nova::vfx;

FILE* OpenFilePortable(const char* path, const char* mode) noexcept {
#ifdef _MSC_VER
    FILE* f = nullptr;
    if (fopen_s(&f, path, mode) != 0) {
        return nullptr;
    }
    return f;
#else
    return fopen(path, mode);
#endif
}

bool ReadWholeFile(const char* path, AllocatorContext alloc, Array<uint8_t>& outBytes) noexcept {
    FILE* f = OpenFilePortable(path, "rb");
    if (f == nullptr) {
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    const long sz = ftell(f);
    if (sz < 0 || static_cast<size_t>(sz) > kNef1MaxSourceBytes) {
        fclose(f);
        return false;
    }
    rewind(f);
    outBytes = Array<uint8_t>(alloc);
    if (!outBytes.Reserve(static_cast<size_t>(sz) + 1u)) {
        fclose(f);
        return false;
    }
    for (long i = 0; i < sz; ++i) {
        const int c = fgetc(f);
        if (c == EOF) {
            fclose(f);
            return false;
        }
        (void)outBytes.TryPushBack(static_cast<uint8_t>(c));
    }
    fclose(f);
    return true;
}

bool WriteWholeFile(const char* path, Span<const uint8_t> bytes) noexcept {
    FILE* f = OpenFilePortable(path, "wb");
    if (f == nullptr) {
        return false;
    }
    const size_t written = bytes.IsEmpty() ? 0u : fwrite(bytes.Data(), 1u, bytes.Size(), f);
    fclose(f);
    return written == bytes.Size();
}

void PrintEscapedJsonString(FILE* stream, const char* s) noexcept {
    fputc('"', stream);
    if (s != nullptr) {
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p != '\0'; ++p) {
            if (*p == '"' || *p == '\\') {
                fputc('\\', stream);
                fputc(static_cast<int>(*p), stream);
            } else if (*p == '\n') {
                fputs("\\n", stream);
            } else if (*p == '\r') {
                fputs("\\r", stream);
            } else if (*p == '\t') {
                fputs("\\t", stream);
            } else if (*p < 0x20u) {
                fprintf(stream, "\\u%04x", static_cast<unsigned>(*p));
            } else {
                fputc(static_cast<int>(*p), stream);
            }
        }
    }
    fputc('"', stream);
}

void PrintDiagJson(const Nef1Diagnostic& d) noexcept {
    char guidHex[17]{};
    FormatNef1GuidHex16(d.assetGuid, guidHex);
    fprintf(stderr,
            "{\"ok\":false,\"stage\":%u,\"code\":%u,\"reason\":\"%s\",\"assetGuid\":\"%s\",\"emitterId\":%u,"
            "\"badValue\":%u,\"table\":",
            static_cast<unsigned>(d.stage), static_cast<unsigned>(d.code), d.ReasonName(), guidHex, d.emitterId,
            d.badValue);
    PrintEscapedJsonString(stderr, d.tableName);
    fprintf(stderr, ",\"row\":%u,\"byteOffset\":%u,\"fieldPath\":", d.rowIndex, d.byteOffset);
    PrintEscapedJsonString(stderr, d.fieldPath);
    fprintf(stderr, ",\"message\":");
    PrintEscapedJsonString(stderr, d.message);
    if (d.idChainCount > 0u) {
        fprintf(stderr, ",\"idChain\":[");
        for (uint32_t i = 0u; i < d.idChainCount; ++i) {
            fprintf(stderr, "%s%u", i == 0u ? "" : ",", d.idChain[i]);
        }
        fprintf(stderr, "]");
    }
    fprintf(stderr, "}\n");
}

void ConfigureTargetVariants(Nef1CompileRequest& req, Nef1TargetVariantSpec liveVariants[5], bool testReflection,
                             bool liveBurst, bool liveTimed) noexcept {
    if (testReflection) {
        req.useDefaultTestReflection = true;
        req.targetVariants = {};
        return;
    }
    req.useDefaultTestReflection = false;
    constexpr uint8_t quad = static_cast<uint8_t>(Nef1OutputKind::Quad);
    constexpr uint8_t trail = static_cast<uint8_t>(Nef1OutputKind::Trail);
    liveVariants[0] = {0u, quad, Nef1Path_Cpu, 1u, ComputeSha256(StringView("NEF1/CpuQuad/1")), false};
    liveVariants[1] = {0u, trail, Nef1Path_Cpu, 3u, ComputeSha256(StringView("NEF1/CpuTrail/1")), false};
    liveVariants[2] = {0u, quad, Nef1Path_Compute, kNef1BurstLayoutV1, Nef1BurstLayoutDigest(), false};
    liveVariants[3] = {0u, quad, Nef1Path_Compute, kNef1TimedLayoutV1, Nef1TimedLayoutDigest(), false};
    liveVariants[4] = {0u, trail, Nef1Path_Compute, kNef1TimedLayoutV1, Nef1TimedLayoutDigest(), false};
    req.targetVariants = {liveVariants, liveTimed ? 5u : (liveBurst ? 3u : 2u)};
}

} // namespace

// Host-only CLI entry point for P09 Asset Baker & CI Preflight (effect-cook.md §1):
//   nova_vfx_cook_cli validate-emitter <schema-1.json>
//   nova_vfx_cook_cli init-preset <burst_sparks|smoke_plume|hit_flash|weapon_trail> [--out <file.effect.json>]
//   nova_vfx_cook_cli inspect   <file.nef1> [--json]
//   nova_vfx_cook_cli scan      <source.json> [expectedGuidHex16]
//   nova_vfx_cook_cli compile   <source.json> <output.nbl1> [--tier 0..3] [--variant N] [--test-reflection|--live-burst|--live-timed] [--preflight-out <report.json>]
//   nova_vfx_cook_cli preflight <source.json> [--tier 0..3] [--variant N] [--test-reflection|--live-burst|--live-timed]
//   nova_vfx_cook_cli readback  <input.nbl1>  [expectedSha256Hex]
int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr,
                "Usage: nova_vfx_cook_cli <scan|compile|preflight|readback|validate-emitter|init-preset|inspect> "
                "<input|preset> [args...]\n");
        return 2;
    }

    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();
    const StringView op(argv[1], strlen(argv[1]));

    if (op == StringView("init-preset")) {
        const StringView presetName(argv[2], strlen(argv[2]));
        const char* outPath = nullptr;
        for (int i = 3; i < argc; ++i) {
            const StringView arg(argv[i], strlen(argv[i]));
            if (arg == StringView("--out") && i + 1 < argc) {
                outPath = argv[++i];
            } else {
                fprintf(stderr, "{\"ok\":false,\"message\":\"invalid init-preset option\"}\n");
                return 2;
            }
        }
        StringView presetJson{};
        if (!GetNef1AuthoringPresetJson(presetName, presetJson)) {
            fprintf(stderr,
                    "{\"ok\":false,\"message\":\"unknown preset (expected burst_sparks, smoke_plume, hit_flash, or "
                    "weapon_trail)\"}\n");
            return 2;
        }
        if (outPath != nullptr) {
            const Span<const uint8_t> rawBytes(reinterpret_cast<const uint8_t*>(presetJson.Data()), presetJson.Size());
            if (!WriteWholeFile(outPath, rawBytes)) {
                fprintf(stderr, "{\"ok\":false,\"message\":\"failed to write preset file\"}\n");
                return 4;
            }
            printf("{\"ok\":true,\"preset\":");
            PrintEscapedJsonString(stdout, argv[2]);
            printf(",\"bytes\":%u,\"out\":", static_cast<unsigned>(presetJson.Size()));
            PrintEscapedJsonString(stdout, outPath);
            printf("}\n");
            return 0;
        }
        if (!presetJson.IsEmpty()) {
            (void)fwrite(presetJson.Data(), 1u, presetJson.Size(), stdout);
        }
        return 0;
    }

    Array<uint8_t> inputBytes;
    if (!ReadWholeFile(argv[2], alloc, inputBytes)) {
        fprintf(stderr, "{\"ok\":false,\"message\":\"failed to read input file\"}\n");
        return 3;
    }

    if (op == StringView("validate-emitter")) {
        if (argc != 3) return 2;
        const StringView src(reinterpret_cast<const char*>(inputBytes.Data()), inputBytes.Size());
        VfxLoadDiagnostic loadDiag{};
        VfxLoadOptions opts{};
        opts.tier = VfxQualityTier::High;
        opts.builtinCanvas = true;
        opts.diagnostic = &loadDiag;
        const auto result = LoadEmitterFromJson(src, opts);
        if (result.IsErr()) {
            const Error& e = result.GetError();
            fprintf(stderr,
                    "VFX emitter rejected (code=%u, reason=%s, emitterId=%llu, fieldPath=%s, position=%u): %.*s\n",
                    static_cast<unsigned>(e.code), loadDiag.ReasonName(),
                    static_cast<unsigned long long>(loadDiag.emitterId),
                    loadDiag.fieldPath[0] != '\0' ? loadDiag.fieldPath : "/",
                    static_cast<unsigned>(e.position), static_cast<int>(e.message.Size()), e.message.Data());
            return 1;
        }
        char sha[65]{};
        FormatSha256Hex(ComputeSha256(src), sha);
        printf("{\"ok\":true,\"kind\":\"vfx-emitter\",\"sourceSha256\":\"%s\"}\n", sha);
        return 0;
    }

    Nef1Diagnostic diag{};

    if (op == StringView("scan")) {
        uint64_t expectedGuid = 0u;
        if (argc >= 4 && !ParseNef1GuidHex16(StringView(argv[3], strlen(argv[3])), expectedGuid)) {
            fprintf(stderr, "{\"ok\":false,\"message\":\"invalid expectedGuid\"}\n");
            return 2;
        }
        StringView src(reinterpret_cast<const char*>(inputBytes.Data()), inputBytes.Size());
        Result<Nef1ScanResult> r = ScanEffectSourceJson(src, expectedGuid, alloc, &diag);
        if (r.IsErr()) {
            PrintDiagJson(diag);
            return 1;
        }
        char guidHex[17]{};
        char shaHex[65]{};
        FormatNef1GuidHex16(r.Value().AssetGuid(), guidHex);
        FormatSha256Hex(r.Value().SourceSha256(), shaHex);
        printf("{\"ok\":true,\"assetGuid\":\"%s\",\"sourceSha256\":\"%s\",\"emitters\":%u,\"deps\":[", guidHex, shaHex,
               r.Value().EmitterCount());
        const Span<const Nef1ScannedDependency> deps = r.Value().DirectDependencies();
        for (size_t i = 0u; i < deps.Size(); ++i) {
            char depHex[17]{};
            FormatNef1GuidHex16(deps.Data()[i].guid, depHex);
            printf("%s{\"guid\":\"%s\",\"kind\":%u,\"emitterId\":%u,\"byteOffset\":%u,\"fieldPath\":\"%s\"}",
                   i == 0u ? "" : ",", depHex, static_cast<unsigned>(deps.Data()[i].expectedKind),
                   deps.Data()[i].emitterId, deps.Data()[i].byteOffset, deps.Data()[i].fieldPath);
        }
        printf("]}\n");
        return 0;
    }

    if (op == StringView("preflight")) {
        Nef1CompileRequest req{};
        Nef1TargetVariantSpec liveVariants[5]{};
        bool liveBurst = false;
        bool liveTimed = false;
        bool testReflection = false;
        req.verifyRoundTrip = true;
        for (int i = 3; i < argc; ++i) {
            const StringView arg(argv[i], strlen(argv[i]));
            if (arg == StringView("--tier") && i + 1 < argc) {
                req.qualityTier = static_cast<uint8_t>(strtoul(argv[++i], nullptr, 10));
            } else if (arg == StringView("--variant") && i + 1 < argc) {
                req.variant = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 10));
            } else if (arg == StringView("--test-reflection")) {
                testReflection = true;
            } else if (arg == StringView("--live-burst")) {
                liveBurst = true;
            } else if (arg == StringView("--live-timed")) {
                liveTimed = true;
            } else {
                fprintf(stderr, "invalid preflight option\n");
                return 2;
            }
        }
        if (testReflection && (liveBurst || liveTimed)) {
            fprintf(stderr, "test reflection cannot be combined with a production burst layout\n");
            return 2;
        }
        ConfigureTargetVariants(req, liveVariants, testReflection, liveBurst, liveTimed);
        const StringView src(reinterpret_cast<const char*>(inputBytes.Data()), inputBytes.Size());
        Result<Nef1PreflightReport> pf = PreflightEffectSourceJson(src, req, alloc, &diag);
        if (pf.IsErr()) {
            PrintDiagJson(diag);
            return 1;
        }
        Array<char> jsonBuf(alloc);
        const Result<void> fmt = FormatPreflightReportJson(pf.Value(), jsonBuf);
        if (fmt.IsErr()) {
            fprintf(stderr, "{\"ok\":false,\"message\":\"failed to serialize preflight report\"}\n");
            return 4;
        }
        if (!jsonBuf.IsEmpty()) {
            (void)fwrite(jsonBuf.Data(), 1u, jsonBuf.Size(), stdout);
        }
        fputc('\n', stdout);
        return 0;
    }

    if (op == StringView("compile")) {
        if (argc < 4) {
            fprintf(stderr, "{\"ok\":false,\"message\":\"compile requires output path\"}\n");
            return 2;
        }
        Nef1CompileRequest req{};
        Nef1TargetVariantSpec liveVariants[5]{};
        bool liveBurst = false;
        bool liveTimed = false;
        bool testReflection = false;
        const char* preflightOutPath = nullptr;
        req.useDefaultTestReflection = false;
        req.verifyRoundTrip = true;
        for (int i = 4; i < argc; ++i) {
            const StringView arg(argv[i], strlen(argv[i]));
            if (arg == StringView("--tier") && i + 1 < argc) {
                req.qualityTier = static_cast<uint8_t>(strtoul(argv[++i], nullptr, 10));
            } else if (arg == StringView("--variant") && i + 1 < argc) {
                req.variant = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 10));
            } else if (arg == StringView("--test-reflection")) {
                testReflection = true;
            } else if (arg == StringView("--live-burst")) {
                liveBurst = true;
            } else if (arg == StringView("--live-timed")) {
                liveTimed = true;
            } else if (arg == StringView("--preflight-out") && i + 1 < argc) {
                preflightOutPath = argv[++i];
            } else {
                fprintf(stderr, "invalid compile option\n");
                return 2;
            }
        }
        if (testReflection && (liveBurst || liveTimed)) {
            fprintf(stderr, "test reflection cannot be combined with a production burst layout\n");
            return 2;
        }
        ConfigureTargetVariants(req, liveVariants, testReflection, liveBurst, liveTimed);
        StringView src(reinterpret_cast<const char*>(inputBytes.Data()), inputBytes.Size());
        Result<Nef1CompileResult> r = CompileEffectSourceToNef1(src, req, alloc, &diag);
        if (r.IsErr()) {
            PrintDiagJson(diag);
            return 1;
        }
        if (!WriteWholeFile(argv[3], r.Value().Nbl1Blob())) {
            fprintf(stderr, "{\"ok\":false,\"message\":\"failed to write output blob\"}\n");
            return 4;
        }
        if (preflightOutPath != nullptr) {
            Result<Nef1PreflightReport> pf = PreflightEffectSourceJson(src, req, alloc, &diag);
            if (pf.IsErr()) {
                PrintDiagJson(diag);
                return 1;
            }
            Array<char> jsonBuf(alloc);
            if (FormatPreflightReportJson(pf.Value(), jsonBuf).IsErr() || !jsonBuf.TryPushBack('\n') ||
                !WriteWholeFile(preflightOutPath,
                                Span<const uint8_t>(reinterpret_cast<const uint8_t*>(jsonBuf.Data()),
                                                    jsonBuf.Size()))) {
                fprintf(stderr, "{\"ok\":false,\"message\":\"failed to write preflight report\"}\n");
                return 4;
            }
        }
        char envSha[65]{};
        char bodySha[65]{};
        FormatSha256Hex(r.Value().EnvelopeSha256(), envSha);
        FormatSha256Hex(r.Value().BodySha256(), bodySha);
        printf("{\"ok\":true,\"blobBytes\":%u,\"bodyBytes\":%u,\"envelopeSha256\":\"%s\",\"bodySha256\":\"%s\"}\n",
               static_cast<unsigned>(r.Value().Nbl1Blob().Size()), static_cast<unsigned>(r.Value().Nef1Body().Size()),
               envSha, bodySha);
        return 0;
    }

    if (op == StringView("readback")) {
        Nef1ReadbackRequest req{};
        Sha256Digest expectedSha{};
        if (argc >= 4) {
            if (!ParseSha256Hex(StringView(argv[3], strlen(argv[3])), expectedSha)) {
                fprintf(stderr, "{\"ok\":false,\"message\":\"invalid expectedSha256\"}\n");
                return 2;
            }
            req.expectedEnvelopeSha256 = &expectedSha;
        }
        Result<Nef1Plan> r = ReadbackValidateNef1(inputBytes.AsSpan(), req, alloc, &diag);
        if (r.IsErr()) {
            PrintDiagJson(diag);
            return 1;
        }
        char envSha[65]{};
        FormatSha256Hex(r.Value().EnvelopeSha256(), envSha);
        printf("{\"ok\":true,\"groups\":%u,\"nodes\":%u,\"envelopeSha256\":\"%s\"}\n",
               static_cast<unsigned>(r.Value().Groups().Size()), static_cast<unsigned>(r.Value().Nodes().Size()),
               envSha);
        return 0;
    }

    if (op == StringView("inspect")) {
        bool asJson = false;
        for (int i = 3; i < argc; ++i) {
            const StringView arg(argv[i], strlen(argv[i]));
            if (arg == StringView("--json")) {
                asJson = true;
            } else {
                fprintf(stderr, "{\"ok\":false,\"message\":\"invalid inspect option\"}\n");
                return 2;
            }
        }
        const bool isRawNef1 =
            inputBytes.Size() >= 4u && memcmp(inputBytes.Data(), "NEF1", 4u) == 0;
        const bool hasEnvelope = !isRawNef1;
        Result<Nef1Plan> planRes = isRawNef1
                                       ? ValidateAndReadNef1Body(inputBytes.AsSpan(), alloc, &diag)
                                       : ValidateAndReadNef1Envelope(inputBytes.AsSpan(), alloc, nullptr, &diag);
        if (planRes.IsErr()) {
            PrintDiagJson(diag);
            return 1;
        }
        Array<char> outBuf(alloc);
        const Result<void> fmtRes =
            asJson ? FormatNef1InspectJson(planRes.Value(), inputBytes.Size(), hasEnvelope, outBuf)
                   : FormatNef1InspectText(planRes.Value(), inputBytes.Size(), hasEnvelope, outBuf);
        if (fmtRes.IsErr()) {
            fprintf(stderr, "{\"ok\":false,\"message\":\"failed to format NEF1 inspect output\"}\n");
            return 4;
        }
        if (!outBuf.IsEmpty()) {
            (void)fwrite(outBuf.Data(), 1u, outBuf.Size(), stdout);
        }
        if (asJson) {
            fputc('\n', stdout);
        }
        return 0;
    }

    fprintf(stderr, "{\"ok\":false,\"message\":\"unknown operation\"}\n");
    return 2;
}
