#pragma once

#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "sync/resource_state.hpp"

namespace nova::rhi {

// Merges compatible barriers while preserving conflicting write / layout
// transitions as separate entries. Compatibility requires identical masks and
// layout transitions, plus adjacent/overlapping subresource or byte ranges on
// the same resource.
class BarrierCompiler {
public:
    [[nodiscard]] static bool CanMerge(const Barrier& a, const Barrier& b) noexcept;
    [[nodiscard]] static bool Conflicts(const Barrier& a, const Barrier& b) noexcept;
    [[nodiscard]] static Result<void> Merge(Span<const Barrier> input, Array<Barrier>& out) noexcept;
    [[nodiscard]] static Result<void> Merge(Span<const Barrier> input, detail::PodVec<Barrier>& out) noexcept;
    [[nodiscard]] static bool TryMergeInto(Barrier& target, const Barrier& incoming) noexcept;
};

} // namespace nova::rhi
