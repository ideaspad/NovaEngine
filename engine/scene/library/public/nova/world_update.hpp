#pragma once
#include <nova/world.hpp>

namespace nova::world {
// One project-approved replacement. Use the live binding from VisitBindings,
// not a snapshot lease. The path is relative to the root asset.
struct TextureUpdate {
    ComponentRef component{};
    CollectionRef collection{};
    uint64_t revision = 0;
    uint64_t localId = 0;
    uint64_t field = 0;
    uint64_t root = 0;
    uint64_t asset = 0;
    uint64_t node = 0;
    uint64_t sites[16]{};
    uint32_t siteCount = 0;
    Binding before{};
    TextureKey after{};
};
namespace detail {
class FieldExchange final {
    friend struct BindingPublisher;
    [[nodiscard]] static Outcome Prepare(Store&, const TextureUpdate&, uint64_t& id) noexcept;
    [[nodiscard]] static Outcome Validate(Store&, const TextureUpdate&, uint64_t id) noexcept;
    static void Commit(Store&, const TextureUpdate&) noexcept;
    [[nodiscard]] static Outcome Reserve(Store&, uint64_t base, uint64_t serial, uint64_t replacement) noexcept;
    [[nodiscard]] static Outcome Collect(Store&, uint64_t base, uint64_t serial, uint64_t replacement) noexcept;
    static void Finish(Store&, uint64_t id) noexcept;
};
} // namespace detail
} // namespace nova::world
