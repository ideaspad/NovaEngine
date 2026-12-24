#include <limits>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <utility>

#include "test_harness.hpp"

namespace nova::test {

namespace {

void PokeTag(Variant& variant, uint8_t tag) noexcept {
    reinterpret_cast<unsigned char*>(&variant)[0] = tag;
}

uint8_t ReadTag(const Variant& variant) noexcept {
    return reinterpret_cast<const unsigned char*>(&variant)[0];
}

bool SameValue(const Variant& left, const Variant& right) noexcept {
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
            return left.TryGetFloat64(a) && right.TryGetFloat64(b) && a == b;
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

void ExpectRejected(TestContext& context, const Variant& source, VariantType target, AllocatorContext allocator) {
    Variant out = Variant::FromInt64(555);
    const Result<void> converted = source.TryConvertTo(target, allocator, out);
    NOVA_CHECK(context, converted.IsErr());
    int64_t sentinel = 0;
    NOVA_CHECK(context, out.Type() == VariantType::Int64 && out.TryGetInt64(sentinel) && sentinel == 555);
}

void Val01FixedLayoutAndTagValidation(TestContext& context) {
    NOVA_CHECK(context, sizeof(Variant) == 32 && alignof(Variant) == 8);
    NOVA_CHECK(context, sizeof(ReflectionEntityHandle) == 8 && sizeof(ReflectionEntityRef) == 16 && sizeof(CallableRef) == 24);
    NOVA_CHECK(context, sizeof(StringName) <= 24 && alignof(StringName) <= 8);
    NOVA_CHECK(context, kReflectionAbiMajor == 1 && kReflectionAbiMinor == 0 && kApiSchemaVersion == 1);
    const ReflectionEntityRef reference{0x0000000000010001ULL, ReflectionEntityHandle{7, 3}};
    const CallableRef callable{reference, 42, 9};
    const Variant values[] = {
            Variant(),
            Variant::FromBool(true),
            Variant::FromInt64(-99),
            Variant::FromFloat64(2.5),
            Variant::FromVec2(Vec2(1.0f, 2.0f)),
            Variant::FromVec3(Vec3{1.0f, 2.0f, 3.0f}),
            Variant::FromVec4(Vec4{1.0f, 2.0f, 3.0f, 4.0f}),
            Variant::FromQuat(Quat{0.0f, 0.0f, 0.0f, 1.0f}),
            Variant::FromColor(Color{1.0f, 0.5f, 0.25f, 1.0f}),
            Variant::FromRect2(Rect2(Vec2(1.0f, 2.0f), Vec2(3.0f, 4.0f))),
            Variant::FromEntityHandle(ReflectionEntityHandle{7, 3}),
            Variant::FromAssetHandle(AssetHandle{99}),
            Variant::FromCallable(callable),
    };
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        NOVA_CHECK(context, values[i].Validate().IsOk());
        NOVA_CHECK(context, StringView(values[i].TypeName()) == StringView(VariantTypeName(values[i].Type())));
    }
    int64_t untouched = 77;
    NOVA_CHECK(context, !Variant::FromBool(true).TryGetInt64(untouched) && untouched == 77);
    bool boolUntouched = true;
    NOVA_CHECK(context, !Variant::FromInt64(1).TryGetBool(boolUntouched) && boolUntouched);

    Variant sentinel = Variant::FromInt64(1234);
    Variant invalid = Variant::FromInt64(5);
    PokeTag(invalid, 250);
    NOVA_CHECK(context, ReadTag(invalid) == 250);
    NOVA_CHECK(context, !IsKnownVariantType(invalid.Type()));
    NOVA_CHECK(context, StringView(invalid.TypeName()) == StringView("Invalid"));
    const Result<void> invalidValidation = invalid.Validate();
    NOVA_CHECK(context, invalidValidation.IsErr() && invalidValidation.Code() == ErrorCode::InvalidArgument);
    const Result<void> copyResult = sentinel.TryCopyFrom(invalid);
    NOVA_CHECK(context, copyResult.IsErr() && copyResult.Code() == ErrorCode::InvalidArgument);
    int64_t sentinelValue = 0;
    NOVA_CHECK(context, sentinel.Type() == VariantType::Int64 && sentinel.TryGetInt64(sentinelValue) &&
                           sentinelValue == 1234);
    Variant copiedInvalid(invalid);
    NOVA_CHECK(context, copiedInvalid.Type() == VariantType::Nil && copiedInvalid.Validate().IsOk());
    Variant assignedInvalid = Variant::FromBool(true);
    assignedInvalid = invalid;
    NOVA_CHECK(context, assignedInvalid.Type() == VariantType::Nil && assignedInvalid.Validate().IsOk());
    invalid.SetNil();
    NOVA_CHECK(context, invalid.Type() == VariantType::Nil && invalid.Validate().IsOk());

    Variant arrayTag = Variant::FromInt64(7);
    PokeTag(arrayTag, static_cast<uint8_t>(VariantType::Array));
    const Result<void> arrayValidation = arrayTag.Validate();
    NOVA_CHECK(context, arrayValidation.IsErr() && arrayValidation.Code() == ErrorCode::UnsupportedPlatform);
    Variant dictionaryTag = Variant::FromBool(true);
    PokeTag(dictionaryTag, static_cast<uint8_t>(VariantType::Dictionary));
    const Result<void> dictionaryValidation = dictionaryTag.Validate();
    NOVA_CHECK(context, dictionaryValidation.IsErr() &&
                           dictionaryValidation.Code() == ErrorCode::UnsupportedPlatform);
    arrayTag.SetNil();
    dictionaryTag.SetNil();
    NOVA_CHECK(context, arrayTag.Type() == VariantType::Nil && dictionaryTag.Type() == VariantType::Nil);
    NOVA_CHECK(context, !IsSupportedVariantType(VariantType::Array) &&
                           !IsSupportedVariantType(VariantType::Dictionary));

    Variant invalidStringName;
    invalidStringName.SetStringName(StringName());
    NOVA_CHECK(context, invalidStringName.Validate().IsErr());
    // Copying an invalid StringName must preserve its invalid StringName state rather than silently degrading to Nil.
    Variant copiedInvalidStringName(invalidStringName);
    NOVA_CHECK(context, copiedInvalidStringName.Type() == VariantType::StringName &&
                            copiedInvalidStringName.Validate().IsErr());
    Variant assignedInvalidStringName = Variant::FromInt64(1);
    assignedInvalidStringName = invalidStringName;
    NOVA_CHECK(context, assignedInvalidStringName.Type() == VariantType::StringName &&
                            assignedInvalidStringName.Validate().IsErr());
    invalidStringName.SetNil();
    CallableRef badCallable{};
    NOVA_CHECK(context, Variant::FromCallable(badCallable).Validate().IsErr());
    CallableRef zeroMethod{reference, 0, 0};
    NOVA_CHECK(context, Variant::FromCallable(zeroMethod).Validate().IsErr());
    CallableRef validCallable{reference, 5, 0};
    NOVA_CHECK(context, Variant::FromCallable(validCallable).Validate().IsOk());
    NOVA_CHECK(context, Variant::FromEntityHandle(ReflectionEntityHandle{1, 2}).Validate().IsOk());
    NOVA_CHECK(context, Variant::FromEntityHandle(ReflectionEntityHandle{0, 0}).Validate().IsOk());
}

void Val02NonTrivialOwnershipAndFailurePreservation(TestContext& context) {
    TestAllocator allocator;
    {
        Variant value;
        NOVA_CHECK(context, value.Type() == VariantType::Nil && value.Validate().IsOk());
        NOVA_CHECK(context, value.TrySetString(allocator.Context(), StringView("alpha")));
        NOVA_CHECK(context, value.Type() == VariantType::String && value.Validate().IsOk());
        NOVA_CHECK(context, value.AsStringView() == StringView("alpha") && value.StringUseCount() == 1);
        NOVA_CHECK(context, allocator.ActiveBlocks() == 2);
        Variant copy(value);
        NOVA_CHECK(context, copy.StringUseCount() == 2 && value.StringUseCount() == 2);
        NOVA_CHECK(context, copy.AsStringView() == StringView("alpha") && allocator.ActiveBlocks() == 2);
        Variant assigned;
        assigned = copy;
        NOVA_CHECK(context, assigned.StringUseCount() == 3 && allocator.ActiveBlocks() == 2);
        Variant moved(std::move(assigned));
        NOVA_CHECK(context, assigned.Type() == VariantType::Nil && assigned.StringUseCount() == 0);
        NOVA_CHECK(context, moved.AsStringView() == StringView("alpha") && moved.StringUseCount() == 3);
        NOVA_CHECK(context, moved.TrySetString(allocator.Context(), StringView("beta")));
        NOVA_CHECK(context, moved.AsStringView() == StringView("beta"));
        NOVA_CHECK(context, value.AsStringView() == StringView("alpha") &&
                               copy.AsStringView() == StringView("alpha"));
        NOVA_CHECK(context, value.StringUseCount() == 2 && moved.StringUseCount() == 1);
        NOVA_CHECK(context, allocator.ActiveBlocks() == 4);
        copy.SetNil();
        NOVA_CHECK(context, value.StringUseCount() == 1 && allocator.ActiveBlocks() == 4);
        value.SetNil();
        NOVA_CHECK(context, allocator.ActiveBlocks() == 2 && moved.AsStringView() == StringView("beta"));
        moved = Variant::FromInt64(9);
        NOVA_CHECK(context, moved.Type() == VariantType::Int64 && allocator.ActiveBlocks() == 0);
        Variant s1;
        Variant s2;
        NOVA_CHECK(context, s1.TrySetString(allocator.Context(), StringView("one")));
        NOVA_CHECK(context, s2.TrySetString(allocator.Context(), StringView("two")));
        NOVA_CHECK(context, allocator.ActiveBlocks() == 4);
        s1 = std::move(s2);
        NOVA_CHECK(context, s2.Type() == VariantType::Nil && s1.AsStringView() == StringView("two"));
        NOVA_CHECK(context, allocator.ActiveBlocks() == 2);
        s1.SetNil();
        NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);

    {
        Variant value = Variant::FromInt64(7);
        allocator.FailNext();
        NOVA_CHECK(context, !value.TrySetString(allocator.Context(), StringView("cannot allocate this payload")));
        int64_t integer = 0;
        NOVA_CHECK(context, value.Type() == VariantType::Int64 && value.TryGetInt64(integer) && integer == 7);
        NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
        allocator.AllowAll();
        NOVA_CHECK(context, value.TrySetString(allocator.Context(), StringView("keep")));
        NOVA_CHECK(context, value.Type() == VariantType::String && value.AsStringView() == StringView("keep") &&
                               value.StringUseCount() == 1 && allocator.ActiveBlocks() == 2);
        allocator.FailNext();
        NOVA_CHECK(context, !value.TrySetString(allocator.Context(), StringView("replacement fails out of memory")));
        NOVA_CHECK(context, value.Type() == VariantType::String && value.AsStringView() == StringView("keep") &&
                               value.StringUseCount() == 1 && allocator.ActiveBlocks() == 2);
        allocator.AllowAll();
        Variant invalid = Variant::FromInt64(1);
        PokeTag(invalid, 250);
        const Result<void> copyResult = value.TryCopyFrom(invalid);
        NOVA_CHECK(context, copyResult.IsErr() && value.Type() == VariantType::String &&
                               value.AsStringView() == StringView("keep") && value.StringUseCount() == 1);
        const Result<void> selfCopy = value.TryCopyFrom(value);
        NOVA_CHECK(context, selfCopy.IsOk() && value.StringUseCount() == 1 &&
                               value.AsStringView() == StringView("keep"));
        const Result<void> intCopy = value.TryCopyFrom(Variant::FromInt64(42));
        NOVA_CHECK(context, intCopy.IsOk() && value.Type() == VariantType::Int64 &&
                               allocator.ActiveBlocks() == 0);
        NOVA_CHECK(context, value.TrySetString(allocator.Context(), StringView("fresh")));
        NOVA_CHECK(context, allocator.ActiveBlocks() == 2);
        NOVA_CHECK(context, value.TrySetString(allocator.Context(), StringView("replaced")));
        NOVA_CHECK(context, value.AsStringView() == StringView("replaced") && allocator.ActiveBlocks() == 2);
        // Self-aliasing TrySetString must read old view before releasing old payload.
        NOVA_CHECK(context, value.TrySetString(allocator.Context(), value.AsStringView()));
        NOVA_CHECK(context, value.AsStringView() == StringView("replaced") && value.StringUseCount() == 1 &&
                               allocator.ActiveBlocks() == 2);
        // TEXT-02 normalizes null data to an empty view. An allocation failure must
        // preserve the previous payload, and a retry must yield a valid empty string.
        allocator.FailNext();
        NOVA_CHECK(context, !value.TrySetString(allocator.Context(), StringView(nullptr, 4)));
        NOVA_CHECK(context, value.AsStringView() == StringView("replaced") && allocator.ActiveBlocks() == 2);
        allocator.AllowAll();
        NOVA_CHECK(context, value.TrySetString(allocator.Context(), StringView(nullptr, 4)));
        NOVA_CHECK(context, value.Type() == VariantType::String && value.AsStringView().IsEmpty() &&
                               value.Validate().IsOk() && value.StringUseCount() == 1);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);
}

#if defined(__clang__) || defined(__GNUC__)
#define NOVA_TEST_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_TEST_NOINLINE __declspec(noinline)
#else
#define NOVA_TEST_NOINLINE
#endif

NOVA_TEST_NOINLINE void Val03Part1IdentityAndNumeric(TestContext& context, TestAllocator& stringAllocator,
                                                     StringName interned) {
    const ReflectionEntityRef reference{0x0000000000010001ULL, ReflectionEntityHandle{7, 3}};
    const CallableRef callable{reference, 42, 9};
    Variant stringValue;
    NOVA_CHECK(context, stringValue.TrySetString(stringAllocator.Context(), StringView("hello")));
    Variant sources[15];
    sources[0] = Variant();
    sources[1] = Variant::FromBool(true);
    sources[2] = Variant::FromInt64(-42);
    sources[3] = Variant::FromFloat64(3.5);
    sources[4] = Variant::FromVec2(Vec2(1.5f, -2.5f));
    sources[5] = Variant::FromVec3(Vec3{1.0f, 2.0f, 3.0f});
    sources[6] = Variant::FromVec4(Vec4{1.0f, 2.0f, 3.0f, 4.0f});
    sources[7] = Variant::FromQuat(Quat{0.0f, 0.0f, 0.0f, 1.0f});
    sources[8] = Variant::FromColor(Color{0.25f, 0.5f, 0.75f, 1.0f});
    sources[9] = Variant::FromRect2(Rect2(Vec2(1.0f, 2.0f), Vec2(3.0f, 4.0f)));
    sources[10] = Variant::FromEntityHandle(ReflectionEntityHandle{7, 3});
    sources[11] = Variant::FromAssetHandle(AssetHandle{99});
    sources[12] = Variant::FromStringName(interned);
    sources[13] = stringValue;
    sources[14] = Variant::FromCallable(callable);
    for (size_t i = 0; i < 15; ++i) {
        NOVA_CHECK(context, sources[i].Validate().IsOk());
        Variant converted;
        const Result<void> result =
                sources[i].TryConvertTo(sources[i].Type(), stringAllocator.Context(), converted);
        NOVA_CHECK(context, result.IsOk() && converted.Validate().IsOk());
        NOVA_CHECK(context, SameValue(converted, sources[i]));
    }
    NOVA_CHECK(context, sources[13].StringUseCount() == 2);
    NOVA_CHECK(context, stringAllocator.ActiveBlocks() == 2);
    sources[13].SetNil();
    NOVA_CHECK(context, stringValue.StringUseCount() == 1 && stringAllocator.ActiveBlocks() == 2);
    stringValue.SetNil();
    NOVA_CHECK(context, stringAllocator.ActiveBlocks() == 0);
}

NOVA_TEST_NOINLINE void Val03Part2CrossConversions(TestContext& context, TestAllocator& stringAllocator,
                                                   StringName interned) {
    const Variant yes = Variant::FromBool(true);
    const Variant no = Variant::FromBool(false);
    Variant out;
    NOVA_CHECK(context, yes.TryConvertTo(VariantType::Int64, stringAllocator.Context(), out).IsOk());
    int64_t integer = 0;
    NOVA_CHECK(context, out.TryGetInt64(integer) && integer == 1);
    NOVA_CHECK(context, no.TryConvertTo(VariantType::Int64, stringAllocator.Context(), out).IsOk());
    NOVA_CHECK(context, out.TryGetInt64(integer) && integer == 0);
    NOVA_CHECK(context, yes.TryConvertTo(VariantType::Float64, stringAllocator.Context(), out).IsOk());
    double floating = 0.0;
    NOVA_CHECK(context, out.TryGetFloat64(floating) && floating == 1.0);
    NOVA_CHECK(context, no.TryConvertTo(VariantType::Float64, stringAllocator.Context(), out).IsOk());
    NOVA_CHECK(context, out.TryGetFloat64(floating) && floating == 0.0);

    NOVA_CHECK(context, Variant::FromInt64(0).TryConvertTo(VariantType::Bool, stringAllocator.Context(), out).IsOk());
    bool boolean = true;
    NOVA_CHECK(context, out.TryGetBool(boolean) && !boolean);
    NOVA_CHECK(context, Variant::FromInt64(1).TryConvertTo(VariantType::Bool, stringAllocator.Context(), out).IsOk());
    NOVA_CHECK(context, out.TryGetBool(boolean) && boolean);
    ExpectRejected(context, Variant::FromInt64(2), VariantType::Bool, stringAllocator.Context());
    ExpectRejected(context, Variant::FromInt64(-1), VariantType::Bool, stringAllocator.Context());

    const int64_t exactInts[] = {0, 1, -1, 9007199254740992LL, 9007199254740994LL,
                                 std::numeric_limits<int64_t>::min()};
    for (size_t i = 0; i < sizeof(exactInts) / sizeof(exactInts[0]); ++i) {
        const Result<void> result =
                Variant::FromInt64(exactInts[i]).TryConvertTo(VariantType::Float64, stringAllocator.Context(), out);
        NOVA_CHECK(context, result.IsOk() && out.Type() == VariantType::Float64 && out.TryGetFloat64(floating) &&
                               floating == static_cast<double>(exactInts[i]));
    }
    ExpectRejected(context, Variant::FromInt64(9007199254740993LL), VariantType::Float64,
                   stringAllocator.Context());
    ExpectRejected(context, Variant::FromInt64(std::numeric_limits<int64_t>::max()), VariantType::Float64,
                   stringAllocator.Context());

    const double exactDoubles[] = {0.0, -0.0, 42.0, -42.0, 9007199254740992.0};
    for (size_t i = 0; i < sizeof(exactDoubles) / sizeof(exactDoubles[0]); ++i) {
        const Result<void> result =
                Variant::FromFloat64(exactDoubles[i]).TryConvertTo(VariantType::Int64, stringAllocator.Context(), out);
        NOVA_CHECK(context, result.IsOk() && out.Type() == VariantType::Int64 && out.TryGetInt64(integer) &&
                               static_cast<double>(integer) == exactDoubles[i]);
    }
    ExpectRejected(context, Variant::FromFloat64(1.5), VariantType::Int64, stringAllocator.Context());
    ExpectRejected(context, Variant::FromFloat64(-0.25), VariantType::Int64, stringAllocator.Context());
    ExpectRejected(context, Variant::FromFloat64(1e20), VariantType::Int64, stringAllocator.Context());
    ExpectRejected(context, Variant::FromFloat64(-1e20), VariantType::Int64, stringAllocator.Context());
    ExpectRejected(context, Variant::FromFloat64(std::numeric_limits<double>::quiet_NaN()), VariantType::Int64,
                   stringAllocator.Context());
    ExpectRejected(context, Variant::FromFloat64(std::numeric_limits<double>::infinity()), VariantType::Int64,
                   stringAllocator.Context());
    ExpectRejected(context, Variant::FromFloat64(-std::numeric_limits<double>::infinity()), VariantType::Int64,
                   stringAllocator.Context());

    NOVA_CHECK(context, Variant::FromFloat64(0.0).TryConvertTo(VariantType::Bool, stringAllocator.Context(), out).IsOk());
    NOVA_CHECK(context, out.TryGetBool(boolean) && !boolean);
    NOVA_CHECK(context, Variant::FromFloat64(1.0).TryConvertTo(VariantType::Bool, stringAllocator.Context(), out).IsOk());
    NOVA_CHECK(context, out.TryGetBool(boolean) && boolean);
    ExpectRejected(context, Variant::FromFloat64(0.5), VariantType::Bool, stringAllocator.Context());
    ExpectRejected(context, Variant::FromFloat64(2.0), VariantType::Bool, stringAllocator.Context());
    ExpectRejected(context, Variant::FromFloat64(-1.0), VariantType::Bool, stringAllocator.Context());

    const Result<void> nameToString =
            Variant::FromStringName(interned).TryConvertTo(VariantType::String, stringAllocator.Context(), out);
    NOVA_CHECK(context, nameToString.IsOk() && out.Type() == VariantType::String &&
                           out.AsStringView() == StringView("Player") && out.StringUseCount() == 1 &&
                           stringAllocator.ActiveBlocks() == 2);
    // In-place self-conversion (this == &out) must not alias/UAF.
    Variant selfName = Variant::FromStringName(interned);
    NOVA_CHECK(context, selfName.TryConvertTo(VariantType::String, stringAllocator.Context(), selfName).IsOk());
    NOVA_CHECK(context, selfName.Type() == VariantType::String && selfName.AsStringView() == StringView("Player"));
    NOVA_CHECK(context, selfName.TryConvertTo(VariantType::String, stringAllocator.Context(), selfName).IsOk());
    NOVA_CHECK(context, selfName.Type() == VariantType::String && selfName.AsStringView() == StringView("Player") &&
                           selfName.StringUseCount() == 1);
    selfName.SetNil();
    out.SetNil();
    NOVA_CHECK(context, stringAllocator.ActiveBlocks() == 0);
    Variant beforeName = Variant::FromInt64(555);
    stringAllocator.FailNext();
    const Result<void> failedName =
            Variant::FromStringName(interned).TryConvertTo(VariantType::String, stringAllocator.Context(), beforeName);
    NOVA_CHECK(context, failedName.IsErr() && failedName.Code() == ErrorCode::OutOfMemory);
    NOVA_CHECK(context, beforeName.Type() == VariantType::Int64 && beforeName.TryGetInt64(integer) && integer == 555);
    NOVA_CHECK(context, stringAllocator.ActiveBlocks() == 0);
    stringAllocator.AllowAll();
}

NOVA_TEST_NOINLINE void Val03Part3RejectionsAndFactories(TestContext& context, TestAllocator& stringAllocator) {
    double floating = 0.0;
    Variant text;
    NOVA_CHECK(context, text.TrySetString(stringAllocator.Context(), StringView("text")));
    ExpectRejected(context, text, VariantType::StringName, stringAllocator.Context());
    ExpectRejected(context, text, VariantType::Int64, stringAllocator.Context());
    ExpectRejected(context, Variant::FromInt64(3), VariantType::Vec2, stringAllocator.Context());
    ExpectRejected(context, Variant::FromVec2(Vec2(1.0f, 2.0f)), VariantType::Float64, stringAllocator.Context());
    ExpectRejected(context, Variant::FromEntityHandle(ReflectionEntityHandle{7, 3}), VariantType::AssetHandle,
                   stringAllocator.Context());
    ExpectRejected(context, Variant::FromInt64(1), VariantType::Array, stringAllocator.Context());
    ExpectRejected(context, Variant::FromInt64(1), VariantType::Dictionary, stringAllocator.Context());
    ExpectRejected(context, Variant::FromInt64(1), static_cast<VariantType>(250), stringAllocator.Context());
    Variant invalidSource = Variant::FromInt64(1);
    PokeTag(invalidSource, 250);
    ExpectRejected(context, invalidSource, VariantType::Int64, stringAllocator.Context());
    text.SetNil();
    NOVA_CHECK(context, stringAllocator.ActiveBlocks() == 0);

    const Result<Variant> converted =
            Variant::Convert(Variant::FromInt64(5), VariantType::Float64, stringAllocator.Context());
    NOVA_CHECK(context, converted.IsOk() && converted.Value().Type() == VariantType::Float64);
    NOVA_CHECK(context, converted.IsOk() && converted.Value().TryGetFloat64(floating) && floating == 5.0);
    const Result<Variant> rejected =
            Variant::Convert(Variant::FromInt64(2), VariantType::Bool, stringAllocator.Context());
    NOVA_CHECK(context, rejected.IsErr());
    const Result<Variant> made =
            Variant::TryFromString(stringAllocator.Context(), StringView("beta"));
    NOVA_CHECK(context, made.IsOk() && made.Value().AsStringView() == StringView("beta"));
    stringAllocator.FailNext();
    const Result<Variant> failedString =
            Variant::TryFromString(stringAllocator.Context(), StringView("won't fit"));
    NOVA_CHECK(context, failedString.IsErr() && failedString.Code() == ErrorCode::OutOfMemory);
    NOVA_CHECK(context, stringAllocator.ActiveBlocks() == 2);
}

NOVA_TEST_NOINLINE void Val03ConversionMatrix(TestContext& context) {
    TestAllocator stringAllocator;
    {
        TestAllocator internAllocator;
        StringInternTable internTable(internAllocator.Context());
        StringName interned;
        NOVA_CHECK(context, internTable.TryIntern(StringView("Player"), interned));
        Val03Part1IdentityAndNumeric(context, stringAllocator, interned);
        Val03Part2CrossConversions(context, stringAllocator, interned);
        Val03Part3RejectionsAndFactories(context, stringAllocator);
    }
    NOVA_CHECK(context, stringAllocator.ActiveBlocks() == 0 && stringAllocator.ActiveBytes() == 0);
}

class CountingAllocator final : public IAllocator {
public:
    CountingAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}
    ~CountingAllocator() override = default;

