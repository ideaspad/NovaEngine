#include "registry/class_db.hpp"
#include "registry/schema_evolution.hpp"

#include <limits.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "memory/capacity.hpp"

namespace nova {

namespace {

[[nodiscard]] Error MakeSchemaError(ErrorCode code, const char* message) noexcept {
    return Error{code, StringView("Reflection.ClassDB"), StringView(message), 0};
}

[[nodiscard]] int CompareStringView(StringView left, StringView right) noexcept {
    const size_t common = left.Size() < right.Size() ? left.Size() : right.Size();
    for (size_t i = 0; i < common; ++i) {
        const unsigned char a = static_cast<unsigned char>(left[i]);
        const unsigned char b = static_cast<unsigned char>(right[i]);
        if (a != b) {
            return a < b ? -1 : 1;
        }
    }
    if (left.Size() == right.Size()) {
        return 0;
    }
    return left.Size() < right.Size() ? -1 : 1;
}

struct JsonWriter {
    String& output;
    bool ok = true;
    bool nonFinite = false;

    explicit JsonWriter(String& target) noexcept : output(target) {}

    void Raw(const char* text) noexcept {
        if (!ok) {
            return;
        }
        if (!output.TryAppend(StringView(text))) {
            ok = false;
        }
    }

    void RawView(StringView view) noexcept {
        if (!ok) {
            return;
        }
        if (!output.TryAppend(view)) {
            ok = false;
        }
    }

    void Indent(int depth) noexcept {
        for (int i = 0; i < depth; ++i) {
            Raw("  ");
        }
    }

    void UInt(uint64_t value) noexcept {
        char buffer[32];
        const int written = snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(value));
        if (written > 0 && static_cast<size_t>(written) < sizeof(buffer)) {
            Raw(buffer);
        } else {
            ok = false;
        }
    }

    void Int(int64_t value) noexcept {
        char buffer[32];
        const int written = snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value));
        if (written > 0 && static_cast<size_t>(written) < sizeof(buffer)) {
            Raw(buffer);
        } else {
            ok = false;
        }
    }

    void Float(float value) noexcept {
        if (!isfinite(value)) {
            nonFinite = true;
            ok = false;
            return;
        }
        const double normalized = (value == 0.0f) ? 0.0 : static_cast<double>(value);
        char buffer[48];
        const int written = snprintf(buffer, sizeof(buffer), "%.9g", normalized);
        if (written > 0 && static_cast<size_t>(written) < sizeof(buffer)) {
            Raw(buffer);
        } else {
            ok = false;
        }
    }

    void Double(double value) noexcept {
        if (!isfinite(value)) {
            nonFinite = true;
            ok = false;
            return;
        }
        const double normalized = (value == 0.0) ? 0.0 : value;
        char buffer[64];
        const int written = snprintf(buffer, sizeof(buffer), "%.17g", normalized);
        if (written > 0 && static_cast<size_t>(written) < sizeof(buffer)) {
            Raw(buffer);
        } else {
            ok = false;
        }
    }

    void Quoted(StringView value) noexcept {
        Raw("\"");
        for (size_t i = 0; i < value.Size(); ++i) {
            const unsigned char byte = static_cast<unsigned char>(value[i]);
            switch (byte) {
                case '"': Raw("\\\""); break;
                case '\\': Raw("\\\\"); break;
                case '\b': Raw("\\b"); break;
                case '\f': Raw("\\f"); break;
                case '\n': Raw("\\n"); break;
                case '\r': Raw("\\r"); break;
                case '\t': Raw("\\t"); break;
                default:
                    if (byte < 0x20u) {
                        char escape[8];
                        snprintf(escape, sizeof(escape), "\\u%04x", static_cast<unsigned int>(byte));
                        Raw(escape);
                    } else {
                        const char rawByte = static_cast<char>(byte);
                        RawView(StringView(&rawByte, 1));
                    }
                    break;
            }
        }
        Raw("\"");
    }

    void UIntString(uint64_t value) noexcept {
        Raw("\"");
        UInt(value);
        Raw("\"");
    }

    void IntString(int64_t value) noexcept {
        Raw("\"");
        Int(value);
        Raw("\"");
    }
};

void WriteFloatArray(JsonWriter& writer, const float* values, size_t count) noexcept {
    writer.Raw("[");
    for (size_t i = 0; i < count; ++i) {
        if (i != 0) {
            writer.Raw(", ");
        }
        writer.Float(values[i]);
    }
    writer.Raw("]");
}

void WriteDefaultValue(JsonWriter& writer, const Variant& value) noexcept {
    writer.Raw("{\"type\": \"");
    writer.Raw(VariantTypeName(value.Type()));
    writer.Raw("\", \"value\": ");
    switch (value.Type()) {
        case VariantType::Nil:
            writer.Raw("null");
            break;
        case VariantType::Bool: {
            bool boolean = false;
            if (value.TryGetBool(boolean) && boolean) {
                writer.Raw("true");
            } else {
                writer.Raw("false");
            }
            break;
        }
        case VariantType::Int64: {
            int64_t integer = 0;
            (void)value.TryGetInt64(integer);
            writer.IntString(integer);
            break;
        }
        case VariantType::Float64: {
            double floating = 0.0;
            (void)value.TryGetFloat64(floating);
            writer.Double(floating);
            break;
        }
        case VariantType::Vec2: {
            Vec2 vec;
            if (value.TryGetVec2(vec)) {
                const float values[2] = {vec.x, vec.y};
                WriteFloatArray(writer, values, 2);
            } else {
                writer.Raw("null");
            }
            break;
        }
        case VariantType::Vec3: {
            Vec3 vec;
            if (value.TryGetVec3(vec)) {
                const float values[3] = {vec.x, vec.y, vec.z};
                WriteFloatArray(writer, values, 3);
            } else {
                writer.Raw("null");
            }
            break;
        }
        case VariantType::Vec4: {
            Vec4 vec;
            if (value.TryGetVec4(vec)) {
                const float values[4] = {vec.x, vec.y, vec.z, vec.w};
                WriteFloatArray(writer, values, 4);
            } else {
                writer.Raw("null");
            }
            break;
        }
        case VariantType::Quat: {
            Quat quat;
            if (value.TryGetQuat(quat)) {
                const float values[4] = {quat.x, quat.y, quat.z, quat.w};
                WriteFloatArray(writer, values, 4);
            } else {
                writer.Raw("null");
            }
            break;
        }
        case VariantType::Color: {
            Color color;
            if (value.TryGetColor(color)) {
                const float values[4] = {color.r, color.g, color.b, color.a};
                WriteFloatArray(writer, values, 4);
            } else {
                writer.Raw("null");
            }
            break;
        }
        case VariantType::Rect2: {
            Rect2 rect;
            if (value.TryGetRect2(rect)) {
                const float values[4] = {rect.position.x, rect.position.y, rect.size.x, rect.size.y};
                WriteFloatArray(writer, values, 4);
            } else {
                writer.Raw("null");
            }
            break;
        }
        case VariantType::EntityHandle: {
            ReflectionEntityHandle handle{};
            (void)value.TryGetEntityHandle(handle);
            writer.Raw("{\"index\": ");
            writer.UInt(handle.index);
            writer.Raw(", \"generation\": ");
            writer.UInt(handle.generation);
            writer.Raw("}");
            break;
        }
        case VariantType::AssetHandle: {
            AssetHandle handle{};
            (void)value.TryGetAssetHandle(handle);
            writer.UIntString(handle.guid);
            break;
        }
        case VariantType::StringName: {
            StringName name;
            if (value.TryGetStringName(name)) {
                writer.Quoted(name.View());
            } else {
                writer.Raw("null");
            }
            break;
        }
        case VariantType::String:
            writer.Quoted(value.AsStringView());
            break;
        case VariantType::Callable: {
            CallableRef callable{};
            (void)value.TryGetCallable(callable);
            writer.Raw("{\"target\": {\"worldKey\": ");
            writer.UIntString(callable.target.worldKey);
            writer.Raw(", \"index\": ");
            writer.UInt(callable.target.handle.index);
            writer.Raw(", \"generation\": ");
            writer.UInt(callable.target.handle.generation);
            writer.Raw("}, \"methodId\": ");
            writer.UInt(callable.methodId);
            writer.Raw(", \"scriptSlot\": ");
            writer.UInt(callable.scriptSlot);
            writer.Raw("}");
            break;
        }
        case VariantType::Array:
        case VariantType::Dictionary:
            writer.Raw("null");
            break;
    }
    writer.Raw("}");
}

void WriteParameterArray(JsonWriter& writer, const Array<ParameterInfo>& parameters, int depth) noexcept {
    writer.Raw("[");
    for (size_t i = 0; i < parameters.Size(); ++i) {
        const ParameterInfo& parameter = *parameters.TryGet(i);
        if (i != 0) {
            writer.Raw(",");
        }
        writer.Raw("\n");
        writer.Indent(depth + 1);
        writer.Raw("{\n");
        writer.Indent(depth + 2);
        writer.Raw("\"name\": ");
        writer.Quoted(parameter.name.View());
        writer.Raw(",\n");
        writer.Indent(depth + 2);
        writer.Raw("\"type\": \"");
        writer.Raw(VariantTypeName(parameter.variantType));
        writer.Raw("\",\n");
        writer.Indent(depth + 2);
        writer.Raw("\"exactTypeGuid\": ");
        writer.UIntString(parameter.exactTypeGuid);
        writer.Raw(",\n");
        writer.Indent(depth + 2);
        writer.Raw("\"enumTypeGuid\": ");
        writer.UIntString(parameter.enumTypeGuid);
        writer.Raw(",\n");
        writer.Indent(depth + 2);
        writer.Raw("\"mutableRef\": ");
        writer.Raw(parameter.isMutableRef ? "true" : "false");
        writer.Raw(",\n");
        writer.Indent(depth + 2);
        writer.Raw("\"hasDefault\": ");
        writer.Raw(parameter.hasDefaultValue ? "true" : "false");
        writer.Raw(",\n");
        writer.Indent(depth + 2);
        writer.Raw("\"defaultValue\": ");
        if (parameter.hasDefaultValue) {
            WriteDefaultValue(writer, parameter.defaultValue);
        } else {
            writer.Raw("null");
        }
        writer.Raw("\n");
        writer.Indent(depth + 1);
        writer.Raw("}");
    }
    if (parameters.Size() != 0) {
        writer.Raw("\n");
        writer.Indent(depth);
    }
    writer.Raw("]");
}

void WritePropertyFlags(JsonWriter& writer, PropertyFlags flags) noexcept {
    struct FlagName {
        PropertyFlags flag;
        const char* name;
    };
    static constexpr FlagName kFlags[] = {
        {PropertyFlags::Readable, "Readable"},     {PropertyFlags::Writable, "Writable"},
        {PropertyFlags::Export, "Export"},         {PropertyFlags::Observe, "Observe"},
        {PropertyFlags::Transient, "Transient"},   {PropertyFlags::Save, "Save"},
        {PropertyFlags::Replicated, "Replicated"}, {PropertyFlags::Animatable, "Animatable"},
    };
    writer.Raw("[");
    bool first = true;
    for (size_t i = 0; i < sizeof(kFlags) / sizeof(kFlags[0]); ++i) {
        if (!HasFlag(flags, kFlags[i].flag)) {
            continue;
        }
        if (!first) {
            writer.Raw(", ");
        }
        writer.Raw("\"");
        writer.Raw(kFlags[i].name);
        writer.Raw("\"");
        first = false;
    }
    writer.Raw("]");
}

[[nodiscard]] bool LessProperty(const PropertyInfo* left, const PropertyInfo* right) noexcept {
    return left->stableFieldId < right->stableFieldId;
}

[[nodiscard]] bool LessMethod(const MethodInfo* left, const MethodInfo* right) noexcept {
    int nameOrder = CompareStringView(left->name.View(), right->name.View());
    if (nameOrder != 0) {
        return nameOrder < 0;
    }
    const size_t common = left->parameters.Size() < right->parameters.Size() ? left->parameters.Size()
                                                                             : right->parameters.Size();
    for (size_t i = 0; i < common; ++i) {
        const int typeOrder = CompareStringView(
                VariantTypeName(left->parameters.TryGet(i)->variantType),
                VariantTypeName(right->parameters.TryGet(i)->variantType));
        if (typeOrder != 0) {
            return typeOrder < 0;
        }
    }
    if (left->parameters.Size() != right->parameters.Size()) {
        return left->parameters.Size() < right->parameters.Size();
    }
    const int retOrder = CompareStringView(VariantTypeName(left->returnType), VariantTypeName(right->returnType));
    if (retOrder != 0) {
        return retOrder < 0;
    }
    if (left->returnTypeGuid != right->returnTypeGuid) {
        return left->returnTypeGuid < right->returnTypeGuid;
    }
    for (size_t i = 0; i < common; ++i) {
        const ParameterInfo* lp = left->parameters.TryGet(i);
        const ParameterInfo* rp = right->parameters.TryGet(i);
        if (lp->exactTypeGuid != rp->exactTypeGuid) {
            return lp->exactTypeGuid < rp->exactTypeGuid;
        }
        if (lp->enumTypeGuid != rp->enumTypeGuid) {
            return lp->enumTypeGuid < rp->enumTypeGuid;
        }
    }
    return false;
}

