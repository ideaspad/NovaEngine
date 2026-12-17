#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nova::rhi {

// Packed 64-bit generational handle:
//   bits  0..23 : slot index (16,777,215 max slots per table)
//   bits 24..39 : slot generation (1..65535, 0 means never allocated)
//   bits 40..63 : device epoch (1..16,777,215; identifies the owning device)
inline constexpr uint32_t kHandleIndexBits = 24;
inline constexpr uint32_t kHandleGenerationBits = 16;
inline constexpr uint32_t kHandleEpochBits = 24;
inline constexpr uint32_t kHandleIndexMask = (1u << kHandleIndexBits) - 1u;
inline constexpr uint32_t kHandleGenerationMask = (1u << kHandleGenerationBits) - 1u;
inline constexpr uint32_t kHandleEpochMask = (1u << kHandleEpochBits) - 1u;
inline constexpr uint32_t kHandleIndexShift = 0u;
inline constexpr uint32_t kHandleGenerationShift = kHandleIndexBits;
inline constexpr uint32_t kHandleEpochShift = kHandleIndexBits + kHandleGenerationBits;

enum class ResourceKind : uint8_t {
    Buffer = 0,
    Texture,
    TextureView,
    Sampler,
    ShaderModule,
    BindGroupLayout,
    BindGroup,
    PipelineLayout,
    RenderPipeline,
    Fence,
    Swapchain,
};

[[nodiscard]] inline const char* ResourceKindName(ResourceKind kind) noexcept {
    switch (kind) {
        case ResourceKind::Buffer: return "Buffer";
        case ResourceKind::Texture: return "Texture";
        case ResourceKind::TextureView: return "TextureView";
        case ResourceKind::Sampler: return "Sampler";
        case ResourceKind::ShaderModule: return "ShaderModule";
        case ResourceKind::BindGroupLayout: return "BindGroupLayout";
        case ResourceKind::BindGroup: return "BindGroup";
        case ResourceKind::PipelineLayout: return "PipelineLayout";
        case ResourceKind::RenderPipeline: return "RenderPipeline";
        case ResourceKind::Fence: return "Fence";
        case ResourceKind::Swapchain: return "Swapchain";
    }
    return "Unknown";
}

template <typename Tag>
struct Handle {
    uint64_t value = 0;

    constexpr Handle() noexcept = default;
    constexpr explicit Handle(uint64_t raw) noexcept : value(raw) {}

    [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0; }
    [[nodiscard]] explicit constexpr operator bool() const noexcept { return IsValid(); }
    [[nodiscard]] constexpr uint32_t Index() const noexcept {
        return static_cast<uint32_t>(value) & kHandleIndexMask;
    }
    [[nodiscard]] constexpr uint32_t Generation() const noexcept {
        return (static_cast<uint32_t>(value >> kHandleGenerationShift)) & kHandleGenerationMask;
    }
    [[nodiscard]] constexpr uint32_t DeviceEpoch() const noexcept {
        return (static_cast<uint32_t>(value >> kHandleEpochShift)) & kHandleEpochMask;
    }
    [[nodiscard]] constexpr bool operator==(const Handle& other) const noexcept { return value == other.value; }
    [[nodiscard]] constexpr bool operator!=(const Handle& other) const noexcept { return value != other.value; }
};

template <typename Tag>
[[nodiscard]] constexpr Handle<Tag> MakeHandle(uint32_t epoch, uint32_t index, uint32_t generation) noexcept {
    if (index > kHandleIndexMask || generation == 0 || generation > kHandleGenerationMask ||
        epoch == 0 || epoch > kHandleEpochMask) {
        return Handle<Tag>();
    }
    const uint64_t raw = (static_cast<uint64_t>(index) & kHandleIndexMask) |
                         ((static_cast<uint64_t>(generation) & kHandleGenerationMask) << kHandleGenerationShift) |
                         ((static_cast<uint64_t>(epoch) & kHandleEpochMask) << kHandleEpochShift);
    return Handle<Tag>(raw);
}

struct BufferTag {};
struct TextureTag {};
struct TextureViewTag {};
struct SamplerTag {};
struct ShaderModuleTag {};
struct BindGroupLayoutTag {};
struct BindGroupTag {};
struct PipelineLayoutTag {};
struct RenderPipelineTag {};
struct FenceTag {};
struct SwapchainTag {};

using BufferHandle = Handle<BufferTag>;
using TextureHandle = Handle<TextureTag>;
using TextureViewHandle = Handle<TextureViewTag>;
using SamplerHandle = Handle<SamplerTag>;
using ShaderModuleHandle = Handle<ShaderModuleTag>;
using ShaderHandle = ShaderModuleHandle;
using BindGroupLayoutHandle = Handle<BindGroupLayoutTag>;
using BindGroupHandle = Handle<BindGroupTag>;
using PipelineLayoutHandle = Handle<PipelineLayoutTag>;
using RenderPipelineHandle = Handle<RenderPipelineTag>;
using PipelineHandle = RenderPipelineHandle;
using FenceHandle = Handle<FenceTag>;
using SwapchainHandle = Handle<SwapchainTag>;

struct SubmissionToken {
    uint64_t value = 0;
    uint32_t epoch = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0 && epoch != 0; }
    [[nodiscard]] constexpr bool operator==(const SubmissionToken& other) const noexcept {
        return value == other.value && epoch == other.epoch;
    }
    [[nodiscard]] constexpr bool operator!=(const SubmissionToken& other) const noexcept { return !(*this == other); }
};

} // namespace nova::rhi
