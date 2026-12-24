#include <registry/class_db.hpp>

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>
#include <utility>

namespace {

using namespace nova;

static_assert(sizeof(Variant) == 32u && alignof(Variant) == 8u, "Variant ABI layout mismatch");
static_assert(sizeof(StringName) == 24u && alignof(StringName) == 8u, "StringName ABI layout mismatch");
static_assert(kApiSchemaVersion == 1u && kReflectionAbiMajor == 1u && kReflectionAbiMinor == 0u,
              "Reflection ABI constants changed unexpectedly");
static_assert(kMaxMethodParameters == 16u, "Unexpected reflection max method parameters");
static_assert(std::is_trivially_copyable_v<PropertyHint>, "PropertyHint must remain trivially copyable");
static_assert(std::is_trivially_copyable_v<PropertyEvolutionInfo>,
              "PropertyEvolutionInfo must remain trivially copyable");

struct FieldSpec {
    uint64_t stableFieldId;
    const char* name;
    PropertyFlags flags;
};

struct MethodSpec {
    const char* name;
    uint32_t paramCount;
    VariantType returnType;
    bool hasSideEffects;
};

constexpr TypeGUID kHostTypeGuid = 41u;
constexpr uint32_t kHostSchemaVersion = 1u;
constexpr uint32_t kHostSizeBytes = 48u;
constexpr uint32_t kHostAlignmentBytes = 8u;
constexpr uint64_t kScoreFieldId = 7u;

[[nodiscard]] bool VerifyReflectionAbiGuards() noexcept {
    if (!ValidateReflectionAbi(kApiSchemaVersion, kReflectionAbiMajor, kReflectionAbiMinor).IsOk()) {
        return false;
    }
    if (ValidateReflectionAbi(0u, kReflectionAbiMajor, kReflectionAbiMinor).IsOk()) {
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

[[nodiscard]] bool TryInternStrict(ClassDB& db, const char* text, StringName& outName) noexcept {
    outName = StringName{};
    if (text == nullptr) {
        return false;
    }
    const size_t len = strlen(text);
    if (len == 0u || len > kMaxReflectionNameLength) {
        return false;
    }
    const StringView view(text, len);
    if (!view.CheckUtf8().IsValid()) {
        return false;
    }
    Result<StringName> res = db.InternName(view);
    if (res.IsErr() || !res.Value().IsValid() || res.Value().View() != view) {
        return false;
    }
    outName = res.Value();
    return true;
}

[[nodiscard]] bool ExportExtendedSchema(AllocatorContext alloc, String& outSchemaJson) noexcept {
    if (!alloc.IsValid()) {
        return false;
    }

    ClassDB db(alloc);

    TypeInfo host;
    host.typeGuid = kHostTypeGuid;
    host.schemaVersion = kHostSchemaVersion;
    host.size = kHostSizeBytes;
    host.alignment = kHostAlignmentBytes;
    if (!TryInternStrict(db, "HostState", host.name)) {
        return false;
    }
    host.properties = Array<PropertyInfo>(alloc);
    host.methods = Array<MethodInfo>(alloc);
    host.signals = Array<SignalInfo>(alloc);

    // 1 public exported gameplay field + 4 non-exported sensitive/private fields
    // that MUST NEVER leak into DAS_GAME_API.md.
    static constexpr FieldSpec kFields[] = {
        {7u, "score", PropertyFlags::Export | PropertyFlags::Observe},
        {8u, "private_canary", PropertyFlags::Save},
        {9u, "internal_token", PropertyFlags::None},
        {10u, "secret_seed", PropertyFlags::Save | PropertyFlags::Observe},
        {11u, "debug_backdoor", PropertyFlags::Writable},
    };
    constexpr size_t kFieldCount = sizeof(kFields) / sizeof(kFields[0]);

    static constexpr MethodSpec kMethods[] = {
        {"owner_score", 0u, VariantType::Int64, false},
        {"read_field", 1u, VariantType::Int64, false},
        {"write_field", 2u, VariantType::Nil, true},
    };
    constexpr size_t kMethodCount = sizeof(kMethods) / sizeof(kMethods[0]);
    static constexpr const char* kParamNames[] = {"id", "value"};
    constexpr size_t kParamNameCount = sizeof(kParamNames) / sizeof(kParamNames[0]);

    if (!host.properties.Reserve(kFieldCount) || !host.methods.Reserve(kMethodCount)) {
        return false;
    }

    size_t exportedCount = 0u;
    for (size_t i = 0u; i < kFieldCount; ++i) {
        const FieldSpec& spec = kFields[i];
        if (spec.stableFieldId == 0u || !IsKnownPropertyFlags(spec.flags) || HasForbiddenTransientSave(spec.flags)) {
            return false;
        }
        if (HasFlag(spec.flags, PropertyFlags::Export)) {
            ++exportedCount;
        }
        PropertyInfo prop;
        prop.stableFieldId = spec.stableFieldId;
        if (!TryInternStrict(db, spec.name, prop.name)) {
            return false;
        }
        prop.variantType = VariantType::Int64;
        prop.flags = spec.flags;
        prop.defaultValue = Variant::FromInt64(0);
        if (!host.properties.TryPushBack(std::move(prop))) {
            return false;
        }
    }
    if (exportedCount != 1u || host.properties.Size() != kFieldCount) {
        return false;
    }

    for (size_t i = 0u; i < kMethodCount; ++i) {
        const MethodSpec& spec = kMethods[i];
        if (spec.paramCount > kParamNameCount || spec.paramCount > kMaxMethodParameters) {
            return false;
        }
        MethodInfo method;
        if (!TryInternStrict(db, spec.name, method.name)) {
            return false;
        }
        method.parameters = Array<ParameterInfo>(alloc);
        method.returnType = spec.returnType;
        method.hasSideEffects = spec.hasSideEffects;
        if (spec.paramCount > 0u && !method.parameters.Reserve(spec.paramCount)) {
            return false;
        }
        for (uint32_t j = 0u; j < spec.paramCount; ++j) {
            ParameterInfo arg;
            if (!TryInternStrict(db, kParamNames[j], arg.name)) {
                return false;
            }
            arg.variantType = VariantType::Int64;
            if (!method.parameters.TryPushBack(std::move(arg))) {
                return false;
            }
        }
        if (!host.methods.TryPushBack(std::move(method))) {
            return false;
        }
    }

    const Result<TypeID> regRes = db.RegisterType(host);
    if (regRes.IsErr() || regRes.Value() == kInvalidTypeId || db.TypeCount() != 1u) {
        return false;
    }
    const TypeID typeId = regRes.Value();

    // Bounds, null, and Export-flag separation checks on registered metadata.
    const TypeInfo* byId = db.FindById(typeId);
    const TypeInfo* byGuid = db.FindByGuid(kHostTypeGuid);
    const TypeInfo* byName = db.FindByName(StringView("HostState"));
    if (byId == nullptr || byId != byGuid || byId != byName || db.TypeAt(0u) != byId || db.TypeAt(1u) != nullptr ||
        db.FindByGuid(kInvalidTypeGuid) != nullptr || db.FindByName(StringView("NonExistent")) != nullptr) {
        return false;
    }
    const PropertyInfo* scoreProp = db.FindProperty(typeId, kScoreFieldId);
    if (scoreProp == nullptr || !HasFlag(scoreProp->flags, PropertyFlags::Export)) {
        return false;
    }
    for (size_t i = 1u; i < kFieldCount; ++i) {
        const PropertyInfo* privProp = db.FindProperty(typeId, kFields[i].stableFieldId);
        if (privProp == nullptr || HasFlag(privProp->flags, PropertyFlags::Export)) {
            return false;
        }
    }

    // Freeze and verify post-freeze registration rejection preserves TypeCount.
    if (db.Freeze().IsErr() || !db.IsFrozen()) {
        return false;
    }
    if (db.RegisterType(host).IsOk() || db.TypeCount() != 1u) {
        return false;
    }

    // Canonical export determinism + non-zero hash stability.
    Result<String> schema1 = db.ExportApiSchemaJson();
    Result<String> schema2 = db.ExportApiSchemaJson();
    if (schema1.IsErr() || schema2.IsErr() || schema1.Value().IsEmpty() ||
        schema1.Value().View() != schema2.Value().View()) {
        return false;
    }
    if (!schema1.Value().CheckUtf8().IsValid() || schema1.Value().ContainsEmbeddedNul() ||
        schema1.Value().TryCStr() == nullptr) {
        return false;
    }
    const Result<uint64_t> hash1 = db.ComputeSchemaHash();
    const Result<uint64_t> hash2 = db.ComputeSchemaHash();
    if (hash1.IsErr() || hash2.IsErr() || hash1.Value() == 0u || hash1.Value() != hash2.Value()) {
        return false;
    }

    // Transactional import round-trip & compatibility parity check.
    ClassDB importedDb(alloc);
    if (importedDb.ImportApiSchemaJson(StringView("")).IsOk() || importedDb.TypeCount() != 0u) {
        return false;
    }
    if (importedDb.ImportApiSchemaJson(StringView("{malformed")).IsOk() || importedDb.TypeCount() != 0u) {
        return false;
    }
    if (importedDb.ImportApiSchemaJson(schema1.Value().View()).IsErr() || importedDb.TypeCount() != 1u) {
        return false;
    }
    Result<String> reexported = importedDb.ExportApiSchemaJson();
    const Result<uint64_t> reHash = importedDb.ComputeSchemaHash();
    if (reexported.IsErr() || reexported.Value().View() != schema1.Value().View() || reHash.IsErr() ||
        reHash.Value() != hash1.Value()) {
        return false;
    }
    if (db.CheckCompatibilityWith(importedDb).IsErr() || importedDb.CheckCompatibilityWith(db).IsErr()) {
        return false;
    }

    outSchemaJson = std::move(schema1.Value());
    return true;
}

[[nodiscard]] bool WriteSchemaStdout(const String& schemaJson) noexcept {
    const char* cstr = schemaJson.TryCStr();
    const size_t size = schemaJson.Size();
    if (cstr == nullptr || size == 0u || schemaJson.ContainsEmbeddedNul() || !schemaJson.CheckUtf8().IsValid()) {
        return false;
    }
    if (fwrite(cstr, 1u, size, stdout) != size) {
        return false;
    }
    if (fputc('\n', stdout) == EOF) {
        return false;
    }
    return fflush(stdout) == 0;
}

} // namespace

int main() {
    if (!VerifyReflectionAbiGuards()) {
        fprintf(stderr, "reflection ABI guard check failed\n");
        return 1;
    }

    // Null/invalid allocator MUST fail cleanly with zero allocations.
    {
        String invalidOut;
        if (ExportExtendedSchema(AllocatorContext{}, invalidOut) || !invalidOut.IsEmpty()) {
            fprintf(stderr, "null allocator guard failed\n");
            return 1;
        }
    }

    HeapAllocator heap;
    bool ok = false;
    {
        String schemaJson(heap.Context());
        ok = ExportExtendedSchema(heap.Context(), schemaJson) && WriteSchemaStdout(schemaJson);
    }

    const uint64_t activeCount = heap.ActiveCount();
    const uint64_t activeBytes = heap.ActiveBytes();
    const uint64_t crossCtx = heap.CrossContextDeallocationCount();
    const uint64_t invalidDealloc = heap.InvalidDeallocationCount();
    const uint64_t totalAllocs = heap.TotalAllocationCount();
    const uint64_t totalDeallocs = heap.TotalDeallocationCount();

    if (!ok || activeCount != 0u || activeBytes != 0u || crossCtx != 0u || invalidDealloc != 0u || totalAllocs == 0u ||
        totalAllocs != totalDeallocs) {
        fprintf(stderr,
                "schema export failed: ok=%d active=%llu bytes=%llu allocs=%llu/%llu cross=%llu invalid=%llu\n",
                int(ok),
                static_cast<unsigned long long>(activeCount),
                static_cast<unsigned long long>(activeBytes),
                static_cast<unsigned long long>(totalAllocs),
                static_cast<unsigned long long>(totalDeallocs),
                static_cast<unsigned long long>(crossCtx),
                static_cast<unsigned long long>(invalidDealloc));
        return 1;
    }
    return 0;
}
