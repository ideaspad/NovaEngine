#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <utility>

#include "test_harness.hpp"

namespace nova::test {

namespace {

ParameterInfo SchemaParameter(ClassDB& db, const char* name, VariantType type) {
    ParameterInfo parameter;
    parameter.name = Name(db, name);
    parameter.variantType = type;
    return parameter;
}

bool AddSchemaParameter(MethodInfo& method, const ParameterInfo& parameter) {
    return method.parameters.Reserve(method.parameters.Size() + 1) && method.parameters.TryPushBack(parameter);
}

MethodInfo SchemaMethod(ClassDB& db, const char* name, VariantType returnType) {
    MethodInfo method;
    method.name = Name(db, name);
    method.returnType = returnType;
    method.parameters = Array<ParameterInfo>(db.Allocator());
    return method;
}

bool AddSchemaMethod(TypeInfo& info, MethodInfo&& method) {
    return info.methods.Reserve(info.methods.Size() + 1) && info.methods.TryPushBack(std::move(method));
}

PropertyInfo SchemaProperty(ClassDB& db, uint64_t stableFieldId, const char* name, VariantType type,
                            PropertyFlags flags, const Variant& defaultValue) {
    PropertyInfo property;
    property.stableFieldId = stableFieldId;
    property.name = Name(db, name);
    property.variantType = type;
    property.flags = flags;
    property.defaultValue = defaultValue;
    return property;
}

bool AddSchemaProperty(TypeInfo& info, const PropertyInfo& property) {
    return info.properties.Reserve(info.properties.Size() + 1) && info.properties.TryPushBack(property);
}

bool RegisterSampleEnum(ClassDB& db) {
    EnumInfo kind;
    kind.enumGuid = 101;
    kind.name = Name(db, "EntityKind");
    kind.values = Array<EnumValueInfo>(db.Allocator());
    const char* names[3] = {"Boss", "Player", "Enemy"};
    const int64_t numbers[3] = {4, 1, 2};
    for (int i = 0; i < 3; ++i) {
        EnumValueInfo value;
        value.name = Name(db, names[i]);
        value.value = numbers[i];
        if (!kind.values.Reserve(kind.values.Size() + 1) || !kind.values.TryPushBack(value)) {
            return false;
        }
    }
    return db.RegisterEnum(kind).IsOk();
}

bool BuildSampleSchemaDB(ClassDB& db, bool enemyFirst) {
    if (!RegisterSampleEnum(db)) {
        return false;
    }
    const StringName playerName = Name(db, "Player");
    TypeInfo player;
    player.typeGuid = 2001;
    player.name = Name(db, "Player");
    player.schemaVersion = 1;
    player.size = 64;
    player.alignment = 8;
    player.isTriviallyRelocatable = true;
    player.properties = Array<PropertyInfo>(db.Allocator());
    player.methods = Array<MethodInfo>(db.Allocator());
    player.signals = Array<SignalInfo>(db.Allocator());
    (void)AddSchemaProperty(player, SchemaProperty(db, 10, "position", VariantType::Vec2,
                                                   PropertyFlags::Save | PropertyFlags::Writable,
                                                   Variant::FromVec2(Vec2(1.5f, 2.5f))));
    (void)AddSchemaProperty(player, SchemaProperty(db, 7, "score", VariantType::Int64,
                                                   PropertyFlags::Readable | PropertyFlags::Writable |
                                                           PropertyFlags::Observe | PropertyFlags::Save,
                                                   Variant::FromInt64(0)));
    (void)AddSchemaProperty(player, SchemaProperty(db, 9, "active", VariantType::Bool,
                                                   PropertyFlags::Export | PropertyFlags::Observe,
                                                   Variant::FromBool(true)));
    (void)AddSchemaProperty(player, SchemaProperty(db, 8, "health", VariantType::Float64,
                                                   PropertyFlags::Export | PropertyFlags::Save,
                                                   Variant::FromFloat64(100.0)));

    MethodInfo addScore = SchemaMethod(db, "add_score", VariantType::Int64);
    (void)AddSchemaParameter(addScore, SchemaParameter(db, "delta", VariantType::Int64));
    ParameterInfo bonus = SchemaParameter(db, "bonus", VariantType::Int64);
    bonus.hasDefaultValue = true;
    bonus.defaultValue = Variant::FromInt64(5);
    (void)AddSchemaParameter(addScore, bonus);
    ParameterInfo cap = SchemaParameter(db, "cap", VariantType::Int64);
    cap.hasDefaultValue = true;
    cap.defaultValue = Variant::FromInt64(100);
    (void)AddSchemaParameter(addScore, cap);
    addScore.hasSideEffects = true;
    (void)AddSchemaMethod(player, std::move(addScore));

    MethodInfo setKind = SchemaMethod(db, "set_kind", VariantType::Int64);
    ParameterInfo kindParam = SchemaParameter(db, "kind", VariantType::Int64);
    kindParam.enumTypeGuid = 101;
    (void)AddSchemaParameter(setKind, kindParam);
    setKind.hasSideEffects = true;
    (void)AddSchemaMethod(player, std::move(setKind));

    MethodInfo isAlive = SchemaMethod(db, "is_alive", VariantType::Bool);
    isAlive.hasSideEffects = false;
    (void)AddSchemaMethod(player, std::move(isAlive));

    SignalInfo signal;
    signal.name = Name(db, "score_changed");
    signal.payloadFields = Array<ParameterInfo>(db.Allocator());
    (void)signal.payloadFields.Reserve(1);
    (void)signal.payloadFields.TryPushBack(SchemaParameter(db, "new_score", VariantType::Int64));
    (void)player.signals.Reserve(1);
    (void)player.signals.TryPushBack(std::move(signal));

    TypeInfo enemy;
    enemy.typeGuid = 2002;
    enemy.name = Name(db, "Enemy");
    enemy.schemaVersion = 1;
    enemy.size = 32;
    enemy.alignment = 8;
    enemy.isTriviallyRelocatable = false;
    enemy.properties = Array<PropertyInfo>(db.Allocator());
    enemy.methods = Array<MethodInfo>(db.Allocator());
    enemy.signals = Array<SignalInfo>(db.Allocator());
    const StringName targetName = playerName;
    (void)AddSchemaProperty(enemy, SchemaProperty(db, 1, "target_name", VariantType::StringName,
                                                  PropertyFlags::Export, Variant::FromStringName(targetName)));
    (void)AddSchemaProperty(enemy, SchemaProperty(db, 2, "kind", VariantType::Int64, PropertyFlags::Save,
                                                  Variant::FromInt64(1)));
    MethodInfo rename = SchemaMethod(db, "rename", VariantType::Nil);
    (void)AddSchemaParameter(rename, SchemaParameter(db, "label", VariantType::String));
    rename.hasSideEffects = true;
    (void)AddSchemaMethod(enemy, std::move(rename));

    if (enemyFirst) {
        if (db.RegisterType(enemy).IsErr()) {
            return false;
        }
        return db.RegisterType(player).IsOk();
    }
    if (db.RegisterType(player).IsErr()) {
        return false;
    }
    return db.RegisterType(enemy).IsOk();
}

size_t FindOffset(StringView haystack, const char* needle) {
    const size_t needleLength = strlen(needle);
    if (needleLength > haystack.Size()) {
        return static_cast<size_t>(-1);
    }
    for (size_t i = 0; i + needleLength <= haystack.Size(); ++i) {
        if (needleLength == 0 || memcmp(haystack.Data() + i, needle, needleLength) == 0) {
            return i;
        }
    }
    return static_cast<size_t>(-1);
}

bool Contains(StringView haystack, const char* needle) {
    return FindOffset(haystack, needle) != static_cast<size_t>(-1);
}

void Gen01SchemaExportDeterminism(TestContext& context) {
    TestAllocator allocator;
    {
        ClassDB first(allocator.Context());
        NOVA_CHECK(context, BuildSampleSchemaDB(first, false));
        NOVA_CHECK(context, first.Freeze().IsOk());
        const Result<String> firstExport = first.ExportApiSchemaJson();
        const Result<String> secondExport = first.ExportApiSchemaJson();
        NOVA_CHECK(context, firstExport.IsOk() && secondExport.IsOk());
        if (firstExport.IsErr() || secondExport.IsErr()) {
            return;
        }
        const StringView schema = firstExport.Value().View();
        NOVA_CHECK(context, schema == secondExport.Value().View());
        NOVA_CHECK(context, Fnv1a64(schema) == Fnv1a64(secondExport.Value().View()));
        NOVA_CHECK(context, schema.CheckUtf8().IsValid());
        NOVA_CHECK(context, schema.Size() > 200);
        NOVA_CHECK(context, Contains(schema, "\"schemaVersion\": 1"));
        NOVA_CHECK(context, Contains(schema, "\"major\": 1"));
        NOVA_CHECK(context, Contains(schema, "\"minor\": 0"));
        NOVA_CHECK(context, !Contains(schema, "\"guid\": \"199\""));
        NOVA_CHECK(context, Contains(schema, "\"guid\": \"101\""));
        NOVA_CHECK(context, Contains(schema, "\"name\": \"EntityKind\""));
        NOVA_CHECK(context, Contains(schema, "\"guid\": \"2001\""));
        NOVA_CHECK(context, Contains(schema, "\"name\": \"Player\""));
        NOVA_CHECK(context, Contains(schema, "\"guid\": \"2002\""));
        NOVA_CHECK(context, Contains(schema, "\"name\": \"Enemy\""));
        NOVA_CHECK(context, Contains(schema, "\"stableFieldId\": \"7\""));
        NOVA_CHECK(context, Contains(schema, "\"stableFieldId\": \"10\""));
        NOVA_CHECK(context, Contains(schema, "\"name\": \"add_score\""));
        NOVA_CHECK(context, Contains(schema, "\"name\": \"is_alive\""));
        NOVA_CHECK(context, Contains(schema, "\"name\": \"set_kind\""));
        NOVA_CHECK(context, Contains(schema, "\"enumTypeGuid\": \"101\""));
        NOVA_CHECK(context, Contains(schema, "\"hasDefault\": true"));
        NOVA_CHECK(context, Contains(schema, "\"value\": \"5\""));
        NOVA_CHECK(context, Contains(schema, "\"flags\": [\"Readable\", \"Writable\", \"Observe\", \"Save\"]"));
        NOVA_CHECK(context, Contains(schema, "\"name\": \"score_changed\""));
        NOVA_CHECK(context, Contains(schema, "\"target_name\""));
        NOVA_CHECK(context, Contains(schema, "\"returnType\": \"Nil\""));
        for (const char* forbidden : {"\"typeId\"", "\"propertyId\"", "\"methodId\"", "\"signalId\"",
                                      "\"byteOffset\"", "\"sourcePath\"", "\"generatedAt\"", "\"timestamp\"",
                                      "C:", "TASK-", "devbox"}) {
            NOVA_CHECK(context, !Contains(schema, forbidden));
        }
        NOVA_CHECK(context, FindOffset(schema, "\"stableFieldId\": \"7\"") <
                                   FindOffset(schema, "\"stableFieldId\": \"8\""));
        NOVA_CHECK(context, FindOffset(schema, "\"stableFieldId\": \"8\"") <
                                   FindOffset(schema, "\"stableFieldId\": \"9\""));
        NOVA_CHECK(context, FindOffset(schema, "\"stableFieldId\": \"9\"") <
                                   FindOffset(schema, "\"stableFieldId\": \"10\""));
        NOVA_CHECK(context, FindOffset(schema, "\"name\": \"add_score\"") <
                                   FindOffset(schema, "\"name\": \"is_alive\""));
        NOVA_CHECK(context, FindOffset(schema, "\"name\": \"is_alive\"") <
                                   FindOffset(schema, "\"name\": \"set_kind\""));
        NOVA_CHECK(context, FindOffset(schema, "\"guid\": \"2001\"") <
                                   FindOffset(schema, "\"guid\": \"2002\""));
        const uint64_t digest = Fnv1a64(schema);

        ClassDB second(allocator.Context());
        NOVA_CHECK(context, BuildSampleSchemaDB(second, true));
        NOVA_CHECK(context, second.Freeze().IsOk());
        const Result<String> reverseExport = second.ExportApiSchemaJson();
        NOVA_CHECK(context, reverseExport.IsOk());
        if (reverseExport.IsOk()) {
            NOVA_CHECK(context, reverseExport.Value().View() == schema);
            NOVA_CHECK(context, Fnv1a64(reverseExport.Value().View()) == digest);
        }
        NOVA_CHECK(context, first.FindByGuid(2001) != nullptr && second.FindByGuid(2001) != nullptr);
        if (first.FindByGuid(2001) != nullptr && second.FindByGuid(2001) != nullptr) {
            NOVA_CHECK(context, first.FindByGuid(2001)->typeId == 1);
            NOVA_CHECK(context, second.FindByGuid(2001)->typeId == 2);
        }

        ClassDB enumOnly(allocator.Context());
        NOVA_CHECK(context, RegisterSampleEnum(enumOnly));
        NOVA_CHECK(context, enumOnly.Freeze().IsOk());
        const Result<String> enumOnlyExport = enumOnly.ExportApiSchemaJson();
        NOVA_CHECK(context, enumOnlyExport.IsOk());
        if (enumOnlyExport.IsOk()) {
            NOVA_CHECK(context, enumOnlyExport.Value().View() != schema);
            NOVA_CHECK(context, Fnv1a64(enumOnlyExport.Value().View()) != digest);
        }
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

NOVA_TEST_NOINLINE void Gen02Part1AbiAndDeterminism(TestContext& context, TestAllocator& allocator) {
    // 1. Reflection ABI version gate.
    NOVA_CHECK(context, ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor, kReflectionAbiMinor).IsOk());
    const Result<void> badSchemaVer = ValidateReflectionAbi(kApiSchemaVersion + 1, kReflectionAbiMajor, 0);
    NOVA_CHECK(context, badSchemaVer.IsErr() && badSchemaVer.Code() == ErrorCode::VersionMismatch);
    const Result<void> zeroSchemaVer = ValidateReflectionAbi(0, kReflectionAbiMajor, 0);
    NOVA_CHECK(context, zeroSchemaVer.IsErr() && zeroSchemaVer.Code() == ErrorCode::VersionMismatch);
    const Result<void> badMajor = ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor + 1, 0);
    NOVA_CHECK(context, badMajor.IsErr() && badMajor.Code() == ErrorCode::VersionMismatch);
    const Result<void> newerMinor =
            ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor, kReflectionAbiMinor + 1);
    NOVA_CHECK(context, newerMinor.IsErr() && newerMinor.Code() == ErrorCode::VersionMismatch);

