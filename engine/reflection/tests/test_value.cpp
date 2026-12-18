#include <limits>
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

} // namespace

void RunValueTests(TestContext& context) {
    RunCase(context, "VAL-01 fixed 32B Variant layout and invalid tag rejection", Val01FixedLayoutAndTagValidation);
    RunCase(context, "VAL-02 non-trivial String ownership/failure preservation", Val02NonTrivialOwnershipAndFailurePreservation);
    RunCase(context, "VAL-03 explicit conversion matrix", Val03ConversionMatrix);
}

} // namespace nova::test
