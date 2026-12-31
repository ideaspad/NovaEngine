#pragma once

#include <nova/world_draw.hpp>

namespace fixture {
// The provider borrows this object's slots through World service cleanup.
struct Scene {
    static constexpr uint32_t kCapacity = 128;

    Scene() noexcept = default;
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    void Configure(nova::world::ServiceConfig&) noexcept;
    [[nodiscard]] bool Open(nova::world::Store&, nova::world::TextureKey, uint32_t count) noexcept;
    // Arrays have count elements in creation order. Each captured array owns one snapshot.
    [[nodiscard]] bool Update(nova::world::Store&, const nova::world::Matrix* transforms) noexcept;
    [[nodiscard]] bool Capture(nova::world::Store&, nova::world::SceneDraw* rows) noexcept;
    [[nodiscard]] bool Release(nova::world::Store&, nova::world::SceneDraw* rows) noexcept;
    [[nodiscard]] bool Check(nova::world::Store&, const nova::world::SceneDraw* rows,
                             const nova::world::Matrix* transforms) const noexcept;
    [[nodiscard]] bool Info(nova::world::Store&, nova::world::WorldInfo& info) const noexcept;
    [[nodiscard]] bool Close(nova::world::Store&) noexcept;

private:
    nova::world::TypeOps m_type{};
    nova::world::Field m_fields[kCapacity]{};
    nova::world::ComponentRef m_sprites[kCapacity]{};
    nova::world::WorldRef m_world{};
    nova::world::TextureKey m_texture{};
    uint32_t m_count = 0;
    uint32_t m_snapshots = 0;
};
} // namespace fixture
