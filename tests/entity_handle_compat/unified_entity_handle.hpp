#pragma once

// RFC-0005 isolated prototype: Unified 64-bit EntityHandle / EntityRef layout
// and lossless compatibility bridge for Legacy Scene and Legacy Reflection views.
// Zero-STL C++20 (ADR-0012): standard C headers + <type_traits> only.

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

namespace nova::compat {

using WorldKey = uint64_t;
inline constexpr uint64_t kMaxWorldGeneration = UINT64_MAX >> 16u;

[[nodiscard]] constexpr WorldKey PackWorld(uint16_t slot, uint64_t generation) noexcept {
    return (slot != 0u && generation != 0u && generation <= kMaxWorldGeneration)
               ? ((generation << 16u) | static_cast<uint64_t>(slot))
               : 0u;
}

// Unified 64-bit generational handle layout:
//   [63:56] 8-bit  typeTag    (valid: 1..255; 0 reserved for null/malformed)
//   [55:32] 24-bit generation (valid: 1..0x00FFFFFF; 0 invalid, retires at max)
//   [31:0]  32-bit index      (valid: 0..0xFFFFFFFF; index == 0 is valid!)
// Canonical null sentinel: raw == 0.
struct UnifiedEntityHandle {
    uint64_t raw = 0;

    static constexpr uint32_t kMaxIndex = 0xFFFFFFFFu;
    static constexpr uint32_t kMaxGeneration = 0x00FFFFFFu;
    static constexpr uint8_t kDefaultTypeTag = 1u;
    static constexpr uint64_t kInvalidRaw = 0u;

    [[nodiscard]] constexpr bool IsNull() const noexcept { return raw == kInvalidRaw; }

    [[nodiscard]] constexpr uint32_t Index() const noexcept { return static_cast<uint32_t>(raw & 0xFFFFFFFFull); }

    [[nodiscard]] constexpr uint32_t Generation() const noexcept {
        return static_cast<uint32_t>((raw >> 32u) & 0x00FFFFFFull);
    }

    [[nodiscard]] constexpr uint8_t TypeTag() const noexcept { return static_cast<uint8_t>(raw >> 56u); }

    [[nodiscard]] constexpr bool IsValid() const noexcept { return Generation() != 0u && TypeTag() != 0u; }

    [[nodiscard]] constexpr bool IsMalformed() const noexcept { return raw != kInvalidRaw && !IsValid(); }

    [[nodiscard]] constexpr uint64_t Raw() const noexcept { return raw; }

    [[nodiscard]] static constexpr UnifiedEntityHandle Null() noexcept { return UnifiedEntityHandle{kInvalidRaw}; }

    [[nodiscard]] static constexpr UnifiedEntityHandle FromRaw(uint64_t bits) noexcept {
        return UnifiedEntityHandle{bits};
    }

    [[nodiscard]] static constexpr UnifiedEntityHandle Pack(uint32_t index, uint32_t generation,
                                                            uint8_t tag = kDefaultTypeTag) noexcept {
        if (generation == 0u || generation > kMaxGeneration || tag == 0u) {
            return Null();
        }
        return UnifiedEntityHandle{(static_cast<uint64_t>(tag) << 56u) | (static_cast<uint64_t>(generation) << 32u) |
                                   static_cast<uint64_t>(index)};
    }

    [[nodiscard]] constexpr bool operator==(const UnifiedEntityHandle&) const noexcept = default;
};

struct UnifiedEntityRef {
    WorldKey world = 0;
    UnifiedEntityHandle local{};

    [[nodiscard]] constexpr bool IsNull() const noexcept { return world == 0u && local.IsNull(); }
    [[nodiscard]] constexpr bool IsValid() const noexcept { return world != 0u && local.IsValid(); }
    [[nodiscard]] constexpr bool IsMalformed() const noexcept { return !IsNull() && !IsValid(); }

    [[nodiscard]] constexpr bool operator==(const UnifiedEntityRef&) const noexcept = default;
};

struct UnifiedCallableRef {
    UnifiedEntityRef target{};
    uint32_t methodId = 0;
    uint32_t scriptSlot = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return target.IsValid() && methodId != 0u; }

    [[nodiscard]] constexpr bool operator==(const UnifiedCallableRef&) const noexcept = default;
};

static_assert(sizeof(UnifiedEntityHandle) == 8u);
static_assert(alignof(UnifiedEntityHandle) == 8u);
static_assert(std::is_trivially_copyable_v<UnifiedEntityHandle>);
static_assert(std::is_trivially_destructible_v<UnifiedEntityHandle>);
static_assert(std::is_standard_layout_v<UnifiedEntityHandle>);
static_assert(std::is_aggregate_v<UnifiedEntityHandle>);

