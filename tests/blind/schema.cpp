#include <registry/class_db.hpp>
#include <stdio.h>
#include <type_traits>
#include <utility>

namespace {

using namespace nova;

static_assert(kApiSchemaVersion == 1u);
static_assert(kReflectionAbiMajor == 1u);
static_assert(kReflectionAbiMinor == 0u);
static_assert(kMaxMethodParameters == 16u);
static_assert(sizeof(SchemaSemVer) == 12u && alignof(SchemaSemVer) == 4u);
static_assert(std::is_standard_layout_v<SchemaSemVer>);
static_assert(std::is_trivially_copyable_v<SchemaSemVer>);
static_assert(std::is_same_v<std::underlying_type_t<CompatibilityPolicy>, uint8_t>);

[[nodiscard]] bool TryIntern(ClassDB& db, const char* text, StringName& out) noexcept {
    const Result<StringName> interned = db.InternName(StringView(text));
    if (!interned.IsOk() || !interned.Value().IsValid()) {
        return false;
    }
    out = interned.Value();
    return true;
}

[[nodiscard]] bool BuildHostType(ClassDB& db, AllocatorContext a, bool reverseOrder, TypeInfo& host) noexcept {
    host = TypeInfo{};
    host.typeGuid = 41;
    host.schemaVersion = 1;
    host.size = 16;
    host.alignment = 8;
    if (!TryIntern(db, "HostState", host.name)) {
        return false;
    }
    host.properties = Array<PropertyInfo>(a);
    host.methods = Array<MethodInfo>(a);
    host.signals = Array<SignalInfo>(a);
    if (!host.properties.Reserve(2) || !host.methods.Reserve(3)) {
        return false;
    }

    for (unsigned step = 0; step < 2; ++step) {
        const unsigned i = reverseOrder ? (1u - step) : step;
        PropertyInfo prop{};
        prop.stableFieldId = 7u + i;
        if (!TryIntern(db, i != 0u ? "private_canary" : "score", prop.name)) {
            return false;
        }
        prop.variantType = VariantType::Int64;
        prop.flags = i != 0u ? PropertyFlags::Save : (PropertyFlags::Export | PropertyFlags::Observe);
        prop.defaultValue = Variant::FromInt64(0);
        if (!host.properties.TryPushBack(prop)) {
            return false;
        }
    }

    static constexpr const char* kMethodNames[3] = {"owner_score", "read_field", "write_field"};
    for (unsigned step = 0; step < 3; ++step) {
        const unsigned i = reverseOrder ? (2u - step) : step;
        MethodInfo method{};
        if (!TryIntern(db, kMethodNames[i], method.name)) {
            return false;
        }
        method.parameters = Array<ParameterInfo>(a);
        method.returnType = i == 2u ? VariantType::Nil : VariantType::Int64;
        method.hasSideEffects = (i == 2u);
        if (!method.parameters.Reserve(2)) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            ParameterInfo arg{};
            if (!TryIntern(db, j != 0u ? "value" : "id", arg.name)) {
                return false;
            }
            arg.variantType = VariantType::Int64;
            if (!method.parameters.TryPushBack(arg)) {
                return false;
            }
        }
        if (!host.methods.TryPushBack(std::move(method))) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool VerifyReflectionAbiContracts() noexcept {
    if (!ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor, kReflectionAbiMinor).IsOk()) {
        return false;
    }
    if (ValidateReflectionAbi(kApiSchemaVersion + 1u, kReflectionAbiMajor, kReflectionAbiMinor).IsOk()) {
        return false;
    }
    if (ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor + 1u, kReflectionAbiMinor).IsOk()) {
        return false;
    }
    if (ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor, kReflectionAbiMinor + 1u).IsOk()) {
        return false;
    }
    return true;
}

