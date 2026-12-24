#include <limits>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <utility>

#include "test_harness.hpp"

namespace nova::test {

namespace {

PropertyInfo MakeProperty(ClassDB& db, uint64_t stableFieldId, const char* name, VariantType type,
                          PropertyFlags flags, const Variant& defaultValue) {
    PropertyInfo property;
    property.stableFieldId = stableFieldId;
    property.name = Name(db, name);
    property.variantType = type;
    property.flags = flags;
    property.defaultValue = defaultValue;
    return property;
}

ParameterInfo MakeParameter(ClassDB& db, const char* name, VariantType type) {
    ParameterInfo parameter;
    parameter.name = Name(db, name);
    parameter.variantType = type;
    return parameter;
}

TypeInfo MakeType(ClassDB& db, TypeGUID guid, const char* name) {
    TypeInfo info;
    info.typeGuid = guid;
    info.name = Name(db, name);
    info.schemaVersion = 1;
    info.size = 32;
    info.alignment = 8;
    info.isTriviallyRelocatable = true;
    info.properties = Array<PropertyInfo>(db.Allocator());
    info.methods = Array<MethodInfo>(db.Allocator());
    info.signals = Array<SignalInfo>(db.Allocator());
    return info;
}

bool AddProperty(TypeInfo& info, const PropertyInfo& property) {
    return info.properties.Reserve(info.properties.Size() + 1) && info.properties.TryPushBack(property);
}

MethodInfo MakeMethod(ClassDB& db, const char* name, VariantType returnType) {
    MethodInfo method;
    method.name = Name(db, name);
    method.returnType = returnType;
    method.parameters = Array<ParameterInfo>(db.Allocator());
    return method;
}

bool AddParameter(MethodInfo& method, const ParameterInfo& parameter) {
    return method.parameters.Reserve(method.parameters.Size() + 1) && method.parameters.TryPushBack(parameter);
}

bool AddMethod(TypeInfo& info, MethodInfo&& method) {
    return info.methods.Reserve(info.methods.Size() + 1) && info.methods.TryPushBack(std::move(method));
}

EnumInfo MakeEnum(ClassDB& db, TypeGUID guid, const char* name) {
    EnumInfo info;
    info.enumGuid = guid;
    info.name = Name(db, name);
    info.values = Array<EnumValueInfo>(db.Allocator());
    return info;
}

bool AddEnumValue(EnumInfo& info, ClassDB& db, const char* name, int64_t value) {
    EnumValueInfo entry;
    entry.name = Name(db, name);
    entry.value = value;
    return info.values.Reserve(info.values.Size() + 1) && info.values.TryPushBack(entry);
}

TypeInfo MakeSimpleType(ClassDB& db, TypeGUID guid, const char* name, uint64_t stableFieldId,
                        const char* fieldName, VariantType fieldType, const Variant& defaultValue) {
    TypeInfo info = MakeType(db, guid, name);
    (void)AddProperty(info, MakeProperty(db, stableFieldId, fieldName, fieldType, PropertyFlags::Save,
                                         defaultValue));
    return info;
}

void Ref01StableGuidVsDenseId(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db1(allocator.Context());
        ClassDB db2(allocator.Context());
        NOVA_CHECK(context, db1.RegisterType(MakeSimpleType(db1, 1001, "Alpha", 7, "value", VariantType::Int64,
                                                            Variant::FromInt64(1)))
                                    .IsOk());
        NOVA_CHECK(context, db1.RegisterType(MakeSimpleType(db1, 1002, "Beta", 9, "value", VariantType::Float64,
                                                            Variant::FromFloat64(2.0)))
                                    .IsOk());
        NOVA_CHECK(context, db2.RegisterType(MakeSimpleType(db2, 1002, "Beta", 9, "value", VariantType::Float64,
                                                            Variant::FromFloat64(2.0)))
                                    .IsOk());
        NOVA_CHECK(context, db2.RegisterType(MakeSimpleType(db2, 1001, "Alpha", 7, "value", VariantType::Int64,
                                                            Variant::FromInt64(1)))
                                    .IsOk());
        const TypeInfo* alpha1 = db1.FindByGuid(1001);
        const TypeInfo* beta1 = db1.FindByGuid(1002);
        const TypeInfo* alpha2 = db2.FindByGuid(1001);
        const TypeInfo* beta2 = db2.FindByGuid(1002);
        NOVA_CHECK(context, alpha1 != nullptr && beta1 != nullptr && alpha2 != nullptr && beta2 != nullptr);
        if (alpha1 == nullptr || beta1 == nullptr || alpha2 == nullptr || beta2 == nullptr) {
            return;
        }
        NOVA_CHECK(context, alpha1->typeId == 1 && beta1->typeId == 2);
        NOVA_CHECK(context, beta2->typeId == 1 && alpha2->typeId == 2);
        NOVA_CHECK(context, alpha1->typeId != alpha2->typeId && beta1->typeId != beta2->typeId);
        NOVA_CHECK(context, db1.FindById(alpha1->typeId) == alpha1 && db1.FindById(beta1->typeId) == beta1);
        NOVA_CHECK(context, db2.FindByName(StringView("Alpha")) == alpha2);
        NOVA_CHECK(context, db1.FindByName(StringView("Missing")) == nullptr);
        NOVA_CHECK(context, db1.FindByName(Name(db1, "Beta")) == beta1);
        const PropertyInfo* field1 = db1.FindProperty(alpha1->typeId, 7);
        const PropertyInfo* field2 = db2.FindProperty(alpha2->typeId, 7);
        NOVA_CHECK(context, field1 != nullptr && field2 != nullptr);
        NOVA_CHECK(context, field1 != nullptr && field2 != nullptr && field1->stableFieldId == field2->stableFieldId &&
                               field1->name.View() == field2->name.View() &&
                               field1->variantType == field2->variantType);
        NOVA_CHECK(context, db1.FindProperty(alpha1->typeId, 99) == nullptr);
        NOVA_CHECK(context, db1.FindProperty(alpha1->typeId, 0) == nullptr);

        const size_t typesBefore = db1.TypeCount();
        const uint64_t generationBefore = db1.Generation();
        const Result<TypeID> duplicateGuid =
                db1.RegisterType(MakeSimpleType(db1, 1001, "Gamma", 1, "x", VariantType::Int64, Variant::FromInt64(0)));
        NOVA_CHECK(context, duplicateGuid.IsErr() && duplicateGuid.Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(context, db1.TypeCount() == typesBefore && db1.Generation() == generationBefore);
        NOVA_CHECK(context, db1.FindByName(StringView("Gamma")) == nullptr);
        const Result<TypeID> duplicateName =
                db1.RegisterType(MakeSimpleType(db1, 1003, "Alpha", 1, "x", VariantType::Int64, Variant::FromInt64(0)));
        NOVA_CHECK(context, duplicateName.IsErr() && duplicateName.Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(context, db1.TypeCount() == typesBefore && db1.FindByGuid(1003) == nullptr);
        TypeInfo zeroGuid = MakeType(db1, 0, "ZeroGuid");
        NOVA_CHECK(context, db1.RegisterType(zeroGuid).IsErr());
        TypeInfo badAlignment = MakeType(db1, 1004, "BadAlign");
        badAlignment.alignment = 3;
        const Result<TypeID> alignmentResult = db1.RegisterType(badAlignment);
        NOVA_CHECK(context, alignmentResult.IsErr() && alignmentResult.Code() == ErrorCode::InvalidAlignment);
        NOVA_CHECK(context, db1.TypeCount() == typesBefore && db1.FindByGuid(1004) == nullptr);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

void Ref02FieldDescriptorTableAndRollback(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        TypeInfo item = MakeType(db, 2001, "Item");
        (void)AddProperty(item, MakeProperty(db, 40, "second", VariantType::Int64, PropertyFlags::Save, Variant::FromInt64(0)));
        (void)AddProperty(item, MakeProperty(db, 5, "first", VariantType::Bool,
                                             PropertyFlags::Readable | PropertyFlags::Observe, Variant::FromBool(false)));
        NOVA_CHECK(context, db.RegisterType(item).IsOk());
        const TypeInfo* registered = db.FindByGuid(2001);
        NOVA_CHECK(context, registered != nullptr && registered->properties.Size() == 2);
        if (registered != nullptr && registered->properties.Size() == 2) {
            const PropertyInfo* first = registered->properties.TryGet(0);
            const PropertyInfo* second = registered->properties.TryGet(1);
            NOVA_CHECK(context, first->id == 1 && first->stableFieldId == 40);
            NOVA_CHECK(context, second->id == 2 && second->stableFieldId == 5);
            NOVA_CHECK(context, second->variantType == VariantType::Bool);
        }
        NOVA_CHECK(context, db.FindProperty(registered != nullptr ? registered->typeId : 0, 40) != nullptr);
        NOVA_CHECK(context, db.FindProperty(registered != nullptr ? registered->typeId : 0, 5) != nullptr);
        const size_t typesBefore = db.TypeCount();
        const uint64_t generationBefore = db.Generation();

        TypeInfo duplicateField = MakeType(db, 2002, "Broken");
        (void)AddProperty(duplicateField, MakeProperty(db, 1, "a", VariantType::Int64, PropertyFlags::Save, Variant::FromInt64(0)));
        (void)AddProperty(duplicateField, MakeProperty(db, 1, "b", VariantType::Int64, PropertyFlags::Save, Variant::FromInt64(0)));
        const Result<TypeID> duplicateResult = db.RegisterType(duplicateField);
        NOVA_CHECK(context, duplicateResult.IsErr() && duplicateResult.Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(context, db.TypeCount() == typesBefore && db.Generation() == generationBefore);
        NOVA_CHECK(context, db.FindByGuid(2002) == nullptr && db.FindByName(StringView("Broken")) == nullptr);

        TypeInfo zeroField = MakeType(db, 2003, "ZeroField");
        (void)AddProperty(zeroField, MakeProperty(db, 0, "a", VariantType::Int64, PropertyFlags::Save, Variant::FromInt64(0)));
        const Result<TypeID> zeroResult = db.RegisterType(zeroField);
        NOVA_CHECK(context, zeroResult.IsErr() && zeroResult.Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, db.FindByGuid(2003) == nullptr);

        TypeInfo transientSave = MakeType(db, 2004, "TransientSave");
        (void)AddProperty(transientSave, MakeProperty(db, 1, "a", VariantType::Int64,
                                                      PropertyFlags::Transient | PropertyFlags::Save,
                                                      Variant::FromInt64(0)));
        const Result<TypeID> transientResult = db.RegisterType(transientSave);
        NOVA_CHECK(context, transientResult.IsErr() && transientResult.Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, db.FindByGuid(2004) == nullptr);

        TypeInfo animatableReadOnly = MakeType(db, 2005, "AnimatableReadOnly");
        (void)AddProperty(animatableReadOnly, MakeProperty(db, 1, "a", VariantType::Int64, PropertyFlags::Animatable,
                                                           Variant::FromInt64(0)));
        NOVA_CHECK(context, db.RegisterType(animatableReadOnly).IsErr());
        NOVA_CHECK(context, db.FindByGuid(2005) == nullptr);

        TypeInfo duplicateName = MakeType(db, 2006, "DuplicateName");
        (void)AddProperty(duplicateName, MakeProperty(db, 1, "same", VariantType::Int64, PropertyFlags::Save, Variant::FromInt64(0)));
        (void)AddProperty(duplicateName, MakeProperty(db, 2, "same", VariantType::Int64, PropertyFlags::Save, Variant::FromInt64(0)));
        NOVA_CHECK(context, db.RegisterType(duplicateName).IsErr());

        TypeInfo defaultMismatch = MakeType(db, 2007, "DefaultMismatch");
        (void)AddProperty(defaultMismatch, MakeProperty(db, 1, "a", VariantType::Int64, PropertyFlags::Save,
                                                        Variant::FromBool(true)));
        const Result<TypeID> mismatchResult = db.RegisterType(defaultMismatch);
        NOVA_CHECK(context, mismatchResult.IsErr() && mismatchResult.Code() == ErrorCode::InvalidArgument);

        TypeInfo validFlags = MakeType(db, 2008, "ValidFlags");
        (void)AddProperty(validFlags, MakeProperty(db, 1, "one", VariantType::Int64, PropertyFlags::Transient,
                                                   Variant::FromInt64(0)));
        (void)AddProperty(validFlags, MakeProperty(db, 2, "two", VariantType::Bool,
                                                   PropertyFlags::Save | PropertyFlags::Writable | PropertyFlags::Animatable,
                                                   Variant::FromBool(true)));
        (void)AddProperty(validFlags, MakeProperty(db, 3, "three", VariantType::Float64,
                                                   PropertyFlags::Export | PropertyFlags::Observe,
                                                   Variant::FromFloat64(1.5)));
        NOVA_CHECK(context, db.RegisterType(validFlags).IsOk());
        NOVA_CHECK(context, db.FindByGuid(2008) != nullptr && db.TypeCount() == typesBefore + 1);
        NOVA_CHECK(context, db.FindByGuid(2002) == nullptr && db.FindByGuid(2003) == nullptr &&
                               db.FindByGuid(2004) == nullptr && db.FindByGuid(2007) == nullptr);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

#if defined(__clang__) || defined(__GNUC__)
#define NOVA_TEST_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_TEST_NOINLINE __declspec(noinline)
#else
#define NOVA_TEST_NOINLINE
#endif

NOVA_TEST_NOINLINE void Ref03NegativeOverloads(TestContext& context, ClassDB& db) {
    const VariantType intArg[1] = {VariantType::Int64};
    const VariantType intIntArg[2] = {VariantType::Int64, VariantType::Int64};
    const size_t typesBefore = db.TypeCount();
    {
        TypeInfo duplicate = MakeType(db, 3002, "DuplicateMethods");
        MethodInfo first = MakeMethod(db, "foo", VariantType::Int64);
        (void)AddParameter(first, MakeParameter(db, "a", VariantType::Int64));
        (void)AddMethod(duplicate, std::move(first));
        MethodInfo second = MakeMethod(db, "foo", VariantType::Int64);
        (void)AddParameter(second, MakeParameter(db, "a", VariantType::Int64));
        (void)AddMethod(duplicate, std::move(second));
        const Result<TypeID> duplicateResult = db.RegisterType(duplicate);
        NOVA_CHECK(context, duplicateResult.IsErr() && duplicateResult.Code() == ErrorCode::AlreadyExists);
        NOVA_CHECK(context, db.TypeCount() == typesBefore && db.FindByGuid(3002) == nullptr);
    }
    {
        TypeInfo prefixDefault = MakeType(db, 3003, "PrefixDefault");
        MethodInfo shortMethod = MakeMethod(db, "foo", VariantType::Int64);
        (void)AddParameter(shortMethod, MakeParameter(db, "a", VariantType::Int64));
        (void)AddMethod(prefixDefault, std::move(shortMethod));
        MethodInfo longDefault = MakeMethod(db, "foo", VariantType::Int64);
        (void)AddParameter(longDefault, MakeParameter(db, "a", VariantType::Int64));
        ParameterInfo optional = MakeParameter(db, "b", VariantType::Int64);
        optional.hasDefaultValue = true;
        optional.defaultValue = Variant::FromInt64(0);
        (void)AddParameter(longDefault, optional);
        (void)AddMethod(prefixDefault, std::move(longDefault));
        NOVA_CHECK(context, db.RegisterType(prefixDefault).IsErr());
        NOVA_CHECK(context, db.FindByGuid(3003) == nullptr);
    }
    {
        TypeInfo requiredExtra = MakeType(db, 3004, "RequiredExtraOverload");
        MethodInfo oneArg = MakeMethod(db, "foo", VariantType::Int64);
        (void)AddParameter(oneArg, MakeParameter(db, "a", VariantType::Int64));
        (void)AddMethod(requiredExtra, std::move(oneArg));
        MethodInfo twoArgs = MakeMethod(db, "foo", VariantType::Int64);
        (void)AddParameter(twoArgs, MakeParameter(db, "a", VariantType::Int64));
        (void)AddParameter(twoArgs, MakeParameter(db, "b", VariantType::Int64));
        (void)AddMethod(requiredExtra, std::move(twoArgs));
        NOVA_CHECK(context, db.RegisterType(requiredExtra).IsOk());
        const TypeInfo* extraType = db.FindByGuid(3004);
        NOVA_CHECK(context, extraType != nullptr && extraType->methods.Size() == 2);
        if (extraType != nullptr && extraType->methods.Size() == 2) {
            const MethodID oneId = extraType->methods.TryGet(0)->id;
            const MethodID twoId = extraType->methods.TryGet(1)->id;
            const Result<MethodID> resolveOne =
                    db.ResolveMethod(extraType->typeId, Name(db, "foo"), Span<const VariantType>(intArg, 1));
            const Result<MethodID> resolveTwo =
                    db.ResolveMethod(extraType->typeId, Name(db, "foo"), Span<const VariantType>(intIntArg, 2));
            NOVA_CHECK(context, resolveOne.IsOk() && resolveOne.Value() == oneId);
            NOVA_CHECK(context, resolveTwo.IsOk() && resolveTwo.Value() == twoId);
        }
    }
    {
        TypeInfo tooMany = MakeType(db, 3005, "TooManyParameters");
        MethodInfo many = MakeMethod(db, "many", VariantType::Nil);
        for (int i = 0; i < 17; ++i) {
            char parameterName[16] = {'p', static_cast<char>('0' + i / 10), static_cast<char>('0' + i % 10), '\0'};
            (void)AddParameter(many, MakeParameter(db, parameterName, VariantType::Int64));
        }
        (void)AddMethod(tooMany, std::move(many));
        const Result<TypeID> tooManyResult = db.RegisterType(tooMany);
        NOVA_CHECK(context, tooManyResult.IsErr() && tooManyResult.Code() == ErrorCode::OutOfCapacity);
    }
    {
        TypeInfo unsupported = MakeType(db, 3006, "UnsupportedReturn");
        MethodInfo arrayReturn = MakeMethod(db, "get", VariantType::Array);
        (void)AddMethod(unsupported, std::move(arrayReturn));
        NOVA_CHECK(context, db.RegisterType(unsupported).IsErr());
    }
}

NOVA_TEST_NOINLINE void Ref03MethodSignatureAndOverloadAmbiguity(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        {
            TypeInfo actor = MakeType(db, 3001, "Actor");
            MethodInfo computeInt = MakeMethod(db, "compute", VariantType::Int64);
            (void)AddParameter(computeInt, MakeParameter(db, "a", VariantType::Int64));
            ParameterInfo defaultB = MakeParameter(db, "b", VariantType::Int64);
            defaultB.hasDefaultValue = true;
            defaultB.defaultValue = Variant::FromInt64(5);
            (void)AddParameter(computeInt, defaultB);
            (void)AddMethod(actor, std::move(computeInt));
            MethodInfo computeFloat = MakeMethod(db, "compute", VariantType::Float64);
            (void)AddParameter(computeFloat, MakeParameter(db, "x", VariantType::Float64));
            (void)AddMethod(actor, std::move(computeFloat));
            MethodInfo reset = MakeMethod(db, "reset", VariantType::Nil);
            (void)AddMethod(actor, std::move(reset));
            NOVA_CHECK(context, db.RegisterType(actor).IsOk());
        }
        const TypeInfo* registered = db.FindByGuid(3001);
        NOVA_CHECK(context, registered != nullptr);
        if (registered == nullptr) {
            return;
        }
        NOVA_CHECK(context, registered->methods.Size() == 3);
        const MethodInfo* intMethod = registered->methods.TryGet(0);
        const MethodInfo* floatMethod = registered->methods.TryGet(1);
        const MethodInfo* voidMethod = registered->methods.TryGet(2);
        NOVA_CHECK(context, intMethod->id != kInvalidMethodId && floatMethod->id != kInvalidMethodId &&
                               voidMethod->id != kInvalidMethodId);
        NOVA_CHECK(context, intMethod->id != floatMethod->id && intMethod->id != voidMethod->id &&
                               floatMethod->id != voidMethod->id);
        NOVA_CHECK(context, intMethod->returnType == VariantType::Int64);
        NOVA_CHECK(context, intMethod->parameters.Size() == 2);
        NOVA_CHECK(context, intMethod->parameters.TryGet(1)->hasDefaultValue &&
                               intMethod->parameters.TryGet(1)->defaultValue.Type() == VariantType::Int64);
        int64_t defaultInt = 0;
        NOVA_CHECK(context, intMethod->parameters.TryGet(1)->defaultValue.TryGetInt64(defaultInt) && defaultInt == 5);
        NOVA_CHECK(context, floatMethod->returnType == VariantType::Float64 &&
                               floatMethod->parameters.Size() == 1 &&
                               floatMethod->parameters.TryGet(0)->variantType == VariantType::Float64);
        NOVA_CHECK(context, voidMethod->returnType == VariantType::Nil &&
                               voidMethod->parameters.Size() == 0);
        NOVA_CHECK(context, db.FindMethod(registered->typeId, intMethod->id) == intMethod);
        NOVA_CHECK(context, db.FindMethod(registered->typeId, 9999) == nullptr);

        const StringName computeName = Name(db, "compute");
        const VariantType intArg[1] = {VariantType::Int64};
        const VariantType intIntArg[2] = {VariantType::Int64, VariantType::Int64};
        const VariantType floatArg[1] = {VariantType::Float64};
        const VariantType boolArg[1] = {VariantType::Bool};
        const Result<MethodID> resolvedInt =
                db.ResolveMethod(registered->typeId, computeName, Span<const VariantType>(intArg, 1));
        const Result<MethodID> resolvedIntInt =
                db.ResolveMethod(registered->typeId, computeName, Span<const VariantType>(intIntArg, 2));
        const Result<MethodID> resolvedFloat =
                db.ResolveMethod(registered->typeId, computeName, Span<const VariantType>(floatArg, 1));
        const Result<MethodID> resolvedBool =
                db.ResolveMethod(registered->typeId, computeName, Span<const VariantType>(boolArg, 1));
        NOVA_CHECK(context, resolvedInt.IsOk() && resolvedInt.Value() == intMethod->id);
        NOVA_CHECK(context, resolvedIntInt.IsOk() && resolvedIntInt.Value() == intMethod->id);
        NOVA_CHECK(context, resolvedFloat.IsOk() && resolvedFloat.Value() == floatMethod->id);
        NOVA_CHECK(context, resolvedBool.IsErr() && resolvedBool.Code() == ErrorCode::NotFound);
        NOVA_CHECK(context, db.ResolveMethod(registered->typeId, Name(db, "missing"), Span<const VariantType>(intArg, 1)).IsErr());
        NOVA_CHECK(context, db.ResolveMethod(999, computeName, Span<const VariantType>(intArg, 1)).IsErr());

        Ref03NegativeOverloads(context, db);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

NOVA_TEST_NOINLINE void Ref04NegativeEnumsAndParams(TestContext& context, ClassDB& db, size_t typesBefore) {
    {
        TypeInfo invalidDefault = MakeType(db, 4002, "InvalidEnumDefault");
        MethodInfo invalidDefaultMethod = MakeMethod(db, "m", VariantType::Nil);
        ParameterInfo badEnumParam = MakeParameter(db, "kind", VariantType::Int64);
        badEnumParam.enumTypeGuid = 101;
        badEnumParam.hasDefaultValue = true;
        badEnumParam.defaultValue = Variant::FromInt64(3);
        (void)AddParameter(invalidDefaultMethod, badEnumParam);
        (void)AddMethod(invalidDefault, std::move(invalidDefaultMethod));
        const Result<TypeID> invalidDefaultResult = db.RegisterType(invalidDefault);
        NOVA_CHECK(context, invalidDefaultResult.IsErr() &&
                               invalidDefaultResult.Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(context, db.FindByGuid(4002) == nullptr && db.TypeCount() == typesBefore);
    }
    {
        TypeInfo unknownEnum = MakeType(db, 4003, "UnknownEnumParam");
        MethodInfo unknownEnumMethod = MakeMethod(db, "m", VariantType::Nil);
        ParameterInfo unknownParam = MakeParameter(db, "kind", VariantType::Int64);
        unknownParam.enumTypeGuid = 999;
        (void)AddParameter(unknownEnumMethod, unknownParam);
        (void)AddMethod(unknownEnum, std::move(unknownEnumMethod));
        NOVA_CHECK(context, db.RegisterType(unknownEnum).IsErr() && db.FindByGuid(4003) == nullptr);
    }
    {
        TypeInfo nonIntEnum = MakeType(db, 4004, "NonIntEnum");
        MethodInfo nonIntMethod = MakeMethod(db, "m", VariantType::Nil);
        ParameterInfo nonIntParam = MakeParameter(db, "kind", VariantType::Float64);
        nonIntParam.enumTypeGuid = 101;
        (void)AddParameter(nonIntMethod, nonIntParam);
        (void)AddMethod(nonIntEnum, std::move(nonIntMethod));
        NOVA_CHECK(context, db.RegisterType(nonIntEnum).IsErr() && db.FindByGuid(4004) == nullptr);
    }
    {
        TypeInfo nonTrailing = MakeType(db, 4005, "NonTrailingDefault");
        MethodInfo nonTrailingMethod = MakeMethod(db, "m", VariantType::Nil);
        ParameterInfo firstDefault = MakeParameter(db, "a", VariantType::Int64);
        firstDefault.hasDefaultValue = true;
        firstDefault.defaultValue = Variant::FromInt64(1);
        (void)AddParameter(nonTrailingMethod, firstDefault);
        (void)AddParameter(nonTrailingMethod, MakeParameter(db, "b", VariantType::Int64));
        (void)AddMethod(nonTrailing, std::move(nonTrailingMethod));
        NOVA_CHECK(context, db.RegisterType(nonTrailing).IsErr() && db.FindByGuid(4005) == nullptr);
    }
    {
        TypeInfo defaultMismatch = MakeType(db, 4006, "DefaultTypeMismatch");
        MethodInfo mismatchMethod = MakeMethod(db, "m", VariantType::Nil);
        ParameterInfo mismatchParam = MakeParameter(db, "a", VariantType::Int64);
        mismatchParam.hasDefaultValue = true;
        mismatchParam.defaultValue = Variant::FromBool(true);
        (void)AddParameter(mismatchMethod, mismatchParam);
        (void)AddMethod(defaultMismatch, std::move(mismatchMethod));
        NOVA_CHECK(context, db.RegisterType(defaultMismatch).IsErr() && db.FindByGuid(4006) == nullptr);
        NOVA_CHECK(context, db.TypeCount() == typesBefore);
    }
}

NOVA_TEST_NOINLINE void Ref04DefaultsAndEnums(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        {
            EnumInfo kind = MakeEnum(db, 101, "EntityKind");
            (void)AddEnumValue(kind, db, "Player", 1);
            (void)AddEnumValue(kind, db, "Enemy", 2);
            (void)AddEnumValue(kind, db, "Boss", 4);
            NOVA_CHECK(context, db.RegisterEnum(kind).IsOk());
        }
        const EnumInfo* registeredEnum = db.FindEnumByGuid(101);
        NOVA_CHECK(context, registeredEnum != nullptr && db.FindEnumByName(StringView("EntityKind")) == registeredEnum);
        NOVA_CHECK(context, registeredEnum != nullptr && registeredEnum->values.Size() == 3);
        if (registeredEnum != nullptr && registeredEnum->values.Size() == 3) {
            NOVA_CHECK(context, registeredEnum->values.TryGet(0)->value == 1 &&
                                   registeredEnum->values.TryGet(1)->value == 2 &&
                                   registeredEnum->values.TryGet(2)->value == 4);
        }
        NOVA_CHECK(context, db.EnumCount() == 1 && db.FindEnumByName(StringView("Missing")) == nullptr);

        {
            EnumInfo zeroGuid = MakeEnum(db, 0, "ZeroGuid");
            NOVA_CHECK(context, db.RegisterEnum(zeroGuid).IsErr());
        }
        {
            EnumInfo noValues = MakeEnum(db, 102, "NoValues");
            NOVA_CHECK(context, db.RegisterEnum(noValues).IsErr());
        }
        {
            EnumInfo duplicateValueName = MakeEnum(db, 103, "DupName");
            (void)AddEnumValue(duplicateValueName, db, "A", 1);
            (void)AddEnumValue(duplicateValueName, db, "A", 2);
            NOVA_CHECK(context, db.RegisterEnum(duplicateValueName).IsErr());
        }
        {
            EnumInfo duplicateValueNumber = MakeEnum(db, 104, "DupNumber");
            (void)AddEnumValue(duplicateValueNumber, db, "A", 1);
            (void)AddEnumValue(duplicateValueNumber, db, "B", 1);
            NOVA_CHECK(context, db.RegisterEnum(duplicateValueNumber).IsErr());
        }
        {
            EnumInfo duplicateGuid = MakeEnum(db, 101, "OtherName");
            (void)AddEnumValue(duplicateGuid, db, "A", 1);
            NOVA_CHECK(context, db.RegisterEnum(duplicateGuid).IsErr());
        }
        {
            EnumInfo duplicateName = MakeEnum(db, 105, "EntityKind");
            (void)AddEnumValue(duplicateName, db, "A", 1);
            NOVA_CHECK(context, db.RegisterEnum(duplicateName).IsErr());
        }
        NOVA_CHECK(context, db.EnumCount() == 1);

        {
            TypeInfo spawner = MakeType(db, 4001, "Spawner");
            MethodInfo spawn = MakeMethod(db, "spawn", VariantType::Int64);
            ParameterInfo kindParam = MakeParameter(db, "kind", VariantType::Int64);
            kindParam.enumTypeGuid = 101;
            kindParam.hasDefaultValue = true;
            kindParam.defaultValue = Variant::FromInt64(1);
            (void)AddParameter(spawn, kindParam);
            ParameterInfo countParam = MakeParameter(db, "count", VariantType::Int64);
            countParam.hasDefaultValue = true;
            countParam.defaultValue = Variant::FromInt64(1);
            (void)AddParameter(spawn, countParam);
            (void)AddMethod(spawner, std::move(spawn));
            MethodInfo setKind = MakeMethod(db, "set_kind", VariantType::Int64);
            ParameterInfo setKindParam = MakeParameter(db, "kind", VariantType::Int64);
            setKindParam.enumTypeGuid = 101;
            (void)AddParameter(setKind, setKindParam);
            (void)AddMethod(spawner, std::move(setKind));
            NOVA_CHECK(context, db.RegisterType(spawner).IsOk());
        }
        const TypeInfo* spawnerType = db.FindByGuid(4001);
        NOVA_CHECK(context, spawnerType != nullptr && spawnerType->methods.Size() == 2);
        if (spawnerType != nullptr && spawnerType->methods.Size() == 2) {
            const MethodInfo* spawnMethod = spawnerType->methods.TryGet(0);
            NOVA_CHECK(context, spawnMethod->parameters.TryGet(0)->enumTypeGuid == 101);
            NOVA_CHECK(context, spawnMethod->parameters.TryGet(0)->hasDefaultValue &&
                                   spawnMethod->parameters.TryGet(0)->defaultValue.Type() == VariantType::Int64);
            int64_t defaultValue = 0;
            NOVA_CHECK(context,
                       spawnMethod->parameters.TryGet(0)->defaultValue.TryGetInt64(defaultValue) && defaultValue == 1);
        }
        Ref04NegativeEnumsAndParams(context, db, db.TypeCount());
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

NOVA_TEST_NOINLINE void Ref05FreezeCacheAndResetInvalidation(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        NOVA_CHECK(context, db.RegisterType(MakeSimpleType(db, 5001, "Alpha", 1, "x", VariantType::Int64,
                                                            Variant::FromInt64(0)))
                                    .IsOk());
        NOVA_CHECK(context, db.RegisterType(MakeSimpleType(db, 5002, "Beta", 2, "y", VariantType::Bool,
                                                            Variant::FromBool(false)))
                                    .IsOk());
        const TypeID oldAlphaId = db.FindByGuid(5001)->typeId;
        const Result<ClassDB::CachedType> cached = db.CacheType(oldAlphaId);
        NOVA_CHECK(context, cached.IsOk() && cached.Value().info == db.FindByGuid(5001));
        const uint64_t generationBeforeFreeze = db.Generation();
        NOVA_CHECK(context, db.Freeze().IsOk() && db.IsFrozen());
        NOVA_CHECK(context, db.Generation() == generationBeforeFreeze);
        NOVA_CHECK(context, db.Resolve(cached.Value()) == db.FindByGuid(5001));
        NOVA_CHECK(context, db.Freeze().IsOk());
        const size_t typesWhileFrozen = db.TypeCount();
        const Result<TypeID> blockedType =
                db.RegisterType(MakeSimpleType(db, 5003, "Gamma", 3, "z", VariantType::Int64, Variant::FromInt64(0)));
        NOVA_CHECK(context, blockedType.IsErr() && blockedType.Code() == ErrorCode::InvalidState);
        EnumInfo blockedEnum = MakeEnum(db, 501, "BlockedEnum");
        (void)AddEnumValue(blockedEnum, db, "A", 1);
        const Result<void> blockedEnumResult = db.RegisterEnum(blockedEnum);
        NOVA_CHECK(context, blockedEnumResult.IsErr() && blockedEnumResult.Code() == ErrorCode::InvalidState);
        NOVA_CHECK(context, db.TypeCount() == typesWhileFrozen && db.EnumCount() == 0);

        const uint64_t generationBeforeReset = db.Generation();
        db.Reset();
        NOVA_CHECK(context, !db.IsFrozen() && db.TypeCount() == 0 && db.EnumCount() == 0);
        NOVA_CHECK(context, db.Generation() > generationBeforeReset);
        NOVA_CHECK(context, db.FindByGuid(5001) == nullptr && db.FindById(oldAlphaId) == nullptr);
        NOVA_CHECK(context, db.Resolve(cached.Value()) == nullptr);
        const uint64_t generationAfterReset = db.Generation();
        NOVA_CHECK(context, db.CacheType(oldAlphaId).IsErr() && db.Generation() == generationAfterReset);

        NOVA_CHECK(context, db.RegisterType(MakeSimpleType(db, 5002, "Beta", 2, "y", VariantType::Bool,
                                                            Variant::FromBool(false)))
                                    .IsOk());
        NOVA_CHECK(context, db.RegisterType(MakeSimpleType(db, 5001, "Alpha", 1, "x", VariantType::Int64,
                                                            Variant::FromInt64(0)))
                                    .IsOk());
        const TypeInfo* newAlpha = db.FindByGuid(5001);
        const TypeInfo* newBeta = db.FindByGuid(5002);
        NOVA_CHECK(context, newAlpha != nullptr && newBeta != nullptr);
        if (newAlpha == nullptr || newBeta == nullptr) {
            return;
        }
        NOVA_CHECK(context, newBeta->typeId == 1 && newAlpha->typeId == 2);
        NOVA_CHECK(context, newAlpha->typeId != oldAlphaId);
        NOVA_CHECK(context, db.Resolve(cached.Value()) == nullptr);
        const Result<ClassDB::CachedType> newCache = db.CacheType(newAlpha->typeId);
        NOVA_CHECK(context, newCache.IsOk() && db.Resolve(newCache.Value()) == newAlpha);
        const uint64_t generationBeforeExtra = db.Generation();
        NOVA_CHECK(context, db.RegisterType(MakeSimpleType(db, 5003, "Gamma", 3, "z", VariantType::Int64,
                                                            Variant::FromInt64(0)))
                                    .IsOk());
        NOVA_CHECK(context, db.Generation() > generationBeforeExtra);
        NOVA_CHECK(context, db.Resolve(newCache.Value()) == nullptr);
        const TypeInfo* rebuiltAlpha = db.FindByGuid(5001);
        NOVA_CHECK(context, rebuiltAlpha != nullptr);
        if (rebuiltAlpha != nullptr) {
            const PropertyInfo* rebuiltField = db.FindProperty(rebuiltAlpha->typeId, 1);
            NOVA_CHECK(context, rebuiltField != nullptr);
            NOVA_CHECK(context, rebuiltField != nullptr && rebuiltField->name.View() == StringView("x"));
            NOVA_CHECK(context, db.FindByName(StringView("Alpha")) == rebuiltAlpha);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

NOVA_TEST_NOINLINE void Ref06HardeningGuards(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        EnumInfo baseEnum = MakeEnum(db, 701, "BaseEnum");
        (void)AddEnumValue(baseEnum, db, "One", 1);
        NOVA_CHECK(context, db.RegisterEnum(baseEnum).IsOk());
        NOVA_CHECK(context, db.RegisterType(MakeSimpleType(db, 7001, "BaseType", 1, "v", VariantType::Int64,
                                                           Variant::FromInt64(0)))
                                    .IsOk());
        const size_t typesBefore = db.TypeCount();
        const size_t enumsBefore = db.EnumCount();
        const uint64_t genBefore = db.Generation();

        // [R1] Ambiguous trailing-default overloads must be rejected at registration.
        {
            TypeInfo amb = MakeType(db, 7002, "AmbDefaultOverload");
            MethodInfo m1 = MakeMethod(db, "foo", VariantType::Int64);
            (void)AddParameter(m1, MakeParameter(db, "a", VariantType::Int64));
            ParameterInfo p1b = MakeParameter(db, "b", VariantType::Int64);
            p1b.hasDefaultValue = true;
            p1b.defaultValue = Variant::FromInt64(1);
            (void)AddParameter(m1, p1b);
            (void)AddMethod(amb, std::move(m1));

            MethodInfo m2 = MakeMethod(db, "foo", VariantType::Int64);
            (void)AddParameter(m2, MakeParameter(db, "a", VariantType::Int64));
            ParameterInfo p2b = MakeParameter(db, "b", VariantType::Float64);
            p2b.hasDefaultValue = true;
            p2b.defaultValue = Variant::FromFloat64(1.0);
            (void)AddParameter(m2, p2b);
            (void)AddMethod(amb, std::move(m2));

            const Result<TypeID> r = db.RegisterType(amb);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
            NOVA_CHECK(context, db.TypeCount() == typesBefore && db.Generation() == genBefore);
        }
        {
            TypeInfo ambZero = MakeType(db, 7003, "AmbZeroArgOverload");
            MethodInfo m1 = MakeMethod(db, "bar", VariantType::Nil);
            ParameterInfo p1 = MakeParameter(db, "a", VariantType::Int64);
            p1.hasDefaultValue = true;
            p1.defaultValue = Variant::FromInt64(1);
            (void)AddParameter(m1, p1);
            (void)AddMethod(ambZero, std::move(m1));

            MethodInfo m2 = MakeMethod(db, "bar", VariantType::Nil);
            ParameterInfo p2 = MakeParameter(db, "a", VariantType::Float64);
            p2.hasDefaultValue = true;
            p2.defaultValue = Variant::FromFloat64(1.0);
            (void)AddParameter(m2, p2);
            (void)AddMethod(ambZero, std::move(m2));

            const Result<TypeID> r = db.RegisterType(ambZero);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
        }
        // Distinct first required parameter with trailing defaults is NOT ambiguous.
        {
            TypeInfo okOverload = MakeType(db, 7004, "NonAmbDefaultOverload");
            MethodInfo m1 = MakeMethod(db, "baz", VariantType::Int64);
            (void)AddParameter(m1, MakeParameter(db, "a", VariantType::Int64));
            ParameterInfo p1b = MakeParameter(db, "b", VariantType::Float64);
            p1b.hasDefaultValue = true;
            p1b.defaultValue = Variant::FromFloat64(1.0);
            (void)AddParameter(m1, p1b);
            (void)AddMethod(okOverload, std::move(m1));

            MethodInfo m2 = MakeMethod(db, "baz", VariantType::Int64);
            (void)AddParameter(m2, MakeParameter(db, "a", VariantType::Float64));
            ParameterInfo p2b = MakeParameter(db, "b", VariantType::Float64);
            p2b.hasDefaultValue = true;
            p2b.defaultValue = Variant::FromFloat64(2.0);
            (void)AddParameter(m2, p2b);
            (void)AddMethod(okOverload, std::move(m2));

            const Result<TypeID> r = db.RegisterType(okOverload);
            NOVA_CHECK(context, r.IsOk());
            const VariantType iArg[1] = {VariantType::Int64};
            const VariantType fArg[1] = {VariantType::Float64};
            NOVA_CHECK(context, r.IsOk() && db.ResolveMethod(r.Value(), Name(db, "baz"), Span<const VariantType>(iArg, 1)).IsOk());
            NOVA_CHECK(context, r.IsOk() && db.ResolveMethod(r.Value(), Name(db, "baz"), Span<const VariantType>(fArg, 1)).IsOk());
        }

        // [R2] Duplicate parameter names in method and signal must be rejected.
        {
            TypeInfo dupMethodParam = MakeType(db, 7005, "DupMethodParam");
            MethodInfo m = MakeMethod(db, "fn", VariantType::Nil);
            (void)AddParameter(m, MakeParameter(db, "x", VariantType::Int64));
            (void)AddParameter(m, MakeParameter(db, "x", VariantType::Float64));
            (void)AddMethod(dupMethodParam, std::move(m));
            const Result<TypeID> r = db.RegisterType(dupMethodParam);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
        }
        {
            TypeInfo dupSigParam = MakeType(db, 7006, "DupSigParam");
            SignalInfo sig;
            sig.name = Name(db, "on_event");
            sig.payloadFields = Array<ParameterInfo>(db.Allocator());
            (void)sig.payloadFields.Reserve(2);
            (void)sig.payloadFields.TryPushBack(MakeParameter(db, "id", VariantType::Int64));
            (void)sig.payloadFields.TryPushBack(MakeParameter(db, "id", VariantType::Bool));
            (void)dupSigParam.signals.Reserve(1);
            (void)dupSigParam.signals.TryPushBack(std::move(sig));
            const Result<TypeID> r = db.RegisterType(dupSigParam);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
        }

        // [R3] Nil property, reserved Array/Dictionary property, unknown flag bits, schemaVersion==0,
        //      and Type/Enum GUID & name collisions must all be rejected.
        {
            TypeInfo nilProp = MakeSimpleType(db, 7007, "NilPropType", 1, "n", VariantType::Nil, Variant());
            const Result<TypeID> r = db.RegisterType(nilProp);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
        }
        {
            TypeInfo arrProp = MakeSimpleType(db, 7008, "ArrPropType", 1, "a", VariantType::Array, Variant());
            const Result<TypeID> r = db.RegisterType(arrProp);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::UnsupportedPlatform);
        }
        {
            TypeInfo dictProp = MakeSimpleType(db, 7009, "DictPropType", 1, "d", VariantType::Dictionary, Variant());
            const Result<TypeID> r = db.RegisterType(dictProp);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::UnsupportedPlatform);
        }
        {
            TypeInfo badFlag = MakeType(db, 7010, "UnknownFlagType");
            (void)AddProperty(badFlag, MakeProperty(db, 1, "f", VariantType::Int64,
                                                    static_cast<PropertyFlags>(1u << 30), Variant::FromInt64(0)));
            const Result<TypeID> r = db.RegisterType(badFlag);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
        }
        {
            TypeInfo zeroVer = MakeType(db, 7011, "ZeroSchemaVer");
            zeroVer.schemaVersion = 0;
            const Result<TypeID> r = db.RegisterType(zeroVer);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
        }
        {
            TypeInfo collideEnumGuid = MakeType(db, 701, "UniqueTypeName");
            const Result<TypeID> r = db.RegisterType(collideEnumGuid);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
        }
        {
            TypeInfo collideEnumName = MakeType(db, 7012, "BaseEnum");
            const Result<TypeID> r = db.RegisterType(collideEnumName);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
        }
        {
            EnumInfo collideTypeGuid = MakeEnum(db, 7001, "UniqueEnumName");
            (void)AddEnumValue(collideTypeGuid, db, "A", 1);
            const Result<void> r = db.RegisterEnum(collideTypeGuid);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
        }
        {
            EnumInfo collideTypeName = MakeEnum(db, 702, "BaseType");
            (void)AddEnumValue(collideTypeName, db, "A", 1);
            const Result<void> r = db.RegisterEnum(collideTypeName);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
        }

        // [R4] Non-finite default float/vec values must be rejected.
        {
            TypeInfo nanProp = MakeSimpleType(db, 7013, "NanPropType", 1, "f", VariantType::Float64,
                                              Variant::FromFloat64(std::numeric_limits<double>::quiet_NaN()));
            const Result<TypeID> r = db.RegisterType(nanProp);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
        }
        {
            TypeInfo infVec = MakeSimpleType(db, 7014, "InfVecType", 1, "v", VariantType::Vec2,
                                             Variant::FromVec2(Vec2(std::numeric_limits<float>::infinity(), 0.0f)));
            const Result<TypeID> r = db.RegisterType(infVec);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
        }
        {
            TypeInfo infParam = MakeType(db, 7015, "InfParamType");
            MethodInfo m = MakeMethod(db, "m", VariantType::Nil);
            ParameterInfo p = MakeParameter(db, "x", VariantType::Float64);
            p.hasDefaultValue = true;
            p.defaultValue = Variant::FromFloat64(-std::numeric_limits<double>::infinity());
            (void)AddParameter(m, p);
            (void)AddMethod(infParam, std::move(m));
            const Result<TypeID> r = db.RegisterType(infParam);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
        }

        // [R5] Tombstone field IDs: zero, duplicate, and active reuse must be rejected transactionally.
        {
            TypeInfo zeroTomb = MakeSimpleType(db, 7016, "ZeroTombType", 1, "v", VariantType::Int64,
                                               Variant::FromInt64(0));
            zeroTomb.tombstoneFieldIds = Array<uint64_t>(db.Allocator());
            (void)zeroTomb.tombstoneFieldIds.Reserve(1);
            (void)zeroTomb.tombstoneFieldIds.TryPushBack(0);
            const Result<TypeID> r = db.RegisterType(zeroTomb);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, db.FindByGuid(7016) == nullptr);
        }
        {
            TypeInfo dupTomb = MakeSimpleType(db, 7017, "DupTombType", 1, "v", VariantType::Int64,
                                              Variant::FromInt64(0));
            dupTomb.tombstoneFieldIds = Array<uint64_t>(db.Allocator());
            (void)dupTomb.tombstoneFieldIds.Reserve(2);
            (void)dupTomb.tombstoneFieldIds.TryPushBack(99);
            (void)dupTomb.tombstoneFieldIds.TryPushBack(99);
            const Result<TypeID> r = db.RegisterType(dupTomb);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
            NOVA_CHECK(context, db.FindByGuid(7017) == nullptr);
        }
        {
            TypeInfo reuseTomb = MakeSimpleType(db, 7018, "ReuseTombType", 42, "v", VariantType::Int64,
                                                Variant::FromInt64(0));
            reuseTomb.tombstoneFieldIds = Array<uint64_t>(db.Allocator());
            (void)reuseTomb.tombstoneFieldIds.Reserve(1);
            (void)reuseTomb.tombstoneFieldIds.TryPushBack(42);
            const Result<TypeID> r = db.RegisterType(reuseTomb);
            NOVA_CHECK(context, r.IsErr() && r.Code() == ErrorCode::AlreadyExists);
            NOVA_CHECK(context, db.FindByGuid(7018) == nullptr);
        }
        {
            TypeInfo validTomb = MakeSimpleType(db, 7019, "ValidTombType", 10, "v", VariantType::Int64,
                                                Variant::FromInt64(0));
            validTomb.tombstoneFieldIds = Array<uint64_t>(db.Allocator());
            (void)validTomb.tombstoneFieldIds.Reserve(2);
            (void)validTomb.tombstoneFieldIds.TryPushBack(99);
            (void)validTomb.tombstoneFieldIds.TryPushBack(55);
            const Result<TypeID> r = db.RegisterType(validTomb);
            NOVA_CHECK(context, r.IsOk());
            if (r.IsOk()) {
                NOVA_CHECK(context, db.IsTombstoneFieldId(r.Value(), 55));
                NOVA_CHECK(context, db.IsTombstoneFieldId(r.Value(), 99));
                NOVA_CHECK(context, !db.IsTombstoneFieldId(r.Value(), 10));
                NOVA_CHECK(context, !db.IsTombstoneFieldId(r.Value(), 0));
            }
        }

        NOVA_CHECK(context, db.EnumCount() == enumsBefore);
        NOVA_CHECK(context, db.TypeCount() == typesBefore + 2);

        // [R6] Deep-copy ownership: String & StringName defaults from temporary allocator / external intern table
        //      must survive after the temporary allocator and external table are destroyed, with zero leaks.
        {
            TypeID ownedId = kInvalidTypeId;
            {
                TestAllocator tempAlloc;
                StringInternTable tempNames(tempAlloc.Context());
                StringName extName;
                NOVA_CHECK(context, tempNames.TryIntern(StringView("ExternalTag"), extName));
                Variant extStr;
                NOVA_CHECK(context, extStr.TrySetString(tempAlloc.Context(), StringView("owned_default_str")));
                Variant extParamStr;
                NOVA_CHECK(context, extParamStr.TrySetString(tempAlloc.Context(), StringView("param_default_str")));

                TypeInfo t = MakeType(db, 7020, "OwnedDefaults");
                (void)AddProperty(t, MakeProperty(db, 1, "label", VariantType::String, PropertyFlags::Save, extStr));
                (void)AddProperty(t, MakeProperty(db, 2, "tag", VariantType::StringName, PropertyFlags::Export,
                                                  Variant::FromStringName(extName)));
                MethodInfo m = MakeMethod(db, "greet", VariantType::Nil);
                ParameterInfo p0 = MakeParameter(db, "msg", VariantType::String);
                p0.hasDefaultValue = true;
                p0.defaultValue = extParamStr;
                ParameterInfo p1 = MakeParameter(db, "tag", VariantType::StringName);
                p1.hasDefaultValue = true;
                p1.defaultValue = Variant::FromStringName(extName);
                (void)AddParameter(m, p0);
                (void)AddParameter(m, p1);
                (void)AddMethod(t, std::move(m));

                const Result<TypeID> r = db.RegisterType(t);
                NOVA_CHECK(context, r.IsOk());
                if (r.IsOk()) {
                    ownedId = r.Value();
                }
                // Release caller-held copies before tempAlloc & tempNames go out of scope.
                extStr.SetNil();
                extParamStr.SetNil();
                p0.defaultValue.SetNil();
                p1.defaultValue.SetNil();
                t = TypeInfo{};
                tempNames.Release();
                NOVA_CHECK(context, tempAlloc.ActiveBlocks() == 0 && tempAlloc.ActiveBytes() == 0);
            }
            const TypeInfo* owned = db.FindById(ownedId);
            NOVA_CHECK(context, owned != nullptr && owned->properties.Size() == 2 && owned->methods.Size() == 1);
            if (owned != nullptr && owned->properties.Size() == 2 && owned->methods.Size() == 1) {
                const PropertyInfo* pLabel = db.FindProperty(ownedId, 1);
                const PropertyInfo* pTag = db.FindProperty(ownedId, 2);
                NOVA_CHECK(context, pLabel != nullptr && pLabel->defaultValue.AsStringView() == StringView("owned_default_str") &&
                                        pLabel->defaultValue.StringUseCount() == 1);
                StringName storedTag;
                NOVA_CHECK(context, pTag != nullptr && pTag->defaultValue.TryGetStringName(storedTag) &&
                                        storedTag.View() == StringView("ExternalTag"));
                const MethodInfo* mGreet = owned->methods.TryGet(0);
                NOVA_CHECK(context, mGreet->parameters.TryGet(0)->defaultValue.AsStringView() == StringView("param_default_str"));
                StringName storedParamTag;
                NOVA_CHECK(context, mGreet->parameters.TryGet(1)->defaultValue.TryGetStringName(storedParamTag) &&
                                        storedParamTag.View() == StringView("ExternalTag"));
            }
            // Cross-instance CachedType must be rejected even if generation/id match.
            ClassDB otherDb(allocator.Context());
            NOVA_CHECK(context, otherDb.RegisterType(MakeSimpleType(otherDb, 7021, "Other", 1, "x", VariantType::Int64,
                                                                    Variant::FromInt64(0)))
                                        .IsOk());
            const Result<ClassDB::CachedType> otherCached = otherDb.CacheType(1);
            NOVA_CHECK(context, otherCached.IsOk() && otherDb.Resolve(otherCached.Value()) != nullptr);
            NOVA_CHECK(context, otherCached.IsOk() && db.Resolve(otherCached.Value()) == nullptr);

            // PropertyHint non-finite / inverted range / negative step and out-of-range byteOffset must be rejected.
            {
                TypeInfo badHint = MakeSimpleType(db, 7022, "BadHintNan", 1, "v", VariantType::Float64,
                                                  Variant::FromFloat64(0.0));
                badHint.properties.TryGet(0)->hint.minValue = std::numeric_limits<float>::quiet_NaN();
                NOVA_CHECK(context, db.RegisterType(badHint).IsErr());
            }
            {
                TypeInfo badRange = MakeSimpleType(db, 7023, "BadHintRange", 1, "v", VariantType::Float64,
                                                   Variant::FromFloat64(0.0));
                badRange.properties.TryGet(0)->hint.minValue = 10.0;
                badRange.properties.TryGet(0)->hint.maxValue = 5.0;
                NOVA_CHECK(context, db.RegisterType(badRange).IsErr());
            }
            {
                TypeInfo badStep = MakeSimpleType(db, 7024, "BadHintStep", 1, "v", VariantType::Float64,
                                                  Variant::FromFloat64(0.0));
                badStep.properties.TryGet(0)->hint.step = -1.0;
                NOVA_CHECK(context, db.RegisterType(badStep).IsErr());
            }
            {
                TypeInfo badOffset = MakeSimpleType(db, 7025, "BadByteOffset", 1, "v", VariantType::Int64,
                                                    Variant::FromInt64(0));
                badOffset.size = 16;
                badOffset.properties.TryGet(0)->byteOffset = 16;
                NOVA_CHECK(context, db.RegisterType(badOffset).IsErr());
                badOffset.properties.TryGet(0)->byteOffset = UINT32_MAX - 1u;
                NOVA_CHECK(context, db.RegisterType(badOffset).IsErr());
                badOffset.size = 0;
                badOffset.properties.TryGet(0)->byteOffset = 0;
                NOVA_CHECK(context, db.RegisterType(badOffset).IsErr());
                // UINT32_MAX is the documented default for fields without POD access.
                badOffset.properties.TryGet(0)->byteOffset = UINT32_MAX;
                NOVA_CHECK(context, db.RegisterType(badOffset).IsOk());
            }
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

NOVA_TEST_NOINLINE void Ref07Round8NameAndSealHardening(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB db(allocator.Context());
        constexpr size_t kMaxNameLen = kMaxReflectionNameLength;
        constexpr size_t kMaxTextLen = kMaxReflectionTextLength;

        // 1. InternName rejects empty/null, embedded NUL, invalid UTF-8, and oversized strings.
        {
            const uint64_t attemptsBefore = allocator.Attempts();
            NOVA_CHECK(context, db.InternName(StringView()).Code() == ErrorCode::InvalidArgument);
            NOVA_CHECK(context, db.InternName(StringView(nullptr, 8)).Code() == ErrorCode::InvalidArgument);
            const char embeddedNul[] = {'a', 'b', '\0', 'c'};
            NOVA_CHECK(context, db.InternName(StringView(embeddedNul, sizeof(embeddedNul))).Code() ==
                                        ErrorCode::InvalidEncoding);
            const char badUtf8[] = {'\xFF', '\xFE'};
            NOVA_CHECK(context, db.InternName(StringView(badUtf8, sizeof(badUtf8))).Code() ==
                                        ErrorCode::InvalidEncoding);
            char oversizedText[kMaxTextLen + 2];
            memset(oversizedText, 't', kMaxTextLen + 1);
            oversizedText[kMaxTextLen + 1] = '\0';
            NOVA_CHECK(context, db.InternName(StringView(oversizedText, kMaxTextLen + 1)).Code() ==
                                        ErrorCode::OutOfCapacity);
            NOVA_CHECK(context, allocator.Attempts() == attemptsBefore);
        }

        // 2. External-table malformed names (embedded NUL, control char, invalid UTF-8, oversized, stale)
        //    rejected across type/property/alias/hint/deprecation/method/param/signal/enum/default StringName.
        {
            TestAllocator extAlloc;
            StringInternTable extNames(extAlloc.Context());
            const char nulText[] = {'b', 'a', '\0', 'd'};
            const char ctrlText[] = "bad\nname";
            const char badUtf8[] = {'\xC0', '\xAF'};
            char exactName[kMaxNameLen + 1];
            memset(exactName, 'n', kMaxNameLen);
            exactName[kMaxNameLen] = '\0';
            char overName[kMaxNameLen + 2];
            memset(overName, 'o', kMaxNameLen + 1);
            overName[kMaxNameLen + 1] = '\0';
            char overText[kMaxTextLen + 2];
            memset(overText, 'd', kMaxTextLen + 1);
            overText[kMaxTextLen + 1] = '\0';

            StringName nulSn;
            StringName ctrlSn;
            StringName badUtf8Sn;
            StringName exactSn;
            StringName overNameSn;
            StringName overTextSn;
            NOVA_CHECK(context, extNames.TryIntern(StringView(nulText, sizeof(nulText)), nulSn));
            NOVA_CHECK(context, extNames.TryIntern(StringView(ctrlText), ctrlSn));
            NOVA_CHECK(context, extNames.TryIntern(StringView(badUtf8, sizeof(badUtf8)), badUtf8Sn));
            NOVA_CHECK(context, extNames.TryIntern(StringView(exactName, kMaxNameLen), exactSn));
            NOVA_CHECK(context, extNames.TryIntern(StringView(overName, kMaxNameLen + 1), overNameSn));
            NOVA_CHECK(context, extNames.TryIntern(StringView(overText, kMaxTextLen + 1), overTextSn));

            StringName staleSn;
            {
                StringInternTable doomed(extAlloc.Context());
                NOVA_CHECK(context, doomed.TryIntern(StringView("Gone"), staleSn));
            }
            NOVA_CHECK(context, staleSn.IsValid() && staleSn.View().Data() == nullptr);

            const size_t typesBefore = db.TypeCount();
            const size_t enumsBefore = db.EnumCount();
            const uint64_t genBefore = db.Generation();

            // Type names: embedded NUL, control char, invalid UTF-8, oversized, stale.
            {
                TypeInfo t = MakeType(db, 8101, "Placeholder");
                t.name = nulSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);
                t.name = ctrlSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);
                t.name = badUtf8Sn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);
                t.name = overNameSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::OutOfCapacity);
                t.name = staleSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidHandle);
            }

            // Property name, alias, optional hint/deprecationMessage, and default StringName validation.
            {
                TypeInfo t = MakeSimpleType(db, 8102, "PropBadNames", 1, "ok", VariantType::Int64,
                                            Variant::FromInt64(0));
                t.properties.TryGet(0)->name = nulSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);
                t.properties.TryGet(0)->name = overNameSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::OutOfCapacity);
                t.properties.TryGet(0)->name = staleSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidHandle);

                t.properties.TryGet(0)->name = Name(db, "ok");
                t.properties.TryGet(0)->hint.tooltip = staleSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidHandle);
                t.properties.TryGet(0)->hint.tooltip = nulSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);
                t.properties.TryGet(0)->hint.tooltip = overTextSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::OutOfCapacity);
                t.properties.TryGet(0)->hint.tooltip = StringName();

                t.properties.TryGet(0)->evolution.deprecationMessage = badUtf8Sn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);
                t.properties.TryGet(0)->evolution.deprecationMessage = StringName();

