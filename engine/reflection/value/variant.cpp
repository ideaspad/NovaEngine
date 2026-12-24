#include "variant.hpp"

#include <math.h>
#include <string.h>
#include <new>
#include <utility>

#include "memory/ownership.hpp"

namespace nova {

struct VariantStringPayload {
    SharedCount count;
    AllocatorContext allocator;
    String value;

    explicit VariantStringPayload(AllocatorContext context) noexcept
        : count(1), allocator(context), value(context) {}
    VariantStringPayload(const VariantStringPayload&) = delete;
    VariantStringPayload& operator=(const VariantStringPayload&) = delete;
};

namespace {

[[nodiscard]] Error MakeError(ErrorCode code, const char* message, uint32_t position = 0) noexcept {
    return Error{code, StringView("Reflection.Variant"), StringView(message), position};
}

[[nodiscard]] uint32_t SaturatePosition(size_t offset) noexcept {
    return offset > static_cast<size_t>(UINT32_MAX) ? UINT32_MAX : static_cast<uint32_t>(offset);
}

} // namespace

void Variant::CopyConstructNonTrivial(const Variant& other) noexcept {
    if (other.m_type == VariantType::StringName || other.m_type == VariantType::Callable || other.Validate().IsOk()) {
        (void)CopyPayloadFrom(other);
    }
}

Variant& Variant::operator=(const Variant& other) noexcept {
    if (this != &other) {
        if (static_cast<uint8_t>(other.m_type) <= static_cast<uint8_t>(VariantType::AssetHandle)) [[likely]] {
            if (m_type == VariantType::String) [[unlikely]] {
                ReleaseStringPayload();
            }
            m_type = other.m_type;
            m_data = other.m_data;
        } else if (m_type == VariantType::String && other.m_type == VariantType::String &&
                   m_data.refCountedPtr != nullptr && m_data.refCountedPtr == other.m_data.refCountedPtr) {
            if (other.Validate().IsErr()) {
                Reset();
            }
        } else if (other.m_type == VariantType::StringName || other.m_type == VariantType::Callable ||
                   other.Validate().IsOk()) {
            Variant temporary;
            if (temporary.CopyPayloadFrom(other)) {
                Reset();
                m_type = temporary.m_type;
                m_data = temporary.m_data;
                temporary.m_type = VariantType::Nil;
                temporary.m_data = Payload{};
            } else {
                Reset();
            }
        } else {
            Reset();
        }
    }
    return *this;
}

void Variant::ReleaseStringPayload() noexcept {
    VariantStringPayload* payload = static_cast<VariantStringPayload*>(m_data.refCountedPtr);
    m_data.refCountedPtr = nullptr;
    if (payload != nullptr) {
        if (payload->count.TryRelease() == RefReleaseResult::DroppedToZero) {
            const AllocatorContext allocator = payload->allocator;
            payload->~VariantStringPayload();
            allocator.DeallocateRaw(payload, sizeof(VariantStringPayload), alignof(VariantStringPayload));
        }
    }
}

void Variant::Reset() noexcept {
    if (m_type == VariantType::String) {
        ReleaseStringPayload();
    }
    m_type = VariantType::Nil;
    for (size_t i = 0; i < sizeof(m_reserved); ++i) {
        m_reserved[i] = 0;
    }
    m_data = Payload{};
}

const StringName* Variant::StringNamePtr() const noexcept {
    return std::launder(reinterpret_cast<const StringName*>(m_data.raw));
}

StringName* Variant::StringNamePtr() noexcept {
    return std::launder(reinterpret_cast<StringName*>(m_data.raw));
}

void Variant::StoreVec4(Payload& payload, float a, float b, float c, float d) noexcept {
    payload.vec4[0] = a;
    payload.vec4[1] = b;
    payload.vec4[2] = c;
    payload.vec4[3] = d;
}

bool Variant::CopyPayloadFrom(const Variant& other) noexcept {
    switch (other.m_type) {
        case VariantType::Nil:
            break;
        case VariantType::Bool:
            m_data.b = other.m_data.b;
            break;
        case VariantType::Int64:
            m_data.i64 = other.m_data.i64;
            break;
        case VariantType::Float64:
            m_data.f64 = other.m_data.f64;
            break;
        case VariantType::Vec2:
        case VariantType::Vec3:
        case VariantType::Vec4:
        case VariantType::Quat:
        case VariantType::Color:
        case VariantType::Rect2:
            StoreVec4(m_data, other.m_data.vec4[0], other.m_data.vec4[1], other.m_data.vec4[2],
                      other.m_data.vec4[3]);
            break;
        case VariantType::EntityHandle:
            m_data.entityHandle = other.m_data.entityHandle;
            break;
        case VariantType::AssetHandle:
            m_data.assetHandle = other.m_data.assetHandle;
            break;
        case VariantType::StringName:
            ::new (static_cast<void*>(m_data.raw)) StringName(*other.StringNamePtr());
            break;
        case VariantType::String: {
            VariantStringPayload* payload = static_cast<VariantStringPayload*>(other.m_data.refCountedPtr);
            if (payload == nullptr || !payload->count.TryRetain()) {
                return false;
            }
            m_data.refCountedPtr = payload;
            break;
        }
        case VariantType::Callable:
            m_data.callable = other.m_data.callable;
            break;
        case VariantType::Array:
        case VariantType::Dictionary:
        default:
            return false;
    }
    m_type = other.m_type;
    return true;
}

Result<void> Variant::ValidateNonTrivial() const noexcept {
    if (!IsKnownVariantType(m_type)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "unrecognized variant tag",
                                               static_cast<uint32_t>(m_type)));
    }
    switch (m_type) {
        case VariantType::Nil:
        case VariantType::Bool:
        case VariantType::Int64:
        case VariantType::Float64:
        case VariantType::Vec2:
        case VariantType::Vec3:
        case VariantType::Vec4:
        case VariantType::Quat:
        case VariantType::Color:
        case VariantType::Rect2:
        case VariantType::EntityHandle:
        case VariantType::AssetHandle:
            return Result<void>::Success();
        case VariantType::StringName:
            if (!StringNamePtr()->IsValid()) {
                return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid StringName payload"));
            }
            if (StringNamePtr()->View().Data() == nullptr) {
                return Result<void>::Failure(MakeError(ErrorCode::InvalidHandle, "stale StringName payload"));
            }
            return Result<void>::Success();
        case VariantType::String: {
            const VariantStringPayload* payload = static_cast<const VariantStringPayload*>(m_data.refCountedPtr);
            if (payload == nullptr || payload->count.Count() == 0) {
                return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "invalid String payload"));
            }
            const Utf8Validation utf8 = payload->value.CheckUtf8();
            if (!utf8.IsValid()) {
                return Result<void>::Failure(MakeError(ErrorCode::InvalidEncoding, "invalid UTF-8 String payload",
                                                       SaturatePosition(utf8.errorOffset)));
            }
            return Result<void>::Success();
        }
        case VariantType::Callable:
            if (!m_data.callable.target.IsValid() || m_data.callable.methodId == 0) {
                return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid Callable payload"));
            }
            return Result<void>::Success();
        case VariantType::Array:
        case VariantType::Dictionary:
            return Result<void>::Failure(MakeError(ErrorCode::UnsupportedPlatform,
                                                   "Array/Dictionary variant payload unsupported in this wave",
                                                   static_cast<uint32_t>(m_type)));
    }
    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "unrecognized variant tag"));
}

