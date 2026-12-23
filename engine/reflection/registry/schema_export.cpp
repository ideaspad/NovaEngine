#include "registry/class_db.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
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
            writer.Raw("\n");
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
        if (curType->name.View() != baseType->name.View()) {
            return fail(CompatibilityIssue::Kind::TypeRenamed, ErrorCode::IncompatibleContent, baseType->typeGuid, 0, 0,
                        baseType->name.View(), curType->name.View(), "type name changed for existing GUID");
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
                return fail(CompatibilityIssue::Kind::PropertyTypeChanged, ErrorCode::IncompatibleContent,
                            baseType->typeGuid, baseProp->stableFieldId, static_cast<uint32_t>(pStep),
                            baseType->name.View(), baseProp->name.View(),
                            "property type changed for existing stableFieldId");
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

} // namespace nova