[[nodiscard]] bool LessSignal(const SignalInfo* left, const SignalInfo* right) noexcept {
    return CompareStringView(left->name.View(), right->name.View()) < 0;
}

template <typename T, typename LessFn>
void SortPointers(Array<const T*>& values, LessFn less) noexcept {
    for (size_t i = 1; i < values.Size(); ++i) {
        const T* current = *values.TryGet(i);
        size_t j = i;
        while (j > 0 && less(current, *values.TryGet(j - 1))) {
            *values.TryGet(j) = *values.TryGet(j - 1);
            --j;
        }
        *values.TryGet(j) = current;
    }
}

[[nodiscard]] bool LessEnumValue(const EnumValueInfo* left, const EnumValueInfo* right) noexcept {
    if (left->value != right->value) {
        return left->value < right->value;
    }
    return CompareStringView(left->name.View(), right->name.View()) < 0;
}

} // namespace

Result<String> ClassDB::ExportApiSchemaJson() const noexcept {
    if (!m_allocator.IsValid()) {
        return Result<String>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "ClassDB has no allocator"));
    }
    const AllocatorContext allocator = Allocator();
    String output(allocator);
    JsonWriter writer(output);

    Array<const EnumInfo*> enums(allocator);
    Array<const TypeInfo*> types(allocator);
    if (!enums.Reserve(EnumCount()) || !types.Reserve(TypeCount())) {
        return Result<String>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "schema sort allocation failed"));
    }
    for (size_t i = 0; i < EnumCount(); ++i) {
        if (!enums.TryPushBack(EnumAt(i))) {
            return Result<String>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "schema sort append failed"));
        }
    }
    for (size_t i = 0; i < TypeCount(); ++i) {
        if (!types.TryPushBack(TypeAt(i))) {
            return Result<String>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "schema sort append failed"));
        }
    }
    for (size_t i = 1; i < enums.Size(); ++i) {
        const EnumInfo* current = *enums.TryGet(i);
        size_t j = i;
        while (j > 0 && current->enumGuid < (*enums.TryGet(j - 1))->enumGuid) {
            *enums.TryGet(j) = *enums.TryGet(j - 1);
            --j;
        }
        *enums.TryGet(j) = current;
    }
    for (size_t i = 1; i < types.Size(); ++i) {
        const TypeInfo* current = *types.TryGet(i);
        size_t j = i;
        while (j > 0 && current->typeGuid < (*types.TryGet(j - 1))->typeGuid) {
            *types.TryGet(j) = *types.TryGet(j - 1);
            --j;
        }
        *types.TryGet(j) = current;
    }

    writer.Raw("{\n");
    writer.Raw("  \"schemaVersion\": ");
    writer.UInt(kApiSchemaVersion);
    writer.Raw(",\n");
    writer.Raw("  \"abi\": {\n");
    writer.Raw("    \"major\": ");
    writer.UInt(kReflectionAbiMajor);
    writer.Raw(",\n");
    writer.Raw("    \"minor\": ");
    writer.UInt(kReflectionAbiMinor);
    writer.Raw("\n  },\n");
    writer.Raw("  \"enums\": [");
    for (size_t i = 0; i < enums.Size(); ++i) {
        const EnumInfo* enumInfo = *enums.TryGet(i);
        writer.Raw(i == 0 ? "\n" : ",\n");
        writer.Raw("    {\n");
        writer.Raw("      \"guid\": ");
        writer.UIntString(enumInfo->enumGuid);
        writer.Raw(",\n");
        writer.Raw("      \"name\": ");
        writer.Quoted(enumInfo->name.View());
        writer.Raw(",\n");
        writer.Raw("      \"values\": [");
        Array<const EnumValueInfo*> values(allocator);
        if (!values.Reserve(enumInfo->values.Size())) {
            return Result<String>::Failure(
                    MakeSchemaError(ErrorCode::OutOfMemory, "enum value sort allocation failed"));
        }
        for (size_t v = 0; v < enumInfo->values.Size(); ++v) {
            if (!values.TryPushBack(enumInfo->values.TryGet(v))) {
                return Result<String>::Failure(
                        MakeSchemaError(ErrorCode::OutOfMemory, "enum value sort append failed"));
            }
        }
        SortPointers(values, LessEnumValue);
        for (size_t v = 0; v < values.Size(); ++v) {
            const EnumValueInfo* value = *values.TryGet(v);
            writer.Raw(v == 0 ? "\n" : ",\n");
            writer.Raw("        {\n");
            writer.Raw("          \"name\": ");
            writer.Quoted(value->name.View());
            writer.Raw(",\n");
            writer.Raw("          \"value\": ");
            writer.IntString(value->value);
            writer.Raw("\n");
            writer.Raw("        }");
        }
        if (values.Size() != 0) {
            writer.Raw("\n      ");
        }
        writer.Raw("]\n");
        writer.Raw("    }");
    }
    if (enums.Size() != 0) {
        writer.Raw("\n  ");
    }
    writer.Raw("],\n");
    writer.Raw("  \"types\": [");
    for (size_t i = 0; i < types.Size(); ++i) {
        const TypeInfo* type = *types.TryGet(i);
        writer.Raw(i == 0 ? "\n" : ",\n");
        writer.Raw("    {\n");
        writer.Raw("      \"guid\": ");
        writer.UIntString(type->typeGuid);
        writer.Raw(",\n");
        writer.Raw("      \"name\": ");
        writer.Quoted(type->name.View());
        writer.Raw(",\n");
        writer.Raw("      \"schemaVersion\": ");
        writer.UInt(type->schemaVersion);
        writer.Raw(",\n");
        writer.Raw("      \"semanticVersion\": {\n");
        writer.Raw("        \"major\": ");
        writer.UInt(type->semanticVersion.major);
        writer.Raw(",\n");
        writer.Raw("        \"minor\": ");
        writer.UInt(type->semanticVersion.minor);
        writer.Raw(",\n");
        writer.Raw("        \"patch\": ");
        writer.UInt(type->semanticVersion.patch);
        writer.Raw("\n      },\n");
        writer.Raw("      \"compatibilityPolicy\": ");
        writer.Quoted(StringView(CompatibilityPolicyName(type->compatibilityPolicy)));
        writer.Raw(",\n");
        writer.Raw("      \"size\": ");
        writer.UInt(type->size);
        writer.Raw(",\n");
        writer.Raw("      \"alignment\": ");
        writer.UInt(type->alignment);
        writer.Raw(",\n");
        writer.Raw("      \"triviallyRelocatable\": ");
        writer.Raw(type->isTriviallyRelocatable ? "true" : "false");
        writer.Raw(",\n");

        writer.Raw("      \"properties\": [");
        Array<const PropertyInfo*> properties(allocator);
        if (!properties.Reserve(type->properties.Size())) {
            return Result<String>::Failure(
                    MakeSchemaError(ErrorCode::OutOfMemory, "property sort allocation failed"));
        }
        for (size_t p = 0; p < type->properties.Size(); ++p) {
            if (!properties.TryPushBack(type->properties.TryGet(p))) {
                return Result<String>::Failure(
                        MakeSchemaError(ErrorCode::OutOfMemory, "property sort append failed"));
            }
        }
        SortPointers(properties, LessProperty);
        for (size_t p = 0; p < properties.Size(); ++p) {
            const PropertyInfo* property = *properties.TryGet(p);
            writer.Raw(p == 0 ? "\n" : ",\n");
            writer.Raw("        {\n");
            writer.Raw("          \"stableFieldId\": ");
            writer.UIntString(property->stableFieldId);
            writer.Raw(",\n");
            writer.Raw("          \"name\": ");
            writer.Quoted(property->name.View());
            writer.Raw(",\n");
            writer.Raw("          \"type\": \"");
            writer.Raw(VariantTypeName(property->variantType));
            writer.Raw("\",\n");
            writer.Raw("          \"exactTypeGuid\": ");
            writer.UIntString(property->exactTypeGuid);
            writer.Raw(",\n");
            writer.Raw("          \"flags\": ");
            WritePropertyFlags(writer, property->flags);
            writer.Raw(",\n");
            writer.Raw("          \"defaultValue\": ");
            WriteDefaultValue(writer, property->defaultValue);
            writer.Raw(",\n");
            writer.Raw("          \"deprecated\": ");
            writer.Raw(property->evolution.isDeprecated ? "true" : "false");
            writer.Raw(",\n");
            writer.Raw("          \"introducedInVersion\": ");
            writer.UInt(property->evolution.introducedInVersion);
            writer.Raw(",\n");
            writer.Raw("          \"deprecatedInVersion\": ");
            writer.UInt(property->evolution.deprecatedInVersion);
            writer.Raw(",\n");
            writer.Raw("          \"deprecationMessage\": ");
            writer.Quoted(property->evolution.deprecationMessage.IsValid()
                                  ? property->evolution.deprecationMessage.View()
                                  : StringView());
            writer.Raw(",\n");
            writer.Raw("          \"aliases\": [");
            if (property->evolution.aliasCount != 0) {
                StringView sortedAliases[kMaxPropertyAliases]{};
                const uint32_t count = property->evolution.aliasCount <= kMaxPropertyAliases
                                               ? property->evolution.aliasCount
                                               : kMaxPropertyAliases;
                for (uint32_t a = 0; a < count; ++a) {
                    sortedAliases[a] = property->evolution.aliases[a].View();
                }
                for (uint32_t a = 1; a < count; ++a) {
                    const StringView cur = sortedAliases[a];
                    uint32_t j = a;
                    while (j > 0 && CompareStringView(cur, sortedAliases[j - 1]) < 0) {
                        sortedAliases[j] = sortedAliases[j - 1];
                        --j;
                    }
                    sortedAliases[j] = cur;
                }
                for (uint32_t a = 0; a < count; ++a) {
                    if (a != 0) {
                        writer.Raw(", ");
                    }
                    writer.Quoted(sortedAliases[a]);
                }
            }
            writer.Raw("]\n");
            writer.Raw("        }");
        }
        if (properties.Size() != 0) {
            writer.Raw("\n      ");
        }
        writer.Raw("],\n");

        writer.Raw("      \"methods\": [");
        Array<const MethodInfo*> methods(allocator);
        if (!methods.Reserve(type->methods.Size())) {
            return Result<String>::Failure(
                    MakeSchemaError(ErrorCode::OutOfMemory, "method sort allocation failed"));
        }
        for (size_t m = 0; m < type->methods.Size(); ++m) {
            if (!methods.TryPushBack(type->methods.TryGet(m))) {
                return Result<String>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "method sort append failed"));
            }
        }
        SortPointers(methods, LessMethod);
        for (size_t m = 0; m < methods.Size(); ++m) {
            const MethodInfo* method = *methods.TryGet(m);
            writer.Raw(m == 0 ? "\n" : ",\n");
            writer.Raw("        {\n");
            writer.Raw("          \"name\": ");
            writer.Quoted(method->name.View());
            writer.Raw(",\n");
            writer.Raw("          \"returnType\": \"");
            writer.Raw(VariantTypeName(method->returnType));
            writer.Raw("\",\n");
            writer.Raw("          \"returnTypeGuid\": ");
            writer.UIntString(method->returnTypeGuid);
            writer.Raw(",\n");
            writer.Raw("          \"hasSideEffects\": ");
            writer.Raw(method->hasSideEffects ? "true" : "false");
            writer.Raw(",\n");
            writer.Raw("          \"parameters\": ");
            WriteParameterArray(writer, method->parameters, 5);
            writer.Raw("\n");
            writer.Raw("        }");
        }
        if (methods.Size() != 0) {
            writer.Raw("\n      ");
        }
        writer.Raw("],\n");

        writer.Raw("      \"signals\": [");
        Array<const SignalInfo*> signals(allocator);
        if (!signals.Reserve(type->signals.Size())) {
            return Result<String>::Failure(
                    MakeSchemaError(ErrorCode::OutOfMemory, "signal sort allocation failed"));
        }
        for (size_t s = 0; s < type->signals.Size(); ++s) {
            if (!signals.TryPushBack(type->signals.TryGet(s))) {
                return Result<String>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "signal sort append failed"));
            }
        }
        SortPointers(signals, LessSignal);
        for (size_t s = 0; s < signals.Size(); ++s) {
            const SignalInfo* signal = *signals.TryGet(s);
            writer.Raw(s == 0 ? "\n" : ",\n");
            writer.Raw("        {\n");
            writer.Raw("          \"name\": ");
            writer.Quoted(signal->name.View());
            writer.Raw(",\n");
            writer.Raw("          \"parameters\": ");
            WriteParameterArray(writer, signal->payloadFields, 5);
            writer.Raw("\n");
            writer.Raw("        }");
        }
        if (signals.Size() != 0) {
            writer.Raw("\n      ");
        }
        writer.Raw("],\n");

        writer.Raw("      \"tombstoneFieldIds\": [");
        if (type->tombstoneFieldIds.Size() != 0) {
            Array<uint64_t> tombstones(allocator);
            if (!tombstones.Reserve(type->tombstoneFieldIds.Size())) {
                return Result<String>::Failure(
                        MakeSchemaError(ErrorCode::OutOfMemory, "tombstone sort allocation failed"));
            }
            for (size_t tb = 0; tb < type->tombstoneFieldIds.Size(); ++tb) {
                if (!tombstones.TryPushBack(*type->tombstoneFieldIds.TryGet(tb))) {
                    return Result<String>::Failure(
                            MakeSchemaError(ErrorCode::OutOfMemory, "tombstone sort append failed"));
                }
            }
            for (size_t tb = 1; tb < tombstones.Size(); ++tb) {
                const uint64_t cur = *tombstones.TryGet(tb);
                size_t j = tb;
                while (j > 0 && cur < *tombstones.TryGet(j - 1)) {
                    *tombstones.TryGet(j) = *tombstones.TryGet(j - 1);
                    --j;
                }
                *tombstones.TryGet(j) = cur;
            }
            for (size_t tb = 0; tb < tombstones.Size(); ++tb) {
                if (tb != 0) {
                    writer.Raw(", ");
                }
                writer.UIntString(*tombstones.TryGet(tb));
            }
        }
        writer.Raw("]\n");
        writer.Raw("    }");
    }
    if (types.Size() != 0) {
        writer.Raw("\n  ");
    }
    writer.Raw("]\n");
    writer.Raw("}\n");
    if (writer.nonFinite) {
        return Result<String>::Failure(MakeSchemaError(ErrorCode::InvalidArgument, "non-finite float in schema default"));
    }
    if (!writer.ok) {
        return Result<String>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "schema JSON allocation failed"));
    }
    return Result<String>::Success(std::move(output));
}

