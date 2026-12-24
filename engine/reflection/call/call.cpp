#include "call/call.hpp"

#include <stddef.h>
#include <stdint.h>
#include <utility>

namespace nova {

namespace {

struct RawLayoutEntry {
    uint8_t size;
    uint8_t alignment;
};

static_assert(static_cast<uint8_t>(VariantType::Nil) == 0);
static_assert(static_cast<uint8_t>(VariantType::Bool) == 1);
static_assert(static_cast<uint8_t>(VariantType::Int64) == 2);
static_assert(static_cast<uint8_t>(VariantType::Float64) == 3);
static_assert(static_cast<uint8_t>(VariantType::Vec2) == 4);
static_assert(static_cast<uint8_t>(VariantType::Vec3) == 5);
static_assert(static_cast<uint8_t>(VariantType::Vec4) == 6);
static_assert(static_cast<uint8_t>(VariantType::Quat) == 7);
static_assert(static_cast<uint8_t>(VariantType::Color) == 8);
static_assert(static_cast<uint8_t>(VariantType::Rect2) == 9);
static_assert(static_cast<uint8_t>(VariantType::EntityHandle) == 10);
static_assert(static_cast<uint8_t>(VariantType::AssetHandle) == 11);
static_assert(static_cast<uint8_t>(VariantType::StringName) == 12);
static_assert(static_cast<uint8_t>(VariantType::String) == 13);
static_assert(static_cast<uint8_t>(VariantType::Array) == 14);
static_assert(static_cast<uint8_t>(VariantType::Dictionary) == 15);
static_assert(static_cast<uint8_t>(VariantType::Callable) == 16);

static_assert(sizeof(uint8_t) <= 255 && alignof(uint8_t) <= 255);
static_assert(sizeof(int64_t) <= 255 && alignof(int64_t) <= 255);
static_assert(sizeof(double) <= 255 && alignof(double) <= 255);
static_assert(sizeof(Vec2) <= 255 && alignof(Vec2) <= 255);
static_assert(sizeof(Vec3) <= 255 && alignof(Vec3) <= 255);
static_assert(sizeof(Vec4) <= 255 && alignof(Vec4) <= 255);
static_assert(sizeof(Quat) <= 255 && alignof(Quat) <= 255);
static_assert(sizeof(Color) <= 255 && alignof(Color) <= 255);
static_assert(sizeof(Rect2) <= 255 && alignof(Rect2) <= 255);
static_assert(sizeof(ReflectionEntityHandle) <= 255 && alignof(ReflectionEntityHandle) <= 255);
static_assert(sizeof(AssetHandle) <= 255 && alignof(AssetHandle) <= 255);
static_assert(sizeof(StringName) <= 255 && alignof(StringName) <= 255);
static_assert(sizeof(StringView) <= 255 && alignof(StringView) <= 255);
static_assert(sizeof(CallableRef) <= 255 && alignof(CallableRef) <= 255);

constexpr RawLayoutEntry kVariantRawLayouts[kVariantTypeCount] = {
        {0, 0},
        {sizeof(uint8_t), alignof(uint8_t)},
        {sizeof(int64_t), alignof(int64_t)},
        {sizeof(double), alignof(double)},
        {sizeof(Vec2), alignof(Vec2)},
        {sizeof(Vec3), alignof(Vec3)},
        {sizeof(Vec4), alignof(Vec4)},
        {sizeof(Quat), alignof(Quat)},
        {sizeof(Color), alignof(Color)},
        {sizeof(Rect2), alignof(Rect2)},
        {sizeof(ReflectionEntityHandle), alignof(ReflectionEntityHandle)},
        {sizeof(AssetHandle), alignof(AssetHandle)},
        {sizeof(StringName), alignof(StringName)},
        {sizeof(StringView), alignof(StringView)},
        {0, 0},
        {0, 0},
        {sizeof(CallableRef), alignof(CallableRef)},
};

[[nodiscard]] Error MakeError(ErrorCode code, const char* message, uint32_t position = 0) noexcept {
    return Error{code, StringView("Reflection.Call"), StringView(message), position};
}

[[nodiscard]] inline bool IsPointerAligned(const void* ptr, size_t alignment) noexcept {
    if (alignment == 0) [[unlikely]] {
        return false;
    }
    const uintptr_t addr = reinterpret_cast<uintptr_t>(ptr);
    if ((alignment & (alignment - 1)) == 0) [[likely]] {
        return (addr & (alignment - 1)) == 0;
    }
    return (addr % alignment) == 0;
}

[[nodiscard]] bool IsEnumValue(const EnumInfo* enumInfo, int64_t value) noexcept {
    if (enumInfo == nullptr) {
        return false;
    }
    for (size_t i = 0; i < enumInfo->values.Size(); ++i) {
        if (enumInfo->values.TryGet(i)->value == value) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] const MethodInfo* FindMethodById(const TypeInfo* type, MethodID methodId) noexcept {
    if (type == nullptr || methodId == kInvalidMethodId) {
        return nullptr;
    }
    for (size_t i = 0; i < type->methods.Size(); ++i) {
        const MethodInfo* method = type->methods.TryGet(i);
        if (method != nullptr && method->id == methodId) {
            return method;
        }
    }
    return nullptr;
}

[[nodiscard]] Result<void> ValidateMethodReturnType(VariantType returnType) noexcept {
    if (!IsSupportedVariantType(returnType)) {
        const ErrorCode code =
                IsKnownVariantType(returnType) ? ErrorCode::UnsupportedPlatform : ErrorCode::InvalidState;
        return Result<void>::Failure(MakeError(code, "method has unsupported or invalid return type"));
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> ValidateMethodParameterType(const ParameterInfo& parameter, size_t index) noexcept {
    if (parameter.variantType == VariantType::Nil || !IsSupportedVariantType(parameter.variantType)) {
        const ErrorCode code = (parameter.variantType == VariantType::Array ||
                                parameter.variantType == VariantType::Dictionary)
                                       ? ErrorCode::UnsupportedPlatform
                                       : ErrorCode::InvalidState;
        return Result<void>::Failure(
                MakeError(code, "method has invalid parameter type", static_cast<uint32_t>(index)));
    }
    if (parameter.enumTypeGuid != kInvalidTypeGuid && parameter.variantType != VariantType::Int64) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidState, "enum parameter must use Int64", static_cast<uint32_t>(index)));
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> ValidatePtrArgPayload(VariantType type, const void* data, size_t index) noexcept {
    switch (type) {
        case VariantType::StringName: {
            const StringName* name = static_cast<const StringName*>(data);
            if (!name->IsValid()) {
                return Result<void>::Failure(
                        MakeError(ErrorCode::InvalidArgument, "PtrCall invalid StringName slot",
                                  static_cast<uint32_t>(index)));
            }
            if (name->View().Data() == nullptr) {
                return Result<void>::Failure(
                        MakeError(ErrorCode::InvalidHandle, "PtrCall stale StringName slot",
                                  static_cast<uint32_t>(index)));
            }
            break;
        }
        case VariantType::String: {
            const StringView* view = static_cast<const StringView*>(data);
            if ((view->Size() > 0 && view->Data() == nullptr) || !view->CheckUtf8().IsValid()) {
                return Result<void>::Failure(
                        MakeError(ErrorCode::InvalidEncoding, "PtrCall invalid UTF-8 String slot",
                                  static_cast<uint32_t>(index)));
            }
            break;
        }
        case VariantType::Callable: {
            const CallableRef* callable = static_cast<const CallableRef*>(data);
            if (!callable->target.IsValid() || callable->methodId == kInvalidMethodId) {
                return Result<void>::Failure(
                        MakeError(ErrorCode::InvalidArgument, "PtrCall invalid Callable slot",
                                  static_cast<uint32_t>(index)));
            }
            break;
        }
        default:
            break;
    }
    return Result<void>::Success();
}

struct ScopedVariantBuffer {
    Variant items[kMaxMethodParameters];
    size_t count = 0;

    [[nodiscard]] Variant* Data() noexcept { return items; }

    [[nodiscard]] Result<void> EmplaceCopy(const Variant& value) noexcept {
        if (count >= kMaxMethodParameters) {
            return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "argument buffer overflow"));
        }
        Result<void> copied = items[count].TryCopyFrom(value);
        if (copied.IsOk()) {
            ++count;
        }
        return copied;
    }
};

[[nodiscard]] inline Result<void> ValidateVariantArgTypeAndEnum(const ClassDB& db, const ParameterInfo& parameter,
                                                                const Variant& value, size_t index) noexcept {
    if (value.Type() != parameter.variantType) {
        return Result<void>::Failure(
                MakeError(ErrorCode::InvalidArgument, "argument type mismatch", static_cast<uint32_t>(index)));
    }
    if (parameter.enumTypeGuid != kInvalidTypeGuid) {
        const EnumInfo* enumInfo = db.FindEnumByGuid(parameter.enumTypeGuid);
        if (enumInfo == nullptr) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidState, "method references unknown enum", static_cast<uint32_t>(index)));
        }
        int64_t enumValue = 0;
        if (!value.TryGetInt64(enumValue) || !IsEnumValue(enumInfo, enumValue)) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidArgument, "invalid enum value", static_cast<uint32_t>(index)));
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] Result<void> InvokeVariantCallWithDefaults(const ClassDB& db, const MethodInfo& method, void* instance,
                                                         Span<const Variant> args, Variant& outResult) noexcept {
    const size_t total = method.parameters.Size();
    const size_t argCount = args.Size();
    const ParameterInfo* params = method.parameters.Data();

    size_t required = total;
    for (size_t i = 0; i < total; ++i) {
        if (params[i].hasDefaultValue) {
            required = i;
            break;
        }
    }
    if (argCount < required) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "VariantCall argument count mismatch"));
    }
    if (argCount > 0 && args.Data() == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "VariantCall null arguments buffer"));
    }
    for (size_t i = 0; i < total; ++i) {
        const Result<void> paramValid = ValidateMethodParameterType(params[i], i);
        if (paramValid.IsErr()) {
            return paramValid;
        }
    }
    for (size_t i = 0; i < argCount; ++i) {
        const Result<void> valid = args[i].Validate();
        if (valid.IsErr()) {
            return Result<void>::Failure(
                    MakeError(valid.Code(), "invalid argument value", static_cast<uint32_t>(i)));
        }
    }
    for (size_t i = argCount; i < total; ++i) {
        if (!params[i].hasDefaultValue) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidState, "missing declared default value", static_cast<uint32_t>(i)));
        }
        if (params[i].defaultValue.Validate().IsErr()) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidState, "invalid declared default value", static_cast<uint32_t>(i)));
        }
    }
    for (size_t i = 0; i < argCount; ++i) {
        const Result<void> checked = ValidateVariantArgTypeAndEnum(db, params[i], args[i], i);
        if (checked.IsErr()) {
            return checked;
        }
    }
    for (size_t i = argCount; i < total; ++i) {
        const Result<void> checked = ValidateVariantArgTypeAndEnum(db, params[i], params[i].defaultValue, i);
        if (checked.IsErr()) {
            return checked;
        }
    }

    ScopedVariantBuffer padded;
    for (size_t i = 0; i < argCount; ++i) {
        const Result<void> copied = padded.EmplaceCopy(args[i]);
        if (copied.IsErr()) {
            return copied;
        }
    }
    for (size_t i = argCount; i < total; ++i) {
        const Result<void> copied = padded.EmplaceCopy(params[i].defaultValue);
        if (copied.IsErr()) {
            return copied;
        }
    }
    Result<Variant> called = method.variantCall(instance, Span<const Variant>(padded.Data(), total));
    if (called.IsErr()) {
        return Result<void>::Failure(called.GetError());
    }
    if (called.Value().Validate().IsErr() || called.Value().Type() != method.returnType) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "VariantCall returned wrong type"));
    }
    outResult = std::move(called.Value());
    return Result<void>::Success();
}

} // namespace

