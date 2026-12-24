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
            const auto nrg = COOK_GET(Nrg1View::Parse(data.AsSpan()));
            COOK_CHECK(nrg.Width() > 0u && nrg.Height() > 0u);
            COOK_CHECK(nrg.Pixels().Size() == size_t(nrg.Width()) * size_t(nrg.Height()) * 4u);
            fp = Mix64(fp ^ (uint64_t(nrg.Width()) | (uint64_t(nrg.Height()) << 16u)));
            COOK_CHECK(!Nrg1View::Parse({data.Data(), data.Size() - 1u}));
            ++outTamperRejects;
            if (nrg.Width() > 1u) {
                COOK_CHECK(!Nrg1View::Parse(data.AsSpan(), uint32_t(nrg.Width() - 1u)));
                ++outTamperRejects;
            }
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

    // Real-bundle CollectClosure dependency-first & capacity guard checks.
    {
        const uint64_t roots[2] = {0x40ull, 0x41ull};
        auto closure = COOK_GET(bundle.CollectClosure(alloc, {roots, 2u}, expectedCount));
        COOK_CHECK(closure.Size() >= 15u && closure.Size() <= expectedCount);
        for (size_t c = 0u; c < closure.Size(); ++c) {
            fp = Mix64(fp ^ uint64_t(closure[c] + 1u));
        }
        // Capacity too small must reject with OutOfCapacity without truncation.
        COOK_CHECK(bundle.CollectClosure(alloc, {roots, 2u}, 1u).Code() == ErrorCode::OutOfCapacity);
        COOK_CHECK(bundle.CollectClosure(alloc, {roots, 2u}, 0u).Code() == ErrorCode::InvalidArgument);
        const uint64_t badRoot[1] = {0xdeadbeefull};
        COOK_CHECK(bundle.CollectClosure(alloc, {badRoot, 1u}, expectedCount).Code() == ErrorCode::NotFound);
        outTamperRejects += 3u;
    }

    // Move semantics on CookedBundle clear moved-from state cleanly.
    {
        auto moved = COOK_GET(CookedBundle::Parse(alloc, json));
        CookedBundle movedCtor(std::move(moved));
        COOK_CHECK(moved.Profile().IsEmpty() && moved.Tree().IsEmpty() && moved.Entries().IsEmpty() &&
                   moved.Find(0x40ull) == nullptr);
        COOK_CHECK(movedCtor.Profile() == expectedProfile && movedCtor.Entries().Size() == expectedCount);
        CookedBundle movedAssign;
        movedAssign = std::move(movedCtor);
        COOK_CHECK(movedCtor.Profile().IsEmpty() && movedCtor.Tree().IsEmpty() && movedCtor.Entries().IsEmpty());
        COOK_CHECK(movedAssign.Profile() == expectedProfile && movedAssign.Entries().Size() == expectedCount);
    }

    // Corrupt NRG1 / NBL1 / NAT2 / NPF1 structural rejection matrix.
    {
        auto pushU16 = [](Array<uint8_t>& dst, uint16_t v) {
            COOK_CHECK(dst.TryPushBack(uint8_t(v & 0xffu)));
            COOK_CHECK(dst.TryPushBack(uint8_t((v >> 8u) & 0xffu)));
        };
        auto pushU32 = [](Array<uint8_t>& dst, uint32_t v) {
            for (unsigned i = 0u; i < 4u; ++i) {
                COOK_CHECK(dst.TryPushBack(uint8_t((v >> (8u * i)) & 0xffu)));
            }
        };
        auto pushU64 = [](Array<uint8_t>& dst, uint64_t v) {
            for (unsigned i = 0u; i < 8u; ++i) {
                COOK_CHECK(dst.TryPushBack(uint8_t((v >> (8u * i)) & 0xffu)));
            }
        };
        auto writeU16 = [](Array<uint8_t>& dst, size_t off, uint16_t v) {
            dst.Data()[off + 0u] = uint8_t(v & 0xffu);
            dst.Data()[off + 1u] = uint8_t((v >> 8u) & 0xffu);
        };
        auto writeU32 = [](Array<uint8_t>& dst, size_t off, uint32_t v) {
            for (unsigned i = 0u; i < 4u; ++i) {
                dst.Data()[off + i] = uint8_t((v >> (8u * i)) & 0xffu);
            }
        };
        auto writeU64 = [](Array<uint8_t>& dst, size_t off, uint64_t v) {
            for (unsigned i = 0u; i < 8u; ++i) {
                dst.Data()[off + i] = uint8_t((v >> (8u * i)) & 0xffu);
            }
        };
        auto clone = [&](Span<const uint8_t> src) {
            Array<uint8_t> copy(alloc);
            COOK_CHECK(copy.Reserve(src.Size()));
            for (size_t i = 0u; i < src.Size(); ++i) {
                COOK_CHECK(copy.TryPushBack(src[i]));
            }
            return copy;
        };

        // 1) NRG1 negative matrix
        {
            Array<uint8_t> nrg(alloc);
            COOK_CHECK(nrg.Reserve(8u + 2u * 2u * 4u));
            const uint8_t hdr[4] = {'N', 'R', 'G', '1'};
            for (uint8_t b : hdr) {
                COOK_CHECK(nrg.TryPushBack(b));
            }
            pushU16(nrg, 2u);
            pushU16(nrg, 2u);
            for (size_t i = 0u; i < 16u; ++i) {
                COOK_CHECK(nrg.TryPushBack(uint8_t(i + 1u)));
            }
            const auto okNrg = COOK_GET(Nrg1View::Parse(nrg.AsSpan()));
            COOK_CHECK(okNrg.Width() == 2u && okNrg.Height() == 2u && okNrg.Pixels().Size() == 16u);

            // Invalid limits, empty/short, bad magic, zero dims, overflow dims, truncated, trailing byte
            COOK_CHECK(!Nrg1View::Parse(nrg.AsSpan(), 0u));
            COOK_CHECK(!Nrg1View::Parse(nrg.AsSpan(), Nrg1View::kMaxDimension + 1u));
            COOK_CHECK(!Nrg1View::Parse(nrg.AsSpan(), 1u));
            COOK_CHECK(!Nrg1View::Parse({}));
            COOK_CHECK(!Nrg1View::Parse({nrg.Data(), 7u}));
            COOK_CHECK(!Nrg1View::Parse({nrg.Data(), nrg.Size() - 1u}));
            outTamperRejects += 6u;

            {
                auto bad = clone(nrg.AsSpan());
                bad.Data()[3] = '2';
                COOK_CHECK(!Nrg1View::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nrg.AsSpan());
                writeU16(bad, 4u, 0u);
                COOK_CHECK(!Nrg1View::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nrg.AsSpan());
                writeU16(bad, 6u, 0u);
                COOK_CHECK(!Nrg1View::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nrg.AsSpan());
                writeU16(bad, 4u, 65535u);
                writeU16(bad, 6u, 65535u);
                COOK_CHECK(!Nrg1View::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nrg.AsSpan());
                COOK_CHECK(bad.Reserve(bad.Size() + 1u) && bad.TryPushBack(0u));
                COOK_CHECK(!Nrg1View::Parse(bad.AsSpan()));
            }
            outTamperRejects += 5u;
        }

        // 2) NBL1 positive & negative matrix
        {
            const uint8_t validNbl[7] = {'N', 'B', 'L', '1', 0x11, 0x22, 0x33};
            const auto body = COOK_GET(UnwrapNbl1({validNbl, 7u}));
            COOK_CHECK(body.Size() == 3u && body[0] == 0x11 && body[2] == 0x33);

            COOK_CHECK(!UnwrapNbl1({}));
            COOK_CHECK(!UnwrapNbl1({validNbl, 3u}));
            COOK_CHECK(!UnwrapNbl1({validNbl, 4u})); // empty body rejected
            const uint8_t badMagic[7] = {'N', 'B', 'L', '2', 1, 2, 3};
            COOK_CHECK(!UnwrapNbl1({badMagic, 7u}));
            outTamperRejects += 4u;
        }

        // 3) NAT2 multi-page positive & full negative matrix
        {
            const uint32_t page0Bytes = 8u * 8u * 4u;
            const uint32_t page1Bytes = 10u * 10u * 4u;
            const uint32_t pixelStart = 20u + 2u * 16u + 2u * 20u; // 92
            Array<uint8_t> nat2(alloc);
            COOK_CHECK(nat2.Reserve(size_t(pixelStart) + page0Bytes + page1Bytes));
            const uint8_t magic[4] = {'N', 'A', 'T', '2'};
            for (uint8_t b : magic) {
                COOK_CHECK(nat2.TryPushBack(b));
            }
            pushU32(nat2, 3u); // premultiplied + extruded
            pushU32(nat2, 2u); // pageCount
            pushU32(nat2, 2u); // tileCount
            pushU32(nat2, 0u); // reserved
            // Page 0 (8x8)
            pushU16(nat2, 8u);
            pushU16(nat2, 8u);
            pushU32(nat2, pixelStart);
            pushU32(nat2, page0Bytes);
            pushU32(nat2, 0u);
            // Page 1 (10x10)
            pushU16(nat2, 10u);
            pushU16(nat2, 10u);
            pushU32(nat2, pixelStart + page0Bytes);
            pushU32(nat2, page1Bytes);
            pushU32(nat2, 0u);
            // Tile 0 (guid=10, page 0, (1,1,2,2))
            pushU64(nat2, 10ull);
            pushU16(nat2, 1u);
            pushU16(nat2, 1u);
            pushU16(nat2, 2u);
            pushU16(nat2, 2u);
            pushU16(nat2, 0u);
            pushU16(nat2, 0u);
            // Tile 1 (guid=20, page 1, (2,2,3,3))
            pushU64(nat2, 20ull);
            pushU16(nat2, 2u);
            pushU16(nat2, 2u);
            pushU16(nat2, 3u);
            pushU16(nat2, 3u);
            pushU16(nat2, 1u);
            pushU16(nat2, 0u);
            for (uint32_t i = 0u; i < page0Bytes + page1Bytes; ++i) {
                COOK_CHECK(nat2.TryPushBack(uint8_t((i * 7u + 3u) & 0xffu)));
            }

            const auto okAtlas = COOK_GET(AtlasView::Parse(nat2.AsSpan()));
            COOK_CHECK(okAtlas.Premultiplied() && okAtlas.Extruded() && okAtlas.PageCount() == 2u &&
                       okAtlas.Count() == 2u);
            const auto p0 = COOK_GET(okAtlas.Page(0u));
            const auto p1 = COOK_GET(okAtlas.Page(1u));
            COOK_CHECK(p0.width == 8u && p0.height == 8u && p0.pixels.Size() == page0Bytes);
            COOK_CHECK(p1.width == 10u && p1.height == 10u && p1.pixels.Size() == page1Bytes);
            COOK_CHECK(!okAtlas.Page(2u));
            COOK_CHECK(COOK_GET(okAtlas.TileAt(0u)).page == 0u && COOK_GET(okAtlas.TileAt(1u)).page == 1u);
            COOK_CHECK(!okAtlas.TileAt(2u));
            COOK_CHECK(COOK_GET(okAtlas.Find(20ull)).width == 3u);
            COOK_CHECK(okAtlas.Find(99ull).Code() == ErrorCode::NotFound);

            // Corrupt NAT2 cases
            COOK_CHECK(!AtlasView::Parse({nat2.Data(), 19u}));
            COOK_CHECK(!AtlasView::Parse({nat2.Data(), nat2.Size() - 1u}));
            outTamperRejects += 2u;

            {
                auto bad = clone(nat2.AsSpan());
                bad.Data()[3] = '3';
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU32(bad, 4u, 4u); // invalid flags
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU32(bad, 16u, 1u); // non-zero reserved
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU32(bad, 8u, 0u); // pageCount == 0
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU32(bad, 8u, AtlasView::kMaxPages + 1u); // pageCount > 64
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU32(bad, 12u, 0u); // tileCount == 0
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU32(bad, 12u, AtlasView::kMaxTiles + 1u); // tileCount > 4096
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU32(bad, 20u + 12u, 1u); // page 0 non-zero reserved
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU16(bad, 20u, 2u); // page 0 width < 3
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU32(bad, 20u + 4u, pixelStart + 4u); // page 0 offset gap
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU32(bad, 20u + 8u, page0Bytes - 4u); // page 0 byte count mismatch
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU16(bad, 52u + 16u, 2u); // tile 0 pageIdx out of range
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU16(bad, 52u + 18u, 1u); // tile 0 non-zero reserved
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU64(bad, 72u, 10ull); // duplicate GUID
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU16(bad, 52u + 8u, 0u); // tile missing 1px left border
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                writeU16(bad, 52u + 12u, 7u); // tx + tw == pw (missing 1px right border)
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                // Two tiles on page 0 without 2px inter-tile padding
                auto bad = clone(nat2.AsSpan());
                writeU16(bad, 72u + 8u, 3u);
                writeU16(bad, 72u + 10u, 1u);
                writeU16(bad, 72u + 12u, 2u);
                writeU16(bad, 72u + 14u, 2u);
                writeU16(bad, 72u + 16u, 0u);
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(nat2.AsSpan());
                COOK_CHECK(bad.Reserve(bad.Size() + 1u) && bad.TryPushBack(0u));
                COOK_CHECK(!AtlasView::Parse(bad.AsSpan()));
            }
            outTamperRejects += 18u;
        }

        // 4) NPF1 full positive & corrupt matrix
        {
            Array<uint8_t> npf(alloc);
            // 4 fields: Boolean(1), Integer(2), Number(3), Text(4)
            COOK_CHECK(npf.Reserve(20u + (14u + 1u) + (14u + 8u) + (14u + 8u) + (14u + 4u)));
            const uint8_t magic[4] = {'N', 'P', 'F', '1'};
            for (uint8_t b : magic) {
                COOK_CHECK(npf.TryPushBack(b));
            }
            pushU64(npf, 0x30ull); // base
            pushU32(npf, 2u);      // version
            pushU32(npf, 4u);      // count
            // Field 1: Boolean = true (offset 20, value at 34)
            pushU64(npf, 1ull);
            COOK_CHECK(npf.TryPushBack(1u) && npf.TryPushBack(0u));
            pushU32(npf, 1u);
            COOK_CHECK(npf.TryPushBack(1u));
            // Field 2: Integer = -7 (offset 35, value at 49)
            pushU64(npf, 2ull);
            COOK_CHECK(npf.TryPushBack(2u) && npf.TryPushBack(1u));
            pushU32(npf, 8u);
            pushU64(npf, uint64_t(-7ll));
            // Field 3: Number = 1.5 (offset 57, value at 71)
            pushU64(npf, 3ull);
            COOK_CHECK(npf.TryPushBack(3u) && npf.TryPushBack(0u));
            pushU32(npf, 8u);
            double num = 1.5;
            uint64_t numBits = 0u;
            memcpy(&numBits, &num, sizeof(numBits));
            pushU64(npf, numBits);
            // Field 4: Text = "nova" (offset 79, value at 93)
            pushU64(npf, 4ull);
            COOK_CHECK(npf.TryPushBack(4u) && npf.TryPushBack(0u));
            pushU32(npf, 4u);
            const char txt[4] = {'n', 'o', 'v', 'a'};
            for (char c : txt) {
                COOK_CHECK(npf.TryPushBack(uint8_t(c)));
            }

            const auto okPrefab = COOK_GET(PrefabView::Parse(npf.AsSpan()));
            COOK_CHECK(okPrefab.Base() == 0x30ull && okPrefab.Version() == 2u && okPrefab.Count() == 4u);
            COOK_CHECK(COOK_GET(COOK_GET(okPrefab.Find(1ull)).Boolean()) == true);
            COOK_CHECK(COOK_GET(COOK_GET(okPrefab.Find(2ull)).Integer()) == -7ll);
            COOK_CHECK(COOK_GET(COOK_GET(okPrefab.Find(3ull)).Number()) == 1.5);
            COOK_CHECK(COOK_GET(COOK_GET(okPrefab.Find(4ull)).Text()) == "nova");
            COOK_CHECK(!COOK_GET(okPrefab.Find(4ull)).Integer());
            COOK_CHECK(okPrefab.Find(99ull).Code() == ErrorCode::NotFound);

            COOK_CHECK(!PrefabView::Parse({npf.Data(), 19u}));
            COOK_CHECK(!PrefabView::Parse({npf.Data(), npf.Size() - 1u}));
            outTamperRejects += 2u;

            {
                auto bad = clone(npf.AsSpan());
                bad.Data()[3] = '2';
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                writeU32(bad, 12u, 0u); // version == 0
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                writeU32(bad, 16u, 4097u); // count > 4096
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                writeU64(bad, 4u, 0ull); // base == 0 while field 2 has overridden == 1
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                bad.Data()[20u + 9u] = 2u; // invalid overridden byte
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                bad.Data()[34u] = 2u; // invalid boolean value
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                bad.Data()[35u + 8u] = 5u; // unknown FieldType
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                writeU64(bad, 35u, 1ull); // non-ascending stableFieldId
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                writeU64(bad, 71u, 0x7FF0000000000000ull); // +Inf
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                writeU64(bad, 71u, 0x7FF8000000000001ull); // NaN
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                bad.Data()[93u] = 0xFFu; // invalid UTF-8
                bad.Data()[94u] = 0xFEu;
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                bad.Data()[94u] = 0x00u; // embedded NUL in Text
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            {
                auto bad = clone(npf.AsSpan());
                COOK_CHECK(bad.Reserve(bad.Size() + 1u) && bad.TryPushBack(0u));
                COOK_CHECK(!PrefabView::Parse(bad.AsSpan()));
            }
            outTamperRejects += 13u;
        }
    }

    // Point-by-point N-th OOM sweep on CookedBundle::Parse and CookedBundle::CollectClosure (0 leaks).
    {
        class CookFailingAllocator final : public IAllocator {
        public:
            [[nodiscard]] uint64_t InstanceId() const noexcept override {
                return m_heap.InstanceId();
            }
            [[nodiscard]] void* Allocate(size_t bytes, size_t alignment) noexcept override {
                ++m_attempts;
                if (m_failOnAttempt != 0u && m_attempts == m_failOnAttempt) {
                    ++m_failures;
                    return nullptr;
                }
                return m_heap.Allocate(bytes, alignment);
            }
            [[nodiscard]] bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
                return m_heap.Deallocate(ptr, bytes, alignment);
            }
            void FailOnAttempt(uint64_t n) noexcept {
                m_failOnAttempt = n;
            }
            void AllowAll() noexcept {
                m_failOnAttempt = 0u;
            }
            [[nodiscard]] uint64_t Attempts() const noexcept {
                return m_attempts;
            }
            [[nodiscard]] uint64_t Failures() const noexcept {
                return m_failures;
            }
            [[nodiscard]] bool IsClean() const noexcept {
                return m_heap.ActiveCount() == 0u && m_heap.ActiveBytes() == 0u &&
                       m_heap.InvalidDeallocationCount() == 0u && m_heap.CrossContextDeallocationCount() == 0u;
            }
            [[nodiscard]] AllocatorContext Context() noexcept {
                return MakeAllocatorContext(*this);
            }

        private:
            HeapAllocator m_heap;
            uint64_t m_attempts = 0u;
            uint64_t m_failures = 0u;
            uint64_t m_failOnAttempt = 0u;
        };

        uint64_t parseAllocs = 0u;
        {
            CookFailingAllocator probe;
            {
                auto parsed = COOK_GET(CookedBundle::Parse(probe.Context(), json));
                COOK_CHECK(parsed.Entries().Size() == expectedCount);
            }
            COOK_CHECK(probe.IsClean());
            parseAllocs = probe.Attempts();
        }
        COOK_CHECK(parseAllocs >= 2u);
        for (uint64_t failAt = 1u; failAt <= parseAllocs; ++failAt) {
            CookFailingAllocator sweep;
            sweep.FailOnAttempt(failAt);
            auto failed = CookedBundle::Parse(sweep.Context(), json);
            COOK_CHECK(failed.Code() == ErrorCode::OutOfMemory && sweep.Failures() == 1u);
            COOK_CHECK(sweep.IsClean());
            // Retry after clearing OOM must succeed cleanly!
            sweep.AllowAll();
            {
                auto ok = COOK_GET(CookedBundle::Parse(sweep.Context(), json));
                COOK_CHECK(ok.Entries().Size() == expectedCount);
            }
            COOK_CHECK(sweep.IsClean());
            ++outTamperRejects;
        }

        const uint64_t roots[2] = {0x40ull, 0x41ull};
        uint64_t closureAllocs = 0u;
        {
            CookFailingAllocator probe;
            {
                auto ord = COOK_GET(bundle.CollectClosure(probe.Context(), {roots, 2u}, expectedCount));
                COOK_CHECK(ord.Size() >= 15u);
            }
            COOK_CHECK(probe.IsClean());
            closureAllocs = probe.Attempts();
        }
        COOK_CHECK(closureAllocs >= 2u);
        for (uint64_t failAt = 1u; failAt <= closureAllocs; ++failAt) {
            CookFailingAllocator sweep;
            sweep.FailOnAttempt(failAt);
            auto failed = bundle.CollectClosure(sweep.Context(), {roots, 2u}, expectedCount);
            COOK_CHECK(failed.Code() == ErrorCode::OutOfMemory && sweep.Failures() == 1u);
            COOK_CHECK(sweep.IsClean());
            sweep.AllowAll();
            {
                auto ok = COOK_GET(bundle.CollectClosure(sweep.Context(), {roots, 2u}, expectedCount));
                COOK_CHECK(ok.Size() >= 15u);
            }
            COOK_CHECK(sweep.IsClean());
            ++outTamperRejects;
        }
        fp = Mix64(fp ^ (parseAllocs * 131u + closureAllocs * 17u));
    }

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