void Variant::SetNil() noexcept { Reset(); }

void Variant::SetBool(bool value) noexcept {
    Reset();
    m_type = VariantType::Bool;
    m_data.b = value;
}

void Variant::SetInt64(int64_t value) noexcept {
    Reset();
    m_type = VariantType::Int64;
    m_data.i64 = value;
}

void Variant::SetFloat64(double value) noexcept {
    Reset();
    m_type = VariantType::Float64;
    m_data.f64 = value;
}

void Variant::SetVec2(const Vec2& value) noexcept {
    Reset();
    m_type = VariantType::Vec2;
    StoreVec4(m_data, value.x, value.y, 0.0f, 0.0f);
}

void Variant::SetVec3(const Vec3& value) noexcept {
    Reset();
    m_type = VariantType::Vec3;
    StoreVec4(m_data, value.x, value.y, value.z, 0.0f);
}

void Variant::SetVec4(const Vec4& value) noexcept {
    Reset();
    m_type = VariantType::Vec4;
    StoreVec4(m_data, value.x, value.y, value.z, value.w);
}

void Variant::SetQuat(const Quat& value) noexcept {
    Reset();
    m_type = VariantType::Quat;
    StoreVec4(m_data, value.x, value.y, value.z, value.w);
}

void Variant::SetColor(const Color& value) noexcept {
    Reset();
    m_type = VariantType::Color;
    StoreVec4(m_data, value.r, value.g, value.b, value.a);
}

