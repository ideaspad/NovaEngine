#include <limits>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <type_traits>

#include "test_harness.hpp"
#include "../accounting/memory_accounting.hpp"
#include "../foundation.hpp"
#include "../memory/allocator.hpp"
#include "../sequence/array.hpp"
#include "../sequence/queue.hpp"
#include "../sequence/span.hpp"
#include "../text/string_name.hpp"

namespace nova::test {

namespace {

// Independent reference implementation of the upstream nearest-power-of-two
// algorithm (probes/foundation bounded_queue.h RoundCapacity).
bool ReferenceRoundCapacity(uint32_t count, uint32_t& result) noexcept {
    if (count > (UINT32_C(1) << 31)) {
        return false;
    }
    if (count == 0) {
        result = 0;
        return true;
    }
    uint32_t value = 1;
    while (value < count) {
        value <<= 1;
    }
    result = value;
    return true;
}

template <uint32_t Capacity>
uint32_t RunQueueReferenceDifferential(TestContext& context) {
    Queue<int, Capacity> queue;
    int model[Capacity];
    uint32_t head = 0;
    uint32_t count = 0;
    uint32_t digest = 2166136261u;
    bool ok = queue.Capacity() == Capacity;
    uint32_t expectedPhysical = 1;
    while (expectedPhysical < Capacity) {
        expectedPhysical <<= 1;
    }
    if (queue.PhysicalSlots() != expectedPhysical) {
        ok = false;
    }
    for (uint32_t round = 0; round < 1024; ++round) {
        const int batch[2] = {static_cast<int>(round * 2 + 1), static_cast<int>(round * 2 + 2)};
        const bool modelAccept = count + 2 <= Capacity;
        const bool queueAccept = queue.TryWrite(batch, 2);
        if (modelAccept != queueAccept) {
            ok = false;
        }
        if (modelAccept) {
            model[(head + count) % Capacity] = batch[0];
            model[(head + count + 1) % Capacity] = batch[1];
            count += 2;
        }
        const uint32_t reads = (round % 3 == 2) ? 2u : 1u;
        for (uint32_t r = 0; r < reads; ++r) {
            int value = -1;
            const bool readOk = queue.TryRead(value);
            if (count > 0) {
                const int expected = model[head];
                head = (head + 1) % Capacity;
                --count;
                if (!readOk || value != expected) {
                    ok = false;
                }
                digest = (digest ^ static_cast<uint32_t>(value)) * 16777619u;
            } else if (readOk) {
                ok = false;
            }
        }
    }
    while (count > 0) {
        int value = 0;
        const int expected = model[head];
        head = (head + 1) % Capacity;
        --count;
        if (!queue.TryRead(value) || value != expected) {
            ok = false;
        }
        digest = (digest ^ static_cast<uint32_t>(value)) * 16777619u;
    }
    if (!queue.IsEmpty()) {
        ok = false;
    }
    NOVA_CHECK(context, ok);
    return digest;
}

void MigrationCapacityRoundingDifferential(TestContext& context) {
    bool allMatch = true;
    for (uint32_t count = 0; count <= 4096; ++count) {
        uint32_t actual = 777;
        const bool actualOk = NextPowerOf2(count, actual);
        uint32_t expected = 555;
        const bool expectedOk = ReferenceRoundCapacity(count, expected);
        if (actualOk != expectedOk || (actualOk && actual != expected)) {
            allMatch = false;
        }
        if (!actualOk && actual != 777) {
            allMatch = false;
        }
    }
    NOVA_CHECK(context, allMatch);
    struct BoundaryCase {
        uint32_t input;
        bool ok;
        uint32_t output;
    };
    const BoundaryCase boundaries[] = {
        {0, true, 0},
        {1, true, 1},
        {5, true, 8},
        {UINT32_C(0x80000000), true, UINT32_C(0x80000000)},
        {UINT32_C(0x80000001), false, 0},
        {UINT32_MAX, false, 0},
    };
    for (size_t i = 0; i < sizeof(boundaries) / sizeof(boundaries[0]); ++i) {
        uint32_t output = 999;
        const bool ok = NextPowerOf2(boundaries[i].input, output);
        NOVA_CHECK(context, ok == boundaries[i].ok);
        if (ok) {
            NOVA_CHECK(context, output == boundaries[i].output);
        } else {
            NOVA_CHECK(context, output == 999);
        }
    }
    uint32_t rounded = 0;
    NOVA_CHECK(context, NextPowerOf2(UINT32_C(0x80000000), rounded));
    NOVA_CHECK(context, rounded == UINT32_C(0x80000000));
    size_t bytes = 1234;
    const bool bytesOk = CheckByteSize(static_cast<size_t>(1) << 31, 4, bytes);
    if constexpr (sizeof(size_t) == 4) {
        NOVA_CHECK(context, !bytesOk);
        NOVA_CHECK(context, bytes == 1234);
    } else {
        NOVA_CHECK(context, bytesOk);
        NOVA_CHECK(context, bytes == (UINT64_C(1) << 33));
    }
    size_t alignedBytes = 1234;
    const bool alignedOk = CheckAlignedByteSize(static_cast<size_t>(1) << 31, 4, 16, alignedBytes);
    if constexpr (sizeof(size_t) == 4) {
        NOVA_CHECK(context, !alignedOk && alignedBytes == 1234);
    } else {
        NOVA_CHECK(context, alignedOk && alignedBytes == (UINT64_C(1) << 33));
    }
    TestAllocator allocator;
    allocator.FailAll();
    NOVA_CHECK(context, allocator.Context().AllocateRaw(static_cast<size_t>(1) << 31, 4) == nullptr);
    NOVA_CHECK(context, allocator.Failures() == 1 && allocator.ActiveBlocks() == 0);
}

void MigrationQueueReferenceDifferential(TestContext& context) {
    Queue<int, 5> queue;
    NOVA_CHECK(context, queue.PhysicalSlots() == 8 && queue.Capacity() == 5);
    const int four[4] = {1, 2, 3, 4};
    NOVA_CHECK(context, queue.TryWrite(four, 4));
    const int two[2] = {5, 6};
    NOVA_CHECK(context, !queue.TryWrite(two, 2));
    int value = 0;
    const int expected[4] = {1, 2, 3, 4};
    for (int i = 0; i < 4; ++i) {
        NOVA_CHECK(context, queue.TryRead(value) && value == expected[i]);
    }
    NOVA_CHECK(context, queue.IsEmpty());
    NOVA_CHECK(context, !queue.TryRead(value));
    NOVA_CHECK(context, queue.TryWrite(two, 2));
    NOVA_CHECK(context, queue.TryRead(value) && value == 5);
    NOVA_CHECK(context, queue.TryRead(value) && value == 6);
    NOVA_CHECK(context, !queue.TryRead(value));

    const uint32_t digest1 = RunQueueReferenceDifferential<1>(context);
    const uint32_t digest5 = RunQueueReferenceDifferential<5>(context);
    const uint32_t digest8 = RunQueueReferenceDifferential<8>(context);
    NOVA_CHECK(context, digest1 == 2166136261u);
    NOVA_CHECK(context, digest5 != digest8);
}

void MigrationNoGlobalCouplingAndDeclaredDiffs(TestContext& context) {
    NOVA_CHECK(context, FoundationVersionTag() != nullptr);
    NOVA_CHECK(context, FoundationVersionTag() != nullptr &&
                           strcmp(FoundationVersionTag(), "nova-foundation-0.1") == 0);
    Span<int> emptySpan;
    Span<int> slice;
    NOVA_CHECK(context, !emptySpan.TrySubspan(1, 0, slice));
    NOVA_CHECK(context, emptySpan.Subspan(0, 0).Data() == nullptr && emptySpan.Subspan(0, 0).IsEmpty());

    TestAllocator allocatorA;
    TestAllocator allocatorB;
    void* blockA = allocatorA.Context().AllocateRaw(32, 8);
    NOVA_CHECK(context, blockA != nullptr && allocatorA.ActiveBlocks() == 1 && allocatorB.ActiveBlocks() == 0);
    NOVA_CHECK(context, !allocatorB.Context().DeallocateRaw(blockA, 32, 8));
    NOVA_CHECK(context, allocatorA.ActiveBlocks() == 1 && allocatorB.ActiveBlocks() == 0);
    NOVA_CHECK(context, allocatorA.Context().DeallocateRaw(blockA, 32, 8));
    NOVA_CHECK(context, allocatorA.ActiveBlocks() == 0);

    StringName nameA;
    StringName nameB;
    {
        StringInternTable tableA(allocatorA.Context());
        StringInternTable tableB(allocatorB.Context());
        NOVA_CHECK(context, tableA.TryIntern(StringView("shared"), nameA));
        NOVA_CHECK(context, tableB.TryIntern(StringView("shared"), nameB));
        NOVA_CHECK(context, nameA.Index() == nameB.Index());
        NOVA_CHECK(context, nameA != nameB);
        tableA.Clear();
        NOVA_CHECK(context, tableA.Count() == 0);
        NOVA_CHECK(context, !tableA.Find(StringView("shared")).IsValid());
        NOVA_CHECK(context, tableB.Count() == 1);
        NOVA_CHECK(context, tableB.Find(StringView("shared")) == nameB);
        NOVA_CHECK(context, nameB.View() == StringView("shared"));
    }
    NOVA_CHECK(context, allocatorA.ActiveBlocks() == 0 && allocatorB.ActiveBlocks() == 0);

    Pcg32 streamA(99, 1);
    Pcg32 streamB(99, 1);
    for (int i = 0; i < 4; ++i) {
        NOVA_CHECK(context, streamA.NextU32() == streamB.NextU32());
    }
    MemoryAccounting accountingA;
    MemoryAccounting accountingB;
    const MemoryDomainId domainA = accountingA.CreateDomain("A");
    const MemoryDomainId domainB = accountingB.CreateDomain("B");
    NOVA_CHECK(context, accountingA.OnAllocate(domainA, 100, 100));
    NOVA_CHECK(context, accountingA.Global().activeBytes == 100 && accountingB.Global().activeBytes == 0);
    NOVA_CHECK(context, accountingB.OnAllocate(domainB, 50, 50));
    NOVA_CHECK(context, accountingA.Global().activeBytes == 100 && accountingB.Global().activeBytes == 50);

    {
        TestAllocator arrayAllocator;
        Array<int> array(arrayAllocator.Context());
        NOVA_CHECK(context, array.Reserve(3));
        NOVA_CHECK(context, array.TryPushBack(10) && array.TryPushBack(20) && array.TryPushBack(30));
        SwapRemoveResult removed;
        NOVA_CHECK(context, array.TrySwapRemove(0, removed));
        NOVA_CHECK(context, removed.moved && removed.movedFrom == 2 && removed.movedTo == 0);
        NOVA_CHECK(context, array.Size() == 2 && array.Data()[0] == 30 && array.Data()[1] == 20);
        NOVA_CHECK(context, array.TrySwapRemove(1, removed) && !removed.moved);
    }
    Queue<int, 5> queue;
    const int four[4] = {1, 2, 3, 4};
    NOVA_CHECK(context, queue.TryWrite(four, 4));
    const int two[2] = {5, 6};
    NOVA_CHECK(context, !queue.TryWrite(two, 2));
    int value = 0;
    for (int i = 0; i < 4; ++i) {
        NOVA_CHECK(context, queue.TryRead(value) && value == four[i]);
    }
    NOVA_CHECK(context, queue.TryWrite(two, 2));
    NOVA_CHECK(context, queue.TryRead(value) && value == 5);
    NOVA_CHECK(context, queue.TryRead(value) && value == 6);
    NOVA_CHECK(context, !queue.TryRead(value));
}

// Compile-time proofs that hardened integer_math, pcg32, color, and capacity
// helpers are constexpr, ABI-pinned, and UB-free at constant evaluation time.
constexpr bool VerifyConstexprIntegerMath() noexcept {
    int64_t q64 = 0;
    int64_t r64 = 0;
    if (!DivFloor(int64_t{-7}, int64_t{3}, q64) || q64 != -3) {
        return false;
    }
    if (!ModFloor(int64_t{-7}, int64_t{3}, r64) || r64 != 2) {
        return false;
    }
    int32_t s32 = 99;
    if (CheckedShl(int32_t{1}, 31u, s32) || s32 != 99) {
        return false;
    }
    if (!CheckedShl(int32_t{-1}, 31u, s32) || s32 != std::numeric_limits<int32_t>::min()) {
        return false;
    }
    uint64_t dc64 = 0u;
    if (!DivCeil(UINT64_MAX, UINT64_C(2), dc64) || dc64 != (UINT64_C(1) << 63u)) {
        return false;
    }
    uint64_t al64 = 0u;
    if (!CheckedAlignUp(UINT64_C(193), UINT64_C(64), al64) || al64 != 256u) {
        return false;
    }
    return true;
}
static_assert(VerifyConstexprIntegerMath());

constexpr uint32_t ConstexprPcg32FirstDraw() noexcept {
    Pcg32 rng(42u, 7u);
    return rng.NextU32();
}
static_assert(ConstexprPcg32FirstDraw() == 1956239935u);

constexpr bool VerifyConstexprCapacity() noexcept {
    size_t cap = 0u;
    size_t bytes = 0u;
    if (!GrowCapacity(4u, 5u, 100u, cap) || cap != 8u) {
        return false;
    }
    if (!GrowCapacityForBytes(4u, 5u, 12u, 16u, cap, bytes) || cap != 8u || bytes != 96u) {
        return false;
    }
    if (!CheckRangeSize(8u, 2u, 6u) || CheckRangeSize(8u, 1u, SIZE_MAX)) {
        return false;
    }
    size_t total = 0u;
    if (!CheckHeaderPayloadSize(12u, 3u, 10u, 16u, total) || total != 48u) {
        return false;
    }
    return true;
}
static_assert(VerifyConstexprCapacity());

constexpr bool VerifyConstexprColor() noexcept {
    const ColorRGBA8 premul = ColorRGBA8::FromFloatsPremultiplied(2.0f, -1.0f, 0.5f, 0.5f);
    if (premul.r > premul.a || premul.g != 0u || premul.b > premul.a) {
        return false;
    }
    const ColorRGBA8 unpremulZero = ColorRGBA8(200u, 100u, 50u, 0u).Unpremultiplied();
    if (unpremulZero != ColorRGBA8::Transparent()) {
        return false;
    }
    const ColorRGBA8 unpremulSat = ColorRGBA8(255u, 100u, 50u, 100u).Unpremultiplied();
    return unpremulSat.r == 255u && unpremulSat.g == 255u && unpremulSat.a == 100u;
}
static_assert(VerifyConstexprColor());

void MigrationColorHardening(TestContext& context) {
    // ABI / layout invariants (GPU Unorm8x4).
    static_assert(sizeof(ColorRGBA8) == 4);
    static_assert(alignof(ColorRGBA8) == 1);
    static_assert(std::is_trivially_copyable_v<ColorRGBA8>);
    static_assert(std::is_standard_layout_v<ColorRGBA8>);
    static_assert(offsetof(ColorRGBA8, r) == 0);
    static_assert(offsetof(ColorRGBA8, g) == 1);
    static_assert(offsetof(ColorRGBA8, b) == 2);
    static_assert(offsetof(ColorRGBA8, a) == 3);

    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float nqnan = -qnan;
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();
    const float sub = std::numeric_limits<float>::denorm_min();
    volatile float negZero = -0.0f;

    // ClampColorChannel01 clears -0.0f sign bit and clamps NaN/-Inf/negative/+Inf/>1.
    const float clampedNegZero = ClampColorChannel01(negZero);
    uint32_t negZeroBits = 1u;
    memcpy(&negZeroBits, &clampedNegZero, sizeof(negZeroBits));
    NOVA_CHECK(context, negZeroBits == 0u);
    NOVA_CHECK(context, ClampColorChannel01(qnan) == 0.0f);
    NOVA_CHECK(context, ClampColorChannel01(nqnan) == 0.0f);
    NOVA_CHECK(context, ClampColorChannel01(ninf) == 0.0f);
    NOVA_CHECK(context, ClampColorChannel01(-1e30f) == 0.0f);
    NOVA_CHECK(context, ClampColorChannel01(pinf) == 1.0f);
    NOVA_CHECK(context, ClampColorChannel01(42.0f) == 1.0f);
    NOVA_CHECK(context, ClampColorChannel01(0.25f) == 0.25f);

    // FromFloats clamping including negative NaN, -0.0f, subnormal, and 1 ULP below 1.0f.
    const float justBelowOne = 1.0f - (1.0f / 16777216.0f);
    NOVA_CHECK(context, ColorRGBA8::FromFloats(nqnan, negZero, sub, justBelowOne) == ColorRGBA8(0u, 0u, 0u, 255u));

    // FromFloatsPremultiplied guarantees r,g,b <= a even under NaN/+Inf/-Inf inputs.
    const ColorRGBA8 pmInf = ColorRGBA8::FromFloatsPremultiplied(pinf, qnan, ninf, 0.25f);
    NOVA_CHECK(context, pmInf.a == 64u && pmInf.r == 64u && pmInf.g == 0u && pmInf.b == 0u);
    const ColorRGBA8 pmZeroA = ColorRGBA8::FromFloatsPremultiplied(pinf, 1.0f, 0.5f, 0.0f);
    NOVA_CHECK(context, pmZeroA == ColorRGBA8::Transparent());
    const ColorRGBA8 pmNanA = ColorRGBA8::FromFloatsPremultiplied(1.0f, 1.0f, 1.0f, qnan);
    NOVA_CHECK(context, pmNanA == ColorRGBA8::Transparent());
    const ColorRGBA8 pmInfAll = ColorRGBA8::FromFloatsPremultiplied(pinf, 2.0f, -0.5f, pinf);
    NOVA_CHECK(context, pmInfAll == ColorRGBA8(255u, 255u, 0u, 255u));

    // Exhaustive 256x256 Premultiplied() invariant: out <= alpha and exact round-to-nearest.
    bool premulExact = true;
    for (uint32_t c = 0u; c <= 255u; ++c) {
        for (uint32_t a = 0u; a <= 255u; ++a) {
            const ColorRGBA8 p = ColorRGBA8(static_cast<uint8_t>(c), 0u, 0u, static_cast<uint8_t>(a)).Premultiplied();
            const uint32_t expected = static_cast<uint32_t>(static_cast<double>(c * a) / 255.0 + 0.5);
            if (p.r > p.a || p.r != expected || p.a != a) {
                premulExact = false;
            }
        }
    }
    NOVA_CHECK(context, premulExact);

    // Unpremultiplied(): zero-alpha safe, super-luminous clamp (no uint8_t wrap), opaque identity.
    NOVA_CHECK(context, ColorRGBA8(255u, 200u, 100u, 0u).Unpremultiplied() == ColorRGBA8::Transparent());
    NOVA_CHECK(context, ColorRGBA8(12u, 34u, 56u, 255u).Unpremultiplied() == ColorRGBA8(12u, 34u, 56u, 255u));
    const ColorRGBA8 superLum = ColorRGBA8(255u, 200u, 50u, 100u).Unpremultiplied();
    NOVA_CHECK(context, superLum.r == 255u && superLum.g == 255u && superLum.b == 128u && superLum.a == 100u);
    const ColorRGBA8 roundTrip = ColorRGBA8(180u, 90u, 45u, 200u).Premultiplied().Unpremultiplied();
    NOVA_CHECK(context, roundTrip.a == 200u && roundTrip.r >= 179u && roundTrip.r <= 181u &&
                            roundTrip.g >= 89u && roundTrip.g <= 91u && roundTrip.b >= 44u && roundTrip.b <= 46u);

    // sRGB <-> linear transfer bounds on NaN/Inf/negative/>1 and exact 0/1 endpoints.
    const float badInputs[] = {qnan, nqnan, ninf, -10.0f, -0.001f, negZero, 0.0f};
    for (size_t i = 0; i < sizeof(badInputs) / sizeof(badInputs[0]); ++i) {
        const float lin = SrgbToLinearChannel(badInputs[i]);
        const float srgb = LinearToSrgbChannel(badInputs[i]);
        uint32_t linBits = 1u;
        uint32_t srgbBits = 1u;
        memcpy(&linBits, &lin, sizeof(linBits));
        memcpy(&srgbBits, &srgb, sizeof(srgbBits));
        NOVA_CHECK(context, linBits == 0u && srgbBits == 0u);
        NOVA_CHECK(context, LinearToSrgbByte(badInputs[i]) == 0u);
    }
    const float highInputs[] = {1.0f, 1.5f, 1e20f, pinf};
    for (size_t i = 0; i < sizeof(highInputs) / sizeof(highInputs[0]); ++i) {
        NOVA_CHECK(context, SrgbToLinearChannel(highInputs[i]) == 1.0f);
        NOVA_CHECK(context, LinearToSrgbChannel(highInputs[i]) == 1.0f);
        NOVA_CHECK(context, LinearToSrgbByte(highInputs[i]) == 255u);
    }

    // Strict monotonicity and exact 256/256 byte round-trip across [0, 255].
    bool srgbRoundTripOk = true;
    float prevLin = -1.0f;
    for (uint32_t byteVal = 0u; byteVal <= 255u; ++byteVal) {
        const float lin = SrgbByteToLinear(static_cast<uint8_t>(byteVal));
        if (!(lin >= 0.0f && lin <= 1.0f) || !(lin > prevLin)) {
            srgbRoundTripOk = false;
        }
        if (LinearToSrgbByte(lin) != byteVal) {
            srgbRoundTripOk = false;
        }
        prevLin = lin;
    }
    NOVA_CHECK(context, srgbRoundTripOk);
    NOVA_CHECK(context, SrgbByteToLinear(0u) == 0.0f && SrgbByteToLinear(255u) == 1.0f);

    // FromLinearFloats / ToLinearFloats encode RGB as sRGB while keeping alpha linear.
    const ColorRGBA8 linHalf = ColorRGBA8::FromLinearFloats(0.5f, 0.0f, 1.0f, 0.5f);
    NOVA_CHECK(context, linHalf.r == 188u && linHalf.g == 0u && linHalf.b == 255u && linHalf.a == 128u);
    float fr = -1.0f;
    float fg = -1.0f;
    float fb = -1.0f;
    float fa = -1.0f;
    linHalf.ToLinearFloats(fr, fg, fb, fa);
    NOVA_CHECK(context, fr > 0.49f && fr < 0.51f && fg == 0.0f && fb == 1.0f && fa > 0.50f && fa < 0.505f);
    ColorRGBA8::Black().ToFloats(fr, fg, fb, fa);
    NOVA_CHECK(context, fr == 0.0f && fg == 0.0f && fb == 0.0f && fa == 1.0f);
}

void MigrationIntegerMathHardening(TestContext& context) {
    const int64_t i64Min = std::numeric_limits<int64_t>::min();
    const int64_t i64Max = std::numeric_limits<int64_t>::max();
    const int32_t i32Min = std::numeric_limits<int32_t>::min();
    const int32_t i32Max = std::numeric_limits<int32_t>::max();

    // Unsigned CheckedAdd / CheckedSub / CheckedMul overflow and underflow guards.
    uint64_t u64 = 777u;
    NOVA_CHECK(context, CheckedAdd(UINT64_MAX - 5u, UINT64_C(5), u64) && u64 == UINT64_MAX);
    u64 = 777u;
    NOVA_CHECK(context, !CheckedAdd(UINT64_MAX, UINT64_C(1), u64) && u64 == 777u);
    NOVA_CHECK(context, CheckedSub(UINT64_C(10), UINT64_C(10), u64) && u64 == 0u);
    u64 = 777u;
    NOVA_CHECK(context, !CheckedSub(UINT64_C(9), UINT64_C(10), u64) && u64 == 777u);
    NOVA_CHECK(context, CheckedMul(UINT64_C(0), UINT64_MAX, u64) && u64 == 0u);
    u64 = 777u;
    NOVA_CHECK(context, !CheckedMul(UINT64_MAX, UINT64_C(2), u64) && u64 == 777u);
    NOVA_CHECK(context, CheckedMul(UINT64_C(4294967295), UINT64_C(4294967295), u64) &&
                            u64 == UINT64_C(18446744065119617025));

    uint32_t u32 = 888u;
    NOVA_CHECK(context, CheckedAdd(UINT32_MAX - 1u, UINT32_C(1), u32) && u32 == UINT32_MAX);
    u32 = 888u;
    NOVA_CHECK(context, !CheckedAdd(UINT32_MAX, UINT32_C(1), u32) && u32 == 888u);
    NOVA_CHECK(context, !CheckedSub(UINT32_C(0), UINT32_C(1), u32) && u32 == 888u);
    NOVA_CHECK(context, !CheckedMul(UINT32_C(65536), UINT32_C(65536), u32) && u32 == 888u);
    NOVA_CHECK(context, CheckedMul(UINT32_C(65535), UINT32_C(65537), u32) && u32 == UINT32_MAX);

    // CheckedDiv / CheckedMod zero-divisor and MIN / -1 overflow guards.
    int64_t i64 = 555;
    NOVA_CHECK(context, !CheckedDiv(int64_t{10}, int64_t{0}, i64) && i64 == 555);
    NOVA_CHECK(context, !CheckedDiv(i64Min, int64_t{-1}, i64) && i64 == 555);
    NOVA_CHECK(context, CheckedDiv(int64_t{-7}, int64_t{3}, i64) && i64 == -2);
    i64 = 555;
    NOVA_CHECK(context, !CheckedMod(int64_t{10}, int64_t{0}, i64) && i64 == 555);
    NOVA_CHECK(context, !CheckedMod(i64Min, int64_t{-1}, i64) && i64 == 555);
    NOVA_CHECK(context, CheckedMod(int64_t{-7}, int64_t{3}, i64) && i64 == -1);

    int32_t i32 = 444;
    NOVA_CHECK(context, !CheckedDiv(int32_t{10}, int32_t{0}, i32) && i32 == 444);
    NOVA_CHECK(context, !CheckedDiv(i32Min, int32_t{-1}, i32) && i32 == 444);
    NOVA_CHECK(context, !CheckedMod(int32_t{10}, int32_t{0}, i32) && i32 == 444);
    NOVA_CHECK(context, !CheckedMod(i32Min, int32_t{-1}, i32) && i32 == 444);
    NOVA_CHECK(context, CheckedDiv(int32_t{-9}, int32_t{2}, i32) && i32 == -4);
    NOVA_CHECK(context, CheckedMod(int32_t{-9}, int32_t{2}, i32) && i32 == -1);

    u64 = 777u;
    NOVA_CHECK(context, !CheckedDiv(UINT64_C(10), UINT64_C(0), u64) && u64 == 777u);
    NOVA_CHECK(context, !CheckedMod(UINT64_C(10), UINT64_C(0), u64) && u64 == 777u);
    NOVA_CHECK(context, CheckedDiv(UINT64_C(10), UINT64_C(3), u64) && u64 == 3u);
    NOVA_CHECK(context, CheckedMod(UINT64_C(10), UINT64_C(3), u64) && u64 == 1u);

    u32 = 888u;
    NOVA_CHECK(context, !CheckedDiv(UINT32_C(10), UINT32_C(0), u32) && u32 == 888u);
    NOVA_CHECK(context, !CheckedMod(UINT32_C(10), UINT32_C(0), u32) && u32 == 888u);

    // DivCeil overflow safety (naive (a + b - 1) / b wraps at UINT64_MAX/UINT32_MAX).
    u64 = 777u;
    NOVA_CHECK(context, !DivCeil(UINT64_C(10), UINT64_C(0), u64) && u64 == 777u);
    NOVA_CHECK(context, DivCeil(UINT64_C(0), UINT64_C(7), u64) && u64 == 0u);
    NOVA_CHECK(context, DivCeil(UINT64_MAX, UINT64_C(1), u64) && u64 == UINT64_MAX);
    NOVA_CHECK(context, DivCeil(UINT64_MAX, UINT64_C(2), u64) && u64 == (UINT64_C(1) << 63u));
    NOVA_CHECK(context, DivCeil(UINT64_MAX, UINT64_MAX, u64) && u64 == 1u);
    NOVA_CHECK(context, DivCeil(UINT64_C(1), UINT64_MAX, u64) && u64 == 1u);

    u32 = 888u;
    NOVA_CHECK(context, !DivCeil(UINT32_C(1), UINT32_C(0), u32) && u32 == 888u);
    NOVA_CHECK(context, DivCeil(UINT32_MAX, UINT32_C(2), u32) && u32 == UINT32_C(0x80000000));
    NOVA_CHECK(context, DivCeil(UINT32_MAX, UINT32_MAX, u32) && u32 == 1u);

    // CheckedShl / CheckedShr: shift >= width UB guards and overflow guards.
    u64 = 777u;
    NOVA_CHECK(context, !CheckedShl(UINT64_C(0), 64u, u64) && u64 == 777u);
    NOVA_CHECK(context, !CheckedShl(UINT64_C(1), 64u, u64) && u64 == 777u);
    NOVA_CHECK(context, !CheckedShl(UINT64_C(1), UINT32_MAX, u64) && u64 == 777u);
    NOVA_CHECK(context, CheckedShl(UINT64_MAX, 0u, u64) && u64 == UINT64_MAX);
    u64 = 777u;
    NOVA_CHECK(context, !CheckedShl(UINT64_C(1) << 63u, 1u, u64) && u64 == 777u);
    NOVA_CHECK(context, CheckedShl(UINT64_C(1), 63u, u64) && u64 == (UINT64_C(1) << 63u));
    u64 = 777u;
    NOVA_CHECK(context, !CheckedShr(UINT64_C(1), 64u, u64) && u64 == 777u);
    NOVA_CHECK(context, CheckedShr(UINT64_C(1) << 63u, 63u, u64) && u64 == 1u);

    u32 = 888u;
    NOVA_CHECK(context, !CheckedShl(UINT32_C(0), 32u, u32) && u32 == 888u);
    NOVA_CHECK(context, !CheckedShl(UINT32_C(1) << 31u, 1u, u32) && u32 == 888u);
    NOVA_CHECK(context, CheckedShl(UINT32_C(1), 31u, u32) && u32 == UINT32_C(0x80000000));
    u32 = 888u;
    NOVA_CHECK(context, !CheckedShr(UINT32_C(1), 32u, u32) && u32 == 888u);
    NOVA_CHECK(context, CheckedShr(UINT32_C(0x80000000), 31u, u32) && u32 == 1u);

    i64 = 555;
    NOVA_CHECK(context, !CheckedShl(int64_t{0}, 64u, i64) && i64 == 555);
    NOVA_CHECK(context, !CheckedShl(int64_t{1}, 63u, i64) && i64 == 555);
    NOVA_CHECK(context, !CheckedShl(int64_t{-2}, 63u, i64) && i64 == 555);
    NOVA_CHECK(context, CheckedShl(int64_t{-1}, 63u, i64) && i64 == i64Min);
    i64 = 555;
    NOVA_CHECK(context, !CheckedShl(i64Min, 1u, i64) && i64 == 555);
    NOVA_CHECK(context, CheckedShl(i64Min, 0u, i64) && i64 == i64Min);
    NOVA_CHECK(context, CheckedShl(i64Min / 2, 1u, i64) && i64 == i64Min);
    i64 = 555;
    NOVA_CHECK(context, !CheckedShl(i64Min / 2 - 1, 1u, i64) && i64 == 555);
    NOVA_CHECK(context, !CheckedShl(i64Max, 1u, i64) && i64 == 555);
    NOVA_CHECK(context, CheckedShl(int64_t{1}, 62u, i64) && i64 == (int64_t{1} << 62));
    i64 = 555;
    NOVA_CHECK(context, !CheckedShr(int64_t{-1}, 64u, i64) && i64 == 555);
    NOVA_CHECK(context, CheckedShr(i64Min, 63u, i64) && i64 == -1);

    i32 = 444;
    NOVA_CHECK(context, !CheckedShl(int32_t{0}, 32u, i32) && i32 == 444);
    NOVA_CHECK(context, !CheckedShl(int32_t{1}, 31u, i32) && i32 == 444);
    NOVA_CHECK(context, !CheckedShl(int32_t{-2}, 31u, i32) && i32 == 444);
    NOVA_CHECK(context, CheckedShl(int32_t{-1}, 31u, i32) && i32 == i32Min);
    i32 = 444;
    NOVA_CHECK(context, !CheckedShl(i32Max, 1u, i32) && i32 == 444);
    NOVA_CHECK(context, !CheckedShr(i32Min, 32u, i32) && i32 == 444);
    NOVA_CHECK(context, CheckedShr(i32Min, 31u, i32) && i32 == -1);

    // CheckedAlignUp and CheckedAlignUpMultiple zero / non-pow2 / overflow guards.
    u64 = 777u;
    NOVA_CHECK(context, !CheckedAlignUp(UINT64_C(16), UINT64_C(0), u64) && u64 == 777u);
    NOVA_CHECK(context, !CheckedAlignUp(UINT64_C(16), UINT64_C(3), u64) && u64 == 777u);
    NOVA_CHECK(context, !CheckedAlignUp(UINT64_MAX - 62u, UINT64_C(64), u64) && u64 == 777u);
    NOVA_CHECK(context, CheckedAlignUp(UINT64_MAX - 63u, UINT64_C(64), u64) && u64 == UINT64_MAX - 63u);
    NOVA_CHECK(context, CheckedAlignUp(UINT64_C(1), UINT64_C(1) << 63u, u64) && u64 == (UINT64_C(1) << 63u));
    u64 = 777u;
    NOVA_CHECK(context, !CheckedAlignUp((UINT64_C(1) << 63u) + 1u, UINT64_C(1) << 63u, u64) && u64 == 777u);

    u32 = 888u;
    NOVA_CHECK(context, !CheckedAlignUp(UINT32_C(10), UINT32_C(0), u32) && u32 == 888u);
    NOVA_CHECK(context, !CheckedAlignUp(UINT32_C(10), UINT32_C(6), u32) && u32 == 888u);
    NOVA_CHECK(context, !CheckedAlignUp(UINT32_MAX, UINT32_C(2), u32) && u32 == 888u);
    NOVA_CHECK(context, CheckedAlignUp(UINT32_C(13), UINT32_C(8), u32) && u32 == 16u);

    u64 = 777u;
    NOVA_CHECK(context, !CheckedAlignUpMultiple(UINT64_C(10), UINT64_C(0), u64) && u64 == 777u);
    NOVA_CHECK(context, !CheckedAlignUpMultiple(UINT64_MAX, UINT64_C(2), u64) && u64 == 777u);
    NOVA_CHECK(context, CheckedAlignUpMultiple(UINT64_MAX, UINT64_C(3), u64) && u64 == UINT64_MAX);
    NOVA_CHECK(context, CheckedAlignUpMultiple(UINT64_C(1), UINT64_MAX, u64) && u64 == UINT64_MAX);
    NOVA_CHECK(context, CheckedAlignUpMultiple(UINT64_C(13), UINT64_C(12), u64) && u64 == 24u);

    u32 = 888u;
    NOVA_CHECK(context, !CheckedAlignUpMultiple(UINT32_C(10), UINT32_C(0), u32) && u32 == 888u);
    NOVA_CHECK(context, !CheckedAlignUpMultiple(UINT32_MAX, UINT32_C(2), u32) && u32 == 888u);
    NOVA_CHECK(context, CheckedAlignUpMultiple(UINT32_MAX, UINT32_C(3), u32) && u32 == UINT32_MAX);
    NOVA_CHECK(context, CheckedAlignUpMultiple(UINT32_C(13), UINT32_C(12), u32) && u32 == 24u);
}

void MigrationPcg32Hardening(TestContext& context) {
    // Replay state ABI / layout invariants.
    static_assert(sizeof(Pcg32State) == 16);
    static_assert(alignof(Pcg32State) == 8);
    static_assert(std::is_trivially_copyable_v<Pcg32State>);
    static_assert(std::is_standard_layout_v<Pcg32State>);
    static_assert(offsetof(Pcg32State, state) == 0);
    static_assert(offsetof(Pcg32State, inc) == 8);
    static_assert(sizeof(Pcg32) == 16);
    static_assert(alignof(Pcg32) == 8);
    static_assert(std::is_trivially_copyable_v<Pcg32>);

    NOVA_CHECK(context, !Pcg32State{123u, 0u}.IsValid());
    NOVA_CHECK(context, !Pcg32State{123u, 42u}.IsValid());
    NOVA_CHECK(context, Pcg32State{123u, 43u}.IsValid());
    NOVA_CHECK(context, Pcg32State{1u, 3u} == Pcg32State{1u, 3u} && Pcg32State{1u, 3u} != Pcg32State{2u, 3u});

    // Zero-bound and inverted-range guards leave BOTH output and RNG state unchanged.
    Pcg32 rng(42u, 7u);
    const Pcg32State beforeGuards = rng.Snapshot();
    uint32_t out32 = 0xDEADBEEFu;
    uint64_t out64 = UINT64_C(0xCAFEBABE12345678);
    int32_t outI32 = -9999;
    NOVA_CHECK(context, !rng.NextBound(0u, out32) && out32 == 0xDEADBEEFu && rng.Snapshot() == beforeGuards);
    NOVA_CHECK(context, !rng.NextBound64(0u, out64) && out64 == UINT64_C(0xCAFEBABE12345678) &&
                            rng.Snapshot() == beforeGuards);
    NOVA_CHECK(context, !rng.NextRange(UINT32_C(10), UINT32_C(9), out32) && out32 == 0xDEADBEEFu &&
                            rng.Snapshot() == beforeGuards);
    NOVA_CHECK(context, !rng.NextRange(int32_t{5}, int32_t{-5}, outI32) && outI32 == -9999 &&
                            rng.Snapshot() == beforeGuards);

    // Full-range NextRange without (span + 1) wraparound or signed subtraction UB.
    const int32_t i32Min = std::numeric_limits<int32_t>::min();
    const int32_t i32Max = std::numeric_limits<int32_t>::max();
    Pcg32 fullRef(999u, 3u);
    Pcg32 fullTest(999u, 3u);
    for (int i = 0; i < 8; ++i) {
        const uint32_t raw = fullRef.NextU32();
        uint32_t uVal = 0u;
        NOVA_CHECK(context, fullTest.NextRange(0u, UINT32_MAX, uVal) && uVal == raw);
    }
    Pcg32 fullSignedRef(999u, 3u);
    Pcg32 fullSignedTest(999u, 3u);
    for (int i = 0; i < 8; ++i) {
        const int32_t raw = static_cast<int32_t>(fullSignedRef.NextU32());
        int32_t sVal = 0;
        NOVA_CHECK(context, fullSignedTest.NextRange(i32Min, i32Max, sVal) && sVal == raw);
    }
    // Single-point ranges at extreme endpoints.
    NOVA_CHECK(context, fullTest.NextRange(UINT32_MAX, UINT32_MAX, out32) && out32 == UINT32_MAX);
    NOVA_CHECK(context, fullTest.NextRange(i32Min, i32Min, outI32) && outI32 == i32Min);
    NOVA_CHECK(context, fullTest.NextRange(i32Max, i32Max, outI32) && outI32 == i32Max);

    // Signed negative-to-positive range coverage [-3, 2].
    bool seenSigned[6] = {};
    bool signedInRange = true;
    Pcg32 signedRng(12345u, 6789u);
    for (int i = 0; i < 600; ++i) {
        int32_t v = 0;
        if (!signedRng.NextRange(int32_t{-3}, int32_t{2}, v) || v < -3 || v > 2) {
            signedInRange = false;
        } else {
            seenSigned[v + 3] = true;
        }
    }
    NOVA_CHECK(context, signedInRange && seenSigned[0] && seenSigned[1] && seenSigned[2] && seenSigned[3] &&
                            seenSigned[4] && seenSigned[5]);

    // Modulo-bias elimination proof: for bound = 0xC0000000 (3 * 2^30), naive
    // (NextU32() % bound) puts 50% of draws in bucket 0 ([0, 2^30)) and 25% each
    // in buckets 1 and 2; unbiased rejection puts 33.3% in each bucket.
    constexpr uint32_t kBiasedBound32 = UINT32_C(0xC0000000);
    constexpr uint32_t kQuarter32 = UINT32_C(0x40000000);
    uint32_t buckets32[3] = {0u, 0u, 0u};
    Pcg32 biasRng32(UINT64_C(0x1122334455667788), UINT64_C(0x99AABBCCDDEEFF01));
    bool bound32Ok = true;
    for (int i = 0; i < 12000; ++i) {
        uint32_t sample = 0u;
        if (!biasRng32.NextBound(kBiasedBound32, sample) || sample >= kBiasedBound32) {
            bound32Ok = false;
        } else {
            ++buckets32[sample / kQuarter32];
        }
    }
    // Expected per bucket = 4000 (sigma ~ 51.6); naive modulo would yield ~6000 in bucket 0.
    NOVA_CHECK(context, bound32Ok && buckets32[0] > 3600u && buckets32[0] < 4400u && buckets32[1] > 3600u &&
                            buckets32[1] < 4400u && buckets32[2] > 3600u && buckets32[2] < 4400u);

    // Same modulo-bias elimination proof for NextBound64 (bound = 3 * 2^62).
    constexpr uint64_t kBiasedBound64 = UINT64_C(0xC000000000000000);
    constexpr uint64_t kQuarter64 = UINT64_C(0x4000000000000000);
    uint32_t buckets64[3] = {0u, 0u, 0u};
    Pcg32 biasRng64(UINT64_C(0x8877665544332211), UINT64_C(0x1020304050607080));
    bool bound64Ok = true;
    for (int i = 0; i < 12000; ++i) {
        uint64_t sample = 0u;
        if (!biasRng64.NextBound64(kBiasedBound64, sample) || sample >= kBiasedBound64) {
            bound64Ok = false;
        } else {
            ++buckets64[sample / kQuarter64];
        }
    }
    NOVA_CHECK(context, bound64Ok && buckets64[0] > 3600u && buckets64[0] < 4400u && buckets64[1] > 3600u &&
                            buckets64[1] < 4400u && buckets64[2] > 3600u && buckets64[2] < 4400u);

    // Deterministic Advance(delta) matches sequential stepping and supports exact rewind.
    Pcg32 stepRef(2026u, 55u);
    Pcg32 jumpRng(2026u, 55u);
    const Pcg32State origin = jumpRng.Snapshot();
    jumpRng.Advance(0u);
    NOVA_CHECK(context, jumpRng.Snapshot() == origin);
    for (int i = 0; i < 137; ++i) {
        (void)stepRef.NextU32();
    }
    jumpRng.Advance(137u);
    NOVA_CHECK(context, jumpRng == stepRef);
    NOVA_CHECK(context, jumpRng.NextU32() == stepRef.NextU32());
    jumpRng.Advance(UINT64_C(0) - UINT64_C(138));
    NOVA_CHECK(context, jumpRng.Snapshot() == origin);
}

void MigrationCapacityHardening(TestContext& context) {
    constexpr size_t kMaxPow2 = (SIZE_MAX >> 1u) + 1u;

    // IsAligned / AlignDownChecked reject zero and non-power-of-two alignments.
    NOVA_CHECK(context, !IsAligned(0u, 0u) && !IsAligned(6u, 3u) && !IsAligned(12u, 6u));
    NOVA_CHECK(context, IsAligned(0u, 1u) && IsAligned(0u, 64u) && IsAligned(128u, 64u) && !IsAligned(129u, 64u));
    NOVA_CHECK(context, IsAligned(kMaxPow2, kMaxPow2) && !IsAligned(SIZE_MAX, kMaxPow2));

    size_t down = 999u;
    NOVA_CHECK(context, !AlignDownChecked(128u, 0u, down) && down == 999u);
    NOVA_CHECK(context, !AlignDownChecked(128u, 3u, down) && down == 999u);
    NOVA_CHECK(context, AlignDownChecked(193u, 64u, down) && down == 192u);
    NOVA_CHECK(context, AlignDownChecked(SIZE_MAX, kMaxPow2, down) && down == kMaxPow2);

    // CheckSubSize underflow rejection and sentinel preservation.
    size_t subOut = 777u;
    NOVA_CHECK(context, !CheckSubSize(0u, 1u, subOut) && subOut == 777u);
    NOVA_CHECK(context, !CheckSubSize(5u, 6u, subOut) && subOut == 777u);
    NOVA_CHECK(context, CheckSubSize(SIZE_MAX, SIZE_MAX, subOut) && subOut == 0u);
    NOVA_CHECK(context, CheckSubSize(100u, 42u, subOut) && subOut == 58u);

    // CheckRangeSize prevents unsigned offset + count wraparound.
    NOVA_CHECK(context, CheckRangeSize(8u, 2u, 6u));
    NOVA_CHECK(context, CheckRangeSize(8u, 8u, 0u));
    NOVA_CHECK(context, !CheckRangeSize(8u, 9u, 0u));
    NOVA_CHECK(context, !CheckRangeSize(8u, 7u, 2u));
    NOVA_CHECK(context, !CheckRangeSize(8u, 1u, SIZE_MAX));
    NOVA_CHECK(context, !CheckRangeSize(8u, SIZE_MAX, 1u));
    NOVA_CHECK(context, CheckRangeSize(SIZE_MAX, SIZE_MAX, 0u));

    // GrowCapacity: doubling overflow clamp, maxCapacity enforcement, fail-closed current > max.
    size_t cap = 555u;
    NOVA_CHECK(context, GrowCapacity(0u, 0u, 0u, cap) && cap == 0u);
    NOVA_CHECK(context, GrowCapacity(0u, 5u, 100u, cap) && cap == 5u);
    NOVA_CHECK(context, GrowCapacity(4u, 5u, 100u, cap) && cap == 8u);
    NOVA_CHECK(context, GrowCapacity(4u, 20u, 100u, cap) && cap == 20u);
    NOVA_CHECK(context, GrowCapacity(60u, 61u, 100u, cap) && cap == 100u);
    NOVA_CHECK(context, GrowCapacity(SIZE_MAX / 2u + 1u, SIZE_MAX / 2u + 2u, SIZE_MAX, cap) && cap == SIZE_MAX);
    cap = 555u;
    NOVA_CHECK(context, !GrowCapacity(100u, 101u, 100u, cap) && cap == 555u);
    NOVA_CHECK(context, !GrowCapacity(10u, 5u, 8u, cap) && cap == 555u);

    // GrowCapacityForBytes: atomic growth + elementSize + alignment overflow guards.
    size_t outCap = 111u;
    size_t outBytes = 222u;
    NOVA_CHECK(context, !GrowCapacityForBytes(4u, 5u, 16u, 0u, outCap, outBytes) && outCap == 111u &&
                            outBytes == 222u);
    NOVA_CHECK(context, !GrowCapacityForBytes(4u, 5u, 16u, 6u, outCap, outBytes) && outCap == 111u &&
                            outBytes == 222u);
    // Byte-size multiplication overflow.
    NOVA_CHECK(context, !GrowCapacityForBytes(0u, SIZE_MAX / 2u, 4u, 16u, outCap, outBytes) && outCap == 111u &&
                            outBytes == 222u);
    // Alignment-padding overflow near SIZE_MAX.
    NOVA_CHECK(context, !GrowCapacityForBytes(0u, SIZE_MAX - 62u, 1u, 64u, outCap, outBytes) && outCap == 111u &&
                            outBytes == 222u);
    NOVA_CHECK(context, GrowCapacityForBytes(0u, SIZE_MAX - 63u, 1u, 64u, outCap, outBytes) &&
                            outCap == SIZE_MAX - 63u && outBytes == SIZE_MAX - 63u);
    // Doubling would overflow aligned byte budget, so growth clamps to maxElements cleanly.
    const size_t maxAligned16 = SIZE_MAX & ~size_t{15u};
    const size_t maxElems8 = maxAligned16 / 8u;
    NOVA_CHECK(context, GrowCapacityForBytes(maxElems8 - 1u, maxElems8, 8u, 16u, outCap, outBytes) &&
                            outCap == maxElems8 && outBytes == maxElems8 * 8u);
    outCap = 111u;
    outBytes = 222u;
    NOVA_CHECK(context, !GrowCapacityForBytes(maxElems8, maxElems8 + 1u, 8u, 16u, outCap, outBytes) &&
                            outCap == 111u && outBytes == 222u);
    // Single element larger than maxAlignedBytes fails cleanly.
    NOVA_CHECK(context, !GrowCapacityForBytes(0u, 1u, SIZE_MAX - 10u, 64u, outCap, outBytes) && outCap == 111u &&
                            outBytes == 222u);
    // Zero-sized element produces zero bytes cleanly.
    NOVA_CHECK(context, GrowCapacityForBytes(2u, 3u, 0u, 16u, outCap, outBytes) && outCap == 4u && outBytes == 0u);

    // CheckHeaderPayloadSize guards every stage (header align, payload mul, add, final align).
    size_t total = 333u;
    NOVA_CHECK(context, !CheckHeaderPayloadSize(16u, 4u, 8u, 0u, total) && total == 333u);
    NOVA_CHECK(context, !CheckHeaderPayloadSize(16u, 4u, 8u, 3u, total) && total == 333u);
    NOVA_CHECK(context, !CheckHeaderPayloadSize(SIZE_MAX - 15u, 0u, 8u, 64u, total) && total == 333u);
    NOVA_CHECK(context, !CheckHeaderPayloadSize(16u, SIZE_MAX, 2u, 16u, total) && total == 333u);
    NOVA_CHECK(context, !CheckHeaderPayloadSize(64u, SIZE_MAX - 63u, 1u, 64u, total) && total == 333u);
    NOVA_CHECK(context, !CheckHeaderPayloadSize(64u, SIZE_MAX - 126u, 1u, 64u, total) && total == 333u);
    NOVA_CHECK(context, CheckHeaderPayloadSize(20u, 3u, 10u, 16u, total) && total == 64u);
}

} // namespace

void RunMigrationTests(TestContext& context) {
    RunCase(context, "MIG-01/04 capacity rounding differential and overflow separation",
            MigrationCapacityRoundingDifferential);
    RunCase(context, "MIG-04 ring buffer differential reference model", MigrationQueueReferenceDifferential);
    RunCase(context, "MIG-02/04 no global coupling and declared differences", MigrationNoGlobalCouplingAndDeclaredDiffs);
    RunCase(context, "R10-COLOR-01 ColorRGBA8 layout, NaN/Inf clamping, premultiply and sRGB bounds",
            MigrationColorHardening);
    RunCase(context, "R10-INT-01 integer_math constexpr, shift/mul/div/align-up overflow and zero-divisor guards",
            MigrationIntegerMathHardening);
    RunCase(context, "R10-PCG-01 Pcg32 layout, zero-bound, modulo-bias elimination, NextRange and Advance",
            MigrationPcg32Hardening);
    RunCase(context, "R10-CAP-01 capacity.hpp growth, alignment, range and header-payload overflow guards",
            MigrationCapacityHardening);
}

} // namespace nova::test
