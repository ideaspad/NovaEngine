#if defined(_MSC_VER) && !defined(_CRT_SECURE_NO_WARNINGS)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "cooked_bundle.hpp"

#include <limits.h>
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
void CheckLargeNat1AndMultiPageNat2(AllocatorContext allocator);

void PushU64(Array<uint8_t>& out, uint64_t v) {
    for (unsigned i = 0; i < 8; ++i) {
        NOVA_CHECK(out.TryPushBack(uint8_t((v >> (8u * i)) & 0xFFu)));
    }
}
void WriteU16At(uint8_t* dst, uint16_t v) {
    dst[0] = uint8_t(v & 0xFFu);
    dst[1] = uint8_t((v >> 8u) & 0xFFu);
}
void WriteU32At(uint8_t* dst, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) {
        dst[i] = uint8_t((v >> (8u * i)) & 0xFFu);
    }
}
void WriteU64At(uint8_t* dst, uint64_t v) {
    for (unsigned i = 0; i < 8; ++i) {
        dst[i] = uint8_t((v >> (8u * i)) & 0xFFu);
    }
}

uint32_t TestRotR32(uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32u - n));
}
void ComputeSha256Hex(Bytes bytes, char outHex[65]) noexcept {
    static constexpr uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};
    uint32_t state[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                         0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    const uint64_t bits = uint64_t(bytes.Size()) * 8ull;
    const size_t padded = (bytes.Size() + 72u) & ~size_t(63u);
    for (size_t block = 0; block < padded; block += 64u) {
        uint32_t w[64]{};
        for (unsigned i = 0; i < 64u; ++i) {
            const size_t at = block + i;
            uint8_t byte = 0;
            if (at < bytes.Size()) {
                byte = bytes[at];
            } else if (at == bytes.Size()) {
                byte = 0x80u;
            } else if (at >= padded - 8u) {
                byte = uint8_t(bits >> (8u * (padded - at - 1u)));
            }
            w[i / 4u] |= uint32_t(byte) << (24u - 8u * (i % 4u));
        }
        for (unsigned i = 16u; i < 64u; ++i) {
            const uint32_t x = w[i - 15u];
            const uint32_t y = w[i - 2u];
            w[i] = w[i - 16u] + (TestRotR32(x, 7u) ^ TestRotR32(x, 18u) ^ (x >> 3u)) + w[i - 7u] +
                   (TestRotR32(y, 17u) ^ TestRotR32(y, 19u) ^ (y >> 10u));
        }
        uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint32_t e = state[4], f = state[5], g = state[6], h = state[7];
        for (unsigned i = 0; i < 64u; ++i) {
            const uint32_t u =
                h + (TestRotR32(e, 6u) ^ TestRotR32(e, 11u) ^ TestRotR32(e, 25u)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            const uint32_t v =
                (TestRotR32(a, 2u) ^ TestRotR32(a, 13u) ^ TestRotR32(a, 22u)) + ((a & b) ^ (b & c) ^ (a & c));
            h = g;
            g = f;
            f = e;
            e = d + u;
            d = c;
            c = b;
            b = a;
            a = u + v;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
        state[4] += e;
        state[5] += f;
        state[6] += g;
        state[7] += h;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    for (unsigned i = 0; i < 64u; ++i) {
        outHex[i] = kHex[(state[i / 8u] >> (28u - 4u * (i % 8u))) & 15u];
    }
    outHex[64] = '\0';
}

struct CountingFailAllocator final : IAllocator {
    explicit CountingFailAllocator(AllocatorContext backingCtx) : backing(backingCtx) {}
    AllocatorContext backing;
    uint64_t id = NextAllocatorInstanceId();
    uint32_t failAfter = UINT32_MAX;
    uint32_t allocCount = 0;
    uint32_t activeCount = 0;
    size_t activeBytes = 0;

    void* Allocate(size_t bytes, size_t alignment) noexcept override {
        if (allocCount >= failAfter) {
            return nullptr;
        }
        void* ptr = backing.AllocateRaw(bytes, alignment);
        if (ptr) {
            ++allocCount;
            ++activeCount;
            activeBytes += bytes;
        }
        return ptr;
    }
    bool Deallocate(void* ptr, size_t bytes, size_t alignment) noexcept override {
        if (!backing.DeallocateRaw(ptr, bytes, alignment)) {
            return false;
        }
        --activeCount;
        activeBytes -= bytes;
        return true;
    }
    uint64_t InstanceId() const noexcept override {
        return id;
    }
};

Array<uint8_t> MakeValidNrg1(AllocatorContext allocator, uint16_t w, uint16_t h, uint8_t seed) {
    Array<uint8_t> buf(allocator);
    const size_t pixelBytes = size_t(w) * size_t(h) * 4u;
    NOVA_CHECK(buf.Reserve(8u + pixelBytes));
    const char magic[4] = {'N', 'R', 'G', '1'};
    for (char c : magic) {
        NOVA_CHECK(buf.TryPushBack(uint8_t(c)));
    }
    PushU16(buf, w);
    PushU16(buf, h);
    for (size_t i = 0; i < pixelBytes; ++i) {
        NOVA_CHECK(buf.TryPushBack(uint8_t((seed + i) & 0xFFu)));
    }
    return buf;
}

Array<uint8_t> MakeValidNat1(AllocatorContext allocator) {
    // 7x4 NAT1 with 2 non-overlapping tiles: guid 1 at (1,1,2,2) and guid 2 at (5,1,1,2) (2px gap).
    Array<uint8_t> buf(allocator);
    NOVA_CHECK(buf.Reserve(16u + 2u * 16u + 7u * 4u * 4u));
    const char magic[4] = {'N', 'A', 'T', '1'};
    for (char c : magic) {
        NOVA_CHECK(buf.TryPushBack(uint8_t(c)));
    }
    PushU16(buf, 7u);
    PushU16(buf, 4u);
    PushU32(buf, 1u); // premultiplied
    PushU32(buf, 2u); // tileCount
    // Tile 0: guid=1, (1,1) 2x2
    PushU64(buf, 1u);
    PushU16(buf, 1u);
    PushU16(buf, 1u);
    PushU16(buf, 2u);
    PushU16(buf, 2u);
    // Tile 1: guid=2, (5,1) 1x2
    PushU64(buf, 2u);
    PushU16(buf, 5u);
    PushU16(buf, 1u);
    PushU16(buf, 1u);
    PushU16(buf, 2u);
    for (uint32_t i = 0; i < 7u * 4u * 4u; ++i) {
        NOVA_CHECK(buf.TryPushBack(uint8_t(i & 0xFFu)));
    }
    return buf;
}

Array<uint8_t> MakeValidNat2(AllocatorContext allocator) {
    const uint32_t page0Off = 20u + 2u * 16u + 2u * 20u; // 92
    const uint32_t page0Bytes = 4u * 4u * 4u;            // 64
    const uint32_t page1Off = page0Off + page0Bytes;     // 156
    const uint32_t page1Bytes = 4u * 4u * 4u;            // 64
    Array<uint8_t> buf(allocator);
    NOVA_CHECK(buf.Reserve(page1Off + page1Bytes));
    const char magic[4] = {'N', 'A', 'T', '2'};
    for (char c : magic) {
        NOVA_CHECK(buf.TryPushBack(uint8_t(c)));
    }
    PushU32(buf, 3u); // premultiplied | extruded
    PushU32(buf, 2u); // pageCount
    PushU32(buf, 2u); // tileCount
    PushU32(buf, 0u); // reserved
    // Page 0
    PushU16(buf, 4u);
    PushU16(buf, 4u);
    PushU32(buf, page0Off);
    PushU32(buf, page0Bytes);
    PushU32(buf, 0u);
    // Page 1
    PushU16(buf, 4u);
    PushU16(buf, 4u);
    PushU32(buf, page1Off);
    PushU32(buf, page1Bytes);
    PushU32(buf, 0u);
    // Tile 0 on page 0 at (1,1) 2x2
    PushU64(buf, 10u);
    PushU16(buf, 1u);
    PushU16(buf, 1u);
    PushU16(buf, 2u);
    PushU16(buf, 2u);
    PushU16(buf, 0u);
    PushU16(buf, 0u);
    // Tile 1 on page 1 at identical (1,1) 2x2 -> legal because different pages!
    PushU64(buf, 20u);
    PushU16(buf, 1u);
    PushU16(buf, 1u);
    PushU16(buf, 2u);
    PushU16(buf, 2u);
    PushU16(buf, 1u);
    PushU16(buf, 0u);
    for (uint32_t i = 0; i < page0Bytes + page1Bytes; ++i) {
        NOVA_CHECK(buf.TryPushBack(uint8_t(i & 0xFFu)));
    }
    return buf;
}

Array<uint8_t> MakeValidNpf1(AllocatorContext allocator, uint64_t baseGuid, bool overriddenBool) {
    Array<uint8_t> buf(allocator);
    NOVA_CHECK(buf.Reserve(128u));
    const char magic[4] = {'N', 'P', 'F', '1'};
    for (char c : magic) {
        NOVA_CHECK(buf.TryPushBack(uint8_t(c)));
    }
    PushU64(buf, baseGuid);
    PushU32(buf, 1u); // version
    PushU32(buf, 4u); // fieldCount
    // Field 10: Boolean
    PushU64(buf, 10u);
    NOVA_CHECK(buf.TryPushBack(1u));
    NOVA_CHECK(buf.TryPushBack(overriddenBool ? 1u : 0u));
    PushU32(buf, 1u);
    NOVA_CHECK(buf.TryPushBack(1u));
    // Field 20: Integer (-42)
    PushU64(buf, 20u);
    NOVA_CHECK(buf.TryPushBack(2u));
    NOVA_CHECK(buf.TryPushBack(0u));
    PushU32(buf, 8u);
    PushU64(buf, uint64_t(int64_t(-42)));
    // Field 30: Number (1.5)
    PushU64(buf, 30u);
    NOVA_CHECK(buf.TryPushBack(3u));
    NOVA_CHECK(buf.TryPushBack(0u));
    PushU32(buf, 8u);
    const double d = 1.5;
    uint64_t dBits = 0;
    memcpy(&dBits, &d, sizeof(dBits));
    PushU64(buf, dBits);
    // Field 40: Text ("ok")
    PushU64(buf, 40u);
    NOVA_CHECK(buf.TryPushBack(4u));
    NOVA_CHECK(buf.TryPushBack(0u));
    PushU32(buf, 2u);
    NOVA_CHECK(buf.TryPushBack(uint8_t('o')) && buf.TryPushBack(uint8_t('k')));
    return buf;
}

void CheckNrg1AndNbl1Boundaries(AllocatorContext allocator) {
    // 1) NRG1: null/empty and every truncated header length 0..7 bytes.
    NOVA_CHECK(!Nrg1View::Parse({}));
    NOVA_CHECK(!Nrg1View::Parse({nullptr, 16u}));
    auto valid = MakeValidNrg1(allocator, 2u, 3u, 0x10u);
    const auto parsed = NOVA_GET(Nrg1View::Parse(valid.AsSpan()));
    NOVA_CHECK(parsed.Width() == 2u && parsed.Height() == 3u && parsed.Pixels().Size() == 24u &&
               parsed.Pixels()[0] == 0x10u);
    for (size_t cut = 0; cut < valid.Size(); ++cut) {
        NOVA_CHECK(!Nrg1View::Parse({valid.Data(), cut}));
    }
    // Trailing byte rejected.
    Array<uint8_t> extra(allocator);
    NOVA_CHECK(extra.Reserve(valid.Size() + 1u));
    for (size_t i = 0; i < valid.Size(); ++i) {
        NOVA_CHECK(extra.TryPushBack(valid[i]));
    }
    NOVA_CHECK(extra.TryPushBack(0u));
    NOVA_CHECK(!Nrg1View::Parse(extra.AsSpan()));

    // Bad magic, zero width/height, over-max dimension, and 65535x65535 integer overflow stress.
    {
        uint8_t hdr[12] = {'N', 'R', 'G', '2', 1, 0, 1, 0, 0, 0, 0, 0};
        NOVA_CHECK(!Nrg1View::Parse({hdr, sizeof(hdr)}));
        hdr[3] = '1';
        NOVA_CHECK(Nrg1View::Parse({hdr, sizeof(hdr)}).IsOk());
        NOVA_CHECK(!Nrg1View::Parse({hdr, sizeof(hdr)}, 0u));
        NOVA_CHECK(!Nrg1View::Parse({hdr, sizeof(hdr)}, 4097u));
        WriteU16At(hdr + 4u, 0u);
        WriteU16At(hdr + 6u, 1u);
        NOVA_CHECK(!Nrg1View::Parse({hdr, 8u}));
        WriteU16At(hdr + 4u, 1u);
        WriteU16At(hdr + 6u, 0u);
        NOVA_CHECK(!Nrg1View::Parse({hdr, 8u}));
        WriteU16At(hdr + 4u, 4097u);
        WriteU16At(hdr + 6u, 1u);
        NOVA_CHECK(!Nrg1View::Parse({hdr, sizeof(hdr)}));
        WriteU16At(hdr + 4u, 65535u);
        WriteU16At(hdr + 6u, 65535u);
        NOVA_CHECK(!Nrg1View::Parse({hdr, sizeof(hdr)}));
        // Custom smaller maxDimension rejects 2x3.
        NOVA_CHECK(!Nrg1View::Parse(valid.AsSpan(), 2u));
        NOVA_CHECK(Nrg1View::Parse(valid.AsSpan(), 3u).IsOk());
    }

    // 2) NBL1 envelope: null, 0..4 truncated/empty-body, bad magic, valid unwrap.
    NOVA_CHECK(!UnwrapNbl1({}));
    NOVA_CHECK(!UnwrapNbl1({nullptr, 8u}));
    const uint8_t nblGood[7] = {'N', 'B', 'L', '1', 0xAAu, 0xBBu, 0xCCu};
    for (size_t cut = 0; cut <= 4u; ++cut) {
        NOVA_CHECK(!UnwrapNbl1({nblGood, cut}));
    }
    const auto body = NOVA_GET(UnwrapNbl1({nblGood, sizeof(nblGood)}));
    NOVA_CHECK(body.Size() == 3u && body[0] == 0xAAu && body[2] == 0xCCu);
    const uint8_t nblBad[7] = {'N', 'B', 'L', '2', 1, 2, 3};
    NOVA_CHECK(!UnwrapNbl1({nblBad, sizeof(nblBad)}));
}

void CheckAtlasFuzzAndBoundaries(AllocatorContext allocator) {
    // Default-constructed AtlasView must be cleanly empty and safe.
    {
        AtlasView empty;
        NOVA_CHECK(empty.Count() == 0u && empty.PageCount() == 0u && empty.Width() == 0u && empty.Height() == 0u);
        NOVA_CHECK(!empty.Find(1u) && !empty.TileAt(0u) && !empty.Page(0u));
    }
    NOVA_CHECK(!AtlasView::Parse({}));
    NOVA_CHECK(!AtlasView::Parse({nullptr, 64u}));

    // 1) NAT1 exhaustive header/table/pixel truncation + overflow + overlap + GUID order checks.
    {
        auto nat1 = MakeValidNat1(allocator);
        NOVA_CHECK(AtlasView::Parse(nat1.AsSpan()).IsOk());
        // Every prefix truncation 0..header+tables+pixels-1 must fail cleanly.
        for (size_t cut = 0; cut < nat1.Size(); ++cut) {
            NOVA_CHECK(!AtlasView::Parse({nat1.Data(), cut}));
        }
        // Trailing byte must fail.
        Array<uint8_t> padded(allocator);
        NOVA_CHECK(padded.Reserve(nat1.Size() + 1u));
        for (size_t i = 0; i < nat1.Size(); ++i) {
            NOVA_CHECK(padded.TryPushBack(nat1[i]));
        }
        NOVA_CHECK(padded.TryPushBack(0u));
        NOVA_CHECK(!AtlasView::Parse(padded.AsSpan()));

        auto mutateReject = [&](auto fn) {
            Array<uint8_t> copy(allocator);
            NOVA_CHECK(copy.Reserve(nat1.Size()));
            for (size_t i = 0; i < nat1.Size(); ++i) {
                NOVA_CHECK(copy.TryPushBack(nat1[i]));
            }
            fn(copy.Data());
            NOVA_CHECK(!AtlasView::Parse(copy.AsSpan()));
        };
        mutateReject([](uint8_t* p) { p[3] = '0'; });                       // bad magic
        mutateReject([](uint8_t* p) { WriteU16At(p + 4u, 2u); });          // width < 3
        mutateReject([](uint8_t* p) { WriteU16At(p + 6u, 2u); });          // height < 3
        mutateReject([](uint8_t* p) { WriteU16At(p + 4u, 4097u); });       // width > 4096
        mutateReject([](uint8_t* p) { WriteU16At(p + 4u, 65535u); WriteU16At(p + 6u, 65535u); }); // w*h*4 overflow
        mutateReject([](uint8_t* p) { WriteU32At(p + 8u, 2u); });          // premul > 1
        mutateReject([](uint8_t* p) { WriteU32At(p + 8u, UINT32_MAX); });  // premul = UINT32_MAX
        mutateReject([](uint8_t* p) { WriteU32At(p + 12u, 0u); });         // count = 0
        mutateReject([](uint8_t* p) { WriteU32At(p + 12u, 4097u); });      // count > kMaxTiles
        mutateReject([](uint8_t* p) { WriteU32At(p + 12u, UINT32_MAX); }); // count * 16 overflow
        mutateReject([](uint8_t* p) { WriteU64At(p + 16u, 0u); });         // tile 0 guid == 0
        mutateReject([](uint8_t* p) { WriteU64At(p + 32u, 1u); });         // duplicate tile guid
        mutateReject([](uint8_t* p) { WriteU64At(p + 16u, 5u); WriteU64At(p + 32u, 4u); }); // unsorted guids
        mutateReject([](uint8_t* p) { WriteU16At(p + 24u, 0u); });         // tx == 0 (no 1px border)
        mutateReject([](uint8_t* p) { WriteU16At(p + 26u, 0u); });         // ty == 0
        mutateReject([](uint8_t* p) { WriteU16At(p + 28u, 0u); });         // tw == 0
        mutateReject([](uint8_t* p) { WriteU16At(p + 30u, 0u); });         // th == 0
        mutateReject([](uint8_t* p) { WriteU16At(p + 24u, 65535u); WriteU16At(p + 28u, 65535u); }); // tx+tw u16 wrap
        mutateReject([](uint8_t* p) { WriteU16At(p + 40u, 4u); });         // 1px gap between tiles (< 2px padding)
        mutateReject([](uint8_t* p) { WriteU16At(p + 40u, 2u); });         // directly overlapping tiles
        mutateReject([](uint8_t* p) { WriteU16At(p + 40u, 6u); });         // tx + tw == width (no right border)
    }

    // 2) NAT2 exhaustive truncation (0..full-1, including 16..19!), overlapping/out-of-order page ranges, wraparound.
    {
        auto nat2 = MakeValidNat2(allocator);
        const auto ok = NOVA_GET(AtlasView::Parse(nat2.AsSpan()));
        NOVA_CHECK(ok.PageCount() == 2u && ok.Count() == 2u);
        NOVA_CHECK(NOVA_GET(ok.Find(10u)).page == 0u && NOVA_GET(ok.Find(20u)).page == 1u);
        for (size_t cut = 0; cut < nat2.Size(); ++cut) {
            NOVA_CHECK(!AtlasView::Parse({nat2.Data(), cut}));
        }
        auto mutateReject = [&](auto fn) {
            Array<uint8_t> copy(allocator);
            NOVA_CHECK(copy.Reserve(nat2.Size()));
            for (size_t i = 0; i < nat2.Size(); ++i) {
                NOVA_CHECK(copy.TryPushBack(nat2[i]));
            }
            fn(copy.Data());
            NOVA_CHECK(!AtlasView::Parse(copy.AsSpan()));
        };
        const uint32_t page0Off = 92u;
        const uint32_t page1Off = 156u;
        mutateReject([](uint8_t* p) { WriteU32At(p + 4u, 4u); });                 // invalid flags bit
        mutateReject([](uint8_t* p) { WriteU32At(p + 4u, UINT32_MAX); });         // invalid flags
        mutateReject([](uint8_t* p) { WriteU32At(p + 8u, 0u); });                 // pageCount = 0
        mutateReject([](uint8_t* p) { WriteU32At(p + 8u, 65u); });                // pageCount > kMaxPages
        mutateReject([](uint8_t* p) { WriteU32At(p + 8u, UINT32_MAX); });         // pageCount * 16 overflow
        mutateReject([](uint8_t* p) { WriteU32At(p + 12u, 0u); });                // tileCount = 0
        mutateReject([](uint8_t* p) { WriteU32At(p + 12u, 4097u); });             // tileCount > kMaxTiles
        mutateReject([](uint8_t* p) { WriteU32At(p + 12u, UINT32_MAX); });        // tileCount * 20 overflow
        mutateReject([](uint8_t* p) { WriteU32At(p + 16u, 1u); });                // header reserved != 0
        mutateReject([](uint8_t* p) { WriteU32At(p + 20u + 12u, 1u); });          // page 0 reserved != 0
        mutateReject([](uint8_t* p) { WriteU16At(p + 20u, 2u); });                // page 0 width < 3
        mutateReject([](uint8_t* p) { WriteU16At(p + 20u, 4097u); });             // page 0 width > 4096
        mutateReject([&](uint8_t* p) { WriteU32At(p + 36u + 4u, page0Off); });    // page 1 overlaps page 0!
        mutateReject([](uint8_t* p) { WriteU32At(p + 36u + 4u, 0u); });           // page 1 overlaps header!
        mutateReject([&](uint8_t* p) { WriteU32At(p + 36u + 4u, page1Off + 4u); }); // gap + out-of-bounds
        mutateReject([&](uint8_t* p) {
            WriteU32At(p + 20u + 4u, page1Off);
            WriteU32At(p + 36u + 4u, page0Off);
        });                                                                       // swapped/out-of-order pages
        mutateReject([](uint8_t* p) { WriteU32At(p + 36u + 4u, 0xFFFFFFF0u); });  // u32 offset + len wraparound
        mutateReject([](uint8_t* p) { WriteU32At(p + 20u + 8u, 60u); });          // page 0 byteLen != 4*w*h
        mutateReject([](uint8_t* p) { WriteU16At(p + 52u + 16u, 2u); });          // tile 0 pageIdx out of range
        mutateReject([](uint8_t* p) { WriteU16At(p + 52u + 18u, 1u); });          // tile 0 reserved != 0
        mutateReject([](uint8_t* p) { WriteU16At(p + 72u + 16u, 0u); });          // move tile 1 onto page 0 -> overlap!
    }
}

void CheckPrefabFuzzAndBoundaries(AllocatorContext allocator) {
    {
        PrefabView empty;
        NOVA_CHECK(empty.Count() == 0u && empty.Base() == 0u && empty.Version() == 0u && !empty.Find(1u));
    }
    NOVA_CHECK(!PrefabView::Parse({}));
    NOVA_CHECK(!PrefabView::Parse({nullptr, 32u}));

    // Valid 0-field prefab accepted, 1 trailing byte rejected.
    {
        uint8_t zero[21] = {'N', 'P', 'F', '1'};
        WriteU64At(zero + 4u, 0u);
        WriteU32At(zero + 12u, 1u);
        WriteU32At(zero + 16u, 0u);
        const auto ok = NOVA_GET(PrefabView::Parse({zero, 20u}));
        NOVA_CHECK(ok.Count() == 0u && ok.Version() == 1u && !ok.Find(10u));
        NOVA_CHECK(!PrefabView::Parse({zero, 21u}));
        for (size_t cut = 0; cut < 20u; ++cut) {
            NOVA_CHECK(!PrefabView::Parse({zero, cut}));
        }
        // Version == 0 rejected.
        WriteU32At(zero + 12u, 0u);
        NOVA_CHECK(!PrefabView::Parse({zero, 20u}));
        // Count > 4096 and UINT32_MAX rejected.
        WriteU32At(zero + 12u, 1u);
        WriteU32At(zero + 16u, 4097u);
        NOVA_CHECK(!PrefabView::Parse({zero, 20u}));
        WriteU32At(zero + 16u, UINT32_MAX);
        NOVA_CHECK(!PrefabView::Parse({zero, 20u}));
    }

    // Full 4-field prefab: every prefix truncation 0..size-1 rejected.
    auto npf = MakeValidNpf1(allocator, 5u, true);
    {
        const auto ok = NOVA_GET(PrefabView::Parse(npf.AsSpan()));
        NOVA_CHECK(ok.Base() == 5u && ok.Count() == 4u);
        NOVA_CHECK(NOVA_GET(NOVA_GET(ok.Find(10u)).Boolean()));
        NOVA_CHECK(NOVA_GET(NOVA_GET(ok.Find(20u)).Integer()) == -42);
        NOVA_CHECK(NOVA_GET(NOVA_GET(ok.Find(30u)).Number()) == 1.5);
        NOVA_CHECK(NOVA_GET(NOVA_GET(ok.Find(40u)).Text()) == "ok");
        NOVA_CHECK(!ok.Find(15u) && !ok.Find(0u) && !ok.Find(999u));
        for (size_t cut = 0; cut < npf.Size(); ++cut) {
            NOVA_CHECK(!PrefabView::Parse({npf.Data(), cut}));
        }
    }

    // Specific field corruption cases: u32 length wrap, NaN/Inf/sNaN, embedded NUL, invalid UTF-8, overridden w/o base.
    auto makeSingleField = [&](uint64_t base, uint64_t id, uint8_t type, uint8_t over, Bytes val, uint32_t declaredLen) {
        Array<uint8_t> b(allocator);
        NOVA_CHECK(b.Reserve(20u + 14u + val.Size()));
        const char magic[4] = {'N', 'P', 'F', '1'};
        for (char c : magic) {
            NOVA_CHECK(b.TryPushBack(uint8_t(c)));
        }
        PushU64(b, base);
        PushU32(b, 1u);
        PushU32(b, 1u);
        PushU64(b, id);
        NOVA_CHECK(b.TryPushBack(type));
        NOVA_CHECK(b.TryPushBack(over));
        PushU32(b, declaredLen);
        for (size_t i = 0; i < val.Size(); ++i) {
            NOVA_CHECK(b.TryPushBack(val[i]));
        }
        return b;
    };
    const uint8_t b1[1] = {1u};
    const uint8_t bBad[1] = {2u};
    const uint8_t b8[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 1u, 1u, {b1, 1u}, 1u).AsSpan()));          // overridden w/o base
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(5u, 1u, 1u, 2u, {b1, 1u}, 1u).AsSpan()));          // overridden > 1
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 0u, 1u, 0u, {b1, 1u}, 1u).AsSpan()));          // fieldId == 0
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 0u, 0u, {b1, 1u}, 1u).AsSpan()));          // type == 0
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 5u, 0u, {b1, 1u}, 1u).AsSpan()));          // type == 5
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 1u, 0u, {bBad, 1u}, 1u).AsSpan()));        // bool value == 2
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 1u, 0u, {b8, 2u}, 2u).AsSpan()));          // bool len == 2
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 2u, 0u, {b8, 4u}, 4u).AsSpan()));          // int len == 4
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 4u, 0u, {b1, 1u}, UINT32_MAX).AsSpan()));  // u32 len wrap!
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 4u, 0u, {b1, 1u}, 2u).AsSpan()));          // len past end
    // Non-finite IEEE-754 doubles: +Inf, -Inf, qNaN, sNaN.
    const uint64_t badDoubles[4] = {0x7FF0000000000000ull, 0xFFF0000000000000ull, 0x7FF8000000000000ull,
                                    0x7FF0000000000001ull};
    for (uint64_t bits : badDoubles) {
        uint8_t raw[8];
        WriteU64At(raw, bits);
        NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 3u, 0u, {raw, 8u}, 8u).AsSpan()));
    }
    // Invalid UTF-8 & embedded NUL in Text field.
    const uint8_t textNul[3] = {'a', 0x00u, 'b'};
    const uint8_t textOverlong[2] = {0xC0u, 0x80u};
    const uint8_t textSurrogate[3] = {0xEDu, 0xA0u, 0x80u};
    const uint8_t textTrunc[2] = {0xE2u, 0x82u};
    const uint8_t textOor[4] = {0xF4u, 0x90u, 0x80u, 0x80u};
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 4u, 0u, {textNul, sizeof(textNul)}, sizeof(textNul)).AsSpan()));
    NOVA_CHECK(!PrefabView::Parse(
        makeSingleField(0u, 1u, 4u, 0u, {textOverlong, sizeof(textOverlong)}, sizeof(textOverlong)).AsSpan()));
    NOVA_CHECK(!PrefabView::Parse(
        makeSingleField(0u, 1u, 4u, 0u, {textSurrogate, sizeof(textSurrogate)}, sizeof(textSurrogate)).AsSpan()));
    NOVA_CHECK(!PrefabView::Parse(
        makeSingleField(0u, 1u, 4u, 0u, {textTrunc, sizeof(textTrunc)}, sizeof(textTrunc)).AsSpan()));
    NOVA_CHECK(!PrefabView::Parse(makeSingleField(0u, 1u, 4u, 0u, {textOor, sizeof(textOor)}, sizeof(textOor)).AsSpan()));
}

