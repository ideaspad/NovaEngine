#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "registry/class_db.hpp"
#include "value/value_types.hpp"
#include "value/variant.hpp"

namespace nova {

// A call target binds the native instance with its full world+local entity
// identity (CALL-01..03). Invalid or expired targets are rejected before any
// callee code runs.
struct CallTarget {
    void* instance = nullptr;
    ReflectionEntityRef entity{};
};

[[nodiscard]] Result<void> ValidateCallTarget(const CallTarget& target, const ReflectionEntityRef& expectedEntity) noexcept;

// Static direct-call baseline (CALL-01). Typed C++ function pointer entry;
// there is no Variant boxing and no heap allocation.
template <typename R, typename... Args>
[[nodiscard]] Result<R> CallDirect(const CallTarget& target, const ReflectionEntityRef& expectedEntity,
                                   R (*function)(void*, Args...), Args... args) noexcept {
    if (function == nullptr) {
        return Result<R>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("Reflection.Call"), StringView("null direct function"), 0});
    }
    const Result<void> valid = ValidateCallTarget(target, expectedEntity);
    if (valid.IsErr()) {
        return Result<R>::Failure(valid.GetError());
    }
    if constexpr (std::is_void_v<R>) {
        function(target.instance, args...);
        return Result<R>::Success();
    } else {
        return Result<R>::Success(function(target.instance, args...));
    }
}

// PtrCall slot descriptors (CALL-02). Validation compares the slot type, size
// and alignment with the reflected parameter type and checks the actual pointer
// address alignment before invoking the typed thunk.
struct PtrArgSlot {
    const void* data = nullptr;
    size_t sizeBytes = 0;
    size_t alignment = 1;
    VariantType type = VariantType::Nil;
};

struct PtrReturnSlot {
    void* data = nullptr;
    size_t sizeBytes = 0;
    size_t alignment = 1;
};

// Raw native slot layout for a Variant type. Returns false for Nil, Array,
// Dictionary and unrecognized tags.
[[nodiscard]] bool VariantRawLayout(VariantType type, size_t& outSize, size_t& outAlignment) noexcept;

[[nodiscard]] Result<void> InvokePtrCall(const MethodInfo& method, void* instance, Span<const PtrArgSlot> args,
                                         const PtrReturnSlot& returnSlot) noexcept;

// Dynamic VariantCall (CALL-03). Validates argument count, types, enum values
// and fills missing trailing defaults before invoking method.variantCall.
// Any failure leaves outResult untouched.
[[nodiscard]] Result<void> InvokeVariantCall(const ClassDB& db, const MethodInfo& method, void* instance,
                                             Span<const Variant> args, Variant& outResult) noexcept;

[[nodiscard]] Result<void> CallVariant(const ClassDB& db, TypeID typeId, MethodID methodId, void* instance,
                                       Span<const Variant> args, Variant& outResult) noexcept;

[[nodiscard]] Result<Variant> CallVariantByName(const ClassDB& db, TypeID typeId, StringName methodName,
                                                void* instance, Span<const Variant> args) noexcept;

} // namespace nova
