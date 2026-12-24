#include <float.h>
#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits>
#include <utility>

#include <foundation.hpp>
#include <reflection.hpp>

namespace {

using namespace nova;

constexpr uint64_t kDefaultSeed = UINT64_C(0x2026121552454607);
constexpr uint32_t kDefaultShuffles = 64;

// Compile-time layout & ABI contract freeze across x64 and wasm32.
static_assert(sizeof(ReflectionEntityHandle) == 8);
static_assert(sizeof(ReflectionEntityRef) == 16);
static_assert(sizeof(AssetHandle) == 8);
static_assert(sizeof(Vec3) == 12);
static_assert(sizeof(Vec4) == 16);
static_assert(sizeof(Quat) == 16);
static_assert(sizeof(Color) == 16);
static_assert(sizeof(CallableRef) == 24);
static_assert(sizeof(Variant) == 32);
static_assert(alignof(Variant) == 8);
static_assert(kVariantTypeCount == 17);
static_assert(kMaxMethodParameters == 16);

struct SuiteReport {
    const char* name = "";
    uint64_t checks = 0;
    uint64_t failures = 0;
    uint64_t hash = kFnvOffsetBasis64;
};

void MixHashU64(uint64_t& hash, uint64_t value) noexcept {
    for (uint32_t i = 0; i < 8; ++i) {
        const uint8_t byte = static_cast<uint8_t>((value >> (i * 8u)) & 0xFFu);
        hash ^= static_cast<uint64_t>(byte);
        hash *= kFnvPrime64;
    }
}

void MixHashBytes(uint64_t& hash, const void* data, size_t size) noexcept {
    const unsigned char* bytes = static_cast<const unsigned char*>(data);
    if (bytes == nullptr) {
        return;
    }
    for (size_t i = 0; i < size; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= kFnvPrime64;
    }
}

void RecordCheck(SuiteReport& suite, bool cond, const char* expr, int line) noexcept {
    ++suite.checks;
    MixHashU64(suite.hash, cond ? UINT64_C(1) : UINT64_C(0));
    if (!cond) {
        ++suite.failures;
        fprintf(stderr, "FAIL [%s:%d] %s\n", suite.name, line, expr);
    }
}

#define CHECK(suite, expr) RecordCheck((suite), static_cast<bool>(expr), #expr, __LINE__)

// Fault-injecting wrapper backed by Foundation HeapAllocator so every OOM test
// preserves strict ownership, alignment, and leak accounting.
class FaultAllocator final : public IAllocator {
public:
    explicit FaultAllocator(HeapAllocator& inner) noexcept
        : m_inner(inner), m_instanceId(NextAllocatorInstanceId()) {}
    ~FaultAllocator() override = default;