String BuildManifestJson(AllocatorContext allocator, const char* rowsJson, const char* profile = "web_webgl2",
                         int schema = 1,
                         const char* tree = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef") {
    String out(allocator);
    char tail[192];
    const int n = snprintf(tail, sizeof(tail), "],\"profile\":\"%s\",\"schema\":%d,\"tree\":\"%s\"}\n", profile,
                           schema, tree);
    NOVA_CHECK(n > 0 && size_t(n) < sizeof(tail));
    NOVA_CHECK(out.TryAssign("{\"assets\":[") && out.TryAppend(rowsJson) && out.TryAppend(tail));
    return out;
}

String BuildRowJson(AllocatorContext allocator, uint64_t guid, const char* depsJson, const char* format,
                    const char* type, Bytes payload, uint32_t sizeOverride = 0) {
    char sha[65];
    ComputeSha256Hex(payload, sha);
    const uint32_t sz = sizeOverride ? sizeOverride : uint32_t(payload.Size());
    char buf[512];
    const int n =
        snprintf(buf, sizeof(buf),
                 "{\"dependencies\":[%s],\"format\":\"%s\",\"guid\":\"%016llx\","
                 "\"key\":\"%s\",\"sha256\":\"%s\",\"size\":%u,\"type\":\"%s\"}",
                 depsJson, format, static_cast<unsigned long long>(guid), sha, sha, sz, type);
    NOVA_CHECK(n > 0 && size_t(n) < sizeof(buf));
    String out(allocator);
    NOVA_CHECK(out.TryAssign(buf));
    return out;
}

