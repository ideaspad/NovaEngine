#include <registry/class_db.hpp>
#include <stdio.h>
using namespace nova;
static bool Export(AllocatorContext a) {
    ClassDB db(a);
    auto name = [&](const char* text) { return db.InternName(text).Value(); };
    TypeInfo host;
    host.typeGuid = 41;
    host.schemaVersion = 1;
    host.size = 16;
    host.alignment = 8;
    host.name = name("HostState");
    host.properties = Array<PropertyInfo>(a);
    host.methods = Array<MethodInfo>(a);
    host.signals = Array<SignalInfo>(a);
    if (!host.properties.Reserve(2) || !host.methods.Reserve(3)) {
        return false;
    }
    for (unsigned i = 0; i < 2; ++i) {
        PropertyInfo p;
        p.stableFieldId = 7 + i;
        p.name = name(i ? "private_canary" : "score");
        p.variantType = VariantType::Int64;
        p.flags = i ? PropertyFlags::Save : PropertyFlags::Export | PropertyFlags::Observe;
        p.defaultValue = Variant::FromInt64(0);
        if (!host.properties.TryPushBack(p)) {
            return false;
        }
    }
    const char* names[] = {"owner_score", "read_field", "write_field"};
    for (unsigned i = 0; i < 3; ++i) {
        MethodInfo m;
        m.name = name(names[i]);
        m.parameters = Array<ParameterInfo>(a);
        m.returnType = i == 2 ? VariantType::Nil : VariantType::Int64;
        m.hasSideEffects = i == 2;
        if (!m.parameters.Reserve(2)) {
            return false;
        }
        for (unsigned j = 0; j < i; ++j) {
            ParameterInfo arg;
            arg.name = name(j ? "value" : "id");
            arg.variantType = VariantType::Int64;
            if (!m.parameters.TryPushBack(arg)) {
                return false;
            }
        }
        if (!host.methods.TryPushBack(std::move(m))) {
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
int main() {
    HeapAllocator heap;
    return Export(heap.Context()) && !heap.ActiveBytes() && !heap.ActiveCount() ? 0 : 1;
}
