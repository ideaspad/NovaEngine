#pragma once

#include <stddef.h>
#include <stdint.h>
#include <new>
#include <type_traits>

#include "value_types.hpp"
#include "memory/allocator.hpp"
#include "math/vec2.hpp"
#include "math/rect2.hpp"
#include "sequence/error.hpp"
#include "text/string.hpp"
#include "text/string_name.hpp"
#include "text/string_view.hpp"

namespace nova {

struct VariantStringPayload;

// Fixed-size dynamic value (VAL-01..03, docs/scripting.md §2.1).
// sizeof(Variant) == 32 and alignof(Variant) == 8 on both x64 and wasm32.
// Active members are constructed, copied, moved and destroyed by tag:
//   - String owns a refcounted immutable byte payload (COW on assignment);
//   - StringName is stored inline in the 24-byte payload;
//   - all other supported tags are trivial values.
struct alignas(8) Variant {
    Variant() noexcept = default;
    Variant(const Variant& other) noexcept : m_type(VariantType::Nil), m_reserved{}, m_data{} {
        if (static_cast<uint8_t>(other.m_type) <= static_cast<uint8_t>(VariantType::AssetHandle)) [[likely]] {
            m_type = other.m_type;
            m_data = other.m_data;
        } else {
            CopyConstructNonTrivial(other);
        }
    }
    Variant(Variant&& other) noexcept : m_type(other.m_type), m_reserved{}, m_data(other.m_data) {
        other.m_type = VariantType::Nil;
        other.m_data = Payload{};
    }
    Variant& operator=(const Variant& other) noexcept;
    Variant& operator=(Variant&& other) noexcept {
        if (this != &other) {
            const VariantType nextType = other.m_type;
            const Payload nextData = other.m_data;
            other.m_type = VariantType::Nil;
            other.m_data = Payload{};
            if (m_type == VariantType::String) [[unlikely]] {
                ReleaseStringPayload();
            }
            m_type = nextType;
            m_data = nextData;
        }
        return *this;
    }
    ~Variant() {
        if (m_type == VariantType::String) [[unlikely]] {
            ReleaseStringPayload();
        }
    }

    [[nodiscard]] static Variant FromBool(bool value) noexcept {
        Variant result;
        result.m_type = VariantType::Bool;
        result.m_data.b = value;
        return result;
    }
    [[nodiscard]] static Variant FromInt64(int64_t value) noexcept {
        Variant result;
        result.m_type = VariantType::Int64;
        result.m_data.i64 = value;
        return result;
    }
    [[nodiscard]] static Variant FromFloat64(double value) noexcept {
        Variant result;
        result.m_type = VariantType::Float64;
        result.m_data.f64 = value;
        return result;
    }
    [[nodiscard]] static Variant FromVec2(const Vec2& value) noexcept;
    [[nodiscard]] static Variant FromVec3(const Vec3& value) noexcept;
    [[nodiscard]] static Variant FromVec4(const Vec4& value) noexcept;
    [[nodiscard]] static Variant FromQuat(const Quat& value) noexcept;
    [[nodiscard]] static Variant FromColor(const Color& value) noexcept;
    [[nodiscard]] static Variant FromRect2(const Rect2& value) noexcept;
    [[nodiscard]] static Variant FromEntityHandle(const ReflectionEntityHandle& value) noexcept;
    [[nodiscard]] static Variant FromAssetHandle(const AssetHandle& value) noexcept;
    [[nodiscard]] static Variant FromStringName(const StringName& value) noexcept;
    [[nodiscard]] static Variant FromCallable(const CallableRef& value) noexcept;
    [[nodiscard]] static Result<Variant> TryFromString(AllocatorContext allocator, StringView value) noexcept;

    void SetNil() noexcept;
    void SetBool(bool value) noexcept;
    void SetInt64(int64_t value) noexcept;
    void SetFloat64(double value) noexcept;
    void SetVec2(const Vec2& value) noexcept;
    void SetVec3(const Vec3& value) noexcept;
    void SetVec4(const Vec4& value) noexcept;
    void SetQuat(const Quat& value) noexcept;
    void SetColor(const Color& value) noexcept;
    void SetRect2(const Rect2& value) noexcept;
    void SetEntityHandle(const ReflectionEntityHandle& value) noexcept;
    void SetAssetHandle(const AssetHandle& value) noexcept;
    void SetStringName(const StringName& value) noexcept;
    void SetCallable(const CallableRef& value) noexcept;