static_assert(sizeof(UnifiedEntityRef) == 16u);
static_assert(alignof(UnifiedEntityRef) == 8u);
static_assert(offsetof(UnifiedEntityRef, world) == 0u);
static_assert(offsetof(UnifiedEntityRef, local) == 8u);
static_assert(std::is_trivially_copyable_v<UnifiedEntityRef>);
static_assert(std::is_trivially_destructible_v<UnifiedEntityRef>);
static_assert(std::is_standard_layout_v<UnifiedEntityRef>);
static_assert(std::is_aggregate_v<UnifiedEntityRef>);

static_assert(sizeof(UnifiedCallableRef) == 24u);
static_assert(alignof(UnifiedCallableRef) == 8u);
static_assert(offsetof(UnifiedCallableRef, target) == 0u);
static_assert(offsetof(UnifiedCallableRef, methodId) == 16u);
static_assert(offsetof(UnifiedCallableRef, scriptSlot) == 20u);
static_assert(std::is_trivially_copyable_v<UnifiedCallableRef>);
static_assert(std::is_trivially_destructible_v<UnifiedCallableRef>);
static_assert(std::is_standard_layout_v<UnifiedCallableRef>);

enum class CompatStatus : uint8_t {
    Ok = 0,
    MalformedHandle,
    LegacyHalfZeroSentinel,
    GenerationOverflow,
    InvalidTypeTag,
    ZeroIndexIncompatible,
    PartialEntityRef,
};

// Mirror of legacy scene/world/entity.hpp 64-bit layout.
struct LegacySceneHandle {
    uint64_t raw = 0;

    [[nodiscard]] constexpr bool operator==(const LegacySceneHandle&) const noexcept = default;
};
static_assert(sizeof(LegacySceneHandle) == 8u && alignof(LegacySceneHandle) == 8u);

struct LegacySceneRef {
    WorldKey world = 0;
    LegacySceneHandle local{};

    [[nodiscard]] constexpr bool operator==(const LegacySceneRef&) const noexcept = default;
};
static_assert(sizeof(LegacySceneRef) == 16u && alignof(LegacySceneRef) == 8u);

// Tier-1 lossless 64-bit wire view preserving index==0 and typeTag across
// two-uint32 C ABI or serialization boundaries.
struct PackedHandleView {
    uint32_t index = 0;
    uint32_t packedMeta = 0; // [31:24] typeTag | [23:0] generation

    [[nodiscard]] constexpr bool operator==(const PackedHandleView&) const noexcept = default;
};
static_assert(sizeof(PackedHandleView) == 8u && alignof(PackedHandleView) == 4u);

struct PackedRefView {
    uint64_t world = 0;
    PackedHandleView local{};

    [[nodiscard]] constexpr bool operator==(const PackedRefView&) const noexcept = default;
};
static_assert(sizeof(PackedRefView) == 16u && alignof(PackedRefView) == 8u);

// Tier-2 mirror of legacy reflection/value/value_types.hpp two-uint32 view
// where IsValid() requires index != 0 && generation != 0.
struct LegacyReflectionHandle {
    uint32_t index = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return index != 0u && generation != 0u; }
    [[nodiscard]] constexpr bool operator==(const LegacyReflectionHandle&) const noexcept = default;
};
static_assert(sizeof(LegacyReflectionHandle) == 8u && alignof(LegacyReflectionHandle) == 4u);

struct LegacyReflectionRef {
    uint64_t worldKey = 0;
    LegacyReflectionHandle handle{};

    [[nodiscard]] constexpr bool IsValid() const noexcept { return worldKey != 0u && handle.IsValid(); }
    [[nodiscard]] constexpr bool operator==(const LegacyReflectionRef&) const noexcept = default;
};
static_assert(sizeof(LegacyReflectionRef) == 16u && alignof(LegacyReflectionRef) == 8u);

// --- Unified <-> Legacy Scene 64-bit bridge ---

[[nodiscard]] constexpr CompatStatus FromLegacyScene(LegacySceneHandle legacy, UnifiedEntityHandle& out) noexcept {
    const UnifiedEntityHandle candidate = UnifiedEntityHandle::FromRaw(legacy.raw);
    if (candidate.IsMalformed()) {
        out = UnifiedEntityHandle::Null();
        return CompatStatus::MalformedHandle;
    }
    out = candidate;
    return CompatStatus::Ok;
}

[[nodiscard]] constexpr CompatStatus ToLegacyScene(UnifiedEntityHandle unified, LegacySceneHandle& out) noexcept {
    if (unified.IsMalformed()) {
        out = LegacySceneHandle{0u};
        return CompatStatus::MalformedHandle;
    }
    out = LegacySceneHandle{unified.raw};
    return CompatStatus::Ok;
}

