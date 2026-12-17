#include <registry/class_db.hpp>
#include <stdio.h>
#include <utility>

using namespace nova;

namespace {

struct PrivateFieldSpec {
    uint32_t stableFieldId;
    const char* name;
    PropertyFlags flags;
};

bool ExportExtendedSchema(AllocatorContext alloc) {
    ClassDB db(alloc);
    auto intern = [&](const char* text) -> StringName {
        auto result = db.InternName(text);
        return result ? result.Value() : StringName{};
    };

    TypeInfo host;
    host.typeGuid = 41;
    host.schemaVersion = 1;
    host.size = 48;
    host.alignment = 8;
    host.name = intern("HostState");
    host.properties = Array<PropertyInfo>(alloc);
    host.methods = Array<MethodInfo>(alloc);
    host.signals = Array<SignalInfo>(alloc);

    if (!host.properties.Reserve(5) || !host.methods.Reserve(3)) {
        return false;
    }

    // 1 public exported gameplay field + 4 non-exported sensitive/private fields
    // that MUST NEVER leak into DAS_GAME_API.md.
    const PrivateFieldSpec fields[] = {
        {7, "score", PropertyFlags::Export | PropertyFlags::Observe},
        {8, "private_canary", PropertyFlags::Save},
        {9, "internal_token", PropertyFlags::None},
        {10, "secret_seed", PropertyFlags::Save | PropertyFlags::Observe},
        {11, "debug_backdoor", PropertyFlags::Writable},
    };
    for (const auto& spec : fields) {
        PropertyInfo prop;
        prop.stableFieldId = spec.stableFieldId;
        prop.name = intern(spec.name);
        prop.variantType = VariantType::Int64;
        prop.flags = spec.flags;
        prop.defaultValue = Variant::FromInt64(0);
        if (!host.properties.TryPushBack(prop)) {
            return false;
        }
    }

    const char* methodNames[] = {"owner_score", "read_field", "write_field"};
    for (unsigned i = 0; i < 3; ++i) {
        MethodInfo method;
        method.name = intern(methodNames[i]);
        method.parameters = Array<ParameterInfo>(alloc);
        method.returnType = (i == 2) ? VariantType::Nil : VariantType::Int64;
        method.hasSideEffects = (i == 2);
        if (!method.parameters.Reserve(2)) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            ParameterInfo arg;
            arg.name = intern(j ? "value" : "id");
            arg.variantType = VariantType::Int64;
            if (!method.parameters.TryPushBack(arg)) {
                return false;
            }
        }
        if (!host.methods.TryPushBack(std::move(method))) {
            return false;
        }
    }

    if (!db.RegisterType(host)) {
        return false;
    }
    auto schema = db.ExportApiSchemaJson();
    if (!schema) {
        return false;
    }
    puts(schema.Value().TryCStr());
    return true;
}

} // namespace

int main() {
    HeapAllocator heap;
    const bool ok = ExportExtendedSchema(heap.Context());
    if (!ok || heap.ActiveCount() != 0 || heap.ActiveBytes() != 0 ||
        heap.CrossContextDeallocationCount() != 0 || heap.InvalidDeallocationCount() != 0) {
        fprintf(stderr, "schema export failed: ok=%d active=%llu bytes=%llu\n",
                int(ok),
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 1;
    }
    return 0;
}