Result<void> ValidateReflectionAbi(uint32_t schemaVersion, uint32_t abiMajor, uint32_t abiMinor) noexcept {
    if (schemaVersion != kApiSchemaVersion) {
        return Result<void>::Failure(Error{ErrorCode::VersionMismatch, StringView("Reflection.ClassDB"),
                                           StringView("unsupported API schemaVersion"), schemaVersion});
    }
    if (abiMajor != kReflectionAbiMajor) {
        return Result<void>::Failure(Error{ErrorCode::VersionMismatch, StringView("Reflection.ClassDB"),
                                           StringView("incompatible reflection ABI major version"), abiMajor});
    }
    if (abiMinor > kReflectionAbiMinor) {
        return Result<void>::Failure(Error{ErrorCode::VersionMismatch, StringView("Reflection.ClassDB"),
                                           StringView("reflection ABI minor newer than runtime"), abiMinor});
    }
    return Result<void>::Success();
}

Result<uint64_t> ClassDB::ComputeSchemaHash() const noexcept {
    const Result<String> exported = ExportApiSchemaJson();
    if (exported.IsErr()) {
        return Result<uint64_t>::Failure(exported.GetError());
    }
    return Result<uint64_t>::Success(Fnv1a64(exported.Value().View()));
}

Result<void> ClassDB::CheckCompatibilityDetailed(const ClassDB& baseline,
                                                 CompatibilityIssue& outFirstIssue) const noexcept {
    outFirstIssue = CompatibilityIssue{};

    auto fail = [&](CompatibilityIssue::Kind kind, ErrorCode code, TypeGUID ownerGuid, uint64_t stableFieldId,
                    uint32_t detailPosition, StringView ownerName, StringView memberName,
                    const char* reason) noexcept -> Result<void> {
        outFirstIssue.kind = kind;
        outFirstIssue.code = code;
        outFirstIssue.ownerGuid = ownerGuid;
        outFirstIssue.stableFieldId = stableFieldId;
        outFirstIssue.detailPosition = detailPosition;
        outFirstIssue.ownerName = ownerName;
        outFirstIssue.memberName = memberName;
        outFirstIssue.reason = StringView(reason);
        return Result<void>::Failure(
                Error{code, StringView("Reflection.ClassDB"), StringView(reason), detailPosition});
    };

    // 1. Validate every baseline enum in canonical enumGuid ascending order (zero allocations).
    uint64_t prevEnumGuid = 0;
    for (size_t eStep = 0; eStep < baseline.EnumCount(); ++eStep) {
        const EnumInfo* baseEnum = nullptr;
        for (size_t i = 0; i < baseline.EnumCount(); ++i) {
            const EnumInfo* cand = baseline.EnumAt(i);
            if (cand->enumGuid > prevEnumGuid && (baseEnum == nullptr || cand->enumGuid < baseEnum->enumGuid)) {
                baseEnum = cand;
            }
        }
        if (baseEnum == nullptr) {
            break;
        }
        prevEnumGuid = baseEnum->enumGuid;

        const EnumInfo* curEnum = FindEnumByGuid(baseEnum->enumGuid);
        if (curEnum == nullptr) {
            return fail(CompatibilityIssue::Kind::EnumRemoved, ErrorCode::IncompatibleContent, baseEnum->enumGuid, 0, 0,
                        baseEnum->name.View(), StringView(), "baseline enum GUID removed");
        }
        if (curEnum->name.View() != baseEnum->name.View()) {
            return fail(CompatibilityIssue::Kind::EnumRenamed, ErrorCode::IncompatibleContent, baseEnum->enumGuid, 0, 0,
                        baseEnum->name.View(), curEnum->name.View(), "enum name changed for existing GUID");
        }
        const EnumValueInfo* prevVal = nullptr;
        for (size_t vStep = 0; vStep < baseEnum->values.Size(); ++vStep) {
            const EnumValueInfo* baseVal = nullptr;
            for (size_t i = 0; i < baseEnum->values.Size(); ++i) {
                const EnumValueInfo* cand = baseEnum->values.TryGet(i);
                if (prevVal != nullptr && !LessEnumValue(prevVal, cand)) {
                    continue;
                }
                if (baseVal == nullptr || LessEnumValue(cand, baseVal)) {
                    baseVal = cand;
                }
            }
            if (baseVal == nullptr) {
                break;
            }
            prevVal = baseVal;

            bool matched = false;
            for (size_t cv = 0; cv < curEnum->values.Size(); ++cv) {
                const EnumValueInfo* curVal = curEnum->values.TryGet(cv);
                if (curVal->name.View() == baseVal->name.View()) {
                    if (curVal->value != baseVal->value) {
                        return fail(CompatibilityIssue::Kind::EnumValueChanged, ErrorCode::IncompatibleContent,
                                    baseEnum->enumGuid, 0, static_cast<uint32_t>(vStep), baseEnum->name.View(),
                                    baseVal->name.View(), "enum numeric value changed for existing member");
                    }
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                return fail(CompatibilityIssue::Kind::EnumValueRemoved, ErrorCode::IncompatibleContent,
                            baseEnum->enumGuid, 0, static_cast<uint32_t>(vStep), baseEnum->name.View(),
                            baseVal->name.View(), "baseline enum value removed");
            }
        }
    }

    // 2. Validate every baseline type, property, tombstone, method, and signal in canonical order.
    uint64_t prevTypeGuid = 0;
    for (size_t tStep = 0; tStep < baseline.TypeCount(); ++tStep) {
        const TypeInfo* baseType = nullptr;
        for (size_t i = 0; i < baseline.TypeCount(); ++i) {
            const TypeInfo* cand = baseline.TypeAt(i);
            if (cand->typeGuid > prevTypeGuid && (baseType == nullptr || cand->typeGuid < baseType->typeGuid)) {
                baseType = cand;
            }
        }
        if (baseType == nullptr) {
            break;
        }
        prevTypeGuid = baseType->typeGuid;

        const TypeInfo* curType = FindByGuid(baseType->typeGuid);
        if (curType == nullptr) {
            return fail(CompatibilityIssue::Kind::TypeRemoved, ErrorCode::IncompatibleContent, baseType->typeGuid, 0, 0,
                        baseType->name.View(), StringView(), "baseline type GUID removed");
        }
        if (curType->schemaVersion < baseType->schemaVersion) {
            return fail(CompatibilityIssue::Kind::SchemaVersionDowngrade, ErrorCode::VersionMismatch,
                        baseType->typeGuid, 0, curType->schemaVersion, baseType->name.View(), StringView(),
                        "type schemaVersion downgrade rejected");
        }
        if (curType->semanticVersion < baseType->semanticVersion) {
            return fail(CompatibilityIssue::Kind::SemanticVersionDowngrade, ErrorCode::VersionMismatch,
                        baseType->typeGuid, 0, curType->semanticVersion.major, baseType->name.View(), StringView(),
                        "type semanticVersion downgrade rejected");
        }
        if (curType->name.View() != baseType->name.View()) {
            return fail(CompatibilityIssue::Kind::TypeRenamed, ErrorCode::IncompatibleContent, baseType->typeGuid, 0, 0,
                        baseType->name.View(), curType->name.View(), "type name changed for existing GUID");
        }

        // Concrete layout stability check (size, alignment, isTriviallyRelocatable).
        // Schema-only types with size==0 / alignment==0 are not falsely flagged.
        if (curType->size != 0 && curType->alignment != 0 && (curType->size % curType->alignment) != 0) {
            return fail(CompatibilityIssue::Kind::TypeLayoutIncompatible, ErrorCode::InvalidAlignment,
                        baseType->typeGuid, 0, curType->size, baseType->name.View(), StringView(),
                        "type size is not a multiple of alignment");
        }
        const bool bothHaveSize = (baseType->size != 0 && curType->size != 0);
        const bool bothHaveAlign = (baseType->alignment != 0 && curType->alignment != 0);
        const bool versionUnchanged =
                (curType->schemaVersion == baseType->schemaVersion &&
                 curType->semanticVersion == baseType->semanticVersion);
        if (bothHaveAlign && curType->alignment != baseType->alignment) {
            return fail(CompatibilityIssue::Kind::TypeLayoutIncompatible, ErrorCode::IncompatibleContent,
                        baseType->typeGuid, 0, curType->alignment, baseType->name.View(), StringView(),
                        "type layout alignment changed for existing GUID");
        }
        if (bothHaveSize && curType->size < baseType->size) {
            return fail(CompatibilityIssue::Kind::TypeLayoutIncompatible, ErrorCode::IncompatibleContent,
                        baseType->typeGuid, 0, curType->size, baseType->name.View(), StringView(),
                        "type layout size shrunk for existing GUID");
        }
        if (bothHaveSize && versionUnchanged && curType->size != baseType->size) {
            return fail(CompatibilityIssue::Kind::TypeLayoutIncompatible, ErrorCode::IncompatibleContent,
                        baseType->typeGuid, 0, curType->size, baseType->name.View(), StringView(),
                        "type layout size changed without schema version bump");
        }
        if (bothHaveSize && baseType->isTriviallyRelocatable && !curType->isTriviallyRelocatable) {
            return fail(CompatibilityIssue::Kind::TypeLayoutIncompatible, ErrorCode::IncompatibleContent,
                        baseType->typeGuid, 0, 0, baseType->name.View(), StringView(),
                        "type lost trivial relocatability for existing GUID");
        }
        if (bothHaveSize && versionUnchanged && curType->isTriviallyRelocatable != baseType->isTriviallyRelocatable) {
            return fail(CompatibilityIssue::Kind::TypeLayoutIncompatible, ErrorCode::IncompatibleContent,
                        baseType->typeGuid, 0, 0, baseType->name.View(), StringView(),
                        "type trivial relocatability changed without schema version bump");
        }

        // Properties: matched by stableFieldId in ascending stableFieldId order.
        uint64_t prevFieldId = 0;
        for (size_t pStep = 0; pStep < baseType->properties.Size(); ++pStep) {
            const PropertyInfo* baseProp = nullptr;
            for (size_t i = 0; i < baseType->properties.Size(); ++i) {
                const PropertyInfo* cand = baseType->properties.TryGet(i);
                if (cand->stableFieldId > prevFieldId &&
                    (baseProp == nullptr || cand->stableFieldId < baseProp->stableFieldId)) {
                    baseProp = cand;
                }
            }
            if (baseProp == nullptr) {
                break;
            }
            prevFieldId = baseProp->stableFieldId;

            const PropertyInfo* curProp = FindProperty(curType->typeId, baseProp->stableFieldId);
            if (curProp == nullptr) {
                return fail(CompatibilityIssue::Kind::PropertyRemoved, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(), "baseline property stableFieldId removed");
            }
            if (curProp->variantType != baseProp->variantType || curProp->exactTypeGuid != baseProp->exactTypeGuid) {
                const bool narrowed = IsNarrowingPropertyTypeChange(baseProp->variantType, baseProp->exactTypeGuid,
                                                                    curProp->variantType, curProp->exactTypeGuid);
                return fail(narrowed ? CompatibilityIssue::Kind::PropertyTypeNarrowed
                                     : CompatibilityIssue::Kind::PropertyTypeChanged,
                            ErrorCode::IncompatibleContent, baseType->typeGuid, baseProp->stableFieldId,
                            static_cast<uint32_t>(pStep), baseType->name.View(), baseProp->name.View(),
                            narrowed ? "property type narrowed for existing stableFieldId"
                                     : "property type changed for existing stableFieldId");
            }
            if (HasFlag(baseProp->flags, PropertyFlags::Save) && !HasFlag(curProp->flags, PropertyFlags::Save)) {
                return fail(CompatibilityIssue::Kind::PropertySaveFlagLost, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(), "persisted property lost Save flag");
            }
            if (HasFlag(baseProp->flags, PropertyFlags::Observe) && !HasFlag(curProp->flags, PropertyFlags::Observe)) {
                return fail(CompatibilityIssue::Kind::PropertyObserveFlagLost, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(), "observed property lost Observe flag");
            }
            if (HasFlag(baseProp->flags, PropertyFlags::Export) && !HasFlag(curProp->flags, PropertyFlags::Export)) {
                return fail(CompatibilityIssue::Kind::PropertyExportFlagLost, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(), "exported property lost Export flag");
            }
            if (HasFlag(baseProp->flags, PropertyFlags::Writable) &&
                !HasFlag(curProp->flags, PropertyFlags::Writable)) {
                return fail(CompatibilityIssue::Kind::PropertyWritableFlagLost, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(), "writable property lost Writable flag");
            }
            if (HasFlag(baseProp->flags, PropertyFlags::Readable) &&
                !HasFlag(curProp->flags, PropertyFlags::Readable)) {
                return fail(CompatibilityIssue::Kind::PropertyReadableFlagLost, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(), "readable property lost Readable flag");
            }
            if (HasFlag(baseProp->flags, PropertyFlags::Animatable) &&
                !HasFlag(curProp->flags, PropertyFlags::Animatable)) {
                return fail(CompatibilityIssue::Kind::PropertyAnimatableFlagLost, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(), "animated property lost Animatable flag");
            }
            if (HasFlag(baseProp->flags, PropertyFlags::Replicated) &&
                !HasFlag(curProp->flags, PropertyFlags::Replicated)) {
                return fail(CompatibilityIssue::Kind::PropertyReplicatedFlagLost, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(), "replicated property lost Replicated flag");
            }
            if ((curType->compatibilityPolicy == CompatibilityPolicy::StrictAliasRequired ||
                 baseType->compatibilityPolicy == CompatibilityPolicy::StrictAliasRequired) &&
                curProp->name.View() != baseProp->name.View() &&
                !curProp->evolution.HasAlias(baseProp->name.View())) {
                return fail(CompatibilityIssue::Kind::PropertyRenamedWithoutAlias, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(),
                            "property renamed without recording previous name as alias");
            }
        }

        // Tombstones: every baseline tombstoned stableFieldId must stay tombstoned and never be reused.
        uint64_t prevTombId = 0;
        for (size_t tbStep = 0; tbStep < baseType->tombstoneFieldIds.Size(); ++tbStep) {
            uint64_t tombId = 0;
            for (size_t i = 0; i < baseType->tombstoneFieldIds.Size(); ++i) {
                const uint64_t cand = *baseType->tombstoneFieldIds.TryGet(i);
                if (cand > prevTombId && (tombId == 0 || cand < tombId)) {
                    tombId = cand;
                }
            }
            if (tombId == 0) {
                break;
            }
            prevTombId = tombId;

            if (const PropertyInfo* reused = FindProperty(curType->typeId, tombId); reused != nullptr) {
                return fail(CompatibilityIssue::Kind::TombstoneReused, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, tombId, static_cast<uint32_t>(tbStep), baseType->name.View(),
                            reused->name.View(), "baseline tombstoned stableFieldId reused by active property");
            }
            if (!IsTombstoneFieldId(curType->typeId, tombId)) {
                return fail(CompatibilityIssue::Kind::TombstoneDropped, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, tombId, static_cast<uint32_t>(tbStep), baseType->name.View(),
                            StringView(), "baseline tombstoned stableFieldId dropped");
            }
        }

        // Methods: canonical LessMethod order.
        const MethodInfo* prevMethod = nullptr;
        for (size_t mStep = 0; mStep < baseType->methods.Size(); ++mStep) {
            const MethodInfo* baseMethod = nullptr;
            for (size_t i = 0; i < baseType->methods.Size(); ++i) {
                const MethodInfo* cand = baseType->methods.TryGet(i);
                if (prevMethod != nullptr && !LessMethod(prevMethod, cand)) {
                    continue;
                }
                if (baseMethod == nullptr || LessMethod(cand, baseMethod)) {
                    baseMethod = cand;
                }
            }
            if (baseMethod == nullptr) {
                break;
            }
            prevMethod = baseMethod;

            bool foundCompatible = false;
            for (size_t cm = 0; cm < curType->methods.Size(); ++cm) {
                const MethodInfo* curMethod = curType->methods.TryGet(cm);
                if (curMethod->name.View() != baseMethod->name.View() ||
                    curMethod->returnType != baseMethod->returnType ||
                    curMethod->returnTypeGuid != baseMethod->returnTypeGuid) {
                    continue;
                }
                if (curMethod->parameters.Size() < baseMethod->parameters.Size()) {
                    continue;
                }
                bool paramsOk = true;
                for (size_t pi = 0; pi < baseMethod->parameters.Size(); ++pi) {
                    const ParameterInfo* bp = baseMethod->parameters.TryGet(pi);
                    const ParameterInfo* cp = curMethod->parameters.TryGet(pi);
                    if (cp->variantType != bp->variantType || cp->exactTypeGuid != bp->exactTypeGuid ||
                        cp->enumTypeGuid != bp->enumTypeGuid || cp->isMutableRef != bp->isMutableRef) {
                        paramsOk = false;
                        break;
                    }
                    if (bp->hasDefaultValue && !cp->hasDefaultValue) {
                        paramsOk = false;
                        break;
                    }
                }
                for (size_t pi = baseMethod->parameters.Size(); paramsOk && pi < curMethod->parameters.Size(); ++pi) {
                    if (!curMethod->parameters.TryGet(pi)->hasDefaultValue) {
                        paramsOk = false;
                        break;
                    }
                }
                if (paramsOk) {
                    foundCompatible = true;
                    break;
                }
            }
            if (!foundCompatible) {
                return fail(CompatibilityIssue::Kind::MethodIncompatible, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, 0, static_cast<uint32_t>(mStep), baseType->name.View(),
                            baseMethod->name.View(), "baseline method removed or signature broken");
            }
        }

        // Signals: canonical LessSignal order.
        const SignalInfo* prevSignal = nullptr;
        for (size_t sStep = 0; sStep < baseType->signals.Size(); ++sStep) {
            const SignalInfo* baseSig = nullptr;
            for (size_t i = 0; i < baseType->signals.Size(); ++i) {
                const SignalInfo* cand = baseType->signals.TryGet(i);
                if (prevSignal != nullptr && !LessSignal(prevSignal, cand)) {
                    continue;
                }
                if (baseSig == nullptr || LessSignal(cand, baseSig)) {
                    baseSig = cand;
                }
            }
            if (baseSig == nullptr) {
                break;
            }
            prevSignal = baseSig;

            bool foundSig = false;
            for (size_t cs = 0; cs < curType->signals.Size(); ++cs) {
                const SignalInfo* curSig = curType->signals.TryGet(cs);
                if (curSig->name.View() != baseSig->name.View()) {
                    continue;
                }
                if (curSig->payloadFields.Size() < baseSig->payloadFields.Size()) {
                    continue;
                }
                bool fieldsOk = true;
                for (size_t fi = 0; fi < baseSig->payloadFields.Size(); ++fi) {
                    const ParameterInfo* bf = baseSig->payloadFields.TryGet(fi);
                    const ParameterInfo* cf = curSig->payloadFields.TryGet(fi);
                    if (cf->variantType != bf->variantType || cf->exactTypeGuid != bf->exactTypeGuid ||
                        cf->enumTypeGuid != bf->enumTypeGuid) {
                        fieldsOk = false;
                        break;
                    }
                }
                if (fieldsOk) {
                    foundSig = true;
                    break;
                }
            }
            if (!foundSig) {
                return fail(CompatibilityIssue::Kind::SignalIncompatible, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, 0, static_cast<uint32_t>(sStep), baseType->name.View(),
                            baseSig->name.View(), "baseline signal removed or payload broken");
            }
        }
    }

    return Result<void>::Success();
}

Result<void> ClassDB::CheckCompatibilityWith(const ClassDB& baseline) const noexcept {
    CompatibilityIssue firstIssue{};
    return CheckCompatibilityDetailed(baseline, firstIssue);
}

Result<void> ClassDB::CheckLayoutCompatibilityWith(const ClassDB& baseline,
                                                   CompatibilityIssue& outFirstIssue) const noexcept {
    outFirstIssue = CompatibilityIssue{};

    auto fail = [&](ErrorCode code, TypeGUID ownerGuid, uint32_t detailPosition, StringView ownerName,
                    const char* reason) noexcept -> Result<void> {
        outFirstIssue.kind = CompatibilityIssue::Kind::TypeLayoutIncompatible;
        outFirstIssue.code = code;
        outFirstIssue.ownerGuid = ownerGuid;
        outFirstIssue.stableFieldId = 0;
        outFirstIssue.detailPosition = detailPosition;
        outFirstIssue.ownerName = ownerName;
        outFirstIssue.memberName = StringView();
        outFirstIssue.reason = StringView(reason);
        return Result<void>::Failure(
                Error{code, StringView("Reflection.ClassDB"), StringView(reason), detailPosition});
    };

    uint64_t prevTypeGuid = 0;
    for (size_t tStep = 0; tStep < baseline.TypeCount(); ++tStep) {
        const TypeInfo* baseType = nullptr;
        for (size_t i = 0; i < baseline.TypeCount(); ++i) {
            const TypeInfo* cand = baseline.TypeAt(i);
            if (cand->typeGuid > prevTypeGuid && (baseType == nullptr || cand->typeGuid < baseType->typeGuid)) {
                baseType = cand;
            }
        }
        if (baseType == nullptr) {
            break;
        }
        prevTypeGuid = baseType->typeGuid;

        const TypeInfo* curType = FindByGuid(baseType->typeGuid);
        if (curType == nullptr) {
            continue;
        }
        if (curType->alignment != 0 && !IsPowerOfTwo(curType->alignment)) {
            return fail(ErrorCode::InvalidAlignment, baseType->typeGuid, curType->alignment, baseType->name.View(),
                        "candidate type alignment is not a power of two");
        }
        if (curType->size != 0 && curType->alignment != 0 && (curType->size % curType->alignment) != 0) {
            return fail(ErrorCode::InvalidAlignment, baseType->typeGuid, curType->size, baseType->name.View(),
                        "candidate type size is not a multiple of alignment");
        }
        if (curType->size != baseType->size || curType->alignment != baseType->alignment ||
            curType->isTriviallyRelocatable != baseType->isTriviallyRelocatable) {
            return fail(ErrorCode::IncompatibleContent, baseType->typeGuid, curType->size, baseType->name.View(),
                        "type ABI layout (size/alignment/triviallyRelocatable) diverged from baseline");
        }
    }
    return Result<void>::Success();
}

namespace {

constexpr uint32_t kMaxJsonDepth = 32;

struct JsonCursor {
    const char* data = nullptr;
    size_t size = 0;
    size_t pos = 0;
    uint32_t depth = 0;
    Error error{};

    JsonCursor(StringView input) noexcept : data(input.Data()), size(input.Size()) {}

    [[nodiscard]] bool Fail(ErrorCode code, const char* message) noexcept {
        if (error.IsOk()) {
            error = Error{code, StringView("Reflection.SchemaImport"), StringView(message),
                          static_cast<uint32_t>(pos <= UINT32_MAX ? pos : UINT32_MAX)};
        }
        return false;
    }

    void SkipWhitespace() noexcept {
        while (pos < size) {
            const char c = data[pos];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos;
            } else {
                break;
            }
        }
    }

    [[nodiscard]] bool HasMore() const noexcept { return pos < size; }
    [[nodiscard]] char Peek() const noexcept { return pos < size ? data[pos] : '\0'; }

    [[nodiscard]] bool Consume(char expected) noexcept {
        SkipWhitespace();
        if (pos >= size || data[pos] != expected) {
            return Fail(ErrorCode::InvalidEncoding, "unexpected JSON token");
        }
        ++pos;
        return true;
    }

    [[nodiscard]] bool TryConsume(char expected) noexcept {
        SkipWhitespace();
        if (pos < size && data[pos] == expected) {
            ++pos;
            return true;
        }
        return false;
    }

    [[nodiscard]] bool ConsumeLiteral(const char* literal) noexcept {
        SkipWhitespace();
        const size_t len = strlen(literal);
        if (pos + len > size || memcmp(data + pos, literal, len) != 0) {
            return Fail(ErrorCode::InvalidEncoding, "unexpected JSON literal");
        }
        pos += len;
        return true;
    }

    [[nodiscard]] bool ParseBool(bool& out) noexcept {
        SkipWhitespace();
        if (pos + 4 <= size && memcmp(data + pos, "true", 4) == 0) {
            pos += 4;
            out = true;
            return true;
        }
        if (pos + 5 <= size && memcmp(data + pos, "false", 5) == 0) {
            pos += 5;
            out = false;
            return true;
        }
        return Fail(ErrorCode::InvalidEncoding, "expected JSON boolean");
    }

    [[nodiscard]] bool ParseNull() noexcept { return ConsumeLiteral("null"); }

    [[nodiscard]] static int HexDigit(char c) noexcept {
        if (c >= '0' && c <= '9') {
            return c - '0';
        }
        if (c >= 'a' && c <= 'f') {
            return 10 + (c - 'a');
        }
        if (c >= 'A' && c <= 'F') {
            return 10 + (c - 'A');
        }
        return -1;
    }

    [[nodiscard]] static bool AppendUtf8(String& out, uint32_t codePoint) noexcept {
        char buf[4];
        size_t len = 0;
        if (codePoint <= 0x7Fu) {
            buf[0] = static_cast<char>(codePoint);
            len = 1;
        } else if (codePoint <= 0x7FFu) {
            buf[0] = static_cast<char>(0xC0u | (codePoint >> 6));
            buf[1] = static_cast<char>(0x80u | (codePoint & 0x3Fu));
            len = 2;
        } else if (codePoint <= 0xFFFFu) {
            buf[0] = static_cast<char>(0xE0u | (codePoint >> 12));
            buf[1] = static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu));
            buf[2] = static_cast<char>(0x80u | (codePoint & 0x3Fu));
            len = 3;
        } else if (codePoint <= 0x10FFFFu) {
            buf[0] = static_cast<char>(0xF0u | (codePoint >> 18));
            buf[1] = static_cast<char>(0x80u | ((codePoint >> 12) & 0x3Fu));
            buf[2] = static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu));
            buf[3] = static_cast<char>(0x80u | (codePoint & 0x3Fu));
            len = 4;
        } else {
            return false;
        }
        return out.TryAppend(StringView(buf, len));
    }

    [[nodiscard]] bool ParseString(String& out) noexcept {
        out.Clear();
        if (!Consume('"')) {
            return false;
        }
        while (pos < size) {
            const unsigned char c = static_cast<unsigned char>(data[pos++]);
            if (c == '"') {
                return true;
            }
            if (c < 0x20u) {
                return Fail(ErrorCode::InvalidEncoding, "unescaped control character in JSON string");
            }
            if (c == '\\') {
                if (pos >= size) {
                    return Fail(ErrorCode::InvalidEncoding, "unterminated JSON escape");
                }
                const char esc = data[pos++];
                char decoded = '\0';
                switch (esc) {
                    case '"': decoded = '"'; break;
                    case '\\': decoded = '\\'; break;
                    case '/': decoded = '/'; break;
                    case 'b': decoded = '\b'; break;
                    case 'f': decoded = '\f'; break;
                    case 'n': decoded = '\n'; break;
                    case 'r': decoded = '\r'; break;
                    case 't': decoded = '\t'; break;
                    case 'u': {
                        if (pos + 4 > size) {
                            return Fail(ErrorCode::InvalidEncoding, "truncated \\u escape");
                        }
                        uint32_t cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            const int d = HexDigit(data[pos++]);
                            if (d < 0) {
                                return Fail(ErrorCode::InvalidEncoding, "invalid hex digit in \\u escape");
                            }
                            cp = (cp << 4) | static_cast<uint32_t>(d);
                        }
                        if (cp == 0u) {
                            return Fail(ErrorCode::InvalidEncoding, "embedded NUL \\u0000 escape rejected");
                        }
                        if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                            return Fail(ErrorCode::InvalidEncoding, "unpaired low UTF-16 surrogate in JSON string");
                        }
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (pos + 6 > size || data[pos] != '\\' || data[pos + 1] != 'u') {
                                return Fail(ErrorCode::InvalidEncoding, "unpaired high UTF-16 surrogate in JSON string");
                            }
                            pos += 2;
                            uint32_t low = 0;
                            for (int i = 0; i < 4; ++i) {
                                const int d = HexDigit(data[pos++]);
                                if (d < 0) {
                                    return Fail(ErrorCode::InvalidEncoding, "invalid hex digit in low surrogate");
                                }
                                low = (low << 4) | static_cast<uint32_t>(d);
                            }
                            if (low < 0xDC00u || low > 0xDFFFu) {
                                return Fail(ErrorCode::InvalidEncoding, "invalid low UTF-16 surrogate in JSON string");
                            }
                            cp = 0x10000u + (((cp - 0xD800u) << 10u) | (low - 0xDC00u));
                        }
                        if (!AppendUtf8(out, cp)) {
                            return Fail(ErrorCode::OutOfMemory, "string escape allocation failed");
                        }
                        continue;
                    }
                    default:
                        return Fail(ErrorCode::InvalidEncoding, "unknown JSON escape sequence");
                }
                if (!out.TryAppend(StringView(&decoded, 1))) {
                    return Fail(ErrorCode::OutOfMemory, "string allocation failed");
                }
            } else {
                const char raw = static_cast<char>(c);
                if (!out.TryAppend(StringView(&raw, 1))) {
                    return Fail(ErrorCode::OutOfMemory, "string allocation failed");
                }
            }
        }
        return Fail(ErrorCode::InvalidEncoding, "unterminated JSON string");
    }

    [[nodiscard]] static bool ParseDecimalUInt64(StringView text, uint64_t& out) noexcept {
        if (text.IsEmpty()) {
            return false;
        }
        uint64_t acc = 0;
        for (size_t i = 0; i < text.Size(); ++i) {
            const char c = text[i];
            if (c < '0' || c > '9') {
                return false;
            }
            const uint64_t digit = static_cast<uint64_t>(c - '0');
            if (acc > (UINT64_MAX - digit) / 10u) {
                return false;
            }
            acc = acc * 10u + digit;
        }
        out = acc;
        return true;
    }

    [[nodiscard]] static bool ParseDecimalInt64(StringView text, int64_t& out) noexcept {
        if (text.IsEmpty()) {
            return false;
        }
        bool negative = false;
        size_t i = 0;
        if (text[0] == '-') {
            negative = true;
            i = 1;
        } else if (text[0] == '+') {
            i = 1;
        }
        if (i >= text.Size()) {
            return false;
        }
        uint64_t acc = 0;
        const uint64_t limit = negative ? (static_cast<uint64_t>(INT64_MAX) + 1u) : static_cast<uint64_t>(INT64_MAX);
        for (; i < text.Size(); ++i) {
            const char c = text[i];
            if (c < '0' || c > '9') {
                return false;
            }
            const uint64_t digit = static_cast<uint64_t>(c - '0');
            if (acc > (limit - digit) / 10u) {
                return false;
            }
            acc = acc * 10u + digit;
        }
        if (negative) {
            out = (acc == static_cast<uint64_t>(INT64_MAX) + 1u) ? INT64_MIN : -static_cast<int64_t>(acc);
        } else {
            out = static_cast<int64_t>(acc);
        }
        return true;
    }

    [[nodiscard]] bool ParseUInt64Token(uint64_t& out, AllocatorContext allocator) noexcept {
        SkipWhitespace();
        if (Peek() == '"') {
            String str(allocator);
            if (!ParseString(str)) {
                return false;
            }
            if (!ParseDecimalUInt64(str.View(), out)) {
                return Fail(ErrorCode::InvalidEncoding, "invalid uint64 decimal string");
            }
            return true;
        }
        const size_t start = pos;
        while (pos < size && data[pos] >= '0' && data[pos] <= '9') {
            ++pos;
        }
        if (pos == start || !ParseDecimalUInt64(StringView(data + start, pos - start), out)) {
            return Fail(ErrorCode::InvalidEncoding, "invalid uint64 JSON number");
        }
        return true;
    }

    [[nodiscard]] bool ParseUInt32Token(uint32_t& out, AllocatorContext allocator) noexcept {
        uint64_t value = 0;
        if (!ParseUInt64Token(value, allocator)) {
            return false;
        }
        if (value > UINT32_MAX) {
            return Fail(ErrorCode::Overflow, "uint32 value overflow");
        }
        out = static_cast<uint32_t>(value);
        return true;
    }

    [[nodiscard]] bool ParseInt64Token(int64_t& out, AllocatorContext allocator) noexcept {
        SkipWhitespace();
        if (Peek() == '"') {
            String str(allocator);
            if (!ParseString(str)) {
                return false;
            }
            if (!ParseDecimalInt64(str.View(), out)) {
                return Fail(ErrorCode::InvalidEncoding, "invalid int64 decimal string");
            }
            return true;
        }
        const size_t start = pos;
        if (pos < size && (data[pos] == '-' || data[pos] == '+')) {
            ++pos;
        }
        while (pos < size && data[pos] >= '0' && data[pos] <= '9') {
            ++pos;
        }
        if (pos == start || !ParseDecimalInt64(StringView(data + start, pos - start), out)) {
            return Fail(ErrorCode::InvalidEncoding, "invalid int64 JSON number");
        }
        return true;
    }

    [[nodiscard]] bool ParseDoubleToken(double& out) noexcept {
        SkipWhitespace();
        const size_t start = pos;
        while (pos < size) {
            const char c = data[pos];
            if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E') {
                ++pos;
            } else {
                break;
            }
        }
        const size_t len = pos - start;
        if (len == 0 || len >= 64) {
            return Fail(ErrorCode::InvalidEncoding, "invalid JSON floating number");
        }
        char buf[64];
        memcpy(buf, data + start, len);
        buf[len] = '\0';
        char* endPtr = nullptr;
        const double value = strtod(buf, &endPtr);
        if (endPtr != buf + len || !isfinite(value)) {
            return Fail(ErrorCode::InvalidEncoding, "non-finite or malformed JSON float");
        }
        out = (value == 0.0) ? 0.0 : value;
        return true;
    }

    [[nodiscard]] bool SkipValue(AllocatorContext allocator) noexcept {
        SkipWhitespace();
        if (!HasMore()) {
            return Fail(ErrorCode::InvalidEncoding, "unexpected end of JSON");
        }
        if (depth >= kMaxJsonDepth) {
            return Fail(ErrorCode::OutOfCapacity, "JSON nesting depth exceeded");
        }
        const char c = Peek();
        if (c == '"') {
            String ignored(allocator);
            return ParseString(ignored);
        }
        if (c == 't') {
            bool b = false;
            return ParseBool(b);
        }
        if (c == 'f') {
            bool b = false;
            return ParseBool(b);
        }
        if (c == 'n') {
            return ParseNull();
        }
        if (c == '{') {
            ++depth;
            if (!Consume('{')) {
                return false;
            }
            if (!TryConsume('}')) {
                String key(allocator);
                for (;;) {
                    if (!ParseString(key) || !Consume(':') || !SkipValue(allocator)) {
                        return false;
                    }
                    if (TryConsume(',')) {
                        continue;
                    }
                    if (!Consume('}')) {
                        return false;
                    }
                    break;
                }
            }
            --depth;
            return true;
        }
        if (c == '[') {
            ++depth;
            if (!Consume('[')) {
                return false;
            }
            if (!TryConsume(']')) {
                for (;;) {
                    if (!SkipValue(allocator)) {
                        return false;
                    }
                    if (TryConsume(',')) {
                        continue;
                    }
                    if (!Consume(']')) {
                        return false;
                    }
                    break;
                }
            }
            --depth;
            return true;
        }
        double ignoredNum = 0.0;
        return ParseDoubleToken(ignoredNum);
    }
};