[[nodiscard]] constexpr CompatStatus FromLegacySceneRef(LegacySceneRef legacy, UnifiedEntityRef& out) noexcept {
    UnifiedEntityHandle local{};
    const CompatStatus status = FromLegacyScene(legacy.local, local);
    if (status != CompatStatus::Ok) {
        out = UnifiedEntityRef{};
        return status;
    }
    if ((legacy.world == 0u) != local.IsNull()) {
        out = UnifiedEntityRef{};
        return CompatStatus::PartialEntityRef;
    }
    out = UnifiedEntityRef{legacy.world, local};
    return CompatStatus::Ok;
}

[[nodiscard]] constexpr CompatStatus ToLegacySceneRef(UnifiedEntityRef unified, LegacySceneRef& out) noexcept {
    if (unified.local.IsMalformed()) {
        out = LegacySceneRef{};
        return CompatStatus::MalformedHandle;
    }
    if (unified.IsMalformed()) {
        out = LegacySceneRef{};
        return CompatStatus::PartialEntityRef;
    }
    out = LegacySceneRef{unified.world, LegacySceneHandle{unified.local.raw}};
    return CompatStatus::Ok;
}

// --- Unified <-> Packed-Meta 64-bit Wire View bridge (100% lossless bijection) ---

[[nodiscard]] constexpr CompatStatus ToPackedView(UnifiedEntityHandle unified, PackedHandleView& out) noexcept {
    if (unified.IsMalformed()) {
        out = PackedHandleView{};
        return CompatStatus::MalformedHandle;
    }
    out.index = unified.Index();
    out.packedMeta = static_cast<uint32_t>(unified.raw >> 32u);
    return CompatStatus::Ok;
}

[[nodiscard]] constexpr CompatStatus FromPackedView(PackedHandleView view, UnifiedEntityHandle& out) noexcept {
    const uint64_t raw = (static_cast<uint64_t>(view.packedMeta) << 32u) | static_cast<uint64_t>(view.index);
    const UnifiedEntityHandle candidate = UnifiedEntityHandle::FromRaw(raw);
    if (candidate.IsMalformed()) {
        out = UnifiedEntityHandle::Null();
        return CompatStatus::MalformedHandle;
    }
    out = candidate;
    return CompatStatus::Ok;
}

[[nodiscard]] constexpr CompatStatus ToPackedRefView(UnifiedEntityRef unified, PackedRefView& out) noexcept {
    if (unified.local.IsMalformed()) {
        out = PackedRefView{};
        return CompatStatus::MalformedHandle;
    }
    if (unified.IsMalformed()) {
        out = PackedRefView{};
        return CompatStatus::PartialEntityRef;
    }
    PackedHandleView localView{};
    (void)ToPackedView(unified.local, localView);
    out = PackedRefView{unified.world, localView};
    return CompatStatus::Ok;
}

[[nodiscard]] constexpr CompatStatus FromPackedRefView(PackedRefView view, UnifiedEntityRef& out) noexcept {
    UnifiedEntityHandle local{};
    const CompatStatus status = FromPackedView(view.local, local);
    if (status != CompatStatus::Ok) {
        out = UnifiedEntityRef{};
        return status;
    }
    if ((view.world == 0u) != local.IsNull()) {
        out = UnifiedEntityRef{};
        return CompatStatus::PartialEntityRef;
    }
    out = UnifiedEntityRef{view.world, local};
    return CompatStatus::Ok;
}

// --- Unified <-> Legacy Reflection {index, generation} semantic bridge ---

[[nodiscard]] constexpr CompatStatus FromLegacyReflection(
        LegacyReflectionHandle legacy, UnifiedEntityHandle& out,
        uint8_t typeTag = UnifiedEntityHandle::kDefaultTypeTag) noexcept {
    if (legacy.index == 0u && legacy.generation == 0u) {
        out = UnifiedEntityHandle::Null();
        return CompatStatus::Ok;
    }
    if (legacy.index == 0u || legacy.generation == 0u) {
        out = UnifiedEntityHandle::Null();
        return CompatStatus::LegacyHalfZeroSentinel;
    }
    if (legacy.generation > UnifiedEntityHandle::kMaxGeneration) {
        out = UnifiedEntityHandle::Null();
        return CompatStatus::GenerationOverflow;
    }
    if (typeTag == 0u) {
        out = UnifiedEntityHandle::Null();
        return CompatStatus::InvalidTypeTag;
    }
    out = UnifiedEntityHandle::Pack(legacy.index, legacy.generation, typeTag);
    return CompatStatus::Ok;
}

