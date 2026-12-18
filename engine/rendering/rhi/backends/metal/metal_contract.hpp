#pragma once

#include "device/rhi_types.hpp"
#include "sequence/array.hpp"

namespace nova::rhi::metal {

// Array::TryEmplaceBack never grows the allocation. Reserve before exposing
// any logical slot, so a failed allocation leaves previous objects intact.
template <class T> [[nodiscard]] T* EnsureSlot(Array<T>& table, u32 index) noexcept {
    if (index >= 4096) {
        return nullptr;
    }
    if (index >= table.Capacity()) {
        usize capacity = 16;
        while (capacity <= index) {
            capacity *= 2;
        }
        if (!table.Reserve(capacity)) {
            return nullptr;
        }
    }
    while (table.Size() <= index) {
        if (!table.TryEmplaceBack()) {
            return nullptr;
        }
    }
    return table.TryGet(index);
}

// RFC-0014 §6.1. Do not derive binding slots again from the bind group order.
[[nodiscard]] inline bool ValidMapping(ShaderStage stage, Span<const MetalBindingRemap> mapping,
                                       const Limits& limits) noexcept {
    if ((stage != ShaderStage::Vertex && stage != ShaderStage::Fragment) || (mapping.Size() && !mapping.Data()) ||
        mapping.Size() > 64) {
        return false;
    }
    u32 next[] = {0, stage == ShaderStage::Vertex ? 2u : 0u, 0, 0};
    const u32 end[] = {0, 31, limits.maxSampledTexturesPerShaderStage, 16};
    for (usize i = 0; i < mapping.Size(); ++i) {
        const MetalBindingRemap& slot = mapping.Data()[i];
        if (slot.group >= limits.maxBindGroups || slot.binding >= limits.maxBindingsPerBindGroup || slot.kind < 1 ||
            slot.kind > 3 || slot.element || slot.index >= end[slot.kind] || slot.index != next[slot.kind]++) {
            return false;
        }
        if (i) {
            const MetalBindingRemap& prev = mapping.Data()[i - 1];
            if (prev.group > slot.group || (prev.group == slot.group && prev.binding >= slot.binding)) {
                return false;
            }
        }
    }
    return true;
}

enum class Completion { Pending, Ready, Fault };

// A drawable may be skipped (zero timestamp) or arrive before the GPU callback.
// The owner must also retire the queue prefix including the present command.
[[nodiscard]] constexpr Completion FirstPresentation(bool retired, double shownAt) noexcept {
    if (!retired || shownAt < 0.0) {
        return Completion::Pending;
    }
    return shownAt > 0.0 ? Completion::Ready : Completion::Fault;
}

// Each callback writes only its own event. The owner polls events from the head.
// A presentation event repeats the last successful submission's sequence number.
[[nodiscard]] constexpr Completion CheckCompletion(u32 epoch, u64 prefix, u32 eventEpoch, u64 sequence, bool present,
                                                   int state) noexcept {
    if (epoch != eventEpoch || !epoch || !sequence ||
        (present ? sequence != prefix : (prefix == UINT64_MAX || sequence != prefix + 1))) {
        return Completion::Fault;
    }
    return state == 0 ? Completion::Pending : state == 1 ? Completion::Ready : Completion::Fault;
}

// Source is a 256-byte row-aligned blit. Preserve the upper-left origin.
[[nodiscard]] inline bool Unpack(Span<const u8> source, Span<u8> rgba, u32 width, u32 height, Format format) noexcept {
    const u64 packed = static_cast<u64>(width) * 4;
    const u64 pitch = (packed + 255) & ~u64(255);
    if (!width || !height || !source.Data() || !rgba.Data() ||
        (format != Format::RGBA8Unorm && format != Format::BGRA8Unorm) || height > source.Size() / pitch ||
        height > rgba.Size() / packed) {
        return false;
    }
    const u32 red = format == Format::BGRA8Unorm ? 2 : 0;
    for (u32 y = 0; y < height; ++y) {
        const u8* src = source.Data() + y * pitch;
        u8* dst = rgba.Data() + y * packed;
        for (u32 x = 0; x < width; ++x) {
            dst[0] = src[red];
            dst[1] = src[1];
            dst[2] = src[2 - red];
            dst[3] = src[3];
            src += 4;
            dst += 4;
        }
    }
    return true;
}

} // namespace nova::rhi::metal
