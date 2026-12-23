#pragma once

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "batcher2d.hpp"
#include "commands/command_encoder.hpp"
#include "device/device_base.hpp"
#include "draw_types.hpp"
#include "gpu_shaders.hpp"
#include "graphics2d.hpp"
#include "memory/allocator.hpp"

namespace nova::check01_batcher_gpu {

inline constexpr uint32_t kWidth = 256u;
inline constexpr uint32_t kHeight = 256u;
inline constexpr uint32_t kImageBytes = kWidth * kHeight * 4u;
inline constexpr uint32_t kCaptureCount = 2u; // 0=initial, 1=restored

inline constexpr uint32_t kExpectedBatches = 8u;
inline constexpr uint32_t kExpectedInstancedDraws = 2u;
inline constexpr uint32_t kExpectedIndexedDraws = 6u;
inline constexpr uint32_t kExpectedUint16IndexedDraws = 4u;
inline constexpr uint32_t kExpectedUint32IndexedDraws = 2u;

inline uint8_t gImages[kCaptureCount][kImageBytes]{};
inline uint8_t gGraphImage[kImageBytes]{};
inline HeapAllocator gHeap;

struct SubmitAuditStats {
    uint32_t writeCalls = 0u;
    uint32_t waitCalls = 0u;
    uint32_t submitAttempts = 0u;
    uint64_t writeBytes = 0u;
    uint32_t submitCalls = 0u;
    uint32_t renderPasses = 0u;
    uint32_t setPipelineCount = 0u;
    uint32_t setBindGroupCount = 0u;
    uint32_t setVertexBufferCount = 0u;
    uint32_t setIndexBufferCount = 0u;
    uint32_t setIndexUint16Count = 0u;
    uint32_t setIndexUint32Count = 0u;
    uint32_t setScissorCount = 0u;
    uint32_t drawCount = 0u;
    uint32_t drawIndexedCount = 0u;
    uint32_t totalIndexedElements = 0u;
    uint32_t totalInstancedElements = 0u;
};

// Pass-through rhi::IDevice proxy that forwards 100% of calls directly to the
// real GPU device (WebGL2Device / Android Vulkan) while auditing every sealed
// CommandBuffer submitted by the direct and externally recorded paths.
class SubmitAuditDevice final : public rhi::IDevice {
public:
    explicit SubmitAuditDevice(rhi::IDevice& target) noexcept : m_target(target) {}

    void ResetStats() noexcept { m_stats = SubmitAuditStats{}; }
    [[nodiscard]] const SubmitAuditStats& Stats() const noexcept { return m_stats; }

    rhi::BackendType GetBackendType() const noexcept override { return m_target.GetBackendType(); }
    rhi::DeviceTier GetTier() const noexcept override { return m_target.GetTier(); }
    rhi::Feature GetFeatures() const noexcept override { return m_target.GetFeatures(); }
    const rhi::Limits& GetLimits() const noexcept override { return m_target.GetLimits(); }
    rhi::DeviceCaps GetCaps() const noexcept override { return m_target.GetCaps(); }
    rhi::FormatCapabilities GetFormatCapabilities(rhi::Format format) const noexcept override {
        return m_target.GetFormatCapabilities(format);
    }
    rhi::u32 GetEpoch() const noexcept override { return m_target.GetEpoch(); }
    bool IsLost() const noexcept override { return m_target.IsLost(); }
    ErrorCode LostReason() const noexcept override { return m_target.LostReason(); }

    Result<rhi::BufferHandle> CreateBuffer(const rhi::BufferDesc& desc) override {
        return m_target.CreateBuffer(desc);
    }
    Result<rhi::TextureHandle> CreateTexture(const rhi::TextureDesc& desc) override {
        return m_target.CreateTexture(desc);
    }
    Result<rhi::TextureViewHandle> CreateTextureView(rhi::TextureHandle texture,
                                                     const rhi::TextureViewDesc& desc) override {
        return m_target.CreateTextureView(texture, desc);
    }
    Result<rhi::SamplerHandle> CreateSampler(const rhi::SamplerDesc& desc) override {
        return m_target.CreateSampler(desc);
    }
    Result<rhi::ShaderModuleHandle> CreateShaderModule(const rhi::ShaderModuleDesc& desc) override {
        return m_target.CreateShaderModule(desc);
    }
    Result<rhi::BindGroupLayoutHandle> CreateBindGroupLayout(const rhi::BindGroupLayoutDesc& desc) override {
        return m_target.CreateBindGroupLayout(desc);
    }
    Result<rhi::BindGroupHandle> CreateBindGroup(const rhi::BindGroupDesc& desc) override {
        return m_target.CreateBindGroup(desc);
    }
    Result<rhi::PipelineLayoutHandle> CreatePipelineLayout(const rhi::PipelineLayoutDesc& desc) override {
        return m_target.CreatePipelineLayout(desc);
    }
    Result<rhi::RenderPipelineHandle> CreateRenderPipeline(const rhi::RenderPipelineDesc& desc) override {
        return m_target.CreateRenderPipeline(desc);
    }
    Result<rhi::FenceHandle> CreateFence(rhi::u64 initialValue = 0) override {
        return m_target.CreateFence(initialValue);
    }
    Result<rhi::SwapchainHandle> CreateSwapchain(const rhi::SwapchainDesc& desc) override {
        return m_target.CreateSwapchain(desc);
    }

    Result<void> DestroyResource(rhi::ResourceKind kind, rhi::u64 handleRaw) override {
        return m_target.DestroyResource(kind, handleRaw);
    }
    Result<void> DestroyBuffer(rhi::BufferHandle handle) override { return m_target.DestroyBuffer(handle); }
    Result<void> DestroyTexture(rhi::TextureHandle handle) override { return m_target.DestroyTexture(handle); }
    Result<void> RetireTexture(rhi::TextureHandle texture, rhi::TextureViewHandle view) override {
        return m_target.RetireTexture(texture, view);
    }
    Result<void> RetireOffscreenTexture(rhi::TextureHandle texture, rhi::TextureViewHandle view) override {
        return m_target.RetireOffscreenTexture(texture, view);
    }
    rhi::TextureRetirementStats TextureRetirements() const noexcept override {
        return m_target.TextureRetirements();
    }
    Result<void> DestroyTextureView(rhi::TextureViewHandle handle) override {
        return m_target.DestroyTextureView(handle);
    }
    Result<void> DestroySampler(rhi::SamplerHandle handle) override { return m_target.DestroySampler(handle); }
    Result<void> DestroyShaderModule(rhi::ShaderModuleHandle handle) override {
        return m_target.DestroyShaderModule(handle);
    }
    Result<void> DestroyBindGroupLayout(rhi::BindGroupLayoutHandle handle) override {
        return m_target.DestroyBindGroupLayout(handle);
    }
    Result<void> DestroyBindGroup(rhi::BindGroupHandle handle) override { return m_target.DestroyBindGroup(handle); }
    Result<void> DestroyPipelineLayout(rhi::PipelineLayoutHandle handle) override {
        return m_target.DestroyPipelineLayout(handle);
    }
    Result<void> DestroyRenderPipeline(rhi::RenderPipelineHandle handle) override {
        return m_target.DestroyRenderPipeline(handle);
    }
    Result<void> DestroyFence(rhi::FenceHandle handle) override { return m_target.DestroyFence(handle); }
    Result<void> DestroySwapchain(rhi::SwapchainHandle handle) override { return m_target.DestroySwapchain(handle); }

    Result<rhi::NormalizedBufferDesc> GetBufferDesc(rhi::BufferHandle handle) const override {
        return m_target.GetBufferDesc(handle);
    }
    Result<rhi::NormalizedTextureDesc> GetTextureDesc(rhi::TextureHandle handle) const override {
        return m_target.GetTextureDesc(handle);
    }
    Result<rhi::TextureHandle> GetTextureViewTexture(rhi::TextureViewHandle view) const override {
        return m_target.GetTextureViewTexture(view);
    }
    Result<rhi::NormalizedTextureViewDesc> GetTextureViewDesc(rhi::TextureViewHandle view) const override {
        return m_target.GetTextureViewDesc(view);
    }
    Result<rhi::ShaderStage> GetShaderStage(rhi::ShaderModuleHandle shader) const override {
        return m_target.GetShaderStage(shader);
    }
    Result<const rhi::RenderPipelineInfo*> GetRenderPipelineInfo(rhi::RenderPipelineHandle pipeline) const override {
        return m_target.GetRenderPipelineInfo(pipeline);
    }
    Result<rhi::BindGroupLayoutHandle> GetBindGroupLayoutHandle(rhi::BindGroupHandle group) const override {
        return m_target.GetBindGroupLayoutHandle(group);
    }
    Result<rhi::u32> GetBindGroupGroup(rhi::BindGroupHandle group) const override {
        return m_target.GetBindGroupGroup(group);
    }
    Result<const Array<rhi::NormalizedBindGroupEntry>*> GetBindGroupEntries(rhi::BindGroupHandle group) const override {
        return m_target.GetBindGroupEntries(group);
    }
    Result<rhi::u32> GetPipelineLayoutGroupCount(rhi::PipelineLayoutHandle layout) const override {
        return m_target.GetPipelineLayoutGroupCount(layout);
    }
    Result<rhi::BindGroupLayoutHandle> GetPipelineLayoutGroup(rhi::PipelineLayoutHandle layout,
                                                              rhi::u32 groupIndex) const override {
        return m_target.GetPipelineLayoutGroup(layout, groupIndex);
    }
    Result<rhi::u64> GetFenceValue(rhi::FenceHandle fence) const override { return m_target.GetFenceValue(fence); }

