#pragma once

#include <nova/world.hpp>

namespace check {

struct Suite;

struct ScenePair {
    void Configure(Suite&) noexcept;
    bool Open(Suite&) noexcept;
    bool Update(Suite&, uint32_t index, nova::world::TextureKey texture) noexcept;
    bool Draw(Suite&) noexcept;
    bool Close(Suite&) noexcept;

    // Main and preview respectively. Both keep their original entity and
    // component across resource switches, including frames that omit preview.
    nova::world::ComponentRef sprites[2]{};

private:
    bool Spawn(Suite&, uint32_t index) noexcept;
    nova::world::TypeOps m_type{};
    nova::world::WorldRef m_worlds[2]{};
};

} // namespace check
