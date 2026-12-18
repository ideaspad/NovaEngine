#include "cooked_bundle.hpp"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace {
using namespace nova;
using namespace nova::asset::cook;

uint64_t g_checks = 0;

void Check(bool ok, const char* expr, int line) {
    ++g_checks;
    if (!ok) {
        fprintf(stderr, "COOK_STRESS FAIL line %d: %s\n", line, expr);
        exit(1);
    }
}
#define COOK_CHECK(x) Check(bool(x), #x, __LINE__)

template <class T> T Must(Result<T> result, int line) {
    ++g_checks;
    if (!result) {
        const auto err = result.GetError();
        fprintf(stderr, "COOK_STRESS ERR line %d: code=%u pos=%u msg=%.*s\n", line, unsigned(err.code), err.position,
                int(err.message.Size()), err.message.Data());
        exit(1);
    }
    return std::move(result.Value());
}
#define COOK_GET(x) Must((x), __LINE__)

Array<uint8_t> ReadFileBytes(AllocatorContext alloc, const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "COOK_STRESS cannot open: %s\n", path);
    }
    COOK_CHECK(f != nullptr);
    COOK_CHECK(fseek(f, 0, SEEK_END) == 0);
    const long size = ftell(f);
    COOK_CHECK(size > 0 && size <= 8 * 1024 * 1024);
    COOK_CHECK(fseek(f, 0, SEEK_SET) == 0);
    Array<uint8_t> out(alloc);
    COOK_CHECK(out.Reserve(size_t(size)));
    for (long i = 0; i < size; ++i) {
        COOK_CHECK(out.TryPushBack(0));
    }
    COOK_CHECK(fread(out.Data(), 1, size_t(size), f) == size_t(size));
    COOK_CHECK(fclose(f) == 0);
    return out;
}

