#pragma once
#include <foundation.hpp>
namespace nova {
enum class Stage : uint8_t {
    First = 0,
    FixedUpdate = 1,
    Update = 2,
    PostUpdate = 3,
    Extract = 4,
    Render = 5,
    Last = 6
};

namespace jobs {
inline constexpr unsigned kMaxNodes = 32;
struct Access {
    uint64_t reads = 0;
    uint64_t writes = 0;
    uint64_t externalReads = 0;
    uint64_t externalWrites = 0;
    [[nodiscard]] bool Conflicts(const Access& b) const;
};
struct System {
    StringView name;
    uint64_t stableId = 0;
    Stage stage = Stage::FixedUpdate;
    uint32_t barrier = 0;
    Access access{};
    Span<const StringView> after{};
};
// Diagnostics borrow descriptor names. Keep them alive through inspection.
struct Chain {
    FixedArray<StringView, kMaxNodes + 1> names;
    unsigned size = 0;
};
struct Plan {
    unsigned count = 0;
    FixedArray<uint32_t, kMaxNodes> requiresMask;
    FixedArray<unsigned, kMaxNodes> order;
    [[nodiscard]] bool Valid() const;
    [[nodiscard]] bool DependsOn(unsigned node, unsigned prerequisite) const;
    [[nodiscard]] unsigned OrderPosition(unsigned node) const;
    // Deterministically selects the first failing node error in ascending node index order
    // (or canonical topological order[0..count-1] when canonicalOrder is true). Preserves
    // non-zero error.position; fills node index otherwise. Fails closed on invalid plan/span.
    [[nodiscard]] Error SelectFirstError(Span<const Error> nodeErrors, bool canonicalOrder = false) const;
};
// Module graphs use registration order for ties. CPU plans use stable system identity.
// A dispatch covers exactly one phase. Callers publish only successful plans.
[[nodiscard]] Result<Plan> Compile(Span<const System> systems, Chain& diagnostic, bool modules = false);
} // namespace jobs
} // namespace nova