    CountingAllocator(const CountingAllocator&) = delete;
    CountingAllocator& operator=(const CountingAllocator&) = delete;

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attempts;
        if (m_failOnAttempt > 0 && static_cast<int64_t>(m_attempts) == m_failOnAttempt) {
            ++m_failures;
            return nullptr;
        }
        if (!IsValidAlignment(alignment)) {
            ++m_failures;
            return nullptr;
        }
        const size_t effective = alignment > alignof(Header) ? alignment : alignof(Header);
        size_t total = 0;
        if (!CheckAddSize(sizeof(Header), effective - 1, total) || !CheckAddSize(total, sizeBytes, total)) {
            ++m_failures;
            return nullptr;
        }
        void* base = malloc(total);
        if (base == nullptr) {
            ++m_failures;
            return nullptr;
        }
        const uintptr_t start = reinterpret_cast<uintptr_t>(base) + sizeof(Header);
        const uintptr_t aligned = (start + (effective - 1)) & ~(static_cast<uintptr_t>(effective) - 1);
        Header header{kMagic, m_instanceId, sizeBytes, alignment, base};
        memcpy(reinterpret_cast<void*>(aligned - sizeof(Header)), &header, sizeof(Header));
        ++m_allocations;
        ++m_activeBlocks;
        m_activeBytes += sizeBytes;
        return reinterpret_cast<void*>(aligned);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        if (ptr == nullptr || !IsValidAlignment(alignment)) {
            ++m_badDeallocs;
            return false;
        }
        Header header{};
        memcpy(&header, reinterpret_cast<const void*>(reinterpret_cast<uintptr_t>(ptr) - sizeof(Header)),
               sizeof(Header));
        if (header.magic != kMagic || header.owner != m_instanceId || header.size != sizeBytes ||
            header.alignment != alignment) {
            ++m_badDeallocs;
            return false;
        }
        free(header.base);
        ++m_deallocations;
        --m_activeBlocks;
        m_activeBytes -= sizeBytes;
        return true;
    }

    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
    void FailAtOffset(uint64_t offsetFromNext) noexcept {
        m_failOnAttempt = static_cast<int64_t>(m_attempts + offsetFromNext);
    }
    void AllowAll() noexcept { m_failOnAttempt = -1; }
    [[nodiscard]] uint64_t Allocations() const noexcept { return m_allocations; }
    [[nodiscard]] uint64_t Deallocations() const noexcept { return m_deallocations; }
    [[nodiscard]] uint64_t BadDeallocs() const noexcept { return m_badDeallocs; }
    [[nodiscard]] uint64_t ActiveBlocks() const noexcept { return m_activeBlocks; }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_activeBytes; }

