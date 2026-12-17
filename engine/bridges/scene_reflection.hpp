#pragma once

#include <world/entity.hpp>
#include <value/value_types.hpp>

namespace nova::scene_reflection {

// Opt-in, one-based transport for a single session. Never reinterpret a saved
// handle or an arbitrary C ABI handle as a reference encoded by this bridge.
enum class Conversion {
    Ok,
    InvalidWorld,
    InvalidHandle,
    UnsupportedTag,
    IndexOverflow,
    GenerationOverflow,
    StaleEntity,
};

[[nodiscard]] inline Conversion Encode(const EntityRegistry& registry, EntityRef source,
                                       ReflectionEntityRef& out) noexcept {
    if (source.world != registry.Key() || (source.world >> 16) == 0 || (source.world & 0xffffu) == 0) {
        return Conversion::InvalidWorld;
    }
    const EntityHandle local = source.local;
    if (!local.Generation() || !local.TypeTag()) {
        return Conversion::InvalidHandle;
    }
    if (local.TypeTag() != 1) {
        return Conversion::UnsupportedTag;
    }
    if (local.Index() == UINT32_MAX) {
        return Conversion::IndexOverflow;
    }
    if (!registry.IsAlive(local)) {
        return Conversion::StaleEntity;
    }
    out = {source.world, {local.Index() + 1u, local.Generation()}};
    return Conversion::Ok;
}

[[nodiscard]] inline Conversion Decode(const EntityRegistry& registry, ReflectionEntityRef source,
                                       EntityRef& out) noexcept {
    if (source.worldKey != registry.Key() || (source.worldKey >> 16) == 0 || (source.worldKey & 0xffffu) == 0) {
        return Conversion::InvalidWorld;
    }
    if (!source.handle.IsValid()) {
        return Conversion::InvalidHandle;
    }
    if (source.handle.generation > EntityHandle::kMaxGeneration) {
        return Conversion::GenerationOverflow;
    }
    const EntityHandle local = EntityHandle::Pack(source.handle.index - 1u, source.handle.generation);
    if (!registry.IsAlive(local)) {
        return Conversion::StaleEntity;
    }
    out = {source.worldKey, local};
    return Conversion::Ok;
}

} // namespace nova::scene_reflection