void Variant::SetRect2(const Rect2& value) noexcept {
    Reset();
    m_type = VariantType::Rect2;
    StoreVec4(m_data, value.position.x, value.position.y, value.size.x, value.size.y);
}

void Variant::SetEntityHandle(const ReflectionEntityHandle& value) noexcept {
    Reset();
    m_type = VariantType::EntityHandle;
    m_data.entityHandle = value;
}

void Variant::SetAssetHandle(const AssetHandle& value) noexcept {
    Reset();
    m_type = VariantType::AssetHandle;
    m_data.assetHandle = value;
}

void Variant::SetStringName(const StringName& value) noexcept {
    Reset();
    m_type = VariantType::StringName;
    ::new (static_cast<void*>(m_data.raw)) StringName(value);
}

void Variant::SetCallable(const CallableRef& value) noexcept {
    Reset();
    m_type = VariantType::Callable;
    m_data.callable = value;
}

bool Variant::TrySetString(AllocatorContext allocator, StringView value) noexcept {
    if (!allocator.IsValid() || (value.Size() > 0 && value.Data() == nullptr) || !value.CheckUtf8().IsValid()) {
        return false;
    }
    void* memory = allocator.AllocateRaw(sizeof(VariantStringPayload), alignof(VariantStringPayload));
    if (memory == nullptr) {
        return false;
    }
    VariantStringPayload* payload = ::new (memory) VariantStringPayload(allocator);
    if (!payload->value.TryAssign(value)) {
        payload->~VariantStringPayload();
        allocator.DeallocateRaw(memory, sizeof(VariantStringPayload), alignof(VariantStringPayload));
        return false;
    }
    Reset();
    m_type = VariantType::String;
    m_data.refCountedPtr = payload;
    return true;
}

Result<Variant> Variant::TryFromString(AllocatorContext allocator, StringView value) noexcept {
    if (!allocator.IsValid()) {
        return Result<Variant>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid string allocator"));
    }
    if (value.Size() > 0 && value.Data() == nullptr) {
        return Result<Variant>::Failure(MakeError(ErrorCode::InvalidArgument, "null string data"));
    }
    const Utf8Validation utf8 = value.CheckUtf8();
    if (!utf8.IsValid()) {
        return Result<Variant>::Failure(MakeError(ErrorCode::InvalidEncoding, "invalid UTF-8 string",
                                                  SaturatePosition(utf8.errorOffset)));
    }
    Variant result;
    if (!result.TrySetString(allocator, value)) {
        return Result<Variant>::Failure(MakeError(ErrorCode::OutOfMemory, "string payload allocation failed"));
    }
    return Result<Variant>::Success(std::move(result));
}

Result<void> Variant::TryCopyFrom(const Variant& other) noexcept {
    const Result<void> validation = other.Validate();
    if (validation.IsErr()) {
        return Result<void>::Failure(validation.GetError());
    }
    if (this == &other) {
        return Result<void>::Success();
    }
    if (m_type == VariantType::String && other.m_type == VariantType::String &&
        m_data.refCountedPtr != nullptr && m_data.refCountedPtr == other.m_data.refCountedPtr) {
        return Result<void>::Success();
    }
    if (static_cast<uint8_t>(other.m_type) <= static_cast<uint8_t>(VariantType::AssetHandle)) [[likely]] {
        if (m_type == VariantType::String) [[unlikely]] {
            ReleaseStringPayload();
        }
        m_type = other.m_type;
        m_data = other.m_data;
        return Result<void>::Success();
    }
    Variant temporary;
    if (!temporary.CopyPayloadFrom(other)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "variant payload retain failed"));
    }
    Reset();
    m_type = temporary.m_type;
    m_data = temporary.m_data;
    temporary.m_type = VariantType::Nil;
    temporary.m_data = Payload{};
    return Result<void>::Success();
}