uint32_t RunCookVerification(AllocatorContext alloc, StringView expectedProfile, uint32_t expectedCount,
                             uint64_t& outFingerprint, uint32_t& outTamperRejects) {
    const auto manifestBytes = ReadFileBytes(alloc, "cooked_manifest.json");
    const StringView json{reinterpret_cast<const char*>(manifestBytes.Data()), manifestBytes.Size()};

    // Reject truncated and mutated manifest negative cases.
    COOK_CHECK(!CookedBundle::Parse(alloc, {json.Data(), json.Size() - 2}));
    COOK_CHECK(!CookedBundle::Parse(alloc, {json.Data(), json.Size() / 2}));
    ++outTamperRejects;
    ++outTamperRejects;

    auto bundle = COOK_GET(CookedBundle::Parse(alloc, json));
    COOK_CHECK(bundle.Profile() == expectedProfile);
    COOK_CHECK(bundle.Entries().Size() == expectedCount);
    COOK_CHECK(bundle.Find(0xdeadbeefull) == nullptr);

    uint64_t fp = Fnv1a64(manifestBytes.Data(), manifestBytes.Size());
    uint32_t atlasesChecked = 0;
    uint32_t prefabsChecked = 0;
    uint32_t texturesChecked = 0;

    for (size_t i = 0; i < bundle.Entries().Size(); ++i) {
        const auto& entry = bundle.Entries()[i];
        char relPath[160];
        const int len = snprintf(relPath, sizeof(relPath), "versions/%.*s/%016llx.bin", int(bundle.Tree().Size()),
                                 bundle.Tree().Data(), static_cast<unsigned long long>(entry.guid));
        COOK_CHECK(len > 0 && size_t(len) < sizeof(relPath));

        auto data = ReadFileBytes(alloc, relPath);
        COOK_CHECK(bundle.Verify(entry.guid, data.AsSpan()));
        fp = Mix64(fp ^ entry.guid);
        fp = Mix64(fp ^ Fnv1a64(data.Data(), data.Size()));

        // Verify single-byte corruption at first, middle, and last byte is rejected!
        const size_t probeOffsets[3] = {0, data.Size() / 2, data.Size() - 1};
        for (size_t off : probeOffsets) {
            data.Data()[off] ^= 0x5Au;
            COOK_CHECK(!bundle.Verify(entry.guid, data.AsSpan()));
            data.Data()[off] ^= 0x5Au;
            ++outTamperRejects;
        }
        // Truncated by 1 byte must also be rejected!
        if (data.Size() > 1) {
            COOK_CHECK(!bundle.Verify(entry.guid, {data.Data(), data.Size() - 1}));
            ++outTamperRejects;
        }
        // Re-verify intact artifact after restoring.
        COOK_CHECK(bundle.Verify(entry.guid, data.AsSpan()));

        if (entry.kind == Kind::Texture) {
            ++texturesChecked;
        } else if (entry.kind == Kind::Atlas) {
            const auto atlas = COOK_GET(AtlasView::Parse(data.AsSpan()));
            COOK_CHECK(atlas.Count() == entry.count && atlas.Width() >= 3 && atlas.Height() >= 3);
            const auto deps = bundle.Dependencies(entry);
            for (size_t d = 0; d < deps.Size(); ++d) {
                const auto tile = COOK_GET(atlas.Find(deps[d]));
                COOK_CHECK(tile.width > 0 && tile.height > 0);
                COOK_CHECK(tile.uv.size.x > 0.0f && tile.uv.size.y > 0.0f);
                fp = Mix64(fp ^ (uint64_t(tile.x) | (uint64_t(tile.y) << 16) | (uint64_t(tile.width) << 32) |
                                 (uint64_t(tile.height) << 48)));
            }
            COOK_CHECK(!AtlasView::Parse({data.Data(), data.Size() - 1}));
            ++outTamperRejects;
            ++atlasesChecked;
        } else if (entry.kind == Kind::Prefab) {
            const auto prefab = COOK_GET(PrefabView::Parse(data.AsSpan()));
            COOK_CHECK(prefab.Version() >= 1 && prefab.Count() >= 1);
            fp = Mix64(fp ^ (prefab.Base() ^ (uint64_t(prefab.Version()) << 32) ^ prefab.Count()));
            if (entry.guid == 0x31u) {
                // hero_variant: base=0x30, overridden field 101 == 999
                COOK_CHECK(prefab.Base() == 0x30u);
                const auto f101 = COOK_GET(prefab.Find(101));
                COOK_CHECK(f101.overridden && COOK_GET(f101.Integer()) == 999);
            } else if (entry.guid == 0x32u) {
                // enemy_variant: base=0x30, overridden field 102 == "patrol"
                COOK_CHECK(prefab.Base() == 0x30u);
                const auto f102 = COOK_GET(prefab.Find(102));
                COOK_CHECK(f102.overridden && COOK_GET(f102.Text()) == "patrol");
            }
            COOK_CHECK(!PrefabView::Parse({data.Data(), data.Size() - 1}));
            ++outTamperRejects;
            ++prefabsChecked;
        }
    }

    COOK_CHECK(texturesChecked == 6 && atlasesChecked == 4 && prefabsChecked == 4);
    outFingerprint = fp;
    printf("COOK_STRESS_TREE tree=%.*s\n", int(bundle.Tree().Size()), bundle.Tree().Data());
    return uint32_t(bundle.Entries().Size());
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <profile> <expected_asset_count>\n", argv[0]);
        return 2;
    }
    const StringView profile(argv[1]);
    const uint32_t expectedCount = uint32_t(strtoul(argv[2], nullptr, 10));
    uint64_t fingerprint = 0;
    uint32_t tamperRejects = 0;

    HeapAllocator heap;
    const uint32_t count = RunCookVerification(heap.Context(), profile, expectedCount, fingerprint, tamperRejects);

    COOK_CHECK(heap.ActiveCount() == 0);
    COOK_CHECK(heap.ActiveBytes() == 0);
    COOK_CHECK(heap.InvalidDeallocationCount() == 0);
    COOK_CHECK(heap.CrossContextDeallocationCount() == 0);

    printf("COOK_STRESS_PASS profile=%s assets=%u tamper_rejects=%u checks=%llu fingerprint=%016llx leaks=0\n", argv[1],
           count, tamperRejects, static_cast<unsigned long long>(g_checks),
           static_cast<unsigned long long>(fingerprint));
    return 0;
}