                t.properties.TryGet(0)->evolution.aliases[0] = nulSn;
                t.properties.TryGet(0)->evolution.aliasCount = 1;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);
                t.properties.TryGet(0)->evolution.aliases[0] = overNameSn;
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::OutOfCapacity);
                t.properties.TryGet(0)->evolution.aliasCount = 0;

                // Corrupted aliasCount > kMaxPropertyAliases must clamp safely in Aliases()/HasAlias().
                PropertyEvolutionInfo corruptEvol{};
                corruptEvol.aliasCount = 99u;
                NOVA_CHECK(context, corruptEvol.Aliases().Size() == kMaxPropertyAliases);
                NOVA_CHECK(context, !corruptEvol.HasAlias(StringView()));
                NOVA_CHECK(context, !corruptEvol.HasAlias(StringView("missing")));

                // TryAddAlias rejects stale, embedded NUL, control char, invalid UTF-8, and oversized names.
                PropertyEvolutionInfo aliasGuard{};
                NOVA_CHECK(context, !aliasGuard.TryAddAlias(staleSn));
                NOVA_CHECK(context, !aliasGuard.TryAddAlias(nulSn));
                NOVA_CHECK(context, !aliasGuard.TryAddAlias(ctrlSn));
                NOVA_CHECK(context, !aliasGuard.TryAddAlias(badUtf8Sn));
                NOVA_CHECK(context, !aliasGuard.TryAddAlias(overNameSn));
                NOVA_CHECK(context, aliasGuard.TryAddAlias(exactSn));
                NOVA_CHECK(context, !aliasGuard.TryAddAlias(exactSn)); // duplicate rejected
                NOVA_CHECK(context, aliasGuard.aliasCount == 1u);

                // Validation failure must NOT touch ClassDB allocator (0 allocations / no m_names pollution).
                {
                    TypeInfo noAllocFail = MakeSimpleType(db, 8109, "NoAllocFailType", 1, "v", VariantType::Int64,
                                                          Variant::FromInt64(0));
                    noAllocFail.properties.TryGet(0)->hint.tooltip = nulSn;
                    const uint64_t attemptsBefore = allocator.Attempts();
                    NOVA_CHECK(context, db.RegisterType(noAllocFail).Code() == ErrorCode::InvalidEncoding);
                    NOVA_CHECK(context, allocator.Attempts() == attemptsBefore);
                }
            }
            {
                TypeInfo t = MakeSimpleType(db, 8103, "DefaultSnBad", 1, "tag", VariantType::StringName,
                                            Variant::FromStringName(nulSn));
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);
                t.properties.TryGet(0)->defaultValue = Variant::FromStringName(badUtf8Sn);
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);
                t.properties.TryGet(0)->defaultValue = Variant::FromStringName(overTextSn);
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::OutOfCapacity);
            }

            // Method, parameter, signal, enum, and enum value malformed names.
            {
                TypeInfo t = MakeType(db, 8104, "BadMemberNames");
                MethodInfo m = MakeMethod(db, "ok_fn", VariantType::Nil);
                m.name = ctrlSn;
                (void)AddMethod(t, std::move(m));
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);

                t.methods.Clear();
                MethodInfo m2 = MakeMethod(db, "ok_fn", VariantType::Nil);
                ParameterInfo p = MakeParameter(db, "ok_p", VariantType::Int64);
                p.name = overNameSn;
                (void)AddParameter(m2, p);
                (void)AddMethod(t, std::move(m2));
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::OutOfCapacity);

                t.methods.Clear();
                SignalInfo sig;
                sig.name = nulSn;
                sig.payloadFields = Array<ParameterInfo>(db.Allocator());
                (void)t.signals.Reserve(1);
                (void)t.signals.TryPushBack(std::move(sig));
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::InvalidEncoding);

                // Duplicate signal name within type rejected transactionally.
                t.signals.Clear();
                SignalInfo s1;
                s1.name = Name(db, "dup_sig");
                s1.payloadFields = Array<ParameterInfo>(db.Allocator());
                SignalInfo s2;
                s2.name = Name(db, "dup_sig");
                s2.payloadFields = Array<ParameterInfo>(db.Allocator());
                (void)t.signals.Reserve(2);
                (void)t.signals.TryPushBack(std::move(s1));
                (void)t.signals.TryPushBack(std::move(s2));
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::AlreadyExists);

                // Cross-property alias 2-cycle rejected transactionally.
                t.signals.Clear();
                PropertyInfo cycA = MakeProperty(db, 1, "alpha", VariantType::Int64, PropertyFlags::Save,
                                                 Variant::FromInt64(0));
                PropertyInfo cycB = MakeProperty(db, 2, "beta", VariantType::Int64, PropertyFlags::Save,
                                                 Variant::FromInt64(0));
                NOVA_CHECK(context, cycA.evolution.TryAddAlias(Name(db, "beta")));
                NOVA_CHECK(context, cycB.evolution.TryAddAlias(Name(db, "alpha")));
                (void)AddProperty(t, cycA);
                (void)AddProperty(t, cycB);
                NOVA_CHECK(context, db.RegisterType(t).Code() == ErrorCode::AlreadyExists);
            }
            {
                EnumInfo e = MakeEnum(db, 811, "Placeholder");
                (void)AddEnumValue(e, db, "Valid", 1);
                e.name = nulSn;
                NOVA_CHECK(context, db.RegisterEnum(e).Code() == ErrorCode::InvalidEncoding);
                e.name = overNameSn;
                NOVA_CHECK(context, db.RegisterEnum(e).Code() == ErrorCode::OutOfCapacity);
                e.name = staleSn;
                NOVA_CHECK(context, db.RegisterEnum(e).Code() == ErrorCode::InvalidHandle);
                e.name = Name(db, "ValidEnumName");
                e.values.TryGet(0)->name = ctrlSn;
                NOVA_CHECK(context, db.RegisterEnum(e).Code() == ErrorCode::InvalidEncoding);
                e.values.TryGet(0)->name = overNameSn;
                NOVA_CHECK(context, db.RegisterEnum(e).Code() == ErrorCode::OutOfCapacity);
            }

            NOVA_CHECK(context, db.TypeCount() == typesBefore && db.EnumCount() == enumsBefore &&
                                        db.Generation() == genBefore);

            // Exact max identifier length (256 bytes) MUST succeed.
            {
                TypeInfo exactType = MakeType(db, 8105, "Placeholder");
                exactType.name = exactSn;
                (void)AddProperty(exactType, MakeProperty(db, 1, "p", VariantType::Int64, PropertyFlags::Save,
                                                          Variant::FromInt64(7)));
                exactType.properties.TryGet(0)->name = exactSn;
                NOVA_CHECK(context, db.RegisterType(exactType).IsOk());
                NOVA_CHECK(context, db.FindByName(StringView(exactName, kMaxNameLen)) != nullptr);
            }
            extNames.Release();
            NOVA_CHECK(context, extAlloc.ActiveBlocks() == 0);
        }

        // 3. Invalid enum / type-kind values and ResolveMethod hardening.
        {
            EnumInfo mode = MakeEnum(db, 812, "R8Mode");
            (void)AddEnumValue(mode, db, "Off", 10);
            (void)AddEnumValue(mode, db, "On", 20);
            NOVA_CHECK(context, db.RegisterEnum(mode).IsOk());

            const size_t typesBefore = db.TypeCount();
            const uint64_t genBefore = db.Generation();

            // Unrecognized VariantType (200) must return InvalidArgument, NOT UnsupportedPlatform.
            {
                TypeInfo badPropType = MakeSimpleType(db, 8110, "BadPropKind", 1, "x",
                                                      static_cast<VariantType>(200), Variant::FromInt64(0));
                NOVA_CHECK(context, db.RegisterType(badPropType).Code() == ErrorCode::InvalidArgument);
            }
            {
                TypeInfo badRetType = MakeType(db, 8111, "BadRetKind");
                MethodInfo m = MakeMethod(db, "f", static_cast<VariantType>(200));
                (void)AddMethod(badRetType, std::move(m));
                NOVA_CHECK(context, db.RegisterType(badRetType).Code() == ErrorCode::InvalidArgument);
            }
            {
                TypeInfo badParamType = MakeType(db, 8112, "BadParamKind");
                MethodInfo m = MakeMethod(db, "f", VariantType::Nil);
                (void)AddParameter(m, MakeParameter(db, "a", static_cast<VariantType>(kVariantTypeCount)));
                (void)AddMethod(badParamType, std::move(m));
                NOVA_CHECK(context, db.RegisterType(badParamType).Code() == ErrorCode::InvalidArgument);
            }
            // Void method with non-zero returnTypeGuid, and enum returnTypeGuid with non-Int64 returnType.
            {
                TypeInfo voidWithGuid = MakeType(db, 8113, "VoidWithRetGuid");
                MethodInfo m = MakeMethod(db, "f", VariantType::Nil);
                m.returnTypeGuid = 812;
                (void)AddMethod(voidWithGuid, std::move(m));
                NOVA_CHECK(context, db.RegisterType(voidWithGuid).Code() == ErrorCode::InvalidArgument);
            }
            {
                TypeInfo badEnumRet = MakeType(db, 8114, "BadEnumRet");
                MethodInfo m = MakeMethod(db, "f", VariantType::Float64);
                m.returnTypeGuid = 812;
                (void)AddMethod(badEnumRet, std::move(m));
                NOVA_CHECK(context, db.RegisterType(badEnumRet).Code() == ErrorCode::InvalidArgument);
            }
            // Property referencing registered enum via exactTypeGuid: must be Int64 with valid enum member default.
            {
                TypeInfo badEnumPropType = MakeSimpleType(db, 8115, "BadEnumPropType", 1, "m", VariantType::Float64,
                                                          Variant::FromFloat64(10.0));
                badEnumPropType.properties.TryGet(0)->exactTypeGuid = 812;
                NOVA_CHECK(context, db.RegisterType(badEnumPropType).Code() == ErrorCode::InvalidArgument);

                TypeInfo badEnumPropDefault = MakeSimpleType(db, 8116, "BadEnumPropDefault", 1, "m",
                                                             VariantType::Int64, Variant::FromInt64(99));
                badEnumPropDefault.properties.TryGet(0)->exactTypeGuid = 812;
                NOVA_CHECK(context, db.RegisterType(badEnumPropDefault).Code() == ErrorCode::InvalidArgument);
            }
            // Unknown CompatibilityPolicy rejected.
            {
                TypeInfo badPolicy = MakeType(db, 8117, "BadPolicy");
                badPolicy.compatibilityPolicy = static_cast<CompatibilityPolicy>(99);
                NOVA_CHECK(context, db.RegisterType(badPolicy).Code() == ErrorCode::InvalidArgument);
            }
            NOVA_CHECK(context, db.TypeCount() == typesBefore && db.Generation() == genBefore);

            // Valid enum property + method for ResolveMethod hardening.
            TypeInfo good = MakeSimpleType(db, 8118, "GoodR8Type", 1, "m", VariantType::Int64, Variant::FromInt64(10));
            good.properties.TryGet(0)->exactTypeGuid = 812;
            MethodInfo fn = MakeMethod(db, "ping", VariantType::Int64);
            (void)AddParameter(fn, MakeParameter(db, "a", VariantType::Int64));
            (void)AddMethod(good, std::move(fn));
            const Result<TypeID> goodId = db.RegisterType(good);
            NOVA_CHECK(context, goodId.IsOk());

            if (goodId.IsOk()) {
                const StringName pingName = Name(db, "ping");
                const VariantType badTag[1] = {static_cast<VariantType>(200)};
                const VariantType arrTag[1] = {VariantType::Array};
                NOVA_CHECK(context, db.ResolveMethod(goodId.Value(), pingName, Span<const VariantType>(badTag, 1))
                                            .Code() == ErrorCode::InvalidArgument);
                NOVA_CHECK(context, db.ResolveMethod(goodId.Value(), pingName, Span<const VariantType>(arrTag, 1))
                                            .Code() == ErrorCode::UnsupportedPlatform);
                VariantType tooManyArgs[17];
                for (size_t i = 0; i < 17; ++i) {
                    tooManyArgs[i] = VariantType::Int64;
                }
                NOVA_CHECK(context, db.ResolveMethod(goodId.Value(), pingName, Span<const VariantType>(tooManyArgs, 17))
                                            .Code() == ErrorCode::OutOfCapacity);

                StringName staleMethodName;
                {
                    StringInternTable tempTable(allocator.Context());
                    NOVA_CHECK(context, tempTable.TryIntern(StringView("ping"), staleMethodName));
                }
                const VariantType okArg[1] = {VariantType::Int64};
                NOVA_CHECK(context, db.ResolveMethod(goodId.Value(), staleMethodName, Span<const VariantType>(okArg, 1))
                                            .Code() == ErrorCode::InvalidHandle);
            }
        }

        // 4. Post-freeze (post-seal) mutation rejection including InternName(new) while preserving read-only InternName(existing).
        {
            allocator.FailAll();
            NOVA_CHECK(context, db.Freeze().IsOk() && db.IsFrozen());
            allocator.AllowAll();

            const uint64_t blocksWhileFrozen = allocator.ActiveBlocks();
            const uint64_t genWhileFrozen = db.Generation();

            const Result<StringName> existingLookup = db.InternName(StringView("GoodR8Type"));
            NOVA_CHECK(context, existingLookup.IsOk() && existingLookup.Value().View() == StringView("GoodR8Type"));

            const Result<StringName> blockedNewName = db.InternName(StringView("MustNotInternAfterFreeze"));
            NOVA_CHECK(context, blockedNewName.IsErr() && blockedNewName.Code() == ErrorCode::InvalidState);
            NOVA_CHECK(context, allocator.ActiveBlocks() == blocksWhileFrozen && db.Generation() == genWhileFrozen);
            NOVA_CHECK(context, db.FindByName(StringView("MustNotInternAfterFreeze")) == nullptr);
        }
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