Variant Variant::FromVec2(const Vec2& value) noexcept {
    Variant result;
    result.SetVec2(value);
    return result;
}

Variant Variant::FromVec3(const Vec3& value) noexcept {
    Variant result;
    result.SetVec3(value);
    return result;
}

Variant Variant::FromVec4(const Vec4& value) noexcept {
    Variant result;
    result.SetVec4(value);
    return result;
}

Variant Variant::FromQuat(const Quat& value) noexcept {
    Variant result;
    result.SetQuat(value);
    return result;
}

Variant Variant::FromColor(const Color& value) noexcept {
    Variant result;
    result.SetColor(value);
    return result;
}

Variant Variant::FromRect2(const Rect2& value) noexcept {
    Variant result;
    result.SetRect2(value);
    return result;
}

Variant Variant::FromEntityHandle(const ReflectionEntityHandle& value) noexcept {
    Variant result;
    result.SetEntityHandle(value);
    return result;
}

Variant Variant::FromAssetHandle(const AssetHandle& value) noexcept {
    Variant result;
    result.SetAssetHandle(value);
    return result;
}

Variant Variant::FromStringName(const StringName& value) noexcept {
    Variant result;
    result.SetStringName(value);
    return result;
}

Variant Variant::FromCallable(const CallableRef& value) noexcept {
    Variant result;
    result.SetCallable(value);
    return result;
}

bool Variant::TryGetVec2(Vec2& out) const noexcept {
    if (m_type != VariantType::Vec2) {
        return false;
    }
    out = Vec2(m_data.vec4[0], m_data.vec4[1]);
    return true;
}

bool Variant::TryGetVec3(Vec3& out) const noexcept {
    if (m_type != VariantType::Vec3) {
        return false;
    }
    out = Vec3{m_data.vec4[0], m_data.vec4[1], m_data.vec4[2]};
    return true;
}

bool Variant::TryGetVec4(Vec4& out) const noexcept {
    if (m_type != VariantType::Vec4) {
        return false;
    }
    out = Vec4{m_data.vec4[0], m_data.vec4[1], m_data.vec4[2], m_data.vec4[3]};
    return true;
}

bool Variant::TryGetQuat(Quat& out) const noexcept {
    if (m_type != VariantType::Quat) {
        return false;
    }
    out = Quat{m_data.vec4[0], m_data.vec4[1], m_data.vec4[2], m_data.vec4[3]};
    return true;
}

bool Variant::TryGetColor(Color& out) const noexcept {
    if (m_type != VariantType::Color) {
        return false;
    }
    out = Color{m_data.vec4[0], m_data.vec4[1], m_data.vec4[2], m_data.vec4[3]};
    return true;
}

bool Variant::TryGetRect2(Rect2& out) const noexcept {
    if (m_type != VariantType::Rect2) {
        return false;
    }
    out = Rect2(Vec2(m_data.vec4[0], m_data.vec4[1]), Vec2(m_data.vec4[2], m_data.vec4[3]));
    return true;
}

bool Variant::TryGetEntityHandle(ReflectionEntityHandle& out) const noexcept {
    if (m_type != VariantType::EntityHandle) {
        return false;
    }
    out = m_data.entityHandle;
    return true;
}

bool Variant::TryGetAssetHandle(AssetHandle& out) const noexcept {
    if (m_type != VariantType::AssetHandle) {
        return false;
    }
    out = m_data.assetHandle;
    return true;
}

bool Variant::TryGetStringName(StringName& out) const noexcept {
    if (m_type != VariantType::StringName || !StringNamePtr()->IsValid() ||
        StringNamePtr()->View().Data() == nullptr) {
        return false;
    }
    out = *StringNamePtr();
    return true;
}

bool Variant::TryGetCallable(CallableRef& out) const noexcept {
    if (m_type != VariantType::Callable) {
        return false;
    }
    out = m_data.callable;
    return true;
}

StringView Variant::AsStringView() const noexcept {
    if (m_type != VariantType::String) {
        return StringView();
    }
    const VariantStringPayload* payload = static_cast<const VariantStringPayload*>(m_data.refCountedPtr);
    if (payload == nullptr) {
        return StringView();
    }
    return payload->value.View();
}

