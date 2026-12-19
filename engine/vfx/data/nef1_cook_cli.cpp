#include "nef1_compiler.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory/allocator.hpp"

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

void PrintDiagJson(const Nef1Diagnostic& d) noexcept {
    char guidHex[17]{};
    FormatNef1GuidHex16(d.assetGuid, guidHex);
    fprintf(stderr,
            "{\"ok\":false,\"stage\":%u,\"code\":%u,\"assetGuid\":\"%s\",\"emitterId\":%u,"
            "\"badValue\":%u,\"table\":\"%s\",\"row\":%u,\"byteOffset\":%u,\"fieldPath\":\"%s\",\"message\":\"%s\"}\n",
            static_cast<unsigned>(d.stage), static_cast<unsigned>(d.code), guidHex, d.emitterId, d.badValue,
            d.tableName, d.rowIndex, d.byteOffset, d.fieldPath, d.message);
}

} // namespace

// Host-only CLI entry point for P09 Asset Baker (effect-cook.md §1):
//   nova_vfx_cook_cli scan     <source.json> [expectedGuidHex16]
//   nova_vfx_cook_cli compile  <source.json> <output.nbl1> [--tier 0..3] [--variant N] [--test-reflection]
//   nova_vfx_cook_cli readback <input.nbl1>  [expectedSha256Hex]
int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: nova_vfx_cook_cli <scan|compile|readback> <input> [args...]\n");
        return 2;
    }

    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();
    const StringView op(argv[1], strlen(argv[1]));

    Array<uint8_t> inputBytes;
    if (!ReadWholeFile(argv[2], alloc, inputBytes)) {
        fprintf(stderr, "{\"ok\":false,\"message\":\"failed to read input file\"}\n");
        return 3;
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

    if (op == StringView("compile")) {
        if (argc < 4) {
            fprintf(stderr, "{\"ok\":false,\"message\":\"compile requires output path\"}\n");
            return 2;
        }
        Nef1CompileRequest req{};
        req.useDefaultTestReflection = true;
        req.verifyRoundTrip = true;
        for (int i = 4; i < argc; ++i) {
            const StringView arg(argv[i], strlen(argv[i]));
            if (arg == StringView("--tier") && i + 1 < argc) {
                req.qualityTier = static_cast<uint8_t>(strtoul(argv[++i], nullptr, 10));
            } else if (arg == StringView("--variant") && i + 1 < argc) {
                req.variant = static_cast<uint32_t>(strtoul(argv[++i], nullptr, 10));
            } else if (arg == StringView("--test-reflection")) {
                req.useDefaultTestReflection = true;
            }
        }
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

    fprintf(stderr, "{\"ok\":false,\"message\":\"unknown operation\"}\n");
    return 2;
}