[[nodiscard]] constexpr CompatStatus ToLegacyReflection(UnifiedEntityHandle unified, LegacyReflectionHandle& out,
                                                        uint8_t* outTypeTag = nullptr) noexcept {
    if (unified.IsNull()) {
        out = LegacyReflectionHandle{0u, 0u};
        if (outTypeTag != nullptr) {
            *outTypeTag = 0u;
        }
        return CompatStatus::Ok;
    }
    if (unified.IsMalformed()) {
        out = LegacyReflectionHandle{0u, 0u};
        if (outTypeTag != nullptr) {
            *outTypeTag = 0u;
        }
        return CompatStatus::MalformedHandle;
    }
    if (unified.Index() == 0u) {
        // Legacy reflection IsValid() rejects index == 0; never silently drop slot 0.
        out = LegacyReflectionHandle{0u, 0u};
        if (outTypeTag != nullptr) {
            *outTypeTag = 0u;
        }
        return CompatStatus::ZeroIndexIncompatible;
    }
    out = LegacyReflectionHandle{unified.Index(), unified.Generation()};
    if (outTypeTag != nullptr) {
        *outTypeTag = unified.TypeTag();
    }
    return CompatStatus::Ok;
}

[[nodiscard]] constexpr CompatStatus FromLegacyReflectionRef(
        LegacyReflectionRef legacy, UnifiedEntityRef& out,
        uint8_t typeTag = UnifiedEntityHandle::kDefaultTypeTag) noexcept {
    UnifiedEntityHandle local{};
    const CompatStatus status = FromLegacyReflection(legacy.handle, local, typeTag);
    if (status != CompatStatus::Ok) {
        out = UnifiedEntityRef{};
        return status;
    }
    if ((legacy.worldKey == 0u) != local.IsNull()) {
        out = UnifiedEntityRef{};
        return CompatStatus::PartialEntityRef;
    }
    out = UnifiedEntityRef{legacy.worldKey, local};
    return CompatStatus::Ok;
}

[[nodiscard]] constexpr CompatStatus ToLegacyReflectionRef(UnifiedEntityRef unified, LegacyReflectionRef& out,
                                                           uint8_t* outTypeTag = nullptr) noexcept {
    if (unified.local.IsMalformed()) {
        out = LegacyReflectionRef{};
        if (outTypeTag != nullptr) {
            *outTypeTag = 0u;
        }
        return CompatStatus::MalformedHandle;
    }
    if (unified.IsMalformed()) {
        out = LegacyReflectionRef{};
        if (outTypeTag != nullptr) {
            *outTypeTag = 0u;
        }
        return CompatStatus::PartialEntityRef;
    }
    LegacyReflectionHandle local{};
    const CompatStatus status = ToLegacyReflection(unified.local, local, outTypeTag);
    if (status != CompatStatus::Ok) {
        out = LegacyReflectionRef{};
        return status;
    }
    out = LegacyReflectionRef{unified.world, local};
    return CompatStatus::Ok;
}

// Compile-time proofs for sentinel distinction, index==0, and bit packing.
static_assert(UnifiedEntityHandle::Null().IsNull());
static_assert(!UnifiedEntityHandle::Null().IsValid());
static_assert(!UnifiedEntityHandle::Null().IsMalformed());

static_assert(UnifiedEntityHandle::Pack(0u, 1u, 1u).IsValid());
static_assert(!UnifiedEntityHandle::Pack(0u, 1u, 1u).IsNull());
static_assert(!UnifiedEntityHandle::Pack(0u, 1u, 1u).IsMalformed());
static_assert(UnifiedEntityHandle::Pack(0u, 1u, 1u).Index() == 0u);
static_assert(UnifiedEntityHandle::Pack(0u, 1u, 1u).Generation() == 1u);
static_assert(UnifiedEntityHandle::Pack(0u, 1u, 1u).TypeTag() == 1u);
static_assert(UnifiedEntityHandle::Pack(0u, 1u, 1u).raw == UINT64_C(0x0100000100000000));

static_assert(UnifiedEntityHandle::Pack(UnifiedEntityHandle::kMaxIndex, UnifiedEntityHandle::kMaxGeneration, 0xFFu)
                      .raw == UINT64_C(0xFFFFFFFFFFFFFFFF));
static_assert(UnifiedEntityHandle::Pack(7u, 0u, 1u).IsNull());
static_assert(UnifiedEntityHandle::Pack(7u, UnifiedEntityHandle::kMaxGeneration + 1u, 1u).IsNull());
static_assert(UnifiedEntityHandle::Pack(7u, 1u, 0u).IsNull());

static_assert(UnifiedEntityHandle::FromRaw(UINT64_C(0x0000000000000007)).IsMalformed());
static_assert(UnifiedEntityHandle::FromRaw(UINT64_C(0x0100000000000000)).IsMalformed());
static_assert(UnifiedEntityHandle::FromRaw(UINT64_C(0x0000000100000000)).IsMalformed());

} // namespace nova::compat
