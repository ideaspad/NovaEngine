#pragma once

#include <nova/world_draw.hpp>

namespace fixture {
// Keep the provider at a stable address through World service cleanup.
struct Scene {
    Scene() noexcept = default;
    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    void Configure(nova::world::ServiceConfig&) noexcept;
    // Transforms and output records are ordered A, C. The caller supplies B directly.
    [[nodiscard]] bool Open(nova::world::Store&, nova::world::TextureKey,
                            const nova::world::Matrix* transforms) noexcept;
    // One snapshot per empty pair. Return it once, even after a failed submission.
    [[nodiscard]] bool Capture(nova::world::Store&, nova::world::SceneDraw* pair) noexcept;
    [[nodiscard]] bool Release(nova::world::Store&, nova::world::SceneDraw* pair) noexcept;
    [[nodiscard]] bool Check(nova::world::Store&, nova::world::WorldInfo& info) const noexcept;
    [[nodiscard]] bool Close(nova::world::Store&) noexcept;

private:
    nova::world::TypeOps m_type{};
    nova::world::Field m_fields[2]{};
    nova::world::WorldRef m_world{};
    nova::world::ComponentRef m_sprites[2]{};
    nova::world::Matrix m_transforms[2]{};
    nova::world::TextureKey m_texture{};
};
} // namespace fixture