    Result<void> WriteBuffer(rhi::BufferHandle buffer, rhi::u64 offset, Span<const rhi::u8> data) override {
        ++m_stats.writeCalls;
        m_stats.writeBytes += data.Size();
        return m_target.WriteBuffer(buffer, offset, data);
    }
    Result<rhi::SubmissionToken> Submit(const rhi::CommandBuffer& commandBuffer) override {
        ++m_stats.submitAttempts;
        const Result<rhi::SubmissionToken> res = m_target.Submit(commandBuffer);
        if (res.IsOk()) {
            m_stats.submitCalls += 1u;
            rhi::CommandStreamReader reader = commandBuffer.Reader();
            rhi::CommandRecordView rec{};
            while (reader.Next(rec)) {
                switch (rec.op) {
                    case rhi::CommandOp::BeginRenderPass: m_stats.renderPasses += 1u; break;
                    case rhi::CommandOp::SetPipeline: m_stats.setPipelineCount += 1u; break;
                    case rhi::CommandOp::SetBindGroup: m_stats.setBindGroupCount += 1u; break;
                    case rhi::CommandOp::SetVertexBuffer: m_stats.setVertexBufferCount += 1u; break;
                    case rhi::CommandOp::SetIndexBuffer: {
                        m_stats.setIndexBufferCount += 1u;
                        const auto* p = rec.TryAs<rhi::CommandSetIndexBufferPayload>();
                        if (p != nullptr) {
                            if (p->format == rhi::IndexFormat::Uint16) {
                                m_stats.setIndexUint16Count += 1u;
                            } else {
                                m_stats.setIndexUint32Count += 1u;
                            }
                        }
                        break;
                    }
                    case rhi::CommandOp::SetScissor: m_stats.setScissorCount += 1u; break;
                    case rhi::CommandOp::Draw: {
                        m_stats.drawCount += 1u;
                        const auto* p = rec.TryAs<rhi::CommandDrawPayload>();
                        if (p != nullptr) {
                            m_stats.totalInstancedElements += p->instanceCount;
                        }
                        break;
                    }
                    case rhi::CommandOp::DrawIndexed: {
                        m_stats.drawIndexedCount += 1u;
                        const auto* p = rec.TryAs<rhi::CommandDrawIndexedPayload>();
                        if (p != nullptr) {
                            m_stats.totalIndexedElements += p->indexCount;
                        }
                        break;
                    }
                    default: break;
                }
            }
        }
        return res;
    }
    bool IsComplete(rhi::SubmissionToken token) const noexcept override { return m_target.IsComplete(token); }
    Result<void> WaitIdle() override {
        ++m_stats.waitCalls;
        return m_target.WaitIdle();
    }
    void Poll() noexcept override { m_target.Poll(); }
    void CollectGarbage() noexcept override { m_target.CollectGarbage(); }

    Result<rhi::SwapchainImage> AcquireNextImage(rhi::SwapchainHandle swapchain) override {
        return m_target.AcquireNextImage(swapchain);
    }
    Result<void> Present(rhi::SwapchainHandle swapchain, const rhi::SwapchainImage& image,
                         rhi::SubmissionToken token) override {
        return m_target.Present(swapchain, image, token);
    }
    Result<void> ReconfigureSwapchain(rhi::SwapchainHandle swapchain, rhi::u32 width, rhi::u32 height) override {
        return m_target.ReconfigureSwapchain(swapchain, width, height);
    }

    rhi::UploadRing& GetUploadRing() noexcept override { return m_target.GetUploadRing(); }
    const rhi::UploadRing& GetUploadRing() const noexcept override { return m_target.GetUploadRing(); }

private:
    rhi::IDevice& m_target;
    SubmitAuditStats m_stats{};
};

struct OldEpochSnapshot {
    uint32_t oldEpoch = 0u;
    rhi::TextureViewHandle colorView{};
    rhi::BindGroupHandle quadBg{};
    rhi::BindGroupHandle meshBgA{};
    rhi::BufferHandle instanceBuf{};
    rhi::BufferHandle meshVertBuf{};
    rhi::BufferHandle meshIdx16Buf{};
    rhi::BufferHandle meshIdx32Buf{};
    rhi::BindGroupHandle oldBatchGroups[kExpectedBatches]{};
    render::Graphics2D oldGraphics;
    render::Batcher2D oldBatcher;
    bool valid = false;

    void Clear() noexcept {
        oldGraphics = render::Graphics2D{};
        oldBatcher = render::Batcher2D{};
        valid = false;
    }
};

inline bool CheckResult(Result<void> result, const char* context) noexcept {
    if (result.IsOk()) {
        return true;
    }
    const Error& err = result.GetError();
    printf("error context=%s code=%u position=%u msg=%.*s\n", context, static_cast<unsigned>(err.code), err.position,
           static_cast<int>(err.message.Size()), err.message.Data());
    return false;
}

inline bool CheckDeviceClean(rhi::DeviceBase& device) noexcept {
    const size_t live = device.LiveBufferCount() + device.LiveTextureCount() + device.LiveTextureViewCount() +
                        device.LiveSamplerCount() + device.LiveShaderCount() + device.LiveBindGroupCount() +
                        device.LiveBindGroupLayoutCount() + device.LivePipelineLayoutCount() +
                        device.LiveRenderPipelineCount() + device.LiveFenceCount() + device.LiveSwapchainCount();
    const size_t pending = device.PendingDeferredCount();
    printf("live=%llu pending=%llu\n", static_cast<unsigned long long>(live), static_cast<unsigned long long>(pending));
    return live == 0u && pending == 0u;
}

inline bool CheckHeapClean() noexcept {
    printf("leaks=%llu bytes=%llu invalid=%llu\n", static_cast<unsigned long long>(gHeap.ActiveCount()),
           static_cast<unsigned long long>(gHeap.ActiveBytes()),
           static_cast<unsigned long long>(gHeap.InvalidDeallocationCount()));
    return gHeap.ActiveCount() == 0u && gHeap.ActiveBytes() == 0u && gHeap.InvalidDeallocationCount() == 0u;
}

template <class T>
inline Result<void> TakeHandle(Result<T> res, T& out) noexcept {
    if (res.IsErr()) {
        return res.GetError();
    }
    out = res.Value();
    return Result<void>::Success();
}

inline Result<void> UploadTextureData(rhi::IDevice& device, AllocatorContext alloc, rhi::TextureHandle texture,
                                      uint32_t width, uint32_t height, Span<const uint8_t> pixels) noexcept {
    rhi::BufferDesc bd{};
    bd.label = StringView("Check01.TexUpload");
    bd.usage = rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
    bd.memory = rhi::MemoryType::CPUToGPU;
    bd.size = pixels.Size();
    rhi::BufferHandle staging{};
    Result<void> step = TakeHandle(device.CreateBuffer(bd), staging);
    if (step.IsErr()) {
        return step;
    }
    step = device.WriteBuffer(staging, 0u, pixels);
    if (step.IsOk()) {
        rhi::CommandEncoder enc;
        step = enc.Initialize(device, alloc, {});
        if (step.IsOk()) {
            rhi::BufferTextureCopy copy{};
            copy.buffer = staging;
            copy.bufferOffset = 0u;
            copy.bytesPerRow = width * 4u;
            copy.rowsPerImage = height;
            copy.texture = texture;
            copy.mipLevel = 0u;
            copy.arrayLayer = 0u;
            copy.origin = rhi::Origin3D{0u, 0u, 0u};
            copy.extent = rhi::Extent3D{width, height, 1u};
            step = enc.CopyBufferToTexture(copy);
        }
        if (step.IsOk()) {
            Result<rhi::CommandBuffer> cmd = enc.Finish();
            if (cmd.IsErr()) {
                step = cmd.GetError();
            } else {
                Result<rhi::SubmissionToken> sub = device.Submit(cmd.Value());
                if (sub.IsErr()) {
                    step = sub.GetError();
                } else {
                    step = device.WaitIdle();
                }
            }
        } else {
            enc.Abort();
        }
    }
    const Result<void> destroyed = device.DestroyBuffer(staging);
    const Result<void> waited = device.WaitIdle();
    if (step.IsErr()) {
        return step;
    }
    if (destroyed.IsErr()) {
        return destroyed;
    }
    return waited;
}

// 96x96 RGBA8Unorm Atlas A: 4x 48x48 opaque tiles (1:1 texel aligned).
inline void BuildAtlasAPixels(uint8_t* outRgba) noexcept {
    constexpr uint32_t w = 96u;
    constexpr uint32_t h = 96u;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t r = 255u;
            uint8_t g = 255u;
            uint8_t b = 255u;
            if (x < 48u && y < 48u) {
                // Tile 0 (TL): crimson / gold 12x12 checkerboard
                const bool chk = (((x / 12u) + (y / 12u)) & 1u) == 0u;
                r = chk ? 220u : 248u;
                g = chk ? 48u : 200u;
                b = chk ? 56u : 48u;
            } else if (x >= 48u && y < 48u) {
                // Tile 1 (TR): teal background + bright lime diamond
                const int32_t dx = static_cast<int32_t>(x - 48u) - 24;
                const int32_t dy = static_cast<int32_t>(y) - 24;
                const int32_t adx = dx < 0 ? -dx : dx;
                const int32_t ady = dy < 0 ? -dy : dy;
                if (adx + ady <= 16) {
                    r = 120u;
                    g = 248u;
                    b = 96u;
                } else {
                    r = 24u;
                    g = 156u;
                    b = 168u;
                }
            } else if (x < 48u && y >= 48u) {
                // Tile 2 (BL): cobalt + cyan 6px stripes
                const bool band = (((y - 48u) / 6u) & 1u) == 0u;
                r = band ? 48u : 112u;
                g = band ? 104u : 232u;
                b = band ? 240u : 255u;
            } else {
                // Tile 3 (BR): warm coral solid
                r = 232u;
                g = 112u;
                b = 72u;
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outRgba[idx + 0u] = r;
            outRgba[idx + 1u] = g;
            outRgba[idx + 2u] = b;
            outRgba[idx + 3u] = 255u;
        }
    }
}