Result<void> ValidateCallTarget(const CallTarget& target, const ReflectionEntityRef& expectedEntity) noexcept {
    if (!expectedEntity.IsValid()) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidHandle, "expected entity is invalid"));
    }
    if (target.instance == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "call target instance is null"));
    }
    if (!target.entity.IsValid() || target.entity.worldKey != expectedEntity.worldKey ||
        target.entity.handle.index != expectedEntity.handle.index ||
        target.entity.handle.generation != expectedEntity.handle.generation) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidHandle, "call target entity is stale or mismatched"));
    }
    return Result<void>::Success();
}

bool VariantRawLayout(VariantType type, size_t& outSize, size_t& outAlignment) noexcept {
    const uint8_t index = static_cast<uint8_t>(type);
    if (index >= kVariantTypeCount) {
        return false;
    }
    const RawLayoutEntry entry = kVariantRawLayouts[index];
    if (entry.size == 0) {
        return false;
    }
    outSize = entry.size;
    outAlignment = entry.alignment;
    return true;
}

Result<void> InvokePtrCall(const MethodInfo& method, void* instance, Span<const PtrArgSlot> args,
                           const PtrReturnSlot& returnSlot) noexcept {
    if (method.ptrCall == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::UnsupportedPlatform, "method has no PtrCall entry"));
    }
    if (instance == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "PtrCall instance is null"));
    }
    const size_t parameterCount = method.parameters.Size();
    if (parameterCount > kMaxMethodParameters) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "method has too many parameters"));
    }
    if (parameterCount > 0 && method.parameters.Data() == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "method has null parameter metadata"));
    }
    if (args.Size() != parameterCount) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "PtrCall argument count mismatch"));
    }
    if (parameterCount > 0 && args.Data() == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "PtrCall null arguments buffer"));
    }
    const void* rawPointers[kMaxMethodParameters];
    const ParameterInfo* params = method.parameters.Data();
    const PtrArgSlot* argSlots = args.Data();
    for (size_t i = 0; i < parameterCount; ++i) {
        const ParameterInfo& parameter = params[i];
        const PtrArgSlot& slot = argSlots[i];
        if (!IsKnownVariantType(parameter.variantType)) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidState, "PtrCall parameter has invalid type",
                              static_cast<uint32_t>(i)));
        }
        size_t expectedSize = 0;
        size_t expectedAlignment = 0;
        if (!VariantRawLayout(parameter.variantType, expectedSize, expectedAlignment)) {
            return Result<void>::Failure(MakeError(ErrorCode::UnsupportedPlatform,
                                                   "PtrCall type has no raw layout", static_cast<uint32_t>(i)));
        }
        if (slot.type != parameter.variantType) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidArgument, "PtrCall slot type mismatch", static_cast<uint32_t>(i)));
        }
        if (slot.data == nullptr) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidArgument, "PtrCall slot pointer is null", static_cast<uint32_t>(i)));
        }
        if (slot.sizeBytes != expectedSize || slot.alignment < expectedAlignment ||
            (slot.alignment & (slot.alignment - 1)) != 0) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidAlignment, "PtrCall slot size/alignment mismatch",
                              static_cast<uint32_t>(i)));
        }
        if (!IsPointerAligned(slot.data, slot.alignment)) {
            return Result<void>::Failure(MakeError(ErrorCode::InvalidAlignment, "PtrCall slot pointer misaligned",
                                                   static_cast<uint32_t>(i)));
        }
        const Result<void> payloadValid = ValidatePtrArgPayload(parameter.variantType, slot.data, i);
        if (payloadValid.IsErr()) {
            return payloadValid;
        }
        rawPointers[i] = slot.data;
    }
    void* rawReturn = nullptr;
    if (method.returnType != VariantType::Nil) {
        if (!IsKnownVariantType(method.returnType)) {
            return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "PtrCall return type is invalid"));
        }
        size_t expectedSize = 0;
        size_t expectedAlignment = 0;
        if (!VariantRawLayout(method.returnType, expectedSize, expectedAlignment)) {
            return Result<void>::Failure(MakeError(ErrorCode::UnsupportedPlatform,
                                                   "PtrCall return type has no raw layout"));
        }
        if (returnSlot.data == nullptr) {
            return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "PtrCall return buffer is null"));
        }
        if (returnSlot.sizeBytes < expectedSize || returnSlot.alignment < expectedAlignment ||
            (returnSlot.alignment & (returnSlot.alignment - 1)) != 0) {
            return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidAlignment, "PtrCall return slot size/alignment mismatch"));
        }
        if (!IsPointerAligned(returnSlot.data, returnSlot.alignment)) {
            return Result<void>::Failure(MakeError(ErrorCode::InvalidAlignment, "PtrCall return pointer misaligned"));
        }
        rawReturn = returnSlot.data;
    }
    if (parameterCount == 0) {
        rawPointers[0] = nullptr;
    }
    method.ptrCall(instance, rawPointers, rawReturn);
    return Result<void>::Success();
}