    // Construction/failure semantics: on failure the previous Variant value is
    // left completely unchanged and no payload allocation remains live.
    [[nodiscard]] bool TrySetString(AllocatorContext allocator, StringView value) noexcept;
    [[nodiscard]] Result<void> TryCopyFrom(const Variant& other) noexcept;

    [[nodiscard]] Result<void> Validate() const noexcept {
        if (static_cast<uint8_t>(m_type) <= static_cast<uint8_t>(VariantType::AssetHandle)) [[likely]] {
            return Result<void>::Success();
        }
        return ValidateNonTrivial();
    }
    [[nodiscard]] Result<void> TryConvertTo(VariantType target, AllocatorContext allocator,
                                            Variant& out) const noexcept;
    [[nodiscard]] static Result<Variant> Convert(const Variant& source, VariantType target,
                                                 AllocatorContext allocator) noexcept;

    [[nodiscard]] VariantType Type() const noexcept { return m_type; }
    [[nodiscard]] bool IsNil() const noexcept { return m_type == VariantType::Nil; }
    [[nodiscard]] const char* TypeName() const noexcept { return VariantTypeName(m_type); }

    [[nodiscard]] bool TryGetBool(bool& out) const noexcept {
        if (m_type != VariantType::Bool) {
            return false;
        }
        out = m_data.b;
        return true;
    }
    [[nodiscard]] bool TryGetInt64(int64_t& out) const noexcept {
        if (m_type != VariantType::Int64) {
            return false;
        }
        out = m_data.i64;
        return true;
    }
    [[nodiscard]] bool TryGetFloat64(double& out) const noexcept {
        if (m_type != VariantType::Float64) {
            return false;
        }
        out = m_data.f64;
        return true;
    }
    [[nodiscard]] bool TryGetVec2(Vec2& out) const noexcept;
    [[nodiscard]] bool TryGetVec3(Vec3& out) const noexcept;
    [[nodiscard]] bool TryGetVec4(Vec4& out) const noexcept;
    [[nodiscard]] bool TryGetQuat(Quat& out) const noexcept;
    [[nodiscard]] bool TryGetColor(Color& out) const noexcept;
    [[nodiscard]] bool TryGetRect2(Rect2& out) const noexcept;
    [[nodiscard]] bool TryGetEntityHandle(ReflectionEntityHandle& out) const noexcept;
    [[nodiscard]] bool TryGetAssetHandle(AssetHandle& out) const noexcept;
    [[nodiscard]] bool TryGetStringName(StringName& out) const noexcept;
    [[nodiscard]] bool TryGetCallable(CallableRef& out) const noexcept;
    [[nodiscard]] StringView AsStringView() const noexcept;
    [[nodiscard]] uint32_t StringUseCount() const noexcept;

private:
    union Payload {
        bool b;
        int64_t i64;
        double f64;
        float vec4[4];
        uint64_t handle64;
        ReflectionEntityHandle entityHandle;
        AssetHandle assetHandle;
        ReflectionEntityRef entityRef;
        CallableRef callable;
        void* refCountedPtr;
        unsigned char raw[24];
    };
    static_assert(sizeof(Payload) == 24);
    static_assert(alignof(Payload) <= 8);
    static_assert(sizeof(StringName) <= 24);
    static_assert(alignof(StringName) <= 8);
    static_assert(std::is_trivially_copyable_v<StringName>);
    static_assert(std::is_trivially_destructible_v<StringName>);

    void ReleaseStringPayload() noexcept;
    void CopyConstructNonTrivial(const Variant& other) noexcept;
    [[nodiscard]] Result<void> ValidateNonTrivial() const noexcept;
    void Reset() noexcept;
    [[nodiscard]] bool CopyPayloadFrom(const Variant& other) noexcept;
    static void StoreVec4(Payload& payload, float a, float b, float c, float d) noexcept;
    [[nodiscard]] const StringName* StringNamePtr() const noexcept;
    [[nodiscard]] StringName* StringNamePtr() noexcept;

    VariantType m_type = VariantType::Nil;
    uint8_t m_reserved[7] = {};
    Payload m_data{};
};

static_assert(sizeof(CallableRef) == 24);
static_assert(sizeof(Variant) == 32);
static_assert(alignof(Variant) == 8);

} // namespace nova