// 96x48 RGBA8Unorm Atlas B:
//   Left 48x48  [0..48, 0..48): semi-transparent framed emblem with alpha=0 cutout windows,
//                               alpha=160 magenta cross, alpha=128 violet body, alpha=255 gold border.
//   Right 48x48 [48..96, 0..48): crisp "M5" glyph strokes (white alpha=255 on alpha=0 background).
inline void BuildAtlasBPixels(uint8_t* outRgba) noexcept {
    constexpr uint32_t w = 96u;
    constexpr uint32_t h = 48u;
    for (uint32_t y = 0; y < h; ++y) {
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t r = 0u;
            uint8_t g = 0u;
            uint8_t b = 0u;
            uint8_t a = 0u;
            if (x < 48u) {
                const bool border = (x < 4u || y < 4u || x >= 44u || y >= 44u);
                const bool cutoutTL = (x >= 8u && x < 18u && y >= 8u && y < 18u);
                const bool cutoutBR = (x >= 30u && x < 40u && y >= 30u && y < 40u);
                const bool cross = ((x >= 20u && x < 28u) || (y >= 20u && y < 28u)) &&
                                   (x >= 8u && x < 40u && y >= 8u && y < 40u);
                if (border) {
                    r = 255u;
                    g = 176u;
                    b = 32u;
                    a = 255u;
                } else if (cutoutTL || cutoutBR) {
                    r = 0u;
                    g = 0u;
                    b = 0u;
                    a = 0u;
                } else if (cross) {
                    r = 240u;
                    g = 64u;
                    b = 208u;
                    a = 160u;
                } else {
                    r = 96u;
                    g = 40u;
                    b = 160u;
                    a = 128u;
                }
            } else {
                const uint32_t lx = x - 48u;
                // Crisp block glyph "M" in lx=[4..22], y=[8..40]
                const bool mLeft = (lx >= 4u && lx < 8u && y >= 8u && y < 40u);
                const bool mRight = (lx >= 18u && lx < 22u && y >= 8u && y < 40u);
                const bool mDiagL = (lx >= 8u && lx < 13u && y >= 8u + (lx - 8u) * 2u && y < 14u + (lx - 8u) * 2u);
                const bool mDiagR = (lx >= 13u && lx < 18u && y >= 8u + (17u - lx) * 2u && y < 14u + (17u - lx) * 2u);
                // Crisp block glyph "5" in lx=[26..44], y=[8..40]
                const bool fTop = (lx >= 26u && lx < 44u && y >= 8u && y < 13u);
                const bool fLeft = (lx >= 26u && lx < 31u && y >= 8u && y < 25u);
                const bool fMid = (lx >= 26u && lx < 44u && y >= 21u && y < 26u);
                const bool fRight = (lx >= 39u && lx < 44u && y >= 21u && y < 40u);
                const bool fBot = (lx >= 26u && lx < 44u && y >= 35u && y < 40u);
                if (mLeft || mRight || mDiagL || mDiagR || fTop || fLeft || fMid || fRight || fBot) {
                    r = 255u;
                    g = 255u;
                    b = 255u;
                    a = 255u;
                }
            }
            const size_t idx = (static_cast<size_t>(y) * w + x) * 4u;
            outRgba[idx + 0u] = r;
            outRgba[idx + 1u] = g;
            outRgba[idx + 2u] = b;
            outRgba[idx + 3u] = a;
        }
    }
}

struct DrawTargets {
    rhi::TextureHandle colorTex{};
    rhi::TextureViewHandle colorView{};
    rhi::BufferHandle instanceGpuBuf{};
    rhi::BufferHandle meshVertGpuBuf{};
    rhi::BufferHandle meshIdx16GpuBuf{};
    rhi::BufferHandle meshIdx32GpuBuf{};
};

struct SceneResources {
    rhi::IDevice* device = nullptr;
    // Separate destinations prevent stale direct-path data from hiding a missing graph upload or draw.
    DrawTargets direct{};
    DrawTargets graph{};
    rhi::TextureHandle atlasATex{};
    rhi::TextureViewHandle atlasAView{};
    rhi::TextureHandle atlasBTex{};
    rhi::TextureViewHandle atlasBView{};
    rhi::SamplerHandle nearestSampler{};
    rhi::SamplerHandle linearSampler{};
    rhi::ShaderModuleHandle quadVs{};
    rhi::ShaderModuleHandle quadFs{};
    rhi::ShaderModuleHandle meshVs{};
    rhi::ShaderModuleHandle meshFs{};
    rhi::BindGroupLayoutHandle quadBgl{};
    rhi::BindGroupLayoutHandle meshBgl{};
    rhi::BindGroupLayoutHandle uboBgl{};
    rhi::PipelineLayoutHandle quadPl{};
    rhi::PipelineLayoutHandle meshPl{};
    rhi::RenderPipelineHandle quadPipeline{};
    rhi::RenderPipelineHandle meshPipeline{};
    rhi::BufferHandle dummyUbo{};
    rhi::BindGroupHandle bgQuadAB{};
    rhi::BindGroupHandle bgQuadBA{};
    rhi::BindGroupHandle bgQuadBB{};
    rhi::BindGroupHandle bgQuadWrongSampler{};
    rhi::BindGroupHandle bgMeshA{};
    rhi::BindGroupHandle bgMeshB{};
    rhi::BindGroupHandle bgMeshWrongSampler{};
    rhi::BindGroupHandle bgUboOnly{};

