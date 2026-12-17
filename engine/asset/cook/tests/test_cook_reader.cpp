#include "cooked_bundle.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::asset::cook;
unsigned checks = 0;

void Check(bool ok, const char* text, int line) {
    ++checks;
    if (!ok) {
        fprintf(stderr, "reader line %d failed %s\n", line, text);
        exit(1);
    }
}
#define NOVA_CHECK(x) Check(bool(x), #x, __LINE__)
template <class T> T Must(Result<T> result, int line) {
    ++checks;
    if (!result) {
        const auto e = result.GetError();
        fprintf(stderr, "reader line %d error %u at %u %.*s\n", line, unsigned(e.code), e.position,
                int(e.message.Size()), e.message.Data());
        exit(1);
    }
    return std::move(result.Value());
}
#define NOVA_GET(x) Must((x), __LINE__)

Array<uint8_t> Read(AllocatorContext allocator, const char* name) {
    FILE* file = fopen(name, "rb");
    if (!file) {
        fprintf(stderr, "cannot open %s\n", name);
    }
    NOVA_CHECK(file);
    NOVA_CHECK(fseek(file, 0, SEEK_END) == 0);
    long bytes = ftell(file);
    NOVA_CHECK(bytes > 0 && bytes <= 32 * 1024 * 1024 && fseek(file, 0, SEEK_SET) == 0);
    Array<uint8_t> data(allocator);
    NOVA_CHECK(data.Reserve(size_t(bytes)));
    for (long i = 0; i < bytes; ++i) {
        if (!data.TryEmplaceBack()) {
            NOVA_CHECK(false);
        }
    }
    NOVA_CHECK(fread(data.Data(), 1, size_t(bytes), file) == size_t(bytes));
    NOVA_CHECK(fclose(file) == 0);
    return data;
}
void CheckAtlas(Array<uint8_t>& data) {
    const auto atlas = NOVA_GET(AtlasView::Parse(data.AsSpan()));
    NOVA_CHECK(atlas.Width() == 7 && atlas.Height() == 4 && atlas.Count() == 2 && atlas.Premultiplied());
    const auto tile = NOVA_GET(atlas.Find(1));
    NOVA_CHECK(tile.x == 1 && tile.y == 1 && tile.width == 2 && tile.height == 2);
    NOVA_CHECK(tile.uv.position.ApproxEquals({1.0f / 7, 0.25f}) && tile.uv.size.ApproxEquals({2.0f / 7, 0.5f}));
    const auto star = NOVA_GET(atlas.Find(2));
    NOVA_CHECK(star.x == 5 && star.y == 1 && !atlas.Find(3));
    const uint8_t pixel[] = {100, 50, 25, 128};
    NOVA_CHECK(!memcmp(atlas.Pixels().Data() + 32, pixel, 4));
    NOVA_CHECK(atlas.Pixels()[0] == 0 && atlas.Pixels()[43] == 0 && atlas.Pixels()[47] == 0);
    NOVA_CHECK(!AtlasView::Parse({data.Data(), data.Size() - 1}));
    data.Data()[24] = 7;
    NOVA_CHECK(!AtlasView::Parse(data.AsSpan()));
    data.Data()[24] = 1;
    data.Data()[40] = 4;
    NOVA_CHECK(!AtlasView::Parse(data.AsSpan()));
    data.Data()[40] = 5;
}
void CheckPrefab(Array<uint8_t>& data) {
    const auto prefab = NOVA_GET(PrefabView::Parse(data.AsSpan()));
    NOVA_CHECK(prefab.Base() == 5 && prefab.Version() == 2 && prefab.Count() == 4);
    const auto speed = NOVA_GET(prefab.Find(101));
    NOVA_CHECK(speed.overridden && NOVA_GET(speed.Integer()) == 42 && !speed.Text());
    const auto name = NOVA_GET(prefab.Find(102));
    NOVA_CHECK(!name.overridden && NOVA_GET(name.Text()) == "jump");
    NOVA_CHECK(NOVA_GET(NOVA_GET(prefab.Find(103)).Number()) == 1.25);
    NOVA_CHECK(NOVA_GET(NOVA_GET(prefab.Find(104)).Boolean()));
    NOVA_CHECK(!prefab.Find(105) && !PrefabView::Parse({data.Data(), data.Size() - 1}));
    data.Data()[30] = 255;
    NOVA_CHECK(!PrefabView::Parse(data.AsSpan()));
}
void Run(AllocatorContext allocator, StringView profile, unsigned expected) {
    const auto index = Read(allocator, "cooked_manifest.json");
    const StringView json{reinterpret_cast<const char*>(index.Data()), index.Size()};
    NOVA_CHECK(!CookedBundle::Parse(allocator, {json.Data(), json.Size() - 2}));
    auto bundle = NOVA_GET(CookedBundle::Parse(allocator, json));
    NOVA_CHECK(bundle.Profile() == profile && bundle.Entries().Size() == expected && !bundle.Find(100));
    if (expected > 256) {
        NOVA_CHECK(index.Size() > 1024 * 1024);
        for (const char* file : {"duplicate.json", "oversize.json", "overcount.json", "forward.json"}) {
            const auto invalid = Read(allocator, file);
            const StringView bad{reinterpret_cast<const char*>(invalid.Data()), invalid.Size()};
            NOVA_CHECK(!CookedBundle::Parse(allocator, bad));
        }
    }
    NOVA_CHECK(bundle.Find(8) && bundle.Find(8)->count == 2 && bundle.Find(8)->dependencies[1] == 6);
    {
        const uint64_t root8[] = {8};
        auto closure = NOVA_GET(bundle.CollectClosure(allocator, {root8, 1}, 64));
        NOVA_CHECK(closure.Size() == 7);
        // Every dependency must precede its dependent in the returned closure.
        for (size_t i = 0; i < closure.Size(); ++i) {
            const auto& e = bundle.Entries()[closure.Data()[i]];
            for (uint32_t d = 0; d < e.count; ++d) {
                bool foundBefore = false;
                for (size_t j = 0; j < i; ++j) {
                    if (bundle.Entries()[closure.Data()[j]].guid == e.dependencies[d]) {
                        foundBefore = true;
                        break;
                    }
                }
                NOVA_CHECK(foundBefore);
            }
        }
        // Runtime capacity pre-check MUST reject over-capacity without truncation!
        NOVA_CHECK(bundle.CollectClosure(allocator, {root8, 1}, 6).Code() == ErrorCode::OutOfCapacity);
        const uint64_t missingRoot[] = {0x9999ull};
        NOVA_CHECK(bundle.CollectClosure(allocator, {missingRoot, 1}, 64).Code() == ErrorCode::NotFound);
    }
    uint64_t fingerprint = Fnv1a64(index.Data(), index.Size());
    for (size_t i = 0; i < bundle.Entries().Size(); ++i) {
        const auto& entry = bundle.Entries()[i];
        NOVA_CHECK(bundle.Find(entry.guid) == &entry);
        char path[128];
        int length = snprintf(path, sizeof(path), "versions/%.*s/%016llx.bin", int(bundle.Tree().Size()),
                              bundle.Tree().Data(), static_cast<unsigned long long>(entry.guid));
        NOVA_CHECK(length > 0 && size_t(length) < sizeof(path));
        auto data = Read(allocator, path);
        NOVA_CHECK(bundle.Verify(entry.guid, data.AsSpan()));
        fingerprint = Mix64(fingerprint ^ Fnv1a64(data.Data(), data.Size()));
        data.Data()[0] ^= 1;
        NOVA_CHECK(!bundle.Verify(entry.guid, data.AsSpan()));
        data.Data()[0] ^= 1;
        if (entry.guid == 3) {
            CheckAtlas(data);
        }
        if (entry.guid == 6) {
            CheckPrefab(data);
        }
    }
    printf("tree=%.*s fingerprint=%016llx\n", int(bundle.Tree().Size()), bundle.Tree().Data(),
           static_cast<unsigned long long>(fingerprint));
}
} // namespace
int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) {
        return 2;
    }
    HeapAllocator heap;
    const unsigned expected = argc == 3 ? unsigned(strtoul(argv[2], nullptr, 10)) : 8u;
    Run(heap.Context(), argv[1], expected);
    NOVA_CHECK(!heap.ActiveCount() && !heap.ActiveBytes() && !heap.InvalidDeallocationCount() &&
               !heap.CrossContextDeallocationCount());
    printf("NOVA_COOK_READER profile=%s checks=%u assets=%u pixel=100,50,25,128 field101=42 leaks=0\n", argv[1],
           checks, expected);
    return 0;
}