uint32_t Variant::StringUseCount() const noexcept {
    if (m_type != VariantType::String) {
        return 0;
    }
    const VariantStringPayload* payload = static_cast<const VariantStringPayload*>(m_data.refCountedPtr);
    return payload != nullptr ? payload->count.Count() : 0;
}

Result<void> Variant::TryConvertTo(VariantType target, AllocatorContext allocator, Variant& out) const noexcept {
    const Result<void> validation = Validate();
    if (validation.IsErr()) {
        return Result<void>::Failure(validation.GetError());
    }
    if (!IsSupportedVariantType(target)) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument,
                                               "conversion target is not a supported variant type",
                                               static_cast<uint32_t>(target)));
    }
    if (target == m_type) {
        Variant copy;
        if (!copy.CopyPayloadFrom(*this)) {
            return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "variant payload retain failed"));
        }
        out = std::move(copy);
        return Result<void>::Success();
    }
    switch (m_type) {
        case VariantType::Bool: {
            const bool value = m_data.b;
            if (target == VariantType::Int64) {
                out = Variant::FromInt64(value ? 1 : 0);
                return Result<void>::Success();
            }
            if (target == VariantType::Float64) {
                out = Variant::FromFloat64(value ? 1.0 : 0.0);
                return Result<void>::Success();
            }
            break;
        }
        case VariantType::Int64: {
            const int64_t value = m_data.i64;
            if (target == VariantType::Bool) {
                if (value != 0 && value != 1) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument,
                                                           "lossy Int64->Bool conversion rejected"));
                }
                out = Variant::FromBool(value == 1);
                return Result<void>::Success();
            }
            if (target == VariantType::Float64) {
                const double converted = static_cast<double>(value);
                constexpr double kMinInt64 = -9223372036854775808.0;
                constexpr double kLimitInt64 = 9223372036854775808.0;
                if (!isfinite(converted) || !(converted >= kMinInt64 && converted < kLimitInt64) ||
                    static_cast<int64_t>(converted) != value) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument,
                                                           "lossy Int64->Float64 conversion rejected"));
                }
                out = Variant::FromFloat64(converted);
                return Result<void>::Success();
            }
            break;
        }
        case VariantType::Float64: {
            const double value = m_data.f64;
            if (target == VariantType::Int64) {
                constexpr double kMinInt64 = -9223372036854775808.0;
                constexpr double kLimitInt64 = 9223372036854775808.0;
                if (!isfinite(value) || !(value >= kMinInt64 && value < kLimitInt64)) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument,
                                                           "Float64->Int64 conversion out of range or non-finite"));
                }
                const int64_t truncated = static_cast<int64_t>(value);
                if (static_cast<double>(truncated) != value) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument,
                                                           "lossy Float64->Int64 conversion rejected"));
                }
                out = Variant::FromInt64(truncated);
                return Result<void>::Success();
            }
            if (target == VariantType::Bool) {
                if (!isfinite(value) || (value != 0.0 && value != 1.0)) {
                    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument,
                                                           "lossy Float64->Bool conversion rejected"));
                }
                out = Variant::FromBool(value == 1.0);
                return Result<void>::Success();
            }
            break;
        }
        case VariantType::StringName: {
            if (target == VariantType::String) {
                Result<Variant> temporary = Variant::TryFromString(allocator, StringNamePtr()->View());
                if (temporary.IsErr()) {
                    return Result<void>::Failure(temporary.GetError());
                }
                out = std::move(temporary.Value());
                return Result<void>::Success();
            }
            break;
        }
        default:
            break;
    }
    return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "lossy or unsupported variant conversion",
                                           static_cast<uint32_t>(m_type) * 256u +
                                                   static_cast<uint32_t>(target)));
}

Result<Variant> Variant::Convert(const Variant& source, VariantType target, AllocatorContext allocator) noexcept {
    Variant result;
    const Result<void> converted = source.TryConvertTo(target, allocator, result);
    if (converted.IsErr()) {
        return Result<Variant>::Failure(converted.GetError());
    }
    return Result<Variant>::Success(std::move(result));
}

} // namespace nova