    Result<void> Create(rhi::IDevice& dev, AllocatorContext alloc) noexcept {
        device = &dev;
        Result<void> step = Result<void>::Success();

        auto makeTex = [&](const char* label, uint32_t w, uint32_t h, rhi::TextureUsage usage,
                           rhi::TextureHandle& outT, rhi::TextureViewHandle& outV) -> Result<void> {
            rhi::TextureDesc td{};
            td.label = StringView(label);
            td.dimension = rhi::TextureDimension::Dim2D;
            td.format = rhi::Format::RGBA8Unorm;
            td.extent = rhi::Extent3D{w, h, 1u};
            td.mipLevels = 1u;
            td.usage = usage;
            Result<void> r = TakeHandle(dev.CreateTexture(td), outT);
            if (r.IsErr()) {
                return r;
            }
            rhi::TextureViewDesc tvd{};
            tvd.label = StringView(label);
            return TakeHandle(dev.CreateTextureView(outT, tvd), outV);
        };

        if (step.IsOk()) {
            step = makeTex("Check01.AtlasA", 96u, 96u, rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                           atlasATex, atlasAView);
        }
        if (step.IsOk()) {
            step = makeTex("Check01.AtlasB", 96u, 48u, rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst,
                           atlasBTex, atlasBView);
        }

        if (step.IsOk()) {
            uint8_t atlasAData[96u * 96u * 4u];
            BuildAtlasAPixels(atlasAData);
            step = UploadTextureData(dev, alloc, atlasATex, 96u, 96u,
                                     Span<const uint8_t>(atlasAData, sizeof(atlasAData)));
        }
        if (step.IsOk()) {
            uint8_t atlasBData[96u * 48u * 4u];
            BuildAtlasBPixels(atlasBData);
            step = UploadTextureData(dev, alloc, atlasBTex, 96u, 48u,
                                     Span<const uint8_t>(atlasBData, sizeof(atlasBData)));
        }

        if (step.IsOk()) {
            rhi::SamplerDesc sd{};
            sd.label = StringView("Check01.Nearest");
            sd.magFilter = rhi::FilterMode::Nearest;
            sd.minFilter = rhi::FilterMode::Nearest;
            sd.mipmapFilter = rhi::FilterMode::Nearest;
            step = TakeHandle(dev.CreateSampler(sd), nearestSampler);
        }
        if (step.IsOk()) {
            rhi::SamplerDesc sd{};
            sd.label = StringView("Check01.Linear");
            sd.magFilter = rhi::FilterMode::Linear;
            sd.minFilter = rhi::FilterMode::Linear;
            sd.mipmapFilter = rhi::FilterMode::Nearest;
            step = TakeHandle(dev.CreateSampler(sd), linearSampler);
        }

        const OfflineShaderSet shaders = OfflineShaders();
        if (step.IsOk()) {
            step = TakeHandle(
                dev.CreateShaderModule({StringView("quad2d.vert"), rhi::ShaderStage::Vertex, StringView("main"),
                                        shaders.quad[0]}),
                quadVs);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                dev.CreateShaderModule({StringView("quad2d.frag"), rhi::ShaderStage::Fragment, StringView("main"),
                                        shaders.quad[1]}),
                quadFs);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                dev.CreateShaderModule({StringView("mesh2d.vert"), rhi::ShaderStage::Vertex, StringView("main"),
                                        shaders.mesh[0]}),
                meshVs);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                dev.CreateShaderModule({StringView("mesh2d.frag"), rhi::ShaderStage::Fragment, StringView("main"),
                                        shaders.mesh[1]}),
                meshFs);
        }

        if (step.IsOk()) {
            const rhi::BindingLayoutEntry quadEntries[4] = {
                {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {1u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {2u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
                {3u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            };
            step = TakeHandle(
                dev.CreateBindGroupLayout({StringView("Check01.QuadBGL"), 0u,
                                           Span<const rhi::BindingLayoutEntry>(quadEntries, 4u)}),
                quadBgl);
        }
        if (step.IsOk()) {
            const rhi::BindingLayoutEntry meshEntries[2] = {
                {0u, rhi::BindingType::SampledTexture, rhi::ShaderStage::Fragment, 1u},
                {1u, rhi::BindingType::Sampler, rhi::ShaderStage::Fragment, 1u},
            };
            step = TakeHandle(
                dev.CreateBindGroupLayout({StringView("Check01.MeshBGL"), 0u,
                                           Span<const rhi::BindingLayoutEntry>(meshEntries, 2u)}),
                meshBgl);
        }
        if (step.IsOk()) {
            const rhi::BindingLayoutEntry uboEntries[1] = {
                {0u, rhi::BindingType::UniformBuffer, rhi::ShaderStage::Fragment, 1u},
            };
            step = TakeHandle(
                dev.CreateBindGroupLayout({StringView("Check01.UboBGL"), 0u,
                                           Span<const rhi::BindingLayoutEntry>(uboEntries, 1u)}),
                uboBgl);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                dev.CreatePipelineLayout({StringView("Check01.QuadPL"),
                                          Span<const rhi::BindGroupLayoutHandle>(&quadBgl, 1u)}),
                quadPl);
        }
        if (step.IsOk()) {
            step = TakeHandle(
                dev.CreatePipelineLayout({StringView("Check01.MeshPL"),
                                          Span<const rhi::BindGroupLayoutHandle>(&meshBgl, 1u)}),
                meshPl);
        }

        // Canonical 48B Instance2D & 20B Vertex2D layouts (ZERO CPU re-encoding).
        const render::Instance2DVertexLayoutSpec instSpec = render::MakeInstance2DVertexLayout(0u);
        const render::Vertex2DVertexLayoutSpec meshSpec = render::MakeVertex2DVertexLayout(0u);
        if (step.IsOk()) {
            step = render::ValidateInstance2DLayout(instSpec.Desc(), 0u);
        }
        if (step.IsOk()) {
            step = render::ValidateVertex2DLayout(meshSpec.Desc(), 0u);
        }

        rhi::ColorTargetState blendTarget{};
        blendTarget.format = rhi::Format::RGBA8Unorm;
        blendTarget.writeMask = 0x0Fu;
        blendTarget.blend.enabled = true;
        blendTarget.blend.color = {rhi::BlendFactor::SrcAlpha, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};
        blendTarget.blend.alpha = {rhi::BlendFactor::One, rhi::BlendFactor::OneMinusSrcAlpha, rhi::BlendOp::Add};

        if (step.IsOk()) {
            rhi::RenderPipelineDesc rpd{};
            rpd.label = StringView("Check01.QuadPipeline");
            rpd.layout = quadPl;
            rpd.vertexShader = quadVs;
            rpd.fragmentShader = quadFs;
            rpd.vertexLayout = instSpec.Desc();
            rpd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            rpd.primitive.cullMode = rhi::CullMode::None;
            rpd.colorTargets = Span<const rhi::ColorTargetState>(&blendTarget, 1u);
            step = TakeHandle(dev.CreateRenderPipeline(rpd), quadPipeline);
        }
        if (step.IsOk()) {
            rhi::RenderPipelineDesc rpd{};
            rpd.label = StringView("Check01.MeshPipeline");
            rpd.layout = meshPl;
            rpd.vertexShader = meshVs;
            rpd.fragmentShader = meshFs;
            rpd.vertexLayout = meshSpec.Desc();
            rpd.primitive.topology = rhi::PrimitiveTopology::TriangleList;
            rpd.primitive.cullMode = rhi::CullMode::None;
            rpd.colorTargets = Span<const rhi::ColorTargetState>(&blendTarget, 1u);
            step = TakeHandle(dev.CreateRenderPipeline(rpd), meshPipeline);
        }

        auto makeBuf = [&](const char* label, rhi::BufferUsage usage, uint64_t size,
                           rhi::BufferHandle& out) -> Result<void> {
            rhi::BufferDesc bd{};
            bd.label = StringView(label);
            bd.usage = usage | rhi::BufferUsage::CopyDst;
            bd.memory = rhi::MemoryType::CPUToGPU;
            bd.size = size;
            return TakeHandle(dev.CreateBuffer(bd), out);
        };
        auto makeTargets = [&](DrawTargets& dst) {
            if (step) {
                step = makeTex("Check01.Color", kWidth, kHeight, rhi::TextureUsage::ColorAttachment |
                               rhi::TextureUsage::CopySrc, dst.colorTex, dst.colorView);
            }
            if (step) {
                step = makeBuf("Check01.Instances", rhi::BufferUsage::Vertex, 16u * 1024u, dst.instanceGpuBuf);
            }
            if (step) {
                step = makeBuf("Check01.MeshVerts", rhi::BufferUsage::Vertex, 16u * 1024u, dst.meshVertGpuBuf);
            }
            if (step) {
                step = makeBuf("Check01.MeshIdx16", rhi::BufferUsage::Index, 8u * 1024u, dst.meshIdx16GpuBuf);
            }
            if (step) {
                step = makeBuf("Check01.MeshIdx32", rhi::BufferUsage::Index, 8u * 1024u, dst.meshIdx32GpuBuf);
            }
        };
        makeTargets(direct);
        makeTargets(graph);
        if (step.IsOk()) {
            step = makeBuf("Check01.DummyUbo", rhi::BufferUsage::Uniform, 64u, dummyUbo);
        }

        auto makeQuadBg = [&](const char* label, rhi::TextureViewHandle v0, rhi::TextureViewHandle v1,
                              rhi::SamplerHandle samp, rhi::BindGroupHandle& out) -> Result<void> {
            const rhi::BindGroupEntry entries[4] = {
                {0u, rhi::BindGroupResource::FromTextureView(v0)},
                {1u, rhi::BindGroupResource::FromTextureView(v1)},
                {2u, rhi::BindGroupResource::FromSampler(samp)},
                {3u, rhi::BindGroupResource::FromSampler(samp)},
            };
            return TakeHandle(dev.CreateBindGroup({StringView(label), quadBgl,
                                                   Span<const rhi::BindGroupEntry>(entries, 4u)}),
                              out);
        };
        auto makeMeshBg = [&](const char* label, rhi::TextureViewHandle v0, rhi::SamplerHandle samp,
                              rhi::BindGroupHandle& out) -> Result<void> {
            const rhi::BindGroupEntry entries[2] = {
                {0u, rhi::BindGroupResource::FromTextureView(v0)},
                {1u, rhi::BindGroupResource::FromSampler(samp)},
            };
            return TakeHandle(dev.CreateBindGroup({StringView(label), meshBgl,
                                                   Span<const rhi::BindGroupEntry>(entries, 2u)}),
                              out);
        };

        if (step.IsOk()) {
            step = makeQuadBg("Check01.BG.QuadAB", atlasAView, atlasBView, nearestSampler, bgQuadAB);
        }
        if (step.IsOk()) {
            step = makeQuadBg("Check01.BG.QuadBA", atlasBView, atlasAView, nearestSampler, bgQuadBA);
        }
        if (step.IsOk()) {
            step = makeQuadBg("Check01.BG.QuadBB", atlasBView, atlasAView, nearestSampler, bgQuadBB);
        }
        if (step.IsOk()) {
            step = makeQuadBg("Check01.BG.QuadWrongSamp", atlasAView, atlasBView, linearSampler, bgQuadWrongSampler);
        }
        if (step.IsOk()) {
            step = makeMeshBg("Check01.BG.MeshA", atlasAView, nearestSampler, bgMeshA);
        }
        if (step.IsOk()) {
            step = makeMeshBg("Check01.BG.MeshB", atlasBView, nearestSampler, bgMeshB);
        }
        if (step.IsOk()) {
            step = makeMeshBg("Check01.BG.MeshWrongSamp", atlasAView, linearSampler, bgMeshWrongSampler);
        }
        if (step.IsOk()) {
            const rhi::BindGroupEntry uboEntry[1] = {
                {0u, rhi::BindGroupResource::FromBuffer(dummyUbo, 0u, 64u)},
            };
            step = TakeHandle(dev.CreateBindGroup({StringView("Check01.BG.Ubo"), uboBgl,
                                                   Span<const rhi::BindGroupEntry>(uboEntry, 1u)}),
                              bgUboOnly);
        }
        return step;
    }

    Result<void> Release() noexcept {
        if (device == nullptr) {
            return Result<void>::Success();
        }
        Result<void> out = Result<void>::Success();
        auto keep = [&](Result<void> r) {
            if (out.IsOk() && r.IsErr()) {
                out = r;
            }
        };
        auto dropBg = [&](rhi::BindGroupHandle& h) {
            if (h.IsValid()) {
                keep(device->DestroyBindGroup(h));
                h = {};
            }
        };
        dropBg(bgUboOnly);
        dropBg(bgMeshWrongSampler);
        dropBg(bgMeshB);
        dropBg(bgMeshA);
        dropBg(bgQuadWrongSampler);
        dropBg(bgQuadBB);
        dropBg(bgQuadBA);
        dropBg(bgQuadAB);
        auto dropBuf = [&](rhi::BufferHandle& h) {
            if (h.IsValid()) {
                keep(device->DestroyBuffer(h));
                h = {};
            }
        };
        dropBuf(dummyUbo);
        auto dropTargets = [&](DrawTargets& dst) {
            dropBuf(dst.meshIdx32GpuBuf);
            dropBuf(dst.meshIdx16GpuBuf);
            dropBuf(dst.meshVertGpuBuf);
            dropBuf(dst.instanceGpuBuf);
            if (dst.colorView.IsValid()) {
                keep(device->DestroyTextureView(dst.colorView));
            }
            if (dst.colorTex.IsValid()) {
                keep(device->DestroyTexture(dst.colorTex));
            }
            dst = {};
        };
        dropTargets(graph);
        dropTargets(direct);
        if (meshPipeline.IsValid()) {
            keep(device->DestroyRenderPipeline(meshPipeline));
            meshPipeline = {};
        }
        if (quadPipeline.IsValid()) {
            keep(device->DestroyRenderPipeline(quadPipeline));
            quadPipeline = {};
        }
        if (meshPl.IsValid()) {
            keep(device->DestroyPipelineLayout(meshPl));
            meshPl = {};
        }
        if (quadPl.IsValid()) {
            keep(device->DestroyPipelineLayout(quadPl));
            quadPl = {};
        }
        if (uboBgl.IsValid()) {
            keep(device->DestroyBindGroupLayout(uboBgl));
            uboBgl = {};
        }
        if (meshBgl.IsValid()) {
            keep(device->DestroyBindGroupLayout(meshBgl));
            meshBgl = {};
        }
        if (quadBgl.IsValid()) {
            keep(device->DestroyBindGroupLayout(quadBgl));
            quadBgl = {};
        }
        if (meshFs.IsValid()) {
            keep(device->DestroyShaderModule(meshFs));
            meshFs = {};
        }
        if (meshVs.IsValid()) {
            keep(device->DestroyShaderModule(meshVs));
            meshVs = {};
        }
        if (quadFs.IsValid()) {
            keep(device->DestroyShaderModule(quadFs));
            quadFs = {};
        }
        if (quadVs.IsValid()) {
            keep(device->DestroyShaderModule(quadVs));
            quadVs = {};
        }
        if (linearSampler.IsValid()) {
            keep(device->DestroySampler(linearSampler));
            linearSampler = {};
        }
        if (nearestSampler.IsValid()) {
            keep(device->DestroySampler(nearestSampler));
            nearestSampler = {};
        }
        if (atlasBView.IsValid()) {
            keep(device->DestroyTextureView(atlasBView));
            atlasBView = {};
        }
        if (atlasBTex.IsValid()) {
            keep(device->DestroyTexture(atlasBTex));
            atlasBTex = {};
        }
        if (atlasAView.IsValid()) {
            keep(device->DestroyTextureView(atlasAView));
            atlasAView = {};
        }
        if (atlasATex.IsValid()) {
            keep(device->DestroyTexture(atlasATex));
            atlasATex = {};
        }
        keep(device->WaitIdle());
        device->CollectGarbage();
        device = nullptr;
        return out;
    }
};

inline Rect2 OrientedUvRect(float u0, float v0, float u1, float v1, bool bottomLeft) noexcept {
    if (!bottomLeft) {
        return Rect2{Vec2(u0, v0), Vec2(u1 - u0, v1 - v0)};
    }
    const float glV0 = 1.0f - v0;
    const float glV1 = 1.0f - v1;
    return Rect2{Vec2(u0, glV0), Vec2(u1 - u0, glV1 - glV0)};
}

inline Result<void> EmitTexturedQuadMesh16(render::Graphics2D& graphics, const SceneResources& res,
                                           rhi::TextureHandle texture, float x, float y, float w, float h, float u0,
                                           float v0, float u1, float v1, uint32_t colorRGBA, bool bottomLeft) noexcept {
    const float tv0 = bottomLeft ? (1.0f - v0) : v0;
    const float tv1 = bottomLeft ? (1.0f - v1) : v1;
    const render::Vertex2D verts[4] = {
        {x, y, colorRGBA, u0, tv0},
        {x + w, y, colorRGBA, u1, tv0},
        {x + w, y + h, colorRGBA, u1, tv1},
        {x, y + h, colorRGBA, u0, tv1},
    };
    const uint16_t indices[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    render::Mesh2DData mesh{};
    mesh.vertices = Span<const render::Vertex2D>(verts, 4u);
    mesh.indices16 = Span<const uint16_t>(indices, 6u);
    mesh.indexFormat = rhi::IndexFormat::Uint16;
    mesh.texture = texture;
    mesh.sampler = res.nearestSampler;
    mesh.pipeline = res.meshPipeline;
    mesh.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    mesh.zDepth = 0.5f;
    return graphics.DrawMesh(mesh);
}

inline Result<void> EmitTexturedQuadMesh32(render::Graphics2D& graphics, const SceneResources& res,
                                           rhi::TextureHandle texture, float x, float y, float w, float h, float u0,
                                           float v0, float u1, float v1, uint32_t colorRGBA, bool bottomLeft) noexcept {
    const float tv0 = bottomLeft ? (1.0f - v0) : v0;
    const float tv1 = bottomLeft ? (1.0f - v1) : v1;
    const render::Vertex2D verts[4] = {
        {x, y, colorRGBA, u0, tv0},
        {x + w, y, colorRGBA, u1, tv0},
        {x + w, y + h, colorRGBA, u1, tv1},
        {x, y + h, colorRGBA, u0, tv1},
    };
    const uint32_t indices[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    render::Mesh2DData mesh{};
    mesh.vertices = Span<const render::Vertex2D>(verts, 4u);
    mesh.indices32 = Span<const uint32_t>(indices, 6u);
    mesh.indexFormat = rhi::IndexFormat::Uint32;
    mesh.texture = texture;
    mesh.sampler = res.nearestSampler;
    mesh.pipeline = res.meshPipeline;
    mesh.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    mesh.zDepth = 0.5f;
    return graphics.DrawMesh(mesh);
}

// Records and compiles the canonical CHECK-01 dual-texture indexed + instanced +
// alpha-blended + hardware-scissor-clipped frame via real Graphics2D + Batcher2D.
inline Result<void> BuildCheck01Frame(const SceneResources& res, bool bottomLeft, AllocatorContext alloc,
                                      render::Graphics2D& graphics, render::Batcher2D& batcher) noexcept {
    Result<void> step = graphics.Initialize(alloc, 64u, 128u, 192u);
    if (step.IsOk()) {
        step = batcher.Initialize(alloc, 64u, 128u, 192u);
    }
    if (step.IsErr()) {
        return step;
    }
    graphics.BeginFrame();
    graphics.SetActiveCanvas(1u, render::kWorldCanvasDefaultOrder, 0u, 1u);
    graphics.SetDefaultPipelines(res.quadPipeline, res.meshPipeline);
    graphics.SetDefaultSampler(res.nearestSampler);
    graphics.SetWhiteTexture(res.atlasATex);

    const uint32_t kWhite = render::PackRGBA8(255u, 255u, 255u, 255u);

    // Batch 0: Two IndexedMesh20B (Uint16, Atlas A) merged with base-vertex relocation (8 verts, 12 indices -> 1 DrawIndexed).
    step = EmitTexturedQuadMesh16(graphics, res, res.atlasATex, 16.0f, 16.0f, 48.0f, 48.0f, 0.0f, 0.0f, 0.5f, 0.5f,
                                  kWhite, bottomLeft);
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh16(graphics, res, res.atlasATex, 16.0f, 72.0f, 48.0f, 48.0f, 0.5f, 0.0f, 1.0f, 0.5f,
                                      kWhite, bottomLeft);
    }

    // Batch 1: IndexedMesh20B (Uint16, Atlas B transparent emblem) alpha-blended over Batch 0 (4 verts, 6 indices).
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh16(graphics, res, res.atlasBTex, 40.0f, 32.0f, 48.0f, 48.0f, 0.0f, 0.0f, 0.5f, 1.0f,
                                      kWhite, bottomLeft);
    }

    // Batch 2: InstancedQuad48B with K=2 multi-texture slot packing (Atlas A slot 0 + Atlas B slot 1, A/B/A in 1 Draw).
    render::DrawSubmitOptions spriteOpts{};
    spriteOpts.pipeline = res.quadPipeline;
    spriteOpts.sampler = res.nearestSampler;
    spriteOpts.blendMode = static_cast<uint8_t>(render::BlendMode2D::Alpha);
    if (step.IsOk()) {
        step = graphics.DrawImage(res.atlasATex, OrientedUvRect(0.0f, 0.5f, 0.5f, 1.0f, bottomLeft),
                                  Rect2{Vec2(120.0f, 16.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.5f, kWhite, spriteOpts);
    }
    if (step.IsOk()) {
        step = graphics.DrawImage(res.atlasBTex, OrientedUvRect(0.5f, 0.0f, 1.0f, 1.0f, bottomLeft),
                                  Rect2{Vec2(144.0f, 24.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.5f,
                                  render::PackRGBA8(255u, 240u, 96u, 255u), spriteOpts);
    }
    if (step.IsOk()) {
        step = graphics.DrawImage(res.atlasATex, OrientedUvRect(0.0f, 0.0f, 0.5f, 0.5f, bottomLeft),
                                  Rect2{Vec2(192.0f, 16.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.5f,
                                  render::PackRGBA8(255u, 255u, 255u, 160u), spriteOpts);
    }

    // Hardware Scissor clip rect: [24..108) x [148..220).
    if (step.IsOk()) {
        step = graphics.PushClipRect(rhi::Rect2D{24, 148, 84u, 72u});
    }
    // Batch 3: Oversized IndexedMesh20B (Uint16, Atlas A) extending outside all 4 edges of scissor.
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh16(graphics, res, res.atlasATex, 16.0f, 140.0f, 96.0f, 96.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                      kWhite, bottomLeft);
    }
    // Batch 4: Oversized IndexedMesh20B (Uint16, Atlas B transparent overlay) clipped by same hardware scissor.
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh16(graphics, res, res.atlasBTex, 20.0f, 152.0f, 96.0f, 48.0f, 0.0f, 0.0f, 1.0f, 1.0f,
                                      kWhite, bottomLeft);
    }
    // Batch 5: Oversized InstancedQuad48B (Atlas B glyphs) clipped on right & bottom by same hardware scissor.
    if (step.IsOk()) {
        step = graphics.DrawImage(res.atlasBTex, OrientedUvRect(0.5f, 0.0f, 1.0f, 1.0f, bottomLeft),
                                  Rect2{Vec2(72.0f, 180.0f), Vec2(48.0f, 48.0f)}, 0.0f, 0.5f,
                                  render::PackRGBA8(96u, 248u, 255u, 255u), spriteOpts);
    }
    if (step.IsOk()) {
        step = graphics.PopClipRect();
    }

    // Batch 6: Unclipped IndexedMesh20B (Uint32, Atlas A) after scissor pop (proves scissor restored & Uint32 DrawIndexed).
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh32(graphics, res, res.atlasATex, 152.0f, 156.0f, 48.0f, 48.0f, 0.0f, 0.5f, 0.5f,
                                      1.0f, kWhite, bottomLeft);
    }
    // Batch 7: Unclipped IndexedMesh20B (Uint32, Atlas B transparent glyphs) alpha-blended over Batch 6.
    if (step.IsOk()) {
        step = EmitTexturedQuadMesh32(graphics, res, res.atlasBTex, 168.0f, 164.0f, 48.0f, 48.0f, 0.5f, 0.0f, 1.0f,
                                      1.0f, render::PackRGBA8(120u, 248u, 96u, 255u), bottomLeft);
    }

    if (step.IsOk()) {
        render::BatcherConfig bcfg{};
        bcfg.maxTextureSlots = 2u;
        bcfg.uploadChunkBytes = 256u * 1024u;
        step = batcher.Compile(graphics, bcfg);
    }
    return step;
}

inline bool FillValidBindings(const SceneResources& res, const render::Batcher2D& batcher,
                              rhi::BindGroupHandle (&groups)[kExpectedBatches],
                              render::BatchBindings2D (&bindings)[kExpectedBatches]) noexcept {
    const Span<const render::DrawBatch2D> batches = batcher.Batches();
    if (batches.Size() != kExpectedBatches) {
        return false;
    }
    for (size_t i = 0; i < kExpectedBatches; ++i) {
        const render::DrawBatch2D& b = batches[i];
        if (b.kind == render::Draw2DKind::InstancedQuad48B) {
            groups[i] = (b.textureSlots[0] == res.atlasATex) ? res.bgQuadAB : res.bgQuadBB;
        } else {
            groups[i] = (b.textureSlots[0] == res.atlasATex) ? res.bgMeshA : res.bgMeshB;
        }
        bindings[i].groups = Span<const rhi::BindGroupHandle>(&groups[i], 1u);
        bindings[i].textureGroup = 0u;
    }
    return true;
}

inline render::BatchSubmitConfig MakeBaseSubmitConfig(rhi::IDevice& dev, const DrawTargets& res,
                                                      const render::BatchBindings2D* bindings,
                                                      size_t bindingCount) noexcept {
    render::BatchSubmitConfig cfg{};
    cfg.device = &dev;
    cfg.colorTarget = res.colorView;
    cfg.targetExtent = rhi::Extent2D{kWidth, kHeight};
    cfg.instanceGpuBuffer = res.instanceGpuBuf;
    cfg.meshVertexGpuBuffer = res.meshVertGpuBuf;
    cfg.meshIndex16GpuBuffer = res.meshIdx16GpuBuf;
    cfg.meshIndex32GpuBuffer = res.meshIdx32GpuBuf;
    cfg.initialColorLoadOp = rhi::LoadOp::Clear;
    cfg.clearColor = rhi::ColorF{20.0f / 255.0f, 28.0f / 255.0f, 41.0f / 255.0f, 1.0f};
    cfg.uploadChunkBytes = 256u * 1024u;
    cfg.allowStallReclaim = false;
    cfg.completeFinalSubmission = false;
    cfg.bindings = Span<const render::BatchBindings2D>(bindings, bindingCount);
    return cfg;
}

inline bool VerifyNegativeRejected(const char* name, SubmitAuditDevice& audit, rhi::IDevice& realDev,
                                   const render::Graphics2D& graphics, render::Batcher2D& batcher,
                                   const render::BatchSubmitConfig& cfg, ErrorCode expectedCode) noexcept {
    audit.ResetStats();
    const Result<void> prepared = batcher.Prepare(graphics, cfg);
    const bool cleanPlan = prepared.IsErr() && prepared.Code() == expectedCode && batcher.Uploads().IsEmpty();
    const Result<render::BatchSubmitResult> r = batcher.SubmitToDevice(graphics, cfg);
    const bool rejected = cleanPlan && r.IsErr() && r.Code() == expectedCode;
    const bool noEffects = audit.Stats().submitAttempts == 0u && audit.Stats().writeCalls == 0u &&
                           audit.Stats().waitCalls == 0u;
    const bool zeroRing = (realDev.GetUploadRing().UsedBytes() == 0u);
    printf("neg_check name=%s rejected=%u code=%u expected=%u submits=%u ringUsed=%llu\n", name, rejected ? 1u : 0u,
           r.IsErr() ? static_cast<unsigned>(r.Code()) : 0u, static_cast<unsigned>(expectedCode),
           audit.Stats().submitCalls, static_cast<unsigned long long>(realDev.GetUploadRing().UsedBytes()));
    return rejected && noEffects && zeroRing;
}

inline bool RunBindingNegatives(rhi::IDevice& realDev, const SceneResources& res, const render::Graphics2D& graphics,
                                render::Batcher2D& batcher) noexcept {
    SubmitAuditDevice audit(realDev);
    rhi::BindGroupHandle validGroups[kExpectedBatches]{};
    render::BatchBindings2D validBindings[kExpectedBatches]{};
    if (!FillValidBindings(res, batcher, validGroups, validBindings)) {
        return false;
    }

    bool ok = true;

    // 1. Empty bindings when pipelines require texture/sampler bind group.
    {
        const render::BatchSubmitConfig cfg = MakeBaseSubmitConfig(audit, res.direct, nullptr, 0u);
        ok = VerifyNegativeRejected("neg_empty_bindings", audit, realDev, graphics, batcher, cfg,
                                    ErrorCode::InvalidArgument) &&
             ok;
    }

    // 2. Binding record count mismatch (too few records).
    {
        const render::BatchSubmitConfig cfg = MakeBaseSubmitConfig(audit, res.direct, validBindings, kExpectedBatches - 1u);
        ok = VerifyNegativeRejected("neg_wrong_binding_count", audit, realDev, graphics, batcher, cfg,
                                    ErrorCode::InvalidArgument) &&
             ok;
    }

    // 3. Missing texture slot: 1-texture Mesh BGL passed to K=2 InstancedQuad batch (batch 2).
    {
        rhi::BindGroupHandle badGroups[kExpectedBatches]{};
        render::BatchBindings2D badBindings[kExpectedBatches]{};
        (void)FillValidBindings(res, batcher, badGroups, badBindings);
        badGroups[2] = res.bgMeshA;
        const render::BatchSubmitConfig cfg = MakeBaseSubmitConfig(audit, res.direct, badBindings, kExpectedBatches);
        ok = VerifyNegativeRejected("neg_missing_texture_slot", audit, realDev, graphics, batcher, cfg,
                                    ErrorCode::InvalidArgument) &&
             ok;
    }

    // 4. Wrong binding type: UniformBuffer-only bind group passed to textured mesh batch (batch 0).
    {
        rhi::BindGroupHandle badGroups[kExpectedBatches]{};
        render::BatchBindings2D badBindings[kExpectedBatches]{};
        (void)FillValidBindings(res, batcher, badGroups, badBindings);
        badGroups[0] = res.bgUboOnly;
        const render::BatchSubmitConfig cfg = MakeBaseSubmitConfig(audit, res.direct, badBindings, kExpectedBatches);
        ok = VerifyNegativeRejected("neg_wrong_binding_type", audit, realDev, graphics, batcher, cfg,
                                    ErrorCode::InvalidArgument) &&
             ok;
    }

    // 5. Swapped texture slots: [AtlasB, AtlasA] bound to [AtlasA, AtlasB] batch (batch 2).
    {
        rhi::BindGroupHandle badGroups[kExpectedBatches]{};
        render::BatchBindings2D badBindings[kExpectedBatches]{};
        (void)FillValidBindings(res, batcher, badGroups, badBindings);
        badGroups[2] = res.bgQuadBA;
        const render::BatchSubmitConfig cfg = MakeBaseSubmitConfig(audit, res.direct, badBindings, kExpectedBatches);
        ok = VerifyNegativeRejected("neg_swapped_texture_slots", audit, realDev, graphics, batcher, cfg,
                                    ErrorCode::InvalidArgument) &&
             ok;
    }

    // 6. Wrong sampler: linearSampler bound when batch requires nearestSampler (batch 0).
    {
        rhi::BindGroupHandle badGroups[kExpectedBatches]{};
        render::BatchBindings2D badBindings[kExpectedBatches]{};
        (void)FillValidBindings(res, batcher, badGroups, badBindings);
        badGroups[0] = res.bgMeshWrongSampler;
        const render::BatchSubmitConfig cfg = MakeBaseSubmitConfig(audit, res.direct, badBindings, kExpectedBatches);
        ok = VerifyNegativeRejected("neg_wrong_sampler", audit, realDev, graphics, batcher, cfg,
                                    ErrorCode::InvalidArgument) &&
             ok;
    }
    return ok;
}

inline bool RunOldEpochNegatives(rhi::IDevice& realDev, const SceneResources& res, const render::Graphics2D& graphics,
                                 render::Batcher2D& batcher, OldEpochSnapshot& oldSnap) noexcept {
    if (!oldSnap.valid || realDev.GetEpoch() == oldSnap.oldEpoch) {
        printf("error context=old_epoch_precondition oldEpoch=%u curEpoch=%u valid=%u\n", oldSnap.oldEpoch,
               static_cast<unsigned>(realDev.GetEpoch()), oldSnap.valid ? 1u : 0u);
        return false;
    }
    SubmitAuditDevice audit(realDev);
    rhi::BindGroupHandle validGroups[kExpectedBatches]{};
    render::BatchBindings2D validBindings[kExpectedBatches]{};
    if (!FillValidBindings(res, batcher, validGroups, validBindings)) {
        return false;
    }

    bool ok = true;

    // 7. Old-epoch colorTarget handle rejected BEFORE UploadRing touch.
    {
        render::BatchSubmitConfig cfg = MakeBaseSubmitConfig(audit, res.direct, validBindings, kExpectedBatches);
        cfg.colorTarget = oldSnap.colorView;
        ok = VerifyNegativeRejected("neg_old_epoch_color_target", audit, realDev, graphics, batcher, cfg,
                                    ErrorCode::CrossContext) &&
             ok;
    }

    // 8. Old-epoch bind group handle rejected BEFORE UploadRing touch.
    {
        rhi::BindGroupHandle badGroups[kExpectedBatches]{};
        render::BatchBindings2D badBindings[kExpectedBatches]{};
        (void)FillValidBindings(res, batcher, badGroups, badBindings);
        badGroups[0] = oldSnap.meshBgA;
        const render::BatchSubmitConfig cfg = MakeBaseSubmitConfig(audit, res.direct, badBindings, kExpectedBatches);
        ok = VerifyNegativeRejected("neg_old_epoch_bind_group", audit, realDev, graphics, batcher, cfg,
                                    ErrorCode::CrossContext) &&
             ok;
    }

    // 9. Old-epoch index buffer handle rejected BEFORE UploadRing allocation.
    {
        render::BatchSubmitConfig cfg = MakeBaseSubmitConfig(audit, res.direct, validBindings, kExpectedBatches);
        cfg.meshIndex16GpuBuffer = oldSnap.meshIdx16Buf;
        ok = VerifyNegativeRejected("neg_old_epoch_index_buffer", audit, realDev, graphics, batcher, cfg,
                                    ErrorCode::CrossContext) &&
             ok;
    }

    // 10. Entire pre-loss compiled frame (old pipelines, textures, bindings, buffers) rejected with CrossContext.
    {
        render::BatchBindings2D oldBindings[kExpectedBatches]{};
        for (size_t i = 0; i < kExpectedBatches; ++i) {
            oldBindings[i].groups = Span<const rhi::BindGroupHandle>(&oldSnap.oldBatchGroups[i], 1u);
            oldBindings[i].textureGroup = 0u;
        }
        render::BatchSubmitConfig cfg{};
        cfg.device = &audit;
        cfg.colorTarget = oldSnap.colorView;
        cfg.targetExtent = rhi::Extent2D{kWidth, kHeight};
        cfg.instanceGpuBuffer = oldSnap.instanceBuf;
        cfg.meshVertexGpuBuffer = oldSnap.meshVertBuf;
        cfg.meshIndex16GpuBuffer = oldSnap.meshIdx16Buf;
        cfg.meshIndex32GpuBuffer = oldSnap.meshIdx32Buf;
        cfg.uploadChunkBytes = 256u * 1024u;
        cfg.bindings = Span<const render::BatchBindings2D>(oldBindings, kExpectedBatches);
        ok = VerifyNegativeRejected("neg_old_epoch_compiled_frame", audit, realDev, oldSnap.oldGraphics,
                                    oldSnap.oldBatcher, cfg, ErrorCode::CrossContext) &&
             ok;
    }
    return ok;
}

// A graph owner can discard the entire candidate up to FinishInto. Only the
// owner writes to the device and submits the sealed stream after this point.
inline Result<void> SubmitRecordedPass(SubmitAuditDevice& audit, AllocatorContext alloc,
                                       const render::Graphics2D& graphics, render::Batcher2D& batcher,
                                       const render::BatchSubmitConfig& cfg, uint64_t expectedBytes) noexcept {
    const Result<void> prepared = batcher.Prepare(graphics, cfg);
    if (!prepared) {
        return prepared;
    }
    rhi::CommandEncoder encoder;
    rhi::CommandBuffer commands;
    const Result<void> initialized = encoder.Initialize(audit, alloc);
    if (!initialized) {
        return initialized;
    }
    const auto recorded = batcher.Record(encoder);
    if (!recorded) {
        encoder.Abort();
        return recorded.GetError();
    }
    const Result<void> finished = encoder.FinishInto(commands);
    if (!finished) {
        return finished;
    }
    const SubmitAuditStats& stats = audit.Stats();
    const auto uploads = batcher.Uploads();
    if (stats.writeCalls || stats.submitAttempts || stats.waitCalls || uploads.IsEmpty() ||
        recorded.Value().drawCallsEncoded != kExpectedBatches) {
        return Error{ErrorCode::InvalidState, StringView("Check01"),
                     StringView("invalid recorded plan or premature device access"), stats.writeCalls};
    }
    for (size_t i = 0; i < uploads.Size(); ++i) {
        const auto& write = uploads[i];
        const Result<void> written = audit.WriteBuffer(write.buffer, write.offset, write.bytes);
        if (!written) {
            return written;
        }
    }
    if (stats.writeBytes != expectedBytes) {
        return Error{ErrorCode::InvalidState, StringView("Check01"),
                     StringView("recorded upload size mismatch"), stats.writeCalls};
    }
    const auto submitted = audit.Submit(commands);
    if (!submitted) {
        return submitted.GetError();
    }
    if (!submitted.Value().IsValid() || stats.submitAttempts != 1u || stats.waitCalls || stats.renderPasses != 1u ||
        stats.setBindGroupCount != kExpectedBatches || stats.drawCount != kExpectedInstancedDraws ||
        stats.drawIndexedCount != kExpectedIndexedDraws) {
        return Error{ErrorCode::InvalidState, StringView("Check01"),
                     StringView("recorded hardware draw audit mismatch"), stats.drawIndexedCount};
    }
    return Result<void>::Success();
}

template <class Device>
inline Result<void> RenderCheck01Session(Device& device, AllocatorContext alloc, uint32_t slotIndex, bool recovery,
                                         OldEpochSnapshot& oldSnap,
                                         Result<void> (*readback)(Device&, rhi::TextureHandle, Span<uint8_t>)) noexcept {
    // WebGL2Device CopyBufferToTexture uploads top-row-first (storedTopRowFirst=true, row 0 = v=0.0).
    const bool bottomLeft = false;
    SceneResources res;
    Result<void> step = res.Create(device, alloc);

    render::Graphics2D graphics;
    render::Batcher2D batcher;
    if (step.IsOk()) {
        step = BuildCheck01Frame(res, bottomLeft, alloc, graphics, batcher);
    }

    if (step.IsOk()) {
        const Span<const render::DrawBatch2D> batches = batcher.Batches();
        if (batches.Size() != kExpectedBatches || batches[0].kind != render::Draw2DKind::IndexedMesh20B ||
            batches[0].vertexCount != 8u || batches[0].elementCount != 12u ||
            batches[1].kind != render::Draw2DKind::IndexedMesh20B || batches[1].textureSlots[0] != res.atlasBTex ||
            batches[2].kind != render::Draw2DKind::InstancedQuad48B || batches[2].textureSlotCount != 2u ||
            batches[2].elementCount != 3u || batches[3].key.clipStateId == 0u || batches[4].key.clipStateId == 0u ||
            batches[5].key.clipStateId == 0u || batches[6].key.clipStateId != 0u ||
            batches[6].indexFormat != rhi::IndexFormat::Uint32 || batches[7].key.clipStateId != 0u ||
            batches[7].indexFormat != rhi::IndexFormat::Uint32) {
            step = Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Check01"),
                                               StringView("compiled batch topology mismatch"),
                                               static_cast<uint32_t>(batches.Size())});
        }
    }

    if (step.IsOk() && !recovery) {
        if (!RunBindingNegatives(device, res, graphics, batcher)) {
            step = Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Check01"), StringView("binding negative check failed"), 1u});
        }
    }
    if (step.IsOk() && recovery) {
        if (!RunOldEpochNegatives(device, res, graphics, batcher, oldSnap)) {
            step = Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Check01"), StringView("old-epoch negative check failed"), 2u});
        }
    }

    // Positive hardware render STRICTLY through Batcher2D::SubmitToDevice via SubmitAuditDevice!
    rhi::BindGroupHandle validGroups[kExpectedBatches]{};
    render::BatchBindings2D validBindings[kExpectedBatches]{};
    SubmitAuditDevice audit(device);
    render::BatchSubmitResult submitRes{};
    if (step.IsOk()) {
        if (!FillValidBindings(res, batcher, validGroups, validBindings)) {
            step = Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("Check01"), StringView("valid binding setup failed"), 3u});
        } else {
            const render::BatchSubmitConfig submitCfg =
                MakeBaseSubmitConfig(audit, res.direct, validBindings, kExpectedBatches);
            const Result<render::BatchSubmitResult> sub = batcher.SubmitToDevice(graphics, submitCfg);
            if (sub.IsErr()) {
                step = sub.GetError();
            } else {
                submitRes = sub.Value();
            }
        }
    }

    if (step.IsOk()) {
        const SubmitAuditStats& st = audit.Stats();
        const bool countsOk = submitRes.chunksSubmitted == 1u && submitRes.drawCallsEncoded == kExpectedBatches &&
                              submitRes.instancedDrawsEncoded == kExpectedInstancedDraws &&
                              submitRes.indexedDrawsEncoded == kExpectedIndexedDraws && st.submitCalls == 1u &&
                              st.renderPasses == 1u && st.drawCount == kExpectedInstancedDraws &&
                              st.drawIndexedCount == kExpectedIndexedDraws &&
                              st.setIndexBufferCount == kExpectedIndexedDraws &&
                              st.setIndexUint16Count == kExpectedUint16IndexedDraws &&
                              st.setIndexUint32Count == kExpectedUint32IndexedDraws && st.setScissorCount >= 3u &&
                              st.totalIndexedElements == 42u && st.totalInstancedElements == 4u &&
                              st.setBindGroupCount == kExpectedBatches && st.writeBytes == submitRes.uploadBytes &&
                              st.submitAttempts == 1u && st.waitCalls == 0u;
        if (!countsOk) {
            step = Result<void>::Failure(Error{ErrorCode::InvalidState, StringView("Check01"),
                                               StringView("SubmitToDevice hardware draw audit mismatch"),
                                               st.drawIndexedCount});
        }
    }

    SubmitAuditDevice graphAudit(device);
    if (step.IsOk()) {
        const auto cfg = MakeBaseSubmitConfig(graphAudit, res.graph, validBindings, kExpectedBatches);
        step = SubmitRecordedPass(graphAudit, alloc, graphics, batcher, cfg, submitRes.uploadBytes);
    }
    if (step.IsOk()) {
        // Diagnostic synchronization for both readbacks only, outside both audited draw paths.
        step = device.WaitIdle();
    }
    if (step.IsOk() && device.GetUploadRing().UsedBytes() != 0u) {
        step = Error{ErrorCode::InvalidState, StringView("Check01"), StringView("unretired uploads"), slotIndex};
    }
    if (step.IsOk()) {
        step = readback(device, res.direct.colorTex, Span<uint8_t>(gImages[slotIndex], kImageBytes));
    }
    if (step.IsOk()) {
        step = readback(device, res.graph.colorTex, Span<uint8_t>(gGraphImage, kImageBytes));
    }
    if (step.IsOk()) {
        uint32_t differingPixels = 0u;
        for (size_t byte = 0; byte < kImageBytes; byte += 4u) {
            if (memcmp(gGraphImage + byte, gImages[slotIndex] + byte, 4u) != 0) {
                ++differingPixels;
            }
        }
        const SubmitAuditStats& st = graphAudit.Stats();
        printf("check01_graph phase=%s writes=%u submits=%u waits=%u drawCalls=%u uploadBytes=%llu pixelDiff=%u\n",
               recovery ? "restored" : "initial", st.writeCalls, st.submitCalls, st.waitCalls,
               st.drawCount + st.drawIndexedCount, static_cast<unsigned long long>(st.writeBytes), differingPixels);
        if (differingPixels != 0u) {
            step = Error{ErrorCode::InvalidState, StringView("Check01"),
                         StringView("recorded pass differs from direct submission"), differingPixels};
        }
    }

    if (step.IsOk()) {
        const render::BatchStats& bs = batcher.Stats();
        const SubmitAuditStats& st = audit.Stats();
        printf("check01_capture phase=%s slot=%u epoch=%u batches=%u chunks=%u submitCalls=%u "
               "drawCalls=%u instDraws=%u indexedDraws=%u proxyDrawIndexed=%u proxySetIdx=%u "
               "idx16Draws=%u idx32Draws=%u scissorSets=%u indexedElems=%u instElems=%u "
               "verts=%u indices=%u uploadBytes=%llu orderHash=%016" PRIx64 "\n",
               recovery ? "restored" : "initial", slotIndex, static_cast<unsigned>(device.GetEpoch()), bs.batchCount,
               submitRes.chunksSubmitted, st.submitCalls, submitRes.drawCallsEncoded, submitRes.instancedDrawsEncoded,
               submitRes.indexedDrawsEncoded, st.drawIndexedCount, st.setIndexBufferCount, st.setIndexUint16Count,
               st.setIndexUint32Count, st.setScissorCount, st.totalIndexedElements, st.totalInstancedElements,
               bs.vertexCount, bs.indexCount, static_cast<unsigned long long>(submitRes.uploadBytes),
               batcher.LastOrderHash());
    }

    // Save old-epoch snapshot before releasing resources so the rebuilt device can verify CrossContext rejection!
    if (step.IsOk() && !recovery) {
        oldSnap.oldEpoch = device.GetEpoch();
        oldSnap.colorView = res.direct.colorView;
        oldSnap.quadBg = res.bgQuadAB;
        oldSnap.meshBgA = res.bgMeshA;
        oldSnap.instanceBuf = res.direct.instanceGpuBuf;
        oldSnap.meshVertBuf = res.direct.meshVertGpuBuf;
        oldSnap.meshIdx16Buf = res.direct.meshIdx16GpuBuf;
        oldSnap.meshIdx32Buf = res.direct.meshIdx32GpuBuf;
        for (size_t i = 0; i < kExpectedBatches; ++i) {
            oldSnap.oldBatchGroups[i] = validGroups[i];
        }
        oldSnap.oldGraphics = static_cast<render::Graphics2D&&>(graphics);
        oldSnap.oldBatcher = static_cast<render::Batcher2D&&>(batcher);
        oldSnap.valid = true;
    }

    const Result<void> released = res.Release();
    if (step.IsErr()) {
        return step;
    }
    return released;
}

} // namespace nova::check01_batcher_gpu