    FaultAllocator(const FaultAllocator&) = delete;
    FaultAllocator& operator=(const FaultAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void ResetFaults() noexcept {
        m_failAll = false;
        m_failAfter = -1;
        m_attempt = 0;
        m_injectedFailures = 0;
    }

    void FailOnNth(uint64_t nthOneBased) noexcept {
        m_failAll = false;
        m_attempt = 0;
        m_injectedFailures = 0;
        m_failAfter = static_cast<int64_t>(nthOneBased);
    }

    void FailAll() noexcept { m_failAll = true; }

    [[nodiscard]] uint64_t InjectedFailures() const noexcept { return m_injectedFailures; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempt;
        if (m_failAll || (m_failAfter > 0 && static_cast<int64_t>(m_attempt) == m_failAfter)) {
            ++m_injectedFailures;
            return nullptr;
        }
        return m_inner.Allocate(sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_inner.Deallocate(ptr, sizeBytes, alignment);
    }

private:
    HeapAllocator& m_inner;
    uint64_t m_instanceId = 0;
    uint64_t m_attempt = 0;
    uint64_t m_injectedFailures = 0;
    int64_t m_failAfter = -1;
    bool m_failAll = false;
};

void PokeVariantTag(Variant& value, uint8_t tag) noexcept {
    reinterpret_cast<unsigned char*>(&value)[0] = tag;
}

uint8_t ReadVariantTag(const Variant& value) noexcept {
    return reinterpret_cast<const unsigned char*>(&value)[0];
}

double BitsToDouble(uint64_t bits) noexcept {
    double value = 0.0;
    memcpy(&value, &bits, sizeof(double));
    return value;
}

uint64_t DoubleToBits(double value) noexcept {
    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(uint64_t));
    return bits;
}

bool IsExactInt64InDouble(int64_t value) noexcept {
    if (value == 0) {
        return true;
    }
    uint64_t magnitude = value < 0 ? (UINT64_C(0) - static_cast<uint64_t>(value)) : static_cast<uint64_t>(value);
    while ((magnitude & UINT64_C(1)) == 0) {
        magnitude >>= 1u;
    }
    return magnitude < (UINT64_C(1) << 53u);
}

bool ExactVariantEqual(const Variant& left, const Variant& right) noexcept {
    if (left.Type() != right.Type()) {
        return false;
    }
    switch (left.Type()) {
        case VariantType::Nil:
            return true;
        case VariantType::Bool: {
            bool a = false;
            bool b = true;
            return left.TryGetBool(a) && right.TryGetBool(b) && a == b;
        }
        case VariantType::Int64: {
            int64_t a = 0;
            int64_t b = 1;
            return left.TryGetInt64(a) && right.TryGetInt64(b) && a == b;
        }
        case VariantType::Float64: {
            double a = 0.0;
            double b = 1.0;
            return left.TryGetFloat64(a) && right.TryGetFloat64(b) && DoubleToBits(a) == DoubleToBits(b);
        }
        case VariantType::Vec2: {
            Vec2 a;
            Vec2 b;
            return left.TryGetVec2(a) && right.TryGetVec2(b) && a.x == b.x && a.y == b.y;
        }
        case VariantType::Vec3: {
            Vec3 a{};
            Vec3 b{};
            return left.TryGetVec3(a) && right.TryGetVec3(b) && a.x == b.x && a.y == b.y && a.z == b.z;
        }
        case VariantType::Vec4: {
            Vec4 a{};
            Vec4 b{};
            return left.TryGetVec4(a) && right.TryGetVec4(b) && a.x == b.x && a.y == b.y && a.z == b.z &&
                   a.w == b.w;
        }
        case VariantType::Quat: {
            Quat a{};
            Quat b{};
            return left.TryGetQuat(a) && right.TryGetQuat(b) && a.x == b.x && a.y == b.y && a.z == b.z &&
                   a.w == b.w;
        }
        case VariantType::Color: {
            Color a{};
            Color b{};
            return left.TryGetColor(a) && right.TryGetColor(b) && a.r == b.r && a.g == b.g && a.b == b.b &&
                   a.a == b.a;
        }
        case VariantType::Rect2: {
            Rect2 a;
            Rect2 b;
            return left.TryGetRect2(a) && right.TryGetRect2(b) && a.position.x == b.position.x &&
                   a.position.y == b.position.y && a.size.x == b.size.x && a.size.y == b.size.y;
        }
        case VariantType::EntityHandle: {
            ReflectionEntityHandle a{};
            ReflectionEntityHandle b{};
            return left.TryGetEntityHandle(a) && right.TryGetEntityHandle(b) && a == b;
        }
        case VariantType::AssetHandle: {
            AssetHandle a{};
            AssetHandle b{};
            return left.TryGetAssetHandle(a) && right.TryGetAssetHandle(b) && a == b;
        }
        case VariantType::StringName: {
            StringName a;
            StringName b;
            return left.TryGetStringName(a) && right.TryGetStringName(b) && a == b;
        }
        case VariantType::String:
            return left.AsStringView() == right.AsStringView();
        case VariantType::Callable: {
            CallableRef a{};
            CallableRef b{};
            return left.TryGetCallable(a) && right.TryGetCallable(b) && a.target == b.target &&
                   a.methodId == b.methodId && a.scriptSlot == b.scriptSlot;
        }
        case VariantType::Array:
        case VariantType::Dictionary:
            return false;
    }
    return false;
}

StringName InternOrEmpty(ClassDB& db, const char* text) noexcept {
    Result<StringName> res = db.InternName(StringView(text));
    return res.IsOk() ? res.Value() : StringName();
}

template <typename T>
void ShuffleArray(T* items, size_t count, Pcg32& rng) noexcept {
    if (count < 2) {
        return;
    }
    for (size_t i = count - 1; i > 0; --i) {
        uint32_t j = 0;
        (void)rng.NextBound(static_cast<uint32_t>(i + 1), j);
        if (j != i) {
            T tmp = std::move(items[i]);
            items[i] = std::move(items[j]);
            items[j] = std::move(tmp);
        }
    }
}

// ============================================================================
// SUITE 1: Variant Type Tags, Layout Freeze, Invalid/Reserved Tags & COW OOM
// ============================================================================
void RunVariantTagSuite(SuiteReport& suite, HeapAllocator& heap) {
    const uint64_t activeBefore = heap.ActiveCount();
    const AllocatorContext alloc = heap.Context();

    // 1.1 Exhaustive 256-tag sweep (0..255).
    {
        Variant liveString;
        CHECK(suite, liveString.TrySetString(alloc, StringView("sentinel_payload")));
        CHECK(suite, liveString.StringUseCount() == 1u);

        for (uint32_t rawTag = 0; rawTag < 256u; ++rawTag) {
            const VariantType tag = static_cast<VariantType>(rawTag);
            const bool known = IsKnownVariantType(tag);
            const bool supported = IsSupportedVariantType(tag);
            const bool isReserved = (tag == VariantType::Array || tag == VariantType::Dictionary);

            CHECK(suite, known == (rawTag < kVariantTypeCount));
            CHECK(suite, supported == (rawTag < kVariantTypeCount && !isReserved));

            const char* typeName = VariantTypeName(tag);
            CHECK(suite, typeName != nullptr);
            if (!known) {
                CHECK(suite, StringView(typeName) == StringView("Invalid"));
            } else {
                CHECK(suite, StringView(typeName) != StringView("Invalid"));
            }

            size_t rawSize = 0;
            size_t rawAlign = 0;
            const bool hasLayout = VariantRawLayout(tag, rawSize, rawAlign);
            const bool expectLayout = supported && tag != VariantType::Nil;
            CHECK(suite, hasLayout == expectLayout);
            if (hasLayout) {
                CHECK(suite, rawSize > 0 && IsPowerOfTwo(rawAlign));
                // Do not mix pointer-width-dependent StringView/StringName sizes into cross-target hash.
                MixHashU64(suite.hash, static_cast<uint64_t>(rawTag) | UINT64_C(0x1000));
            } else {
                MixHashU64(suite.hash, static_cast<uint64_t>(rawTag) | UINT64_C(0x2000));
            }

            if (isReserved || !known) {
                Variant bad;
                PokeVariantTag(bad, static_cast<uint8_t>(rawTag));
                CHECK(suite, ReadVariantTag(bad) == static_cast<uint8_t>(rawTag));
                CHECK(suite, bad.Type() == tag);

                const Result<void> val = bad.Validate();
                const ErrorCode expectedCode =
                        isReserved ? ErrorCode::UnsupportedPlatform : ErrorCode::InvalidArgument;
                CHECK(suite, val.IsErr() && val.Code() == expectedCode && val.GetError().position == rawTag);

                // TryCopyFrom into live String must fail and preserve String & useCount.
                const Result<void> copyRes = liveString.TryCopyFrom(bad);
                CHECK(suite, copyRes.IsErr() && copyRes.Code() == expectedCode);
                CHECK(suite, liveString.Type() == VariantType::String &&
                                     liveString.AsStringView() == StringView("sentinel_payload") &&
                                     liveString.StringUseCount() == 1u);

                // Copy-construct from invalid tag degrades cleanly to Nil.
                Variant copyCtor(bad);
                CHECK(suite, copyCtor.IsNil() && copyCtor.Validate().IsOk());

                // Copy-assign from invalid tag onto a shared String releases cleanly to Nil.
                Variant sharedCopy(liveString);
                CHECK(suite, liveString.StringUseCount() == 2u);
                sharedCopy = bad;
                CHECK(suite, sharedCopy.IsNil() && liveString.StringUseCount() == 1u);

                // Conversion from bad tag to valid target rejected, sentinel untouched.
                Variant outSentinel = Variant::FromInt64(777);
                const Result<void> fromBad = bad.TryConvertTo(VariantType::Int64, alloc, outSentinel);
                int64_t outVal = 0;
                CHECK(suite, fromBad.IsErr() && fromBad.Code() == expectedCode &&
                                     outSentinel.TryGetInt64(outVal) && outVal == 777);

                // Conversion from valid source to bad/reserved target rejected, sentinel untouched.
                const Result<void> toBad = Variant::FromInt64(1).TryConvertTo(tag, alloc, outSentinel);
                CHECK(suite, toBad.IsErr() && toBad.Code() == ErrorCode::InvalidArgument &&
                                     outSentinel.TryGetInt64(outVal) && outVal == 777);

                // All typed getters must return false and preserve out params.
                bool bOut = true;
                int64_t iOut = -11;
                double dOut = 3.25;
                CHECK(suite, !bad.TryGetBool(bOut) && bOut);
                CHECK(suite, !bad.TryGetInt64(iOut) && iOut == -11);
                CHECK(suite, !bad.TryGetFloat64(dOut) && dOut == 3.25);
                CHECK(suite, bad.AsStringView().IsEmpty() && bad.StringUseCount() == 0u);

                bad.SetNil();
                CHECK(suite, bad.IsNil() && bad.Validate().IsOk());
                MixHashU64(suite.hash, static_cast<uint64_t>(val.Code()) * 512u + rawTag);
            }
        }
    }
    CHECK(suite, heap.ActiveCount() == activeBefore);

    // 1.2 Malformed payloads on valid tags (null String payload, empty StringName, partial Callable).
    {
        Variant nullString;
        PokeVariantTag(nullString, static_cast<uint8_t>(VariantType::String));
        const Result<void> nullStrVal = nullString.Validate();
        CHECK(suite, nullStrVal.IsErr() && nullStrVal.Code() == ErrorCode::InvalidState);
        CHECK(suite, nullString.AsStringView().IsEmpty() && nullString.StringUseCount() == 0u);
        Variant dest = Variant::FromInt64(99);
        CHECK(suite, dest.TryCopyFrom(nullString).IsErr() && dest.Type() == VariantType::Int64);
        nullString.SetNil();
        CHECK(suite, nullString.IsNil());

        Variant badSn = Variant::FromStringName(StringName());
        const Result<void> badSnVal = badSn.Validate();
        CHECK(suite, badSnVal.IsErr() && badSnVal.Code() == ErrorCode::InvalidArgument);
        StringName snOut;
        CHECK(suite, !badSn.TryGetStringName(snOut) && !snOut.IsValid());
        Variant convOut = Variant::FromBool(true);
        CHECK(suite, badSn.TryConvertTo(VariantType::String, alloc, convOut).IsErr() &&
                             convOut.Type() == VariantType::Bool);

        const ReflectionEntityRef validRef{UINT64_C(0x1001), ReflectionEntityHandle{5u, 2u}};
        const CallableRef badCallables[] = {
                CallableRef{ReflectionEntityRef{0, ReflectionEntityHandle{0, 0}}, 0, 0},
                CallableRef{ReflectionEntityRef{0, ReflectionEntityHandle{5u, 2u}}, 10u, 0u},
                CallableRef{ReflectionEntityRef{UINT64_C(0x1001), ReflectionEntityHandle{0u, 2u}}, 10u, 0u},
                CallableRef{ReflectionEntityRef{UINT64_C(0x1001), ReflectionEntityHandle{5u, 0u}}, 10u, 0u},
                CallableRef{validRef, 0u, 1u},
        };
        for (size_t i = 0; i < sizeof(badCallables) / sizeof(badCallables[0]); ++i) {
            const Variant v = Variant::FromCallable(badCallables[i]);
            const Result<void> res = v.Validate();
            CHECK(suite, res.IsErr() && res.Code() == ErrorCode::InvalidArgument);
            MixHashU64(suite.hash, static_cast<uint64_t>(res.Code()) + i * 17u);
        }
        const CallableRef goodCallableMin{validRef, 1u, 0u};
        const CallableRef goodCallableMax{validRef, UINT32_MAX, UINT32_MAX};
        CHECK(suite, Variant::FromCallable(goodCallableMin).Validate().IsOk());
        CHECK(suite, Variant::FromCallable(goodCallableMax).Validate().IsOk());
    }

    // 1.3 Cross-tag getter isolation across all 15 supported Variant types.
    {
        StringInternTable table(alloc);
        StringName sn;
        CHECK(suite, table.TryIntern(StringView("AlphaName"), sn));
        const ReflectionEntityRef ref{UINT64_C(0xABCDEF01), ReflectionEntityHandle{11u, 7u}};
        const CallableRef cb{ref, 33u, 4u};
        Variant strVar;
        CHECK(suite, strVar.TrySetString(alloc, StringView("OwnedText")));

        const Variant samples[15] = {
                Variant(),
                Variant::FromBool(true),
                Variant::FromInt64(-123456789LL),
                Variant::FromFloat64(-6.25),
                Variant::FromVec2(Vec2(1.25f, -3.5f)),
                Variant::FromVec3(Vec3{1.0f, 2.0f, 3.0f}),
                Variant::FromVec4(Vec4{1.0f, 2.0f, 3.0f, 4.0f}),
                Variant::FromQuat(Quat{0.0f, 0.5f, 0.5f, 0.75f}),
                Variant::FromColor(Color{0.25f, 0.5f, 0.75f, 1.0f}),
                Variant::FromRect2(Rect2(Vec2(2.0f, 4.0f), Vec2(8.0f, 16.0f))),
                Variant::FromEntityHandle(ReflectionEntityHandle{11u, 7u}),
                Variant::FromAssetHandle(AssetHandle{UINT64_C(0x1122334455667788)}),
                Variant::FromStringName(sn),
                strVar,
                Variant::FromCallable(cb),
        };

        for (size_t i = 0; i < 15; ++i) {
            const Variant& v = samples[i];
            CHECK(suite, v.Validate().IsOk());
            bool b = false;
            int64_t i64 = 42;
            double f64 = 9.5;
            Vec2 v2(9.0f, 9.0f);
            Vec3 v3{9.0f, 9.0f, 9.0f};
            Vec4 v4{9.0f, 9.0f, 9.0f, 9.0f};
            Quat q{9.0f, 9.0f, 9.0f, 9.0f};
            Color c{9.0f, 9.0f, 9.0f, 9.0f};
            Rect2 r(Vec2(9.0f, 9.0f), Vec2(9.0f, 9.0f));
            ReflectionEntityHandle eh{99u, 99u};
            AssetHandle ah{99u};
            StringName outSn;
            CallableRef outCb{ReflectionEntityRef{9u, ReflectionEntityHandle{9u, 9u}}, 9u, 9u};

            CHECK(suite, v.TryGetBool(b) == (v.Type() == VariantType::Bool));
            CHECK(suite, v.TryGetInt64(i64) == (v.Type() == VariantType::Int64));
            CHECK(suite, v.TryGetFloat64(f64) == (v.Type() == VariantType::Float64));
            CHECK(suite, v.TryGetVec2(v2) == (v.Type() == VariantType::Vec2));
            CHECK(suite, v.TryGetVec3(v3) == (v.Type() == VariantType::Vec3));
            CHECK(suite, v.TryGetVec4(v4) == (v.Type() == VariantType::Vec4));
            CHECK(suite, v.TryGetQuat(q) == (v.Type() == VariantType::Quat));
            CHECK(suite, v.TryGetColor(c) == (v.Type() == VariantType::Color));
            CHECK(suite, v.TryGetRect2(r) == (v.Type() == VariantType::Rect2));
            CHECK(suite, v.TryGetEntityHandle(eh) == (v.Type() == VariantType::EntityHandle));
            CHECK(suite, v.TryGetAssetHandle(ah) == (v.Type() == VariantType::AssetHandle));
            CHECK(suite, v.TryGetStringName(outSn) == (v.Type() == VariantType::StringName));
            CHECK(suite, v.TryGetCallable(outCb) == (v.Type() == VariantType::Callable));

            if (v.Type() != VariantType::Int64) {
                CHECK(suite, i64 == 42);
            }
            if (v.Type() != VariantType::Float64) {
                CHECK(suite, f64 == 9.5);
            }
            if (v.Type() != VariantType::EntityHandle) {
                CHECK(suite, eh.index == 99u && eh.generation == 99u);
            }
            if (v.Type() != VariantType::String) {
                CHECK(suite, v.AsStringView().IsEmpty() && v.StringUseCount() == 0u);
            } else {
                CHECK(suite, v.AsStringView() == StringView("OwnedText") && v.StringUseCount() == 2u);
            }
            MixHashU64(suite.hash, static_cast<uint64_t>(v.Type()) * 31u + i);
        }
    }
    CHECK(suite, heap.ActiveCount() == activeBefore);

    // 1.4 COW String fanout, embedded NUL, empty string, large string, and multi-stage OOM preservation.
    {
        // Invalid AllocatorContext must fail cleanly without altering previous value.
        Variant v = Variant::FromInt64(88);
        CHECK(suite, !v.TrySetString(AllocatorContext{}, StringView("nope")));
        int64_t preserved = 0;
        CHECK(suite, v.Type() == VariantType::Int64 && v.TryGetInt64(preserved) && preserved == 88);

        // Empty string and embedded NUL bytes.
        CHECK(suite, v.TrySetString(alloc, StringView("")));
        CHECK(suite, v.Validate().IsOk() && v.AsStringView().IsEmpty() && v.StringUseCount() == 1u);

        const char nulBytes[7] = {'a', '\0', 'b', '\0', 'c', 'd', '\0'};
        const StringView nulView(nulBytes, 7);
        CHECK(suite, v.TrySetString(alloc, nulView));
        CHECK(suite, v.AsStringView().Size() == 7 && memcmp(v.AsStringView().Data(), nulBytes, 7) == 0);
        MixHashBytes(suite.hash, v.AsStringView().Data(), v.AsStringView().Size());

        // Large 4096-byte string with 8-way COW fanout.
        char largeBuf[4096];
        for (size_t i = 0; i < sizeof(largeBuf); ++i) {
            largeBuf[i] = static_cast<char>('A' + (i % 26u));
        }
        const StringView largeView(largeBuf, sizeof(largeBuf));
        CHECK(suite, v.TrySetString(alloc, largeView));
        CHECK(suite, v.StringUseCount() == 1u);

        Variant aliases[8];
        for (size_t i = 0; i < 8; ++i) {
            aliases[i] = v;
            CHECK(suite, v.StringUseCount() == static_cast<uint32_t>(i + 2u));
            CHECK(suite, aliases[i].AsStringView() == largeView);
        }
        // Self-copy and self-assign must not corrupt refcount.
        Variant& selfRef = aliases[0];
        CHECK(suite, selfRef.TryCopyFrom(selfRef).IsOk());
        selfRef = *(&selfRef);
        CHECK(suite, v.StringUseCount() == 9u);

        // Detach one alias via TrySetString; others stay shared at count 8.
        CHECK(suite, aliases[3].TrySetString(alloc, StringView("detached")));
        CHECK(suite, aliases[3].StringUseCount() == 1u && v.StringUseCount() == 8u);
        CHECK(suite, aliases[3].AsStringView() == StringView("detached"));
        CHECK(suite, aliases[4].AsStringView() == largeView);

        // Move one alias onto another live String alias.
        aliases[3] = std::move(aliases[4]);
        CHECK(suite, aliases[4].IsNil() && aliases[3].AsStringView() == largeView && v.StringUseCount() == 8u);

        // Multi-stage OOM injection on TrySetString (fails 1st alloc: control block; 2nd alloc: string buffer).
        FaultAllocator fault(heap);
        Variant keep;
        CHECK(suite, keep.TrySetString(alloc, StringView("keep_intact")));
        const uint64_t blocksBeforeOom = heap.ActiveCount();
        const uint64_t bytesBeforeOom = heap.ActiveBytes();
        for (uint64_t failStep = 1; failStep <= 2; ++failStep) {
            fault.FailOnNth(failStep);
            const bool setOk = keep.TrySetString(fault.Context(), largeView);
            CHECK(suite, !setOk);
            CHECK(suite, fault.InjectedFailures() == 1u);
            CHECK(suite, keep.Type() == VariantType::String && keep.AsStringView() == StringView("keep_intact") &&
                                 keep.StringUseCount() == 1u);
            CHECK(suite, heap.ActiveCount() == blocksBeforeOom && heap.ActiveBytes() == bytesBeforeOom);
        }
        // Succeeds on step 3 (beyond the 2 allocations required).
        fault.FailOnNth(3);
        CHECK(suite, keep.TrySetString(fault.Context(), largeView));
        CHECK(suite, keep.AsStringView() == largeView && fault.InjectedFailures() == 0u);

        // Multi-stage OOM on StringName -> String conversion.
        StringInternTable snTable(alloc);
        StringName longName;
        CHECK(suite, snTable.TryIntern(StringView("LongReflectionSymbolNameForOomCheck_1234567890"), longName));
        const Variant snVar = Variant::FromStringName(longName);
        for (uint64_t failStep = 1; failStep <= 2; ++failStep) {
            fault.FailOnNth(failStep);
            Variant convSentinel = Variant::FromInt64(5150);
            const uint64_t blkBefore = heap.ActiveCount();
            const Result<void> convRes = snVar.TryConvertTo(VariantType::String, fault.Context(), convSentinel);
            int64_t checkVal = 0;
            CHECK(suite, convRes.IsErr() && convRes.Code() == ErrorCode::OutOfMemory);
            CHECK(suite, convSentinel.TryGetInt64(checkVal) && checkVal == 5150);
            CHECK(suite, heap.ActiveCount() == blkBefore);
        }
    }

    // 1.5 Round 6 Variant hardening: invalid UTF-8 rejection with exact offset, stale StringName rejection,
    //     same-payload alias assignment & move-assign safety.
    {
        // Invalid UTF-8 sequences rejected by TrySetString (preserving prior value) and TryFromString (InvalidEncoding + exact offset).
        const char badOverlong[2] = {static_cast<char>(0xC0), static_cast<char>(0xAF)};
        const char badLoneCont[1] = {static_cast<char>(0x80)};
        const char badTruncated[2] = {static_cast<char>(0xE2), static_cast<char>(0x82)};
        const char badSurrogate[3] = {static_cast<char>(0xED), static_cast<char>(0xA0), static_cast<char>(0x80)};
        const char badAboveMax[4] = {static_cast<char>(0xF4), static_cast<char>(0x90), static_cast<char>(0x80),
                                     static_cast<char>(0x80)};
        const char badWithPrefix[6] = {'o', 'k', '_', static_cast<char>(0xFF), 'x', 'y'};
        struct BadUtf8Case {
            const char* data;
            size_t len;
            uint32_t expectedPos;
        };
        const BadUtf8Case badUtf8Cases[] = {
                {badOverlong, sizeof(badOverlong), 0u},
                {badLoneCont, sizeof(badLoneCont), 0u},
                {badTruncated, sizeof(badTruncated), 0u},
                {badSurrogate, sizeof(badSurrogate), 0u},
                {badAboveMax, sizeof(badAboveMax), 0u},
                {badWithPrefix, sizeof(badWithPrefix), 3u},
        };
        Variant kept;
        CHECK(suite, kept.TrySetString(alloc, StringView("intact_utf8")));
        for (size_t i = 0; i < sizeof(badUtf8Cases) / sizeof(badUtf8Cases[0]); ++i) {
            const StringView badView(badUtf8Cases[i].data, badUtf8Cases[i].len);
            CHECK(suite, !kept.TrySetString(alloc, badView));
            CHECK(suite, kept.AsStringView() == StringView("intact_utf8") && kept.StringUseCount() == 1u);
            const Result<Variant> fromRes = Variant::TryFromString(alloc, badView);
            CHECK(suite, fromRes.IsErr() && fromRes.Code() == ErrorCode::InvalidEncoding &&
                                 fromRes.GetError().position == badUtf8Cases[i].expectedPos);
            MixHashU64(suite.hash, static_cast<uint64_t>(fromRes.Code()) * 37u + fromRes.GetError().position + i);
        }
        // TryFromString with invalid allocator returns InvalidArgument; valid multi-byte UTF-8 succeeds.
        const Result<Variant> badAllocStr = Variant::TryFromString(AllocatorContext{}, StringView("abc"));
        CHECK(suite, badAllocStr.IsErr() && badAllocStr.Code() == ErrorCode::InvalidArgument);
        const char validUtf8[10] = {static_cast<char>(0xC3), static_cast<char>(0xA9), static_cast<char>(0xE4),
                                    static_cast<char>(0xB8), static_cast<char>(0xAD), static_cast<char>(0xF0),
                                    static_cast<char>(0x9F), static_cast<char>(0x98), static_cast<char>(0x80), '!'};
        const Result<Variant> goodUtf8 = Variant::TryFromString(alloc, StringView(validUtf8, sizeof(validUtf8)));
        CHECK(suite, goodUtf8.IsOk() && goodUtf8.Value().Validate().IsOk() &&
                             goodUtf8.Value().AsStringView() == StringView(validUtf8, sizeof(validUtf8)));

        // Stale StringName (intern table destroyed) rejected with InvalidHandle by Validate, TryGetStringName, TryConvertTo.
        StringName staleSn;
        {
            StringInternTable tempTable(alloc);
            CHECK(suite, tempTable.TryIntern(StringView("EphemeralSymbol"), staleSn));
            CHECK(suite, staleSn.IsValid() && staleSn.View().Data() != nullptr);
        }
        CHECK(suite, staleSn.IsValid() && staleSn.View().Data() == nullptr);
        const Variant staleVar = Variant::FromStringName(staleSn);
        const Result<void> staleVal = staleVar.Validate();
        CHECK(suite, staleVal.IsErr() && staleVal.Code() == ErrorCode::InvalidHandle);
        StringName outSn;
        CHECK(suite, !staleVar.TryGetStringName(outSn) && !outSn.IsValid());
        Variant convSentinel = Variant::FromInt64(9090);
        const Result<void> staleConv = staleVar.TryConvertTo(VariantType::String, alloc, convSentinel);
        int64_t staleCheck = 0;
        CHECK(suite, staleConv.IsErr() && staleConv.Code() == ErrorCode::InvalidHandle &&
                             convSentinel.TryGetInt64(staleCheck) && staleCheck == 9090);
        MixHashU64(suite.hash, static_cast<uint64_t>(staleVal.Code()) ^ UINT64_C(0x57A1E));

        // Same-payload String alias copy-assign, TryCopyFrom, and move-assign safety.
        Variant a;
        CHECK(suite, a.TrySetString(alloc, StringView("shared_cow_payload")));
        Variant b = a;
        CHECK(suite, a.StringUseCount() == 2u && b.StringUseCount() == 2u);
        CHECK(suite, b.TryCopyFrom(a).IsOk() && a.StringUseCount() == 2u);
        b = a;
        CHECK(suite, a.StringUseCount() == 2u && b.AsStringView() == StringView("shared_cow_payload"));
        b = std::move(a);
        CHECK(suite, a.IsNil() && b.StringUseCount() == 1u && b.AsStringView() == StringView("shared_cow_payload"));
    }
    CHECK(suite, heap.ActiveCount() == activeBefore);
}

// ============================================================================
// SUITE 2: Lossless Numeric Bounds & Exhaustive 15x17 Conversion Matrix
// ============================================================================
void RunNumericBoundsSuite(SuiteReport& suite, HeapAllocator& heap, uint64_t seed) {
    const uint64_t activeBefore = heap.ActiveCount();
    const AllocatorContext alloc = heap.Context();

    // 2.1 Exhaustive 15 x 17 conversion matrix (plus unknown targets 17, 128, 255).
    {
        StringInternTable table(alloc);
        StringName sn;
        CHECK(suite, table.TryIntern(StringView("MatrixSymbol"), sn));
        const ReflectionEntityRef ref{UINT64_C(0x9001), ReflectionEntityHandle{3u, 1u}};
        const CallableRef cb{ref, 7u, 0u};
        Variant strSrc;
        CHECK(suite, strSrc.TrySetString(alloc, StringView("1")));

        const Variant sources[15] = {
                Variant(),
                Variant::FromBool(true),
                Variant::FromInt64(1),
                Variant::FromFloat64(1.0),
                Variant::FromVec2(Vec2(1.0f, 2.0f)),
                Variant::FromVec3(Vec3{1.0f, 2.0f, 3.0f}),
                Variant::FromVec4(Vec4{1.0f, 2.0f, 3.0f, 4.0f}),
                Variant::FromQuat(Quat{0.0f, 0.0f, 0.0f, 1.0f}),
                Variant::FromColor(Color{0.5f, 0.5f, 0.5f, 1.0f}),
                Variant::FromRect2(Rect2(Vec2(0.0f, 0.0f), Vec2(4.0f, 4.0f))),
                Variant::FromEntityHandle(ReflectionEntityHandle{3u, 1u}),
                Variant::FromAssetHandle(AssetHandle{77u}),
                Variant::FromStringName(sn),
                strSrc,
                Variant::FromCallable(cb),
        };

        auto isAllowedCrossConversion = [](VariantType src, VariantType dst) noexcept -> bool {
            if (!IsSupportedVariantType(dst)) {
                return false;
            }
            if (src == dst) {
                return true;
            }
            if (src == VariantType::Bool && (dst == VariantType::Int64 || dst == VariantType::Float64)) {
                return true;
            }
            if (src == VariantType::Int64 && (dst == VariantType::Bool || dst == VariantType::Float64)) {
                return true;
            }
            if (src == VariantType::Float64 && (dst == VariantType::Int64 || dst == VariantType::Bool)) {
                return true;
            }
            if (src == VariantType::StringName && dst == VariantType::String) {
                return true;
            }
            return false;
        };

        for (size_t si = 0; si < 15; ++si) {
            const Variant& src = sources[si];
            for (uint32_t dt = 0; dt < kVariantTypeCount; ++dt) {
                const VariantType dst = static_cast<VariantType>(dt);
                Variant out = Variant::FromInt64(-9999);
                const Result<void> res = src.TryConvertTo(dst, alloc, out);
                const bool expectOk = isAllowedCrossConversion(src.Type(), dst);
                CHECK(suite, res.IsOk() == expectOk);
                if (expectOk) {
                    CHECK(suite, out.Type() == dst && out.Validate().IsOk());
                    if (src.Type() == dst) {
                        CHECK(suite, ExactVariantEqual(src, out));
                    }
                    MixHashU64(suite.hash, (static_cast<uint64_t>(src.Type()) << 8u) | dt | UINT64_C(0x10000));
                } else {
                    int64_t sentinel = 0;
                    CHECK(suite, res.Code() == ErrorCode::InvalidArgument);
                    CHECK(suite, out.Type() == VariantType::Int64 && out.TryGetInt64(sentinel) && sentinel == -9999);
                    MixHashU64(suite.hash, (static_cast<uint64_t>(src.Type()) << 8u) | dt | UINT64_C(0x20000));
                }
            }
        }
    }

    // 2.2 Int64 <-> Bool strictness.
    {
        const int64_t rejectBools[] = {
                std::numeric_limits<int64_t>::min(),
                std::numeric_limits<int64_t>::min() + 1,
                -100,
                -2,
                -1,
                2,
                3,
                255,
                256,
                INT32_MAX,
                static_cast<int64_t>(UINT32_MAX),
                INT64_C(1) << 53,
                std::numeric_limits<int64_t>::max(),
        };
        for (size_t i = 0; i < sizeof(rejectBools) / sizeof(rejectBools[0]); ++i) {
            Variant out = Variant::FromBool(true);
            const Result<void> r = Variant::FromInt64(rejectBools[i]).TryConvertTo(VariantType::Bool, alloc, out);
            bool sentinel = false;
            CHECK(suite, r.IsErr() && r.Code() == ErrorCode::InvalidArgument && out.TryGetBool(sentinel) && sentinel);
        }
        Variant out;
        bool bVal = true;
        CHECK(suite, Variant::FromInt64(0).TryConvertTo(VariantType::Bool, alloc, out).IsOk() &&
                             out.TryGetBool(bVal) && !bVal);
        CHECK(suite, Variant::FromInt64(1).TryConvertTo(VariantType::Bool, alloc, out).IsOk() &&
                             out.TryGetBool(bVal) && bVal);
    }

    // 2.3 IEEE-754 Int64 <-> Float64 precision & range boundaries.
    {
        constexpr int64_t kTwo53 = INT64_C(9007199254740992); // 2^53
        constexpr int64_t kMaxExactInt64InDouble = INT64_C(9223372036854774784); // 2^63 - 1024
        constexpr int64_t kMinInt64 = std::numeric_limits<int64_t>::min();       // -2^63
        constexpr int64_t kMaxInt64 = std::numeric_limits<int64_t>::max();       // 2^63 - 1

        auto verifyInt64DoubleOracle = [&](int64_t value) {
            const bool expectedExact = IsExactInt64InDouble(value);
            Variant outF64 = Variant::FromInt64(31337);
            const Result<void> toF64 = Variant::FromInt64(value).TryConvertTo(VariantType::Float64, alloc, outF64);
            CHECK(suite, toF64.IsOk() == expectedExact);
            if (expectedExact) {
                double dVal = 0.0;
                CHECK(suite, outF64.TryGetFloat64(dVal));
                Variant backI64 = Variant::FromBool(false);
                const Result<void> toI64 = outF64.TryConvertTo(VariantType::Int64, alloc, backI64);
                int64_t roundTripped = 0;
                CHECK(suite, toI64.IsOk() && backI64.TryGetInt64(roundTripped) && roundTripped == value);
                MixHashU64(suite.hash, DoubleToBits(dVal));
                MixHashU64(suite.hash, static_cast<uint64_t>(roundTripped));
            } else {
                int64_t sentinel = 0;
                CHECK(suite, toF64.Code() == ErrorCode::InvalidArgument);
                CHECK(suite, outF64.Type() == VariantType::Int64 && outF64.TryGetInt64(sentinel) && sentinel == 31337);
                MixHashU64(suite.hash, static_cast<uint64_t>(value) ^ UINT64_C(0xBAD53000));
            }
        };

        // Sweep around +2^53 and -2^53.
        for (int64_t delta = -16; delta <= 16; ++delta) {
            verifyInt64DoubleOracle(kTwo53 + delta);
            verifyInt64DoubleOracle(-kTwo53 + delta);
        }
        // Sweep all powers of two +/-1 for k = 0..62.
        for (uint32_t k = 0; k <= 62; ++k) {
            const int64_t p = INT64_C(1) << k;
            verifyInt64DoubleOracle(p);
            verifyInt64DoubleOracle(-p);
            if (k < 62) {
                verifyInt64DoubleOracle(p - 1);
                verifyInt64DoubleOracle(p + 1);
                verifyInt64DoubleOracle(-p - 1);
                verifyInt64DoubleOracle(-p + 1);
            }
        }
        // Sweep extreme ends near INT64_MIN and INT64_MAX.
        const int64_t extremeInt64s[] = {
                kMinInt64,
                kMinInt64 + 1,
                kMinInt64 + 512,
                kMinInt64 + 1023,
                kMinInt64 + 1024, // exact: -2^63 + 2^10
                kMinInt64 + 1025,
                kMinInt64 + 2048, // exact: -2^63 + 2^11
                kMaxExactInt64InDouble - 1024, // exact: 2^63 - 2048
                kMaxExactInt64InDouble - 1,
                kMaxExactInt64InDouble,        // exact: 2^63 - 1024 (largest exact int64 in double)
                kMaxExactInt64InDouble + 1,    // lossy
                kMaxExactInt64InDouble + 512,  // lossy (rounds to 2^63)
                kMaxInt64 - 1,
                kMaxInt64,
        };
        for (size_t i = 0; i < sizeof(extremeInt64s) / sizeof(extremeInt64s[0]); ++i) {
            verifyInt64DoubleOracle(extremeInt64s[i]);
        }

        // Deterministic randomized property sweep (512 PCG32 samples across bit widths 0..63).
        Pcg32 rng(seed, UINT64_C(0x4E554D02));
        for (uint32_t i = 0; i < 512; ++i) {
            const uint32_t shift = i % 64u;
            uint64_t raw = rng.NextU64();
            if (shift > 0 && (i & 1u) != 0u) {
                raw &= (~UINT64_C(0) << shift); // bias half the samples toward trailing zeros (exact candidates)
            }
            const int64_t sample = static_cast<int64_t>(raw);
            verifyInt64DoubleOracle(sample);
        }
    }

    // 2.4 Float64 -> Int64 & Float64 -> Bool boundary, subnormal, infinity, NaN sweep.
    {
        // Exact Float64 -> Int64 cases.
        struct ExactF64Case {
            double input;
            int64_t expected;
        };
        const ExactF64Case exactCases[] = {
                {0.0, 0},
                {-0.0, 0},
                {1.0, 1},
                {-1.0, -1},
                {9007199254740992.0, INT64_C(9007199254740992)},
                {-9007199254740992.0, INT64_C(-9007199254740992)},
                {9223372036854774784.0, INT64_C(9223372036854774784)}, // 0x1.fffffffffffffp+62
                {-9223372036854775808.0, std::numeric_limits<int64_t>::min()}, // -0x1p63
        };
        for (size_t i = 0; i < sizeof(exactCases) / sizeof(exactCases[0]); ++i) {
            Variant out;
            const Result<void> res =
                    Variant::FromFloat64(exactCases[i].input).TryConvertTo(VariantType::Int64, alloc, out);
            int64_t got = 0;
            CHECK(suite, res.IsOk() && out.TryGetInt64(got) && got == exactCases[i].expected);
            MixHashU64(suite.hash, static_cast<uint64_t>(got));
        }

        // Rejected Float64 -> Int64 cases (fractional, subnormal, out-of-range, +/-Inf, qNaN, -qNaN, sNaN).
        const double rejectF64ToI64[] = {
                BitsToDouble(UINT64_C(0x0000000000000001)), // +DBL_TRUE_MIN (subnormal)
                BitsToDouble(UINT64_C(0x8000000000000001)), // -DBL_TRUE_MIN (subnormal)
                DBL_MIN,
                -DBL_MIN,
                DBL_EPSILON,
                -DBL_EPSILON,
                1.0 - DBL_EPSILON,
                1.0 + DBL_EPSILON,
                -1.0 - DBL_EPSILON,
                0.5,
                -0.5,
                42.25,
                -42.75,
                9223372036854775808.0,  // +2^63 == kLimitInt64 (must reject without UB)
                -9223372036854777856.0, // next double below -2^63
                1e20,
                -1e20,
                DBL_MAX,
                -DBL_MAX,
                BitsToDouble(UINT64_C(0x7FF0000000000000)), // +Inf
                BitsToDouble(UINT64_C(0xFFF0000000000000)), // -Inf
                BitsToDouble(UINT64_C(0x7FF8000000000000)), // +qNaN
                BitsToDouble(UINT64_C(0xFFF8000000000000)), // -qNaN
                BitsToDouble(UINT64_C(0x7FF0000000000001)), // sNaN payload
        };
        for (size_t i = 0; i < sizeof(rejectF64ToI64) / sizeof(rejectF64ToI64[0]); ++i) {
            Variant out = Variant::FromInt64(12345);
            const Result<void> res =
                    Variant::FromFloat64(rejectF64ToI64[i]).TryConvertTo(VariantType::Int64, alloc, out);
            int64_t sentinel = 0;
            CHECK(suite, res.IsErr() && res.Code() == ErrorCode::InvalidArgument);
            CHECK(suite, out.Type() == VariantType::Int64 && out.TryGetInt64(sentinel) && sentinel == 12345);
            MixHashU64(suite.hash, static_cast<uint64_t>(res.Code()) * 64u + i);
        }

        // Float64 -> Bool: only 0.0 (-0.0) and 1.0 succeed.
        Variant bOut;
        bool bVal = true;
        CHECK(suite, Variant::FromFloat64(0.0).TryConvertTo(VariantType::Bool, alloc, bOut).IsOk() &&
                             bOut.TryGetBool(bVal) && !bVal);
        bVal = true;
        CHECK(suite, Variant::FromFloat64(-0.0).TryConvertTo(VariantType::Bool, alloc, bOut).IsOk() &&
                             bOut.TryGetBool(bVal) && !bVal);
        bVal = false;
        CHECK(suite, Variant::FromFloat64(1.0).TryConvertTo(VariantType::Bool, alloc, bOut).IsOk() &&
                             bOut.TryGetBool(bVal) && bVal);

        const double rejectF64ToBool[] = {
                -1.0,
                2.0,
                0.5,
                1.0 + DBL_EPSILON,
                1.0 - DBL_EPSILON,
                BitsToDouble(UINT64_C(0x0000000000000001)),
                BitsToDouble(UINT64_C(0x8000000000000001)),
                BitsToDouble(UINT64_C(0x7FF0000000000000)),
                BitsToDouble(UINT64_C(0xFFF0000000000000)),
                BitsToDouble(UINT64_C(0x7FF8000000000000)),
                BitsToDouble(UINT64_C(0x7FF0000000000001)),
        };
        for (size_t i = 0; i < sizeof(rejectF64ToBool) / sizeof(rejectF64ToBool[0]); ++i) {
            Variant sentinel = Variant::FromInt64(6789);
            const Result<void> res =
                    Variant::FromFloat64(rejectF64ToBool[i]).TryConvertTo(VariantType::Bool, alloc, sentinel);
            int64_t sv = 0;
            CHECK(suite, res.IsErr() && res.Code() == ErrorCode::InvalidArgument);
            CHECK(suite, sentinel.TryGetInt64(sv) && sv == 6789);
        }
    }

    CHECK(suite, heap.ActiveCount() == activeBefore);
}

// ============================================================================
// SUITE 3: Enum Unknown Value Rejection & ClassDB / Call Transactional Guards
// ============================================================================
struct EnumTestActor {
    uint64_t callCount = 0;
    int64_t lastPrimary = 0;
    int64_t lastSecondary = 0;
    int64_t arg16Sum = 0;
};

Result<Variant> DualEnumCall(void* instance, Span<const Variant> args) {
    auto* actor = static_cast<EnumTestActor*>(instance);
    int64_t a = 0;
    int64_t b = 0;
    if (args.Size() != 2 || !args[0].TryGetInt64(a) || !args[1].TryGetInt64(b)) {
        return Result<Variant>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("HardenRefl"), StringView("bad dual enum args"), 0});
    }
    ++actor->callCount;
    actor->lastPrimary = a;
    actor->lastSecondary = b;
    return Result<Variant>::Success(Variant::FromInt64(a ^ b));
}