[[nodiscard]] bool VerifyHostRegistry(const ClassDB& db, TypeID typeId) noexcept {
    if (db.TypeCount() != 1u || db.FindByGuid(41) == nullptr || db.FindByName(StringView("HostState")) == nullptr) {
        return false;
    }
    const PropertyInfo* scoreProp = db.FindProperty(typeId, 7u);
    const PropertyInfo* canaryProp = db.FindProperty(typeId, 8u);
    if (scoreProp == nullptr || canaryProp == nullptr) {
        return false;
    }
    if (!HasFlag(scoreProp->flags, PropertyFlags::Export) || !HasFlag(scoreProp->flags, PropertyFlags::Observe)) {
        return false;
    }
    if (HasFlag(canaryProp->flags, PropertyFlags::Export) || HasFlag(canaryProp->flags, PropertyFlags::Observe) ||
        !HasFlag(canaryProp->flags, PropertyFlags::Save)) {
        return false;
    }

    const TypeInfo* info = db.FindById(typeId);
    if (info == nullptr || info->methods.Size() != 3u) {
        return false;
    }
    const VariantType oneInt[1] = {VariantType::Int64};
    const VariantType twoInts[2] = {VariantType::Int64, VariantType::Int64};
    if (!db.ResolveMethod(typeId, info->methods.TryGet(0)->name, Span<const VariantType>{}).IsOk() ||
        !db.ResolveMethod(typeId, info->methods.TryGet(1)->name, Span<const VariantType>(oneInt, 1)).IsOk() ||
        !db.ResolveMethod(typeId, info->methods.TryGet(2)->name, Span<const VariantType>(twoInts, 2)).IsOk()) {
        return false;
    }
    // Wrong arity must be rejected.
    if (db.ResolveMethod(typeId, info->methods.TryGet(0)->name, Span<const VariantType>(oneInt, 1)).IsOk()) {
        return false;
    }
    return true;
}

[[nodiscard]] bool ExportAndVerify(AllocatorContext a) noexcept {
    if (!VerifyReflectionAbiContracts()) {
        return false;
    }

    ClassDB db(a);
    TypeInfo host{};
    if (!BuildHostType(db, a, false, host)) {
        return false;
    }
    const Result<TypeID> reg = db.RegisterType(host);
    if (!reg.IsOk() || !VerifyHostRegistry(db, reg.Value())) {
        return false;
    }
    if (!db.Freeze().IsOk() || !db.IsFrozen()) {
        return false;
    }
    // Frozen ClassDB must reject further mutation.
    TypeInfo extra{};
    extra.typeGuid = 42;
    extra.schemaVersion = 1;
    extra.size = 8;
    extra.alignment = 8;
    extra.name = host.name;
    const Result<TypeID> frozenReg = db.RegisterType(extra);
    if (frozenReg.IsOk() || frozenReg.GetError().code != ErrorCode::InvalidState) {
        return false;
    }

    const Result<String> schema = db.ExportApiSchemaJson();
    const Result<uint64_t> hash = db.ComputeSchemaHash();
    if (!schema.IsOk() || !hash.IsOk() || hash.Value() == 0u || schema.Value().TryCStr() == nullptr) {
        return false;
    }

    // Reversed registration order must produce byte-identical canonical JSON and identical hash.
    {
        ClassDB dbReversed(a);
        TypeInfo reversedHost{};
        if (!BuildHostType(dbReversed, a, true, reversedHost) || !dbReversed.RegisterType(reversedHost).IsOk()) {
            return false;
        }
        const Result<String> revSchema = dbReversed.ExportApiSchemaJson();
        const Result<uint64_t> revHash = dbReversed.ComputeSchemaHash();
        if (!revSchema.IsOk() || !revHash.IsOk() ||
            revSchema.Value().View() != schema.Value().View() || revHash.Value() != hash.Value()) {
            return false;
        }
    }

    // Round-trip import and transactional malformed-JSON rejection.
    {
        ClassDB dbImported(a);
        if (dbImported.ImportApiSchemaJson(StringView("{not valid json")).IsOk() || dbImported.TypeCount() != 0u) {
            return false;
        }
        if (!dbImported.ImportApiSchemaJson(schema.Value().View()).IsOk() || dbImported.TypeCount() != 1u) {
            return false;
        }
        const Result<String> roundTripSchema = dbImported.ExportApiSchemaJson();
        const Result<uint64_t> roundTripHash = dbImported.ComputeSchemaHash();
        if (!roundTripSchema.IsOk() || !roundTripHash.IsOk() ||
            roundTripSchema.Value().View() != schema.Value().View() ||
            roundTripHash.Value() != hash.Value() ||
            !dbImported.CheckCompatibilityWith(db).IsOk()) {
            return false;
        }
    }

    return puts(schema.Value().TryCStr()) != EOF;
}

} // namespace

int main() {
    HeapAllocator heap;
    if (!ExportAndVerify(heap.Context())) {
        return 1;
    }
    if (heap.ActiveBytes() != 0 || heap.ActiveCount() != 0) {
        return 2;
    }
    return 0;
}