NOVA_TEST_NOINLINE void Ref08OomRollbackAndDeterministicOrdering(TestContext& context) {
    TestAllocator allocator;
    {
        // 1. OOM rollback sweep for RegisterEnum & RegisterType with external names, string defaults, methods, signals.
        TestAllocator scratchAlloc;
        StringInternTable extNames(scratchAlloc.Context());
        auto extName = [&](const char* text) -> StringName {
            StringName out;
            NOVA_CHECK(context, extNames.TryIntern(StringView(text), out));
            return out;
        };

        // Helper allocator that fails on exact Nth allocation after FailOnNth().
        class StepFailAllocator final : public IAllocator {
        public:
            explicit StepFailAllocator(TestAllocator& inner) noexcept
                : m_inner(inner), m_instanceId(NextAllocatorInstanceId()) {}
            ~StepFailAllocator() override = default;
            [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
            [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }
            void FailOnNth(uint64_t nth) noexcept {
                m_count = 0;
                m_failOn = nth;
            }
            void AllowAll() noexcept {
                m_count = 0;
                m_failOn = 0;
            }
            [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
                ++m_count;
                if (m_failOn != 0 && m_count == m_failOn) {
                    return nullptr;
                }
                return m_inner.Allocate(sizeBytes, alignment);
            }
            [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
                return m_inner.Deallocate(ptr, sizeBytes, alignment);
            }

        private:
            TestAllocator& m_inner;
            uint64_t m_instanceId = 0;
            uint64_t m_count = 0;
            uint64_t m_failOn = 0;
        };

        // 1a. Exhaustive OOM rollback sweep on RegisterEnum (0 leaks, no partial enum, retry succeeds).
        {
            EnumInfo enumCand;
            enumCand.enumGuid = 9501;
            enumCand.name = extName("OomEnum");
            enumCand.values = Array<EnumValueInfo>(scratchAlloc.Context());
            (void)enumCand.values.Reserve(3);
            (void)enumCand.values.TryPushBack(EnumValueInfo{extName("E0"), 10});
            (void)enumCand.values.TryPushBack(EnumValueInfo{extName("E1"), 20});
            (void)enumCand.values.TryPushBack(EnumValueInfo{extName("E2"), 30});

            bool reachedSuccess = false;
            for (uint64_t step = 1; step <= 32; ++step) {
                TestAllocator inner;
                StepFailAllocator fault(inner);
                {
                    ClassDB db(fault.Context());
                    EnumInfo base = MakeEnum(db, 9500, "KeepEnum");
                    (void)AddEnumValue(base, db, "K", 1);
                    NOVA_CHECK(context, db.RegisterEnum(base).IsOk());

                    const size_t enumsBefore = db.EnumCount();
                    const uint64_t genBefore = db.Generation();
                    fault.FailOnNth(step);
                    const Result<void> res = db.RegisterEnum(enumCand);
                    fault.AllowAll();
                    if (res.IsErr()) {
                        NOVA_CHECK(context, res.Code() == ErrorCode::OutOfMemory);
                        NOVA_CHECK(context, db.EnumCount() == enumsBefore && db.Generation() == genBefore);
                        NOVA_CHECK(context, db.FindEnumByGuid(9501) == nullptr &&
                                                    db.FindEnumByName(StringView("OomEnum")) == nullptr);
                        NOVA_CHECK(context, db.FindEnumByGuid(9500) != nullptr);
                        // Retry with allocation restored MUST succeed cleanly.
                        NOVA_CHECK(context, db.RegisterEnum(enumCand).IsOk());
                        NOVA_CHECK(context, db.EnumCount() == enumsBefore + 1 && db.FindEnumByGuid(9501) != nullptr);
                    } else {
                        reachedSuccess = true;
                        NOVA_CHECK(context, db.EnumCount() == enumsBefore + 1 && db.FindEnumByGuid(9501) != nullptr);
                        break;
                    }
                }
                NOVA_CHECK(context, inner.ActiveBlocks() == 0 && inner.ActiveBytes() == 0);
            }
            NOVA_CHECK(context, reachedSuccess);
        }

        // 1b. Exhaustive OOM rollback sweep on RegisterType with external names, String/StringName defaults,
        //     aliases, methods, signals, and tombstones.
        {
            Variant strDef;
            NOVA_CHECK(context, strDef.TrySetString(scratchAlloc.Context(), StringView("oom_string_default")));
            TypeInfo typeCand;
            typeCand.typeGuid = 9601;
            typeCand.name = extName("OomRichType");
            typeCand.size = 64;
            typeCand.alignment = 8;
            typeCand.properties = Array<PropertyInfo>(scratchAlloc.Context());
            typeCand.methods = Array<MethodInfo>(scratchAlloc.Context());
            typeCand.signals = Array<SignalInfo>(scratchAlloc.Context());
            typeCand.tombstoneFieldIds = Array<uint64_t>(scratchAlloc.Context());

            PropertyInfo p0;
            p0.stableFieldId = 1;
            p0.name = extName("title");
            p0.variantType = VariantType::String;
            p0.flags = PropertyFlags::Save;
            p0.defaultValue = strDef;
            p0.hint.group = extName("GroupA");
            p0.hint.tooltip = extName("TooltipA");
            (void)p0.evolution.TryAddAlias(extName("legacy_title"));
            PropertyInfo p1;
            p1.stableFieldId = 2;
            p1.name = extName("tag");
            p1.variantType = VariantType::StringName;
            p1.flags = PropertyFlags::Export;
            p1.defaultValue = Variant::FromStringName(extName("TagVal"));
            (void)typeCand.properties.Reserve(2);
            (void)typeCand.properties.TryPushBack(p0);
            (void)typeCand.properties.TryPushBack(p1);

            MethodInfo m0;
            m0.name = extName("run");
            m0.returnType = VariantType::Int64;
            m0.parameters = Array<ParameterInfo>(scratchAlloc.Context());
            ParameterInfo mp0;
            mp0.name = extName("msg");
            mp0.variantType = VariantType::String;
            mp0.hasDefaultValue = true;
            mp0.defaultValue = strDef;
            (void)m0.parameters.Reserve(1);
            (void)m0.parameters.TryPushBack(mp0);
            (void)typeCand.methods.Reserve(1);
            (void)typeCand.methods.TryPushBack(std::move(m0));

            SignalInfo s0;
            s0.name = extName("on_run");
            s0.payloadFields = Array<ParameterInfo>(scratchAlloc.Context());
            ParameterInfo sp0;
            sp0.name = extName("code");
            sp0.variantType = VariantType::Int64;
            (void)s0.payloadFields.Reserve(1);
            (void)s0.payloadFields.TryPushBack(sp0);
            (void)typeCand.signals.Reserve(1);
            (void)typeCand.signals.TryPushBack(std::move(s0));

            (void)typeCand.tombstoneFieldIds.Reserve(2);
            (void)typeCand.tombstoneFieldIds.TryPushBack(90);
            (void)typeCand.tombstoneFieldIds.TryPushBack(91);

            bool reachedSuccess = false;
            for (uint64_t step = 1; step <= 64; ++step) {
                TestAllocator inner;
                StepFailAllocator fault(inner);
                {
                    ClassDB db(fault.Context());
                    NOVA_CHECK(context, db.RegisterType(MakeSimpleType(db, 9600, "KeepType", 1, "x",
                                                                       VariantType::Int64, Variant::FromInt64(0)))
                                                .IsOk());

                    const size_t typesBefore = db.TypeCount();
                    const uint64_t genBefore = db.Generation();
                    fault.FailOnNth(step);
                    const Result<TypeID> res = db.RegisterType(typeCand);
                    fault.AllowAll();
                    if (res.IsErr()) {
                        NOVA_CHECK(context, res.Code() == ErrorCode::OutOfMemory);
                        NOVA_CHECK(context, db.TypeCount() == typesBefore && db.Generation() == genBefore);
                        NOVA_CHECK(context, db.FindByGuid(9601) == nullptr &&
                                                    db.FindByName(StringView("OomRichType")) == nullptr &&
                                                    db.FindById(static_cast<TypeID>(typesBefore + 1)) == nullptr);
                        NOVA_CHECK(context, db.FindByGuid(9600) != nullptr);
                        // Retry with allocation restored MUST succeed cleanly.
                        const Result<TypeID> retry = db.RegisterType(typeCand);
                        NOVA_CHECK(context, retry.IsOk() && db.TypeCount() == typesBefore + 1 &&
                                                    db.FindByGuid(9601) != nullptr);
                    } else {
                        reachedSuccess = true;
                        NOVA_CHECK(context, db.TypeCount() == typesBefore + 1 && db.FindByGuid(9601) != nullptr);
                        break;
                    }
                }
                NOVA_CHECK(context, inner.ActiveBlocks() == 0 && inner.ActiveBytes() == 0);
            }
            NOVA_CHECK(context, reachedSuccess);
        }

        // 2. Deterministic iteration & lookup ordering across multiple FlatHashMap rehashes (>20 types & enums).
        {
            ClassDB db(allocator.Context());
            constexpr size_t kCount = 24;
            for (size_t i = 0; i < kCount; ++i) {
                char enumNameBuf[32];
                snprintf(enumNameBuf, sizeof(enumNameBuf), "DetEnum_%02u", static_cast<unsigned>(i));
                EnumInfo e = MakeEnum(db, 10000u + i, enumNameBuf);
                (void)AddEnumValue(e, db, "V0", static_cast<int64_t>(i));
                NOVA_CHECK(context, db.RegisterEnum(e).IsOk());

                char typeNameBuf[32];
                snprintf(typeNameBuf, sizeof(typeNameBuf), "DetType_%02u", static_cast<unsigned>(i));
                TypeInfo t = MakeSimpleType(db, 20000u + i, typeNameBuf, 100u + i, "field", VariantType::Int64,
                                            Variant::FromInt64(static_cast<int64_t>(i)));
                NOVA_CHECK(context, db.RegisterType(t).IsOk());
            }
            NOVA_CHECK(context, db.Freeze().IsOk());
            NOVA_CHECK(context, db.EnumCount() == kCount && db.TypeCount() == kCount);
            NOVA_CHECK(context, db.EnumAt(kCount) == nullptr && db.TypeAt(kCount) == nullptr);
            for (size_t i = 0; i < kCount; ++i) {
                const EnumInfo* e = db.EnumAt(i);
                const TypeInfo* t = db.TypeAt(i);
                NOVA_CHECK(context, e != nullptr && e->enumGuid == 10000u + i && db.FindEnumByGuid(e->enumGuid) == e &&
                                            db.FindEnumByName(e->name.View()) == e);
                NOVA_CHECK(context, t != nullptr && t->typeGuid == 20000u + i &&
                                            t->typeId == static_cast<TypeID>(i + 1) && db.FindById(t->typeId) == t &&
                                            db.FindByGuid(t->typeGuid) == t && db.FindByName(t->name) == t);
            }
        }
        extNames.Release();
        NOVA_CHECK(context, scratchAlloc.ActiveBlocks() == 0 && scratchAlloc.ActiveBytes() == 0);
    }
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0 && allocator.ActiveBytes() == 0);
}

} // namespace

void RunRegistryTests(TestContext& context) {
    RunCase(context, "REF-01 TypeGUID vs dense TypeID and duplicate rejection", Ref01StableGuidVsDenseId);
    RunCase(context, "REF-02 stable field table rollback and property flags", Ref02FieldDescriptorTableAndRollback);
    RunCase(context, "REF-03 method signatures, overloads and resolution", Ref03MethodSignatureAndOverloadAmbiguity);
    RunCase(context, "REF-04 defaults and enum validation", Ref04DefaultsAndEnums);
    RunCase(context, "REF-05 Freeze, cached generations and Reset rebuild", Ref05FreezeCacheAndResetInvalidation);
    RunCase(context, "REF-06 overload/duplicate-param/Nil-prop/non-finite/GUID collision guards", Ref06HardeningGuards);
    RunCase(context, "REF-07 name/UTF-8/NUL/length/enum/type-kind/freeze hardening", Ref07Round8NameAndSealHardening);
    RunCase(context, "REF-08 OOM rollback and deterministic lookup/iteration ordering",
            Ref08OomRollbackAndDeterministicOrdering);
}

} // namespace nova::test