private:
    struct Header {
        uint64_t magic;
        uint64_t owner;
        size_t size;
        size_t alignment;
        void* base;
    };
    static constexpr uint64_t kMagic = UINT64_C(0x56414C434F554E54);

    uint64_t m_instanceId = 0;
    uint64_t m_attempts = 0;
    uint64_t m_failures = 0;
    uint64_t m_allocations = 0;
    uint64_t m_deallocations = 0;
    uint64_t m_badDeallocs = 0;
    uint64_t m_activeBlocks = 0;
    uint64_t m_activeBytes = 0;
    int64_t m_failOnAttempt = -1;
};

NOVA_TEST_NOINLINE void AssignCopyAlias(Variant& dst, const Variant& src) noexcept { dst = src; }
NOVA_TEST_NOINLINE void AssignMoveAlias(Variant& dst, Variant& src) noexcept { dst = std::move(src); }

NOVA_TEST_NOINLINE void Val04Part1SelfAssignAndExactLifetimes(TestContext& context) {
    CountingAllocator allocator;
    {
        // Trivial self-assignment.
        Variant num = Variant::FromInt64(-123456789LL);
        AssignCopyAlias(num, num);
        int64_t i64 = 0;
        NOVA_CHECK(context, num.TryGetInt64(i64) && i64 == -123456789LL);
        AssignMoveAlias(num, num);
        NOVA_CHECK(context, num.TryGetInt64(i64) && i64 == -123456789LL);

        // String self-assignment (copy, move, TryCopyFrom) with exact alloc/dealloc tracking.
        Variant str;
        NOVA_CHECK(context, str.TrySetString(allocator.Context(), StringView("self-assign")));
        NOVA_CHECK(context, allocator.Allocations() == 2 && allocator.Deallocations() == 0 &&
                               allocator.ActiveBlocks() == 2 && str.StringUseCount() == 1);
        AssignCopyAlias(str, str);
        NOVA_CHECK(context, str.Type() == VariantType::String && str.AsStringView() == StringView("self-assign") &&
                               str.StringUseCount() == 1 && allocator.Allocations() == 2 &&
                               allocator.Deallocations() == 0);
        AssignMoveAlias(str, str);
        NOVA_CHECK(context, str.Type() == VariantType::String && str.AsStringView() == StringView("self-assign") &&
                               str.StringUseCount() == 1 && allocator.Allocations() == 2 &&
                               allocator.Deallocations() == 0);
        NOVA_CHECK(context, str.TryCopyFrom(str).IsOk() && str.StringUseCount() == 1);

        // Shared-payload copy-assign, TryCopyFrom, and move-assign between two distinct Variants.
        Variant shared(str);
        NOVA_CHECK(context, str.StringUseCount() == 2 && shared.StringUseCount() == 2 &&
                               allocator.Allocations() == 2 && allocator.Deallocations() == 0);
        AssignCopyAlias(shared, str);
        NOVA_CHECK(context, str.StringUseCount() == 2 && shared.StringUseCount() == 2 &&
                               shared.AsStringView() == StringView("self-assign"));
        NOVA_CHECK(context, shared.TryCopyFrom(str).IsOk() && str.StringUseCount() == 2);
        AssignMoveAlias(shared, str);
        NOVA_CHECK(context, str.Type() == VariantType::Nil && str.StringUseCount() == 0 &&
                               shared.Type() == VariantType::String && shared.StringUseCount() == 1 &&
                               shared.AsStringView() == StringView("self-assign") &&
                               allocator.Deallocations() == 0 && allocator.ActiveBlocks() == 2);

        // Self-assignment on invalid tag does not crash; TryCopyFrom rejects.
        Variant bad = Variant::FromInt64(1);
        PokeTag(bad, 250);
        AssignCopyAlias(bad, bad);
        AssignMoveAlias(bad, bad);
        NOVA_CHECK(context, ReadTag(bad) == 250);
        const Result<void> badSelfCopy = bad.TryCopyFrom(bad);
        NOVA_CHECK(context, badSelfCopy.IsErr() && badSelfCopy.Code() == ErrorCode::InvalidArgument);
        bad.SetNil();

        // Exact destructor/deallocation count across multiple copies, COW detach, and OOM on 1st AND 2nd allocation.
        Variant keep;
        NOVA_CHECK(context, keep.TrySetString(allocator.Context(), StringView("prior-value")));
        const uint64_t allocsBeforeOom = allocator.Allocations();
        const uint64_t deallocsBeforeOom = allocator.Deallocations();
        // Fail on 1st allocation (VariantStringPayload control block).
        allocator.FailAtOffset(1);
        NOVA_CHECK(context, !keep.TrySetString(allocator.Context(), StringView("oom-control-block")));
        NOVA_CHECK(context, keep.Type() == VariantType::String && keep.AsStringView() == StringView("prior-value") &&
                               keep.StringUseCount() == 1 && allocator.Allocations() == allocsBeforeOom &&
                               allocator.Deallocations() == deallocsBeforeOom);
        allocator.FailAtOffset(1);
        const Result<Variant> oom1 = Variant::TryFromString(allocator.Context(), StringView("oom-control-block"));
        NOVA_CHECK(context, oom1.IsErr() && oom1.Code() == ErrorCode::OutOfMemory);

        // Fail on 2nd allocation (inner String byte buffer after VariantStringPayload succeeded).
        allocator.FailAtOffset(2);
        NOVA_CHECK(context, !keep.TrySetString(allocator.Context(), StringView("oom-string-buffer")));
        NOVA_CHECK(context, keep.Type() == VariantType::String && keep.AsStringView() == StringView("prior-value") &&
                               keep.StringUseCount() == 1 && allocator.Allocations() == allocsBeforeOom + 1 &&
                               allocator.Deallocations() == deallocsBeforeOom + 1);
        allocator.FailAtOffset(2);
        const Result<Variant> oom2 = Variant::TryFromString(allocator.Context(), StringView("oom-string-buffer"));
        NOVA_CHECK(context, oom2.IsErr() && oom2.Code() == ErrorCode::OutOfMemory &&
                               allocator.Allocations() == allocsBeforeOom + 2 &&
                               allocator.Deallocations() == deallocsBeforeOom + 2);
        allocator.AllowAll();
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0 &&
                           allocator.Allocations() == allocator.Deallocations() && allocator.BadDeallocs() == 0);
}

