#pragma once

#include <stdint.h>

#if !defined(NOVA_WINDOW_RECOVERY_TEST)
#error "This CPU fixture must never replace the SDK RHI."
#endif

// A draw fence and the terminal marker are independent. Each variant compiles
// Recover, Stop, RetireAll and PollImages from the production translation units.
namespace nova::rhi {
struct Handle {
    uint64_t value = 0;
    bool IsValid() const noexcept {
        return value != 0;
    }
    bool operator==(const Handle&) const noexcept = default;
};
using SwapchainHandle = Handle;
using BindGroupLayoutHandle = Handle;
using SamplerHandle = Handle;
using PipelineLayoutHandle = Handle;
using ShaderModuleHandle = Handle;
using RenderPipelineHandle = Handle;
using TextureHandle = Handle;
using TextureViewHandle = Handle;
using BindGroupHandle = Handle;
using BufferHandle = Handle;

struct SubmissionToken {
    uint64_t epoch = 0;
    uint64_t value = 0;
    bool IsValid() const noexcept {
        return value != 0;
    }
    bool operator==(const SubmissionToken&) const noexcept = default;
};
struct SwapchainImage {};
struct Retirement {
    uint32_t pendingTextures = 0;
    uint32_t pendingViews = 0;
};
struct Result {
    bool IsOk() const noexcept {
        return true;
    }
    bool IsErr() const noexcept {
        return false;
    }
};

struct IDevice {
    uint32_t retired = 0;
    bool drawComplete = false;

    uint32_t GetEpoch() const noexcept {
        return 1;
    }
    bool IsLost() const noexcept {
        return false;
    }
    bool IsComplete(SubmissionToken) const noexcept {
        return drawComplete;
    }
    Retirement TextureRetirements() const noexcept {
        return {};
    }
    Result DestroyBindGroup(Handle) noexcept {
        return {};
    }
    Result DestroyBuffer(Handle) noexcept {
        return {};
    }
    Result RetireTexture(Handle, Handle) noexcept {
        ++retired;
        return {};
    }
    void Poll() noexcept {}
};
} // namespace nova::rhi
