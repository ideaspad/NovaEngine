#pragma once

// Nova Foundation umbrella header. Every included header also compiles
// standalone; consumers may include individual headers instead.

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

// Defined in nova_foundation.cpp; tests call it to prove the static library is
// linked and usable without Kernel, PAL or any platform library.
[[nodiscard]] const char* FoundationVersionTag() noexcept;

} // namespace nova