NOVA_TEST_NOINLINE void Val04Part2Utf8EmptyAndStaleStringName(TestContext& context) {
    CountingAllocator allocator;
    {
        // Empty / null StringView variants succeed and allocate only the control block.
        const Result<Variant> emptyDefault = Variant::TryFromString(allocator.Context(), StringView());
        NOVA_CHECK(context, emptyDefault.IsOk() && emptyDefault.Value().Validate().IsOk() &&
                               emptyDefault.Value().AsStringView().IsEmpty() && allocator.ActiveBlocks() == 1);
        const Result<Variant> emptyLit = Variant::TryFromString(allocator.Context(), StringView(""));
        NOVA_CHECK(context, emptyLit.IsOk() && emptyLit.Value().AsStringView().IsEmpty() &&
                               allocator.ActiveBlocks() == 2);
        const Result<Variant> nullNorm = Variant::TryFromString(allocator.Context(), StringView(nullptr, 16));
        NOVA_CHECK(context, nullNorm.IsOk() && nullNorm.Value().AsStringView().IsEmpty() &&
                               allocator.ActiveBlocks() == 3);

        // Valid multi-byte UTF-8 and embedded NUL (valid per TEXT-01/TEXT-02).
        const char utf8Bytes[] = "hi-\xE4\xB8\xAD\xE6\x96\x87-\xF0\x9F\x98\x80";
        const Result<Variant> utf8Ok = Variant::TryFromString(allocator.Context(), StringView(utf8Bytes));
        NOVA_CHECK(context, utf8Ok.IsOk() && utf8Ok.Value().Validate().IsOk() &&
                               utf8Ok.Value().AsStringView() == StringView(utf8Bytes));
        const char withNul[3] = {'a', '\0', 'b'};
        const Result<Variant> nulOk = Variant::TryFromString(allocator.Context(), StringView(withNul, 3));
        NOVA_CHECK(context, nulOk.IsOk() && nulOk.Value().Validate().IsOk() &&
                               nulOk.Value().AsStringView() == StringView(withNul, 3));

        // Invalid allocator rejected cleanly without touching prior value.
        Variant guarded = Variant::FromInt64(77);
        NOVA_CHECK(context, !guarded.TrySetString(AllocatorContext{}, StringView("no-alloc")));
        int64_t sentinel = 0;
        NOVA_CHECK(context, guarded.TryGetInt64(sentinel) && sentinel == 77);
        const Result<Variant> badAlloc = Variant::TryFromString(AllocatorContext{}, StringView("no-alloc"));
        NOVA_CHECK(context, badAlloc.IsErr() && badAlloc.Code() == ErrorCode::InvalidArgument);

        // Invalid UTF-8 rejected by both TrySetString and TryFromString with zero allocations.
        const uint64_t allocsBeforeInvalid = allocator.Allocations();
        struct BadUtf8Case {
            const unsigned char bytes[4];
            size_t len;
            uint32_t expectedOffset;
        };
        const BadUtf8Case badCases[] = {
                {{0x41u, 0xFFu, 0u, 0u}, 2, 1u},              // invalid lead byte
                {{0x80u, 0u, 0u, 0u}, 1, 0u},                 // stray continuation
                {{0x41u, 0xE4u, 0x41u, 0xADu}, 4, 1u},        // invalid continuation
                {{0xE4u, 0xB8u, 0u, 0u}, 2, 0u},              // truncated 3-byte sequence
                {{0xC0u, 0x80u, 0u, 0u}, 2, 0u},              // overlong encoding
                {{0xEDu, 0xA0u, 0x80u, 0u}, 3, 0u},           // UTF-16 surrogate
                {{0xF4u, 0x90u, 0x80u, 0x80u}, 4, 0u},        // > U+10FFFF
        };
        NOVA_CHECK(context, guarded.TrySetString(allocator.Context(), StringView("preserved")));
        const uint64_t allocsAfterPreserved = allocator.Allocations();
        for (size_t i = 0; i < sizeof(badCases) / sizeof(badCases[0]); ++i) {
            const StringView badView(reinterpret_cast<const char*>(badCases[i].bytes), badCases[i].len);
            NOVA_CHECK(context, !guarded.TrySetString(allocator.Context(), badView));
            NOVA_CHECK(context, guarded.AsStringView() == StringView("preserved"));
            const Result<Variant> res = Variant::TryFromString(allocator.Context(), badView);
            NOVA_CHECK(context, res.IsErr() && res.Code() == ErrorCode::InvalidEncoding &&
                                   res.GetError().position == badCases[i].expectedOffset);
        }
        NOVA_CHECK(context, allocator.Allocations() == allocsAfterPreserved &&
                               allocsAfterPreserved == allocsBeforeInvalid + 2);

        // Stale StringName (after Clear() and after table destruction) fails closed.
        Variant staleAfterDestroy;
        {
            TestAllocator internAlloc;
            StringInternTable table(internAlloc.Context());
            StringName emptySn;
            NOVA_CHECK(context, table.TryIntern(StringView(""), emptySn));
            Variant emptySnVar = Variant::FromStringName(emptySn);
            NOVA_CHECK(context, emptySnVar.Validate().IsOk());
            StringName gotEmpty;
            NOVA_CHECK(context, emptySnVar.TryGetStringName(gotEmpty) && gotEmpty == emptySn);
            Variant convertedEmpty;
            NOVA_CHECK(context,
                       emptySnVar.TryConvertTo(VariantType::String, allocator.Context(), convertedEmpty).IsOk() &&
                               convertedEmpty.AsStringView().IsEmpty());

            // Invalid allocator on StringName -> String returns InvalidArgument.
            Variant outSentinel = Variant::FromInt64(88);
            const Result<void> badAllocConv =
                    emptySnVar.TryConvertTo(VariantType::String, AllocatorContext{}, outSentinel);
            NOVA_CHECK(context, badAllocConv.IsErr() && badAllocConv.Code() == ErrorCode::InvalidArgument &&
                                   outSentinel.TryGetInt64(sentinel) && sentinel == 88);

            // Invalid UTF-8 interned in StringName -> String returns InvalidEncoding.
            const unsigned char rawBad[2] = {0x41u, 0xFFu};
            StringName badUtf8Sn;
            NOVA_CHECK(context,
                       table.TryIntern(StringView(reinterpret_cast<const char*>(rawBad), 2), badUtf8Sn));
            const Result<void> badUtf8Conv =
                    Variant::FromStringName(badUtf8Sn).TryConvertTo(VariantType::String, allocator.Context(),
                                                                    outSentinel);
            NOVA_CHECK(context, badUtf8Conv.IsErr() && badUtf8Conv.Code() == ErrorCode::InvalidEncoding &&
                                   badUtf8Conv.GetError().position == 1u &&
                                   outSentinel.TryGetInt64(sentinel) && sentinel == 88);

            // Clear invalidates existing StringName handles.
            StringName liveSn;
            NOVA_CHECK(context, table.TryIntern(StringView("LiveName"), liveSn));
            Variant clearedVar = Variant::FromStringName(liveSn);
            NOVA_CHECK(context, clearedVar.Validate().IsOk());
            table.Clear();
            const Result<void> clearedVal = clearedVar.Validate();
            NOVA_CHECK(context, clearedVal.IsErr() && clearedVal.Code() == ErrorCode::InvalidHandle);
            StringName untouchedSn;
            NOVA_CHECK(context, !clearedVar.TryGetStringName(untouchedSn) && !untouchedSn.IsValid());
            const Result<void> clearedCopy = outSentinel.TryCopyFrom(clearedVar);
            NOVA_CHECK(context, clearedCopy.IsErr() && clearedCopy.Code() == ErrorCode::InvalidHandle &&
                                   outSentinel.TryGetInt64(sentinel) && sentinel == 88);
            const Result<void> clearedConv =
                    clearedVar.TryConvertTo(VariantType::String, allocator.Context(), outSentinel);
            NOVA_CHECK(context, clearedConv.IsErr() && clearedConv.Code() == ErrorCode::InvalidHandle);

            StringName doomedSn;
            NOVA_CHECK(context, table.TryIntern(StringView("Doomed"), doomedSn));
            staleAfterDestroy = Variant::FromStringName(doomedSn);
            NOVA_CHECK(context, staleAfterDestroy.Validate().IsOk());
        }
        const Result<void> destroyedVal = staleAfterDestroy.Validate();
        NOVA_CHECK(context, destroyedVal.IsErr() && destroyedVal.Code() == ErrorCode::InvalidHandle);
        StringName outDestroyed;
        NOVA_CHECK(context, !staleAfterDestroy.TryGetStringName(outDestroyed));
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0 &&
                           allocator.Allocations() == allocator.Deallocations() && allocator.BadDeallocs() == 0);
}

