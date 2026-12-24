#pragma once

// Nova Foundation umbrella header. Every included header also compiles
// standalone; consumers may include individual headers instead.

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "memory/capacity.hpp"
#include "memory/allocator.hpp"
#include "memory/linear_arena.hpp"
#include "memory/paged_pool.hpp"
#include "memory/slab_allocator.hpp"
#include "memory/ownership.hpp"
#include "memory/lease.hpp"
#include "accounting/memory_accounting.hpp"
#include "accounting/tracked_memory_session.hpp"
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#include "accounting/domain_bound_allocator.hpp"
#endif
#include "sequence/error.hpp"
#include "sequence/optional.hpp"
#include "sequence/callback.hpp"
#include "sequence/span.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/array.hpp"
#include "sequence/small_vector.hpp"
#include "sequence/queue.hpp"
#include "sequence/snapshot.hpp"
#include "hash/hash.hpp"
#include "hash/flat_hash_map.hpp"
#include "text/utf8.hpp"
#include "text/string_view.hpp"
#include "text/string.hpp"
#include "text/string_name.hpp"
#include "math/vec2.hpp"
#include "math/rect2.hpp"
#include "math/transform2d.hpp"
#include "math/color.hpp"
#include "math/mat4.hpp"
#include "math/integer_math.hpp"
#include "math/pcg32.hpp"

namespace nova {

inline constexpr uint32_t kFoundationAbiMajor = 0u;
inline constexpr uint32_t kFoundationAbiMinor = 1u;
inline constexpr char kFoundationVersionTag[] = "nova-foundation-0.1";

// Defined in nova_foundation.cpp; tests call it to prove the static library is
// linked and usable without Kernel, PAL or any platform library.
[[nodiscard]] const char* FoundationVersionTag() noexcept;

static_assert(sizeof(kFoundationVersionTag) > 1u &&
                  kFoundationVersionTag[sizeof(kFoundationVersionTag) - 1u] == '\0',
              "Foundation version tag must be a non-empty NUL-terminated string");
static_assert(noexcept(FoundationVersionTag()), "FoundationVersionTag must be noexcept");
static_assert(kHashAlgorithmVersion == 1u, "Foundation hash algorithm version ABI invariant");
static_assert(sizeof(AllocStatus) == 1u && sizeof(Utf8Error) == 1u && sizeof(ErrorCode) == 2u,
              "Foundation enum ABI width invariant");
static_assert(std::is_trivially_copyable_v<AllocatorContext> && std::is_standard_layout_v<AllocatorContext>,
              "AllocatorContext ABI layout invariant");
static_assert(std::is_trivially_copyable_v<StringView> && std::is_trivially_copyable_v<StringName> &&
                  std::is_trivially_copyable_v<Utf8Decoded> && std::is_trivially_copyable_v<Utf8Validation>,
              "Foundation text value types must remain trivially copyable");
static_assert(!std::is_copy_constructible_v<String> && !std::is_copy_assignable_v<String> &&
                  std::is_nothrow_move_constructible_v<String> && std::is_nothrow_move_assignable_v<String>,
              "String ownership move-only invariant");
static_assert(!std::is_copy_constructible_v<StringInternTable> && !std::is_copy_assignable_v<StringInternTable> &&
                  !std::is_move_constructible_v<StringInternTable> && !std::is_move_assignable_v<StringInternTable>,
              "StringInternTable immovable owner invariant");
static_assert(std::is_trivially_copyable_v<Span<const uint8_t>> && std::is_trivially_copyable_v<Pcg32State> &&
                  std::is_trivially_copyable_v<Pcg32>,
              "Foundation Span and PRNG types must remain trivially copyable");
static_assert(std::is_trivially_copyable_v<Vec2> && sizeof(Vec2) == 8u &&
                  std::is_trivially_copyable_v<Rect2> && sizeof(Rect2) == 16u &&
                  std::is_trivially_copyable_v<ColorRGBA8> && sizeof(ColorRGBA8) == 4u &&
                  std::is_trivially_copyable_v<Mat4> && sizeof(Mat4) == 64u,
              "Foundation math ABI layout invariant");

} // namespace nova