Result<Variant> SixteenArgsVariantCall(void* instance, Span<const Variant> args) {
    auto* actor = static_cast<EnumTestActor*>(instance);
    if (args.Size() != kMaxMethodParameters) {
        return Result<Variant>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("HardenRefl"), StringView("expected 16 args"), 0});
    }
    int64_t sum = 0;
    for (size_t i = 0; i < kMaxMethodParameters; ++i) {
        int64_t v = 0;
        if (!args[i].TryGetInt64(v)) {
            return Result<Variant>::Failure(
                    Error{ErrorCode::InvalidArgument, StringView("HardenRefl"), StringView("bad int arg"), 0});
        }
        sum += v;
    }
    ++actor->callCount;
    actor->arg16Sum = sum;
    return Result<Variant>::Success(Variant::FromInt64(sum));
}

void SixteenArgsPtrCall(void* instance, const void* const* rawArgs, void* rawRet) {
    auto* actor = static_cast<EnumTestActor*>(instance);
    int64_t sum = 0;
    for (size_t i = 0; i < kMaxMethodParameters; ++i) {
        sum += *static_cast<const int64_t*>(rawArgs[i]);
    }
    ++actor->callCount;
    actor->arg16Sum = sum;
    *static_cast<int64_t*>(rawRet) = sum;
}

