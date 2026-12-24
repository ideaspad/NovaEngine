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
    static_assert(sizeof...(Args) <= kMaxMethodParameters, "CallDirect argument count exceeds kMaxMethodParameters");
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

[[nodiscard]] constexpr bool IsPowerOfTwoAlignment(size_t alignment) noexcept {
    return alignment != 0 && (alignment & (alignment - 1)) == 0;
}

[[nodiscard]] inline bool IsAlignedCallPointer(const void* ptr, size_t alignment) noexcept {
    if (ptr == nullptr || !IsPowerOfTwoAlignment(alignment)) {
        return false;
    }
    return (reinterpret_cast<uintptr_t>(ptr) & (alignment - 1)) == 0;
}

[[nodiscard]] constexpr bool IsCallTargetWellFormed(const CallTarget& target) noexcept {
    return target.instance != nullptr && target.entity.IsValid();
}

[[nodiscard]] constexpr bool IsCallTargetMatching(const CallTarget& target,
                                                  const ReflectionEntityRef& expectedEntity) noexcept {
    return expectedEntity.IsValid() && target.instance != nullptr && target.entity == expectedEntity;
}

[[nodiscard]] constexpr bool IsPtrCallSupportedVariantType(VariantType type) noexcept {
    return IsSupportedVariantType(type) && type != VariantType::Nil;
}

[[nodiscard]] constexpr bool IsValidCallArgumentCount(size_t count) noexcept {
    return count <= kMaxMethodParameters;
}

template <typename T>
[[nodiscard]] constexpr bool IsValidCallSpan(Span<const T> span) noexcept {
    return IsValidCallArgumentCount(span.Size()) && (span.Size() == 0 || span.Data() != nullptr);
}

[[nodiscard]] inline bool IsPtrArgSlotWellFormed(const PtrArgSlot& slot) noexcept {
    return IsPtrCallSupportedVariantType(slot.type) && slot.data != nullptr && slot.sizeBytes != 0 &&
           IsAlignedCallPointer(slot.data, slot.alignment);
}

[[nodiscard]] inline bool IsPtrReturnSlotWellFormed(const PtrReturnSlot& slot, bool expectReturn) noexcept {
    if (!expectReturn) {
        return true;
    }
    return slot.data != nullptr && slot.sizeBytes != 0 && IsAlignedCallPointer(slot.data, slot.alignment);
}

template <typename T>
[[nodiscard]] inline PtrArgSlot MakePtrArgSlot(const T* value, VariantType type) noexcept {
    if (value == nullptr) {
        return PtrArgSlot{nullptr, 0, alignof(T), type};
    }
    return PtrArgSlot{value, sizeof(T), alignof(T), type};
}

template <typename T>
[[nodiscard]] inline PtrReturnSlot MakePtrReturnSlot(T* storage) noexcept {
    if (storage == nullptr) {
        return PtrReturnSlot{nullptr, 0, alignof(T)};
    }
    return PtrReturnSlot{storage, sizeof(T), alignof(T)};
}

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

// ABI / layout and inline guard invariants (portable across x64 and wasm32).
static_assert(std::is_standard_layout_v<CallTarget> && std::is_trivially_copyable_v<CallTarget> &&
                      std::is_trivially_destructible_v<CallTarget>,
              "CallTarget must remain trivially copyable and standard layout");
static_assert(sizeof(CallTarget) == 24 && alignof(CallTarget) == 8, "CallTarget ABI layout mismatch");
static_assert(offsetof(CallTarget, instance) == 0 && offsetof(CallTarget, entity) == 8,
              "CallTarget field offsets mismatch");

static_assert(std::is_standard_layout_v<PtrArgSlot> && std::is_trivially_copyable_v<PtrArgSlot> &&
                      std::is_trivially_destructible_v<PtrArgSlot>,
              "PtrArgSlot must remain trivially copyable and standard layout");
static_assert(sizeof(PtrArgSlot) == 4 * sizeof(size_t) && alignof(PtrArgSlot) == alignof(size_t),
              "PtrArgSlot ABI layout mismatch");
static_assert(offsetof(PtrArgSlot, data) == 0 && offsetof(PtrArgSlot, sizeBytes) == sizeof(const void*) &&
                      offsetof(PtrArgSlot, alignment) == sizeof(const void*) + sizeof(size_t) &&
                      offsetof(PtrArgSlot, type) == sizeof(const void*) + 2 * sizeof(size_t),
              "PtrArgSlot field offsets mismatch");

static_assert(std::is_standard_layout_v<PtrReturnSlot> && std::is_trivially_copyable_v<PtrReturnSlot> &&
                      std::is_trivially_destructible_v<PtrReturnSlot>,
              "PtrReturnSlot must remain trivially copyable and standard layout");
static_assert(sizeof(PtrReturnSlot) == 3 * sizeof(size_t) && alignof(PtrReturnSlot) == alignof(size_t),
              "PtrReturnSlot ABI layout mismatch");
static_assert(offsetof(PtrReturnSlot, data) == 0 && offsetof(PtrReturnSlot, sizeBytes) == sizeof(void*) &&
                      offsetof(PtrReturnSlot, alignment) == sizeof(void*) + sizeof(size_t),
              "PtrReturnSlot field offsets mismatch");

static_assert(!IsPowerOfTwoAlignment(0) && IsPowerOfTwoAlignment(1) && IsPowerOfTwoAlignment(8) &&
              !IsPowerOfTwoAlignment(3));
static_assert(!IsCallTargetWellFormed(CallTarget{}));
static_assert(IsPtrCallSupportedVariantType(VariantType::Int64) &&
              IsPtrCallSupportedVariantType(VariantType::Callable) &&
              !IsPtrCallSupportedVariantType(VariantType::Nil) &&
              !IsPtrCallSupportedVariantType(VariantType::Array) &&
              !IsPtrCallSupportedVariantType(VariantType::Dictionary) &&
              !IsPtrCallSupportedVariantType(static_cast<VariantType>(kVariantTypeCount)));
static_assert(IsValidCallArgumentCount(0) && IsValidCallArgumentCount(kMaxMethodParameters) &&
              !IsValidCallArgumentCount(kMaxMethodParameters + 1));

} // namespace nova