Result<void> InvokeVariantCall(const ClassDB& db, const MethodInfo& method, void* instance, Span<const Variant> args,
                               Variant& outResult) noexcept {
    if (method.variantCall == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::UnsupportedPlatform, "method has no VariantCall entry"));
    }
    if (instance == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "VariantCall instance is null"));
    }
    const Result<void> returnTypeValid = ValidateMethodReturnType(method.returnType);
    if (returnTypeValid.IsErr()) {
        return returnTypeValid;
    }
    const size_t total = method.parameters.Size();
    if (total > kMaxMethodParameters) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "method has too many parameters"));
    }
    if (total > 0 && method.parameters.Data() == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "method has null parameter metadata"));
    }
    const size_t argCount = args.Size();
    if (argCount > total) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "VariantCall argument count mismatch"));
    }
    if (argCount < total) {
        return InvokeVariantCallWithDefaults(db, method, instance, args, outResult);
    }
    if (total > 0 && args.Data() == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "VariantCall null arguments buffer"));
    }

    const ParameterInfo* params = method.parameters.Data();
    const Variant* argData = args.Data();
    for (size_t i = 0; i < total; ++i) {
        const Result<void> paramValid = ValidateMethodParameterType(params[i], i);
        if (paramValid.IsErr()) {
            return paramValid;
        }
    }
    for (size_t i = 0; i < total; ++i) {
        const Result<void> valid = argData[i].Validate();
        if (valid.IsErr()) {
            return Result<void>::Failure(
                    MakeError(valid.Code(), "invalid argument value", static_cast<uint32_t>(i)));
        }
    }
    for (size_t i = 0; i < total; ++i) {
        const Result<void> checked = ValidateVariantArgTypeAndEnum(db, params[i], argData[i], i);
        if (checked.IsErr()) {
            return checked;
        }
    }
    Result<Variant> called = method.variantCall(instance, args);
    if (called.IsErr()) {
        return Result<void>::Failure(called.GetError());
    }
    if (called.Value().Validate().IsErr() || called.Value().Type() != method.returnType) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "VariantCall returned wrong type"));
    }
    outResult = std::move(called.Value());
    return Result<void>::Success();
}