bool PushEnumVal(EnumInfo& info, ClassDB& db, const char* name, int64_t value) noexcept {
    EnumValueInfo entry;
    entry.name = InternOrEmpty(db, name);
    entry.value = value;
    return info.values.Reserve(info.values.Size() + 1) && info.values.TryPushBack(entry);
}

void RunEnumAndCallSuite(SuiteReport& suite, HeapAllocator& heap) {
    const uint64_t activeBefore = heap.ActiveCount();
    const AllocatorContext alloc = heap.Context();

    constexpr TypeGUID kPrimaryEnumGuid = UINT64_C(0xE001000000000001);
    constexpr TypeGUID kSecondaryEnumGuid = UINT64_C(0xE002000000000002);
    constexpr TypeGUID kActorTypeGuid = UINT64_C(0xA001000000000001);
    constexpr int64_t kMinI64 = std::numeric_limits<int64_t>::min();
    constexpr int64_t kMaxI64 = std::numeric_limits<int64_t>::max();

    // 3.1 Enum registration boundaries, extreme values, duplicates, and transactional rollback.
    {
        ClassDB db(alloc);

        // Register PrimaryEnum with extreme negative, zero, sparse positive, INT64_MAX.
        const int64_t primaryValues[7] = {kMinI64, -100, 0, 1, 2, 4, kMaxI64};
        const char* primaryNames[7] = {"MinExtreme", "Negative", "Zero", "One", "Two", "Four", "MaxExtreme"};
        EnumInfo primary;
        primary.enumGuid = kPrimaryEnumGuid;
        primary.name = InternOrEmpty(db, "PrimaryKind");
        primary.values = Array<EnumValueInfo>(alloc);
        for (size_t i = 0; i < 7; ++i) {
            CHECK(suite, PushEnumVal(primary, db, primaryNames[i], primaryValues[i]));
        }
        CHECK(suite, db.RegisterEnum(primary).IsOk());

        // Register SecondaryEnum with NO zero value: {10, 20}.
        EnumInfo secondary;
        secondary.enumGuid = kSecondaryEnumGuid;
        secondary.name = InternOrEmpty(db, "SecondaryMode");
        secondary.values = Array<EnumValueInfo>(alloc);
        CHECK(suite, PushEnumVal(secondary, db, "Fast", 10));
        CHECK(suite, PushEnumVal(secondary, db, "Safe", 20));
        CHECK(suite, db.RegisterEnum(secondary).IsOk());

        const size_t enumCountBefore = db.EnumCount();
        const uint64_t genBefore = db.Generation();

        // Malformed enum registrations must all fail with zero state mutation.
        {
            EnumInfo emptyName;
            emptyName.enumGuid = UINT64_C(0xE900);
            emptyName.values = Array<EnumValueInfo>(alloc);
            CHECK(suite, PushEnumVal(emptyName, db, "A", 1));
            const Result<void> r = db.RegisterEnum(emptyName);
            CHECK(suite, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
        }
        {
            EnumInfo emptyValName;
            emptyValName.enumGuid = UINT64_C(0xE901);
            emptyValName.name = InternOrEmpty(db, "BadValName");
            emptyValName.values = Array<EnumValueInfo>(alloc);
            EnumValueInfo badEntry;
            badEntry.value = 1;
            CHECK(suite, emptyValName.values.Reserve(1) && emptyValName.values.TryPushBack(badEntry));
            const Result<void> r = db.RegisterEnum(emptyValName);
            CHECK(suite, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
        }
        {
            EnumInfo dupExtremeVal;
            dupExtremeVal.enumGuid = UINT64_C(0xE902);
            dupExtremeVal.name = InternOrEmpty(db, "DupExtreme");
            dupExtremeVal.values = Array<EnumValueInfo>(alloc);
            CHECK(suite, PushEnumVal(dupExtremeVal, db, "A", kMinI64));
            CHECK(suite, PushEnumVal(dupExtremeVal, db, "B", kMinI64));
            const Result<void> r = db.RegisterEnum(dupExtremeVal);
            CHECK(suite, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
        }
        CHECK(suite, db.EnumCount() == enumCountBefore && db.Generation() == genBefore);

        // Register Actor type with dual-enum method (trailing default) and 16-param method.
        TypeInfo actor;
        actor.typeGuid = kActorTypeGuid;
        actor.name = InternOrEmpty(db, "EnumActor");
        actor.size = sizeof(EnumTestActor);
        actor.alignment = alignof(EnumTestActor);
        actor.isTriviallyRelocatable = true;
        actor.properties = Array<PropertyInfo>(alloc);
        actor.methods = Array<MethodInfo>(alloc);
        actor.signals = Array<SignalInfo>(alloc);

        MethodInfo dualMethod;
        dualMethod.name = InternOrEmpty(db, "apply_modes");
        dualMethod.returnType = VariantType::Int64;
        dualMethod.parameters = Array<ParameterInfo>(alloc);
        CHECK(suite, dualMethod.parameters.Reserve(2));
        ParameterInfo p0;
        p0.name = InternOrEmpty(db, "primary");
        p0.variantType = VariantType::Int64;
        p0.enumTypeGuid = kPrimaryEnumGuid;
        CHECK(suite, dualMethod.parameters.TryPushBack(p0));

        ParameterInfo p1;
        p1.name = InternOrEmpty(db, "secondary");
        p1.variantType = VariantType::Int64;
        p1.enumTypeGuid = kSecondaryEnumGuid;
        p1.hasDefaultValue = true;
        p1.defaultValue = Variant::FromInt64(20);
        CHECK(suite, dualMethod.parameters.TryPushBack(p1));
        dualMethod.variantCall = &DualEnumCall;

        MethodInfo maxParamsMethod;
        maxParamsMethod.name = InternOrEmpty(db, "sum16");
        maxParamsMethod.returnType = VariantType::Int64;
        maxParamsMethod.parameters = Array<ParameterInfo>(alloc);
        CHECK(suite, maxParamsMethod.parameters.Reserve(kMaxMethodParameters));
        for (uint32_t i = 0; i < kMaxMethodParameters; ++i) {
            char buf[8];
            snprintf(buf, sizeof(buf), "p%u", i);
            ParameterInfo pi;
            pi.name = InternOrEmpty(db, buf);
            pi.variantType = VariantType::Int64;
            CHECK(suite, maxParamsMethod.parameters.TryPushBack(pi));
        }
        maxParamsMethod.variantCall = &SixteenArgsVariantCall;
        maxParamsMethod.ptrCall = &SixteenArgsPtrCall;

        CHECK(suite, actor.methods.Reserve(2) && actor.methods.TryPushBack(std::move(dualMethod)) &&
                             actor.methods.TryPushBack(std::move(maxParamsMethod)));

        // Valid signal carrying an enum payload field.
        SignalInfo validSig;
        validSig.name = InternOrEmpty(db, "mode_changed");
        validSig.payloadFields = Array<ParameterInfo>(alloc);
        ParameterInfo sigField;
        sigField.name = InternOrEmpty(db, "new_mode");
        sigField.variantType = VariantType::Int64;
        sigField.enumTypeGuid = kPrimaryEnumGuid;
        sigField.hasDefaultValue = true;
        sigField.defaultValue = Variant::FromInt64(kMinI64);
        CHECK(suite, validSig.payloadFields.Reserve(1) && validSig.payloadFields.TryPushBack(sigField));
        CHECK(suite, actor.signals.Reserve(1) && actor.signals.TryPushBack(std::move(validSig)));

        const Result<TypeID> regActor = db.RegisterType(actor);
        CHECK(suite, regActor.IsOk());
        const TypeID actorTypeId = regActor.Value();

        // 3.2 Registration-time enum rejection in BOTH methods AND signals (including TypeGUID mistaken for EnumGUID).
        const size_t typeCountAfterActor = db.TypeCount();
        const uint64_t genAfterActor = db.Generation();

        auto expectBadEnumTypeRejected = [&](TypeGUID guid, const char* typeName, bool inSignal,
                                             TypeGUID paramEnumGuid, VariantType paramType, bool withDefault,
                                             const Variant& defVal, ErrorCode expectCode) {
            TypeInfo bad;
            bad.typeGuid = guid;
            bad.name = InternOrEmpty(db, typeName);
            bad.size = 16;
            bad.alignment = 8;
            bad.properties = Array<PropertyInfo>(alloc);
            bad.methods = Array<MethodInfo>(alloc);
            bad.signals = Array<SignalInfo>(alloc);

            ParameterInfo param;
            param.name = InternOrEmpty(db, "arg");
            param.variantType = paramType;
            param.enumTypeGuid = paramEnumGuid;
            param.hasDefaultValue = withDefault;
            if (withDefault) {
                param.defaultValue = defVal;
            }
            if (inSignal) {
                SignalInfo sig;
                sig.name = InternOrEmpty(db, "bad_sig");
                sig.payloadFields = Array<ParameterInfo>(alloc);
                CHECK(suite, sig.payloadFields.Reserve(1) && sig.payloadFields.TryPushBack(param));
                CHECK(suite, bad.signals.Reserve(1) && bad.signals.TryPushBack(std::move(sig)));
            } else {
                MethodInfo m;
                m.name = InternOrEmpty(db, "bad_fn");
                m.returnType = VariantType::Nil;
                m.parameters = Array<ParameterInfo>(alloc);
                CHECK(suite, m.parameters.Reserve(1) && m.parameters.TryPushBack(param));
                CHECK(suite, bad.methods.Reserve(1) && bad.methods.TryPushBack(std::move(m)));
            }
            const Result<TypeID> res = db.RegisterType(bad);
            CHECK(suite, res.IsErr() && res.Code() == expectCode);
            CHECK(suite, db.TypeCount() == typeCountAfterActor && db.Generation() == genAfterActor);
            CHECK(suite, db.FindByGuid(guid) == nullptr);
            MixHashU64(suite.hash, static_cast<uint64_t>(res.Code()) * 131u + guid);
        };

        // Method parameter referencing a registered TypeGUID (NOT an EnumGUID!) must be rejected.
        expectBadEnumTypeRejected(UINT64_C(0xB001), "TypeGuidAsEnumMethod", false, kActorTypeGuid, VariantType::Int64,
                                  false, Variant(), ErrorCode::InvalidArgument);
        // Signal payload referencing unknown enum GUID must be rejected.
        expectBadEnumTypeRejected(UINT64_C(0xB002), "UnknownEnumSignal", true, UINT64_C(0xDEADBEEF),
                                  VariantType::Int64, false, Variant(), ErrorCode::InvalidArgument);
        // Signal payload with non-Int64 enum type must be rejected.
        expectBadEnumTypeRejected(UINT64_C(0xB003), "FloatEnumSignal", true, kPrimaryEnumGuid, VariantType::Float64,
                                  false, Variant(), ErrorCode::InvalidArgument);
        // Signal payload with unknown numeric enum default (INT64_MIN + 1) must be rejected.
        expectBadEnumTypeRejected(UINT64_C(0xB004), "BadEnumDefaultSignal", true, kPrimaryEnumGuid, VariantType::Int64,
                                  true, Variant::FromInt64(kMinI64 + 1), ErrorCode::InvalidArgument);
        // Method parameter with unknown numeric enum default (INT64_MAX - 1) must be rejected.
        expectBadEnumTypeRejected(UINT64_C(0xB005), "BadEnumDefaultMax", false, kPrimaryEnumGuid, VariantType::Int64,
                                  true, Variant::FromInt64(kMaxI64 - 1), ErrorCode::InvalidArgument);
        // Method parameter with 0 default for SecondaryMode (which lacks 0) must be rejected.
        expectBadEnumTypeRejected(UINT64_C(0xB006), "ZeroDefaultMissing", false, kSecondaryEnumGuid, VariantType::Int64,
                                  true, Variant::FromInt64(0), ErrorCode::InvalidArgument);

        CHECK(suite, db.Freeze().IsOk() && db.IsFrozen());

        // 3.3 Runtime enum validation: valid values succeed, unknown/cross-enum/wrong-type rejected BEFORE callee.
        const TypeInfo* registeredActor = db.FindById(actorTypeId);
        CHECK(suite, registeredActor != nullptr);
        const MethodInfo* dualInfo = registeredActor != nullptr ? registeredActor->methods.TryGet(0) : nullptr;
        const MethodInfo* sum16Info = registeredActor != nullptr ? registeredActor->methods.TryGet(1) : nullptr;
        CHECK(suite, dualInfo != nullptr && sum16Info != nullptr);

        if (dualInfo != nullptr && sum16Info != nullptr) {
            EnumTestActor state{};

            // Every valid PrimaryKind member with trailing default SecondaryMode=20.
            for (size_t i = 0; i < 7; ++i) {
                const Variant args[1] = {Variant::FromInt64(primaryValues[i])};
                Variant out;
                const Result<void> callRes =
                        CallVariant(db, actorTypeId, dualInfo->id, &state, Span<const Variant>(args, 1), out);
                int64_t ret = 0;
                CHECK(suite, callRes.IsOk() && out.TryGetInt64(ret) && ret == (primaryValues[i] ^ 20));
                CHECK(suite, state.lastPrimary == primaryValues[i] && state.lastSecondary == 20);
                MixHashU64(suite.hash, static_cast<uint64_t>(ret));
            }
            CHECK(suite, state.callCount == 7u);

            // Exhaustive unknown values for param 0 (PrimaryKind): gaps, +/-1 near extremes, cross-enum values (10, 20).
            const int64_t unknownPrimary[] = {
                    kMinI64 + 1, -101, -99, -1, 3, 5, 6, 7, 10, 20, 42, kMaxI64 - 1,
            };
            const uint64_t callsBeforeRejects = state.callCount;
            for (size_t i = 0; i < sizeof(unknownPrimary) / sizeof(unknownPrimary[0]); ++i) {
                const Variant args[2] = {Variant::FromInt64(unknownPrimary[i]), Variant::FromInt64(10)};
                Variant out = Variant::FromInt64(-7777);
                const Result<void> r =
                        CallVariant(db, actorTypeId, dualInfo->id, &state, Span<const Variant>(args, 2), out);
                int64_t sentinel = 0;
                CHECK(suite, r.IsErr() && r.Code() == ErrorCode::InvalidArgument && r.GetError().position == 0u);
                CHECK(suite, out.TryGetInt64(sentinel) && sentinel == -7777);
                CHECK(suite, state.callCount == callsBeforeRejects);
                MixHashU64(suite.hash, static_cast<uint64_t>(unknownPrimary[i]) ^ UINT64_C(0xE001));
            }

            // Exhaustive unknown values for param 1 (SecondaryMode {10, 20}): includes 0 and PrimaryKind values (1, 2, 4).
            const int64_t unknownSecondary[] = {kMinI64, -10, 0, 1, 2, 4, 9, 11, 19, 21, 30, kMaxI64};
            for (size_t i = 0; i < sizeof(unknownSecondary) / sizeof(unknownSecondary[0]); ++i) {
                const Variant args[2] = {Variant::FromInt64(4), Variant::FromInt64(unknownSecondary[i])};
                Variant out = Variant::FromInt64(-8888);
                const Result<void> r =
                        CallVariant(db, actorTypeId, dualInfo->id, &state, Span<const Variant>(args, 2), out);
                int64_t sentinel = 0;
                CHECK(suite, r.IsErr() && r.Code() == ErrorCode::InvalidArgument && r.GetError().position == 1u);
                CHECK(suite, out.TryGetInt64(sentinel) && sentinel == -8888);
                CHECK(suite, state.callCount == callsBeforeRejects);
                MixHashU64(suite.hash, static_cast<uint64_t>(unknownSecondary[i]) ^ UINT64_C(0xE002));
            }

            // Wrong Variant types and poked invalid tag on enum param rejected before callee.
            Variant pokedBad;
            PokeVariantTag(pokedBad, 222);
            const Variant wrongTypedArgs[4] = {
                    Variant::FromFloat64(1.0),
                    Variant::FromBool(true),
                    Variant(),
                    pokedBad,
            };
            for (size_t i = 0; i < 4; ++i) {
                Variant out = Variant::FromInt64(-5555);
                const Result<void> r =
                        InvokeVariantCall(db, *dualInfo, &state, Span<const Variant>(&wrongTypedArgs[i], 1), out);
                int64_t sentinel = 0;
                CHECK(suite, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
                CHECK(suite, out.TryGetInt64(sentinel) && sentinel == -5555);
                CHECK(suite, state.callCount == callsBeforeRejects);
            }
            pokedBad.SetNil();

            // CallVariantByName with unknown enum value also rejected.
            const Variant badByName[2] = {Variant::FromInt64(1), Variant::FromInt64(999)};
            const Result<Variant> byNameRes = CallVariantByName(db, actorTypeId, InternOrEmpty(db, "apply_modes"),
                                                                &state, Span<const Variant>(badByName, 2));
            CHECK(suite, byNameRes.IsErr() && byNameRes.Code() == ErrorCode::InvalidArgument &&
                                 byNameRes.GetError().position == 1u);
            CHECK(suite, state.callCount == callsBeforeRejects);

            // Stale / missing enum in another (empty) ClassDB returns InvalidState ("method references unknown enum").
            ClassDB emptyDb(alloc);
            const Variant validArgs[2] = {Variant::FromInt64(1), Variant::FromInt64(10)};
            Variant staleOut = Variant::FromInt64(-4444);
            const Result<void> staleEnumRes =
                    InvokeVariantCall(emptyDb, *dualInfo, &state, Span<const Variant>(validArgs, 2), staleOut);
            int64_t staleSentinel = 0;
            CHECK(suite, staleEnumRes.IsErr() && staleEnumRes.Code() == ErrorCode::InvalidState &&
                                 staleEnumRes.GetError().position == 0u);
            CHECK(suite, staleOut.TryGetInt64(staleSentinel) && staleSentinel == -4444);
            CHECK(suite, state.callCount == callsBeforeRejects);

            // 3.4 Exact 16-parameter boundary parity between VariantCall and PtrCall, and 17-arg rejection.
            Variant vArgs16[kMaxMethodParameters];
            int64_t rawVals16[kMaxMethodParameters];
            PtrArgSlot ptrSlots16[kMaxMethodParameters];
            int64_t expectedSum = 0;
            for (size_t i = 0; i < kMaxMethodParameters; ++i) {
                rawVals16[i] = static_cast<int64_t>((i + 1u) * 10u);
                expectedSum += rawVals16[i];
                vArgs16[i] = Variant::FromInt64(rawVals16[i]);
                ptrSlots16[i] = PtrArgSlot{&rawVals16[i], sizeof(int64_t), alignof(int64_t), VariantType::Int64};
            }
            EnumTestActor varActor{};
            Variant varSumOut;
            CHECK(suite, InvokeVariantCall(db, *sum16Info, &varActor, Span<const Variant>(vArgs16, 16), varSumOut)
                                 .IsOk());
            int64_t varSum = 0;
            CHECK(suite, varSumOut.TryGetInt64(varSum) && varSum == expectedSum && varActor.arg16Sum == expectedSum);

            EnumTestActor ptrActor{};
            int64_t ptrSum = 0;
            const PtrReturnSlot retSlot{&ptrSum, sizeof(ptrSum), alignof(int64_t)};
            CHECK(suite, InvokePtrCall(*sum16Info, &ptrActor, Span<const PtrArgSlot>(ptrSlots16, 16), retSlot).IsOk());
            CHECK(suite, ptrSum == expectedSum && ptrActor.arg16Sum == expectedSum);
            MixHashU64(suite.hash, static_cast<uint64_t>(ptrSum));

            // 17 arguments rejected with OutOfCapacity by CallVariantByName.
            Variant vArgs17[17];
            for (size_t i = 0; i < 17; ++i) {
                vArgs17[i] = Variant::FromInt64(1);
            }
            const Result<Variant> tooManyCall = CallVariantByName(db, actorTypeId, InternOrEmpty(db, "sum16"),
                                                                  &varActor, Span<const Variant>(vArgs17, 17));
            CHECK(suite, tooManyCall.IsErr() && tooManyCall.Code() == ErrorCode::OutOfCapacity);

            // 3.4b Round 6 Call boundaries: CallDirect / ValidateCallTarget, InvokePtrCall payload & alignment & corrupt
            //      MethodInfo guards, CallVariant(kInvalidMethodId), CallVariantByName invalid/stale StringName, and
            //      exact Variant::Validate error propagation in InvokeVariantCall.
            {
                // CallDirect / ValidateCallTarget guards.
                const ReflectionEntityRef expectedRef{UINT64_C(0x7001), ReflectionEntityHandle{9u, 3u}};
                EnumTestActor directActor{};
                auto directFn = +[](void* inst, int64_t delta) -> int64_t {
                    auto* a = static_cast<EnumTestActor*>(inst);
                    ++a->callCount;
                    a->arg16Sum += delta;
                    return a->arg16Sum;
                };
                int64_t (*nullFn)(void*, int64_t) = nullptr;
                CHECK(suite, CallDirect(CallTarget{&directActor, expectedRef}, expectedRef, nullFn, int64_t{5})
                                     .Code() == ErrorCode::InvalidArgument);
                CHECK(suite, CallDirect(CallTarget{nullptr, expectedRef}, expectedRef, directFn, int64_t{5})
                                     .IsErr());
                CHECK(suite, CallDirect(CallTarget{&directActor, ReflectionEntityRef{0u, expectedRef.handle}},
                                        expectedRef, directFn, int64_t{5})
                                     .IsErr());
                CHECK(suite, CallDirect(CallTarget{&directActor,
                                                   ReflectionEntityRef{expectedRef.worldKey,
                                                                       ReflectionEntityHandle{9u, 4u}}},
                                        expectedRef, directFn, int64_t{5})
                                     .IsErr());
                CHECK(suite, directActor.callCount == 0u);
                const Result<int64_t> okDirect =
                        CallDirect(CallTarget{&directActor, expectedRef}, expectedRef, directFn, int64_t{42});
                CHECK(suite, okDirect.IsOk() && okDirect.Value() == 42 && directActor.callCount == 1u);

                // InvokePtrCall: null arg/return data -> InvalidArgument; wrong size/alignment/misaligned pointer -> InvalidAlignment.
                PtrArgSlot nullDataSlots[kMaxMethodParameters];
                for (size_t i = 0; i < kMaxMethodParameters; ++i) {
                    nullDataSlots[i] = ptrSlots16[i];
                }
                nullDataSlots[3].data = nullptr;
                const Result<void> nullArgRes =
                        InvokePtrCall(*sum16Info, &ptrActor, Span<const PtrArgSlot>(nullDataSlots, 16), retSlot);
                CHECK(suite, nullArgRes.IsErr() && nullArgRes.Code() == ErrorCode::InvalidArgument &&
                                     nullArgRes.GetError().position == 3u);

                const PtrReturnSlot nullRetSlot{nullptr, sizeof(int64_t), alignof(int64_t)};
                const Result<void> nullRetRes =
                        InvokePtrCall(*sum16Info, &ptrActor, Span<const PtrArgSlot>(ptrSlots16, 16), nullRetSlot);
                CHECK(suite, nullRetRes.IsErr() && nullRetRes.Code() == ErrorCode::InvalidArgument);

                // Non-power-of-2 alignment and misaligned pointer against requested slot.alignment.
                PtrArgSlot badAlignSlots[kMaxMethodParameters];
                for (size_t i = 0; i < kMaxMethodParameters; ++i) {
                    badAlignSlots[i] = ptrSlots16[i];
                }
                badAlignSlots[2].alignment = 3u;
                CHECK(suite, InvokePtrCall(*sum16Info, &ptrActor, Span<const PtrArgSlot>(badAlignSlots, 16), retSlot)
                                     .Code() == ErrorCode::InvalidAlignment);

                alignas(16) unsigned char unalignedBuf[32]{};
                badAlignSlots[2] = PtrArgSlot{unalignedBuf + 1u, sizeof(int64_t), alignof(int64_t), VariantType::Int64};
                CHECK(suite, InvokePtrCall(*sum16Info, &ptrActor, Span<const PtrArgSlot>(badAlignSlots, 16), retSlot)
                                     .Code() == ErrorCode::InvalidAlignment);
                // Pointer aligned to 8 but NOT to requested slot.alignment=16 must also fail InvalidAlignment!
                badAlignSlots[2] = PtrArgSlot{unalignedBuf + 8u, sizeof(int64_t), 16u, VariantType::Int64};
                CHECK(suite, InvokePtrCall(*sum16Info, &ptrActor, Span<const PtrArgSlot>(badAlignSlots, 16), retSlot)
                                     .Code() == ErrorCode::InvalidAlignment);
                const PtrReturnSlot unalignedRet{unalignedBuf + 8u, sizeof(int64_t), 16u};
                CHECK(suite, InvokePtrCall(*sum16Info, &ptrActor, Span<const PtrArgSlot>(ptrSlots16, 16), unalignedRet)
                                     .Code() == ErrorCode::InvalidAlignment);

                // InvokePtrCall ValidatePtrArgPayload guards: invalid/stale StringName, invalid UTF-8 StringView, bad CallableRef.
                uint32_t payloadCalleeRuns = 0u;
                auto dummyPtrThunk = +[](void* inst, const void* const*, void*) {
                    ++(*static_cast<uint32_t*>(inst));
                };

                auto makeSingleParamPtrMethod = [&](VariantType vt) -> MethodInfo {
                    MethodInfo m;
                    m.returnType = VariantType::Nil;
                    m.ptrCall = dummyPtrThunk;
                    m.parameters = Array<ParameterInfo>(alloc);
                    ParameterInfo pi;
                    pi.variantType = vt;
                    (void)(m.parameters.Reserve(1) && m.parameters.TryPushBack(pi));
                    return m;
                };

                // Stale and invalid StringName via PtrCall.
                {
                    MethodInfo mSn = makeSingleParamPtrMethod(VariantType::StringName);
                    StringName emptySn;
                    const PtrArgSlot emptySlot{&emptySn, sizeof(StringName), alignof(StringName),
                                               VariantType::StringName};
                    CHECK(suite, InvokePtrCall(mSn, &payloadCalleeRuns, Span<const PtrArgSlot>(&emptySlot, 1), {})
                                         .Code() == ErrorCode::InvalidArgument);
                    StringName staleSn;
                    {
                        StringInternTable tmp(alloc);
                        CHECK(suite, tmp.TryIntern(StringView("StalePtrSn"), staleSn));
                    }
                    const PtrArgSlot staleSlot{&staleSn, sizeof(StringName), alignof(StringName),
                                               VariantType::StringName};
                    CHECK(suite, InvokePtrCall(mSn, &payloadCalleeRuns, Span<const PtrArgSlot>(&staleSlot, 1), {})
                                         .Code() == ErrorCode::InvalidHandle);
                }
                // Invalid UTF-8 StringView via PtrCall.
                {
                    MethodInfo mStr = makeSingleParamPtrMethod(VariantType::String);
                    const char badUtf8[2] = {static_cast<char>(0xFF), 'A'};
                    const StringView badView(badUtf8, 2);
                    const PtrArgSlot badStrSlot{&badView, sizeof(StringView), alignof(StringView), VariantType::String};
                    CHECK(suite, InvokePtrCall(mStr, &payloadCalleeRuns, Span<const PtrArgSlot>(&badStrSlot, 1), {})
                                         .Code() == ErrorCode::InvalidEncoding);
                }
                // Invalid CallableRef via PtrCall.
                {
                    MethodInfo mCb = makeSingleParamPtrMethod(VariantType::Callable);
                    const CallableRef badCb{ReflectionEntityRef{0u, ReflectionEntityHandle{0u, 0u}}, 0u, 0u};
                    const PtrArgSlot badCbSlot{&badCb, sizeof(CallableRef), alignof(CallableRef),
                                               VariantType::Callable};
                    CHECK(suite, InvokePtrCall(mCb, &payloadCalleeRuns, Span<const PtrArgSlot>(&badCbSlot, 1), {})
                                         .Code() == ErrorCode::InvalidArgument);
                }
                // Corrupt MethodInfo metadata rejected in both InvokePtrCall and InvokeVariantCall.
                {
                    MethodInfo mCorruptRet;
                    mCorruptRet.returnType = VariantType::Array;
                    mCorruptRet.ptrCall = dummyPtrThunk;
                    mCorruptRet.variantCall = &DualEnumCall;
                    Variant outKeep = Variant::FromInt64(1357);
                    CHECK(suite, InvokePtrCall(mCorruptRet, &payloadCalleeRuns, {}, {}).Code() ==
                                         ErrorCode::UnsupportedPlatform);
                    CHECK(suite, InvokeVariantCall(db, mCorruptRet, &payloadCalleeRuns, {}, outKeep).Code() ==
                                         ErrorCode::UnsupportedPlatform);

                    mCorruptRet.returnType = static_cast<VariantType>(200);
                    CHECK(suite, InvokePtrCall(mCorruptRet, &payloadCalleeRuns, {}, {}).Code() ==
                                         ErrorCode::InvalidState);
                    CHECK(suite, InvokeVariantCall(db, mCorruptRet, &payloadCalleeRuns, {}, outKeep).Code() ==
                                         ErrorCode::InvalidState);
                    int64_t keptVal = 0;
                    CHECK(suite, outKeep.TryGetInt64(keptVal) && keptVal == 1357);
                }
                CHECK(suite, payloadCalleeRuns == 0u);

                // CallVariant with kInvalidMethodId; CallVariantByName with invalid & stale StringName.
                {
                    Variant sentinel = Variant::FromInt64(2468);
                    CHECK(suite, CallVariant(db, actorTypeId, kInvalidMethodId, &state, {}, sentinel).IsErr());
                    int64_t sv = 0;
                    CHECK(suite, sentinel.TryGetInt64(sv) && sv == 2468);

                    CHECK(suite, CallVariantByName(db, actorTypeId, StringName(), &state, {}).Code() ==
                                         ErrorCode::InvalidArgument);
                    StringName staleMethodName;
                    {
                        StringInternTable tmp(alloc);
                        CHECK(suite, tmp.TryIntern(StringView("apply_modes"), staleMethodName));
                    }
                    CHECK(suite, CallVariantByName(db, actorTypeId, staleMethodName, &state, {}).Code() ==
                                         ErrorCode::InvalidHandle);
                }

                // InvokeVariantCall propagates exact Variant::Validate error code (UnsupportedPlatform / InvalidHandle).
                {
                    Variant reservedArg;
                    PokeVariantTag(reservedArg, static_cast<uint8_t>(VariantType::Array));
                    Variant outSent = Variant::FromInt64(3579);
                    const Result<void> rArr = InvokeVariantCall(db, *dualInfo, &state,
                                                                Span<const Variant>(&reservedArg, 1), outSent);
                    reservedArg.SetNil();
                    int64_t sv = 0;
                    CHECK(suite, rArr.IsErr() && rArr.Code() == ErrorCode::UnsupportedPlatform &&
                                         rArr.GetError().position == 0u && outSent.TryGetInt64(sv) && sv == 3579);

                    StringName staleArgSn;
                    {
                        StringInternTable tmp(alloc);
                        CHECK(suite, tmp.TryIntern(StringView("StaleArg"), staleArgSn));
                    }
                    const Variant staleArgVar = Variant::FromStringName(staleArgSn);
                    const Result<void> rStale = InvokeVariantCall(db, *dualInfo, &state,
                                                                  Span<const Variant>(&staleArgVar, 1), outSent);
                    CHECK(suite, rStale.IsErr() && rStale.Code() == ErrorCode::InvalidHandle &&
                                         rStale.GetError().position == 0u && outSent.TryGetInt64(sv) && sv == 3579);
                }
                MixHashU64(suite.hash, static_cast<uint64_t>(directActor.arg16Sum));
            }
        }
    }
    CHECK(suite, heap.ActiveCount() == activeBefore);

    // 3.5 OOM transactional rollback sweep on ClassDB::RegisterEnum and ClassDB::RegisterType.
    {
        FaultAllocator fault(heap);
        for (uint64_t failStep = 1; failStep <= 24; ++failStep) {
            ClassDB db(fault.Context());
            // Pre-register one baseline enum & type without faults.
            fault.ResetFaults();
            EnumInfo baseEnum;
            baseEnum.enumGuid = UINT64_C(0x101);
            baseEnum.name = InternOrEmpty(db, "BaseEnum");
            baseEnum.values = Array<EnumValueInfo>(alloc);
            CHECK(suite, PushEnumVal(baseEnum, db, "Zero", 0));
            CHECK(suite, db.RegisterEnum(baseEnum).IsOk());

            TypeInfo baseType;
            baseType.typeGuid = UINT64_C(0x201);
            baseType.name = InternOrEmpty(db, "BaseType");
            baseType.size = 16;
            baseType.alignment = 8;
            baseType.properties = Array<PropertyInfo>(alloc);
            baseType.methods = Array<MethodInfo>(alloc);
            baseType.signals = Array<SignalInfo>(alloc);
            CHECK(suite, db.RegisterType(baseType).IsOk());

            // Build candidate type using non-faulting allocator, then register into faulting ClassDB.
            TypeInfo cand;
            cand.typeGuid = UINT64_C(0x202);
            cand.name = InternOrEmpty(db, "OomCandidate");
            cand.size = 32;
            cand.alignment = 8;
            cand.properties = Array<PropertyInfo>(alloc);
            cand.methods = Array<MethodInfo>(alloc);
            cand.signals = Array<SignalInfo>(alloc);

            PropertyInfo prop;
            prop.stableFieldId = 10;
            prop.name = InternOrEmpty(db, "hp");
            prop.variantType = VariantType::Int64;
            prop.flags = PropertyFlags::Save;
            prop.defaultValue = Variant::FromInt64(100);
            CHECK(suite, cand.properties.Reserve(1) && cand.properties.TryPushBack(prop));

            MethodInfo m;
            m.name = InternOrEmpty(db, "tick");
            m.returnType = VariantType::Int64;
            m.parameters = Array<ParameterInfo>(alloc);
            ParameterInfo pm;
            pm.name = InternOrEmpty(db, "dt");
            pm.variantType = VariantType::Int64;
            CHECK(suite, m.parameters.Reserve(1) && m.parameters.TryPushBack(pm));
            CHECK(suite, cand.methods.Reserve(1) && cand.methods.TryPushBack(std::move(m)));

            SignalInfo sig;
            sig.name = InternOrEmpty(db, "done");
            sig.payloadFields = Array<ParameterInfo>(alloc);
            ParameterInfo ps;
            ps.name = InternOrEmpty(db, "code");
            ps.variantType = VariantType::Int64;
            CHECK(suite, sig.payloadFields.Reserve(1) && sig.payloadFields.TryPushBack(ps));
            CHECK(suite, cand.signals.Reserve(1) && cand.signals.TryPushBack(std::move(sig)));

            const size_t typesBefore = db.TypeCount();
            const uint64_t genBefore = db.Generation();
            fault.FailOnNth(failStep);
            const Result<TypeID> regRes = db.RegisterType(cand);
            fault.ResetFaults();

            if (regRes.IsErr()) {
                CHECK(suite, regRes.Code() == ErrorCode::OutOfMemory);
                CHECK(suite, db.TypeCount() == typesBefore && db.Generation() == genBefore);
                CHECK(suite, db.FindByGuid(UINT64_C(0x202)) == nullptr);
                CHECK(suite, db.FindByGuid(UINT64_C(0x201)) != nullptr);
            } else {
                CHECK(suite, db.TypeCount() == typesBefore + 1 && db.FindByGuid(UINT64_C(0x202)) != nullptr);
                MixHashU64(suite.hash, failStep);
                break;
            }
        }
    }
    CHECK(suite, heap.ActiveCount() == activeBefore);
}

// ============================================================================
// SUITE 4: Shuffled Schema Hash Determinism & Canonicalization Invariance
// ============================================================================
struct SchemaSpecEnumVal {
    const char* name;
    int64_t value;
};

struct SchemaSpecEnum {
    TypeGUID guid;
    const char* name;
    const SchemaSpecEnumVal* values;
    size_t valueCount;
};

constexpr SchemaSpecEnumVal kEnumValsA[4] = {
        {"MinVal", std::numeric_limits<int64_t>::min()},
        {"NegTen", -10},
        {"Zero", 0},
        {"MaxVal", std::numeric_limits<int64_t>::max()},
};
constexpr SchemaSpecEnumVal kEnumValsB[3] = {
        {"Idle", 10},
        {"Move", 20},
        {"Attack", 40},
};
constexpr SchemaSpecEnumVal kEnumValsC[3] = {
        {"Low", 1},
        {"Medium", 2},
        {"High", 3},
};
constexpr SchemaSpecEnumVal kEnumValsD[2] = {
        {"Off", 0},
        {"On", 1},
};

constexpr SchemaSpecEnum kCanonicalEnums[4] = {
        {UINT64_C(0xFFFF000000000009), "ExtremeState", kEnumValsA, 4},
        {UINT64_C(0x0000000000000065), "ActionMode", kEnumValsB, 3},
        {UINT64_C(0x8000000000000001), "QualityTier", kEnumValsC, 3},
        {UINT64_C(0x0000000000000010), "ToggleFlag", kEnumValsD, 2},
};

enum class SchemaMutation : uint8_t {
    None = 0,
    ChangeEnumValue,
    ChangeStableFieldId,
    ChangePropertyFlag,
    ChangeMethodSideEffect,
    ChangeDefaultValue,
    ChangeSchemaVersion,
    DropSignal,
};

bool BuildRichSchemaDB(ClassDB& db, AllocatorContext scratchAlloc, Pcg32* shuffleRng, uint32_t byteOffsetSalt,
                       SchemaMutation mutation) noexcept {
    // 1. Register enums in canonical or shuffled order, with shuffled enum values.
    size_t enumOrder[4] = {0, 1, 2, 3};
    if (shuffleRng != nullptr) {
        ShuffleArray(enumOrder, 4, *shuffleRng);
    }
    for (size_t ei = 0; ei < 4; ++ei) {
        const SchemaSpecEnum& spec = kCanonicalEnums[enumOrder[ei]];
        EnumInfo info;
        info.enumGuid = spec.guid;
        info.name = InternOrEmpty(db, spec.name);
        info.values = Array<EnumValueInfo>(scratchAlloc);
        if (!info.values.Reserve(spec.valueCount)) {
            return false;
        }
        size_t valOrder[4] = {0, 1, 2, 3};
        if (shuffleRng != nullptr) {
            ShuffleArray(valOrder, spec.valueCount, *shuffleRng);
        }
        for (size_t vi = 0; vi < spec.valueCount; ++vi) {
            const SchemaSpecEnumVal& vSpec = spec.values[valOrder[vi]];
            EnumValueInfo entry;
            entry.name = InternOrEmpty(db, vSpec.name);
            entry.value = vSpec.value;
            if (mutation == SchemaMutation::ChangeEnumValue && spec.guid == UINT64_C(0x0000000000000065) &&
                valOrder[vi] == 1) {
                entry.value = 21;
            }
            if (!info.values.TryPushBack(entry)) {
                return false;
            }
        }
        if (db.RegisterEnum(info).IsErr()) {
            return false;
        }
    }

    // 2. Construct 6 distinct types covering all 14 non-Nil Variant default value kinds,
    //    escaped JSON strings, overloaded methods, enum parameters, trailing defaults, and signals.
    const StringName heroSn = InternOrEmpty(db, "HeroTag");
    Variant escapedStr;
    if (!escapedStr.TrySetString(scratchAlloc, StringView("line1\n\"quoted\"\\slash\t\x01"))) {
        return false;
    }

    auto makeType = [&](size_t idx) -> TypeInfo {
        TypeInfo t;
        t.properties = Array<PropertyInfo>(scratchAlloc);
        t.methods = Array<MethodInfo>(scratchAlloc);
        t.signals = Array<SignalInfo>(scratchAlloc);
        t.schemaVersion = 1;
        t.size = 64;
        t.alignment = 8;
        t.isTriviallyRelocatable = (idx % 2u == 0u);

        auto addProp = [&](uint64_t fieldId, const char* name, VariantType vt, PropertyFlags flags,
                           const Variant& defVal) {
            PropertyInfo p;
            p.stableFieldId = fieldId;
            p.name = InternOrEmpty(db, name);
            p.variantType = vt;
            p.flags = flags;
            // Rotate the four 16-byte slots without falling outside the declared 64-byte type.
            p.byteOffset = (byteOffsetSalt + 16u * static_cast<uint32_t>(t.properties.Size())) % t.size;
            p.defaultValue = defVal;
            (void)(t.properties.Reserve(t.properties.Size() + 1) && t.properties.TryPushBack(p));
        };

        auto addSimpleMethod = [&](const char* name, VariantType retType, bool sideEffects, const VariantType* pTypes,
                                   const char* const* pNames, size_t pCount, bool lastHasDefault,
                                   const Variant& lastDefault, TypeGUID firstEnumGuid) {
            MethodInfo m;
            m.name = InternOrEmpty(db, name);
            m.returnType = retType;
            m.hasSideEffects = sideEffects;
            m.parameters = Array<ParameterInfo>(scratchAlloc);
            (void)m.parameters.Reserve(pCount);
            for (size_t i = 0; i < pCount; ++i) {
                ParameterInfo pi;
                pi.name = InternOrEmpty(db, pNames[i]);
                pi.variantType = pTypes[i];
                if (i == 0 && firstEnumGuid != kInvalidTypeGuid) {
                    pi.enumTypeGuid = firstEnumGuid;
                }
                if (lastHasDefault && i + 1 == pCount) {
                    pi.hasDefaultValue = true;
                    pi.defaultValue = lastDefault;
                }
                (void)m.parameters.TryPushBack(pi);
            }
            (void)(t.methods.Reserve(t.methods.Size() + 1) && t.methods.TryPushBack(std::move(m)));
        };

        auto addSignal = [&](const char* name, const char* fieldName, VariantType vt, TypeGUID enumGuid) {
            SignalInfo s;
            s.name = InternOrEmpty(db, name);
            s.payloadFields = Array<ParameterInfo>(scratchAlloc);
            ParameterInfo f;
            f.name = InternOrEmpty(db, fieldName);
            f.variantType = vt;
            f.enumTypeGuid = enumGuid;
            (void)(s.payloadFields.Reserve(1) && s.payloadFields.TryPushBack(f));
            (void)(t.signals.Reserve(t.signals.Size() + 1) && t.signals.TryPushBack(std::move(s)));
        };

        switch (idx) {
            case 0: {
                t.typeGuid = UINT64_C(0xA000000000000010);
                t.name = InternOrEmpty(db, "Transform2DNode");
                t.schemaVersion = (mutation == SchemaMutation::ChangeSchemaVersion) ? 2u : 1u;
                addProp(300, "pos", VariantType::Vec2, PropertyFlags::Save | PropertyFlags::Writable,
                        Variant::FromVec2(Vec2(1.5f, -2.25f)));
                addProp(100, "bounds", VariantType::Rect2, PropertyFlags::Export | PropertyFlags::Readable,
                        Variant::FromRect2(Rect2(Vec2(0.0f, 0.5f), Vec2(16.0f, 32.0f))));
                addProp((mutation == SchemaMutation::ChangeStableFieldId) ? 201u : 200u, "visible", VariantType::Bool,
                        (mutation == SchemaMutation::ChangePropertyFlag)
                                ? (PropertyFlags::Readable | PropertyFlags::Writable)
                                : (PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save),
                        Variant::FromBool(true));

                const VariantType i1[1] = {VariantType::Int64};
                const char* in1[1] = {"x"};
                const VariantType f1[1] = {VariantType::Float64};
                const char* fn1[1] = {"x"};
                const VariantType i2[2] = {VariantType::Int64, VariantType::Int64};
                const char* in2[2] = {"x", "y"};
                addSimpleMethod("scale", VariantType::Int64, true, i1, in1, 1, false, Variant(), kInvalidTypeGuid);
                addSimpleMethod("scale", VariantType::Float64,
                                (mutation == SchemaMutation::ChangeMethodSideEffect) ? false : true, f1, fn1, 1, false,
                                Variant(), kInvalidTypeGuid);
                addSimpleMethod("scale", VariantType::Int64, true, i2, in2, 2, false, Variant(), kInvalidTypeGuid);
                addSimpleMethod("reset", VariantType::Nil, true, nullptr, nullptr, 0, false, Variant(),
                                kInvalidTypeGuid);

                addSignal("moved", "delta", VariantType::Vec2, kInvalidTypeGuid);
                if (mutation != SchemaMutation::DropSignal) {
                    addSignal("bounds_changed", "rect", VariantType::Rect2, kInvalidTypeGuid);
                }
                break;
            }
            case 1: {
                t.typeGuid = UINT64_C(0x0000000000000042);
                t.name = InternOrEmpty(db, "SpriteParameters");
                addProp(9001, "rgb_gain", VariantType::Vec3, PropertyFlags::Save,
                        Variant::FromVec3(Vec3{1.0f, 2.5f, -4.0f}));
                addProp(42, "orientation", VariantType::Quat, PropertyFlags::Writable | PropertyFlags::Animatable,
                        Variant::FromQuat(Quat{0.0f, 0.0f, 0.0f, 1.0f}));
                addProp(777, "vec4_param", VariantType::Vec4, PropertyFlags::Export,
                        Variant::FromVec4(Vec4{0.25f, 0.5f, 0.75f, 1.0f}));
                addProp(50, "tint", VariantType::Color, PropertyFlags::Save | PropertyFlags::Observe,
                        Variant::FromColor(Color{0.5f, 0.25f, 0.75f, 1.0f}));
                addSignal("tint_changed", "rgb", VariantType::Vec3, kInvalidTypeGuid);
                break;
            }
            case 2: {
                t.typeGuid = UINT64_C(0xFFFFFFFF00000001);
                t.name = InternOrEmpty(db, "EntityLinks");
                addProp(500, "owner", VariantType::EntityHandle, PropertyFlags::Observe,
                        Variant::FromEntityHandle(ReflectionEntityHandle{7u, 3u}));
                addProp(10, "sprite", VariantType::AssetHandle, PropertyFlags::Save | PropertyFlags::Export,
                        Variant::FromAssetHandle(AssetHandle{UINT64_C(0x123456789ABCDEF0)}));
                addProp(250, "tag", VariantType::StringName, PropertyFlags::Save, Variant::FromStringName(heroSn));
                addProp(5, "label", VariantType::String, PropertyFlags::Save | PropertyFlags::Export, escapedStr);
                break;
            }
            case 3: {
                t.typeGuid = UINT64_C(0x0000000000001000);
                t.name = InternOrEmpty(db, "NumericLedger");
                addProp(1, "min_i64", VariantType::Int64, PropertyFlags::Save,
                        Variant::FromInt64((mutation == SchemaMutation::ChangeDefaultValue)
                                                   ? (std::numeric_limits<int64_t>::min() + 1)
                                                   : std::numeric_limits<int64_t>::min()));
                addProp(UINT64_C(0x7FFFFFFFFFFFFFFF), "max_i64", VariantType::Int64, PropertyFlags::Save,
                        Variant::FromInt64(std::numeric_limits<int64_t>::max()));
                addProp(2, "ratio", VariantType::Float64, PropertyFlags::Readable, Variant::FromFloat64(0.125));
                const VariantType eParams[2] = {VariantType::Int64, VariantType::Int64};
                const char* eNames[2] = {"mode", "count"};
                addSimpleMethod("dispatch_mode", VariantType::Int64, true, eParams, eNames, 2, true,
                                Variant::FromInt64(5), UINT64_C(0x0000000000000065));
                addSignal("mode_applied", "mode", VariantType::Int64, UINT64_C(0x0000000000000065));
                addSignal("alpha_event", "tier", VariantType::Int64, UINT64_C(0x8000000000000001));
                break;
            }
            case 4: {
                t.typeGuid = UINT64_C(0x1234000000000004);
                t.name = InternOrEmpty(db, "ActionHooks");
                const ReflectionEntityRef cbRef{UINT64_C(0x8888), ReflectionEntityHandle{4u, 2u}};
                addProp(88, "on_ready", VariantType::Callable, PropertyFlags::Transient,
                        Variant::FromCallable(CallableRef{cbRef, 9u, 1u}));
                break;
            }
            default: {
                t.typeGuid = UINT64_C(0x0000000000000007);
                t.name = InternOrEmpty(db, "MinimalMarker");
                break;
            }
        }

        // Shuffle internal arrays (properties, methods, signals) when shuffling is active.
        if (shuffleRng != nullptr) {
            if (t.properties.Size() > 1) {
                ShuffleArray(t.properties.Data(), t.properties.Size(), *shuffleRng);
            }
            if (t.methods.Size() > 1) {
                ShuffleArray(t.methods.Data(), t.methods.Size(), *shuffleRng);
            }
            if (t.signals.Size() > 1) {
                ShuffleArray(t.signals.Data(), t.signals.Size(), *shuffleRng);
            }
        }
        return t;
    };

    size_t typeOrder[6] = {0, 1, 2, 3, 4, 5};
    if (shuffleRng != nullptr) {
        ShuffleArray(typeOrder, 6, *shuffleRng);
    }
    for (size_t ti = 0; ti < 6; ++ti) {
        TypeInfo t = makeType(typeOrder[ti]);
        if (db.RegisterType(t).IsErr()) {
            return false;
        }
    }
    return true;
}

bool ContainsSubstring(StringView haystack, const char* needle) noexcept {
    const size_t n = strlen(needle);
    if (n == 0) {
        return true;
    }
    if (n > haystack.Size()) {
        return false;
    }
    for (size_t i = 0; i + n <= haystack.Size(); ++i) {
        if (memcmp(haystack.Data() + i, needle, n) == 0) {
            return true;
        }
    }
    return false;
}

void RunShuffledSchemaSuite(SuiteReport& suite, HeapAllocator& heap, uint64_t seed, uint32_t shuffleCount,
                            uint64_t& outCanonicalSchemaHash) {
    const uint64_t activeBefore = heap.ActiveCount();
    const AllocatorContext alloc = heap.Context();

    // Keep the out-of-range case separate from the valid offset permutations below.
    {
        ClassDB db(alloc);
        TypeInfo type;
        type.name = InternOrEmpty(db, "OffsetBoundary");
        type.typeGuid = 1;
        type.size = 64;
        type.alignment = 8;
        type.schemaVersion = 1;
        type.properties = Array<PropertyInfo>(alloc);
        PropertyInfo field;
        field.name = InternOrEmpty(db, "value");
        field.stableFieldId = 1;
        field.variantType = VariantType::Int64;
        field.defaultValue = Variant::FromInt64(0);
        field.byteOffset = type.size;
        CHECK(suite, type.properties.Reserve(1) && type.properties.TryPushBack(field));
        const auto rejected = db.RegisterType(type);
        CHECK(suite, rejected.IsErr() && rejected.Code() == ErrorCode::InvalidArgument);
        CHECK(suite, db.FindByGuid(type.typeGuid) == nullptr);
        if (PropertyInfo* stored = type.properties.TryGet(0)) {
            stored->byteOffset = 56;
            CHECK(suite, db.RegisterType(type).IsOk());
        }
    }

    // 4.1 Empty ClassDB and no-allocator ClassDB export guards.
    {
        ClassDB noAllocDb;
        const Result<String> noAllocRes = noAllocDb.ExportApiSchemaJson();
        CHECK(suite, noAllocRes.IsErr() && noAllocRes.Code() == ErrorCode::OutOfMemory);

        ClassDB emptyDb(alloc);
        const Result<String> emptyRes = emptyDb.ExportApiSchemaJson();
        CHECK(suite, emptyRes.IsOk() && emptyRes.Value().View().CheckUtf8().IsValid());
        CHECK(suite, ContainsSubstring(emptyRes.Value().View(), "\"enums\": []") &&
                             ContainsSubstring(emptyRes.Value().View(), "\"types\": []"));
        MixHashU64(suite.hash, Fnv1a64(emptyRes.Value().View()));
    }

    // 4.2 Build canonical baseline schema.
    String baselineJson(alloc);
    uint64_t baselineHash = 0;
    TypeID baselineFirstGuidTypeId = kInvalidTypeId;
    {
        ClassDB baseDb(alloc);
        CHECK(suite, BuildRichSchemaDB(baseDb, alloc, nullptr, 0u, SchemaMutation::None));
        CHECK(suite, baseDb.Freeze().IsOk());
        const TypeInfo* marker = baseDb.FindByGuid(UINT64_C(0x0000000000000007));
        CHECK(suite, marker != nullptr);
        if (marker != nullptr) {
            baselineFirstGuidTypeId = marker->typeId;
        }
        const Result<String> exp1 = baseDb.ExportApiSchemaJson();
        const Result<String> exp2 = baseDb.ExportApiSchemaJson();
        CHECK(suite, exp1.IsOk() && exp2.IsOk());
        if (exp1.IsOk() && exp2.IsOk()) {
            CHECK(suite, exp1.Value().View() == exp2.Value().View());
            CHECK(suite, exp1.Value().View().CheckUtf8().IsValid());
            baselineHash = Fnv1a64(exp1.Value().View());
            CHECK(suite, baselineJson.TryAssign(exp1.Value().View()));

            // Verify forbidden runtime/host fields never appear.
            const char* forbidden[] = {
                    "\"typeId\"", "\"propertyId\"", "\"signalId\"", "\"byteOffset\"",
                    "\"sourcePath\"", "\"generatedAt\"", "\"timestamp\"", "C:",
            };
            for (size_t i = 0; i < sizeof(forbidden) / sizeof(forbidden[0]); ++i) {
                CHECK(suite, !ContainsSubstring(baselineJson.View(), forbidden[i]));
            }
            // Verify JSON string escaping preserved properly.
            CHECK(suite, ContainsSubstring(baselineJson.View(), "line1\\n\\\"quoted\\\"\\\\slash\\t\\u0001"));
        }
    }
    outCanonicalSchemaHash = baselineHash;
    MixHashU64(suite.hash, baselineHash);

    // 4.3 Run N independent Fisher-Yates shuffles (enums, enum values, types, properties, methods, signals,
    //     plus varied byteOffsets and pre-Reset dummy churn so runtime dense IDs & generations differ).
    Pcg32 rng(seed, UINT64_C(0x53485546));
    uint32_t observedDifferentDenseId = 0;
    for (uint32_t s = 0; s < shuffleCount; ++s) {
        ClassDB shuffledDb(alloc);
        // Every 4th iteration, churn & Reset() to bump generation before building the shuffled schema.
        if ((s & 3u) == 0u) {
            TypeInfo dummy;
            dummy.typeGuid = UINT64_C(0xD000) + s;
            dummy.name = InternOrEmpty(shuffledDb, "TempDummy");
            dummy.size = 8;
            dummy.alignment = 8;
            dummy.properties = Array<PropertyInfo>(alloc);
            dummy.methods = Array<MethodInfo>(alloc);
            dummy.signals = Array<SignalInfo>(alloc);
            CHECK(suite, shuffledDb.RegisterType(dummy).IsOk());
            shuffledDb.Reset();
        }

        CHECK(suite, BuildRichSchemaDB(shuffledDb, alloc, &rng, (s + 1u) * 16u, SchemaMutation::None));
        CHECK(suite, shuffledDb.Freeze().IsOk());

        const TypeInfo* marker = shuffledDb.FindByGuid(UINT64_C(0x0000000000000007));
        CHECK(suite, marker != nullptr);
        if (marker != nullptr && marker->typeId != baselineFirstGuidTypeId) {
            ++observedDifferentDenseId;
        }

        const Result<String> exp = shuffledDb.ExportApiSchemaJson();
        CHECK(suite, exp.IsOk());
        if (exp.IsOk()) {
            const uint64_t h = Fnv1a64(exp.Value().View());
            CHECK(suite, h == baselineHash);
            CHECK(suite, exp.Value().View() == baselineJson.View());
            MixHashU64(suite.hash, h ^ static_cast<uint64_t>(s));
        }
    }
    // Across 64 random shuffles of 6 types, dense TypeID MUST differ from baseline in many runs.
    CHECK(suite, observedDifferentDenseId > 0u);

    // 4.4 Sensitivity (avalanche) mutations: every single semantic edit MUST change the schema hash.
    const SchemaMutation mutations[7] = {
            SchemaMutation::ChangeEnumValue,
            SchemaMutation::ChangeStableFieldId,
            SchemaMutation::ChangePropertyFlag,
            SchemaMutation::ChangeMethodSideEffect,
            SchemaMutation::ChangeDefaultValue,
            SchemaMutation::ChangeSchemaVersion,
            SchemaMutation::DropSignal,
    };
    for (size_t mi = 0; mi < 7; ++mi) {
        ClassDB mutDb(alloc);
        CHECK(suite, BuildRichSchemaDB(mutDb, alloc, nullptr, 0u, mutations[mi]));
        CHECK(suite, mutDb.Freeze().IsOk());
        const Result<String> exp = mutDb.ExportApiSchemaJson();
        CHECK(suite, exp.IsOk());
        if (exp.IsOk()) {
            const uint64_t mh = Fnv1a64(exp.Value().View());
            CHECK(suite, mh != baselineHash && exp.Value().View() != baselineJson.View());
            MixHashU64(suite.hash, mh);
        }
    }

        // 4.5 OOM resilience on ExportApiSchemaJson across failure steps 1..16 (zero leaks).
    {
        FaultAllocator fault(heap);
        ClassDB db(fault.Context());
        CHECK(suite, BuildRichSchemaDB(db, alloc, nullptr, 0u, SchemaMutation::None));
        CHECK(suite, db.Freeze().IsOk());
        for (uint64_t step = 1; step <= 16; ++step) {
            const uint64_t blocksBefore = heap.ActiveCount();
            fault.FailOnNth(step);
            const Result<String> exp = db.ExportApiSchemaJson();
            fault.ResetFaults();
            if (exp.IsErr()) {
                CHECK(suite, exp.Code() == ErrorCode::OutOfMemory);
                CHECK(suite, heap.ActiveCount() == blocksBefore);
            } else {
                CHECK(suite, Fnv1a64(exp.Value().View()) == baselineHash);
                break;
            }
        }
    }

    // 4.6 Freeze immutability & special JSON escaping / determinism checks (separate DB, canonical schema untouched).
    {
        ClassDB frozenDb(alloc);
        CHECK(suite, BuildRichSchemaDB(frozenDb, alloc, nullptr, 0u, SchemaMutation::None));
        CHECK(suite, frozenDb.Freeze().IsOk() && frozenDb.IsFrozen());

        EnumInfo extraEnum;
        extraEnum.enumGuid = UINT64_C(0xBEEF0001);
        extraEnum.name = InternOrEmpty(frozenDb, "LateEnum");
        extraEnum.values = Array<EnumValueInfo>(alloc);
        CHECK(suite, PushEnumVal(extraEnum, frozenDb, "X", 1));
        CHECK(suite, frozenDb.RegisterEnum(extraEnum).Code() == ErrorCode::InvalidState);

        TypeInfo extraType;
        extraType.typeGuid = UINT64_C(0xBEEF0002);
        extraType.name = InternOrEmpty(frozenDb, "LateType");
        extraType.size = 8;
        extraType.alignment = 8;
        extraType.properties = Array<PropertyInfo>(alloc);
        extraType.methods = Array<MethodInfo>(alloc);
        extraType.signals = Array<SignalInfo>(alloc);
        CHECK(suite, frozenDb.RegisterType(extraType).Code() == ErrorCode::InvalidState);

        // Frozen DB schema output remains bit-identical to baseline after rejected post-freeze mutations.
        const Result<String> postRejectJson = frozenDb.ExportApiSchemaJson();
        CHECK(suite, postRejectJson.IsOk() && Fnv1a64(postRejectJson.Value().View()) == baselineHash &&
                             postRejectJson.Value().View() == baselineJson.View());

        // Control-char escaping (\b, \f, \r, \x1f) and multi-byte UTF-8 determinism in ExportApiSchemaJson.
        ClassDB escDb(alloc);
        TypeInfo escType;
        escType.typeGuid = UINT64_C(0x77770001);
        escType.name = InternOrEmpty(escDb, "EscapeProbe");
        escType.schemaVersion = 1;
        escType.size = 32;
        escType.alignment = 8;
        escType.properties = Array<PropertyInfo>(alloc);
        escType.methods = Array<MethodInfo>(alloc);
        escType.signals = Array<SignalInfo>(alloc);
        PropertyInfo ep;
        ep.stableFieldId = 1;
        ep.name = InternOrEmpty(escDb, "ctrl");
        ep.variantType = VariantType::String;
        ep.flags = PropertyFlags::Save;
        const char ctrlRaw[9] = {'\b', '\f', '\r', '\x1f', static_cast<char>(0xE4), static_cast<char>(0xB8),
                                 static_cast<char>(0xAD), '"', '\\'};
        CHECK(suite, ep.defaultValue.TrySetString(alloc, StringView(ctrlRaw, sizeof(ctrlRaw))));
        CHECK(suite, escType.properties.Reserve(1) && escType.properties.TryPushBack(ep));
        CHECK(suite, escDb.RegisterType(escType).IsOk() && escDb.Freeze().IsOk());
        const Result<String> escJson1 = escDb.ExportApiSchemaJson();
        const Result<String> escJson2 = escDb.ExportApiSchemaJson();
        CHECK(suite, escJson1.IsOk() && escJson2.IsOk() && escJson1.Value().View() == escJson2.Value().View());
        if (escJson1.IsOk()) {
            CHECK(suite, escJson1.Value().View().CheckUtf8().IsValid());
            CHECK(suite, ContainsSubstring(escJson1.Value().View(), "\\b\\f\\r\\u001f"));
            MixHashU64(suite.hash, Fnv1a64(escJson1.Value().View()));
        }
    }

    baselineJson = String(alloc);
    CHECK(suite, heap.ActiveCount() == activeBefore);
}

int EmitCanonicalSchema() {
    HeapAllocator heap;
    {
        ClassDB db(heap.Context());
        if (!BuildRichSchemaDB(db, heap.Context(), nullptr, 0u, SchemaMutation::None) || db.Freeze().IsErr()) {
            fprintf(stderr, "Failed to build canonical schema\n");
            return 1;
        }
        const Result<String> exp = db.ExportApiSchemaJson();
        if (exp.IsErr()) {
            fprintf(stderr, "Failed to export canonical schema\n");
            return 1;
        }
        fwrite(exp.Value().Data(), 1, exp.Value().Size(), stdout);
        fflush(stdout);
    }
    if (heap.ActiveCount() != 0 || heap.ActiveBytes() != 0) {
        fprintf(stderr, "Leak during --emit-canonical-schema\n");
        return 2;
    }
    return 0;
}

uint64_t ParseSeed(const char* text) noexcept {
    if (text == nullptr || text[0] == '\0') {
        return kDefaultSeed;
    }
    char* end = nullptr;
    const unsigned long long v = strtoull(text, &end, 0);
    if (end == text || (end != nullptr && *end != '\0')) {
        return kDefaultSeed;
    }
    return static_cast<uint64_t>(v);
}

} // namespace

int main(int argc, char** argv) {
    uint64_t seed = kDefaultSeed;
    uint32_t shuffles = kDefaultShuffles;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--emit-canonical-schema") == 0) {
            return EmitCanonicalSchema();
        }
        if (strcmp(argv[i], "--seed") == 0 && i + 1 < argc) {
            seed = ParseSeed(argv[++i]);
        } else if (strcmp(argv[i], "--shuffles") == 0 && i + 1 < argc) {
            const unsigned long parsed = strtoul(argv[++i], nullptr, 10);
            if (parsed >= 32u && parsed <= 1024u) {
                shuffles = static_cast<uint32_t>(parsed);
            }
        }
    }

    HeapAllocator heap;
    SuiteReport tagSuite{"VARIANT_TAGS"};
    SuiteReport numSuite{"NUMERIC_BOUNDS"};
    SuiteReport enumSuite{"ENUM_AND_CALL"};
    SuiteReport schemaSuite{"SHUFFLED_SCHEMA"};
    uint64_t canonicalSchemaHash = 0;

    RunVariantTagSuite(tagSuite, heap);
    RunNumericBoundsSuite(numSuite, heap, seed);
    RunEnumAndCallSuite(enumSuite, heap);
    RunShuffledSchemaSuite(schemaSuite, heap, seed, shuffles, canonicalSchemaHash);

    const uint64_t totalChecks = tagSuite.checks + numSuite.checks + enumSuite.checks + schemaSuite.checks;
    const uint64_t totalFailures = tagSuite.failures + numSuite.failures + enumSuite.failures + schemaSuite.failures;
    const bool allocBalanced =
            heap.ActiveCount() == 0 && heap.ActiveBytes() == 0 &&
            heap.TotalAllocationCount() == heap.TotalDeallocationCount() &&
            heap.InvalidDeallocationCount() == 0 && heap.CrossContextDeallocationCount() == 0;

    uint64_t overallHash = kFnvOffsetBasis64;
    MixHashU64(overallHash, tagSuite.hash);
    MixHashU64(overallHash, numSuite.hash);
    MixHashU64(overallHash, enumSuite.hash);
    MixHashU64(overallHash, schemaSuite.hash);
    MixHashU64(overallHash, canonicalSchemaHash);
    MixHashU64(overallHash, totalChecks);
    MixHashU64(overallHash, totalFailures);

    printf("VARIANT_LAYOUT size=%zu align=%zu\n", sizeof(Variant), alignof(Variant));
    printf("SUITE_VARIANT_TAGS checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(tagSuite.checks),
           static_cast<unsigned long long>(tagSuite.failures),
           static_cast<unsigned long long>(tagSuite.hash));
    printf("SUITE_NUMERIC_BOUNDS checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(numSuite.checks),
           static_cast<unsigned long long>(numSuite.failures),
           static_cast<unsigned long long>(numSuite.hash));
    printf("SUITE_ENUM_AND_CALL checks=%llu failures=%llu hash=%016llx\n",
           static_cast<unsigned long long>(enumSuite.checks),
           static_cast<unsigned long long>(enumSuite.failures),
           static_cast<unsigned long long>(enumSuite.hash));
    printf("SUITE_SHUFFLED_SCHEMA shuffles=%u checks=%llu failures=%llu schema_hash=%016llx hash=%016llx\n",
           shuffles,
           static_cast<unsigned long long>(schemaSuite.checks),
           static_cast<unsigned long long>(schemaSuite.failures),
           static_cast<unsigned long long>(canonicalSchemaHash),
           static_cast<unsigned long long>(schemaSuite.hash));
    printf("ALLOC_DETAIL total_allocs=%llu total_frees=%llu active_count=%llu active_bytes=%llu "
           "invalid_deallocs=%llu cross_deallocs=%llu\n",
           static_cast<unsigned long long>(heap.TotalAllocationCount()),
           static_cast<unsigned long long>(heap.TotalDeallocationCount()),
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()),
           static_cast<unsigned long long>(heap.InvalidDeallocationCount()),
           static_cast<unsigned long long>(heap.CrossContextDeallocationCount()));
    printf("NOVA_HARDEN_REFLECTION_PASS seed=%016llx shuffles=%u checks=%llu failures=%llu "
           "alloc_balanced=%u active_count=%llu active_bytes=%llu invalid_deallocs=%llu cross_deallocs=%llu "
           "overall_hash=%016llx\n",
           static_cast<unsigned long long>(seed),
           shuffles,
           static_cast<unsigned long long>(totalChecks),
           static_cast<unsigned long long>(totalFailures),
           allocBalanced ? 1u : 0u,
           static_cast<unsigned long long>(heap.ActiveCount()),
           static_cast<unsigned long long>(heap.ActiveBytes()),
           static_cast<unsigned long long>(heap.InvalidDeallocationCount()),
           static_cast<unsigned long long>(heap.CrossContextDeallocationCount()),
           static_cast<unsigned long long>(overallHash));

    return (totalFailures == 0 && allocBalanced) ? 0 : 1;
}
