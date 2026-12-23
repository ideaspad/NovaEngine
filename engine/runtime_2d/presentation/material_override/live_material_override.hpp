#pragma once

#include "presentation/property/live_properties.hpp"

namespace nova::runtime2d::internal {

// Resolve the candidate against the current scene before publishing either the
// multiplier or its draw color. Rejected commands leave both values unchanged.
[[nodiscard]] inline ErrorCode ApplySpriteTint(
    const scene::PresentationScene& scene, EntityRef target, Span<BoundSpritePose> poses,
    Span<::nova::presentation::sprites::SpriteDrawRequest> draws, const SpriteTintWrite& write) noexcept {
    const uint64_t slot = write.slotKey != 0u ? write.slotKey : write.slotId;
    if (slot == 0u || slot > UINT32_MAX || (write.slotId != 0u && write.slotId != slot) ||
        write.parameter == 0u || poses.Size() != draws.Size()) {
        return ErrorCode::InvalidArgument;
    }
    if (write.parameter != kSpriteTintParamId || (!write.clear && write.type != kSpriteTintFloat4)) {
        return ErrorCode::UnsupportedPlatform;
    }
    LiveSpriteTint tint{};
    if (!write.clear) {
        for (size_t i = 0u; i < 4u; ++i) {
            const float channel = write.rgba[i];
            if (!(channel >= 0.0f && channel <= 1.0f)) return ErrorCode::InvalidArgument;
            tint.rgba[i] = channel;
        }
        tint.active = true;
    }
    if (!scene.GetNode(target)) return ErrorCode::InvalidHandle;
    size_t index = poses.Size();
    size_t used = 0u;
    for (size_t i = 0u; i < poses.Size(); ++i) {
        const auto& pose = poses[i];
        if (pose.tint.active) ++used;
        if (pose.target == target && pose.componentKey == slot) index = i;
    }
    if (index == poses.Size()) return ErrorCode::NotFound;
    BoundSpritePose candidate = poses[index];
    if (!candidate.tint.active) {
        if (write.clear) return ErrorCode::NotFound;
        if (used >= kMaxLiveSpriteTints) return ErrorCode::OutOfCapacity;
    }
    candidate.tint = tint;
    ::nova::presentation::sprites::SpriteDrawRequest resolved{};
    if (!ResolveSpritePose(scene, candidate, resolved)) return ErrorCode::InvalidArgument;
    poses[index].tint = tint;
    draws[index].style.colorRgba = resolved.style.colorRgba;
    return ErrorCode::Ok;
}

} // namespace nova::runtime2d::internal