NOVA_TEST_NOINLINE void Val04Part3NumericOverflowAndNanBoundaries(TestContext& context) {
    TestAllocator allocator;
    Variant out;
    double d = 0.0;
    int64_t i = 0;
    bool b = false;

    // Int64 -> Float64 exact boundaries vs lossy/overflowing boundaries (no UB on INT64_MAX rounding to 2^63).
    const int64_t exactInt64s[] = {
            std::numeric_limits<int64_t>::min(),
            -(1LL << 53),
            0LL,
            (1LL << 53),
            9223372036854774784LL, // 2^63 - 1024: largest IEEE-754 double < 2^63
    };
    for (size_t idx = 0; idx < sizeof(exactInt64s) / sizeof(exactInt64s[0]); ++idx) {
        const Result<void> res = Variant::FromInt64(exactInt64s[idx])
                                         .TryConvertTo(VariantType::Float64, allocator.Context(), out);
        NOVA_CHECK(context, res.IsOk() && out.TryGetFloat64(d) && isfinite(d) &&
                               d == static_cast<double>(exactInt64s[idx]));
    }
    const int64_t lossyInt64s[] = {
            std::numeric_limits<int64_t>::min() + 1LL,
            -(1LL << 53) - 1LL,
            (1LL << 53) + 1LL,
            9223372036854774785LL, // 2^63 - 1023
            9223372036854775295LL, // INT64_MAX - 512 (rounds down)
            9223372036854775296LL, // INT64_MAX - 511 (rounds up to +2^63!)
            std::numeric_limits<int64_t>::max(),
    };
    for (size_t idx = 0; idx < sizeof(lossyInt64s) / sizeof(lossyInt64s[0]); ++idx) {
        ExpectRejected(context, Variant::FromInt64(lossyInt64s[idx]), VariantType::Float64, allocator.Context());
    }

    // Float64 -> Int64 exact boundaries vs +2^63, below -2^63, NaN, -NaN, +/-Inf, subnormals.
    const double exactFloats[] = {
            -9223372036854775808.0, // -2^63 == INT64_MIN
            9223372036854774784.0,  // 2^63 - 1024
            -9007199254740992.0,
            -0.0,
            0.0,
    };
    const int64_t expectedFromFloats[] = {
            std::numeric_limits<int64_t>::min(),
            9223372036854774784LL,
            -(1LL << 53),
            0LL,
            0LL,
    };
    for (size_t idx = 0; idx < sizeof(exactFloats) / sizeof(exactFloats[0]); ++idx) {
        const Result<void> res = Variant::FromFloat64(exactFloats[idx])
                                         .TryConvertTo(VariantType::Int64, allocator.Context(), out);
        NOVA_CHECK(context, res.IsOk() && out.TryGetInt64(i) && i == expectedFromFloats[idx]);
    }
    const double badFloatsToInt[] = {
            9223372036854775808.0,  // +2^63: exact out-of-range upper boundary
            -9223372036854777856.0, // -2^63 - 2048: one ULP below INT64_MIN
            std::numeric_limits<double>::quiet_NaN(),
            -std::numeric_limits<double>::quiet_NaN(),
            std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::denorm_min(),
            -std::numeric_limits<double>::denorm_min(),
            std::numeric_limits<double>::max(),
            -std::numeric_limits<double>::max(),
            -0.5,
            0.9999999999999999,
    };
    for (size_t idx = 0; idx < sizeof(badFloatsToInt) / sizeof(badFloatsToInt[0]); ++idx) {
        ExpectRejected(context, Variant::FromFloat64(badFloatsToInt[idx]), VariantType::Int64, allocator.Context());
    }

    // Float64 -> Bool: -0.0 succeeds (false); NaN/-NaN/+Inf/-Inf/subnormal/near-1 rejected.
    NOVA_CHECK(context, Variant::FromFloat64(-0.0).TryConvertTo(VariantType::Bool, allocator.Context(), out).IsOk() &&
                           out.TryGetBool(b) && !b);
    const double badFloatsToBool[] = {
            std::numeric_limits<double>::quiet_NaN(),
            -std::numeric_limits<double>::quiet_NaN(),
            std::numeric_limits<double>::infinity(),
            -std::numeric_limits<double>::infinity(),
            std::numeric_limits<double>::denorm_min(),
            -std::numeric_limits<double>::denorm_min(),
            0.9999999999999999,
            1.0000000000000002,
    };
    for (size_t idx = 0; idx < sizeof(badFloatsToBool) / sizeof(badFloatsToBool[0]); ++idx) {
        ExpectRejected(context, Variant::FromFloat64(badFloatsToBool[idx]), VariantType::Bool, allocator.Context());
    }

    // Int64 -> Bool extreme bounds rejected; failed in-place conversion preserves source.
    ExpectRejected(context, Variant::FromInt64(std::numeric_limits<int64_t>::min()), VariantType::Bool,
                   allocator.Context());
    ExpectRejected(context, Variant::FromInt64(std::numeric_limits<int64_t>::max()), VariantType::Bool,
                   allocator.Context());
    Variant inPlace = Variant::FromFloat64(std::numeric_limits<double>::infinity());
    NOVA_CHECK(context, inPlace.TryConvertTo(VariantType::Int64, allocator.Context(), inPlace).IsErr());
    NOVA_CHECK(context, inPlace.TryGetFloat64(d) && isinf(d) && d > 0.0);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

NOVA_TEST_NOINLINE void Val04HardeningBoundaries(TestContext& context) {
    Val04Part1SelfAssignAndExactLifetimes(context);
    Val04Part2Utf8EmptyAndStaleStringName(context);
    Val04Part3NumericOverflowAndNanBoundaries(context);
}

} // namespace

void RunValueTests(TestContext& context) {
    RunCase(context, "VAL-01 fixed 32B Variant layout and invalid tag rejection", Val01FixedLayoutAndTagValidation);
    RunCase(context, "VAL-02 non-trivial String ownership/failure preservation", Val02NonTrivialOwnershipAndFailurePreservation);
    RunCase(context, "VAL-03 explicit conversion matrix", Val03ConversionMatrix);
    RunCase(context, "VAL-04 hardening: self-assign, NaN/overflow, UTF-8, OOM rollback & lifetimes",
            Val04HardeningBoundaries);
}

} // namespace nova::test