Result<void> CallVariant(const ClassDB& db, TypeID typeId, MethodID methodId, void* instance, Span<const Variant> args,
                         Variant& outResult) noexcept {
    const TypeInfo* type = db.FindById(typeId);
    if (type == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "unknown type id"));
    }
    const MethodInfo* method = FindMethodById(type, methodId);
    if (method == nullptr) {
        return Result<void>::Failure(MakeError(ErrorCode::NotFound, "method id not found in type"));
    }
    return InvokeVariantCall(db, *method, instance, args, outResult);
}

Result<Variant> CallVariantByName(const ClassDB& db, TypeID typeId, StringName methodName, void* instance,
                                  Span<const Variant> args) noexcept {
    if (!methodName.IsValid()) {
        return Result<Variant>::Failure(MakeError(ErrorCode::InvalidArgument, "method name is invalid"));
    }
    if (methodName.View().Data() == nullptr) {
        return Result<Variant>::Failure(MakeError(ErrorCode::InvalidHandle, "stale method name"));
    }
    if (args.Size() > kMaxMethodParameters) {
        return Result<Variant>::Failure(MakeError(ErrorCode::OutOfCapacity, "too many call arguments"));
    }
    if (args.Size() > 0 && args.Data() == nullptr) {
        return Result<Variant>::Failure(MakeError(ErrorCode::InvalidArgument, "CallVariantByName null arguments buffer"));
    }
    VariantType argumentTypes[kMaxMethodParameters];
    for (size_t i = 0; i < args.Size(); ++i) {
        const Result<void> valid = args[i].Validate();
        if (valid.IsErr()) {
            return Result<Variant>::Failure(valid.GetError());
        }
        argumentTypes[i] = args[i].Type();
    }
    const Result<MethodID> resolved =
            db.ResolveMethod(typeId, methodName, Span<const VariantType>(argumentTypes, args.Size()));
    if (resolved.IsErr()) {
        return Result<Variant>::Failure(resolved.GetError());
    }
    const TypeInfo* type = db.FindById(typeId);
    const MethodInfo* method = FindMethodById(type, resolved.Value());
    if (method == nullptr) {
        return Result<Variant>::Failure(MakeError(ErrorCode::NotFound, "resolved method missing from type"));
    }
    Variant result;
    const Result<void> called = InvokeVariantCall(db, *method, instance, args, result);
    if (called.IsErr()) {
        return Result<Variant>::Failure(called.GetError());
    }
    return Result<Variant>::Success(std::move(result));
}

} // namespace nova