void CheckCookedBundleBoundariesAndOom(AllocatorContext allocator) {
    // Prepare real artifacts for every Kind.
    auto tex1 = MakeValidNrg1(allocator, 2u, 2u, 0x11u);
    auto tex2 = MakeValidNrg1(allocator, 1u, 2u, 0x22u);
    auto atlasNat1 = MakeValidNat1(allocator);
    auto prefabBase = MakeValidNpf1(allocator, 0u, false);
    auto prefabChild = MakeValidNpf1(allocator, 4u, true);
    const uint8_t matBytes[] = {'{', '"', 's', '"', ':', '1', '}'};
    const uint8_t sceneBytes[] = {'{', '"', 'n', '"', ':', '2', '}'};
    const uint8_t fontBytes[16] = {0x00u, 0x01u, 0x00u, 0x00u, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4};
    const uint8_t rmlBytes[] = {'<', 'r', 'm', 'l', '/', '>'};
    const uint8_t rcssBytes[] = {'a', '{', '}'};
    const uint8_t dasBytes[] = {'d', 'e', 'f', ' ', 'f', '(', ')', '{', '}'};
    const uint8_t blobBytes[] = {0u, 1u, 2u, 255u};

    String rows(allocator);
    NOVA_CHECK(rows.TryAssign(BuildRowJson(allocator, 1u, "", "RGBA8", "Texture", tex1.AsSpan()).View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 2u, "", "RGBA8", "Texture", tex2.AsSpan()).View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 3u, "\"0000000000000001\",\"0000000000000002\"", "RGBA8", "Atlas",
                                           atlasNat1.AsSpan())
                                  .View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 4u, "", "NPF1", "Prefab", prefabBase.AsSpan()).View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(
                   BuildRowJson(allocator, 5u, "\"0000000000000004\"", "NPF1", "Prefab", prefabChild.AsSpan()).View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 6u, "", "JSON", "Material", {matBytes, sizeof(matBytes)}).View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 7u, "\"0000000000000003\",\"0000000000000005\",\"0000000000000006\"",
                                           "JSON", "Scene", {sceneBytes, sizeof(sceneBytes)})
                                  .View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 8u, "", "FONT", "Font", {fontBytes, sizeof(fontBytes)}).View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 9u, "", "RML", "UIDocument", {rmlBytes, sizeof(rmlBytes)}).View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 10u, "", "RCSS", "UIStyle", {rcssBytes, sizeof(rcssBytes)}).View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 11u, "", "DAS", "Script", {dasBytes, sizeof(dasBytes)}).View()));
    NOVA_CHECK(rows.TryAppend(",") &&
               rows.TryAppend(BuildRowJson(allocator, 12u, "", "RAW", "Blob", {blobBytes, sizeof(blobBytes)}).View()));
    const String manifest = BuildManifestJson(allocator, rows.View().Data());

    // 1) Invalid allocator, empty, null, embedded NUL, invalid UTF-8, trailing bytes.
    NOVA_CHECK(!CookedBundle::Parse({}, manifest.View()));
    NOVA_CHECK(!CookedBundle::Parse(allocator, {}));
    NOVA_CHECK(!CookedBundle::Parse(allocator, StringView{"", 0u}));
    {
        String withNul(allocator);
        NOVA_CHECK(withNul.TryAssign(manifest.View()) && withNul.TryAppend(StringView{"\0", 1u}));
        NOVA_CHECK(!CookedBundle::Parse(allocator, withNul.View()));
        String withTrailing(allocator);
        NOVA_CHECK(withTrailing.TryAssign(manifest.View()) && withTrailing.TryAppend("x"));
        NOVA_CHECK(!CookedBundle::Parse(allocator, withTrailing.View()));
        const uint8_t badUtf8[4] = {'{', 0xFFu, 0xFEu, '}'};
        NOVA_CHECK(!CookedBundle::Parse(allocator, {reinterpret_cast<const char*>(badUtf8), sizeof(badUtf8)}));
    }

    // 2) Exhaustive prefix truncation: EVERY 0..manifest.Size()-2 cut must fail cleanly!
    // (Note: manifest ends with '\n', which is optional, so manifest.Size()-1 is valid without '\n').
    for (size_t cut = 0; cut + 1u < manifest.Size(); ++cut) {
        NOVA_CHECK(!CookedBundle::Parse(allocator, {manifest.Data(), cut}));
    }
    NOVA_CHECK(CookedBundle::Parse(allocator, {manifest.Data(), manifest.Size() - 1u}).IsOk());

    // 3) Schema, profile, tree, duplicate GUID, unsorted/duplicate/forward/self deps, size bounds.
    NOVA_CHECK(!CookedBundle::Parse(allocator, BuildManifestJson(allocator, rows.View().Data(), "web_webgl2", 2).View()));
    NOVA_CHECK(!CookedBundle::Parse(allocator, BuildManifestJson(allocator, rows.View().Data(), "unknown_gpu", 1).View()));
    NOVA_CHECK(!CookedBundle::Parse(
        allocator, BuildManifestJson(allocator, rows.View().Data(), "web_webgl2", 1, "not_64_hex").View()));
    {
        const String r1 = BuildRowJson(allocator, 1u, "", "RGBA8", "Texture", tex1.AsSpan());
        // Duplicate GUID
        String dup(allocator);
        NOVA_CHECK(dup.TryAssign(r1.View()) && dup.TryAppend(",") && dup.TryAppend(r1.View()));
        NOVA_CHECK(!CookedBundle::Parse(allocator, BuildManifestJson(allocator, dup.View().Data()).View()));
        // Zero GUID
        const String rZero = BuildRowJson(allocator, 0u, "", "RGBA8", "Texture", tex1.AsSpan());
        NOVA_CHECK(!CookedBundle::Parse(allocator, BuildManifestJson(allocator, rZero.View().Data()).View()));
        // Self dependency
        const String rSelf = BuildRowJson(allocator, 1u, "\"0000000000000001\"", "RGBA8", "Texture", tex1.AsSpan());
        NOVA_CHECK(!CookedBundle::Parse(allocator, BuildManifestJson(allocator, rSelf.View().Data()).View()));
        // Duplicate dependency & unsorted dependency
        const String r2 = BuildRowJson(allocator, 2u, "", "RGBA8", "Texture", tex2.AsSpan());
        const String rDupDep = BuildRowJson(allocator, 3u, "\"0000000000000001\",\"0000000000000001\"", "RAW", "Blob",
                                            {blobBytes, sizeof(blobBytes)});
        const String rUnsorted = BuildRowJson(allocator, 3u, "\"0000000000000002\",\"0000000000000001\"", "RAW", "Blob",
                                              {blobBytes, sizeof(blobBytes)});
        String m1(allocator), m2(allocator);
        NOVA_CHECK(m1.TryAssign(r1.View()) && m1.TryAppend(",") && m1.TryAppend(r2.View()) && m1.TryAppend(",") &&
                   m1.TryAppend(rDupDep.View()));
        NOVA_CHECK(m2.TryAssign(r1.View()) && m2.TryAppend(",") && m2.TryAppend(r2.View()) && m2.TryAppend(",") &&
                   m2.TryAppend(rUnsorted.View()));
        NOVA_CHECK(!CookedBundle::Parse(allocator, BuildManifestJson(allocator, m1.View().Data()).View()));
        NOVA_CHECK(!CookedBundle::Parse(allocator, BuildManifestJson(allocator, m2.View().Data()).View()));
        // Size > 128 MiB rejected
        const String rBig = BuildRowJson(allocator, 1u, "", "RAW", "Blob", {blobBytes, sizeof(blobBytes)},
                                         128u * 1024u * 1024u + 1u);
        NOVA_CHECK(!CookedBundle::Parse(allocator, BuildManifestJson(allocator, rBig.View().Data()).View()));
        // Wrong format for kind rejected
        const String rBadFmt = BuildRowJson(allocator, 1u, "", "JSON", "Texture", tex1.AsSpan());
        NOVA_CHECK(!CookedBundle::Parse(allocator, BuildManifestJson(allocator, rBadFmt.View().Data()).View()));
    }

    // 4) Parse valid bundle, verify all 12 kinds + SHA-256 bit-flips + move-from cleanliness.
    {
        auto bundle = NOVA_GET(CookedBundle::Parse(allocator, manifest.View()));
        NOVA_CHECK(bundle.Entries().Size() == 12u);
        NOVA_CHECK(bundle.Verify(1u, tex1.AsSpan()));
        NOVA_CHECK(bundle.Verify(2u, tex2.AsSpan()));
        NOVA_CHECK(bundle.Verify(3u, atlasNat1.AsSpan()));
        NOVA_CHECK(bundle.Verify(4u, prefabBase.AsSpan()));
        NOVA_CHECK(bundle.Verify(5u, prefabChild.AsSpan()));
        NOVA_CHECK(bundle.Verify(6u, {matBytes, sizeof(matBytes)}));
        NOVA_CHECK(bundle.Verify(7u, {sceneBytes, sizeof(sceneBytes)}));
        NOVA_CHECK(bundle.Verify(8u, {fontBytes, sizeof(fontBytes)}));
        NOVA_CHECK(bundle.Verify(9u, {rmlBytes, sizeof(rmlBytes)}));
        NOVA_CHECK(bundle.Verify(10u, {rcssBytes, sizeof(rcssBytes)}));
        NOVA_CHECK(bundle.Verify(11u, {dasBytes, sizeof(dasBytes)}));
        NOVA_CHECK(bundle.Verify(12u, {blobBytes, sizeof(blobBytes)}));
        // SHA-256 single-bit flip in first, middle, and last byte of tex1 must fail.
        for (size_t off : {size_t(0), tex1.Size() / 2u, tex1.Size() - 1u}) {
            tex1.Data()[off] ^= 0x01u;
            NOVA_CHECK(!bundle.Verify(1u, tex1.AsSpan()));
            tex1.Data()[off] ^= 0x01u;
        }
        NOVA_CHECK(bundle.Verify(1u, tex1.AsSpan()));
        // Moved-from CookedBundle must be cleanly empty!
        CookedBundle moved = std::move(bundle);
        NOVA_CHECK(bundle.Profile().IsEmpty() && bundle.Tree().IsEmpty() && bundle.Entries().IsEmpty() &&
                   bundle.TotalDependencyCount() == 0u && bundle.Find(1u) == nullptr);
        NOVA_CHECK(moved.Entries().Size() == 12u && moved.Find(7u) != nullptr);
    }

    // 5) Valid SHA-256 on structurally corrupt payloads must STILL be rejected by Verify!
    {
        auto checkCorruptVerify = [&](const char* fmt, const char* type, Bytes badPayload) {
            const String row = BuildRowJson(allocator, 1u, "", fmt, type, badPayload);
            const String json = BuildManifestJson(allocator, row.View().Data());
            auto b = NOVA_GET(CookedBundle::Parse(allocator, json.View()));
            NOVA_CHECK(!b.Verify(1u, badPayload));
        };
        const uint8_t jsonNul[4] = {'{', 0x00u, 'a', '}'};
        const uint8_t jsonTrunc[6] = {'{', '"', 'a', '"', ':', '1'};
        const uint8_t jsonCtrl[4] = {'{', 0x07u, 'a', '}'};
        const uint8_t textNul[3] = {'a', 0x00u, 'b'};
        const uint8_t textDel[3] = {'a', 0x7Fu, 'b'};
        const uint8_t fontShort[8] = {0x00u, 0x01u, 0x00u, 0x00u, 0, 0, 0, 0};
        const uint8_t fontBad[12] = {'B', 'A', 'D', '!', 0, 0, 0, 0, 0, 0, 0, 0};
        const uint8_t badNrg1[12] = {'N', 'R', 'G', '1', 0xFFu, 0xFFu, 0xFFu, 0xFFu, 1, 2, 3, 4};
        checkCorruptVerify("JSON", "Material", {jsonNul, sizeof(jsonNul)});
        checkCorruptVerify("JSON", "Material", {jsonTrunc, sizeof(jsonTrunc)});
        checkCorruptVerify("JSON", "Scene", {jsonCtrl, sizeof(jsonCtrl)});
        checkCorruptVerify("DAS", "Script", {textNul, sizeof(textNul)});
        checkCorruptVerify("RML", "UIDocument", {textDel, sizeof(textDel)});
        checkCorruptVerify("RCSS", "UIStyle", {textNul, sizeof(textNul)});
        checkCorruptVerify("FONT", "Font", {fontShort, sizeof(fontShort)});
        checkCorruptVerify("FONT", "Font", {fontBad, sizeof(fontBad)});
        checkCorruptVerify("RGBA8", "Texture", {badNrg1, sizeof(badNrg1)});
    }

    // 6) OOM fault-injection sweep during CookedBundle::Parse and CollectClosure: 0 leaks at every failure point!
    {
        bool parsedEventually = false;
        for (uint32_t failPoint = 0; failPoint < 32u; ++failPoint) {
            CountingFailAllocator fault(allocator);
            fault.failAfter = failPoint;
            auto res = CookedBundle::Parse(MakeAllocatorContext(fault), manifest.View());
            if (res) {
                parsedEventually = true;
                NOVA_CHECK(res.Value().Entries().Size() == 12u);
                // Also sweep CollectClosure OOM!
                const uint64_t root7[] = {7u};
                bool closureEventually = false;
                for (uint32_t cFail = 0; cFail < 16u; ++cFail) {
                    CountingFailAllocator cFault(allocator);
                    cFault.failAfter = cFail;
                    auto cres = res.Value().CollectClosure(MakeAllocatorContext(cFault), {root7, 1u}, 16u);
                    if (cres) {
                        closureEventually = true;
                        NOVA_CHECK(cres.Value().Size() == 7u);
                        cres.Value().Reset();
                        NOVA_CHECK(cFault.activeCount == 0u && cFault.activeBytes == 0u);
                        break;
                    }
                    NOVA_CHECK(cres.Code() == ErrorCode::OutOfMemory);
                    NOVA_CHECK(cFault.activeCount == 0u && cFault.activeBytes == 0u);
                }
                NOVA_CHECK(closureEventually);
                res = Error{ErrorCode::Ok, "", ""};
                NOVA_CHECK(fault.activeCount == 0u && fault.activeBytes == 0u);
                break;
            }
            NOVA_CHECK(res.Code() == ErrorCode::OutOfMemory);
            NOVA_CHECK(fault.activeCount == 0u && fault.activeBytes == 0u);
        }
        NOVA_CHECK(parsedEventually);
    }
}

