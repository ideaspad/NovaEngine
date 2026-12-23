#pragma once

#include "presentation/material_override/live_material_tint.hpp"
#include "presentation/presentation_scene.hpp"
#include "sprite_extractor.hpp"
#include "tween.hpp"

namespace nova::runtime2d::internal {

struct BatchEntityBinding {
    EntityRef entity{};
    EntityUUID uuid{};
    uint64_t assetGuid = 0u;
};

struct BoundSpritePose {
    EntityRef target{};
    Transform2D local{};
    uint64_t componentKey = 0u;
    LiveSpriteTint tint{};
};

// Each Runtime2D sequence submits exactly one scalar track. The scratch bound is
// simultaneous tracked roots, independent of the number of past targets.
class LiveTweenPropertyBridge final : public tween::IPropertyBridge {
public:
    static constexpr size_t kMaxTracked = 64u;

    void Bind(scene::PresentationScene& scene) noexcept { m_scene = &scene; }
    void Reset() noexcept { m_scene = nullptr; }

    [[nodiscard]] ErrorCode ValidateTarget(const tween::PropertyBindingKey& binding) const noexcept override;
    [[nodiscard]] ErrorCode ReadAbsolute(const tween::PropertyBindingKey& binding,
                                         tween::PropertyValue& out) const noexcept override;
    [[nodiscard]] ErrorCode ApplyWrites(Span<const tween::PropertyWriteItem> writes) noexcept override;

private:
    scene::PresentationScene* m_scene = nullptr;
    FixedArray<scene::VisualScalarWrite, kMaxTracked> m_scratch{};
};

[[nodiscard]] bool ResolveSpritePose(const scene::PresentationScene& scene, const BoundSpritePose& pose,
                                     ::nova::presentation::sprites::SpriteDrawRequest& draw) noexcept;

} // namespace nova::runtime2d::internal