[[nodiscard]] bool TryParseVariantTypeName(StringView name, VariantType& out) noexcept {
    for (uint8_t i = 0; i < kVariantTypeCount; ++i) {
        const VariantType candidate = static_cast<VariantType>(i);
        if (name == StringView(VariantTypeName(candidate))) {
            out = candidate;
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool TryParsePropertyFlagName(StringView name, PropertyFlags& out) noexcept {
    struct FlagEntry {
        const char* label;
        PropertyFlags flag;
    };
    static constexpr FlagEntry kEntries[] = {
        {"Readable", PropertyFlags::Readable},     {"Writable", PropertyFlags::Writable},
        {"Export", PropertyFlags::Export},         {"Observe", PropertyFlags::Observe},
        {"Transient", PropertyFlags::Transient},   {"Save", PropertyFlags::Save},
        {"Replicated", PropertyFlags::Replicated}, {"Animatable", PropertyFlags::Animatable},
    };
    for (size_t i = 0; i < sizeof(kEntries) / sizeof(kEntries[0]); ++i) {
        if (name == StringView(kEntries[i].label)) {
            out = kEntries[i].flag;
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool ParseFloatArray(JsonCursor& cur, float* values, size_t count) noexcept {
    if (!cur.Consume('[')) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (i != 0 && !cur.Consume(',')) {
            return false;
        }
        double d = 0.0;
        if (!cur.ParseDoubleToken(d)) {
            return false;
        }
        values[i] = static_cast<float>(d);
    }
    return cur.Consume(']');
}

[[nodiscard]] bool ParseDefaultVariantObject(JsonCursor& cur, ClassDB& internTarget, AllocatorContext allocator,
                                             Variant& outValue) noexcept {
    if (!cur.Consume('{')) {
        return false;
    }
    VariantType parsedType = VariantType::Nil;
    bool hasType = false;
    bool hasValue = false;
    String key(allocator);
    String typeStr(allocator);
    // Two-pass tolerance: in exported schema "type" always precedes "value".
    // If "value" ever precedes "type", we fail cleanly with InvalidEncoding.
    if (!cur.TryConsume('}')) {
        for (;;) {
            if (!cur.ParseString(key) || !cur.Consume(':')) {
                return false;
            }
            if (key.View() == StringView("type")) {
                if (!cur.ParseString(typeStr) || !TryParseVariantTypeName(typeStr.View(), parsedType)) {
                    return cur.Fail(ErrorCode::InvalidArgument, "unknown VariantType in defaultValue");
                }
                hasType = true;
            } else if (key.View() == StringView("value")) {
                if (!hasType) {
                    return cur.Fail(ErrorCode::InvalidEncoding, "defaultValue requires 'type' before 'value'");
                }
                hasValue = true;
                switch (parsedType) {
                    case VariantType::Nil:
                        if (!cur.ParseNull()) {
                            return false;
                        }
                        outValue.SetNil();
                        break;
                    case VariantType::Bool: {
                        bool b = false;
                        if (!cur.ParseBool(b)) {
                            return false;
                        }
                        outValue = Variant::FromBool(b);
                        break;
                    }
                    case VariantType::Int64: {
                        int64_t v = 0;
                        if (!cur.ParseInt64Token(v, allocator)) {
                            return false;
                        }
                        outValue = Variant::FromInt64(v);
                        break;
                    }
                    case VariantType::Float64: {
                        double v = 0.0;
                        if (!cur.ParseDoubleToken(v)) {
                            return false;
                        }
                        outValue = Variant::FromFloat64(v);
                        break;
                    }
                    case VariantType::Vec2: {
                        float v[2]{};
                        if (!ParseFloatArray(cur, v, 2)) {
                            return false;
                        }
                        outValue = Variant::FromVec2(Vec2(v[0], v[1]));
                        break;
                    }
                    case VariantType::Vec3: {
                        float v[3]{};
                        if (!ParseFloatArray(cur, v, 3)) {
                            return false;
                        }
                        outValue = Variant::FromVec3(Vec3{v[0], v[1], v[2]});
                        break;
                    }
                    case VariantType::Vec4: {
                        float v[4]{};
                        if (!ParseFloatArray(cur, v, 4)) {
                            return false;
                        }
                        outValue = Variant::FromVec4(Vec4{v[0], v[1], v[2], v[3]});
                        break;
                    }
                    case VariantType::Quat: {
                        float v[4]{};
                        if (!ParseFloatArray(cur, v, 4)) {
                            return false;
                        }
                        outValue = Variant::FromQuat(Quat{v[0], v[1], v[2], v[3]});
                        break;
                    }
                    case VariantType::Color: {
                        float v[4]{};
                        if (!ParseFloatArray(cur, v, 4)) {
                            return false;
                        }
                        outValue = Variant::FromColor(Color{v[0], v[1], v[2], v[3]});
                        break;
                    }
                    case VariantType::Rect2: {
                        float v[4]{};
                        if (!ParseFloatArray(cur, v, 4)) {
                            return false;
                        }
                        outValue = Variant::FromRect2(Rect2(Vec2(v[0], v[1]), Vec2(v[2], v[3])));
                        break;
                    }
                    case VariantType::EntityHandle: {
                        ReflectionEntityHandle handle{};
                        if (!cur.Consume('{')) {
                            return false;
                        }
                        if (!cur.TryConsume('}')) {
                            String hk(allocator);
                            for (;;) {
                                if (!cur.ParseString(hk) || !cur.Consume(':')) {
                                    return false;
                                }
                                if (hk.View() == StringView("index")) {
                                    if (!cur.ParseUInt32Token(handle.index, allocator)) {
                                        return false;
                                    }
                                } else if (hk.View() == StringView("generation")) {
                                    if (!cur.ParseUInt32Token(handle.generation, allocator)) {
                                        return false;
                                    }
                                } else if (!cur.SkipValue(allocator)) {
                                    return false;
                                }
                                if (cur.TryConsume(',')) {
                                    continue;
                                }
                                if (!cur.Consume('}')) {
                                    return false;
                                }
                                break;
                            }
                        }
                        outValue = Variant::FromEntityHandle(handle);
                        break;
                    }
                    case VariantType::AssetHandle: {
                        AssetHandle handle{};
                        if (!cur.ParseUInt64Token(handle.guid, allocator)) {
                            return false;
                        }
                        outValue = Variant::FromAssetHandle(handle);
                        break;
                    }
                    case VariantType::StringName: {
                        String text(allocator);
                        if (!cur.ParseString(text)) {
                            return false;
                        }
                        const Result<StringName> interned = internTarget.InternName(text.View());
                        if (interned.IsErr()) {
                            return cur.Fail(interned.Code(), "failed to intern default StringName");
                        }
                        outValue = Variant::FromStringName(interned.Value());
                        break;
                    }
                    case VariantType::String: {
                        String text(allocator);
                        if (!cur.ParseString(text)) {
                            return false;
                        }
                        if (!outValue.TrySetString(allocator, text.View())) {
                            return cur.Fail(ErrorCode::OutOfMemory, "failed to allocate default String");
                        }
                        break;
                    }
                    case VariantType::Callable: {
                        CallableRef ref{};
                        if (!cur.Consume('{')) {
                            return false;
                        }
                        if (!cur.TryConsume('}')) {
                            String ck(allocator);
                            for (;;) {
                                if (!cur.ParseString(ck) || !cur.Consume(':')) {
                                    return false;
                                }
                                if (ck.View() == StringView("target")) {
                                    if (!cur.Consume('{')) {
                                        return false;
                                    }
                                    if (!cur.TryConsume('}')) {
                                        String tk(allocator);
                                        for (;;) {
                                            if (!cur.ParseString(tk) || !cur.Consume(':')) {
                                                return false;
                                            }
                                            if (tk.View() == StringView("worldKey")) {
                                                if (!cur.ParseUInt64Token(ref.target.worldKey, allocator)) {
                                                    return false;
                                                }
                                            } else if (tk.View() == StringView("index")) {
                                                if (!cur.ParseUInt32Token(ref.target.handle.index, allocator)) {
                                                    return false;
                                                }
                                            } else if (tk.View() == StringView("generation")) {
                                                if (!cur.ParseUInt32Token(ref.target.handle.generation, allocator)) {
                                                    return false;
                                                }
                                            } else if (!cur.SkipValue(allocator)) {
                                                return false;
                                            }
                                            if (cur.TryConsume(',')) {
                                                continue;
                                            }
                                            if (!cur.Consume('}')) {
                                                return false;
                                            }
                                            break;
                                        }
                                    }
                                } else if (ck.View() == StringView("methodId")) {
                                    if (!cur.ParseUInt32Token(ref.methodId, allocator)) {
                                        return false;
                                    }
                                } else if (ck.View() == StringView("scriptSlot")) {
                                    if (!cur.ParseUInt32Token(ref.scriptSlot, allocator)) {
                                        return false;
                                    }
                                } else if (!cur.SkipValue(allocator)) {
                                    return false;
                                }
                                if (cur.TryConsume(',')) {
                                    continue;
                                }
                                if (!cur.Consume('}')) {
                                    return false;
                                }
                                break;
                            }
                        }
                        outValue = Variant::FromCallable(ref);
                        break;
                    }
                    case VariantType::Array:
                    case VariantType::Dictionary:
                        return cur.Fail(ErrorCode::UnsupportedPlatform, "unsupported defaultValue VariantType");
                }
            } else if (!cur.SkipValue(allocator)) {
                return false;
            }
            if (cur.TryConsume(',')) {
                continue;
            }
            if (!cur.Consume('}')) {
                return false;
            }
            break;
        }
    }
    if (!hasType || !hasValue) {
        return cur.Fail(ErrorCode::InvalidEncoding, "incomplete defaultValue object");
    }
    return true;
}

[[nodiscard]] bool ParseParameterList(JsonCursor& cur, ClassDB& internTarget, AllocatorContext allocator,
                                      Array<ParameterInfo>& outParams) noexcept {
    if (!cur.Consume('[')) {
        return false;
    }
    if (cur.TryConsume(']')) {
        return true;
    }
    String key(allocator);
    String str(allocator);
    for (;;) {
        if (!cur.Consume('{')) {
            return false;
        }
        ParameterInfo param{};
        if (!cur.TryConsume('}')) {
            for (;;) {
                if (!cur.ParseString(key) || !cur.Consume(':')) {
                    return false;
                }
                if (key.View() == StringView("name")) {
                    if (!cur.ParseString(str)) {
                        return false;
                    }
                    const Result<StringName> interned = internTarget.InternName(str.View());
                    if (interned.IsErr()) {
                        return cur.Fail(interned.Code(), "failed to intern parameter name");
                    }
                    param.name = interned.Value();
                } else if (key.View() == StringView("type")) {
                    if (!cur.ParseString(str) || !TryParseVariantTypeName(str.View(), param.variantType)) {
                        return cur.Fail(ErrorCode::InvalidArgument, "unknown parameter variant type");
                    }
                } else if (key.View() == StringView("exactTypeGuid")) {
                    if (!cur.ParseUInt64Token(param.exactTypeGuid, allocator)) {
                        return false;
                    }
                } else if (key.View() == StringView("enumTypeGuid")) {
                    if (!cur.ParseUInt64Token(param.enumTypeGuid, allocator)) {
                        return false;
                    }
                } else if (key.View() == StringView("mutableRef")) {
                    if (!cur.ParseBool(param.isMutableRef)) {
                        return false;
                    }
                } else if (key.View() == StringView("hasDefault")) {
                    if (!cur.ParseBool(param.hasDefaultValue)) {
                        return false;
                    }
                } else if (key.View() == StringView("defaultValue")) {
                    cur.SkipWhitespace();
                    if (cur.Peek() == 'n') {
                        if (!cur.ParseNull()) {
                            return false;
                        }
                    } else if (!ParseDefaultVariantObject(cur, internTarget, allocator, param.defaultValue)) {
                        return false;
                    }
                } else if (!cur.SkipValue(allocator)) {
                    return false;
                }
                if (cur.TryConsume(',')) {
                    continue;
                }
                if (!cur.Consume('}')) {
                    return false;
                }
                break;
            }
        }
        if (!outParams.Reserve(outParams.Size() + 1) || !outParams.TryPushBack(param)) {
            return cur.Fail(ErrorCode::OutOfMemory, "parameter array allocation failed");
        }
        if (cur.TryConsume(',')) {
            continue;
        }
        return cur.Consume(']');
    }
}

[[nodiscard]] bool ParseSemanticVersionObject(JsonCursor& cur, AllocatorContext allocator,
                                              SchemaSemVer& outVer) noexcept {
    if (!cur.Consume('{')) {
        return false;
    }
    outVer = SchemaSemVer{0, 0, 0};
    if (!cur.TryConsume('}')) {
        String key(allocator);
        for (;;) {
            if (!cur.ParseString(key) || !cur.Consume(':')) {
                return false;
            }
            if (key.View() == StringView("major")) {
                if (!cur.ParseUInt32Token(outVer.major, allocator)) {
                    return false;
                }
            } else if (key.View() == StringView("minor")) {
                if (!cur.ParseUInt32Token(outVer.minor, allocator)) {
                    return false;
                }
            } else if (key.View() == StringView("patch")) {
                if (!cur.ParseUInt32Token(outVer.patch, allocator)) {
                    return false;
                }
            } else if (!cur.SkipValue(allocator)) {
                return false;
            }
            if (cur.TryConsume(',')) {
                continue;
            }
            if (!cur.Consume('}')) {
                return false;
            }
            break;
        }
    }
    return true;
}

[[nodiscard]] bool ParsePropertyObject(JsonCursor& cur, ClassDB& internTarget, AllocatorContext allocator,
                                       PropertyInfo& outProp) noexcept {
    if (!cur.Consume('{')) {
        return false;
    }
    outProp = PropertyInfo{};
    String key(allocator);
    String str(allocator);
    if (!cur.TryConsume('}')) {
        for (;;) {
            if (!cur.ParseString(key) || !cur.Consume(':')) {
                return false;
            }
            if (key.View() == StringView("stableFieldId")) {
                if (!cur.ParseUInt64Token(outProp.stableFieldId, allocator)) {
                    return false;
                }
            } else if (key.View() == StringView("name")) {
                if (!cur.ParseString(str)) {
                    return false;
                }
                const Result<StringName> interned = internTarget.InternName(str.View());
                if (interned.IsErr()) {
                    return cur.Fail(interned.Code(), "failed to intern property name");
                }
                outProp.name = interned.Value();
            } else if (key.View() == StringView("type")) {
                if (!cur.ParseString(str) || !TryParseVariantTypeName(str.View(), outProp.variantType)) {
                    return cur.Fail(ErrorCode::InvalidArgument, "unknown property variant type");
                }
            } else if (key.View() == StringView("exactTypeGuid")) {
                if (!cur.ParseUInt64Token(outProp.exactTypeGuid, allocator)) {
                    return false;
                }
            } else if (key.View() == StringView("flags")) {
                if (!cur.Consume('[')) {
                    return false;
                }
                if (!cur.TryConsume(']')) {
                    for (;;) {
                        if (!cur.ParseString(str)) {
                            return false;
                        }
                        PropertyFlags flag = PropertyFlags::None;
                        if (!TryParsePropertyFlagName(str.View(), flag)) {
                            return cur.Fail(ErrorCode::InvalidArgument, "unknown property flag name");
                        }
                        outProp.flags = outProp.flags | flag;
                        if (cur.TryConsume(',')) {
                            continue;
                        }
                        if (!cur.Consume(']')) {
                            return false;
                        }
                        break;
                    }
                }
            } else if (key.View() == StringView("defaultValue")) {
                if (!ParseDefaultVariantObject(cur, internTarget, allocator, outProp.defaultValue)) {
                    return false;
                }
            } else if (key.View() == StringView("deprecated")) {
                if (!cur.ParseBool(outProp.evolution.isDeprecated)) {
                    return false;
                }
            } else if (key.View() == StringView("introducedInVersion")) {
                if (!cur.ParseUInt32Token(outProp.evolution.introducedInVersion, allocator)) {
                    return false;
                }
            } else if (key.View() == StringView("deprecatedInVersion")) {
                if (!cur.ParseUInt32Token(outProp.evolution.deprecatedInVersion, allocator)) {
                    return false;
                }
            } else if (key.View() == StringView("deprecationMessage")) {
                if (!cur.ParseString(str)) {
                    return false;
                }
                if (!str.IsEmpty()) {
                    const Result<StringName> interned = internTarget.InternName(str.View());
                    if (interned.IsErr()) {
                        return cur.Fail(interned.Code(), "failed to intern deprecationMessage");
                    }
                    outProp.evolution.deprecationMessage = interned.Value();
                }
            } else if (key.View() == StringView("aliases")) {
                if (!cur.Consume('[')) {
                    return false;
                }
                if (!cur.TryConsume(']')) {
                    for (;;) {
                        if (!cur.ParseString(str)) {
                            return false;
                        }
                        const Result<StringName> interned = internTarget.InternName(str.View());
                        if (interned.IsErr()) {
                            return cur.Fail(interned.Code(), "failed to intern property alias");
                        }
                        if (!outProp.evolution.TryAddAlias(interned.Value())) {
                            return cur.Fail(ErrorCode::OutOfCapacity, "duplicate or excessive property alias");
                        }
                        if (cur.TryConsume(',')) {
                            continue;
                        }
                        if (!cur.Consume(']')) {
                            return false;
                        }
                        break;
                    }
                }
            } else if (!cur.SkipValue(allocator)) {
                return false;
            }
            if (cur.TryConsume(',')) {
                continue;
            }
            if (!cur.Consume('}')) {
                return false;
            }
            break;
        }
    }
    return true;
}

} // namespace

Result<void> ClassDB::ImportApiSchemaJson(StringView json) noexcept {
    if (m_frozen) {
        return Result<void>::Failure(MakeSchemaError(ErrorCode::InvalidState, "ClassDB is frozen"));
    }
    if (!m_allocator.IsValid()) {
        return Result<void>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "ClassDB has no allocator"));
    }
    if (json.IsEmpty() || json.Data() == nullptr) {
        return Result<void>::Failure(MakeSchemaError(ErrorCode::InvalidArgument, "schema JSON is empty"));
    }

    // Stage into a temporary ClassDB first so any parse/validation error leaves *this untouched.
    ClassDB staged(m_allocator);
    JsonCursor cur(json);
    if (!cur.Consume('{')) {
        return Result<void>::Failure(cur.error);
    }

    uint32_t schemaVersion = 0;
    uint32_t abiMajor = 0;
    uint32_t abiMinor = 0;
    bool hasSchemaVersion = false;
    bool hasAbi = false;

    Array<EnumInfo> parsedEnums(m_allocator);
    Array<TypeInfo> parsedTypes(m_allocator);
    String key(m_allocator);
    String str(m_allocator);

    if (!cur.TryConsume('}')) {
        for (;;) {
            if (!cur.ParseString(key) || !cur.Consume(':')) {
                return Result<void>::Failure(cur.error);
            }
            if (key.View() == StringView("schemaVersion")) {
                if (!cur.ParseUInt32Token(schemaVersion, m_allocator)) {
                    return Result<void>::Failure(cur.error);
                }
                hasSchemaVersion = true;
            } else if (key.View() == StringView("abi")) {
                if (!cur.Consume('{')) {
                    return Result<void>::Failure(cur.error);
                }
                hasAbi = true;
                if (!cur.TryConsume('}')) {
                    String ak(m_allocator);
                    for (;;) {
                        if (!cur.ParseString(ak) || !cur.Consume(':')) {
                            return Result<void>::Failure(cur.error);
                        }
                        if (ak.View() == StringView("major")) {
                            if (!cur.ParseUInt32Token(abiMajor, m_allocator)) {
                                return Result<void>::Failure(cur.error);
                            }
                        } else if (ak.View() == StringView("minor")) {
                            if (!cur.ParseUInt32Token(abiMinor, m_allocator)) {
                                return Result<void>::Failure(cur.error);
                            }
                        } else if (!cur.SkipValue(m_allocator)) {
                            return Result<void>::Failure(cur.error);
                        }
                        if (cur.TryConsume(',')) {
                            continue;
                        }
                        if (!cur.Consume('}')) {
                            return Result<void>::Failure(cur.error);
                        }
                        break;
                    }
                }
            } else if (key.View() == StringView("enums")) {
                if (!cur.Consume('[')) {
                    return Result<void>::Failure(cur.error);
                }
                if (!cur.TryConsume(']')) {
                    for (;;) {
                        if (!cur.Consume('{')) {
                            return Result<void>::Failure(cur.error);
                        }
                        EnumInfo enumInfo{};
                        enumInfo.values = Array<EnumValueInfo>(m_allocator);
                        if (!cur.TryConsume('}')) {
                            String ek(m_allocator);
                            for (;;) {
                                if (!cur.ParseString(ek) || !cur.Consume(':')) {
                                    return Result<void>::Failure(cur.error);
                                }
                                if (ek.View() == StringView("guid")) {
                                    if (!cur.ParseUInt64Token(enumInfo.enumGuid, m_allocator)) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                } else if (ek.View() == StringView("name")) {
                                    if (!cur.ParseString(str)) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                    const Result<StringName> interned = staged.InternName(str.View());
                                    if (interned.IsErr()) {
                                        return Result<void>::Failure(interned.GetError());
                                    }
                                    enumInfo.name = interned.Value();
                                } else if (ek.View() == StringView("values")) {
                                    if (!cur.Consume('[')) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                    if (!cur.TryConsume(']')) {
                                        for (;;) {
                                            if (!cur.Consume('{')) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            EnumValueInfo val{};
                                            if (!cur.TryConsume('}')) {
                                                String vk(m_allocator);
                                                for (;;) {
                                                    if (!cur.ParseString(vk) || !cur.Consume(':')) {
                                                        return Result<void>::Failure(cur.error);
                                                    }
                                                    if (vk.View() == StringView("name")) {
                                                        if (!cur.ParseString(str)) {
                                                            return Result<void>::Failure(cur.error);
                                                        }
                                                        const Result<StringName> interned = staged.InternName(str.View());
                                                        if (interned.IsErr()) {
                                                            return Result<void>::Failure(interned.GetError());
                                                        }
                                                        val.name = interned.Value();
                                                    } else if (vk.View() == StringView("value")) {
                                                        if (!cur.ParseInt64Token(val.value, m_allocator)) {
                                                            return Result<void>::Failure(cur.error);
                                                        }
                                                    } else if (!cur.SkipValue(m_allocator)) {
                                                        return Result<void>::Failure(cur.error);
                                                    }
                                                    if (cur.TryConsume(',')) {
                                                        continue;
                                                    }
                                                    if (!cur.Consume('}')) {
                                                        return Result<void>::Failure(cur.error);
                                                    }
                                                    break;
                                                }
                                            }
                                            if (!enumInfo.values.Reserve(enumInfo.values.Size() + 1) ||
                                                !enumInfo.values.TryPushBack(val)) {
                                                return Result<void>::Failure(
                                                        MakeSchemaError(ErrorCode::OutOfMemory, "enum value alloc failed"));
                                            }
                                            if (cur.TryConsume(',')) {
                                                continue;
                                            }
                                            if (!cur.Consume(']')) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            break;
                                        }
                                    }
                                } else if (!cur.SkipValue(m_allocator)) {
                                    return Result<void>::Failure(cur.error);
                                }
                                if (cur.TryConsume(',')) {
                                    continue;
                                }
                                if (!cur.Consume('}')) {
                                    return Result<void>::Failure(cur.error);
                                }
                                break;
                            }
                        }
                        if (!parsedEnums.Reserve(parsedEnums.Size() + 1) ||
                            !parsedEnums.TryPushBack(std::move(enumInfo))) {
                            return Result<void>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "enum alloc failed"));
                        }
                        if (cur.TryConsume(',')) {
                            continue;
                        }
                        if (!cur.Consume(']')) {
                            return Result<void>::Failure(cur.error);
                        }
                        break;
                    }
                }
            } else if (key.View() == StringView("types")) {
                if (!cur.Consume('[')) {
                    return Result<void>::Failure(cur.error);
                }
                if (!cur.TryConsume(']')) {
                    for (;;) {
                        if (!cur.Consume('{')) {
                            return Result<void>::Failure(cur.error);
                        }
                        TypeInfo typeInfo{};
                        typeInfo.properties = Array<PropertyInfo>(m_allocator);
                        typeInfo.methods = Array<MethodInfo>(m_allocator);
                        typeInfo.signals = Array<SignalInfo>(m_allocator);
                        typeInfo.tombstoneFieldIds = Array<uint64_t>(m_allocator);
                        if (!cur.TryConsume('}')) {
                            String tk(m_allocator);
                            for (;;) {
                                if (!cur.ParseString(tk) || !cur.Consume(':')) {
                                    return Result<void>::Failure(cur.error);
                                }
                                if (tk.View() == StringView("guid")) {
                                    if (!cur.ParseUInt64Token(typeInfo.typeGuid, m_allocator)) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                } else if (tk.View() == StringView("name")) {
                                    if (!cur.ParseString(str)) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                    const Result<StringName> interned = staged.InternName(str.View());
                                    if (interned.IsErr()) {
                                        return Result<void>::Failure(interned.GetError());
                                    }
                                    typeInfo.name = interned.Value();
                                } else if (tk.View() == StringView("schemaVersion")) {
                                    if (!cur.ParseUInt32Token(typeInfo.schemaVersion, m_allocator)) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                } else if (tk.View() == StringView("semanticVersion")) {
                                    if (!ParseSemanticVersionObject(cur, m_allocator, typeInfo.semanticVersion)) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                } else if (tk.View() == StringView("compatibilityPolicy")) {
                                    if (!cur.ParseString(str) ||
                                        !TryParseCompatibilityPolicy(str.View(), typeInfo.compatibilityPolicy)) {
                                        return Result<void>::Failure(
                                                MakeSchemaError(ErrorCode::InvalidArgument, "unknown compatibilityPolicy"));
                                    }
                                } else if (tk.View() == StringView("size")) {
                                    if (!cur.ParseUInt32Token(typeInfo.size, m_allocator)) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                } else if (tk.View() == StringView("alignment")) {
                                    if (!cur.ParseUInt32Token(typeInfo.alignment, m_allocator)) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                } else if (tk.View() == StringView("triviallyRelocatable")) {
                                    if (!cur.ParseBool(typeInfo.isTriviallyRelocatable)) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                } else if (tk.View() == StringView("properties")) {
                                    if (!cur.Consume('[')) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                    if (!cur.TryConsume(']')) {
                                        for (;;) {
                                            PropertyInfo prop{};
                                            if (!ParsePropertyObject(cur, staged, m_allocator, prop)) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            if (!typeInfo.properties.Reserve(typeInfo.properties.Size() + 1) ||
                                                !typeInfo.properties.TryPushBack(prop)) {
                                                return Result<void>::Failure(
                                                        MakeSchemaError(ErrorCode::OutOfMemory, "property alloc failed"));
                                            }
                                            if (cur.TryConsume(',')) {
                                                continue;
                                            }
                                            if (!cur.Consume(']')) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            break;
                                        }
                                    }
                                } else if (tk.View() == StringView("methods")) {
                                    if (!cur.Consume('[')) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                    if (!cur.TryConsume(']')) {
                                        for (;;) {
                                            if (!cur.Consume('{')) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            MethodInfo method{};
                                            method.parameters = Array<ParameterInfo>(m_allocator);
                                            if (!cur.TryConsume('}')) {
                                                String mk(m_allocator);
                                                for (;;) {
                                                    if (!cur.ParseString(mk) || !cur.Consume(':')) {
                                                        return Result<void>::Failure(cur.error);
                                                    }
                                                    if (mk.View() == StringView("name")) {
                                                        if (!cur.ParseString(str)) {
                                                            return Result<void>::Failure(cur.error);
                                                        }
                                                        const Result<StringName> interned = staged.InternName(str.View());
                                                        if (interned.IsErr()) {
                                                            return Result<void>::Failure(interned.GetError());
                                                        }
                                                        method.name = interned.Value();
                                                    } else if (mk.View() == StringView("returnType")) {
                                                        if (!cur.ParseString(str) ||
                                                            !TryParseVariantTypeName(str.View(), method.returnType)) {
                                                            return Result<void>::Failure(MakeSchemaError(
                                                                    ErrorCode::InvalidArgument, "unknown method returnType"));
                                                        }
                                                    } else if (mk.View() == StringView("returnTypeGuid")) {
                                                        if (!cur.ParseUInt64Token(method.returnTypeGuid, m_allocator)) {
                                                            return Result<void>::Failure(cur.error);
                                                        }
                                                    } else if (mk.View() == StringView("hasSideEffects")) {
                                                        if (!cur.ParseBool(method.hasSideEffects)) {
                                                            return Result<void>::Failure(cur.error);
                                                        }
                                                    } else if (mk.View() == StringView("parameters")) {
                                                        if (!ParseParameterList(cur, staged, m_allocator,
                                                                                method.parameters)) {
                                                            return Result<void>::Failure(cur.error);
                                                        }
                                                    } else if (!cur.SkipValue(m_allocator)) {
                                                        return Result<void>::Failure(cur.error);
                                                    }
                                                    if (cur.TryConsume(',')) {
                                                        continue;
                                                    }
                                                    if (!cur.Consume('}')) {
                                                        return Result<void>::Failure(cur.error);
                                                    }
                                                    break;
                                                }
                                            }
                                            if (!typeInfo.methods.Reserve(typeInfo.methods.Size() + 1) ||
                                                !typeInfo.methods.TryPushBack(std::move(method))) {
                                                return Result<void>::Failure(
                                                        MakeSchemaError(ErrorCode::OutOfMemory, "method alloc failed"));
                                            }
                                            if (cur.TryConsume(',')) {
                                                continue;
                                            }
                                            if (!cur.Consume(']')) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            break;
                                        }
                                    }
                                } else if (tk.View() == StringView("signals")) {
                                    if (!cur.Consume('[')) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                    if (!cur.TryConsume(']')) {
                                        for (;;) {
                                            if (!cur.Consume('{')) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            SignalInfo sig{};
                                            sig.payloadFields = Array<ParameterInfo>(m_allocator);
                                            if (!cur.TryConsume('}')) {
                                                String sk(m_allocator);
                                                for (;;) {
                                                    if (!cur.ParseString(sk) || !cur.Consume(':')) {
                                                        return Result<void>::Failure(cur.error);
                                                    }
                                                    if (sk.View() == StringView("name")) {
                                                        if (!cur.ParseString(str)) {
                                                            return Result<void>::Failure(cur.error);
                                                        }
                                                        const Result<StringName> interned = staged.InternName(str.View());
                                                        if (interned.IsErr()) {
                                                            return Result<void>::Failure(interned.GetError());
                                                        }
                                                        sig.name = interned.Value();
                                                    } else if (sk.View() == StringView("parameters")) {
                                                        if (!ParseParameterList(cur, staged, m_allocator,
                                                                                sig.payloadFields)) {
                                                            return Result<void>::Failure(cur.error);
                                                        }
                                                    } else if (!cur.SkipValue(m_allocator)) {
                                                        return Result<void>::Failure(cur.error);
                                                    }
                                                    if (cur.TryConsume(',')) {
                                                        continue;
                                                    }
                                                    if (!cur.Consume('}')) {
                                                        return Result<void>::Failure(cur.error);
                                                    }
                                                    break;
                                                }
                                            }
                                            if (!typeInfo.signals.Reserve(typeInfo.signals.Size() + 1) ||
                                                !typeInfo.signals.TryPushBack(std::move(sig))) {
                                                return Result<void>::Failure(
                                                        MakeSchemaError(ErrorCode::OutOfMemory, "signal alloc failed"));
                                            }
                                            if (cur.TryConsume(',')) {
                                                continue;
                                            }
                                            if (!cur.Consume(']')) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            break;
                                        }
                                    }
                                } else if (tk.View() == StringView("tombstoneFieldIds")) {
                                    if (!cur.Consume('[')) {
                                        return Result<void>::Failure(cur.error);
                                    }
                                    if (!cur.TryConsume(']')) {
                                        for (;;) {
                                            uint64_t tombId = 0;
                                            if (!cur.ParseUInt64Token(tombId, m_allocator)) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            if (!typeInfo.tombstoneFieldIds.Reserve(
                                                        typeInfo.tombstoneFieldIds.Size() + 1) ||
                                                !typeInfo.tombstoneFieldIds.TryPushBack(tombId)) {
                                                return Result<void>::Failure(MakeSchemaError(
                                                        ErrorCode::OutOfMemory, "tombstone alloc failed"));
                                            }
                                            if (cur.TryConsume(',')) {
                                                continue;
                                            }
                                            if (!cur.Consume(']')) {
                                                return Result<void>::Failure(cur.error);
                                            }
                                            break;
                                        }
                                    }
                                } else if (!cur.SkipValue(m_allocator)) {
                                    return Result<void>::Failure(cur.error);
                                }
                                if (cur.TryConsume(',')) {
                                    continue;
                                }
                                if (!cur.Consume('}')) {
                                    return Result<void>::Failure(cur.error);
                                }
                                break;
                            }
                        }
                        if (!parsedTypes.Reserve(parsedTypes.Size() + 1) ||
                            !parsedTypes.TryPushBack(std::move(typeInfo))) {
                            return Result<void>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "type alloc failed"));
                        }
                        if (cur.TryConsume(',')) {
                            continue;
                        }
                        if (!cur.Consume(']')) {
                            return Result<void>::Failure(cur.error);
                        }
                        break;
                    }
                }
            } else if (!cur.SkipValue(m_allocator)) {
                return Result<void>::Failure(cur.error);
            }
            if (cur.TryConsume(',')) {
                continue;
            }
            if (!cur.Consume('}')) {
                return Result<void>::Failure(cur.error);
            }
            break;
        }
    }

    cur.SkipWhitespace();
    if (cur.HasMore()) {
        return Result<void>::Failure(MakeSchemaError(ErrorCode::InvalidEncoding, "trailing tokens after schema JSON"));
    }
    if (!hasSchemaVersion || !hasAbi) {
        return Result<void>::Failure(MakeSchemaError(ErrorCode::InvalidEncoding, "missing schemaVersion or abi header"));
    }
    const Result<void> abiCheck = ValidateReflectionAbi(schemaVersion, abiMajor, abiMinor);
    if (abiCheck.IsErr()) {
        return abiCheck;
    }

    // Validate all parsed enums and types in the staging ClassDB and check collisions against *this first.
    for (size_t i = 0; i < parsedEnums.Size(); ++i) {
        const EnumInfo& e = *parsedEnums.TryGet(i);
        if (FindEnumByGuid(e.enumGuid) != nullptr || FindByGuid(e.enumGuid) != nullptr ||
            FindEnumByName(e.name.View()) != nullptr || FindByName(e.name.View()) != nullptr) {
            return Result<void>::Failure(MakeSchemaError(ErrorCode::AlreadyExists, "imported enum collides with ClassDB"));
        }
        const Result<void> reg = staged.RegisterEnum(e);
        if (reg.IsErr()) {
            return reg;
        }
    }
    for (size_t i = 0; i < parsedTypes.Size(); ++i) {
        const TypeInfo& t = *parsedTypes.TryGet(i);
        if (FindByGuid(t.typeGuid) != nullptr || FindEnumByGuid(t.typeGuid) != nullptr ||
            FindByName(t.name.View()) != nullptr || FindEnumByName(t.name.View()) != nullptr) {
            return Result<void>::Failure(MakeSchemaError(ErrorCode::AlreadyExists, "imported type collides with ClassDB"));
        }
        const Result<TypeID> reg = staged.RegisterType(t);
        if (reg.IsErr()) {
            return Result<void>::Failure(reg.GetError());
        }
    }

    // Reserve destination tables before committing so commit cannot partially fail on OOM.
    const size_t nextEnums = m_enums.Size() + staged.EnumCount();
    const size_t nextTypes = m_types.Size() + staged.TypeCount();
    if (!m_enums.Reserve(nextEnums) || !m_enumByGuid.Reserve(nextEnums) || !m_enumByName.Reserve(nextEnums) ||
        !m_types.Reserve(nextTypes) || !m_typeByGuid.Reserve(nextTypes) || !m_typeByName.Reserve(nextTypes)) {
        return Result<void>::Failure(MakeSchemaError(ErrorCode::OutOfMemory, "ClassDB import reserve failed"));
    }

    // Commit enums then types from staged.
    for (size_t i = 0; i < staged.EnumCount(); ++i) {
        const Result<void> reg = RegisterEnum(*staged.EnumAt(i));
        if (reg.IsErr()) {
            return reg;
        }
    }
    for (size_t i = 0; i < staged.TypeCount(); ++i) {
        const Result<TypeID> reg = RegisterType(*staged.TypeAt(i));
        if (reg.IsErr()) {
            return Result<void>::Failure(reg.GetError());
        }
    }
    return Result<void>::Success();
}

} // namespace nova
