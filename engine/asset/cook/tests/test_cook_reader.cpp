#include "cooked_bundle.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {
using namespace nova;
using namespace nova::asset::cook;
unsigned checks = 0;

static_assert(sizeof(Entry) <= 96, "CookedBundle::Entry must use CSR edge table without inline dependencies[64]");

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

void PushU16(Array<uint8_t>& out, uint16_t v) {
    NOVA_CHECK(out.TryPushBack(uint8_t(v & 0xFFu)) && out.TryPushBack(uint8_t((v >> 8u) & 0xFFu)));
}
void PushU32(Array<uint8_t>& out, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) {
        NOVA_CHECK(out.TryPushBack(uint8_t((v >> (8u * i)) & 0xFFu)));
    }
}
void PushU64(Array<uint8_t>& out, uint64_t v) {
    for (unsigned i = 0; i < 8; ++i) {
        NOVA_CHECK(out.TryPushBack(uint8_t((v >> (8u * i)) & 0xFFu)));
    }
}

void CheckLargeNat1AndMultiPageNat2(AllocatorContext allocator) {
    // 1) Lift 64-tile hard limit: build a valid 128-tile NAT1 atlas (16x8 grid of 2x2 tiles with 2px pitch=4 -> 64x32).
    {
        constexpr uint16_t kGridCols = 16;
        constexpr uint16_t kGridRows = 8;
        constexpr uint32_t kTiles = kGridCols * kGridRows; // 128 > 64!
        constexpr uint16_t kW = kGridCols * 4;             // 64
        constexpr uint16_t kH = kGridRows * 4;             // 32
        Array<uint8_t> nat1(allocator);
        NOVA_CHECK(nat1.Reserve(16u + kTiles * 16u + uint32_t(kW) * kH * 4u));
        const char magic[4] = {'N', 'A', 'T', '1'};
        for (char c : magic) {
            NOVA_CHECK(nat1.TryPushBack(uint8_t(c)));
        }
        PushU16(nat1, kW);
        PushU16(nat1, kH);
        PushU32(nat1, 1u); // premultiplied = true
        PushU32(nat1, kTiles);
        for (uint32_t i = 0; i < kTiles; ++i) {
            const uint16_t col = uint16_t(i % kGridCols);
            const uint16_t row = uint16_t(i / kGridCols);
            PushU64(nat1, 1000u + uint64_t(i) * 3u);
            PushU16(nat1, uint16_t(1u + col * 4u));
            PushU16(nat1, uint16_t(1u + row * 4u));
            PushU16(nat1, 2u);
            PushU16(nat1, 2u);
        }
        for (uint32_t i = 0; i < uint32_t(kW) * kH * 4u; ++i) {
            NOVA_CHECK(nat1.TryPushBack(uint8_t(i & 0xFFu)));
        }
        const auto atlas = NOVA_GET(AtlasView::Parse(nat1.AsSpan()));
        NOVA_CHECK(atlas.Count() == kTiles && atlas.PageCount() == 1u && atlas.Premultiplied() && !atlas.Extruded());
        for (uint32_t i = 0; i < kTiles; ++i) {
            const uint64_t g = 1000u + uint64_t(i) * 3u;
            const auto tile = NOVA_GET(atlas.Find(g));
            const uint16_t col = uint16_t(i % kGridCols);
            const uint16_t row = uint16_t(i / kGridCols);
            NOVA_CHECK(tile.guid == g && tile.page == 0u && tile.x == 1u + col * 4u && tile.y == 1u + row * 4u &&
                       tile.width == 2u && tile.height == 2u);
            NOVA_CHECK(tile.uv.position.ApproxEquals({float(tile.x) / kW, float(tile.y) / kH}) &&
                       tile.uv.size.ApproxEquals({2.0f / kW, 2.0f / kH}));
            NOVA_CHECK(!atlas.Find(g + 1u));
        }
        NOVA_CHECK(!atlas.Find(0u) && !atlas.Find(999u) && !atlas.Find(999999u));
    }

    // 2) Multi-page NAT2 atlas with premultiplied + extruded flags and O(log N) lookup across pages.
    {
        const uint32_t page0Off = 20u + 2u * 16u + 3u * 20u; // 112
        const uint32_t page0Bytes = 8u * 4u * 4u;            // 128
        const uint32_t page1Off = page0Off + page0Bytes;     // 240
        const uint32_t page1Bytes = 6u * 6u * 4u;            // 144
        Array<uint8_t> nat2(allocator);
        NOVA_CHECK(nat2.Reserve(page1Off + page1Bytes));
        const char magic[4] = {'N', 'A', 'T', '2'};
        for (char c : magic) {
            NOVA_CHECK(nat2.TryPushBack(uint8_t(c)));
        }
        PushU32(nat2, 3u); // premultiplied | extruded
        PushU32(nat2, 2u); // pageCount
        PushU32(nat2, 3u); // tileCount
        PushU32(nat2, 0u); // reserved
        // Page 0: 8x4
        PushU16(nat2, 8u);
        PushU16(nat2, 4u);
        PushU32(nat2, page0Off);
        PushU32(nat2, page0Bytes);
        PushU32(nat2, 0u);
        // Page 1: 6x6
        PushU16(nat2, 6u);
        PushU16(nat2, 6u);
        PushU32(nat2, page1Off);
        PushU32(nat2, page1Bytes);
        PushU32(nat2, 0u);
        // Tile 0 (guid 10, page 0, at 1,1 size 2x2)
        PushU64(nat2, 10u);
        PushU16(nat2, 1u);
        PushU16(nat2, 1u);
        PushU16(nat2, 2u);
        PushU16(nat2, 2u);
        PushU16(nat2, 0u);
        PushU16(nat2, 0u);
        // Tile 1 (guid 20, page 1, at 1,1 size 4x4)
        PushU64(nat2, 20u);
        PushU16(nat2, 1u);
        PushU16(nat2, 1u);
        PushU16(nat2, 4u);
        PushU16(nat2, 4u);
        PushU16(nat2, 1u);
        PushU16(nat2, 0u);
        // Tile 2 (guid 30, page 0, at 5,1 size 2x2)
        PushU64(nat2, 30u);
        PushU16(nat2, 5u);
        PushU16(nat2, 1u);
        PushU16(nat2, 2u);
        PushU16(nat2, 2u);
        PushU16(nat2, 0u);
        PushU16(nat2, 0u);
        for (uint32_t i = 0; i < page0Bytes; ++i) {
            NOVA_CHECK(nat2.TryPushBack(uint8_t(0xA0u)));
        }
        for (uint32_t i = 0; i < page1Bytes; ++i) {
            NOVA_CHECK(nat2.TryPushBack(uint8_t(0xB0u)));
        }

        const auto atlas = NOVA_GET(AtlasView::Parse(nat2.AsSpan()));
        NOVA_CHECK(atlas.PageCount() == 2u && atlas.Count() == 3u && atlas.Premultiplied() && atlas.Extruded());
        NOVA_CHECK(atlas.Width() == 8u && atlas.Height() == 4u && atlas.Pixels().Size() == page0Bytes);
        const auto p0 = NOVA_GET(atlas.Page(0u));
        const auto p1 = NOVA_GET(atlas.Page(1u));
        NOVA_CHECK(p0.width == 8u && p0.height == 4u && p0.pixels[0] == 0xA0u);
        NOVA_CHECK(p1.width == 6u && p1.height == 6u && p1.pixels[0] == 0xB0u);
        NOVA_CHECK(!atlas.Page(2u));
        const auto t1 = NOVA_GET(atlas.Find(20u));
        NOVA_CHECK(t1.page == 1u && t1.uv.position.ApproxEquals({1.0f / 6.0f, 1.0f / 6.0f}) &&
                   t1.uv.size.ApproxEquals({4.0f / 6.0f, 4.0f / 6.0f}));
        const auto t2 = NOVA_GET(atlas.Find(30u));
        NOVA_CHECK(t2.page == 0u && t2.uv.position.ApproxEquals({5.0f / 8.0f, 1.0f / 4.0f}));
        NOVA_CHECK(!atlas.Find(25u));
        // Negative: truncated NAT2 and out-of-range pageIndex rejected.
        NOVA_CHECK(!AtlasView::Parse({nat2.Data(), nat2.Size() - 1u}));
        nat2.Data()[20u + 32u + 16u] = 2u; // bad pageIndex=2 on tile 0
        NOVA_CHECK(!AtlasView::Parse(nat2.AsSpan()));
    }
}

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
    CheckLargeNat1AndMultiPageNat2(allocator);
    auto index = Read(allocator, "cooked_manifest.json");
    const StringView json{reinterpret_cast<const char*>(index.Data()), index.Size()};
    NOVA_CHECK(!CookedBundle::Parse(allocator, {json.Data(), json.Size() - 2}));
    auto bundle = NOVA_GET(CookedBundle::Parse(allocator, json));
    NOVA_CHECK(bundle.Profile() == profile && bundle.Entries().Size() == expected && !bundle.Find(100));
    // Keep lengths and all asset rows intact. A family or substring match must not accept an unknown target.
    const size_t profileStart = size_t(bundle.Profile().Data() - json.Data());
    index.Data()[profileStart] ^= 0x20u;
    NOVA_CHECK(!CookedBundle::Parse(allocator, json));
    index.Data()[profileStart] ^= 0x20u;
    if (expected > 256) {
        NOVA_CHECK(index.Size() > 1024 * 1024);
        for (const char* file : {"duplicate.json", "oversize.json", "overcount.json", "forward.json"}) {
            const auto invalid = Read(allocator, file);
            const StringView bad{reinterpret_cast<const char*>(invalid.Data()), invalid.Size()};
            NOVA_CHECK(!CookedBundle::Parse(allocator, bad));
        }
    }
    const Entry* e8 = bundle.Find(8);
    NOVA_CHECK(e8 && e8->count == 2 && bundle.Dependencies(*e8).Size() == 2 && bundle.Dependencies(*e8)[1] == 6);
    {
        const uint64_t root8[] = {8};
        auto closure = NOVA_GET(bundle.CollectClosure(allocator, {root8, 1}, 64));
        NOVA_CHECK(closure.Size() == 7);
        // Every dependency must precede its dependent in the returned closure.
        for (size_t i = 0; i < closure.Size(); ++i) {
            const auto& e = bundle.Entries()[closure.Data()[i]];
            const auto deps = bundle.Dependencies(e);
            for (size_t d = 0; d < deps.Size(); ++d) {
                bool foundBefore = false;
                for (size_t j = 0; j < i; ++j) {
                    if (bundle.Entries()[closure.Data()[j]].guid == deps[d]) {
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
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0) {
        HeapAllocator heap;
        CheckLargeNat1AndMultiPageNat2(heap.Context());
        NOVA_CHECK(!heap.ActiveCount() && !heap.ActiveBytes() && !heap.InvalidDeallocationCount() &&
                   !heap.CrossContextDeallocationCount());
        printf("NOVA_COOK_READER_SELF_TEST checks=%u leaks=0\n", checks);
        return 0;
    }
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