    // 2. Deterministic schema signature hash parity across registration order + negative-zero normalization.
    {
        ClassDB baseDb(allocator.Context());
        NOVA_CHECK(context, BuildSampleSchemaDB(baseDb, false));
        ClassDB reverseDb(allocator.Context());
        NOVA_CHECK(context, BuildSampleSchemaDB(reverseDb, true));
        const Result<uint64_t> baseHash = baseDb.ComputeSchemaHash();
        const Result<uint64_t> reverseHash = reverseDb.ComputeSchemaHash();
        NOVA_CHECK(context, baseHash.IsOk() && reverseHash.IsOk() && baseHash.Value() == reverseHash.Value());
        NOVA_CHECK(context, reverseDb.CheckCompatibilityWith(baseDb).IsOk());
    }
    {
        ClassDB negZeroDb(allocator.Context());
        TypeInfo nz;
        nz.typeGuid = 9001;
        nz.name = Name(negZeroDb, "NegZero");
        nz.schemaVersion = 1;
        nz.properties = Array<PropertyInfo>(negZeroDb.Allocator());
        nz.methods = Array<MethodInfo>(negZeroDb.Allocator());
        nz.signals = Array<SignalInfo>(negZeroDb.Allocator());
        (void)AddSchemaProperty(nz, SchemaProperty(negZeroDb, 1, "z", VariantType::Float64, PropertyFlags::Save,
                                                   Variant::FromFloat64(-0.0)));
        NOVA_CHECK(context, negZeroDb.RegisterType(nz).IsOk());
        const Result<String> nzJson = negZeroDb.ExportApiSchemaJson();
        NOVA_CHECK(context, nzJson.IsOk() && !Contains(nzJson.Value().View(), "-0") &&
                                    Contains(nzJson.Value().View(), "\"value\": 0"));
    }
}

bool BuildUnitBaseline(ClassDB& db) {
    EnumInfo e;
    e.enumGuid = 301;
    e.name = Name(db, "Mode");
    e.values = Array<EnumValueInfo>(db.Allocator());
    (void)e.values.Reserve(2);
    (void)e.values.TryPushBack(EnumValueInfo{Name(db, "Idle"), 0});
    (void)e.values.TryPushBack(EnumValueInfo{Name(db, "Run"), 1});
    if (db.RegisterEnum(e).IsErr()) {
        return false;
    }
    TypeInfo t;
    t.typeGuid = 3001;
    t.name = Name(db, "Unit");
    t.schemaVersion = 2;
    t.size = 32;
    t.alignment = 8;
    t.properties = Array<PropertyInfo>(db.Allocator());
    t.methods = Array<MethodInfo>(db.Allocator());
    t.signals = Array<SignalInfo>(db.Allocator());
    (void)AddSchemaProperty(t, SchemaProperty(db, 10, "hp", VariantType::Int64, PropertyFlags::Save,
                                              Variant::FromInt64(100)));
    MethodInfo step = SchemaMethod(db, "step", VariantType::Int64);
    (void)AddSchemaParameter(step, SchemaParameter(db, "dt", VariantType::Int64));
    (void)AddSchemaMethod(t, std::move(step));
    SignalInfo sig;
    sig.name = Name(db, "died");
    sig.payloadFields = Array<ParameterInfo>(db.Allocator());
    (void)sig.payloadFields.Reserve(1);
    (void)sig.payloadFields.TryPushBack(SchemaParameter(db, "reason", VariantType::Int64));
    (void)t.signals.Reserve(1);
    (void)t.signals.TryPushBack(std::move(sig));
    return db.RegisterType(t).IsOk();
}

NOVA_TEST_NOINLINE void Gen02Part2AdditiveEvolution(TestContext& context, TestAllocator& allocator, const ClassDB& v1) {
    ClassDB v2(allocator.Context());
    EnumInfo e;
    e.enumGuid = 301;
    e.name = Name(v2, "Mode");
    e.values = Array<EnumValueInfo>(v2.Allocator());
    (void)e.values.Reserve(3);
    (void)e.values.TryPushBack(EnumValueInfo{Name(v2, "Idle"), 0});
    (void)e.values.TryPushBack(EnumValueInfo{Name(v2, "Run"), 1});
    (void)e.values.TryPushBack(EnumValueInfo{Name(v2, "Dash"), 2}); // additive enum value
    NOVA_CHECK(context, v2.RegisterEnum(e).IsOk());

    TypeInfo t;
    t.typeGuid = 3001;
    t.name = Name(v2, "Unit");
    t.schemaVersion = 3; // forward version bump
    t.size = 48;
    t.alignment = 8;
    t.properties = Array<PropertyInfo>(v2.Allocator());
    t.methods = Array<MethodInfo>(v2.Allocator());
    t.signals = Array<SignalInfo>(v2.Allocator());
    (void)AddSchemaProperty(t, SchemaProperty(v2, 10, "health_points", VariantType::Int64,
                                              PropertyFlags::Save | PropertyFlags::Observe,
                                              Variant::FromInt64(100)));
    (void)AddSchemaProperty(t, SchemaProperty(v2, 11, "armor", VariantType::Int64, PropertyFlags::Save,
                                              Variant::FromInt64(0)));
    MethodInfo step = SchemaMethod(v2, "step", VariantType::Int64);
    (void)AddSchemaParameter(step, SchemaParameter(v2, "dt", VariantType::Int64));
    ParameterInfo scale = SchemaParameter(v2, "scale", VariantType::Float64);
    scale.hasDefaultValue = true;
    scale.defaultValue = Variant::FromFloat64(1.0);
    (void)AddSchemaParameter(step, scale); // additive trailing default param
    (void)AddSchemaMethod(t, std::move(step));
    SignalInfo sig;
    sig.name = Name(v2, "died");
    sig.payloadFields = Array<ParameterInfo>(v2.Allocator());
    (void)sig.payloadFields.Reserve(2);
    (void)sig.payloadFields.TryPushBack(SchemaParameter(v2, "reason", VariantType::Int64));
    (void)sig.payloadFields.TryPushBack(SchemaParameter(v2, "killer", VariantType::Int64));
    (void)t.signals.Reserve(1);
    (void)t.signals.TryPushBack(std::move(sig));
    NOVA_CHECK(context, v2.RegisterType(t).IsOk());

    NOVA_CHECK(context, v2.CheckCompatibilityWith(v1).IsOk());
    const Result<uint64_t> h1 = v1.ComputeSchemaHash();
    const Result<uint64_t> h2 = v2.ComputeSchemaHash();
    NOVA_CHECK(context, h1.IsOk() && h2.IsOk() && h1.Value() != h2.Value());
}

NOVA_TEST_NOINLINE void Gen02Part3BreakingRegressions(TestContext& context, TestAllocator& allocator,
                                                      const ClassDB& v1) {
    // 4a. schemaVersion downgrade (2 -> 1).
    {
        ClassDB downgraded(allocator.Context());
        EnumInfo e;
        e.enumGuid = 301;
        e.name = Name(downgraded, "Mode");
        e.values = Array<EnumValueInfo>(downgraded.Allocator());
        (void)e.values.Reserve(2);
        (void)e.values.TryPushBack(EnumValueInfo{Name(downgraded, "Idle"), 0});
        (void)e.values.TryPushBack(EnumValueInfo{Name(downgraded, "Run"), 1});
        NOVA_CHECK(context, downgraded.RegisterEnum(e).IsOk());
        TypeInfo t;
        t.typeGuid = 3001;
        t.name = Name(downgraded, "Unit");
        t.schemaVersion = 1; // downgrade from 2 -> 1
        t.properties = Array<PropertyInfo>(downgraded.Allocator());
        t.methods = Array<MethodInfo>(downgraded.Allocator());
        t.signals = Array<SignalInfo>(downgraded.Allocator());
        (void)AddSchemaProperty(t, SchemaProperty(downgraded, 10, "hp", VariantType::Int64, PropertyFlags::Save,
                                                  Variant::FromInt64(100)));
        MethodInfo step = SchemaMethod(downgraded, "step", VariantType::Int64);
        (void)AddSchemaParameter(step, SchemaParameter(downgraded, "dt", VariantType::Int64));
        (void)AddSchemaMethod(t, std::move(step));
        SignalInfo sig;
        sig.name = Name(downgraded, "died");
        sig.payloadFields = Array<ParameterInfo>(downgraded.Allocator());
        (void)sig.payloadFields.Reserve(1);
        (void)sig.payloadFields.TryPushBack(SchemaParameter(downgraded, "reason", VariantType::Int64));
        (void)t.signals.Reserve(1);
        (void)t.signals.TryPushBack(std::move(sig));
        NOVA_CHECK(context, downgraded.RegisterType(t).IsOk());
        const Result<void> compat = downgraded.CheckCompatibilityWith(v1);
        NOVA_CHECK(context, compat.IsErr() && compat.Code() == ErrorCode::VersionMismatch);
    }
    // 4b. Property type change for existing stableFieldId=10 (Int64 -> Float64).
    {
        ClassDB brokenType(allocator.Context());
        EnumInfo e;
        e.enumGuid = 301;
        e.name = Name(brokenType, "Mode");
        e.values = Array<EnumValueInfo>(brokenType.Allocator());
        (void)e.values.Reserve(2);
        (void)e.values.TryPushBack(EnumValueInfo{Name(brokenType, "Idle"), 0});
        (void)e.values.TryPushBack(EnumValueInfo{Name(brokenType, "Run"), 1});
        NOVA_CHECK(context, brokenType.RegisterEnum(e).IsOk());
        TypeInfo t;
        t.typeGuid = 3001;
        t.name = Name(brokenType, "Unit");
        t.schemaVersion = 2;
        t.properties = Array<PropertyInfo>(brokenType.Allocator());
        t.methods = Array<MethodInfo>(brokenType.Allocator());
        t.signals = Array<SignalInfo>(brokenType.Allocator());
        (void)AddSchemaProperty(t, SchemaProperty(brokenType, 10, "hp", VariantType::Float64, PropertyFlags::Save,
                                                  Variant::FromFloat64(100.0)));
        MethodInfo step = SchemaMethod(brokenType, "step", VariantType::Int64);
        (void)AddSchemaParameter(step, SchemaParameter(brokenType, "dt", VariantType::Int64));
        (void)AddSchemaMethod(t, std::move(step));
        SignalInfo sig;
        sig.name = Name(brokenType, "died");
        sig.payloadFields = Array<ParameterInfo>(brokenType.Allocator());
        (void)sig.payloadFields.Reserve(1);
        (void)sig.payloadFields.TryPushBack(SchemaParameter(brokenType, "reason", VariantType::Int64));
        (void)t.signals.Reserve(1);
        (void)t.signals.TryPushBack(std::move(sig));
        NOVA_CHECK(context, brokenType.RegisterType(t).IsOk());
        const Result<void> compat = brokenType.CheckCompatibilityWith(v1);
        NOVA_CHECK(context, compat.IsErr() && compat.Code() == ErrorCode::IncompatibleContent);
    }
    // 4c. Persisted property lost Save flag & enum numeric value changed & removed type/method/signal.
    {
        ClassDB emptyDb(allocator.Context());
        const Result<void> removedEnum = emptyDb.CheckCompatibilityWith(v1);
        NOVA_CHECK(context, removedEnum.IsErr() && removedEnum.Code() == ErrorCode::IncompatibleContent);
    }
    {
        ClassDB badEnumNum(allocator.Context());
        EnumInfo e;
        e.enumGuid = 301;
        e.name = Name(badEnumNum, "Mode");
        e.values = Array<EnumValueInfo>(badEnumNum.Allocator());
        (void)e.values.Reserve(2);
        (void)e.values.TryPushBack(EnumValueInfo{Name(badEnumNum, "Idle"), 0});
        (void)e.values.TryPushBack(EnumValueInfo{Name(badEnumNum, "Run"), 99}); // renumbered
        NOVA_CHECK(context, badEnumNum.RegisterEnum(e).IsOk());
        const Result<void> enumCompat = badEnumNum.CheckCompatibilityWith(v1);
        NOVA_CHECK(context, enumCompat.IsErr() && enumCompat.Code() == ErrorCode::IncompatibleContent);
    }
    {
        ClassDB lostSave(allocator.Context());
        EnumInfo e2;
        e2.enumGuid = 301;
        e2.name = Name(lostSave, "Mode");
        e2.values = Array<EnumValueInfo>(lostSave.Allocator());
        (void)e2.values.Reserve(2);
        (void)e2.values.TryPushBack(EnumValueInfo{Name(lostSave, "Idle"), 0});
        (void)e2.values.TryPushBack(EnumValueInfo{Name(lostSave, "Run"), 1});
        NOVA_CHECK(context, lostSave.RegisterEnum(e2).IsOk());
        TypeInfo t;
        t.typeGuid = 3001;
        t.name = Name(lostSave, "Unit");
        t.schemaVersion = 2;
        t.properties = Array<PropertyInfo>(lostSave.Allocator());
        t.methods = Array<MethodInfo>(lostSave.Allocator());
        t.signals = Array<SignalInfo>(lostSave.Allocator());
        (void)AddSchemaProperty(t, SchemaProperty(lostSave, 10, "hp", VariantType::Int64, PropertyFlags::Transient,
                                                  Variant::FromInt64(100)));
        MethodInfo step = SchemaMethod(lostSave, "step", VariantType::Int64);
        (void)AddSchemaParameter(step, SchemaParameter(lostSave, "dt", VariantType::Int64));
        (void)AddSchemaMethod(t, std::move(step));
        SignalInfo sig;
        sig.name = Name(lostSave, "died");
        sig.payloadFields = Array<ParameterInfo>(lostSave.Allocator());
        (void)sig.payloadFields.Reserve(1);
        (void)sig.payloadFields.TryPushBack(SchemaParameter(lostSave, "reason", VariantType::Int64));
        (void)t.signals.Reserve(1);
        (void)t.signals.TryPushBack(std::move(sig));
        NOVA_CHECK(context, lostSave.RegisterType(t).IsOk());
        const Result<void> saveCompat = lostSave.CheckCompatibilityWith(v1);
        NOVA_CHECK(context, saveCompat.IsErr() && saveCompat.Code() == ErrorCode::IncompatibleContent);
    }
}

NOVA_TEST_NOINLINE void Gen02Part4C19Guards(TestContext& context, TestAllocator& allocator) {
    // 5. Same-width exactTypeGuid retype (i32 -> u32), tombstone reuse/drop, contract flag loss,
    //    and registration-order-independent first-issue diagnostics (C19-01).
    constexpr TypeGUID kExactI32 = UINT64_C(0xE1000001);
    constexpr TypeGUID kExactU32 = UINT64_C(0xE1000002);

    auto buildC19 = [](ClassDB& db, bool reverseOrder, TypeGUID scoreExactGuid, bool keepTombstone,
                       bool reuseTombstone, bool dropObserve, bool dropWritable,
                       PropertyFlags omit = PropertyFlags::None) {
        TypeInfo t;
        t.typeGuid = 5001;
        t.name = Name(db, "HudState");
        t.schemaVersion = 1;
        t.size = 32;
        t.alignment = 8;
        t.properties = Array<PropertyInfo>(db.Allocator());
        t.methods = Array<MethodInfo>(db.Allocator());
        t.signals = Array<SignalInfo>(db.Allocator());
        t.tombstoneFieldIds = Array<uint64_t>(db.Allocator());

        PropertyFlags flags = PropertyFlags::Readable | PropertyFlags::Save | PropertyFlags::Export;
        if (!dropObserve) flags = flags | PropertyFlags::Observe;
        if (!dropWritable) flags = flags | PropertyFlags::Writable;
        if (!dropWritable) flags = flags | PropertyFlags::Animatable;
        flags = flags | PropertyFlags::Replicated;
        flags = static_cast<PropertyFlags>(static_cast<uint32_t>(flags) & ~static_cast<uint32_t>(omit));

        PropertyInfo pScore = SchemaProperty(db, 7, "score", VariantType::Int64, flags, Variant::FromInt64(0));
        pScore.exactTypeGuid = scoreExactGuid;
        PropertyInfo pLives = SchemaProperty(db, 12, "lives", VariantType::Int64,
                                             PropertyFlags::Readable | PropertyFlags::Writable |
                                                 PropertyFlags::Observe | PropertyFlags::Save,
                                             Variant::FromInt64(3));
        pLives.exactTypeGuid = kExactI32;

        if (reverseOrder) {
            (void)AddSchemaProperty(t, pLives);
            (void)AddSchemaProperty(t, pScore);
            if (keepTombstone) {
                (void)t.tombstoneFieldIds.Reserve(2);
                (void)t.tombstoneFieldIds.TryPushBack(900);
                (void)t.tombstoneFieldIds.TryPushBack(100);
            }
        } else {
            (void)AddSchemaProperty(t, pScore);
            (void)AddSchemaProperty(t, pLives);
            if (keepTombstone) {
                (void)t.tombstoneFieldIds.Reserve(2);
                (void)t.tombstoneFieldIds.TryPushBack(100);
                (void)t.tombstoneFieldIds.TryPushBack(900);
            }
        }
        if (reuseTombstone) {
            (void)AddSchemaProperty(t, SchemaProperty(db, 100, "resurrected", VariantType::Int64,
                                                      PropertyFlags::Save, Variant::FromInt64(0)));
        }
        return db.RegisterType(t).IsOk() && db.Freeze().IsOk();
    };

    ClassDB baseA(allocator.Context());
    ClassDB baseB(allocator.Context());
    NOVA_CHECK(context, buildC19(baseA, false, kExactI32, true, false, false, false));
    NOVA_CHECK(context, buildC19(baseB, true, kExactI32, true, false, false, false));
    const Result<String> jsonA = baseA.ExportApiSchemaJson();
    const Result<String> jsonB = baseB.ExportApiSchemaJson();
    NOVA_CHECK(context, jsonA.IsOk() && jsonB.IsOk() && jsonA.Value().View() == jsonB.Value().View());
    NOVA_CHECK(context, Contains(jsonA.Value().View(), "\"tombstoneFieldIds\": [\"100\", \"900\"]"));

    // 5a. Same VariantType (Int64) & byte width, different exactTypeGuid (i32 -> u32) MUST be rejected.
    {
        ClassDB retypeU32(allocator.Context());
        NOVA_CHECK(context, buildC19(retypeU32, false, kExactU32, true, false, false, false));
        CompatibilityIssue issueA{};
        CompatibilityIssue issueB{};
        const Result<void> rA = retypeU32.CheckCompatibilityDetailed(baseA, issueA);
        const Result<void> rB = retypeU32.CheckCompatibilityDetailed(baseB, issueB);
        NOVA_CHECK(context, rA.IsErr() && rA.Code() == ErrorCode::IncompatibleContent);
        NOVA_CHECK(context, issueA.kind == CompatibilityIssue::Kind::PropertyTypeChanged &&
                                issueA.ownerGuid == 5001 && issueA.stableFieldId == 7 &&
                                issueA.memberName == StringView("score"));
        NOVA_CHECK(context, rB.IsErr() && issueB.kind == issueA.kind && issueB.stableFieldId == issueA.stableFieldId);
    }

    // 5b. Baseline tombstoned ID (100) reused by active property MUST be rejected.
    {
        ClassDB tombReuse(allocator.Context());
        NOVA_CHECK(context, buildC19(tombReuse, false, kExactI32, false, true, false, false));
        CompatibilityIssue issueReuse{};
        const Result<void> rReuse = tombReuse.CheckCompatibilityDetailed(baseA, issueReuse);
        NOVA_CHECK(context, rReuse.IsErr() && rReuse.Code() == ErrorCode::IncompatibleContent &&
                                issueReuse.kind == CompatibilityIssue::Kind::TombstoneReused &&
                                issueReuse.stableFieldId == 100);
    }

    // 5c. Baseline tombstoned ID dropped MUST be rejected.
    {
        ClassDB tombDrop(allocator.Context());
        NOVA_CHECK(context, buildC19(tombDrop, false, kExactI32, false, false, false, false));
        CompatibilityIssue issueDrop{};
        const Result<void> rDrop = tombDrop.CheckCompatibilityDetailed(baseA, issueDrop);
        NOVA_CHECK(context, rDrop.IsErr() && rDrop.Code() == ErrorCode::IncompatibleContent &&
                                issueDrop.kind == CompatibilityIssue::Kind::TombstoneDropped &&
                                issueDrop.stableFieldId == 100);
    }

    // 5d. Lost Observe / Writable flags MUST be rejected.
    {
        ClassDB lostObs(allocator.Context());
        NOVA_CHECK(context, buildC19(lostObs, false, kExactI32, true, false, true, false));
        CompatibilityIssue issueObs{};
        NOVA_CHECK(context, lostObs.CheckCompatibilityDetailed(baseA, issueObs).IsErr() &&
                                issueObs.kind == CompatibilityIssue::Kind::PropertyObserveFlagLost &&
                                issueObs.stableFieldId == 7);
    }
    {
        ClassDB lostWrt(allocator.Context());
        NOVA_CHECK(context, buildC19(lostWrt, false, kExactI32, true, false, false, true));
        CompatibilityIssue issueWrt{};
        NOVA_CHECK(context, lostWrt.CheckCompatibilityDetailed(baseA, issueWrt).IsErr() &&
                                issueWrt.kind == CompatibilityIssue::Kind::PropertyWritableFlagLost &&
                                issueWrt.stableFieldId == 7);
    }

    // A field's stable ID and exact type cannot compensate for a lost consumer capability.
    const struct {
        PropertyFlags flag;
        CompatibilityIssue::Kind expected;
    } losses[] = {
        {PropertyFlags::Readable, CompatibilityIssue::Kind::PropertyReadableFlagLost},
        {PropertyFlags::Animatable, CompatibilityIssue::Kind::PropertyAnimatableFlagLost},
        {PropertyFlags::Replicated, CompatibilityIssue::Kind::PropertyReplicatedFlagLost},
    };
    for (const auto& loss : losses) {
        ClassDB candidate(allocator.Context());
        NOVA_CHECK(context, buildC19(candidate, true, kExactI32, true, false, false, false, loss.flag));
        CompatibilityIssue issue{};
        NOVA_CHECK(context, candidate.CheckCompatibilityDetailed(baseA, issue).Code() ==
                                ErrorCode::IncompatibleContent &&
                                issue.kind == loss.expected && issue.ownerGuid == 5001 &&
                                issue.stableFieldId == 7 && issue.detailPosition == 0);
        NOVA_CHECK(context, baseB.CheckCompatibilityDetailed(baseA, issue).IsOk() &&
                                issue.kind == CompatibilityIssue::Kind::None && issue.stableFieldId == 0);
        NOVA_CHECK(context, baseA.CheckCompatibilityWith(candidate).IsOk());
    }

    // 5e. Baseline frozen table remains readable and valid after all rejections.
    const TypeInfo* stillValid = baseA.FindByGuid(5001);
    NOVA_CHECK(context, stillValid != nullptr && baseA.IsFrozen());
    const PropertyInfo* scoreStill = baseA.FindProperty(stillValid->typeId, 7);
    NOVA_CHECK(context, scoreStill != nullptr && scoreStill->exactTypeGuid == kExactI32);
    NOVA_CHECK(context, baseA.IsTombstoneFieldId(stillValid->typeId, 100));
}

NOVA_TEST_NOINLINE void Gen02CrossVersionAbiAndCompatibilityGuards(TestContext& context) {
    TestAllocator allocator;
    Gen02Part1AbiAndDeterminism(context, allocator);
    {
        ClassDB v1(allocator.Context());
        NOVA_CHECK(context, BuildUnitBaseline(v1));
        Gen02Part2AdditiveEvolution(context, allocator, v1);
        Gen02Part3BreakingRegressions(context, allocator, v1);
    }
    Gen02Part4C19Guards(context, allocator);
    NOVA_CHECK(context, allocator.ActiveBlocks() == 0);
}

} // namespace

void RunSchemaTests(TestContext& context) {
    RunCase(context, "GEN-01 canonical schema export determinism and ordering", Gen01SchemaExportDeterminism);
    RunCase(context, "GEN-02 cross-version ABI and schema compatibility guards",
            Gen02CrossVersionAbiAndCompatibilityGuards);
}

int EmitSampleSchemaToStdout() {
    TestAllocator allocator;
    ClassDB db(allocator.Context());
    if (!BuildSampleSchemaDB(db, false) || db.Freeze().IsErr()) {
        fprintf(stderr, "failed to build sample schema\n");
        return 1;
    }
    const Result<String> schema = db.ExportApiSchemaJson();
    if (schema.IsErr()) {
        fprintf(stderr, "failed to export sample schema\n");
        return 1;
    }
    fwrite(schema.Value().Data(), 1, schema.Value().Size(), stdout);
    fflush(stdout);
    return 0;
}

} // namespace nova::test