void CheckDeterministicBinaryFuzz(AllocatorContext allocator) {
    Pcg32 rng(0xC00CF022ull, 0x123456789ABCDEF1ull);
    const auto seedNrg1 = MakeValidNrg1(allocator, 3u, 2u, 0x33u);
    const auto seedNat1 = MakeValidNat1(allocator);
    const auto seedNat2 = MakeValidNat2(allocator);
    const auto seedNpf1 = MakeValidNpf1(allocator, 5u, true);
    const String seedRow = BuildRowJson(allocator, 1u, "", "RGBA8", "Texture", seedNrg1.AsSpan());
    const String seedManifest = BuildManifestJson(allocator, seedRow.View().Data());

    Array<uint8_t> scratch(allocator);
    NOVA_CHECK(scratch.Reserve(1024u));
    auto copyFrom = [&](const uint8_t* src, size_t len) {
        scratch.Clear();
        const size_t n = len < 1024u ? len : 1024u;
        for (size_t i = 0; i < n; ++i) {
            NOVA_CHECK(scratch.TryPushBack(src[i]));
        }
    };
    auto mutateBytes = [&]() {
        if (scratch.IsEmpty()) {
            return;
        }
        const uint32_t mutations = 1u + (rng.NextU32() % 6u);
        for (uint32_t m = 0; m < mutations; ++m) {
            const size_t idx = rng.NextU32() % scratch.Size();
            const uint32_t mode = rng.NextU32() % 4u;
            if (mode == 0u) {
                scratch.Data()[idx] ^= uint8_t(1u << (rng.NextU32() % 8u));
            } else if (mode == 1u) {
                scratch.Data()[idx] = 0xFFu;
            } else if (mode == 2u) {
                scratch.Data()[idx] = 0x00u;
            } else {
                scratch.Data()[idx] = uint8_t(rng.NextU32() & 0xFFu);
            }
        }
    };

    for (uint32_t iter = 0; iter < 512u; ++iter) {
        // 1) Mutated NRG1 & NBL1
        copyFrom(seedNrg1.Data(), seedNrg1.Size());
        mutateBytes();
        const size_t nrgLen = rng.NextU32() % (scratch.Size() + 1u);
        (void)Nrg1View::Parse({scratch.Data(), nrgLen});
        (void)UnwrapNbl1({scratch.Data(), nrgLen});

        // 2) Mutated NAT1 & NAT2
        if ((iter & 1u) == 0u) {
            copyFrom(seedNat1.Data(), seedNat1.Size());
        } else {
            copyFrom(seedNat2.Data(), seedNat2.Size());
        }
        mutateBytes();
        const size_t natLen = rng.NextU32() % (scratch.Size() + 1u);
        if (auto av = AtlasView::Parse({scratch.Data(), natLen})) {
            for (uint32_t pg = 0; pg < av.Value().PageCount(); ++pg) {
                NOVA_CHECK(av.Value().Page(pg).IsOk());
            }
            for (uint32_t t = 0; t < av.Value().Count(); ++t) {
                NOVA_CHECK(av.Value().TileAt(t).IsOk());
            }
        }

        // 3) Mutated NPF1
        copyFrom(seedNpf1.Data(), seedNpf1.Size());
        mutateBytes();
        const size_t npfLen = rng.NextU32() % (scratch.Size() + 1u);
        if (auto pv = PrefabView::Parse({scratch.Data(), npfLen})) {
            (void)pv.Value().Find(10u);
            (void)pv.Value().Find(0u);
        }

        // 4) Mutated CookedBundle JSON (must never crash or leak)
        copyFrom(reinterpret_cast<const uint8_t*>(seedManifest.Data()), seedManifest.Size());
        mutateBytes();
        const size_t jsonLen = rng.NextU32() % (scratch.Size() + 1u);
        auto cb = CookedBundle::Parse(allocator, {reinterpret_cast<const char*>(scratch.Data()), jsonLen});
        if (cb) {
            (void)cb.Value().Verify(1u, seedNrg1.AsSpan());
        }
    }
    ++checks;
}

void RunAllHardeningTests(AllocatorContext allocator) {
    CheckLargeNat1AndMultiPageNat2(allocator);
    CheckNrg1AndNbl1Boundaries(allocator);
    CheckAtlasFuzzAndBoundaries(allocator);
    CheckPrefabFuzzAndBoundaries(allocator);
    CheckCookedBundleBoundariesAndOom(allocator);
    CheckDeterministicBinaryFuzz(allocator);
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
    RunAllHardeningTests(allocator);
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
        RunAllHardeningTests(heap.Context());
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
